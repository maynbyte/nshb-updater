#pragma once

#include "core/types.hpp"
#include "platform/fs_interface.hpp"

#include <string>

namespace nshb::core {

struct NroParseOptions {
    uint64_t max_nacp_size = 64ULL * 1024ULL;
};

// Parse NRO header, optional ASET header, and NACP title/author/display_version
// without executing any code and with full offset/bounds validation.
NroMetadata parse_nro_file(const platform::IFileSystem& fs,
                           const std::string& path,
                           const NroParseOptions& opts = {});

} // namespace nshb::core
