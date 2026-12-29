#include "core/state_store.hpp"

#include "core/github_client.hpp"
#include "core/json.hpp"
#include "core/path_utils.hpp"
#include "core/sha256.hpp"

#include <set>

namespace nshb::core {

namespace {

JsonValue transaction_to_json(const TransactionRecord& t) {
    JsonValue obj = JsonValue::make_object();
    obj.set("schema_version", t.schema_version);
    obj.set("transaction_id", t.transaction_id);
    obj.set("kind", to_string(t.kind));
    obj.set("app_id", t.app_id);
    obj.set("variant", t.variant);
    obj.set("target_path", t.target_path);
    obj.set("old_version", t.old_version);
    obj.set("new_version", t.new_version);
    obj.set("old_sha256", t.old_sha256);
    obj.set("new_sha256", t.new_sha256);
    obj.set("release_id", static_cast<int64_t>(t.release_id));
    obj.set("asset_id", static_cast<int64_t>(t.asset_id));
    obj.set("staged_path", t.staged_path);
    obj.set("recovery_old_path", t.recovery_old_path);
    obj.set("backup_path", t.backup_path);
    obj.set("phase", to_string(t.phase));
    obj.set("outcome", t.outcome);
    obj.set("error_detail", t.error_detail);
    obj.set("started_at_epoch", t.started_at_epoch);
    obj.set("updated_at_epoch", t.updated_at_epoch);
    return obj;
}

bool is_valid_transaction_phase_str(const std::string& s) {
    return s == "none" || s == "preflight" || s == "downloading" || s == "verifying" ||
           s == "backing_up" || s == "backed_up" || s == "moving_old" || s == "old_moved" ||
           s == "new_installed" || s == "committed" || s == "failed" || s == "canceled" ||
           s == "needs_manual_recovery";
}

bool is_valid_transaction_kind_str(const std::string& s) {
    return s == "update" || s == "restore";
}

bool json_to_transaction(const JsonValue& obj, TransactionRecord& out) {
    if (!obj.is_object()) return false;
    const auto* sv = obj.get("schema_version");
    if (!sv || !sv->is_int() || sv->as_int() != kCurrentSchemaVersion) return false;
    const auto* txid = obj.get("transaction_id");
    const auto* target = obj.get("target_path");
    if (!txid || !txid->is_string() || txid->as_string().empty()) return false;
    if (!target || !target->is_string() || target->as_string().empty()) return false;

    std::string kind_str = "update";
    if (const auto* k = obj.get("kind")) {
        if (!k->is_string() || !is_valid_transaction_kind_str(k->as_string())) return false;
        kind_str = k->as_string();
    }

    const auto* phase_val = obj.get("phase");
    if (!phase_val || !phase_val->is_string() || !is_valid_transaction_phase_str(phase_val->as_string())) {
        return false;
    }

    out = TransactionRecord{};
    out.schema_version = static_cast<int>(sv->as_int());
    out.transaction_id = txid->as_string();
    out.kind = parse_transaction_kind(kind_str);
    out.app_id = obj.get("app_id") ? obj.get("app_id")->as_string_or("") : "";
    out.variant = obj.get("variant") ? obj.get("variant")->as_string_or("") : "";
    out.target_path = target->as_string();
    out.old_version = obj.get("old_version") ? obj.get("old_version")->as_string_or("") : "";
    out.new_version = obj.get("new_version") ? obj.get("new_version")->as_string_or("") : "";
    out.old_sha256 = obj.get("old_sha256") ? obj.get("old_sha256")->as_string_or("") : "";
    out.new_sha256 = obj.get("new_sha256") ? obj.get("new_sha256")->as_string_or("") : "";
    out.release_id = obj.get("release_id") ? obj.get("release_id")->as_uint(0) : 0;
    out.asset_id = obj.get("asset_id") ? obj.get("asset_id")->as_uint(0) : 0;
    out.staged_path = obj.get("staged_path") ? obj.get("staged_path")->as_string_or("") : "";
    out.recovery_old_path = obj.get("recovery_old_path") ? obj.get("recovery_old_path")->as_string_or("") : "";
    out.backup_path = obj.get("backup_path") ? obj.get("backup_path")->as_string_or("") : "";
    out.phase = parse_transaction_phase(phase_val->as_string());
    out.outcome = obj.get("outcome") ? obj.get("outcome")->as_string_or("") : "";
    out.error_detail = obj.get("error_detail") ? obj.get("error_detail")->as_string_or("") : "";
    out.started_at_epoch = obj.get("started_at_epoch") ? obj.get("started_at_epoch")->as_int(0) : 0;
    out.updated_at_epoch = obj.get("updated_at_epoch") ? obj.get("updated_at_epoch")->as_int(0) : 0;
    return true;
}

} // namespace

StatePaths StatePaths::from_data_root(const std::string& data_root) {
    StatePaths p;
    p.root_dir = normalize_slashes(data_root);
    p.settings_file = path_join(p.root_dir, "settings.json");
    p.cache_file = path_join(p.root_dir, "cache.json");
    p.history_file = path_join(p.root_dir, "history.json");
    p.journal_file = path_join(p.root_dir, "journal.json");
    p.recovery_lock_file = path_join(p.root_dir, "recovery_required.json");
    p.backups_dir = path_join(p.root_dir, "backups");
    p.backups_index = path_join(p.backups_dir, "index.json");
    p.staging_dir = path_join(p.root_dir, "staging");
    p.corrupt_dir = path_join(p.root_dir, "corrupt");
    return p;
}

StateStore::StateStore(platform::IFileSystem& fs,
                       const platform::IClock& clock,
                       const std::string& data_root)
    : fs_(fs), clock_(clock), paths_(StatePaths::from_data_root(data_root)) {}

platform::FsStatus StateStore::ensure_directories() {
    auto st = fs_.create_directories(paths_.root_dir);
    if (!st.ok) return st;
    st = fs_.create_directories(paths_.backups_dir);
    if (!st.ok) return st;
    st = fs_.create_directories(paths_.staging_dir);
    if (!st.ok) return st;
    return fs_.create_directories(paths_.corrupt_dir);
}

std::string StateStore::preserve_corrupt_file(const std::string& file_path, const std::string& tag) {
    if (!fs_.exists(file_path)) return "";
    fs_.create_directories(paths_.corrupt_dir);
    std::string dst = path_join(paths_.corrupt_dir,
                                tag + "_" + std::to_string(clock_.now_epoch_seconds()) + ".json.corrupt");
    auto st = fs_.rename_file(file_path, dst);
    if (!st.ok) {
        // Fallback: copy so original is still preserved
        if (fs_.copy_file_sync(file_path, dst).ok) {
            return dst;
        }
        return file_path;
    }
    return dst;
}

UserSettings StateStore::load_settings_readonly() const {
    UserSettings def;
    if (!fs_.exists(paths_.settings_file)) return def;

    std::string raw;
    if (!fs_.read_all(paths_.settings_file, raw).ok) return def;

    auto parsed = parse_json(raw);
    if (!parsed.ok || !parsed.value.is_object() ||
        !parsed.value.get("schema_version") ||
        parsed.value.get("schema_version")->as_int(0) != kCurrentSchemaVersion) {
        return def;
    }

    const auto& obj = parsed.value;
    if (const auto* cl = obj.get("cache_lifetime_seconds"); cl && cl->is_int() && cl->as_int() >= 300) {
        def.cache_lifetime_seconds = cl->as_int();
    }
    const auto* ap = obj.get("allow_pilot_updates");
    const auto* consent = obj.get("pilot_updates_explicit_consent");
    if (ap && ap->is_bool() && consent && consent->is_bool() && consent->as_bool()) {
        def.allow_pilot_updates = ap->as_bool();
        def.pilot_updates_explicit_consent = ap->as_bool();
    } else {
        def.allow_pilot_updates = false;
        def.pilot_updates_explicit_consent = false;
    }
    if (const auto* ig = obj.get("ignored_app_ids"); ig && ig->is_array()) {
        for (const auto& item : ig->as_array()) {
            if (item.is_string() && !item.as_string().empty()) {
                def.ignored_app_ids.push_back(item.as_string());
            }
        }
    }
    if (const auto* sk = obj.get("skipped_releases"); sk && sk->is_object()) {
        for (const auto& kv : sk->as_object()) {
            if (kv.second.is_string() && !kv.second.as_string().empty()) {
                def.skipped_releases[kv.first] = kv.second.as_string();
            }
        }
    }
    return def;
}

UserSettings StateStore::load_settings(std::vector<std::string>* warnings) {
    UserSettings def;
    if (!fs_.exists(paths_.settings_file)) return def;

    std::string raw;
    auto st = fs_.read_all(paths_.settings_file, raw);
    if (!st.ok) {
        if (warnings) warnings->push_back("Failed to read settings.json: " + st.error);
        return def;
    }

    auto parsed = parse_json(raw);
    if (!parsed.ok || !parsed.value.is_object() ||
        !parsed.value.get("schema_version") ||
        parsed.value.get("schema_version")->as_int(0) != kCurrentSchemaVersion) {
        std::string saved = preserve_corrupt_file(paths_.settings_file, "settings");
        if (warnings) warnings->push_back("Preserved unreadable settings.json to " + saved);
        return def;
    }

    const auto& obj = parsed.value;
    if (const auto* cl = obj.get("cache_lifetime_seconds"); cl && cl->is_int() && cl->as_int() >= 300) {
        def.cache_lifetime_seconds = cl->as_int();
    }

    // Legacy v0.1.0 settings.json could contain an auto-saved allow_pilot_updates=true without recorded consent.
    // Require one explicit opt-in while preserving all other settings.
    const auto* ap = obj.get("allow_pilot_updates");
    const auto* consent = obj.get("pilot_updates_explicit_consent");
    if (ap && ap->is_bool() && consent && consent->is_bool() && consent->as_bool()) {
        def.allow_pilot_updates = ap->as_bool();
        def.pilot_updates_explicit_consent = ap->as_bool();
    } else {
        def.allow_pilot_updates = false;
        def.pilot_updates_explicit_consent = false;
        if (ap && ap->is_bool() && ap->as_bool() && warnings) {
            warnings->push_back(
                "Experimental pilot updates now require explicit opt-in in Settings (other settings preserved)");
        }
    }

    if (const auto* ig = obj.get("ignored_app_ids"); ig && ig->is_array()) {
        for (const auto& item : ig->as_array()) {
            if (item.is_string() && !item.as_string().empty()) {
                def.ignored_app_ids.push_back(item.as_string());
            }
        }
    }
    if (const auto* sk = obj.get("skipped_releases"); sk && sk->is_object()) {
        for (const auto& kv : sk->as_object()) {
            if (kv.second.is_string() && !kv.second.as_string().empty()) {
                def.skipped_releases[kv.first] = kv.second.as_string();
            }
        }
    }
    return def;
}

platform::FsStatus StateStore::save_settings(const UserSettings& settings) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;

    JsonValue obj = JsonValue::make_object();
    obj.set("schema_version", kCurrentSchemaVersion);
    obj.set("cache_lifetime_seconds", settings.cache_lifetime_seconds);
    obj.set("allow_pilot_updates", settings.allow_pilot_updates);
    obj.set("pilot_updates_explicit_consent", settings.pilot_updates_explicit_consent);

    JsonValue ig = JsonValue::make_array();
    for (const auto& id : settings.ignored_app_ids) ig.push_back(id);
    obj.set("ignored_app_ids", std::move(ig));

    JsonValue sk = JsonValue::make_object();
    for (const auto& kv : settings.skipped_releases) sk.set(kv.first, kv.second);
    obj.set("skipped_releases", std::move(sk));

    return fs_.write_file_atomic_sync(paths_.settings_file, obj.dump(2) + "\n");
}

std::map<std::string, CachedRelease> StateStore::load_cache(std::vector<std::string>* warnings,
                                                            int64_t cache_lifetime_seconds) {
    std::map<std::string, CachedRelease> out;
    if (!fs_.exists(paths_.cache_file)) return out;

    std::string raw;
    if (!fs_.read_all(paths_.cache_file, raw).ok) return out;

    auto parsed = parse_json(raw);
    if (!parsed.ok || !parsed.value.is_object() ||
        !parsed.value.get("schema_version") ||
        parsed.value.get("schema_version")->as_int(0) != kCurrentSchemaVersion) {
        std::string saved = preserve_corrupt_file(paths_.cache_file, "cache");
        if (warnings) warnings->push_back("Preserved unreadable cache.json to " + saved);
        return out;
    }

    const auto* repos = parsed.value.get("releases");
    if (!repos || !repos->is_object()) return out;

    const int64_t now = clock_.now_epoch_seconds();

    for (const auto& kv : repos->as_object()) {
        const auto& r = kv.second;
        if (!r.is_object()) continue;
        CachedRelease cr;
        cr.repo_key = kv.first;
        cr.release_id = r.get("release_id") ? r.get("release_id")->as_uint(0) : 0;
        cr.tag_name = r.get("tag_name") ? r.get("tag_name")->as_string_or("") : "";
        cr.release_name = r.get("release_name") ? r.get("release_name")->as_string_or("") : "";
        cr.html_url = r.get("html_url") ? r.get("html_url")->as_string_or("") : "";
        cr.body_plain = r.get("body_plain") ? r.get("body_plain")->as_string_or("") : "";
        cr.published_at = r.get("published_at") ? r.get("published_at")->as_string_or("") : "";
        cr.checked_at_epoch = r.get("checked_at_epoch") ? r.get("checked_at_epoch")->as_int(0) : 0;
        cr.last_attempt_epoch = r.get("last_attempt_epoch")
            ? r.get("last_attempt_epoch")->as_int(cr.checked_at_epoch)
            : cr.checked_at_epoch;
        cr.etag = r.get("etag") ? r.get("etag")->as_string_or("") : "";
        cr.error_message = r.get("error_message") ? r.get("error_message")->as_string_or("") : "";
        cr.rate_limit_reset_epoch = r.get("rate_limit_reset_epoch") ? r.get("rate_limit_reset_epoch")->as_int(0) : 0;
        cr.rate_limit_remaining = r.get("rate_limit_remaining") ? static_cast<int>(r.get("rate_limit_remaining")->as_int(-1)) : -1;

        if (const auto* st_val = r.get("status"); st_val && st_val->is_string() && !st_val->as_string().empty()) {
            cr.status = parse_release_check_status(st_val->as_string());
        } else {
            cr.status = cr.tag_name.empty() ? ReleaseCheckStatus::Unchecked : ReleaseCheckStatus::Cached;
        }

        // Compute freshness at load time; never upgrade stale/failed/rate-limited/expired/future entries to Cached!
        if (!cr.tag_name.empty()) {
            auto fr = check_release_freshness(cr, now, cache_lifetime_seconds);
            if (fr.fresh) {
                cr.status = ReleaseCheckStatus::Cached;
            } else {
                cr.status = fr.effective_status;
                if (cr.error_message.empty() && !fr.reason.empty()) {
                    cr.error_message = fr.reason;
                }
            }
        }

        if (const auto* assets = r.get("assets"); assets && assets->is_array()) {
            for (const auto& a : assets->as_array()) {
                if (!a.is_object()) continue;
                ReleaseAsset ra;
                ra.asset_id = a.get("asset_id") ? a.get("asset_id")->as_uint(0) : 0;
                ra.name = a.get("name") ? a.get("name")->as_string_or("") : "";
                ra.size = a.get("size") ? a.get("size")->as_uint(0) : 0;
                ra.download_url = a.get("download_url") ? a.get("download_url")->as_string_or("") : "";
                ra.sha256 = a.get("sha256") ? a.get("sha256")->as_string_or("") : "";
                if (!ra.name.empty()) cr.assets.push_back(std::move(ra));
            }
        }
        out[kv.first] = std::move(cr);
    }
    return out;
}

platform::FsStatus StateStore::save_cache(const std::map<std::string, CachedRelease>& cache) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;

    JsonValue root = JsonValue::make_object();
    root.set("schema_version", kCurrentSchemaVersion);
    JsonValue rels = JsonValue::make_object();

    for (const auto& kv : cache) {
        const auto& cr = kv.second;
        JsonValue r = JsonValue::make_object();
        r.set("release_id", static_cast<int64_t>(cr.release_id));
        r.set("tag_name", cr.tag_name);
        r.set("release_name", cr.release_name);
        r.set("html_url", cr.html_url);
        r.set("body_plain", cr.body_plain);
        r.set("published_at", cr.published_at);
        r.set("checked_at_epoch", cr.checked_at_epoch);
        r.set("last_attempt_epoch", cr.last_attempt_epoch);
        r.set("etag", cr.etag);
        r.set("status", serialize_release_check_status(cr.status));
        r.set("error_message", cr.error_message);
        r.set("rate_limit_reset_epoch", cr.rate_limit_reset_epoch);
        r.set("rate_limit_remaining", cr.rate_limit_remaining);

        JsonValue arr = JsonValue::make_array();
        for (const auto& a : cr.assets) {
            JsonValue ao = JsonValue::make_object();
            ao.set("asset_id", static_cast<int64_t>(a.asset_id));
            ao.set("name", a.name);
            ao.set("size", static_cast<int64_t>(a.size));
            ao.set("download_url", a.download_url);
            ao.set("sha256", a.sha256);
            arr.push_back(std::move(ao));
        }
        r.set("assets", std::move(arr));
        rels.set(kv.first, std::move(r));
    }

    root.set("releases", std::move(rels));
    return fs_.write_file_atomic_sync(paths_.cache_file, root.dump(2) + "\n");
}

std::vector<TransactionRecord> StateStore::load_history(std::vector<std::string>* warnings) {
    std::vector<TransactionRecord> out;
    if (!fs_.exists(paths_.history_file)) return out;

    std::string raw;
    if (!fs_.read_all(paths_.history_file, raw).ok) return out;

    auto parsed = parse_json(raw);
    if (!parsed.ok || !parsed.value.is_object() ||
        !parsed.value.get("schema_version") ||
        parsed.value.get("schema_version")->as_int(0) != kCurrentSchemaVersion) {
        std::string saved = preserve_corrupt_file(paths_.history_file, "history");
        if (warnings) warnings->push_back("Preserved unreadable history.json to " + saved);
        return out;
    }

    const auto* entries = parsed.value.get("entries");
    if (!entries || !entries->is_array()) return out;

    for (const auto& item : entries->as_array()) {
        TransactionRecord rec;
        if (json_to_transaction(item, rec)) {
            out.push_back(std::move(rec));
        }
    }
    return out;
}

platform::FsStatus StateStore::append_history(const TransactionRecord& record) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;

    auto history = load_history();
    history.push_back(record);

    // Keep last 200 entries to bound disk usage
    if (history.size() > 200) {
        history.erase(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(history.size() - 200));
    }

    JsonValue root = JsonValue::make_object();
    root.set("schema_version", kCurrentSchemaVersion);
    JsonValue arr = JsonValue::make_array();
    for (const auto& rec : history) {
        arr.push_back(transaction_to_json(rec));
    }
    root.set("entries", std::move(arr));
    return fs_.write_file_atomic_sync(paths_.history_file, root.dump(2) + "\n");
}

bool StateStore::has_active_journal() const {
    bool present = false;
    return !fs_.check_exists(paths_.journal_file, present).ok || present ||
           !fs_.check_exists(paths_.journal_file + ".tmp", present).ok || present;
}

bool StateStore::has_recovery_lock() const {
    bool present = false;
    return !fs_.check_exists(paths_.recovery_lock_file, present).ok || present;
}

bool StateStore::has_unresolved_recovery() const {
    return has_active_journal() || has_recovery_lock();
}

StateStore::JournalLoadResult StateStore::load_journal() {
    JournalLoadResult res;
    const auto temp = paths_.journal_file + ".tmp";
    bool active = false;
    auto primary = fs_.check_exists(paths_.journal_file, active);
    auto pending = fs_.check_exists(temp, res.temporary);
    if (!primary.ok || !pending.ok || (active && res.temporary)) {
        res.exists = true;
        res.temporary = true; // Preserve both paths until their state can be resolved.
        res.error = !primary.ok ? primary.error : !pending.ok ? pending.error :
            "Both journal.json and journal.json.tmp exist";
        return res;
    }
    if (!active && !res.temporary) return res;
    res.exists = true;
    const auto& path = res.temporary ? temp : paths_.journal_file;
    res.preserved_corrupt_path = path;
    std::string raw;
    auto st = fs_.read_all(path, raw);
    if (!st.ok) {
        res.error = "Unable to read " + path + ": " + st.error;
        return res;
    }

    auto parsed = parse_json(raw);
    if (!parsed.ok) {
        res.error = "Invalid or truncated JSON in " + path + ": " + parsed.error;
        return res;
    }
    if (!json_to_transaction(parsed.value, res.record)) {
        res.error = "Incompatible or incomplete record in " + path;
        return res;
    }

    if (res.temporary) {
        const auto& r = res.record;
        const bool missing_original = r.kind == TransactionKind::Restore && r.old_sha256.empty();
        if (!Sha256::is_valid_hex_digest(r.new_sha256) ||
            (!missing_original && !Sha256::is_valid_hex_digest(r.old_sha256)) ||
            r.staged_path.empty() || r.recovery_old_path.empty() ||
            make_sd_path_key(path_dirname(r.staged_path)) != make_sd_path_key(paths_.staging_dir) ||
            make_sd_path_key(path_dirname(r.recovery_old_path)) != make_sd_path_key(paths_.staging_dir)) {
            res.error = "Incomplete temporary recovery record";
            return res;
        }
        // Re-establish the durable journal before touching any live or staged bytes.
        auto promoted = fs_.rename_file(temp, paths_.journal_file);
        if (!promoted.ok) {
            res.error = "Cannot recover temporary journal: " + promoted.error;
            return res;
        }
    }
    res.valid = true;
    return res;
}

platform::FsStatus StateStore::write_journal(const TransactionRecord& record) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;
    return fs_.write_file_atomic_sync(paths_.journal_file, transaction_to_json(record).dump(2) + "\n");
}

platform::FsStatus StateStore::clear_journal() {
    bool pending = false;
    auto st = fs_.check_exists(paths_.journal_file + ".tmp", pending);
    if (!st.ok) return st;
    if (pending) return platform::FsStatus::fail("Temporary journal requires startup recovery");
    return fs_.remove_file(paths_.journal_file);
}

StateStore::RecoveryLockLoadResult StateStore::load_recovery_lock() const {
    RecoveryLockLoadResult res;
    bool present = false;
    auto probe = fs_.check_exists(paths_.recovery_lock_file, present);
    if (!probe.ok) {
        res.exists = true;
        res.error = probe.error;
        return res;
    }
    if (!present) return res;
    res.exists = true;

    std::string raw;
    auto st = fs_.read_all(paths_.recovery_lock_file, raw);
    if (!st.ok) {
        res.error = "Unable to read recovery_required.json: " + st.error;
        return res;
    }

    auto parsed = parse_json(raw);
    if (!parsed.ok || !parsed.value.is_object()) {
        res.error = "Recovery lock file recovery_required.json is unreadable or corrupt";
        return res;
    }
    const auto& obj = parsed.value;
    const auto* sv = obj.get("schema_version");
    if (!sv || !sv->is_int() || sv->as_int() != kCurrentSchemaVersion) {
        res.error = "Incompatible recovery_required.json schema version";
        return res;
    }

    res.record.schema_version = static_cast<int>(sv->as_int());
    res.record.created_at_epoch = obj.get("created_at_epoch") ? obj.get("created_at_epoch")->as_int(0) : 0;
    res.record.reason = obj.get("reason") ? obj.get("reason")->as_string_or("") : "";
    res.record.original_journal_path = obj.get("original_journal_path")
        ? obj.get("original_journal_path")->as_string_or(paths_.journal_file)
        : paths_.journal_file;
    res.record.preserved_journal_path = obj.get("preserved_journal_path")
        ? obj.get("preserved_journal_path")->as_string_or("")
        : "";
    res.record.resolution_procedure = obj.get("resolution_procedure")
        ? obj.get("resolution_procedure")->as_string_or("")
        : "";
    res.valid = true;
    return res;
}

platform::FsStatus StateStore::write_recovery_lock(const RecoveryLockRecord& record) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;

    JsonValue obj = JsonValue::make_object();
    obj.set("schema_version", record.schema_version);
    obj.set("created_at_epoch", record.created_at_epoch);
    obj.set("reason", record.reason);
    obj.set("original_journal_path", record.original_journal_path);
    obj.set("preserved_journal_path", record.preserved_journal_path);
    obj.set("resolution_procedure", record.resolution_procedure);
    return fs_.write_file_atomic_sync(paths_.recovery_lock_file, obj.dump(2) + "\n");
}

bool StateStore::quarantine_corrupt_journal(const std::string& reason,
                                            std::string& preserved_path_out,
                                            std::string& marker_error_out) {
    preserved_path_out = paths_.journal_file;
    marker_error_out.clear();

    // First attempt to make an independent copy under corrupt/ without moving journal.json yet.
    std::string copied_corrupt_path;
    if (fs_.exists(paths_.journal_file)) {
        std::string raw_probe;
        if (fs_.read_all(paths_.journal_file, raw_probe).ok && fs_.create_directories(paths_.corrupt_dir).ok) {
            std::string base = path_join(paths_.corrupt_dir,
                                         "journal_" + std::to_string(clock_.now_epoch_seconds()));
            std::string candidate = base + ".json.corrupt";
            int suffix = 1;
            while (fs_.exists(candidate) && suffix < 1000) {
                candidate = base + "_" + std::to_string(suffix++) + ".json.corrupt";
            }
            if (fs_.copy_file_sync(paths_.journal_file, candidate).ok) {
                copied_corrupt_path = candidate;
            }
        }
    }

    RecoveryLockRecord lock;
    lock.schema_version = kCurrentSchemaVersion;
    lock.created_at_epoch = clock_.now_epoch_seconds();
    lock.reason = reason;
    lock.original_journal_path = paths_.journal_file;
    lock.preserved_journal_path = copied_corrupt_path.empty() ? paths_.journal_file : copied_corrupt_path;
    lock.resolution_procedure =
        "Follow docs/RECOVERY.md: verify the target NRO SHA-256 against backups/index.json and the preserved journal, "
        "restore manually if needed, then remove recovery_required.json (and journal.json if present).";

    // Durably persist the unresolved recovery lock BEFORE removing journal.json.
    auto lock_st = write_recovery_lock(lock);
    if (!lock_st.ok) {
        marker_error_out = lock_st.error;
        // Marker could not be persisted: keep original journal.json intact in place so future launches stay blocked!
        preserved_path_out = paths_.journal_file;
        return false;
    }

    preserved_path_out = lock.preserved_journal_path;

    // Only remove original journal.json if both the durable lock AND the independent corrupt copy succeeded.
    if (!copied_corrupt_path.empty() && fs_.exists(copied_corrupt_path)) {
        (void)fs_.remove_file(paths_.journal_file);
    }
    return true;
}

std::vector<BackupRecord> StateStore::load_backups(std::vector<std::string>* warnings) {
    std::vector<BackupRecord> out;
    auto st = read_backup_index(out);
    if (!st.ok && warnings) warnings->push_back(st.error);
    return out;
}

platform::FsStatus StateStore::read_backup_index(std::vector<BackupRecord>& out) const {
    using platform::FsStatus;
    out.clear();
    bool present = false;
    auto st = fs_.check_exists(paths_.backups_index + ".tmp", present);
    if (!st.ok) return st;
    if (present) return FsStatus::fail("Interrupted backup index write. Inspect backups/index.json.tmp");
    st = fs_.check_exists(paths_.backups_index, present);
    if (!st.ok || !present) return st; // A genuinely new installation has no index.

    std::string raw;
    st = fs_.read_all(paths_.backups_index, raw);
    if (!st.ok) return FsStatus::fail("Cannot read backup index: " + st.error);
    auto parsed = parse_json(raw);
    const auto* version = parsed.value.get("schema_version");
    const auto* arr = parsed.value.get("backups");
    if (!parsed.ok || !parsed.value.is_object() || !version || !version->is_int() ||
        version->as_int() != kCurrentSchemaVersion || !arr || !arr->is_array()) {
        return FsStatus::fail("Invalid backup index preserved at " + paths_.backups_index);
    }

    std::vector<BackupRecord> records;
    std::set<std::string> paths;
    for (const auto& item : arr->as_array()) {
        if (!item.is_object()) return FsStatus::fail("Invalid entry in backup index");
        BackupRecord b;
        b.backup_id = item.get("backup_id") ? item.get("backup_id")->as_string_or("") : "";
        b.app_id = item.get("app_id") ? item.get("app_id")->as_string_or("") : "";
        b.variant = item.get("variant") ? item.get("variant")->as_string_or("") : "";
        b.display_name = item.get("display_name") ? item.get("display_name")->as_string_or("") : "";
        b.original_target_path = item.get("original_target_path") ? item.get("original_target_path")->as_string_or("") : "";
        b.backup_file_path = item.get("backup_file_path") ? item.get("backup_file_path")->as_string_or("") : "";
        b.version = item.get("version") ? item.get("version")->as_string_or("") : "";
        b.sha256 = item.get("sha256") ? item.get("sha256")->as_string_or("") : "";
        b.file_size = item.get("file_size") ? item.get("file_size")->as_uint(0) : 0;
        b.created_at_epoch = item.get("created_at_epoch") ? item.get("created_at_epoch")->as_int(0) : 0;
        b.verified = item.get("verified") && item.get("verified")->as_bool(false);
        if (b.backup_id.empty() || b.app_id.empty() || b.variant.empty() || b.original_target_path.empty() ||
            !Sha256::is_valid_hex_digest(b.sha256) || !has_nro_extension(b.backup_file_path) ||
            make_sd_path_key(path_dirname(b.backup_file_path)) != make_sd_path_key(paths_.backups_dir) ||
            !paths.insert(make_sd_path_key(b.backup_file_path)).second) {
            return FsStatus::fail("Invalid or duplicate backup record. Original index preserved");
        }
        records.push_back(std::move(b));
    }
    out = std::move(records);
    return FsStatus::success();
}

platform::FsStatus StateStore::save_backups(const std::vector<BackupRecord>& backups) {
    auto dir_st = ensure_directories();
    if (!dir_st.ok) return dir_st;

    JsonValue root = JsonValue::make_object();
    root.set("schema_version", kCurrentSchemaVersion);
    JsonValue arr = JsonValue::make_array();
    for (const auto& b : backups) {
        JsonValue o = JsonValue::make_object();
        o.set("backup_id", b.backup_id);
        o.set("app_id", b.app_id);
        o.set("variant", b.variant);
        o.set("display_name", b.display_name);
        o.set("original_target_path", b.original_target_path);
        o.set("backup_file_path", b.backup_file_path);
        o.set("version", b.version);
        o.set("sha256", b.sha256);
        o.set("file_size", static_cast<int64_t>(b.file_size));
        o.set("created_at_epoch", b.created_at_epoch);
        o.set("verified", b.verified);
        arr.push_back(std::move(o));
    }
    root.set("backups", std::move(arr));
    return fs_.write_file_atomic_sync(paths_.backups_index, root.dump(2) + "\n");
}

} // namespace nshb::core
