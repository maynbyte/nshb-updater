#include "core/catalog.hpp"

#include "core/json.hpp"
#include "core/path_utils.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace nshb::core {

namespace {

bool read_string_array(const JsonValue* arr, std::vector<std::string>& out) {
    if (!arr || !arr->is_array()) return false;
    out.clear();
    for (const auto& item : arr->as_array()) {
        if (!item.is_string()) return false;
        out.push_back(item.as_string());
    }
    return true;
}

bool contains_ci(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return to_lower_ascii(haystack).find(to_lower_ascii(needle)) != std::string::npos;
}

bool matches_any_exact_ci(const std::string& value, const std::vector<std::string>& candidates) {
    std::string low = to_lower_ascii(value);
    for (const auto& c : candidates) {
        if (low == to_lower_ascii(c)) return true;
    }
    return false;
}

bool matches_allowed_location(const std::string& rel_key, const std::vector<std::string>& allowed) {
    for (const auto& pattern : allowed) {
        std::string p = make_sd_path_key(pattern);
        if (p == rel_key) return true;
        // Support simple wildcard pattern like "switch/*/ftpd.nro"
        size_t star = p.find('*');
        if (star != std::string::npos) {
            std::string prefix = p.substr(0, star);
            std::string suffix = p.substr(star + 1);
            if (rel_key.size() >= prefix.size() + suffix.size() &&
                rel_key.rfind(prefix, 0) == 0 &&
                rel_key.compare(rel_key.size() - suffix.size(), suffix.size(), suffix) == 0) {
                // Ensure '*' does not span path separators
                std::string mid = rel_key.substr(prefix.size(), rel_key.size() - prefix.size() - suffix.size());
                if (!mid.empty() && mid.find('/') == std::string::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

struct IdentityEvaluation {
    bool filename_match = false;
    bool location_match = false;
    bool title_match = false;
    bool author_match = false;
    bool tokens_ok = true;
    bool digest_match = false;
    std::vector<std::string> evidence;
    std::vector<std::string> mismatches;
};

IdentityEvaluation evaluate_entry_against_rule(const InstalledEntry& inst,
                                               const CatalogEntry& rule) {
    IdentityEvaluation ev;

    ev.filename_match = matches_any_exact_ci(inst.filename, rule.expected_filenames);
    if (ev.filename_match) {
        ev.evidence.push_back("filename=" + inst.filename);
    } else {
        ev.mismatches.push_back("filename '" + inst.filename + "' does not match expected catalog rule");
    }

    ev.location_match = matches_allowed_location(inst.normalized_key, rule.allowed_locations);
    if (ev.location_match) {
        ev.evidence.push_back("location=" + inst.relative_path);
    } else {
        ev.mismatches.push_back("location '" + inst.relative_path + "' outside allowed paths");
    }

    if (!inst.sha256.empty() && !rule.identity.known_sha256.empty()) {
        if (matches_any_exact_ci(inst.sha256, rule.identity.known_sha256)) {
            ev.digest_match = true;
            ev.evidence.push_back("known_sha256=" + inst.sha256.substr(0, 12));
        }
    }

    if (inst.metadata.has_nacp) {
        if (!rule.identity.expected_titles.empty()) {
            for (const auto& t : rule.identity.expected_titles) {
                if (to_lower_ascii(inst.metadata.title) == to_lower_ascii(t)) {
                    ev.title_match = true;
                    break;
                }
            }
            if (ev.title_match) {
                ev.evidence.push_back("title=" + inst.metadata.title);
            } else {
                ev.mismatches.push_back("NACP title '" + inst.metadata.title + "' does not match rule");
            }
        }

        if (!rule.identity.expected_authors.empty()) {
            for (const auto& a : rule.identity.expected_authors) {
                if (to_lower_ascii(inst.metadata.author) == to_lower_ascii(a)) {
                    ev.author_match = true;
                    break;
                }
            }
            if (ev.author_match) {
                ev.evidence.push_back("author=" + inst.metadata.author);
            } else {
                ev.mismatches.push_back("NACP author '" + inst.metadata.author + "' does not match rule");
            }
        }

        for (const auto& req : rule.identity.required_title_tokens) {
            if (!contains_ci(inst.metadata.title, req)) {
                ev.tokens_ok = false;
                ev.mismatches.push_back("missing required variant token '" + req + "'");
            }
        }
        for (const auto& forb : rule.identity.forbidden_title_tokens) {
            if (contains_ci(inst.metadata.title, forb)) {
                ev.tokens_ok = false;
                ev.mismatches.push_back("contains forbidden variant token '" + forb + "'");
            }
        }
    } else {
        ev.mismatches.push_back("missing NACP metadata");
    }

    return ev;
}

bool is_strong_match(const IdentityEvaluation& ev) {
    if (ev.digest_match && ev.location_match && ev.filename_match) {
        return true;
    }
    return ev.filename_match && ev.location_match && ev.title_match && ev.author_match && ev.tokens_ok;
}

bool is_partial_conflict_signal(const IdentityEvaluation& ev) {
    // Any single identifying signal (filename, digest, or title+author, or title alone with filename/location)
    // indicates a fork, patched build, renamed file, or misplaced installation needing human review.
    return ev.digest_match || ev.filename_match || (ev.title_match && ev.author_match) || ev.title_match;
}

} // namespace

CatalogLoadResult Catalog::load_from_json_string(const std::string& json_text) {
    CatalogLoadResult res;
    auto parsed = parse_json(json_text);
    if (!parsed.ok || !parsed.value.is_object()) {
        res.errors.push_back("Failed to parse catalog JSON: " + parsed.error);
        return res;
    }

    const auto& root = parsed.value;
    const auto* sv = root.get("schema_version");
    if (!sv || !sv->is_int() || sv->as_int() != kCurrentSchemaVersion) {
        res.errors.push_back("Unsupported or missing catalog schema_version (expected 1)");
        return res;
    }
    res.schema_version = static_cast<int>(sv->as_int());

    const auto* apps = root.get("entries");
    if (!apps || !apps->is_array()) {
        res.errors.push_back("Catalog missing 'entries' array");
        return res;
    }

    std::set<std::string> seen_ids;
    for (size_t i = 0; i < apps->as_array().size(); ++i) {
        const auto& item = apps->as_array()[i];
        std::string ctx = "entries[" + std::to_string(i) + "]";
        if (!item.is_object()) {
            res.errors.push_back(ctx + " must be an object");
            continue;
        }

        CatalogEntry e;
        e.app_id = item.get("app_id") ? item.get("app_id")->as_string_or("") : "";
        e.variant = item.get("variant") ? item.get("variant")->as_string_or("") : "";
        e.display_name = item.get("display_name") ? item.get("display_name")->as_string_or("") : "";
        e.owner = item.get("owner") ? item.get("owner")->as_string_or("") : "";
        e.repo = item.get("repo") ? item.get("repo")->as_string_or("") : "";
        e.switch_generation = item.get("switch_generation") ? item.get("switch_generation")->as_string_or("") : "";

        if (e.app_id.empty()) res.errors.push_back(ctx + ": missing app_id");
        if (!seen_ids.insert(e.app_id).second) res.errors.push_back(ctx + ": duplicate app_id '" + e.app_id + "'");
        if (e.variant.empty()) res.errors.push_back(ctx + ": missing variant");
        if (e.display_name.empty()) res.errors.push_back(ctx + ": missing display_name");
        if (e.owner.empty() || e.repo.empty()) res.errors.push_back(ctx + ": missing owner/repo");
        if (e.switch_generation != "switch1") res.errors.push_back(ctx + ": switch_generation must be 'switch1'");

        if (!read_string_array(item.get("allowed_locations"), e.allowed_locations) || e.allowed_locations.empty()) {
            res.errors.push_back(ctx + ": missing allowed_locations array");
        }
        if (!read_string_array(item.get("expected_filenames"), e.expected_filenames) || e.expected_filenames.empty()) {
            res.errors.push_back(ctx + ": missing expected_filenames array");
        }

        const auto* id_obj = item.get("identity_checks");
        if (!id_obj || !id_obj->is_object()) {
            res.errors.push_back(ctx + ": missing identity_checks object");
        } else {
            read_string_array(id_obj->get("expected_titles"), e.identity.expected_titles);
            read_string_array(id_obj->get("expected_authors"), e.identity.expected_authors);
            read_string_array(id_obj->get("required_title_tokens"), e.identity.required_title_tokens);
            read_string_array(id_obj->get("forbidden_title_tokens"), e.identity.forbidden_title_tokens);
            std::vector<std::string> raw_digests;
            if (read_string_array(id_obj->get("known_sha256"), raw_digests)) {
                for (const auto& d : raw_digests) {
                    std::string norm = Sha256::normalize_hex_digest(d);
                    if (norm.empty()) {
                        res.errors.push_back(ctx + ": invalid known_sha256 digest");
                    } else {
                        e.identity.known_sha256.push_back(norm);
                    }
                }
            }
            if (e.identity.expected_titles.empty() && e.identity.known_sha256.empty()) {
                res.errors.push_back(ctx + ": identity_checks must declare expected_titles or known_sha256");
            }
        }

        std::string vf = item.get("version_format") ? item.get("version_format")->as_string_or("") : "";
        e.version_format = parse_version_format(vf);
        if (e.version_format == VersionFormat::Unknown) {
            res.errors.push_back(ctx + ": invalid version_format '" + vf + "'");
        }
        if (const auto* tp = item.get("tag_prefix"); tp && tp->is_string()) {
            e.tag_prefix = tp->as_string();
        }

        const auto* ar = item.get("asset_rule");
        if (!ar || !ar->is_object()) {
            res.errors.push_back(ctx + ": missing asset_rule object");
        } else {
            e.asset_rule.exact_name = ar->get("exact_name") ? ar->get("exact_name")->as_string_or("") : "";
            std::string pt = ar->get("package_type") ? ar->get("package_type")->as_string_or("") : "";
            e.asset_rule.package_type = parse_package_type(pt);
            e.asset_rule.platform = ar->get("platform") ? ar->get("platform")->as_string_or("") : "";
            if (e.asset_rule.exact_name.empty()) res.errors.push_back(ctx + ": asset_rule.exact_name is empty");
            if (e.asset_rule.package_type == PackageType::Unknown) res.errors.push_back(ctx + ": invalid asset_rule.package_type");
            if (e.asset_rule.platform != "switch1") res.errors.push_back(ctx + ": asset_rule.platform must be 'switch1'");
        }

        if (const auto* ms = item.get("max_size_bytes"); ms && ms->is_int() && ms->as_int() > 0) {
            e.max_size_bytes = ms->as_uint();
        } else {
            res.errors.push_back(ctx + ": invalid or missing max_size_bytes");
        }

        std::string ss = item.get("support_status") ? item.get("support_status")->as_string_or("") : "";
        e.support_status = parse_support_status(ss);
        if (ss.empty()) res.errors.push_back(ctx + ": missing support_status");

        e.allow_update_in_v01 = item.get("allow_update_in_v01") && item.get("allow_update_in_v01")->as_bool(false);
        if (e.asset_rule.package_type != PackageType::Nro && e.allow_update_in_v01) {
            res.errors.push_back(ctx + ": non-NRO package cannot have allow_update_in_v01=true");
        }
        if ((e.support_status == SupportStatus::InfoOnly || e.support_status == SupportStatus::SelfExcluded) &&
            e.allow_update_in_v01) {
            res.errors.push_back(ctx + ": info_only/self_excluded entry cannot have allow_update_in_v01=true");
        }

        read_string_array(item.get("protected_paths"), e.protected_paths);
        if (const auto* pins = item.get("pinned_release_digests"); pins && pins->is_object()) {
            for (const auto& kv : pins->as_object()) {
                std::string norm = Sha256::normalize_hex_digest(kv.second.as_string_or(""));
                if (norm.empty()) {
                    res.errors.push_back(ctx + ": invalid pinned_release_digests value for " + kv.first);
                } else {
                    e.pinned_release_digests[kv.first] = norm;
                }
            }
        }
        e.notes = item.get("notes") ? item.get("notes")->as_string_or("") : "";

        res.entries.push_back(std::move(e));
    }

    res.ok = res.errors.empty();
    return res;
}

CatalogLoadResult Catalog::load_from_file(const platform::IFileSystem& fs, const std::string& path) {
    std::string content;
    auto st = fs.read_all(path, content, 4ULL * 1024ULL * 1024ULL);
    if (!st.ok) {
        CatalogLoadResult r;
        r.errors.push_back("Unable to read catalog file '" + path + "': " + st.error);
        return r;
    }
    return load_from_json_string(content);
}

std::optional<CatalogEntry> Catalog::find_by_app_id(const std::string& app_id) const {
    for (const auto& e : entries_) {
        if (e.app_id == app_id) return e;
    }
    return std::nullopt;
}

void Catalog::match_inventory(const platform::IFileSystem& fs,
                              std::vector<InstalledEntry>& installed) const {
    for (auto& inst : installed) {
        inst.match_status = MatchStatus::Unsupported;
        inst.ownership = OwnershipStatus::Unknown;
        inst.app_id.clear();
        inst.variant.clear();
        inst.matched_display_name.clear();
        inst.identity_evidence.clear();
        inst.match_reason.clear();

        if (inst.scan_status == ScanStatus::InvalidFile ||
            inst.scan_status == ScanStatus::PathCollision) {
            inst.match_reason = inst.scan_note;
            continue;
        }

        // Metadata alone can settle an exact match. Retain the digest fallback for
        // renamed builds and any competing rule that could become a strong match.
        bool definite = false;
        bool competing_digest = false;
        bool has_digests = false;
        for (const auto& rule : entries_) {
            const bool pinned = !rule.identity.known_sha256.empty();
            has_digests |= pinned;
            if (!matches_any_exact_ci(inst.filename, rule.expected_filenames) ||
                !matches_allowed_location(inst.normalized_key, rule.allowed_locations)) continue;
            if (is_strong_match(evaluate_entry_against_rule(inst, rule))) definite = true;
            else if (pinned) competing_digest = true;
        }
        if (inst.sha256.empty() && has_digests && (!definite || competing_digest)) {
            std::string h;
            if (compute_file_sha256(fs, inst.original_path, h)) inst.sha256 = std::move(h);
        }

        std::vector<std::pair<const CatalogEntry*, IdentityEvaluation>> strong_matches;
        std::vector<std::pair<const CatalogEntry*, IdentityEvaluation>> partial_matches;

        for (const auto& rule : entries_) {
            IdentityEvaluation ev = evaluate_entry_against_rule(inst, rule);
            if (is_strong_match(ev)) {
                strong_matches.push_back({&rule, std::move(ev)});
            } else if (is_partial_conflict_signal(ev)) {
                partial_matches.push_back({&rule, std::move(ev)});
            }
        }

        if (strong_matches.size() == 1) {
            const auto* rule = strong_matches[0].first;
            const auto& ev = strong_matches[0].second;
            inst.app_id = rule->app_id;
            inst.variant = rule->variant;
            inst.matched_display_name = rule->display_name;
            inst.identity_evidence = ev.evidence;

            if (rule->support_status == SupportStatus::SelfExcluded) {
                inst.match_status = MatchStatus::SelfExcluded;
                inst.ownership = OwnershipStatus::VerifiedCatalog;
                inst.match_reason = "Updater itself is excluded from self-modification";
            } else if (rule->support_status == SupportStatus::InfoOnly) {
                inst.match_status = MatchStatus::InfoOnly;
                inst.ownership = OwnershipStatus::VerifiedCatalog;
                inst.match_reason = rule->notes.empty()
                    ? "Information only (not replaced by updater)"
                    : rule->notes;
            } else {
                inst.match_status = MatchStatus::Matched;
                inst.ownership = OwnershipStatus::VerifiedCatalog;
                inst.match_reason = "Matched catalog rule (" + rule->app_id + " / " + rule->variant + ")";
            }
        } else if (strong_matches.size() > 1) {
            inst.match_status = MatchStatus::NeedsReview;
            inst.ownership = OwnershipStatus::Unknown;
            inst.match_reason = "Conflicting identity: matched multiple catalog entries";
        } else if (!partial_matches.empty()) {
            // Prefer the partial match with highest signal count (filename+title or title+author)
            size_t best_idx = 0;
            int best_score = -1;
            for (size_t i = 0; i < partial_matches.size(); ++i) {
                const auto& ev = partial_matches[i].second;
                int score = (ev.digest_match ? 10 : 0) +
                            (ev.filename_match ? 3 : 0) +
                            (ev.location_match ? 2 : 0) +
                            (ev.title_match ? 3 : 0) +
                            (ev.author_match ? 3 : 0) +
                            (ev.tokens_ok ? 1 : 0);
                if (score > best_score) {
                    best_score = score;
                    best_idx = i;
                }
            }
            const auto* rule = partial_matches[best_idx].first;
            const auto& ev = partial_matches[best_idx].second;
            inst.app_id = rule->app_id;
            inst.variant = rule->variant;
            inst.matched_display_name = rule->display_name;
            inst.identity_evidence = ev.evidence;
            inst.match_status = MatchStatus::NeedsReview;
            inst.ownership = OwnershipStatus::Unknown;
            if (!ev.mismatches.empty()) {
                inst.match_reason = "Identity verification incomplete: " + ev.mismatches[0];
            } else {
                inst.match_reason = "Partial catalog match requires manual review";
            }
        } else {
            inst.match_status = MatchStatus::Unsupported;
            inst.ownership = OwnershipStatus::Unknown;
            inst.match_reason = "Not in bundled catalog";
        }
    }

    // Group duplicates without hiding either copy.
    std::map<std::string, std::vector<size_t>> groups;
    for (size_t i = 0; i < installed.size(); ++i) {
        const auto& e = installed[i];
        std::string gk;
        if (!e.app_id.empty()) {
            gk = "app:" + e.app_id;
        } else {
            gk = "file:" + to_lower_ascii(e.filename);
        }
        groups[gk].push_back(i);
    }

    for (const auto& kv : groups) {
        if (kv.second.size() <= 1) continue;
        for (size_t idx : kv.second) {
            auto& entry = installed[idx];
            entry.duplicate_group_id = kv.first;
            entry.duplicate_count = static_cast<int>(kv.second.size());
            if (entry.match_status == MatchStatus::Matched) {
                entry.ownership = OwnershipStatus::AmbiguousDuplicate;
                entry.match_status = MatchStatus::NeedsReview;
                entry.match_reason = "Multiple copies of " + entry.matched_display_name +
                                     " installed (" + std::to_string(entry.duplicate_count) +
                                     " copies); resolve duplicates before updating";
            }
        }
    }
}

bool Catalog::verify_downloaded_nro_identity(const CatalogEntry& entry,
                                            const NroMetadata& meta,
                                            std::string* reason_out) const {
    auto fail = [&](const std::string& msg) {
        if (reason_out) *reason_out = msg;
        return false;
    };

    if (!meta.valid_nro) {
        return fail("Downloaded payload is not a valid NRO: " + meta.error_reason);
    }
    if (!meta.has_nacp) {
        return fail("Downloaded NRO lacks required NACP metadata");
    }

    if (!entry.identity.expected_titles.empty()) {
        bool ok = false;
        for (const auto& t : entry.identity.expected_titles) {
            if (to_lower_ascii(meta.title) == to_lower_ascii(t)) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            return fail("Downloaded NRO title '" + meta.title + "' does not match catalog rule");
        }
    }

    if (!entry.identity.expected_authors.empty()) {
        bool ok = false;
        for (const auto& a : entry.identity.expected_authors) {
            if (to_lower_ascii(meta.author) == to_lower_ascii(a)) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            return fail("Downloaded NRO author '" + meta.author + "' does not match catalog rule");
        }
    }

    for (const auto& req : entry.identity.required_title_tokens) {
        if (!contains_ci(meta.title, req)) {
            return fail("Downloaded NRO title missing required variant token '" + req + "'");
        }
    }
    for (const auto& forb : entry.identity.forbidden_title_tokens) {
        if (contains_ci(meta.title, forb)) {
            return fail("Downloaded NRO title contains forbidden variant token '" + forb + "'");
        }
    }

    return true;
}

} // namespace nshb::core
