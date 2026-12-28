#include "core/nro_parser.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace nshb::core {

namespace {

constexpr uint32_t kNroHeaderTotalSize = 0x80;    // NroStart (0x10) + NroHeader (0x70)
constexpr uint32_t kNroMagic = 0x304F524EU;       // "NRO0" little-endian
constexpr uint32_t kAssetHeaderSize = 0x38;       // NroAssetHeader size
constexpr uint32_t kAssetMagic = 0x54455341U;     // "ASET" little-endian
constexpr uint64_t kMinNacpSize = 0x3070;         // Covers language entries + display_version at 0x3060..0x3070
constexpr uint64_t kStandardNacpSize = 0x4000;    // Official NacpStruct size
constexpr size_t kNacpLangEntryCount = 16;
constexpr size_t kNacpLangEntrySize = 0x300;
constexpr size_t kNacpTitleOffset = 0x000;
constexpr size_t kNacpTitleLen = 0x200;
constexpr size_t kNacpAuthorOffset = 0x200;
constexpr size_t kNacpAuthorLen = 0x100;
constexpr size_t kNacpDisplayVersionOffset = 0x3060;
constexpr size_t kNacpDisplayVersionLen = 0x10;

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_le64(const uint8_t* p) {
    return static_cast<uint64_t>(read_le32(p)) |
           (static_cast<uint64_t>(read_le32(p + 4)) << 32);
}

std::string extract_cstr_bounded(const uint8_t* data, size_t max_len) {
    size_t len = 0;
    while (len < max_len && data[len] != '\0') {
        ++len;
    }
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = data[i];
        if (c >= 0x20U && c != 0x7FU) {
            out.push_back(static_cast<char>(c));
        }
    }
    // Trim trailing spaces
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0FU]);
        out.push_back(kHex[data[i] & 0x0FU]);
    }
    return out;
}

} // namespace

NroMetadata parse_nro_file(const platform::IFileSystem& fs,
                           const std::string& path,
                           const NroParseOptions& opts) {
    NroMetadata meta;
    auto size_opt = fs.file_size(path);
    if (!size_opt.has_value()) {
        meta.error_reason = "Unable to stat file";
        return meta;
    }
    meta.file_size = *size_opt;
    if (meta.file_size < kNroHeaderTotalSize) {
        meta.error_reason = "File smaller than NRO header (128 bytes)";
        return meta;
    }

    std::vector<uint8_t> hdr;
    auto st = fs.read_file_range(path, 0, kNroHeaderTotalSize, hdr);
    if (!st.ok || hdr.size() < kNroHeaderTotalSize) {
        meta.error_reason = "Failed to read NRO header: " + st.error;
        return meta;
    }

    uint32_t magic = read_le32(hdr.data() + 0x10);
    if (magic != kNroMagic) {
        meta.error_reason = "Invalid NRO magic (expected NRO0)";
        return meta;
    }

    uint32_t nro_size = read_le32(hdr.data() + 0x18);
    if (nro_size < kNroHeaderTotalSize || static_cast<uint64_t>(nro_size) > meta.file_size) {
        meta.error_reason = "NRO header size field out of file bounds";
        return meta;
    }

    // Validate the 3 segment headers (.text, .ro, .data) at 0x20, 0x28, 0x30
    for (int i = 0; i < 3; ++i) {
        uint32_t seg_off = read_le32(hdr.data() + 0x20 + i * 8);
        uint32_t seg_sz = read_le32(hdr.data() + 0x24 + i * 8);
        if (seg_off > nro_size || seg_sz > nro_size - seg_off) {
            meta.error_reason = "NRO segment header offset/size exceeds NRO size";
            return meta;
        }
    }

    meta.nro_size = nro_size;
    meta.build_id_hex = bytes_to_hex(hdr.data() + 0x40, 32);

    // Check optional ASET section at offset nro_size
    uint64_t trailing = meta.file_size - static_cast<uint64_t>(nro_size);
    if (trailing == 0) {
        meta.valid_nro = true;
        return meta;
    }

    if (trailing < kAssetHeaderSize) {
        meta.error_reason = "Truncated trailing asset header after NRO payload";
        return meta;
    }

    std::vector<uint8_t> aset;
    st = fs.read_file_range(path, static_cast<uint64_t>(nro_size), kAssetHeaderSize, aset);
    if (!st.ok || aset.size() < kAssetHeaderSize) {
        meta.error_reason = "Failed to read ASET header: " + st.error;
        return meta;
    }

    uint32_t aset_magic = read_le32(aset.data() + 0x00);
    if (aset_magic != kAssetMagic) {
        meta.error_reason = "Invalid asset section magic (expected ASET)";
        return meta;
    }

    meta.has_asset_section = true;

    // Validate icon, nacp, romfs section bounds (all offsets relative to nro_size)
    uint64_t icon_off = read_le64(aset.data() + 0x08);
    uint64_t icon_sz = read_le64(aset.data() + 0x10);
    uint64_t nacp_off = read_le64(aset.data() + 0x18);
    uint64_t nacp_sz = read_le64(aset.data() + 0x20);
    uint64_t romfs_off = read_le64(aset.data() + 0x28);
    uint64_t romfs_sz = read_le64(aset.data() + 0x30);

    auto valid_section = [&](uint64_t off, uint64_t sz) -> bool {
        if (sz == 0) return true;
        if (off < kAssetHeaderSize) return false;
        if (off > trailing) return false;
        if (sz > trailing - off) return false;
        return true;
    };

    if (!valid_section(icon_off, icon_sz)) {
        meta.error_reason = "ASET icon section offset/size out of bounds";
        return meta;
    }
    if (icon_sz > 0 && icon_sz <= 512ULL * 1024ULL) {
        meta.icon_offset = static_cast<uint64_t>(nro_size) + icon_off;
        meta.icon_size = icon_sz;
    }
    if (!valid_section(nacp_off, nacp_sz)) {
        meta.error_reason = "ASET NACP section offset/size out of bounds";
        return meta;
    }
    if (!valid_section(romfs_off, romfs_sz)) {
        meta.error_reason = "ASET RomFS section offset/size out of bounds";
        return meta;
    }

    if (nacp_sz > 0) {
        if (nacp_sz < kMinNacpSize) {
            meta.error_reason = "NACP section too small to contain metadata";
            return meta;
        }
        if (nacp_sz > opts.max_nacp_size) {
            meta.error_reason = "NACP section exceeds metadata size limit";
            return meta;
        }

        uint64_t read_len = std::min(nacp_sz, kStandardNacpSize);
        std::vector<uint8_t> nacp;
        st = fs.read_file_range(path,
                                static_cast<uint64_t>(nro_size) + nacp_off,
                                static_cast<size_t>(read_len),
                                nacp);
        if (!st.ok || nacp.size() < kMinNacpSize) {
            meta.error_reason = "Failed to read NACP section: " + st.error;
            return meta;
        }

        meta.has_nacp = true;
        for (size_t i = 0; i < kNacpLangEntryCount; ++i) {
            size_t base = i * kNacpLangEntrySize;
            std::string t = extract_cstr_bounded(nacp.data() + base + kNacpTitleOffset, kNacpTitleLen);
            std::string a = extract_cstr_bounded(nacp.data() + base + kNacpAuthorOffset, kNacpAuthorLen);
            if (!t.empty() || !a.empty()) {
                meta.title = std::move(t);
                meta.author = std::move(a);
                break;
            }
        }
        meta.display_version = extract_cstr_bounded(
            nacp.data() + kNacpDisplayVersionOffset, kNacpDisplayVersionLen);
    }

    meta.valid_nro = true;
    return meta;
}

} // namespace nshb::core
