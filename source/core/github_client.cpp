#include "core/github_client.hpp"

#include "core/json.hpp"
#include "core/path_utils.hpp"
#include "core/sha256.hpp"

#include <cstdlib>
#include <set>

namespace nshb::core {

namespace {

bool is_source_archive_name(const std::string& name) {
    std::string low = to_lower_ascii(name);
    return (low.size() >= 7 && low.compare(low.size() - 7, 7, ".tar.gz") == 0) ||
           (low.size() >= 4 && low.compare(low.size() - 4, 4, ".tgz") == 0) ||
           (low.size() >= 7 && low.compare(low.size() - 7, 7, ".tar.xz") == 0);
}

bool parse_int64_header(const std::map<std::string, std::string>& headers,
                        const std::string& key,
                        int64_t& out) {
    auto it = headers.find(key);
    if (it == headers.end() || it->second.empty()) return false;
    char* endp = nullptr;
    long long v = std::strtoll(it->second.c_str(), &endp, 10);
    if (!endp || *endp != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

} // namespace

std::vector<std::string> approved_github_download_hosts() {
    return {
        "api.github.com",
        "github.com",
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com",
        "github-releases.githubusercontent.com",
    };
}

bool parse_github_release_json(const std::string& repo_key,
                               const std::string& json_body,
                               int64_t now_epoch,
                               CachedRelease& out,
                               std::string* error_out) {
    auto fail = [&](const std::string& msg) {
        if (error_out) *error_out = msg;
        return false;
    };

    auto parsed = parse_json(json_body);
    if (!parsed.ok || !parsed.value.is_object()) {
        return fail("Invalid GitHub release JSON: " + parsed.error);
    }

    const auto& obj = parsed.value;
    bool is_draft = obj.get("draft") && obj.get("draft")->as_bool(false);
    bool is_prerelease = obj.get("prerelease") && obj.get("prerelease")->as_bool(false);
    if (is_draft) {
        return fail("Release is marked as draft and excluded");
    }
    if (is_prerelease) {
        return fail("Release is marked as prerelease and excluded");
    }

    const auto* id_val = obj.get("id");
    const auto* tag_val = obj.get("tag_name");
    if (!id_val || !id_val->is_int() || !tag_val || !tag_val->is_string() || tag_val->as_string().empty()) {
        return fail("Release JSON missing required id or tag_name");
    }

    CachedRelease rel;
    rel.repo_key = repo_key;
    rel.release_id = id_val->as_uint();
    rel.tag_name = sanitize_plain_text(tag_val->as_string(), 128);
    rel.release_name = obj.get("name") && obj.get("name")->is_string()
        ? sanitize_plain_text(obj.get("name")->as_string(), 256)
        : rel.tag_name;
    rel.html_url = obj.get("html_url") && obj.get("html_url")->is_string()
        ? sanitize_plain_text(obj.get("html_url")->as_string(), 512)
        : ("https://github.com/" + repo_key + "/releases");
    rel.body_plain = obj.get("body") && obj.get("body")->is_string()
        ? sanitize_plain_text(obj.get("body")->as_string(), 4096)
        : "";
    rel.published_at = obj.get("published_at") && obj.get("published_at")->is_string()
        ? sanitize_plain_text(obj.get("published_at")->as_string(), 64)
        : "";
    rel.is_draft = false;
    rel.is_prerelease = false;
    rel.checked_at_epoch = now_epoch;
    rel.last_attempt_epoch = now_epoch;
    rel.status = ReleaseCheckStatus::Fresh;

    if (const auto* assets = obj.get("assets"); assets && assets->is_array()) {
        for (const auto& a : assets->as_array()) {
            if (!a.is_object()) continue;
            ReleaseAsset ra;
            ra.asset_id = a.get("id") ? a.get("id")->as_uint(0) : 0;
            ra.name = a.get("name") ? a.get("name")->as_string_or("") : "";
            ra.size = a.get("size") ? a.get("size")->as_uint(0) : 0;
            ra.download_url = a.get("browser_download_url") ? a.get("browser_download_url")->as_string_or("") : "";
            if (const auto* dg = a.get("digest"); dg && dg->is_string()) {
                ra.sha256 = Sha256::normalize_hex_digest(dg->as_string());
            }
            if (!ra.name.empty() && !ra.download_url.empty()) {
                rel.assets.push_back(std::move(ra));
            }
        }
    }

    out = std::move(rel);
    return true;
}

FreshnessResult check_release_freshness(const CachedRelease& release,
                                        int64_t now_epoch,
                                        int64_t cache_lifetime_seconds) {
    FreshnessResult res;
    if (release.tag_name.empty()) {
        res.effective_status = release.status;
        res.reason = release.error_message.empty()
            ? "Release metadata has not been verified online"
            : release.error_message;
        return res;
    }

    if (release.status == ReleaseCheckStatus::RateLimited) {
        res.effective_status = ReleaseCheckStatus::RateLimited;
        res.reason = release.error_message.empty()
            ? "Release metadata is rate-limited; refresh online after backoff before installing"
            : ("Rate-limited: " + release.error_message);
        return res;
    }
    if (release.status == ReleaseCheckStatus::Stale) {
        res.effective_status = ReleaseCheckStatus::Stale;
        res.reason = release.error_message.empty()
            ? "Release metadata is stale; refresh online before installing"
            : ("Release metadata is stale (" + release.error_message + "); refresh online before installing");
        return res;
    }
    if (release.status == ReleaseCheckStatus::Failed ||
        release.status == ReleaseCheckStatus::Offline ||
        release.status == ReleaseCheckStatus::Unchecked) {
        res.effective_status = release.status;
        res.reason = release.error_message.empty()
            ? "Release metadata is not validated; refresh online before installing"
            : (to_string(release.status) + ": " + release.error_message);
        return res;
    }

    if (release.rate_limit_remaining == 0 && release.rate_limit_reset_epoch > now_epoch) {
        res.effective_status = ReleaseCheckStatus::RateLimited;
        res.reason = "GitHub API rate limit active; refresh online after reset before installing";
        return res;
    }

    if (release.checked_at_epoch <= 0 || now_epoch <= 0) {
        res.effective_status = ReleaseCheckStatus::Stale;
        res.reason = "Release metadata is missing a valid check timestamp; refresh online before installing";
        return res;
    }

    if (release.checked_at_epoch > now_epoch) {
        res.effective_status = ReleaseCheckStatus::Stale;
        res.reason = "Release check timestamp is in the future (clock rollback detected); refresh online before installing";
        return res;
    }

    if (release.last_attempt_epoch > release.checked_at_epoch) {
        res.effective_status = ReleaseCheckStatus::Stale;
        res.reason = release.error_message.empty()
            ? "Most recent refresh attempt did not succeed; refresh online before installing"
            : ("Most recent refresh attempt failed (" + release.error_message + "); refresh online before installing");
        return res;
    }

    if (cache_lifetime_seconds <= 0 || (now_epoch - release.checked_at_epoch) >= cache_lifetime_seconds) {
        res.effective_status = ReleaseCheckStatus::Stale;
        res.reason = "Cached release metadata expired; refresh online before installing";
        return res;
    }

    res.fresh = true;
    res.effective_status = (release.status == ReleaseCheckStatus::Fresh)
        ? ReleaseCheckStatus::Fresh
        : ReleaseCheckStatus::Cached;
    return res;
}

AssetMatchResult match_release_asset(const CatalogEntry& entry, const CachedRelease& release) {
    AssetMatchResult res;
    if (release.is_draft || release.is_prerelease) {
        res.reason = "Draft or prerelease excluded";
        return res;
    }

    std::vector<const ReleaseAsset*> matches;
    for (const auto& asset : release.assets) {
        if (is_source_archive_name(asset.name)) continue;

        if (entry.asset_rule.package_type == PackageType::Nro && !has_nro_extension(asset.name)) {
            continue;
        }
        if (asset.name == entry.asset_rule.exact_name) {
            matches.push_back(&asset);
        }
    }

    if (matches.empty()) {
        res.reason = "Expected asset '" + entry.asset_rule.exact_name + "' not found in release " + release.tag_name;
        return res;
    }
    if (matches.size() > 1) {
        res.reason = "Ambiguous release: multiple assets matched '" + entry.asset_rule.exact_name + "'";
        return res;
    }

    const ReleaseAsset& chosen = *matches[0];
    if (chosen.download_url.rfind("https://", 0) != 0) {
        res.reason = "Asset download URL is not HTTPS";
        return res;
    }
    if (chosen.size == 0) {
        res.reason = "Asset reported empty size (0 bytes)";
        return res;
    }
    if (chosen.size > entry.max_size_bytes) {
        res.reason = "Asset size (" + std::to_string(chosen.size) +
                     " bytes) exceeds catalog limit (" + std::to_string(entry.max_size_bytes) + " bytes)";
        return res;
    }

    res.ok = true;
    res.asset = chosen;

    // Require an expected SHA-256 from authenticated GitHub release metadata OR a reviewed pinned catalog value.
    if (!chosen.sha256.empty() && Sha256::is_valid_hex_digest(chosen.sha256)) {
        res.expected_sha256 = chosen.sha256;
        res.digest_source = "github_api";
    } else {
        auto pin = entry.pinned_release_digests.find(release.tag_name);
        if (pin != entry.pinned_release_digests.end() && Sha256::is_valid_hex_digest(pin->second)) {
            res.expected_sha256 = pin->second;
            res.digest_source = "catalog_pin";
        }
    }

    return res;
}

GitHubReleaseChecker::GitHubReleaseChecker(platform::IHttpClient& http, const platform::IClock& clock)
    : http_(http), clock_(clock) {}

ReleaseCheckSummary GitHubReleaseChecker::check_repositories(
    const std::vector<CatalogEntry>& entries_to_check,
    std::map<std::string, CachedRelease>& cache,
    int64_t cache_lifetime_seconds,
    bool force_refresh) {

    ReleaseCheckSummary summary;
    std::set<std::string> unique_repos;
    for (const auto& e : entries_to_check) {
        if (e.support_status == SupportStatus::SelfExcluded ||
            e.support_status == SupportStatus::Unsupported) {
            continue;
        }
        if (e.owner.empty() || e.repo.empty()) continue;
        unique_repos.insert(e.owner + "/" + e.repo);
    }

    const int64_t now = clock_.now_epoch_seconds();

    for (const auto& repo_key : unique_repos) {
        auto it = cache.find(repo_key);
        if (it != cache.end()) {
            // Respect active rate-limit backoff window even if refresh requested
            if (it->second.rate_limit_reset_epoch > now && it->second.rate_limit_remaining == 0) {
                it->second.status = ReleaseCheckStatus::RateLimited;
                it->second.last_attempt_epoch = now;
                summary.repos_rate_limited++;
                summary.errors.push_back(repo_key + ": rate-limited until epoch " +
                                         std::to_string(it->second.rate_limit_reset_epoch));
                continue;
            }
            if (!force_refresh &&
                check_release_freshness(it->second, now, cache_lifetime_seconds).fresh) {
                it->second.status = ReleaseCheckStatus::Cached;
                summary.repos_cached++;
                continue;
            }
        }

        summary.repos_requested++;

        platform::HttpRequest req;
        req.url = "https://api.github.com/repos/" + repo_key + "/releases/latest";
        req.headers["User-Agent"] = kAppUserAgent;
        req.headers["Accept"] = "application/vnd.github+json";
        req.headers["X-GitHub-Api-Version"] = kGitHubApiVersion;
        if (it != cache.end() && !it->second.etag.empty()) {
            req.headers["If-None-Match"] = it->second.etag;
        }
        req.require_https = true;
        req.verify_tls = true;
        req.max_redirects = 3;
        req.max_response_bytes = 2ULL * 1024ULL * 1024ULL;
        req.allowed_redirect_hosts = {"api.github.com"};

        platform::HttpResponse resp = http_.get_text(req);

        int64_t rl_remaining = -1;
        int64_t rl_reset = 0;
        int64_t retry_after = 0;
        parse_int64_header(resp.headers, "x-ratelimit-remaining", rl_remaining);
        parse_int64_header(resp.headers, "x-ratelimit-reset", rl_reset);
        parse_int64_header(resp.headers, "retry-after", retry_after);
        if (retry_after > 0) {
            rl_reset = std::max(rl_reset, now + retry_after);
        }

        auto mark_stale_or_failed = [&](ReleaseCheckStatus fail_status, const std::string& msg) {
            if (it != cache.end() && !it->second.tag_name.empty()) {
                it->second.status = (fail_status == ReleaseCheckStatus::RateLimited)
                    ? ReleaseCheckStatus::RateLimited
                    : ReleaseCheckStatus::Stale;
                it->second.last_attempt_epoch = now;
                it->second.error_message = msg;
                if (rl_remaining >= 0) it->second.rate_limit_remaining = static_cast<int>(rl_remaining);
                if (rl_reset > 0) it->second.rate_limit_reset_epoch = rl_reset;
            } else {
                CachedRelease empty;
                empty.repo_key = repo_key;
                empty.status = fail_status;
                empty.last_attempt_epoch = now;
                empty.error_message = msg;
                if (rl_remaining >= 0) empty.rate_limit_remaining = static_cast<int>(rl_remaining);
                if (rl_reset > 0) empty.rate_limit_reset_epoch = rl_reset;
                cache[repo_key] = std::move(empty);
            }
            if (fail_status == ReleaseCheckStatus::RateLimited) {
                summary.repos_rate_limited++;
            } else {
                summary.repos_failed++;
            }
            summary.errors.push_back(repo_key + ": " + msg);
        };

        if (!resp.transport_ok) {
            if (resp.tls_error) {
                mark_stale_or_failed(ReleaseCheckStatus::Failed,
                                     "TLS certificate verification failed: " + resp.error_message);
            } else if (resp.offline) {
                mark_stale_or_failed(ReleaseCheckStatus::Offline,
                                     "Offline or unreachable: " + resp.error_message);
            } else {
                mark_stale_or_failed(ReleaseCheckStatus::Failed,
                                     "Network error: " + resp.error_message);
            }
            continue;
        }

        if (resp.status_code == 304 && it != cache.end() && !it->second.tag_name.empty()) {
            it->second.checked_at_epoch = now;
            it->second.last_attempt_epoch = now;
            it->second.status = ReleaseCheckStatus::Fresh;
            it->second.error_message.clear();
            if (rl_remaining >= 0) {
                it->second.rate_limit_remaining = static_cast<int>(rl_remaining);
            } else if (it->second.rate_limit_remaining == 0) {
                it->second.rate_limit_remaining = -1;
            }
            if (rl_reset > 0) {
                it->second.rate_limit_reset_epoch = rl_reset;
            } else if (it->second.rate_limit_remaining != 0) {
                it->second.rate_limit_reset_epoch = 0;
            }
            summary.repos_fresh++;
            continue;
        }

        if (resp.status_code == 403 || resp.status_code == 429) {
            bool is_rate_limit = (resp.status_code == 429) || (rl_remaining == 0) || (retry_after > 0);
            if (is_rate_limit) {
                if (rl_reset <= now) rl_reset = now + 60;
                rl_remaining = 0;
                mark_stale_or_failed(ReleaseCheckStatus::RateLimited,
                                     "GitHub API rate limit exceeded; try again later");
            } else {
                mark_stale_or_failed(ReleaseCheckStatus::Failed,
                                     "GitHub API denied request (HTTP " + std::to_string(resp.status_code) + ")");
            }
            continue;
        }

        if (resp.status_code == 404) {
            mark_stale_or_failed(ReleaseCheckStatus::Failed,
                                 "No published latest release found (HTTP 404)");
            continue;
        }

        if (resp.status_code != 200) {
            mark_stale_or_failed(ReleaseCheckStatus::Failed,
                                 "Unexpected HTTP status " + std::to_string(resp.status_code));
            continue;
        }

        CachedRelease parsed_rel;
        std::string parse_err;
        if (!parse_github_release_json(repo_key, resp.body, now, parsed_rel, &parse_err)) {
            mark_stale_or_failed(ReleaseCheckStatus::Failed, parse_err);
            continue;
        }

        auto etag_it = resp.headers.find("etag");
        if (etag_it != resp.headers.end()) {
            parsed_rel.etag = etag_it->second;
        }
        if (rl_remaining >= 0) parsed_rel.rate_limit_remaining = static_cast<int>(rl_remaining);
        if (rl_reset > 0) parsed_rel.rate_limit_reset_epoch = rl_reset;

        cache[repo_key] = std::move(parsed_rel);
        summary.repos_fresh++;
    }

    return summary;
}

} // namespace nshb::core
