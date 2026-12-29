#include "core/updater.hpp"

#include "core/github_client.hpp"
#include "core/nro_parser.hpp"
#include "core/path_utils.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"

#include <algorithm>

namespace nshb::core {

namespace {

void emit_progress(const ProgressCallback& cb,
                   ProgressStage stage,
                   StageState state,
                   uint64_t done,
                   uint64_t total,
                   bool cancel_allowed,
                   const std::string& msg) {
    if (!cb) return;
    UpdateProgress p;
    p.stage = stage;
    p.state = state;
    p.bytes_done = done;
    p.bytes_total = total;
    p.cancel_allowed = cancel_allowed;
    p.message = msg;
    cb(p);
}

std::string sanitize_id_token(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "app" : out;
}

std::vector<std::string> build_manual_recovery_paths(const TransactionRecord& rec,
                                                     const StatePaths& paths,
                                                     const std::string& suspect_path = "") {
    std::vector<std::string> out;
    if (!rec.target_path.empty()) out.push_back("Target: " + rec.target_path);
    if (!rec.backup_path.empty()) out.push_back("Backup: " + rec.backup_path);
    if (!rec.recovery_old_path.empty()) out.push_back("Recovery copy: " + rec.recovery_old_path);
    if (!rec.staged_path.empty()) out.push_back("Staged file: " + rec.staged_path);
    if (!suspect_path.empty()) out.push_back("Suspect target copy: " + suspect_path);
    out.push_back("Journal: " + paths.journal_file);
    return out;
}

std::string format_blocked_message(const std::string& reason,
                                   const std::vector<std::string>& paths) {
    std::string msg = reason;
    if (!paths.empty()) {
        msg += " | Recovery paths: ";
        for (size_t i = 0; i < paths.size(); ++i) {
            if (i > 0) msg += "; ";
            msg += paths[i];
        }
    }
    return msg;
}

} // namespace

UpdaterEngine::UpdaterEngine(platform::IFileSystem& fs,
                             platform::IHttpClient& http,
                             const platform::IClock& clock,
                             StateStore& store,
                             const Catalog& catalog,
                             UpdaterConfig config)
    : fs_(fs),
      http_(http),
      clock_(clock),
      store_(store),
      catalog_(catalog),
      config_(std::move(config)) {}

std::string UpdaterEngine::make_transaction_id(const std::string& app_id,
                                               const std::vector<BackupRecord>& backups) {
    const auto prefix = "tx_" + std::to_string(clock_.now_epoch_seconds()) + "_";
    const auto token = sanitize_id_token(app_id);
    // Clocks repeat across launches. Skip both indexed IDs and orphan files.
    for (int attempt = 0; attempt < 4096; ++attempt) {
        const auto id = prefix + std::to_string(++tx_counter_) + "_" + token;
        const auto path = path_join(store_.paths().backups_dir, token + "_" + id + ".nro");
        if (std::any_of(backups.begin(), backups.end(), [&](const BackupRecord& b) {
            return b.backup_id == id || make_sd_path_key(b.backup_file_path) == make_sd_path_key(path);
        })) continue;
        bool used = false;
        if (!fs_.check_exists(path, used).ok) return {};
        if (used) continue;
        for (const auto* suffix : {".staged.nro", ".old.nro", ".suspect.nro",
                                   ".restore_staged.nro", ".restore_old.nro", ".restore_suspect.nro"}) {
            if (!fs_.check_exists(path_join(store_.paths().staging_dir, id + suffix), used).ok) return {};
            if (used) break;
        }
        if (!used) return id;
    }
    return {};
}

RecoveryReport UpdaterEngine::recover_on_startup() {
    RecoveryReport report;

    // Step 1: Check durable unresolved recovery lock FIRST on every launch. Never auto-unlock!
    auto lock = store_.load_recovery_lock();
    if (lock.exists) {
        report.had_pending_journal = true;
        report.recovered_cleanly = false;
        report.writes_blocked = true;
        writes_blocked_ = true;

        std::string reason = lock.valid && !lock.record.reason.empty()
            ? lock.record.reason
            : (!lock.error.empty() ? lock.error : "Unresolved manual recovery lock present");
        writes_blocked_reason_ = reason + " (see " + store_.paths().recovery_lock_file + " and docs/RECOVERY.md)";
        report.summary = "Unresolved recovery lock active at " + store_.paths().recovery_lock_file +
                         ": " + reason + ". Follow docs/RECOVERY.md to verify files and remove recovery_required.json.";

        report.manual_recovery_paths.push_back("Recovery lock: " + store_.paths().recovery_lock_file);
        if (lock.valid && !lock.record.preserved_journal_path.empty()) {
            report.manual_recovery_paths.push_back("Preserved journal: " + lock.record.preserved_journal_path);
        }
        if (fs_.exists(store_.paths().journal_file)) {
            report.manual_recovery_paths.push_back("Active journal: " + store_.paths().journal_file);
        }
        report.manual_recovery_paths.push_back("Backups: " + store_.paths().backups_dir);
        report.manual_recovery_paths.push_back("Staging: " + store_.paths().staging_dir);
        report.manual_recovery_paths.push_back(
            "Resolution: Verify target NRO SHA-256 per docs/RECOVERY.md, then remove recovery_required.json");
        return report;
    }

    auto jl = store_.load_journal();
    if (!jl.exists) {
        return report;
    }

    report.had_pending_journal = true;

    if (!jl.valid && jl.temporary) {
        // Never quarantine the wrong file or overwrite ambiguous recovery evidence.
        report.writes_blocked = writes_blocked_ = true;
        report.recovered_cleanly = false;
        report.summary = writes_blocked_reason_ = jl.error + ". Check journal.json.tmp and docs/RECOVERY.md";
        report.manual_recovery_paths = {store_.paths().journal_file, store_.paths().journal_file + ".tmp",
                                        store_.paths().staging_dir, store_.paths().backups_dir};
        return report;
    }
    if (!jl.valid) {
        std::string preserved_path;
        std::string marker_err;
        bool marker_ok = store_.quarantine_corrupt_journal(jl.error, preserved_path, marker_err);

        report.recovered_cleanly = false;
        report.writes_blocked = true;
        writes_blocked_ = true;
        if (marker_ok) {
            writes_blocked_reason_ = jl.error + "; recovery lock persisted at " + store_.paths().recovery_lock_file;
            report.summary = "Corrupt or unreadable active journal preserved at " + preserved_path +
                             " and recovery lock saved at " + store_.paths().recovery_lock_file +
                             ". Follow docs/RECOVERY.md to verify files and clear the lock.";
            report.manual_recovery_paths.push_back("Recovery lock: " + store_.paths().recovery_lock_file);
        } else {
            writes_blocked_reason_ = jl.error + "; failed writing recovery lock (" + marker_err +
                                     "), keeping journal in place at " + store_.paths().journal_file;
            report.summary = "Corrupt or unreadable active journal kept in place at " + store_.paths().journal_file +
                             " because recovery lock could not be written (" + marker_err +
                             "). Follow docs/RECOVERY.md before removing journal.json.";
        }
        report.manual_recovery_paths.push_back("Preserved journal: " + preserved_path);
        report.manual_recovery_paths.push_back("Backups: " + store_.paths().backups_dir);
        report.manual_recovery_paths.push_back("Staging: " + store_.paths().staging_dir);
        report.manual_recovery_paths.push_back(
            "Resolution: Follow docs/RECOVERY.md to verify target NRO, then remove recovery_required.json and journal.json");
        return report;
    }

    TransactionRecord rec = jl.record;
    const int64_t now = clock_.now_epoch_seconds();
    rec.updated_at_epoch = now;

    auto finish_blocked = [&](const std::string& detail, bool persist_journal) {
        rec.phase = TransactionPhase::NeedsManualRecovery;
        rec.outcome = "needs_manual_recovery";
        rec.error_detail = detail;
        if (persist_journal) {
            store_.write_journal(rec);
        }
        store_.append_history(rec);

        writes_blocked_ = true;
        writes_blocked_reason_ = detail;
        report.recovered_cleanly = false;
        report.writes_blocked = true;
        report.summary = detail;
        report.resolved_record = rec;
        report.manual_recovery_paths = build_manual_recovery_paths(rec, store_.paths());
        return report;
    };

    auto cleanup_temp_and_clear_journal = [&](bool remove_recovery, bool remove_staged, std::string& err_out) -> bool {
        if (remove_recovery && !rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            auto rm = fs_.remove_file(rec.recovery_old_path);
            if (!rm.ok) {
                err_out = "Failed removing temporary recovery file (" + rec.recovery_old_path + "): " + rm.error;
                return false;
            }
        }
        if (remove_staged && !rec.staged_path.empty() && fs_.exists(rec.staged_path)) {
            auto rm = fs_.remove_file(rec.staged_path);
            if (!rm.ok) {
                err_out = "Failed removing temporary staged file (" + rec.staged_path + "): " + rm.error;
                return false;
            }
        }
        auto clr = store_.clear_journal();
        if (!clr.ok) {
            err_out = "Failed clearing recovery journal (" + store_.paths().journal_file + "): " + clr.error;
            return false;
        }
        return true;
    };

    bool target_exists = false;
    auto target_status = fs_.check_exists(rec.target_path, target_exists);
    if (!target_status.ok) return finish_blocked(target_status.error, false);
    std::string target_hash;
    const bool target_hashed = target_exists && compute_file_sha256(fs_, rec.target_path, target_hash);

    // Case A: Verified new file is already present at target_path -> finish commit!
    if (target_hashed && !rec.new_sha256.empty() && target_hash == rec.new_sha256) {
        std::string clean_err;
        if (!cleanup_temp_and_clear_journal(true, true, clean_err)) {
            return finish_blocked(
                "Startup recovery verified new executable in place, but cleanup failed: " + clean_err,
                false);
        }
        rec.phase = TransactionPhase::Committed;
        rec.outcome = "recovered_commit";
        rec.error_detail = "Startup recovery verified new executable in place and finished commit";
        store_.append_history(rec);

        report.recovered_cleanly = true;
        report.summary = rec.error_detail;
        report.resolved_record = rec;
        return report;
    }

    // Case B: Original file is still intact at target_path -> keep original and clean staging!
    if (target_hashed && !rec.old_sha256.empty() && target_hash == rec.old_sha256) {
        std::string clean_err;
        if (!cleanup_temp_and_clear_journal(true, true, clean_err)) {
            return finish_blocked(
                "Startup recovery verified original executable intact, but cleanup failed: " + clean_err,
                false);
        }
        rec.phase = TransactionPhase::Canceled;
        rec.outcome = "recovered_original_intact";
        rec.error_detail = "Interrupted transaction recovered; original executable remained intact";
        store_.append_history(rec);

        report.recovered_cleanly = true;
        report.summary = rec.error_detail;
        report.resolved_record = rec;
        return report;
    }

    // Case C: Target is absent -> restore verified original from recovery_old_path or matching backup_path!
    if (!target_exists && !rec.old_sha256.empty()) {
        std::string verified_source;
        bool use_rename = false;

        if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            std::string h;
            if (compute_file_sha256(fs_, rec.recovery_old_path, h) && h == rec.old_sha256) {
                verified_source = rec.recovery_old_path;
                use_rename = true;
            }
        }
        if (verified_source.empty() && !rec.backup_path.empty() && fs_.exists(rec.backup_path)) {
            std::string h;
            if (compute_file_sha256(fs_, rec.backup_path, h) && h == rec.old_sha256) {
                verified_source = rec.backup_path;
                use_rename = false; // Keep permanent backup intact!
            }
        }

        if (!verified_source.empty()) {
            platform::FsStatus rst = use_rename
                ? fs_.rename_file(verified_source, rec.target_path)
                : fs_.copy_file_sync(verified_source, rec.target_path);

            std::string restored_hash;
            if (rst.ok && compute_file_sha256(fs_, rec.target_path, restored_hash) &&
                restored_hash == rec.old_sha256) {
                std::string clean_err;
                if (!cleanup_temp_and_clear_journal(true, true, clean_err)) {
                    return finish_blocked(
                        "Startup recovery restored verified original executable, but cleanup failed: " + clean_err,
                        false);
                }
                rec.phase = TransactionPhase::Canceled;
                rec.outcome = "recovered_restored_original";
                rec.error_detail = "Startup recovery restored verified original executable to " + rec.target_path;
                store_.append_history(rec);

                report.recovered_cleanly = true;
                report.summary = rec.error_detail;
                report.resolved_record = rec;
                return report;
            }
        }
    }

    // Case C2: Offline restore of an absent original target interrupted before installing the restored file.
    if (!target_exists &&
        rec.kind == TransactionKind::Restore &&
        rec.old_sha256.empty() &&
        (rec.phase == TransactionPhase::MovingOld || rec.phase == TransactionPhase::OldMoved)) {
        std::string clean_err;
        if (!cleanup_temp_and_clear_journal(false, true, clean_err)) {
            return finish_blocked(
                "Interrupted absent-target restore left original state intact, but cleanup failed: " + clean_err,
                false);
        }
        rec.phase = TransactionPhase::Canceled;
        rec.outcome = "recovered_original_absent";
        rec.error_detail = "Interrupted restore recovered; target remained absent and permanent backup is intact";
        store_.append_history(rec);

        report.recovered_cleanly = true;
        report.summary = rec.error_detail;
        report.resolved_record = rec;
        return report;
    }

    // Case D: Conflicting evidence -> preserve ALL copies, block writes, show exact manual paths!
    std::string detail;
    if (target_exists && !target_hashed) {
        detail = "Unable to read and verify existing target file (" + rec.target_path +
                 "); preserving all copies and blocking writes";
    } else if (target_exists) {
        detail = "Conflicting target hash on disk (" + target_hash.substr(0, 12) +
                 "); preserving all copies and blocking writes";
    } else {
        detail = "Target missing and no verified original copy could be restored; preserving all copies";
    }
    const bool already_blocked = (rec.phase == TransactionPhase::NeedsManualRecovery);
    return finish_blocked(detail, !already_blocked);
}

PreflightResult UpdaterEngine::preflight_update(const EvaluatedApp& app) const {
    PreflightResult res;
    if (writes_blocked_) {
        res.error = "Writes blocked pending manual recovery: " + writes_blocked_reason_;
        return res;
    }
    if (store_.has_unresolved_recovery()) {
        res.error = "Unresolved recovery state exists (" +
                    (store_.has_recovery_lock() ? store_.paths().recovery_lock_file : store_.paths().journal_file) +
                    "); resolve recovery per docs/RECOVERY.md before updating";
        return res;
    }
    if (app.eligibility != EligibilityStatus::ReadyToInstall ||
        !app.catalog_entry.has_value() ||
        !app.release.has_value() ||
        !app.matched_asset.has_value()) {
        res.error = "App is not eligible for single-file update: " + app.status_reason;
        return res;
    }

    const UserSettings current_settings = store_.load_settings_readonly();
    if (app.catalog_entry->support_status == SupportStatus::PilotCandidate &&
        fs_.exists(store_.paths().settings_file) &&
        !current_settings.allow_pilot_updates) {
        res.error = "Blocked: experimental pilot candidate updates require explicit opt-in in Settings";
        return res;
    }
    {
        auto fr = check_release_freshness(*app.release,
                                          clock_.now_epoch_seconds(),
                                          current_settings.cache_lifetime_seconds);
        if (!fr.fresh) {
            res.error = fr.reason;
            return res;
        }
    }

    if (app.expected_sha256.empty() || !Sha256::is_valid_hex_digest(app.expected_sha256)) {
        res.error = "Missing valid expected SHA-256 digest for release asset";
        return res;
    }

    const std::string& target = app.installed.original_path;
    if (!config_.self_executable_path.empty() &&
        make_sd_path_key(target) == make_sd_path_key(config_.self_executable_path)) {
        res.error = "Refusing to modify running executable";
        return res;
    }
    if (!fs_.exists(target) || !fs_.is_regular_file(target)) {
        res.error = "Target NRO no longer exists at: " + target;
        return res;
    }

    // Confirm writable storage
    if (!const_cast<platform::IFileSystem&>(fs_).is_writable_directory(path_dirname(target)) ||
        !const_cast<platform::IFileSystem&>(fs_).is_writable_directory(store_.paths().root_dir)) {
        res.error = "SD storage is not writable";
        return res;
    }

    auto current_size = fs_.file_size(target);
    if (!current_size.has_value()) {
        res.error = "Unable to stat current target file";
        return res;
    }

    std::string target_hash;
    std::string hash_err;
    if (!compute_file_sha256(fs_, target, target_hash, &hash_err)) {
        res.error = "Unable to hash current target: " + hash_err;
        return res;
    }

    const uint64_t expected_dl = app.matched_asset->size;
    if (expected_dl == 0 || expected_dl > app.catalog_entry->max_size_bytes) {
        res.error = "Release asset size exceeds catalog limit";
        return res;
    }

    res.required_free_bytes = expected_dl + *current_size +
                              config_.journal_overhead_bytes + config_.reserve_free_bytes;

    auto free_opt = fs_.free_space_bytes(path_dirname(target));
    if (!free_opt.has_value()) {
        res.error = "Unable to determine SD card free space";
        return res;
    }
    res.available_free_bytes = *free_opt;
    if (res.available_free_bytes < res.required_free_bytes) {
        res.error = "Insufficient free space (required " + std::to_string(res.required_free_bytes) +
                    " bytes, available " + std::to_string(res.available_free_bytes) + " bytes)";
        return res;
    }

    res.approval.app_id = app.catalog_entry->app_id;
    res.approval.variant = app.catalog_entry->variant;
    res.approval.target_path = target;
    res.approval.target_sha256 = target_hash;
    res.approval.target_size = *current_size;
    res.approval.old_version = app.installed.metadata.display_version;
    res.approval.new_version = app.release->tag_name;
    res.approval.release_id = app.release->release_id;
    res.approval.asset_id = app.matched_asset->asset_id;
    res.approval.download_url = app.matched_asset->download_url;
    res.approval.expected_size = expected_dl;
    res.approval.expected_sha256 = app.expected_sha256;
    res.ok = true;
    return res;
}

TransactionOutcome UpdaterEngine::execute_update(const EvaluatedApp& app,
                                                 const ApprovalToken& approval,
                                                 const ProgressCallback& on_progress,
                                                 const CancelCheckCallback& is_canceled) {
    TransactionOutcome out;
    if (writes_blocked_) {
        out.writes_blocked = true;
        out.message = "Writes blocked: " + writes_blocked_reason_;
        return out;
    }
    if (store_.has_unresolved_recovery()) {
        std::string rec_path = store_.has_recovery_lock()
            ? store_.paths().recovery_lock_file
            : store_.paths().journal_file;
        writes_blocked_ = true;
        writes_blocked_reason_ = "Unresolved recovery state present at " + rec_path +
                                 "; resolve recovery per docs/RECOVERY.md before updating";
        out.writes_blocked = true;
        out.manual_recovery_paths = {"Recovery: " + rec_path};
        out.message = format_blocked_message(writes_blocked_reason_, out.manual_recovery_paths);
        return out;
    }

    if (!app.catalog_entry.has_value() || !app.release.has_value() || !app.matched_asset.has_value()) {
        out.return_to_review = true;
        out.message = "Approval context incomplete; return to Review";
        return out;
    }

    // Validate approval binding before starting
    if (approval.target_path != app.installed.original_path ||
        approval.release_id != app.release->release_id ||
        approval.asset_id != app.matched_asset->asset_id ||
        approval.expected_sha256 != app.expected_sha256) {
        out.return_to_review = true;
        out.message = "Release or target changed since review; please review again";
        return out;
    }

    // Recheck release freshness and pilot opt-in immediately before starting a delayed operation!
    const UserSettings current_settings = store_.load_settings_readonly();
    if (app.catalog_entry->support_status == SupportStatus::PilotCandidate &&
        fs_.exists(store_.paths().settings_file) &&
        !current_settings.allow_pilot_updates) {
        out.return_to_review = true;
        out.message = "Experimental pilot candidate updates require explicit opt-in in Settings; returning to Review";
        return out;
    }
    {
        auto fr = check_release_freshness(*app.release,
                                          clock_.now_epoch_seconds(),
                                          current_settings.cache_lifetime_seconds);
        if (!fr.fresh) {
            out.return_to_review = true;
            out.message = "Release metadata is no longer fresh (" + fr.reason + "); returning to Review";
            return out;
        }
    }

    auto dir_st = store_.ensure_directories();
    if (!dir_st.ok) {
        out.message = "Failed to prepare updater directories: " + dir_st.error;
        return out;
    }

    const int64_t now = clock_.now_epoch_seconds();
    std::vector<BackupRecord> backups;
    auto index_status = store_.read_backup_index(backups);
    if (!index_status.ok) {
        out.message = index_status.error;
        return out;
    }
    const std::string tx_id = make_transaction_id(approval.app_id, backups);
    if (tx_id.empty()) {
        out.message = "Cannot allocate an unused backup and staging filename";
        return out;
    }

    TransactionRecord rec;
    rec.transaction_id = tx_id;
    rec.kind = TransactionKind::Update;
    rec.app_id = approval.app_id;
    rec.variant = approval.variant;
    rec.target_path = approval.target_path; // ALWAYS exact original path, NEVER remote filename/tag!
    rec.old_version = approval.old_version;
    rec.new_version = approval.new_version;
    rec.old_sha256 = approval.target_sha256;
    rec.new_sha256 = approval.expected_sha256;
    rec.release_id = approval.release_id;
    rec.asset_id = approval.asset_id;
    rec.staged_path = path_join(store_.paths().staging_dir, tx_id + ".staged.nro");
    rec.recovery_old_path = path_join(store_.paths().staging_dir, tx_id + ".old.nro");
    rec.backup_path = path_join(store_.paths().backups_dir,
                                sanitize_id_token(approval.app_id) + "_" + tx_id + ".nro");
    rec.started_at_epoch = now;
    rec.updated_at_epoch = now;

    bool journal_owned = false;
    bool staging_owned = false;

    auto fail_after_live_change_blocked = [&](ProgressStage stage,
                                              const std::string& reason,
                                              const std::string& suspect_path = "",
                                              bool persist_needs_recovery = true) {
        rec.phase = TransactionPhase::NeedsManualRecovery;
        rec.outcome = "needs_manual_recovery";
        rec.error_detail = reason;
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        if (persist_needs_recovery && journal_owned) {
            // Best-effort atomic update; if this fails, the previous valid journal stays intact on disk.
            store_.write_journal(rec);
        }
        store_.append_history(rec);

        writes_blocked_ = true;
        writes_blocked_reason_ = reason;
        out.ok = false;
        out.writes_blocked = true;
        out.record = rec;
        out.manual_recovery_paths = build_manual_recovery_paths(rec, store_.paths(), suspect_path);
        out.message = format_blocked_message(reason, out.manual_recovery_paths);
        emit_progress(on_progress, stage, StageState::Failed, 0, 0, true, out.message);
        return out;
    };

    auto fail_before_live_change = [&](ProgressStage stage, const std::string& msg, bool canceled = false) {
        std::string cleanup_err;
        if (staging_owned && fs_.exists(rec.staged_path)) {
            auto rm = fs_.remove_file(rec.staged_path);
            if (!rm.ok) {
                cleanup_err = "Failed removing staged file (" + rec.staged_path + "): " + rm.error;
            }
        }
        if (journal_owned) {
            if (!cleanup_err.empty()) {
                return fail_after_live_change_blocked(stage, msg + "; " + cleanup_err, "", false);
            }
            auto clr = store_.clear_journal();
            if (!clr.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    msg + "; failed clearing journal (" + store_.paths().journal_file + "): " + clr.error,
                    "",
                    false);
            }
        }
        rec.phase = canceled ? TransactionPhase::Canceled : TransactionPhase::Failed;
        rec.outcome = canceled ? "canceled" : "failed";
        rec.error_detail = cleanup_err.empty() ? msg : (msg + " (" + cleanup_err + ")");
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.append_history(rec);
        emit_progress(on_progress, stage, canceled ? StageState::Canceled : StageState::Failed, 0, 0, true, msg);
        out.ok = false;
        out.canceled = canceled;
        out.record = rec;
        out.message = rec.error_detail;
        return out;
    };

    auto rollback_after_live_change = [&](ProgressStage stage, const std::string& trigger_reason) {
        std::string verified_source;
        bool use_rename = false;
        if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            std::string h;
            if (compute_file_sha256(fs_, rec.recovery_old_path, h) && h == rec.old_sha256) {
                verified_source = rec.recovery_old_path;
                use_rename = true;
            }
        }
        if (verified_source.empty() && !rec.backup_path.empty() && fs_.exists(rec.backup_path)) {
            std::string h;
            if (compute_file_sha256(fs_, rec.backup_path, h) && h == rec.old_sha256) {
                verified_source = rec.backup_path;
                use_rename = false; // Preserve permanent backup intact!
            }
        }

        if (verified_source.empty()) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; no verified original copy available for immediate rollback");
        }

        std::string suspect_path;
        if (fs_.exists(rec.target_path)) {
            suspect_path = path_join(store_.paths().staging_dir, tx_id + ".suspect.nro");
            auto mv_bad = fs_.rename_file(rec.target_path, suspect_path);
            if (!mv_bad.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; unable to move suspect target aside for rollback: " + mv_bad.error);
            }
        }

        platform::FsStatus rb = use_rename
            ? fs_.rename_file(verified_source, rec.target_path)
            : fs_.copy_file_sync(verified_source, rec.target_path);

        std::string rb_hash;
        if (!rb.ok || !compute_file_sha256(fs_, rec.target_path, rb_hash) || rb_hash != rec.old_sha256) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; immediate rollback failed or target verification mismatched" +
                    (rb.ok ? "" : (": " + rb.error)),
                suspect_path);
        }

        // Target is verified identical to original bytes! Clean temp files and clear journal, checking every step.
        if (!suspect_path.empty() && fs_.exists(suspect_path)) {
            auto rm = fs_.remove_file(suspect_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; original executable restored, but failed removing suspect file: " + rm.error,
                    suspect_path,
                    false);
            }
        }
        if (!rec.staged_path.empty() && fs_.exists(rec.staged_path)) {
            auto rm = fs_.remove_file(rec.staged_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; original executable restored, but failed removing staged file: " + rm.error,
                    "",
                    false);
            }
        }
        if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            auto rm = fs_.remove_file(rec.recovery_old_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; original executable restored, but failed removing recovery copy: " + rm.error,
                    "",
                    false);
            }
        }
        auto clr = store_.clear_journal();
        if (!clr.ok) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; original executable restored, but failed clearing journal: " + clr.error,
                "",
                false);
        }

        rec.phase = TransactionPhase::Failed;
        rec.outcome = "rolled_back";
        rec.error_detail = trigger_reason + "; verified original executable restored";
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.append_history(rec);
        emit_progress(on_progress, stage, StageState::Failed, 0, 0, true, rec.error_detail);
        out.ok = false;
        out.writes_blocked = false;
        out.record = rec;
        out.message = rec.error_detail;
        return out;
    };

    // Re-check target hash right before downloading
    std::string live_hash;
    if (!compute_file_sha256(fs_, rec.target_path, live_hash) || live_hash != approval.target_sha256) {
        out.return_to_review = true;
        return fail_before_live_change(ProgressStage::Download,
                                       "Target executable changed before download; returning to Review");
    }

    // --- Step 2: Download (stream into unique temp file on same SD volume) ---
    emit_progress(on_progress, ProgressStage::Download, StageState::Active,
                  0, approval.expected_size, true, "Downloading " + app.matched_asset->name);

    platform::HttpRequest req;
    req.url = approval.download_url;
    req.headers["User-Agent"] = kAppUserAgent;
    req.headers["Accept"] = "application/octet-stream";
    req.connect_timeout_seconds = 15;
    req.transfer_timeout_seconds = 180;
    req.max_redirects = 5;
    req.max_response_bytes = std::min(app.catalog_entry->max_size_bytes, approval.expected_size);
    req.require_https = true;
    req.verify_tls = true;
    req.allowed_redirect_hosts = approved_github_download_hosts();

    Sha256 download_hasher;
    uint64_t bytes_written = 0;
    bool canceled_flag = false;
    bool size_exceeded = false;
    std::string write_error;

    platform::HttpResponse dl_resp;
    auto stream_st = fs_.open_write_stream(
        rec.staged_path,
        [&](const std::function<platform::FsStatus(const uint8_t*, size_t)>& write_chunk) -> platform::FsStatus {
            dl_resp = http_.download_stream(
                req,
                [&](const uint8_t* data, size_t len) -> bool {
                    if (is_canceled && is_canceled()) {
                        canceled_flag = true;
                        return false;
                    }
                    if (bytes_written + len > app.catalog_entry->max_size_bytes ||
                        bytes_written + len > approval.expected_size) {
                        size_exceeded = true;
                        return false;
                    }
                    auto wst = write_chunk(data, len);
                    if (!wst.ok) {
                        write_error = wst.error;
                        return false;
                    }
                    download_hasher.update(data, len);
                    bytes_written += len;
                    emit_progress(on_progress, ProgressStage::Download, StageState::Active,
                                  bytes_written, approval.expected_size, true, "Downloading...");
                    return true;
                },
                [&](uint64_t dl_now, uint64_t dl_total) -> bool {
                    if (is_canceled && is_canceled()) {
                        canceled_flag = true;
                        return false;
                    }
                    emit_progress(on_progress, ProgressStage::Download, StageState::Active,
                                  dl_now, dl_total > 0 ? dl_total : approval.expected_size, true, "Downloading...");
                    return true;
                });
            if (!write_error.empty()) {
                return platform::FsStatus::fail(write_error);
            }
            return platform::FsStatus::success();
        });

    staging_owned = stream_st.ok;
    if (canceled_flag || dl_resp.canceled || (is_canceled && is_canceled())) {
        return fail_before_live_change(ProgressStage::Download,
                                       "Download canceled; live app untouched", true);
    }
    if (size_exceeded) {
        return fail_before_live_change(ProgressStage::Download,
                                       "Download exceeded expected size ceiling");
    }
    if (!stream_st.ok) {
        return fail_before_live_change(ProgressStage::Download,
                                       "Failed writing staging file: " + stream_st.error);
    }
    if (!dl_resp.transport_ok || dl_resp.status_code != 200) {
        std::string msg = dl_resp.tls_error
            ? ("TLS verification failed during download: " + dl_resp.error_message)
            : ("Download failed (HTTP " + std::to_string(dl_resp.status_code) + "): " + dl_resp.error_message);
        return fail_before_live_change(ProgressStage::Download, msg);
    }
    emit_progress(on_progress, ProgressStage::Download, StageState::Completed,
                  bytes_written, approval.expected_size, true, "Download complete");

    // --- Step 3: Verify (size, SHA-256, NRO structure, catalog identity & variant) ---
    emit_progress(on_progress, ProgressStage::Verification, StageState::Active,
                  0, 1, true, "Verifying SHA-256 and NRO metadata");

    if (bytes_written != approval.expected_size) {
        return fail_before_live_change(
            ProgressStage::Verification,
            "Short or mismatched download size (got " + std::to_string(bytes_written) +
                ", expected " + std::to_string(approval.expected_size) + ")");
    }

    // Re-read and hash staged file from disk to catch silent SD write corruption too
    std::string staged_hash;
    if (!compute_file_sha256(fs_, rec.staged_path, staged_hash) ||
        staged_hash != approval.expected_sha256 ||
        staged_hash != download_hasher.finalize_hex()) {
        return fail_before_live_change(
            ProgressStage::Verification,
            "SHA-256 mismatch (expected " + approval.expected_sha256.substr(0, 16) +
                ", got " + staged_hash.substr(0, 16) + ")");
    }

    NroMetadata staged_meta = parse_nro_file(fs_, rec.staged_path);
    std::string id_err;
    if (!catalog_.verify_downloaded_nro_identity(*app.catalog_entry, staged_meta, &id_err)) {
        return fail_before_live_change(ProgressStage::Verification, id_err);
    }

    if (is_canceled && is_canceled()) {
        return fail_before_live_change(ProgressStage::Verification,
                                       "Canceled after verification; live app untouched", true);
    }
    emit_progress(on_progress, ProgressStage::Verification, StageState::Completed,
                  1, 1, true, "Digest and NRO metadata verified");

    // --- Step 4: Back up (recheck target hash, copy + verify independent backup, journal flush) ---
    emit_progress(on_progress, ProgressStage::Backup, StageState::Active,
                  0, 1, true, "Backing up current executable");

    std::string rechecked_hash;
    if (!compute_file_sha256(fs_, rec.target_path, rechecked_hash) ||
        rechecked_hash != approval.target_sha256) {
        out.return_to_review = true;
        return fail_before_live_change(ProgressStage::Backup,
                                       "Target file changed before backup; aborting safely");
    }

    rec.phase = TransactionPhase::BackingUp;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    auto jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_before_live_change(ProgressStage::Backup,
                                       "Failed to write recovery journal: " + jst.error);
    }
    journal_owned = true;

    auto cp_st = fs_.copy_file_sync(rec.target_path, rec.backup_path);
    if (!cp_st.ok) {
        // A failed exclusive create may refer to someone else's existing backup.
        return fail_before_live_change(ProgressStage::Backup,
                                       "Failed to create backup copy: " + cp_st.error);
    }

    std::string backup_hash;
    if (!compute_file_sha256(fs_, rec.backup_path, backup_hash) ||
        backup_hash != approval.target_sha256) {
        if (fs_.exists(rec.backup_path)) fs_.remove_file(rec.backup_path);
        return fail_before_live_change(ProgressStage::Backup,
                                       "Backup verification failed (hash mismatch)");
    }

    rec.phase = TransactionPhase::BackedUp;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_before_live_change(ProgressStage::Backup,
                                       "Failed to update journal after backup: " + jst.error);
    }

    // Persist backup entry in backups index BEFORE replacing live file
    {
        BackupRecord b;
        b.backup_id = tx_id;
        b.app_id = approval.app_id;
        b.variant = approval.variant;
        b.display_name = app.catalog_entry->display_name;
        b.original_target_path = rec.target_path;
        b.backup_file_path = rec.backup_path;
        b.version = approval.old_version;
        b.sha256 = backup_hash;
        b.file_size = approval.target_size;
        b.created_at_epoch = clock_.now_epoch_seconds();
        b.verified = true;
        backups.push_back(std::move(b));
        auto bst = store_.save_backups(backups);
        if (!bst.ok) {
            return fail_before_live_change(ProgressStage::Backup,
                                           "Failed to persist backup index: " + bst.error);
        }
    }

    if (is_canceled && is_canceled()) {
        return fail_before_live_change(ProgressStage::Backup,
                                       "Canceled after backup; live app untouched", true);
    }
    emit_progress(on_progress, ProgressStage::Backup, StageState::Completed,
                  1, 1, false, "Verified backup saved");

    // --- Step 5: Replace (cancellation DEFERRED during critical rename window!) ---
    emit_progress(on_progress, ProgressStage::Replacement, StageState::Active,
                  0, 2, false, "Replacing executable (do not power off)");

    rec.phase = TransactionPhase::MovingOld;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_before_live_change(ProgressStage::Replacement,
                                       "Failed to journal move-old phase: " + jst.error);
    }

    auto mv_old = fs_.rename_file(rec.target_path, rec.recovery_old_path);
    if (!mv_old.ok) {
        // Confirm target is still intact and untouched before cleaning up as pre-live failure
        std::string check_h;
        if (!fs_.exists(rec.recovery_old_path) &&
            fs_.exists(rec.target_path) &&
            compute_file_sha256(fs_, rec.target_path, check_h) &&
            check_h == approval.target_sha256) {
            return fail_before_live_change(ProgressStage::Replacement,
                                           "Could not move live executable: " + mv_old.error);
        }
        return fail_after_live_change_blocked(
            ProgressStage::Replacement,
            "Move-old failed in uncertain state: " + mv_old.error);
    }

    rec.phase = TransactionPhase::OldMoved;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        return rollback_after_live_change(
            ProgressStage::Replacement,
            "Journal flush failed after moving live executable (" + jst.error + ")");
    }

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Active,
                  1, 2, false, "Installing verified executable");

    auto mv_new = fs_.rename_file(rec.staged_path, rec.target_path);
    if (!mv_new.ok) {
        return rollback_after_live_change(
            ProgressStage::Replacement,
            "Rename of new executable failed (" + mv_new.error + ")");
    }

    rec.phase = TransactionPhase::NewInstalled;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_after_live_change_blocked(
            ProgressStage::Replacement,
            "Executable moved into place, but failed to update recovery journal (" + jst.error +
                "); restart to complete startup verification",
            "",
            false);
    }

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Completed,
                  2, 2, false, "Executable moved into place");

    // --- Final Verification ---
    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Active,
                  0, 1, false, "Verifying installed executable on SD");

    std::string installed_hash;
    if (!compute_file_sha256(fs_, rec.target_path, installed_hash) ||
        installed_hash != approval.expected_sha256) {
        return rollback_after_live_change(
            ProgressStage::FinalVerification,
            "Final SHA-256 verification of installed executable failed");
    }

    // Remove temporary recovery copy ONLY after final verification succeeded (keep permanent backup!)
    if (fs_.exists(rec.recovery_old_path)) {
        auto rm_rec = fs_.remove_file(rec.recovery_old_path);
        if (!rm_rec.ok) {
            return fail_after_live_change_blocked(
                ProgressStage::FinalVerification,
                "Update verified, but failed removing temporary recovery copy: " + rm_rec.error,
                "",
                false);
        }
    }
    if (fs_.exists(rec.staged_path)) {
        auto rm_st = fs_.remove_file(rec.staged_path);
        if (!rm_st.ok) {
            return fail_after_live_change_blocked(
                ProgressStage::FinalVerification,
                "Update verified, but failed removing temporary staged file: " + rm_st.error,
                "",
                false);
        }
    }
    auto clr_st = store_.clear_journal();
    if (!clr_st.ok) {
        return fail_after_live_change_blocked(
            ProgressStage::FinalVerification,
            "Update verified, but failed clearing recovery journal: " + clr_st.error,
            "",
            false);
    }

    rec.phase = TransactionPhase::Committed;
    rec.outcome = "success";
    rec.error_detail.clear();
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.append_history(rec);

    prune_old_backups_safe(rec);

    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Completed,
                  1, 1, true, "Update verified and complete");

    out.ok = true;
    out.record = rec;
    out.message = "Updated " + app.catalog_entry->display_name + " to " + approval.new_version;
    return out;
}

PreflightResult UpdaterEngine::preflight_restore(const BackupRecord& backup) const {
    PreflightResult res;
    if (writes_blocked_) {
        res.error = "Writes blocked pending manual recovery: " + writes_blocked_reason_;
        return res;
    }
    if (store_.has_unresolved_recovery()) {
        res.error = "Unresolved recovery state exists (" +
                    (store_.has_recovery_lock() ? store_.paths().recovery_lock_file : store_.paths().journal_file) +
                    "); resolve recovery per docs/RECOVERY.md before restoring";
        return res;
    }
    if (backup.original_target_path.empty() || !Sha256::is_valid_hex_digest(backup.sha256)) {
        res.error = "Invalid backup record metadata";
        return res;
    }
    if (!fs_.exists(backup.backup_file_path)) {
        res.error = "Backup file missing: " + backup.backup_file_path;
        return res;
    }

    std::string b_hash;
    if (!compute_file_sha256(fs_, backup.backup_file_path, b_hash) || b_hash != backup.sha256) {
        res.error = "Backup file failed SHA-256 verification";
        return res;
    }

    NroMetadata b_meta = parse_nro_file(fs_, backup.backup_file_path);
    if (!b_meta.valid_nro) {
        res.error = "Backup file is not a valid NRO: " + b_meta.error_reason;
        return res;
    }

    const std::string& target = backup.original_target_path;
    if (!config_.self_executable_path.empty() &&
        make_sd_path_key(target) == make_sd_path_key(config_.self_executable_path)) {
        res.error = "Refusing to overwrite running executable";
        return res;
    }

    if (!const_cast<platform::IFileSystem&>(fs_).is_writable_directory(path_dirname(target)) ||
        !const_cast<platform::IFileSystem&>(fs_).is_writable_directory(store_.paths().root_dir)) {
        res.error = "SD storage is not writable";
        return res;
    }

    std::string cur_hash;
    uint64_t cur_size = 0;
    std::string cur_version;
    if (fs_.exists(target)) {
        if (!compute_file_sha256(fs_, target, cur_hash)) {
            res.error = "Unable to hash current target before restore";
            return res;
        }
        cur_size = fs_.file_size(target).value_or(0);
        cur_version = parse_nro_file(fs_, target).display_version;
    }

    auto b_size = fs_.file_size(backup.backup_file_path).value_or(0);
    res.required_free_bytes = b_size + cur_size + config_.journal_overhead_bytes + config_.reserve_free_bytes;
    auto free_opt = fs_.free_space_bytes(path_dirname(target));
    if (!free_opt.has_value()) {
        res.error = "Unable to determine SD card free space";
        return res;
    }
    res.available_free_bytes = *free_opt;
    if (res.available_free_bytes < res.required_free_bytes) {
        res.error = "Insufficient free space for journaled restore";
        return res;
    }

    res.approval.app_id = backup.app_id;
    res.approval.variant = backup.variant;
    res.approval.target_path = target;
    res.approval.target_sha256 = cur_hash;
    res.approval.target_size = cur_size;
    res.approval.old_version = cur_version;
    res.approval.new_version = backup.version;
    res.approval.expected_size = b_size;
    res.approval.expected_sha256 = backup.sha256;
    res.ok = true;
    return res;
}

TransactionOutcome UpdaterEngine::execute_restore(const BackupRecord& backup,
                                                  const ApprovalToken& approval,
                                                  const ProgressCallback& on_progress,
                                                  const CancelCheckCallback& is_canceled) {
    TransactionOutcome out;
    if (writes_blocked_) {
        out.writes_blocked = true;
        out.message = "Writes blocked: " + writes_blocked_reason_;
        return out;
    }
    if (store_.has_unresolved_recovery()) {
        std::string rec_path = store_.has_recovery_lock()
            ? store_.paths().recovery_lock_file
            : store_.paths().journal_file;
        writes_blocked_ = true;
        writes_blocked_reason_ = "Unresolved recovery state present at " + rec_path +
                                 "; resolve recovery per docs/RECOVERY.md before restoring";
        out.writes_blocked = true;
        out.manual_recovery_paths = {"Recovery: " + rec_path};
        out.message = format_blocked_message(writes_blocked_reason_, out.manual_recovery_paths);
        return out;
    }

    // Validate restore approval binding before touching disk
    if (approval.app_id != backup.app_id ||
        approval.variant != backup.variant ||
        approval.target_path != backup.original_target_path ||
        approval.expected_sha256 != backup.sha256) {
        out.return_to_review = true;
        out.message = "Restore approval does not match selected backup; please review again";
        return out;
    }

    auto dir_st = store_.ensure_directories();
    if (!dir_st.ok) {
        out.message = "Failed to prepare updater directories: " + dir_st.error;
        return out;
    }

    const int64_t now = clock_.now_epoch_seconds();
    const std::string tx_id = make_transaction_id(approval.app_id + "_restore", {});
    if (tx_id.empty()) {
        out.message = "Cannot allocate unused restore staging files";
        return out;
    }

    TransactionRecord rec;
    rec.transaction_id = tx_id;
    rec.kind = TransactionKind::Restore;
    rec.app_id = approval.app_id;
    rec.variant = approval.variant;
    rec.target_path = approval.target_path;
    rec.old_version = approval.old_version;
    rec.new_version = approval.new_version;
    rec.old_sha256 = approval.target_sha256;
    rec.new_sha256 = approval.expected_sha256;
    rec.staged_path = path_join(store_.paths().staging_dir, tx_id + ".restore_staged.nro");
    rec.recovery_old_path = path_join(store_.paths().staging_dir, tx_id + ".restore_old.nro");
    rec.backup_path = backup.backup_file_path;
    rec.started_at_epoch = now;
    rec.updated_at_epoch = now;

    bool journal_owned = false;
    bool staging_owned = false;

    auto fail_after_live_change_blocked = [&](ProgressStage stage,
                                              const std::string& reason,
                                              const std::string& suspect_path = "",
                                              bool persist_needs_recovery = true) {
        rec.phase = TransactionPhase::NeedsManualRecovery;
        rec.outcome = "needs_manual_recovery";
        rec.error_detail = reason;
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        if (persist_needs_recovery && journal_owned) {
            store_.write_journal(rec);
        }
        store_.append_history(rec);

        writes_blocked_ = true;
        writes_blocked_reason_ = reason;
        out.ok = false;
        out.writes_blocked = true;
        out.record = rec;
        out.manual_recovery_paths = build_manual_recovery_paths(rec, store_.paths(), suspect_path);
        out.message = format_blocked_message(reason, out.manual_recovery_paths);
        emit_progress(on_progress, stage, StageState::Failed, 0, 0, true, out.message);
        return out;
    };

    auto fail_before_live_change = [&](ProgressStage stg, const std::string& msg, bool canceled = false) {
        std::string cleanup_err;
        if (staging_owned && fs_.exists(rec.staged_path)) {
            auto rm = fs_.remove_file(rec.staged_path);
            if (!rm.ok) {
                cleanup_err = "Failed removing staged restore file (" + rec.staged_path + "): " + rm.error;
            }
        }
        if (journal_owned) {
            if (!cleanup_err.empty()) {
                return fail_after_live_change_blocked(stg, msg + "; " + cleanup_err, "", false);
            }
            auto clr = store_.clear_journal();
            if (!clr.ok) {
                return fail_after_live_change_blocked(
                    stg,
                    msg + "; failed clearing journal (" + store_.paths().journal_file + "): " + clr.error,
                    "",
                    false);
            }
        }
        rec.phase = canceled ? TransactionPhase::Canceled : TransactionPhase::Failed;
        rec.outcome = canceled ? "canceled" : "failed";
        rec.error_detail = cleanup_err.empty() ? msg : (msg + " (" + cleanup_err + ")");
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.append_history(rec);
        emit_progress(on_progress, stg, canceled ? StageState::Canceled : StageState::Failed, 0, 0, true, msg);
        out.ok = false;
        out.canceled = canceled;
        out.record = rec;
        out.message = rec.error_detail;
        return out;
    };

    auto rollback_after_live_change = [&](ProgressStage stage, const std::string& trigger_reason) {
        // For Restore, recovery_old_path holds the newer live executable; never substitute backup_path (the older version).
        if (rec.recovery_old_path.empty() || !fs_.exists(rec.recovery_old_path)) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; recovery copy of previous live executable is missing");
        }
        std::string rec_hash;
        if (!compute_file_sha256(fs_, rec.recovery_old_path, rec_hash) || rec_hash != rec.old_sha256) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; recovery copy failed SHA-256 verification before rollback");
        }

        std::string suspect_path;
        if (fs_.exists(rec.target_path)) {
            suspect_path = path_join(store_.paths().staging_dir, tx_id + ".restore_suspect.nro");
            auto mv_bad = fs_.rename_file(rec.target_path, suspect_path);
            if (!mv_bad.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; unable to move suspect target aside for rollback: " + mv_bad.error);
            }
        }

        auto rb = fs_.rename_file(rec.recovery_old_path, rec.target_path);
        std::string rb_hash;
        if (!rb.ok || !compute_file_sha256(fs_, rec.target_path, rb_hash) || rb_hash != rec.old_sha256) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; immediate rollback to previous live executable failed" +
                    (rb.ok ? " (verification mismatch)" : (": " + rb.error)),
                suspect_path);
        }

        // Previous live executable is verified back in place! Clean temp files and clear journal, checking every result.
        if (!suspect_path.empty() && fs_.exists(suspect_path)) {
            auto rm = fs_.remove_file(suspect_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; previous executable restored, but failed removing suspect file: " + rm.error,
                    suspect_path,
                    false);
            }
        }
        if (fs_.exists(rec.staged_path)) {
            auto rm = fs_.remove_file(rec.staged_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; previous executable restored, but failed removing staged file: " + rm.error,
                    "",
                    false);
            }
        }
        if (fs_.exists(rec.recovery_old_path)) {
            auto rm = fs_.remove_file(rec.recovery_old_path);
            if (!rm.ok) {
                return fail_after_live_change_blocked(
                    stage,
                    trigger_reason + "; previous executable restored, but failed removing recovery copy: " + rm.error,
                    "",
                    false);
            }
        }
        auto clr = store_.clear_journal();
        if (!clr.ok) {
            return fail_after_live_change_blocked(
                stage,
                trigger_reason + "; previous executable restored, but failed clearing journal: " + clr.error,
                "",
                false);
        }

        rec.phase = TransactionPhase::Failed;
        rec.outcome = "restore_rolled_back";
        rec.error_detail = trigger_reason + "; verified previous live executable restored";
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.append_history(rec);
        emit_progress(on_progress, stage, StageState::Failed, 0, 0, true, rec.error_detail);
        out.ok = false;
        out.writes_blocked = false;
        out.record = rec;
        out.message = rec.error_detail;
        return out;
    };

    // Stage an independent copy of the verified backup so the backup itself stays untouched
    emit_progress(on_progress, ProgressStage::Verification, StageState::Active,
                  0, 1, true, "Verifying offline backup");

    std::string b_hash;
    if (!compute_file_sha256(fs_, backup.backup_file_path, b_hash) || b_hash != backup.sha256) {
        return fail_before_live_change(ProgressStage::Verification, "Backup SHA-256 verification failed");
    }
    auto cp = fs_.copy_file_sync(backup.backup_file_path, rec.staged_path);
    staging_owned = cp.ok;
    if (!cp.ok) {
        return fail_before_live_change(ProgressStage::Verification, "Failed staging backup copy: " + cp.error);
    }
    std::string staged_hash;
    if (!compute_file_sha256(fs_, rec.staged_path, staged_hash) || staged_hash != backup.sha256) {
        return fail_before_live_change(ProgressStage::Verification, "Staged backup copy failed verification");
    }

    if (is_canceled && is_canceled()) {
        return fail_before_live_change(ProgressStage::Verification, "Restore canceled; live app untouched", true);
    }
    emit_progress(on_progress, ProgressStage::Verification, StageState::Completed,
                  1, 1, false, "Backup verified");

    // Verify current target matches approval before moving
    const bool had_target = fs_.exists(rec.target_path);
    if (had_target) {
        std::string cur_h;
        if (approval.target_sha256.empty() ||
            !compute_file_sha256(fs_, rec.target_path, cur_h) ||
            cur_h != approval.target_sha256) {
            out.return_to_review = true;
            return fail_before_live_change(ProgressStage::Backup, "Current executable changed since restore confirmation");
        }
    } else {
        if (!approval.target_sha256.empty()) {
            out.return_to_review = true;
            return fail_before_live_change(ProgressStage::Backup, "Target executable disappeared since restore confirmation");
        }
        rec.recovery_old_path.clear();
    }

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Active,
                  0, 2, false, "Restoring executable (do not power off)");

    rec.phase = TransactionPhase::MovingOld;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    auto jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_before_live_change(ProgressStage::Replacement, "Failed writing restore journal: " + jst.error);
    }
    journal_owned = true;

    if (had_target) {
        auto mv_old = fs_.rename_file(rec.target_path, rec.recovery_old_path);
        if (!mv_old.ok) {
            std::string check_h;
            if (!fs_.exists(rec.recovery_old_path) &&
                fs_.exists(rec.target_path) &&
                compute_file_sha256(fs_, rec.target_path, check_h) &&
                check_h == approval.target_sha256) {
                return fail_before_live_change(ProgressStage::Replacement,
                                               "Failed moving current executable: " + mv_old.error);
            }
            return fail_after_live_change_blocked(
                ProgressStage::Replacement,
                "Moving current executable failed in uncertain state: " + mv_old.error);
        }
    }

    rec.phase = TransactionPhase::OldMoved;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        if (had_target) {
            return rollback_after_live_change(
                ProgressStage::Replacement,
                "Failed writing restore OldMoved journal (" + jst.error + ")");
        }
        return fail_before_live_change(ProgressStage::Replacement,
                                       "Failed writing restore OldMoved journal: " + jst.error);
    }

    auto mv_new = fs_.rename_file(rec.staged_path, rec.target_path);
    if (!mv_new.ok) {
        if (had_target) {
            return rollback_after_live_change(
                ProgressStage::Replacement,
                "Failed installing restored executable (" + mv_new.error + ")");
        }
        if (!fs_.exists(rec.target_path)) {
            return fail_before_live_change(ProgressStage::Replacement,
                                           "Failed installing restored executable: " + mv_new.error);
        }
        return fail_after_live_change_blocked(
            ProgressStage::Replacement,
            "Restore rename failed in uncertain state (target unexpectedly exists): " + mv_new.error);
    }

    rec.phase = TransactionPhase::NewInstalled;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        return fail_after_live_change_blocked(
            ProgressStage::Replacement,
            "Restored executable moved into place, but failed updating recovery journal (" + jst.error +
                "); restart to complete startup verification",
            "",
            false);
    }

    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Active,
                  0, 1, false, "Verifying restored executable");

    std::string restored_hash;
    if (!compute_file_sha256(fs_, rec.target_path, restored_hash) || restored_hash != backup.sha256) {
        if (had_target) {
            return rollback_after_live_change(
                ProgressStage::FinalVerification,
                "Restored executable failed final SHA-256 verification");
        }
        return fail_after_live_change_blocked(
            ProgressStage::FinalVerification,
            "Restored executable failed final SHA-256 verification (original target was absent; preserving all copies)");
    }

    if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
        auto rm_rec = fs_.remove_file(rec.recovery_old_path);
        if (!rm_rec.ok) {
            return fail_after_live_change_blocked(
                ProgressStage::FinalVerification,
                "Restore verified, but failed removing temporary recovery copy: " + rm_rec.error,
                "",
                false);
        }
    }
    if (fs_.exists(rec.staged_path)) {
        auto rm_st = fs_.remove_file(rec.staged_path);
        if (!rm_st.ok) {
            return fail_after_live_change_blocked(
                ProgressStage::FinalVerification,
                "Restore verified, but failed removing temporary staged file: " + rm_st.error,
                "",
                false);
        }
    }
    auto clr_st = store_.clear_journal();
    if (!clr_st.ok) {
        return fail_after_live_change_blocked(
            ProgressStage::FinalVerification,
            "Restore verified, but failed clearing recovery journal: " + clr_st.error,
            "",
            false);
    }

    rec.phase = TransactionPhase::Committed;
    rec.outcome = "restore_success";
    rec.error_detail.clear();
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.append_history(rec);

    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Completed,
                  1, 1, true, "Offline restore verified and complete");

    out.ok = true;
    out.record = rec;
    out.message = "Restored " + backup.display_name + " (" + backup.version + ")";
    return out;
}

std::vector<BackupRecord> UpdaterEngine::list_verified_backups(std::vector<std::string>* warnings) {
    auto backups = store_.load_backups(warnings);
    for (auto& b : backups) {
        b.verified = false;
        if (!fs_.exists(b.backup_file_path)) continue;
        std::string h;
        if (compute_file_sha256(fs_, b.backup_file_path, h) && h == b.sha256) {
            b.verified = true;
        }
    }
    // Sort newest first
    std::sort(backups.begin(), backups.end(), [](const BackupRecord& a, const BackupRecord& b) {
        return a.created_at_epoch > b.created_at_epoch;
    });
    return backups;
}

void UpdaterEngine::prune_old_backups_safe(const TransactionRecord& current) {
    if (writes_blocked_ || store_.has_unresolved_recovery()) {
        return;
    }
    const int keep_limit = std::max(1, config_.max_backups_per_app);
    std::vector<BackupRecord> backups;
    if (!store_.read_backup_index(backups).ok) return;
    const auto target = make_sd_path_key(current.target_path);
    std::vector<size_t> app_indices;
    for (size_t i = 0; i < backups.size(); ++i) {
        if (backups[i].app_id == current.app_id && backups[i].variant == current.variant &&
            make_sd_path_key(backups[i].original_target_path) == target) {
            app_indices.push_back(i);
        }
    }
    if (static_cast<int>(app_indices.size()) <= keep_limit) {
        return;
    }

    // Keep the just-verified copy even when the clock has moved backwards.
    std::sort(app_indices.begin(), app_indices.end(), [&](size_t a, size_t b) {
        const auto& x = backups[a];
        const auto& y = backups[b];
        if (x.created_at_epoch != y.created_at_epoch) return x.created_at_epoch > y.created_at_epoch;
        return a > b;
    });
    std::vector<bool> drop(backups.size(), false);
    int kept = 1;
    for (size_t idx : app_indices) {
        const auto& b = backups[idx];
        if (b.backup_file_path == current.backup_path) continue;
        if (kept < keep_limit) {
            ++kept;
            continue;
        }
        drop[idx] = true;
    }
    std::vector<BackupRecord> remaining;
    for (size_t i = 0; i < backups.size(); ++i) {
        if (!drop[i]) remaining.push_back(backups[i]);
    }
    // Never delete any bytes if the updated index cannot be persisted.
    if (!store_.save_backups(remaining).ok) return;
    for (size_t idx : app_indices) {
        if (drop[idx] && !fs_.remove_file(backups[idx].backup_file_path).ok) {
            remaining.push_back(backups[idx]);
            (void)store_.save_backups(remaining);
        }
    }
}

} // namespace nshb::core
