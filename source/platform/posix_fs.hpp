#pragma once

#include "platform/fs_interface.hpp"

#include <string>

namespace nshb::platform {

// POSIX filesystem adapter compatible with both Linux/WSL desktop and Nintendo Switch (libnx newlib).
class PosixFileSystem : public IFileSystem {
public:
    FsStatus check_exists(const std::string& path, bool& present) const override;
    bool exists(const std::string& path) const override;
    bool is_directory(const std::string& path) const override;
    bool is_regular_file(const std::string& path) const override;
    bool is_symlink(const std::string& path) const override;
    std::optional<uint64_t> file_size(const std::string& path) const override;

    FsStatus list_directory(const std::string& path, std::vector<DirEntry>& out) const override;
    FsStatus read_file_range(const std::string& path,
                             uint64_t offset,
                             size_t length,
                             std::vector<uint8_t>& out) const override;
    FsStatus read_all(const std::string& path,
                      std::string& out,
                      size_t max_bytes = 16ULL * 1024ULL * 1024ULL) const override;
    FsStatus read_stream(const std::string& path,
                         const std::function<bool(const uint8_t*, size_t)>& on_chunk) const override;

    FsStatus create_directories(const std::string& path) override;
    FsStatus write_file_atomic_sync(const std::string& path, const std::string& data) override;
    FsStatus copy_file_sync(const std::string& src, const std::string& dst) override;
    FsStatus rename_file(const std::string& from, const std::string& to) override;
    FsStatus remove_file(const std::string& path) override;
    FsStatus sync_file(const std::string& path) override;
    FsStatus open_write_stream(
        const std::string& path,
        const std::function<FsStatus(const std::function<FsStatus(const uint8_t*, size_t)>&)>& producer) override;

    std::optional<uint64_t> free_space_bytes(const std::string& path) const override;
    bool is_writable_directory(const std::string& path) override;
};

} // namespace nshb::platform
