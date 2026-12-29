#include "test_helpers.hpp"

#include "core/path_utils.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <unistd.h>

namespace nshb::test {

namespace {

void write_le32(std::string& buf, size_t off, uint32_t v) {
    buf[off + 0] = static_cast<char>(v & 0xFFU);
    buf[off + 1] = static_cast<char>((v >> 8) & 0xFFU);
    buf[off + 2] = static_cast<char>((v >> 16) & 0xFFU);
    buf[off + 3] = static_cast<char>((v >> 24) & 0xFFU);
}

void write_le64(std::string& buf, size_t off, uint64_t v) {
    write_le32(buf, off, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    write_le32(buf, off + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

} // namespace

TempDir::TempDir(const std::string& prefix) {
    std::string tmpl = "/tmp/" + prefix + "XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = ::mkdtemp(buf.data());
    if (!res) {
        throw std::runtime_error("mkdtemp failed");
    }
    path_ = res;
}

TempDir::~TempDir() {
    if (!path_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
}

std::string make_synthetic_nro(const std::string& title,
                               const std::string& author,
                               const std::string& display_version,
                               bool include_aset,
                               bool include_nacp,
                               const std::string& extra_payload) {
    const uint32_t nro_size = 0x200 + static_cast<uint32_t>(extra_payload.size());
    std::string nro(nro_size, '\0');

    // Magic "NRO0" at 0x10
    nro[0x10] = 'N'; nro[0x11] = 'R'; nro[0x12] = 'O'; nro[0x13] = '0';
    write_le32(nro, 0x14, 0);        // version
    write_le32(nro, 0x18, nro_size); // size
    // .text segment at 0x20: offset=0x80, size=0x80
    write_le32(nro, 0x20, 0x80);
    write_le32(nro, 0x24, 0x80);
    // .ro segment at 0x28: offset=0x100, size=0x80
    write_le32(nro, 0x28, 0x100);
    write_le32(nro, 0x2C, 0x80);
    // .data segment at 0x30: offset=0x180, size=0x80
    write_le32(nro, 0x30, 0x180);
    write_le32(nro, 0x34, 0x80);

    // Build ID bytes at 0x40
    for (size_t i = 0; i < 32; ++i) {
        nro[0x40 + i] = static_cast<char>((i * 7 + title.size()) & 0xFFU);
    }
    if (!extra_payload.empty()) {
        std::memcpy(nro.data() + 0x200, extra_payload.data(), extra_payload.size());
    }

    if (!include_aset) {
        return nro;
    }

    constexpr uint32_t kAsetSize = 0x38;
    constexpr uint32_t kNacpSize = 0x4000;
    std::string aset(kAsetSize, '\0');
    aset[0] = 'A'; aset[1] = 'S'; aset[2] = 'E'; aset[3] = 'T';
    write_le32(aset, 0x04, 0);

    std::string nacp;
    if (include_nacp) {
        write_le64(aset, 0x18, kAsetSize); // nacp.offset relative to nro_size
        write_le64(aset, 0x20, kNacpSize); // nacp.size
        nacp.assign(kNacpSize, '\0');
        std::memcpy(nacp.data() + 0x000, title.data(), std::min(title.size(), size_t{0x1FF}));
        std::memcpy(nacp.data() + 0x200, author.data(), std::min(author.size(), size_t{0xFF}));
        std::memcpy(nacp.data() + 0x3060, display_version.data(), std::min(display_version.size(), size_t{0x0F}));
    }

    return nro + aset + nacp;
}

void write_bytes(const std::string& path, const std::string& data) {
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) throw std::runtime_error("Failed to open for writing: " + path);
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string read_bytes(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) throw std::runtime_error("Failed to open for reading: " + path);
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

std::string read_fixture(const std::string& relative_name) {
    std::string full = std::string(NSHB_SOURCE_DIR) + "/tests/fixtures/" + relative_name;
    return read_bytes(full);
}

platform::HttpResponse MockHttpClient::get_text(const platform::HttpRequest& req) {
    requests.push_back({req.url, req.headers, false});
    auto it = text_handlers.find(req.url);
    if (it != text_handlers.end()) {
        return it->second(req);
    }
    platform::HttpResponse r;
    r.transport_ok = true;
    r.status_code = 404;
    r.error_message = "No mock handler for " + req.url;
    return r;
}

platform::HttpResponse MockHttpClient::download_stream(
    const platform::HttpRequest& req,
    const platform::DownloadDataCallback& on_data,
    const platform::DownloadProgressCallback& on_progress) {
    requests.push_back({req.url, req.headers, true});
    auto it = download_handlers.find(req.url);
    if (it != download_handlers.end()) {
        return it->second(req, on_data, on_progress);
    }
    platform::HttpResponse r;
    r.transport_ok = false;
    r.offline = true;
    r.error_message = "No mock download handler for " + req.url;
    return r;
}

platform::FsStatus FaultInjectingFileSystem::read_all(const std::string& path,
                                                      std::string& out,
                                                      size_t max_bytes) const {
    if (should_fail_read) {
        std::string err = should_fail_read(path);
        if (!err.empty()) {
            out.clear();
            return platform::FsStatus::fail(err);
        }
    }
    return PosixFileSystem::read_all(path, out, max_bytes);
}

platform::FsStatus FaultInjectingFileSystem::read_stream(
    const std::string& path,
    const std::function<bool(const uint8_t*, size_t)>& on_chunk) const {
    if (should_fail_read) {
        std::string err = should_fail_read(path);
        if (!err.empty()) {
            return platform::FsStatus::fail(err);
        }
    }
    return PosixFileSystem::read_stream(path, on_chunk);
}

platform::FsStatus FaultInjectingFileSystem::write_file_atomic_sync(const std::string& path,
                                                                    const std::string& data) {
    write_call_count++;
    if (force_read_only) {
        return platform::FsStatus::fail("Simulated read-only filesystem");
    }
    if (should_fail_write_atomic) {
        std::string err = should_fail_write_atomic(path, data);
        if (!err.empty()) {
            return platform::FsStatus::fail(err);
        }
    }
    if (fail_next_journal_write && path.find("journal.json") != std::string::npos) {
        fail_next_journal_write = false;
        return platform::FsStatus::fail("Simulated journal write failure");
    }
    auto st = PosixFileSystem::write_file_atomic_sync(path, data);
    if (st.ok && on_op) on_op("write_atomic", path, "");
    return st;
}

platform::FsStatus FaultInjectingFileSystem::copy_file_sync(const std::string& src,
                                                            const std::string& dst) {
    if (force_read_only) {
        return platform::FsStatus::fail("Simulated read-only filesystem");
    }
    if (should_fail_copy) {
        std::string err = should_fail_copy(src, dst);
        if (!err.empty()) {
            return platform::FsStatus::fail(err);
        }
    }
    if (fail_next_copy) {
        fail_next_copy = false;
        return platform::FsStatus::fail("Simulated backup copy I/O failure");
    }
    auto st = PosixFileSystem::copy_file_sync(src, dst);
    if (st.ok && on_op) on_op("copy", src, dst);
    return st;
}

platform::FsStatus FaultInjectingFileSystem::rename_file(const std::string& from,
                                                         const std::string& to) {
    if (force_read_only) {
        return platform::FsStatus::fail("Simulated read-only filesystem");
    }
    rename_call_count++;
    if (should_fail_rename) {
        std::string err = should_fail_rename(from, to);
        if (!err.empty()) {
            return platform::FsStatus::fail(err);
        }
    }
    if (fail_next_rename || (fail_rename_on_call > 0 && rename_call_count == fail_rename_on_call)) {
        fail_next_rename = false;
        return platform::FsStatus::fail("Simulated rename failure");
    }
    auto st = PosixFileSystem::rename_file(from, to);
    if (st.ok && on_op) on_op("rename", from, to);
    return st;
}

platform::FsStatus FaultInjectingFileSystem::remove_file(const std::string& path) {
    if (force_read_only) {
        return platform::FsStatus::fail("Simulated read-only filesystem");
    }
    if (should_fail_remove) {
        std::string err = should_fail_remove(path);
        if (!err.empty()) {
            return platform::FsStatus::fail(err);
        }
    }
    auto st = PosixFileSystem::remove_file(path);
    if (st.ok && on_op) on_op("remove", path, "");
    return st;
}

std::optional<uint64_t> FaultInjectingFileSystem::free_space_bytes(const std::string& path) const {
    if (override_free_space.has_value()) {
        return override_free_space;
    }
    return PosixFileSystem::free_space_bytes(path);
}

bool FaultInjectingFileSystem::is_writable_directory(const std::string& path) {
    if (force_read_only) return false;
    return PosixFileSystem::is_writable_directory(path);
}

} // namespace nshb::test
