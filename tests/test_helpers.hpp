#pragma once

#include "core/types.hpp"
#include "platform/clock_interface.hpp"
#include "platform/http_interface.hpp"
#include "platform/posix_fs.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nshb::test {

// Creates a unique temporary directory under /tmp and cleans it up on destruction.
class TempDir {
public:
    explicit TempDir(const std::string& prefix = "nshb_test_");
    ~TempDir();

    const std::string& path() const { return path_; }

private:
    std::string path_;
};

// Build a synthetic valid Switch NRO binary with optional ASET + NACP metadata.
std::string make_synthetic_nro(const std::string& title,
                               const std::string& author,
                               const std::string& display_version,
                               bool include_aset = true,
                               bool include_nacp = true,
                               const std::string& extra_payload = "");

// Write arbitrary bytes to a path (creating parent directories).
void write_bytes(const std::string& path, const std::string& data);

// Read entire file into a string.
std::string read_bytes(const std::string& path);

// Read a fixture file relative to tests/fixtures/.
std::string read_fixture(const std::string& relative_name);

// Deterministic fake clock for testing cache expiry, rate limits, and timestamps.
class FakeClock final : public platform::IClock {
public:
    explicit FakeClock(int64_t initial = 1766832000) : now_(initial) {}
    int64_t now_epoch_seconds() const override { return now_; }
    void set(int64_t t) { now_ = t; }
    void advance(int64_t delta) { now_ += delta; }

private:
    int64_t now_;
};

// Mock HTTP client recording every request and returning scripted responses/payloads.
class MockHttpClient final : public platform::IHttpClient {
public:
    struct RecordedRequest {
        std::string url;
        std::map<std::string, std::string> headers;
        bool is_download = false;
    };

    std::vector<RecordedRequest> requests;
    std::map<std::string, std::function<platform::HttpResponse(const platform::HttpRequest&)>> text_handlers;
    std::map<std::string, std::function<platform::HttpResponse(const platform::HttpRequest&,
                                                               const platform::DownloadDataCallback&,
                                                               const platform::DownloadProgressCallback&)>> download_handlers;

    platform::HttpResponse get_text(const platform::HttpRequest& req) override;
    platform::HttpResponse download_stream(const platform::HttpRequest& req,
                                           const platform::DownloadDataCallback& on_data,
                                           const platform::DownloadProgressCallback& on_progress) override;
};

// Fault-injecting filesystem wrapper around PosixFileSystem.
// Allows simulating insufficient space, read-only SD, failed copies, failed renames,
// and interrupting transactions right after any filesystem operation!
class FaultInjectingFileSystem : public platform::PosixFileSystem {
public:
    std::optional<uint64_t> override_free_space;
    bool force_read_only = false;
    bool fail_next_copy = false;
    bool fail_next_rename = false;
    bool fail_next_journal_write = false;
    int fail_rename_on_call = 0; // 1-based rename call index to fail
    int rename_call_count = 0;
    int write_call_count = 0;

    // Optional path-aware fault hooks: return a non-empty error message to fail that operation before executing it.
    std::function<std::string(const std::string& path, const std::string& data)> should_fail_write_atomic;
    std::function<std::string(const std::string& src, const std::string& dst)> should_fail_copy;
    std::function<std::string(const std::string& from, const std::string& to)> should_fail_rename;
    std::function<std::string(const std::string& path)> should_fail_remove;
    std::function<std::string(const std::string& path)> should_fail_read;

    // Optional hook invoked on write_file_atomic_sync / copy_file_sync / rename_file / remove_file.
    // Can throw an exception to simulate sudden power loss / process crash at exact boundary!
    std::function<void(const std::string& op, const std::string& a, const std::string& b)> on_op;

    platform::FsStatus read_all(const std::string& path,
                                std::string& out,
                                size_t max_bytes = 16ULL * 1024ULL * 1024ULL) const override;
    platform::FsStatus read_stream(const std::string& path,
                                   const std::function<bool(const uint8_t*, size_t)>& on_chunk) const override;
    platform::FsStatus write_file_atomic_sync(const std::string& path, const std::string& data) override;
    platform::FsStatus copy_file_sync(const std::string& src, const std::string& dst) override;
    platform::FsStatus rename_file(const std::string& from, const std::string& to) override;
    platform::FsStatus remove_file(const std::string& path) override;
    std::optional<uint64_t> free_space_bytes(const std::string& path) const override;
    bool is_writable_directory(const std::string& path) override;
};

} // namespace nshb::test
