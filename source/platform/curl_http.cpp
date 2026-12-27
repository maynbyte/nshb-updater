#include "platform/curl_http.hpp"

#include "core/path_utils.hpp"

#include <algorithm>
#include <cctype>

#ifdef NSHB_HAS_CURL
#include <curl/curl.h>
#include <sys/stat.h>
#endif

namespace nshb::platform {

std::string extract_https_host(const std::string& url) {
    const std::string prefix = "https://";
    if (url.size() <= prefix.size()) return "";
    if (core::to_lower_ascii(url.substr(0, prefix.size())) != prefix) {
        return "";
    }
    size_t start = prefix.size();
    size_t end = url.find_first_of("/?:#", start);
    std::string host = (end == std::string::npos) ? url.substr(start) : url.substr(start, end - start);
    // Reject embedded credentials (user@host)
    if (host.find('@') != std::string::npos) return "";
    return core::to_lower_ascii(host);
}

bool is_host_allowed(const std::string& host, const std::vector<std::string>& allowed_hosts) {
    if (host.empty()) return false;
    if (allowed_hosts.empty()) return true;
    std::string low = core::to_lower_ascii(host);
    for (const auto& a : allowed_hosts) {
        if (low == core::to_lower_ascii(a)) return true;
    }
    return false;
}

HttpResponse OfflineHttpClient::get_text(const HttpRequest&) {
    HttpResponse r;
    r.transport_ok = false;
    r.offline = true;
    r.error_message = "Network client disabled (offline build)";
    return r;
}

HttpResponse OfflineHttpClient::download_stream(const HttpRequest&,
                                                const DownloadDataCallback&,
                                                const DownloadProgressCallback&) {
    HttpResponse r;
    r.transport_ok = false;
    r.offline = true;
    r.error_message = "Network client disabled (offline build)";
    return r;
}

#ifdef NSHB_HAS_CURL

namespace {

struct CurlWriteCtx {
    bool stream_mode = false;
    uint64_t max_bytes = 0;
    uint64_t received = 0;
    bool overflow = false;
    bool aborted = false;
    std::string* body_out = nullptr;
    const DownloadDataCallback* on_data = nullptr;
};

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<CurlWriteCtx*>(userdata);
    size_t total = size * nmemb;
    if (total == 0) return 0;

    if (ctx->max_bytes > 0 && ctx->received + total > ctx->max_bytes) {
        ctx->overflow = true;
        return 0;
    }

    if (ctx->stream_mode) {
        if (ctx->on_data && *ctx->on_data) {
            if (!(*ctx->on_data)(reinterpret_cast<const uint8_t*>(ptr), total)) {
                ctx->aborted = true;
                return 0;
            }
        }
    } else if (ctx->body_out) {
        ctx->body_out->append(ptr, total);
    }

    ctx->received += total;
    return total;
}

size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* headers = static_cast<std::map<std::string, std::string>*>(userdata);
    size_t total = size * nitems;
    std::string line(buffer, total);
    size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = core::to_lower_ascii(line.substr(0, colon));
        std::string val = line.substr(colon + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) val.pop_back();
        (*headers)[key] = val;
    }
    return total;
}

struct CurlProgressCtx {
    const DownloadProgressCallback* on_progress = nullptr;
    bool canceled = false;
};

int curl_xferinfo_cb(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<CurlProgressCtx*>(clientp);
    if (ctx && ctx->on_progress && *ctx->on_progress) {
        uint64_t done = dlnow > 0 ? static_cast<uint64_t>(dlnow) : 0;
        uint64_t tot = dltotal > 0 ? static_cast<uint64_t>(dltotal) : 0;
        if (!(*ctx->on_progress)(done, tot)) {
            ctx->canceled = true;
            return 1; // Non-zero aborts libcurl transfer cleanly
        }
    }
    return 0;
}

bool is_tls_curl_error(CURLcode code) {
    switch (code) {
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_SSL_INVALIDCERTSTATUS:
            return true;
        default:
            return false;
    }
}

bool is_offline_curl_error(CURLcode code) {
    return code == CURLE_COULDNT_RESOLVE_HOST ||
           code == CURLE_COULDNT_RESOLVE_PROXY ||
           code == CURLE_COULDNT_CONNECT;
}

} // namespace

CurlHttpClient::CurlHttpClient(std::string ca_bundle_path)
    : ca_bundle_path_(std::move(ca_bundle_path)) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

CurlHttpClient::~CurlHttpClient() {
    curl_global_cleanup();
}

HttpResponse CurlHttpClient::get_text(const HttpRequest& req) {
    return perform_request(req, false, {}, {});
}

HttpResponse CurlHttpClient::download_stream(const HttpRequest& req,
                                             const DownloadDataCallback& on_data,
                                             const DownloadProgressCallback& on_progress) {
    return perform_request(req, true, on_data, on_progress);
}

HttpResponse CurlHttpClient::perform_request(const HttpRequest& req,
                                             bool stream_mode,
                                             const DownloadDataCallback& on_data,
                                             const DownloadProgressCallback& on_progress) {
    HttpResponse resp;
    if (!req.verify_tls) {
        resp.tls_error = true;
        resp.error_message = "Refusing request with TLS verification disabled";
        return resp;
    }

    // Handle redirects manually so every single hop is validated against HTTPS + allowed_redirect_hosts!
    std::string current_url = req.url;
    int redirects_remaining = std::max(0, req.max_redirects);

    while (true) {
        std::string host = extract_https_host(current_url);
        if (host.empty()) {
            resp.error_message = "Refusing non-HTTPS or malformed URL";
            return resp;
        }
        if (!is_host_allowed(host, req.allowed_redirect_hosts)) {
            resp.error_message = "Blocked host outside approved HTTPS allowlist: " + host;
            return resp;
        }

        CURL* curl = curl_easy_init();
        if (!curl) {
            resp.error_message = "curl_easy_init() failed";
            return resp;
        }

        resp = HttpResponse{};
        CurlWriteCtx wctx;
        wctx.stream_mode = stream_mode;
        wctx.max_bytes = req.max_response_bytes;
        wctx.body_out = &resp.body;
        wctx.on_data = &on_data;

        CurlProgressCtx pctx;
        pctx.on_progress = &on_progress;

        struct curl_slist* header_list = nullptr;
        for (const auto& kv : req.headers) {
            std::string line = kv.first + ": " + kv.second;
            header_list = curl_slist_append(header_list, line.c_str());
        }

        curl_easy_setopt(curl, CURLOPT_URL, current_url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L); // Validated manually below
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, static_cast<long>(req.connect_timeout_seconds));
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(req.transfer_timeout_seconds));
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_cb);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp.headers);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_xferinfo_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &pctx);

        if (!ca_bundle_path_.empty()) {
            struct stat ca_st {};
            if (::stat(ca_bundle_path_.c_str(), &ca_st) == 0) {
                curl_easy_setopt(curl, CURLOPT_CAINFO, ca_bundle_path_.c_str());
            }
        }

        CURLcode code = curl_easy_perform(curl);
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        resp.status_code = static_cast<int>(http_code);
        resp.bytes_received = wctx.received;

        curl_slist_free_all(header_list);
        curl_easy_cleanup(curl);

        if (pctx.canceled || wctx.aborted) {
            resp.canceled = true;
            resp.error_message = "Transfer canceled";
            return resp;
        }
        if (wctx.overflow) {
            resp.error_message = "Response exceeded size limit";
            return resp;
        }
        if (code != CURLE_OK) {
            resp.tls_error = is_tls_curl_error(code);
            resp.offline = is_offline_curl_error(code);
            resp.error_message = curl_easy_strerror(code);
            return resp;
        }

        // Check for 3xx redirects
        if ((resp.status_code == 301 || resp.status_code == 302 ||
             resp.status_code == 303 || resp.status_code == 307 || resp.status_code == 308) &&
            resp.headers.count("location")) {
            if (redirects_remaining <= 0) {
                resp.error_message = "Too many HTTPS redirects";
                return resp;
            }
            --redirects_remaining;
            current_url = resp.headers["location"];
            continue;
        }

        resp.transport_ok = true;
        return resp;
    }
}

#endif

} // namespace nshb::platform
