#pragma once

#include "platform/http_interface.hpp"

#include <string>

namespace nshb::platform {

// Extract lowercase hostname from an HTTPS URL (returns empty string if invalid or not https://).
std::string extract_https_host(const std::string& url);

// Returns true iff host matches an entry in allowed_hosts (case-insensitive exact match).
bool is_host_allowed(const std::string& host, const std::vector<std::string>& allowed_hosts);

// Offline-only fallback HTTP client (always reports offline, never performs network I/O).
class OfflineHttpClient final : public IHttpClient {
public:
    HttpResponse get_text(const HttpRequest& req) override;
    HttpResponse download_stream(const HttpRequest& req,
                                 const DownloadDataCallback& on_data,
                                 const DownloadProgressCallback& on_progress) override;
};

#ifdef NSHB_HAS_CURL
// Verified HTTPS client backed by libcurl (Switch switch-curl or desktop libcurl).
// Always enforces CURLOPT_SSL_VERIFYPEER=1 and CURLOPT_SSL_VERIFYHOST=2, HTTPS-only,
// bounded approved-host redirects, timeouts, and size limits.
class CurlHttpClient final : public IHttpClient {
public:
    explicit CurlHttpClient(std::string ca_bundle_path = "");
    ~CurlHttpClient() override;

    HttpResponse get_text(const HttpRequest& req) override;
    HttpResponse download_stream(const HttpRequest& req,
                                 const DownloadDataCallback& on_data,
                                 const DownloadProgressCallback& on_progress) override;

private:
    HttpResponse perform_request(const HttpRequest& req,
                                 bool stream_mode,
                                 const DownloadDataCallback& on_data,
                                 const DownloadProgressCallback& on_progress);

    std::string ca_bundle_path_;
};
#endif

} // namespace nshb::platform
