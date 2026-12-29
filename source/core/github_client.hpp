#pragma once

#include "core/types.hpp"
#include "platform/clock_interface.hpp"
#include "platform/http_interface.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

struct AssetMatchResult {
    bool ok = false;
    ReleaseAsset asset;
    std::string expected_sha256;
    std::string digest_source; // "github_api" or "catalog_pin"
    std::string reason;
};

struct ReleaseCheckSummary {
    int repos_requested = 0;
    int repos_fresh = 0;
    int repos_cached = 0;
    int repos_failed = 0;
    int repos_rate_limited = 0;
    std::vector<std::string> errors;
};

// Parse GitHub GET /repos/{owner}/{repo}/releases/latest JSON into CachedRelease.
// Rejects drafts, prereleases, and malformed payloads. Treats release notes as plain text.
bool parse_github_release_json(const std::string& repo_key,
                               const std::string& json_body,
                               int64_t now_epoch,
                               CachedRelease& out,
                               std::string* error_out = nullptr);

// Match one exact reviewed asset from a CachedRelease against a CatalogEntry's asset rule.
// Rejects source archives, ambiguous matches, wrong package types, and size-limit violations.
AssetMatchResult match_release_asset(const CatalogEntry& entry, const CachedRelease& release);

// Evaluate whether cached release metadata is fresh and valid for starting a new install.
// Rejects missing, future (clock rollback), expired (age >= lifetime), stale, failed, or unresolved rate-limited metadata.
struct FreshnessResult {
    bool fresh = false;
    ReleaseCheckStatus effective_status = ReleaseCheckStatus::Unchecked;
    std::string reason;
};
FreshnessResult check_release_freshness(const CachedRelease& release,
                                        int64_t now_epoch,
                                        int64_t cache_lifetime_seconds);

// Returns the approved HTTPS download hosts for GitHub releases.
std::vector<std::string> approved_github_download_hosts();

class GitHubReleaseChecker {
public:
    GitHubReleaseChecker(platform::IHttpClient& http, const platform::IClock& clock);

    // Fetch latest release for each unique catalog repository present in the matched inventory.
    // Never sends SD paths, inventory lists, console IDs, or GitHub tokens.
    ReleaseCheckSummary check_repositories(const std::vector<CatalogEntry>& entries_to_check,
                                           std::map<std::string, CachedRelease>& cache,
                                           int64_t cache_lifetime_seconds,
                                           bool force_refresh);

private:
    platform::IHttpClient& http_;
    const platform::IClock& clock_;
};

} // namespace nshb::core
