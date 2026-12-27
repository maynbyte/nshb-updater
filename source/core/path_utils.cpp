#include "core/path_utils.hpp"

#include <algorithm>
#include <cctype>

namespace nshb::core {

std::string to_lower_ascii(const std::string& input) {
    std::string out = input;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string normalize_slashes(const std::string& path) {
    std::string out;
    out.reserve(path.size());
    bool prev_slash = false;
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        if (c == '\\') c = '/';
        if (c == '/') {
            if (!prev_slash) {
                out.push_back('/');
                prev_slash = true;
            }
        } else {
            out.push_back(c);
            prev_slash = false;
        }
    }
    // Preserve root "/" or "sdmc:/"
    while (out.size() > 1 && out.back() == '/') {
        if (out.size() >= 2 && out[out.size() - 2] == ':') {
            break;
        }
        out.pop_back();
    }
    return out;
}

bool is_safe_relative_path(const std::string& rel_path) {
    if (rel_path.empty()) return false;
    for (char c : rel_path) {
        if (c == '\0' || c == '\r' || c == '\n') return false;
    }
    std::string norm = normalize_slashes(rel_path);
    if (norm.empty() || norm[0] == '/' || norm.find(':') != std::string::npos) {
        return false;
    }
    size_t start = 0;
    while (start <= norm.size()) {
        size_t slash = norm.find('/', start);
        std::string seg = (slash == std::string::npos)
            ? norm.substr(start)
            : norm.substr(start, slash - start);
        if (seg == ".." || seg == ".") {
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

std::string make_sd_path_key(const std::string& path) {
    std::string norm = normalize_slashes(path);
    std::string lower = to_lower_ascii(norm);
    // Strip leading "sdmc:/" or leading "/" for canonical key comparison
    const std::string sdmc_prefix = "sdmc:/";
    if (lower.rfind(sdmc_prefix, 0) == 0) {
        lower = lower.substr(sdmc_prefix.size());
    }
    while (!lower.empty() && lower.front() == '/') {
        lower.erase(lower.begin());
    }
    return lower;
}

std::string path_basename(const std::string& path) {
    std::string norm = normalize_slashes(path);
    size_t pos = norm.rfind('/');
    if (pos == std::string::npos) {
        size_t colon = norm.rfind(':');
        return colon == std::string::npos ? norm : norm.substr(colon + 1);
    }
    return norm.substr(pos + 1);
}

std::string path_dirname(const std::string& path) {
    std::string norm = normalize_slashes(path);
    size_t pos = norm.rfind('/');
    if (pos == std::string::npos) return "";
    if (pos == 0) return "/";
    if (pos > 0 && norm[pos - 1] == ':') return norm.substr(0, pos + 1);
    return norm.substr(0, pos);
}

std::string path_join(const std::string& base, const std::string& child) {
    if (base.empty()) return normalize_slashes(child);
    if (child.empty()) return normalize_slashes(base);
    std::string b = normalize_slashes(base);
    std::string c = normalize_slashes(child);
    while (!c.empty() && c.front() == '/') c.erase(c.begin());
    if (b.back() == '/') return b + c;
    return b + "/" + c;
}

std::string make_relative_to_root(const std::string& root, const std::string& full_path) {
    std::string r = normalize_slashes(root);
    std::string f = normalize_slashes(full_path);
    if (r.empty()) return f;

    std::string r_low = to_lower_ascii(r);
    std::string f_low = to_lower_ascii(f);

    if (r_low.back() != '/') r_low.push_back('/');
    if (f_low.rfind(r_low, 0) == 0) {
        return f.substr(r_low.size());
    }
    if (r_low.size() > 1 && r_low.substr(0, r_low.size() - 1) == f_low) {
        return "";
    }
    return f;
}

bool has_nro_extension(const std::string& path) {
    if (path.size() < 4) return false;
    std::string tail = to_lower_ascii(path.substr(path.size() - 4));
    return tail == ".nro";
}

std::string sanitize_plain_text(const std::string& input, size_t max_len) {
    std::string out;
    out.reserve(std::min(input.size(), max_len));
    for (unsigned char c : input) {
        if (out.size() >= max_len) break;
        if (c == '\r') continue;
        if (c == '\n' || c == '\t') {
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20U && c != 0x7FU) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

} // namespace nshb::core
