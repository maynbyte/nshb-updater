#pragma once

#include "core/types.hpp"
#include "platform/fs_interface.hpp"

#include <functional>
#include <string>
#include <vector>

namespace nshb::core {

struct ScanOptions {
    std::string sd_root = "sdmc:/";
    std::string switch_subdir = "switch";
    std::string self_executable_path; // Running NRO path from argv[0], excluded from scan
    std::vector<std::string> excluded_rel_prefixes = {
        "config/nshb-updater",
        "switch/nshb-updater",
    };
    int max_depth = 4;
    int max_entries = 512;
    uint64_t max_nacp_size = 64ULL * 1024ULL;
    bool compute_sha256 = false; // Can be enabled or computed lazily for matched candidates
};

using ScanProgressCallback = std::function<void(const InstalledEntry&)>;

// Read-only SD scanner for loose and nested NROs under <sd_root>/<switch_subdir>.
// Never modifies any file or directory in the scanned tree.
ScanResult scan_installed_nros(const platform::IFileSystem& fs,
                               const ScanOptions& opts,
                               const ScanProgressCallback& on_entry = nullptr);

// Compute SHA-256 hex digest of a file via streaming reads.
bool compute_file_sha256(const platform::IFileSystem& fs,
                         const std::string& path,
                         std::string& out_hex,
                         std::string* error_out = nullptr);

} // namespace nshb::core
