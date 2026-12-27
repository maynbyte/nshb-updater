#include "core/scanner.hpp"

#include "core/nro_parser.hpp"
#include "core/path_utils.hpp"
#include "core/sha256.hpp"

#include <algorithm>
#include <map>

namespace nshb::core {

namespace {

bool has_excluded_prefix(const std::string& rel_key,
                         const std::vector<std::string>& excluded_prefixes) {
    for (const auto& pref : excluded_prefixes) {
        std::string p = make_sd_path_key(pref);
        if (p.empty()) continue;
        if (rel_key == p) return true;
        if (rel_key.size() > p.size() &&
            rel_key.rfind(p, 0) == 0 &&
            rel_key[p.size()] == '/') {
            return true;
        }
    }
    return false;
}

} // namespace

bool compute_file_sha256(const platform::IFileSystem& fs,
                         const std::string& path,
                         std::string& out_hex,
                         std::string* error_out) {
    Sha256 hasher;
    auto st = fs.read_stream(path, [&](const uint8_t* data, size_t len) -> bool {
        hasher.update(data, len);
        return true;
    });
    if (!st.ok) {
        if (error_out) *error_out = st.error;
        return false;
    }
    out_hex = hasher.finalize_hex();
    return true;
}

ScanResult scan_installed_nros(const platform::IFileSystem& fs,
                               const ScanOptions& opts,
                               const ScanProgressCallback& on_entry) {
    ScanResult result;
    const std::string switch_root = path_join(opts.sd_root, opts.switch_subdir);
    const std::string self_key = opts.self_executable_path.empty()
        ? ""
        : make_sd_path_key(make_relative_to_root(opts.sd_root, opts.self_executable_path));

    if (!fs.exists(switch_root) || !fs.is_directory(switch_root)) {
        result.incomplete = true;
        result.warnings.push_back("Switch directory not found: " + switch_root);
        return result;
    }

    struct WorkDir {
        std::string full_path;
        int depth;
    };
    std::vector<WorkDir> stack;
    stack.push_back({switch_root, 0});

    // Track case-folded keys to detect aliases / case collisions
    std::map<std::string, std::vector<size_t>> key_to_indices;

    while (!stack.empty()) {
        WorkDir cur = stack.back();
        stack.pop_back();

        if (cur.depth > opts.max_depth) {
            result.incomplete = true;
            result.warnings.push_back("Maximum scan depth reached at: " + cur.full_path);
            continue;
        }

        result.directories_visited++;
        std::vector<platform::DirEntry> children;
        auto st = fs.list_directory(cur.full_path, children);
        if (!st.ok) {
            result.incomplete = true;
            result.warnings.push_back("Unable to list directory " + cur.full_path + ": " + st.error);
            continue;
        }

        // Deterministic sort order by case-folded name, then exact name
        std::sort(children.begin(), children.end(),
                  [](const platform::DirEntry& a, const platform::DirEntry& b) {
                      std::string la = to_lower_ascii(a.name);
                      std::string lb = to_lower_ascii(b.name);
                      if (la != lb) return la < lb;
                      return a.name < b.name;
                  });

        for (const auto& child : children) {
            if (child.name == "." || child.name == "..") continue;

            const std::string child_full = path_join(cur.full_path, child.name);
            const std::string rel = make_relative_to_root(opts.sd_root, child_full);
            if (!is_safe_relative_path(rel)) {
                result.incomplete = true;
                result.warnings.push_back("Skipped unsafe path: " + child_full);
                continue;
            }
            const std::string rel_key = make_sd_path_key(rel);

            // Reject symlinks / aliases
            if (child.is_symlink || fs.is_symlink(child_full)) {
                result.incomplete = true;
                result.warnings.push_back("Rejected symlink/alias path: " + rel);
                continue;
            }

            // Exclude updater's own data, staging, backup, and self folders
            if (has_excluded_prefix(rel_key, opts.excluded_rel_prefixes)) {
                continue;
            }
            if (!self_key.empty() && rel_key == self_key) {
                continue;
            }

            if (child.is_directory) {
                if (cur.depth + 1 > opts.max_depth) {
                    result.incomplete = true;
                    result.warnings.push_back("Skipped directory beyond max depth: " + rel);
                    continue;
                }
                stack.push_back({child_full, cur.depth + 1});
                continue;
            }

            if (!child.is_regular_file || !has_nro_extension(child.name)) {
                continue;
            }

            if (result.files_inspected >= opts.max_entries) {
                result.incomplete = true;
                result.warnings.push_back("Maximum scanned NRO entry limit reached (" +
                                          std::to_string(opts.max_entries) + ")");
                return result;
            }

            result.files_inspected++;

            InstalledEntry entry;
            entry.original_path = child_full;
            entry.relative_path = rel;
            entry.normalized_key = rel_key;
            entry.filename = child.name;

            auto sz = fs.file_size(child_full);
            entry.file_size = sz.value_or(0);

            NroParseOptions parse_opts;
            parse_opts.max_nacp_size = opts.max_nacp_size;
            entry.metadata = parse_nro_file(fs, child_full, parse_opts);

            if (!entry.metadata.valid_nro) {
                entry.scan_status = ScanStatus::InvalidFile;
                entry.scan_note = entry.metadata.error_reason;
            } else if (!entry.metadata.has_nacp || entry.metadata.display_version.empty()) {
                entry.scan_status = ScanStatus::UnknownVersion;
                entry.scan_note = entry.metadata.has_nacp
                    ? "NACP display version is empty"
                    : "NRO has no embedded NACP metadata";
            } else {
                entry.scan_status = ScanStatus::Valid;
            }

            if (opts.compute_sha256 && entry.metadata.valid_nro) {
                std::string digest;
                if (compute_file_sha256(fs, child_full, digest)) {
                    entry.sha256 = std::move(digest);
                }
            }

            size_t idx = result.entries.size();
            result.entries.push_back(std::move(entry));
            key_to_indices[rel_key].push_back(idx);

            if (on_entry) {
                on_entry(result.entries.back());
            }
        }
    }

    // Flag any case-insensitive SD path collisions (e.g. FTPD.nro and ftpd.nro in same folder)
    for (const auto& kv : key_to_indices) {
        if (kv.second.size() > 1) {
            result.incomplete = true;
            result.warnings.push_back("Case-insensitive path collision detected for: " + kv.first);
            for (size_t idx : kv.second) {
                result.entries[idx].scan_status = ScanStatus::PathCollision;
                result.entries[idx].scan_note = "Case-insensitive SD path collision";
            }
        }
    }

    // Stable sort by display title / filename / path for consistent UI presentation
    std::sort(result.entries.begin(), result.entries.end(),
              [](const InstalledEntry& a, const InstalledEntry& b) {
                  std::string na = to_lower_ascii(a.metadata.title.empty() ? a.filename : a.metadata.title);
                  std::string nb = to_lower_ascii(b.metadata.title.empty() ? b.filename : b.metadata.title);
                  if (na != nb) return na < nb;
                  return a.normalized_key < b.normalized_key;
              });

    return result;
}

} // namespace nshb::core
