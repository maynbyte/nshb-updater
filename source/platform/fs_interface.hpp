#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace nshb::platform {

struct DirEntry {
    std::string name;
    bool is_directory = false;
    bool is_regular_file = false;
    bool is_symlink = false;
};

struct FsStatus {
    bool ok = true;
    std::string error;

    static FsStatus success() { return {true, ""}; }
    static FsStatus fail(std::string msg) { return {false, std::move(msg)}; }
};

class IFileSystem {
public:
    virtual ~IFileSystem() = default;

    virtual FsStatus check_exists(const std::string& path, bool& present) const = 0;
    virtual bool exists(const std::string& path) const = 0;
    virtual bool is_directory(const std::string& path) const = 0;
    virtual bool is_regular_file(const std::string& path) const = 0;
    virtual bool is_symlink(const std::string& path) const = 0;
    virtual std::optional<uint64_t> file_size(const std::string& path) const = 0;

    virtual FsStatus list_directory(const std::string& path, std::vector<DirEntry>& out) const = 0;
    virtual FsStatus read_file_range(const std::string& path,
                                     uint64_t offset,
                                     size_t length,
                                     std::vector<uint8_t>& out) const = 0;
    virtual FsStatus read_all(const std::string& path,
                              std::string& out,
                              size_t max_bytes = 16ULL * 1024ULL * 1024ULL) const = 0;
    virtual FsStatus read_stream(const std::string& path,
                                 const std::function<bool(const uint8_t*, size_t)>& on_chunk) const = 0;

    virtual FsStatus create_directories(const std::string& path) = 0;
    virtual FsStatus write_file_atomic_sync(const std::string& path, const std::string& data) = 0;
    // Copies and download streams must create a new file, never truncate a previous copy.
    virtual FsStatus copy_file_sync(const std::string& src, const std::string& dst) = 0;
    virtual FsStatus rename_file(const std::string& from, const std::string& to) = 0;
    virtual FsStatus remove_file(const std::string& path) = 0;
    virtual FsStatus sync_file(const std::string& path) = 0;

    // Stream write helper for downloads (returns bytes written or failure)
    virtual FsStatus open_write_stream(const std::string& path,
                                       const std::function<FsStatus(const std::function<FsStatus(const uint8_t*, size_t)>& write_chunk)>& producer) = 0;

    virtual std::optional<uint64_t> free_space_bytes(const std::string& path) const = 0;
    virtual bool is_writable_directory(const std::string& path) = 0;
};

} // namespace nshb::platform
