#include "platform/posix_fs.hpp"

#include "core/path_utils.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace nshb::platform {

namespace {

std::string errno_msg(const std::string& prefix) {
    return prefix + ": " + std::strerror(errno);
}

bool stat_no_follow(const std::string& path, struct stat& st) {
#ifdef __SWITCH__
    return ::stat(path.c_str(), &st) == 0;
#else
    return ::lstat(path.c_str(), &st) == 0;
#endif
}

} // namespace

FsStatus PosixFileSystem::check_exists(const std::string& path, bool& present) const {
    struct stat st {};
    present = stat_no_follow(path, st);
    if (!present && errno != ENOENT) return FsStatus::fail(errno_msg("stat(" + path + ")"));
    return FsStatus::success();
}

bool PosixFileSystem::exists(const std::string& path) const {
    struct stat st {};
    return stat_no_follow(path, st);
}

bool PosixFileSystem::is_directory(const std::string& path) const {
    struct stat st {};
    return stat_no_follow(path, st) && S_ISDIR(st.st_mode);
}

bool PosixFileSystem::is_regular_file(const std::string& path) const {
    struct stat st {};
    return stat_no_follow(path, st) && S_ISREG(st.st_mode);
}

bool PosixFileSystem::is_symlink(const std::string& path) const {
#ifdef __SWITCH__
    (void)path;
    return false;
#else
    struct stat st {};
    return ::lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

std::optional<uint64_t> PosixFileSystem::file_size(const std::string& path) const {
    struct stat st {};
    if (!stat_no_follow(path, st) || !S_ISREG(st.st_mode)) {
        return std::nullopt;
    }
    return static_cast<uint64_t>(st.st_size);
}

FsStatus PosixFileSystem::list_directory(const std::string& path, std::vector<DirEntry>& out) const {
    out.clear();
    DIR* dir = ::opendir(path.c_str());
    if (!dir) {
        return FsStatus::fail(errno_msg("opendir(" + path + ")"));
    }

    while (struct dirent* ent = ::readdir(dir)) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;

        std::string full = core::path_join(path, name);
        DirEntry de;
        de.name = std::move(name);

        struct stat st {};
        if (stat_no_follow(full, st)) {
#ifndef __SWITCH__
            de.is_symlink = S_ISLNK(st.st_mode);
#endif
            de.is_directory = S_ISDIR(st.st_mode);
            de.is_regular_file = S_ISREG(st.st_mode);
        }
        out.push_back(std::move(de));
    }
    ::closedir(dir);
    return FsStatus::success();
}

FsStatus PosixFileSystem::read_file_range(const std::string& path,
                                          uint64_t offset,
                                          size_t length,
                                          std::vector<uint8_t>& out) const {
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return FsStatus::fail(errno_msg("open(" + path + ")"));
    }

    if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
        int e = errno;
        ::close(fd);
        return FsStatus::fail("lseek(" + path + "): " + std::strerror(e));
    }

    out.resize(length);
    size_t total = 0;
    while (total < length) {
        ssize_t n = ::read(fd, out.data() + total, length - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            ::close(fd);
            out.clear();
            return FsStatus::fail("read(" + path + "): " + std::strerror(e));
        }
        if (n == 0) break;
        total += static_cast<size_t>(n);
    }
    ::close(fd);
    out.resize(total);
    return FsStatus::success();
}

FsStatus PosixFileSystem::read_all(const std::string& path,
                                   std::string& out,
                                   size_t max_bytes) const {
    out.clear();
    auto sz = file_size(path);
    if (!sz.has_value()) {
        return FsStatus::fail("File does not exist: " + path);
    }
    if (*sz > max_bytes) {
        return FsStatus::fail("File exceeds maximum read limit (" + std::to_string(max_bytes) + " bytes)");
    }

    std::vector<uint8_t> buf;
    auto st = read_file_range(path, 0, static_cast<size_t>(*sz), buf);
    if (!st.ok) return st;
    out.assign(reinterpret_cast<const char*>(buf.data()), buf.size());
    return FsStatus::success();
}

FsStatus PosixFileSystem::read_stream(const std::string& path,
                                      const std::function<bool(const uint8_t*, size_t)>& on_chunk) const {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return FsStatus::fail(errno_msg("open(" + path + ")"));
    }

    uint8_t buf[65536];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            ::close(fd);
            return FsStatus::fail("read(" + path + "): " + std::strerror(e));
        }
        if (n == 0) break;
        if (!on_chunk(buf, static_cast<size_t>(n))) {
            ::close(fd);
            return FsStatus::fail("Stream reading aborted by consumer");
        }
    }
    ::close(fd);
    return FsStatus::success();
}

FsStatus PosixFileSystem::create_directories(const std::string& path) {
    std::string norm = core::normalize_slashes(path);
    if (norm.empty()) return FsStatus::success();
    if (is_directory(norm)) return FsStatus::success();

    // Find prefix such as "sdmc:/" or "/"
    size_t pos = 0;
    size_t colon = norm.find(":/");
    if (colon != std::string::npos) {
        pos = colon + 2;
    } else if (norm[0] == '/') {
        pos = 1;
    }

    while (pos <= norm.size()) {
        size_t next = norm.find('/', pos);
        std::string sub = (next == std::string::npos) ? norm : norm.substr(0, next);
        if (!sub.empty() && !is_directory(sub)) {
            if (::mkdir(sub.c_str(), 0755) != 0 && errno != EEXIST) {
                return FsStatus::fail(errno_msg("mkdir(" + sub + ")"));
            }
        }
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return FsStatus::success();
}

FsStatus PosixFileSystem::write_file_atomic_sync(const std::string& path, const std::string& data) {
    std::string parent = core::path_dirname(path);
    if (!parent.empty()) {
        auto dir_st = create_directories(parent);
        if (!dir_st.ok) return dir_st;
    }

    std::string tmp_path = path + ".tmp";
    int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return FsStatus::fail(errno_msg("open(" + tmp_path + ")"));
    }

    size_t written = 0;
    while (written < data.size()) {
        ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            ::close(fd);
            ::unlink(tmp_path.c_str());
            return FsStatus::fail("write(" + tmp_path + "): " + std::strerror(e));
        }
        written += static_cast<size_t>(n);
    }

    if (::fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        int e = errno;
        ::close(fd);
        ::unlink(tmp_path.c_str());
        return FsStatus::fail("fsync(" + tmp_path + "): " + std::strerror(e));
    }

    if (::close(fd) != 0) {
        int e = errno;
        ::unlink(tmp_path.c_str());
        return FsStatus::fail("close(" + tmp_path + "): " + std::strerror(e));
    }

    auto rn = rename_file(tmp_path, path);
    // A failed replacement may have already unlinked the previous file on Switch.
    // Preserve the synced temporary file for startup recovery.
    if (!rn.ok) return rn;

#ifndef __SWITCH__
    // Best-effort directory sync on POSIX filesystems to make rename durable.
    // On Switch (__SWITCH__ / libnx fsdev), directory fsync is not supported and rename over
    // an existing file uses unlink + rename (non-atomic window); see docs/RECOVERY.md.
    if (!parent.empty()) {
        int dir_fd = ::open(parent.c_str(), O_RDONLY);
        if (dir_fd >= 0) {
            (void)::fsync(dir_fd);
            ::close(dir_fd);
        }
    }
#endif
    return FsStatus::success();
}

FsStatus PosixFileSystem::copy_file_sync(const std::string& src, const std::string& dst) {
    std::string parent = core::path_dirname(dst);
    if (!parent.empty()) {
        auto dir_st = create_directories(parent);
        if (!dir_st.ok) return dir_st;
    }

    int in_fd = ::open(src.c_str(), O_RDONLY);
    if (in_fd < 0) {
        return FsStatus::fail(errno_msg("open(" + src + ")"));
    }

    int out_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (out_fd < 0) {
        int e = errno;
        ::close(in_fd);
        return FsStatus::fail("open(" + dst + "): " + std::strerror(e));
    }

    uint8_t buf[65536];
    while (true) {
        ssize_t r = ::read(in_fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            ::close(in_fd);
            ::close(out_fd);
            ::unlink(dst.c_str());
            return FsStatus::fail("read(" + src + "): " + std::strerror(e));
        }
        if (r == 0) break;

        size_t off = 0;
        while (off < static_cast<size_t>(r)) {
            ssize_t w = ::write(out_fd, buf + off, static_cast<size_t>(r) - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                int e = errno;
                ::close(in_fd);
                ::close(out_fd);
                ::unlink(dst.c_str());
                return FsStatus::fail("write(" + dst + "): " + std::strerror(e));
            }
            off += static_cast<size_t>(w);
        }
    }

    ::close(in_fd);
    if (::fsync(out_fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        int e = errno;
        ::close(out_fd);
        ::unlink(dst.c_str());
        return FsStatus::fail("fsync(" + dst + "): " + std::strerror(e));
    }
    if (::close(out_fd) != 0) {
        int e = errno;
        ::unlink(dst.c_str());
        return FsStatus::fail("close(" + dst + "): " + std::strerror(e));
    }
    return FsStatus::success();
}

FsStatus PosixFileSystem::rename_file(const std::string& from, const std::string& to) {
#ifdef __SWITCH__
    // On Switch FAT32/exFAT via libnx fsdev, rename() fails if destination already exists;
    // unlink + rename is therefore NOT a single atomic operation on Switch hardware.
    if (exists(to) && core::make_sd_path_key(from) != core::make_sd_path_key(to)) {
        if (::unlink(to.c_str()) != 0 && errno != ENOENT) {
            return FsStatus::fail(errno_msg("unlink(" + to + ") before rename"));
        }
    }
#endif
    if (::rename(from.c_str(), to.c_str()) != 0) {
        return FsStatus::fail(errno_msg("rename(" + from + " -> " + to + ")"));
    }
    return FsStatus::success();
}

FsStatus PosixFileSystem::remove_file(const std::string& path) {
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
        return FsStatus::fail(errno_msg("unlink(" + path + ")"));
    }
    return FsStatus::success();
}

FsStatus PosixFileSystem::sync_file(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return FsStatus::fail(errno_msg("open(" + path + ")"));
    }
    int rc = ::fsync(fd);
    int e = errno;
    ::close(fd);
    if (rc != 0 && e != EINVAL && e != ENOSYS) {
        return FsStatus::fail("fsync(" + path + "): " + std::strerror(e));
    }
    return FsStatus::success();
}

FsStatus PosixFileSystem::open_write_stream(
    const std::string& path,
    const std::function<FsStatus(const std::function<FsStatus(const uint8_t*, size_t)>&)>& producer) {

    std::string parent = core::path_dirname(path);
    if (!parent.empty()) {
        auto dir_st = create_directories(parent);
        if (!dir_st.ok) return dir_st;
    }

    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        return FsStatus::fail(errno_msg("open(" + path + ")"));
    }

    auto write_chunk = [&](const uint8_t* data, size_t len) -> FsStatus {
        size_t off = 0;
        while (off < len) {
            ssize_t w = ::write(fd, data + off, len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                return FsStatus::fail(errno_msg("write(" + path + ")"));
            }
            off += static_cast<size_t>(w);
        }
        return FsStatus::success();
    };

    FsStatus prod_st = producer(write_chunk);
    if (!prod_st.ok) {
        ::close(fd);
        ::unlink(path.c_str());
        return prod_st;
    }

    if (::fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        int e = errno;
        ::close(fd);
        ::unlink(path.c_str());
        return FsStatus::fail("fsync(" + path + "): " + std::strerror(e));
    }
    if (::close(fd) != 0) {
        int e = errno;
        ::unlink(path.c_str());
        return FsStatus::fail("close(" + path + "): " + std::strerror(e));
    }
    return FsStatus::success();
}

std::optional<uint64_t> PosixFileSystem::free_space_bytes(const std::string& path) const {
    struct statvfs st {};
    if (::statvfs(path.c_str(), &st) != 0) {
        return std::nullopt;
    }
    return static_cast<uint64_t>(st.f_bavail) * static_cast<uint64_t>(st.f_frsize);
}

bool PosixFileSystem::is_writable_directory(const std::string& path) {
    if (!exists(path)) {
        if (!create_directories(path).ok) return false;
    }
    std::string probe = core::path_join(path, ".nshb_write_probe");
    int fd = ::open(probe.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    ::close(fd);
    ::unlink(probe.c_str());
    return true;
}

} // namespace nshb::platform
