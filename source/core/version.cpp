#include "core/version.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

namespace nshb::core {

namespace {

std::string trim_ws(const std::string& in) {
    size_t b = 0;
    while (b < in.size() && std::isspace(static_cast<unsigned char>(in[b]))) ++b;
    size_t e = in.size();
    while (e > b && std::isspace(static_cast<unsigned char>(in[e - 1]))) --e;
    return in.substr(b, e - b);
}

bool is_leap_year(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int days_in_month(int y, int m) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year(y)) return 29;
    return kDays[m - 1];
}

bool parse_uint_exact(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        uint64_t d = static_cast<uint64_t>(c - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) return false;
        v = v * 10ULL + d;
    }
    out = v;
    return true;
}

} // namespace

std::optional<ParsedNumericVersion> parse_numeric_version(const std::string& raw) {
    std::string s = trim_ws(raw);
    if (s.empty()) return std::nullopt;
    if (s[0] == 'v' || s[0] == 'V') {
        s.erase(s.begin());
    }
    if (s.empty()) return std::nullopt;

    // Separate optional suffix after '-' or '+'
    std::string core_part = s;
    std::string suffix;
    size_t sep = s.find_first_of("-+");
    if (sep != std::string::npos) {
        core_part = s.substr(0, sep);
        suffix = s.substr(sep);
    }
    if (core_part.empty()) return std::nullopt;

    ParsedNumericVersion res;
    res.suffix = suffix;

    size_t start = 0;
    while (start <= core_part.size()) {
        size_t dot = core_part.find('.', start);
        std::string seg = (dot == std::string::npos)
            ? core_part.substr(start)
            : core_part.substr(start, dot - start);
        uint64_t num = 0;
        if (!parse_uint_exact(seg, num)) {
            return std::nullopt;
        }
        res.segments.push_back(num);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }

    if (res.segments.empty() || res.segments.size() > 8) {
        return std::nullopt;
    }
    return res;
}

std::optional<ParsedDateVersion> parse_date_version(const std::string& raw, VersionFormat fmt) {
    if (fmt != VersionFormat::DateMDY &&
        fmt != VersionFormat::DateYMD &&
        fmt != VersionFormat::DateDMY) {
        return std::nullopt;
    }

    std::string s = trim_ws(raw);
    if (s.empty()) return std::nullopt;

    // Accept '/', '-', or '.' as consistent separator (must use one consistent delimiter across all 3 parts)
    char delim = '\0';
    for (char c : s) {
        if (c == '/' || c == '-' || c == '.') {
            delim = c;
            break;
        }
    }
    if (delim == '\0') return std::nullopt;

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find(delim, start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }

    if (parts.size() != 3) return std::nullopt;

    uint64_t a = 0, b = 0, c = 0;
    if (!parse_uint_exact(parts[0], a) ||
        !parse_uint_exact(parts[1], b) ||
        !parse_uint_exact(parts[2], c)) {
        return std::nullopt;
    }

    int year = 0, month = 0, day = 0;
    if (fmt == VersionFormat::DateMDY) {
        // Require 4-digit year to avoid ambiguous YY/MM/DD vs MM/DD/YY
        if (parts[2].size() != 4) return std::nullopt;
        month = static_cast<int>(a);
        day = static_cast<int>(b);
        year = static_cast<int>(c);
    } else if (fmt == VersionFormat::DateYMD) {
        if (parts[0].size() != 4) return std::nullopt;
        year = static_cast<int>(a);
        month = static_cast<int>(b);
        day = static_cast<int>(c);
    } else if (fmt == VersionFormat::DateDMY) {
        if (parts[2].size() != 4) return std::nullopt;
        day = static_cast<int>(a);
        month = static_cast<int>(b);
        year = static_cast<int>(c);
    }

    if (year < 2017 || year > 2100) return std::nullopt;
    if (month < 1 || month > 12) return std::nullopt;
    if (day < 1 || day > days_in_month(year, month)) return std::nullopt;

    return ParsedDateVersion{year, month, day};
}

VersionCompareResult compare_versions(const std::string& local_raw,
                                      const std::string& remote_raw,
                                      VersionFormat fmt,
                                      std::string* reason_out) {
    auto set_reason = [&](const std::string& r) {
        if (reason_out) *reason_out = r;
    };

    if (trim_ws(local_raw).empty()) {
        set_reason("Local version is unknown");
        return VersionCompareResult::Uncertain;
    }
    if (trim_ws(remote_raw).empty()) {
        set_reason("Remote version is empty");
        return VersionCompareResult::Uncertain;
    }

    if (fmt == VersionFormat::Numeric) {
        auto lv = parse_numeric_version(local_raw);
        auto rv = parse_numeric_version(remote_raw);
        if (!lv.has_value() || !rv.has_value()) {
            set_reason("Version format does not match numeric rule ('" + local_raw + "' vs '" + remote_raw + "')");
            return VersionCompareResult::Uncertain;
        }
        // If either side has a non-numeric suffix (e.g. -rc1, -dirty, -mod) and numeric parts are equal,
        // treat ordering as uncertain so we never guess on custom/prerelease suffixes.
        size_t max_len = std::max(lv->segments.size(), rv->segments.size());
        for (size_t i = 0; i < max_len; ++i) {
            uint64_t ls = i < lv->segments.size() ? lv->segments[i] : 0;
            uint64_t rs = i < rv->segments.size() ? rv->segments[i] : 0;
            if (ls < rs) {
                if (!lv->suffix.empty() || !rv->suffix.empty()) {
                    set_reason("Version suffix present; review required");
                    return VersionCompareResult::Uncertain;
                }
                return VersionCompareResult::RemoteNewer;
            }
            if (ls > rs) {
                return VersionCompareResult::LocalNewer;
            }
        }
        if (!lv->suffix.empty() || !rv->suffix.empty()) {
            if (lv->suffix == rv->suffix) {
                return VersionCompareResult::Equal;
            }
            set_reason("Version suffixes differ; ordering uncertain");
            return VersionCompareResult::Uncertain;
        }
        return VersionCompareResult::Equal;
    }

    if (fmt == VersionFormat::DateMDY || fmt == VersionFormat::DateYMD || fmt == VersionFormat::DateDMY) {
        auto ld = parse_date_version(local_raw, fmt);
        auto rd = parse_date_version(remote_raw, fmt);
        if (!ld.has_value() || !rd.has_value()) {
            set_reason("Date version format mismatch ('" + local_raw + "' vs '" + remote_raw + "')");
            return VersionCompareResult::Uncertain;
        }
        auto tuple_l = std::make_tuple(ld->year, ld->month, ld->day);
        auto tuple_r = std::make_tuple(rd->year, rd->month, rd->day);
        if (tuple_l < tuple_r) return VersionCompareResult::RemoteNewer;
        if (tuple_l > tuple_r) return VersionCompareResult::LocalNewer;
        return VersionCompareResult::Equal;
    }

    set_reason("Unsupported or unknown version format");
    return VersionCompareResult::Uncertain;
}

} // namespace nshb::core
