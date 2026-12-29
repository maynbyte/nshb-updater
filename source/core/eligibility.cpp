#include "core/eligibility.hpp"

#include "core/github_client.hpp"
#include "core/version.hpp"

#include <algorithm>

namespace nshb::core {

namespace {

bool is_app_ignored(const UserSettings& settings, const std::string& app_id) {
    if (app_id.empty()) return false;
    return std::find(settings.ignored_app_ids.begin(),
                     settings.ignored_app_ids.end(),
                     app_id) != settings.ignored_app_ids.end();
}

} // namespace

std::vector<EvaluatedApp> evaluate_inventory(const std::vector<InstalledEntry>& installed,
                                             const Catalog& catalog,
                                             const std::map<std::string, CachedRelease>& release_cache,
                                             const UserSettings& settings,
                                             int64_t now_epoch) {
    std::vector<EvaluatedApp> results;
    results.reserve(installed.size());

    for (const auto& entry : installed) {
        EvaluatedApp eval;
        eval.installed = entry;

        if (!entry.app_id.empty()) {
            eval.catalog_entry = catalog.find_by_app_id(entry.app_id);
        }

        if (entry.scan_status == ScanStatus::InvalidFile ||
            entry.scan_status == ScanStatus::PathCollision) {
            eval.eligibility = EligibilityStatus::InvalidFile;
            eval.status_reason = entry.scan_note;
            results.push_back(std::move(eval));
            continue;
        }

        if (entry.match_status == MatchStatus::SelfExcluded) {
            eval.eligibility = EligibilityStatus::Blocked;
            eval.status_reason = "NSHB Updater cannot replace itself in v0.1.0";
            results.push_back(std::move(eval));
            continue;
        }

        if (entry.match_status == MatchStatus::Unsupported || !eval.catalog_entry.has_value()) {
            eval.eligibility = EligibilityStatus::Unsupported;
            eval.status_reason = "Not in bundled catalog";
            results.push_back(std::move(eval));
            continue;
        }

        const CatalogEntry& rule = *eval.catalog_entry;
        const std::string repo_key = rule.owner + "/" + rule.repo;
        auto rel_it = release_cache.find(repo_key);
        if (rel_it != release_cache.end()) {
            eval.release = rel_it->second;
        }

        if (entry.match_status == MatchStatus::InfoOnly) {
            eval.eligibility = EligibilityStatus::InfoOnly;
            eval.status_reason = entry.match_reason;
            if (eval.release.has_value() && !eval.release->tag_name.empty()) {
                eval.version_compare = compare_versions(entry.metadata.display_version,
                                                        eval.release->tag_name,
                                                        rule.version_format);
            }
            results.push_back(std::move(eval));
            continue;
        }

        if (entry.match_status == MatchStatus::NeedsReview) {
            eval.eligibility = EligibilityStatus::NeedsReview;
            eval.status_reason = entry.match_reason;
            results.push_back(std::move(eval));
            continue;
        }

        if (is_app_ignored(settings, rule.app_id)) {
            eval.is_ignored = true;
            eval.eligibility = EligibilityStatus::Ignored;
            eval.status_reason = "Ignored in Settings (undo in Settings to re-enable)";
            results.push_back(std::move(eval));
            continue;
        }

        // Offline / unchecked apps must NEVER be reported as Current!
        if (!eval.release.has_value() || eval.release->tag_name.empty()) {
            eval.eligibility = EligibilityStatus::Unchecked;
            if (eval.release.has_value() && !eval.release->error_message.empty()) {
                eval.status_reason = to_string(eval.release->status) + ": " + eval.release->error_message;
            } else {
                eval.status_reason = "Not checked yet (press X to check GitHub)";
            }
            results.push_back(std::move(eval));
            continue;
        }

        // Compute release freshness deterministically at evaluation time
        FreshnessResult freshness = check_release_freshness(*eval.release, now_epoch, settings.cache_lifetime_seconds);
        eval.release->status = freshness.effective_status;
        const CachedRelease& rel = *eval.release;

        // Check if user skipped this specific release tag
        auto skip_it = settings.skipped_releases.find(rule.app_id);
        if (skip_it != settings.skipped_releases.end() && skip_it->second == rel.tag_name) {
            eval.is_skipped_release = true;
            eval.eligibility = EligibilityStatus::SkippedRelease;
            eval.status_reason = "Skipped release " + rel.tag_name + " (undo in Settings)";
            results.push_back(std::move(eval));
            continue;
        }

        // Compare versions using the catalog's declared format (stripping optional catalog tag_prefix)
        auto strip_prefix = [&](const std::string& raw) -> std::string {
            if (!rule.tag_prefix.empty() && raw.rfind(rule.tag_prefix, 0) == 0) {
                return raw.substr(rule.tag_prefix.size());
            }
            return raw;
        };
        std::string cmp_reason;
        eval.version_compare = compare_versions(strip_prefix(entry.metadata.display_version),
                                                strip_prefix(rel.tag_name),
                                                rule.version_format,
                                                &cmp_reason);

        if (eval.version_compare == VersionCompareResult::Uncertain) {
            eval.eligibility = EligibilityStatus::NeedsReview;
            eval.status_reason = cmp_reason.empty()
                ? "Cannot safely order local vs remote version"
                : cmp_reason;
            results.push_back(std::move(eval));
            continue;
        }

        if (eval.version_compare == VersionCompareResult::Equal) {
            eval.eligibility = EligibilityStatus::UpToDate;
            eval.status_reason = freshness.fresh
                ? "Installed version matches latest release"
                : ("Matches cached release (" + freshness.reason + ")");
            results.push_back(std::move(eval));
            continue;
        }

        if (eval.version_compare == VersionCompareResult::LocalNewer) {
            eval.eligibility = EligibilityStatus::LocalNewer;
            eval.status_reason = "Local version is newer than latest release; auto-downgrade disabled";
            results.push_back(std::move(eval));
            continue;
        }

        // RemoteNewer: Match exact reviewed asset and verify v0.1.0 install policy
        AssetMatchResult asset_res = match_release_asset(rule, rel);
        if (!asset_res.ok) {
            eval.eligibility = EligibilityStatus::NewReleaseFound;
            eval.status_reason = "Blocked: " + asset_res.reason;
            results.push_back(std::move(eval));
            continue;
        }

        eval.matched_asset = asset_res.asset;
        eval.expected_sha256 = asset_res.expected_sha256;
        eval.digest_source = asset_res.digest_source;

        if (rule.asset_rule.package_type != PackageType::Nro || !rule.allow_update_in_v01) {
            eval.eligibility = EligibilityStatus::NewReleaseFound;
            eval.status_reason = "Blocked: packaging/rule not enabled for automatic replacement in v0.1.0";
            results.push_back(std::move(eval));
            continue;
        }

        if (rule.support_status == SupportStatus::PilotCandidate && !settings.allow_pilot_updates) {
            eval.eligibility = EligibilityStatus::NewReleaseFound;
            eval.status_reason = "Blocked: experimental pilot candidate (opt in under Settings to enable updates)";
            results.push_back(std::move(eval));
            continue;
        }

        if (eval.expected_sha256.empty()) {
            eval.eligibility = EligibilityStatus::NewReleaseFound;
            eval.status_reason = "Blocked: release asset has no verified SHA-256 digest";
            results.push_back(std::move(eval));
            continue;
        }

        if (!freshness.fresh) {
            eval.eligibility = EligibilityStatus::NewReleaseFound;
            eval.status_reason = freshness.reason;
            results.push_back(std::move(eval));
            continue;
        }

        eval.eligibility = EligibilityStatus::ReadyToInstall;
        eval.status_reason = (rule.support_status == SupportStatus::PilotCandidate)
            ? "Experimental pilot candidate: verified single-file NRO update ready for review"
            : "Verified single-file NRO update ready for review";
        results.push_back(std::move(eval));
    }

    return results;
}

} // namespace nshb::core
