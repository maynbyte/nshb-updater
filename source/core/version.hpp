#pragma once

#include "core/types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

struct ParsedNumericVersion {
    std::vector<uint64_t> segments;
    std::string suffix; // non-empty if trailing prerelease/build suffix exists
};

struct ParsedDateVersion {
    int year = 0;
    int month = 0;
    int day = 0;
};

std::optional<ParsedNumericVersion> parse_numeric_version(const std::string& raw);
std::optional<ParsedDateVersion> parse_date_version(const std::string& raw, VersionFormat fmt);

// Compare local and remote version strings using the catalog's declared VersionFormat.
// Never guesses ordering when either side is unparseable or ambiguous.
VersionCompareResult compare_versions(const std::string& local_raw,
                                      const std::string& remote_raw,
                                      VersionFormat fmt,
                                      std::string* reason_out = nullptr);

} // namespace nshb::core
