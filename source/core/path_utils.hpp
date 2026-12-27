#pragma once

#include <string>

namespace nshb::core {

// ASCII lowercase helper for FAT32 case-insensitive SD path comparisons.
std::string to_lower_ascii(const std::string& input);

// Normalize slashes ('\\' -> '/'), collapse duplicate '/', strip trailing '/'.
std::string normalize_slashes(const std::string& path);

// Returns false if path contains '..', NUL bytes, or unsafe traversal segments.
bool is_safe_relative_path(const std::string& rel_path);

// Case-insensitive comparison key for SD card paths.
std::string make_sd_path_key(const std::string& path);

// Extract basename (filename after last '/').
std::string path_basename(const std::string& path);

// Extract parent directory (everything before last '/').
std::string path_dirname(const std::string& path);

// Join two path segments cleanly without duplicating slashes.
std::string path_join(const std::string& base, const std::string& child);

// Strip a known root prefix (e.g. "sdmc:/" or "/tmp/sd/") to yield a relative SD path like "switch/ftpd.nro".
std::string make_relative_to_root(const std::string& root, const std::string& full_path);

// Check case-insensitive ".nro" extension.
bool has_nro_extension(const std::string& path);

// Sanitize untrusted plain text (e.g. release notes) by stripping unsafe control characters.
std::string sanitize_plain_text(const std::string& input, size_t max_len = 8192);

} // namespace nshb::core
