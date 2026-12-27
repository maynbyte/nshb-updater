#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace nshb::platform {

struct HttpRequest {
    std::string url;
    std::map<std::string, std::string> headers;
    int connect_timeout_seconds = 10;
    int transfer_timeout_seconds = 30;
    int max_redirects = 5;
    uint64_t max_response_bytes = 2ULL * 1024ULL * 1024ULL;
    bool require_https = true;
    bool verify_tls = true; // Must ALWAYS stay true in production
    std::vector<std::string> allowed_redirect_hosts;
};

struct HttpResponse {
    bool transport_ok = false;
    int status_code = 0;
    std::string body;
    std::map<std::string, std::string> headers; // lowercase header keys
    std::string error_message;
    bool tls_error = false;
    bool offline = false;
    bool canceled = false;
    uint64_t bytes_received = 0;
};

using DownloadDataCallback = std::function<bool(const uint8_t* data, size_t len)>;
using DownloadProgressCallback = std::function<bool(uint64_t downloaded, uint64_t total)>; // return false to cancel

class IHttpClient {
public:
    virtual ~IHttpClient() = default;

    virtual HttpResponse get_text(const HttpRequest& req) = 0;
    virtual HttpResponse download_stream(const HttpRequest& req,
                                         const DownloadDataCallback& on_data,
                                         const DownloadProgressCallback& on_progress) = 0;
};

} // namespace nshb::platform
