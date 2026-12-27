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

std::string UpdaterEngine::make_transaction_id(const std::string& app_id) {
    ++tx_counter_;
    return "tx_" + std::to_string(clock_.now_epoch_seconds()) + "_" +
           std::to_string(tx_counter_) + "_" + sanitize_id_token(app_id);
}

RecoveryReport UpdaterEngine::recover_on_startup() {
    RecoveryReport report;
    auto jl = store_.load_journal();
    if (!jl.exists) {
        return report;
    }

    report.had_pending_journal = true;

    if (!jl.valid) {
        report.recovered_cleanly = false;
        report.writes_blocked = true;
        writes_blocked_ = true;
        writes_blocked_reason_ = "Corrupt recovery journal preserved; manual check required";
        report.summary = "Active journal was unreadable and preserved at: " + jl.preserved_corrupt_path;
        report.manual_recovery_paths.push_back(jl.preserved_corrupt_path);
        report.manual_recovery_paths.push_back(store_.paths().backups_dir);
        report.manual_recovery_paths.push_back(store_.paths().staging_dir);
        return report;
    }

    TransactionRecord rec = jl.record;
    const int64_t now = clock_.now_epoch_seconds();
    rec.updated_at_epoch = now;

    const bool target_exists = fs_.exists(rec.target_path);
    std::string target_hash;
    if (target_exists) {
        compute_file_sha256(fs_, rec.target_path, target_hash);
    }

    // Case A: Verified new file is already present at target_path -> finish commit!
    if (target_exists && !rec.new_sha256.empty() && target_hash == rec.new_sha256) {
        if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            fs_.remove_file(rec.recovery_old_path);
        }
        if (!rec.staged_path.empty() && fs_.exists(rec.staged_path)) {
            fs_.remove_file(rec.staged_path);
        }
        rec.phase = TransactionPhase::Committed;
        rec.outcome = "recovered_commit";
        rec.error_detail = "Startup recovery verified new executable in place and finished commit";
        store_.append_history(rec);
        store_.clear_journal();

        report.recovered_cleanly = true;
        report.summary = rec.error_detail;
        report.resolved_record = rec;
        return report;
    }

    // Case B: Original file is still intact at target_path -> keep original and clean staging!
    if (target_exists && !rec.old_sha256.empty() && target_hash == rec.old_sha256) {
        if (!rec.staged_path.empty() && fs_.exists(rec.staged_path)) {
            fs_.remove_file(rec.staged_path);
        }
        if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
            fs_.remove_file(rec.recovery_old_path);
        }
        rec.phase = TransactionPhase::Canceled;
        rec.outcome = "recovered_original_intact";
        rec.error_detail = "Interrupted transaction recovered; original executable remained intact";
        store_.append_history(rec);
        store_.clear_journal();

        report.recovered_cleanly = true;
        report.summary = rec.error_detail;
        report.resolved_record = rec;
        return report;
    }

    // Case C: Target is absent -> restore verified original from recovery_old_path or backup_path!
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
                if (!rec.staged_path.empty() && fs_.exists(rec.staged_path)) {
                    fs_.remove_file(rec.staged_path);
                }
                if (!rec.recovery_old_path.empty() && fs_.exists(rec.recovery_old_path)) {
                    fs_.remove_file(rec.recovery_old_path);
                }
                rec.phase = TransactionPhase::Canceled;
                rec.outcome = "recovered_restored_original";
                rec.error_detail = "Startup recovery restored verified original executable to " + rec.target_path;
                store_.append_history(rec);
                store_.clear_journal();

                report.recovered_cleanly = true;
                report.summary = rec.error_detail;
                report.resolved_record = rec;
                return report;
            }
        }
    }

    // Case D: Conflicting evidence -> preserve ALL copies, block writes, show exact manual paths!
    rec.phase = TransactionPhase::NeedsManualRecovery;
    rec.outcome = "needs_manual_recovery";
    rec.error_detail = target_exists
        ? ("Conflicting target hash on disk (" + target_hash.substr(0, 12) +
           "); preserving all copies and blocking writes")
        : "Target missing and no verified original copy could be restored; preserving all copies";
    store_.write_journal(rec);
    store_.append_history(rec);

    writes_blocked_ = true;
    writes_blocked_reason_ = rec.error_detail;
    report.recovered_cleanly = false;
    report.writes_blocked = true;
    report.summary = rec.error_detail;
    report.resolved_record = rec;

    report.manual_recovery_paths.push_back("Target: " + rec.target_path);
    if (!rec.backup_path.empty()) report.manual_recovery_paths.push_back("Backup: " + rec.backup_path);
    if (!rec.recovery_old_path.empty()) report.manual_recovery_paths.push_back("Recovery copy: " + rec.recovery_old_path);
    if (!rec.staged_path.empty()) report.manual_recovery_paths.push_back("Staged file: " + rec.staged_path);
    report.manual_recovery_paths.push_back("Journal: " + store_.paths().journal_file);

    return report;
}

PreflightResult UpdaterEngine::preflight_update(const EvaluatedApp& app) const {
    PreflightResult res;
    if (writes_blocked_) {
        res.error = "Writes blocked pending manual recovery: " + writes_blocked_reason_;
        return res;
    }
    if (store_.has_active_journal()) {
        res.error = "An unfinished transaction journal exists; restart recovery before updating";
        return res;
    }
    if (app.eligibility != EligibilityStatus::ReadyToInstall ||
        !app.catalog_entry.has_value() ||
        !app.release.has_value() ||
        !app.matched_asset.has_value()) {
        res.error = "App is not eligible for single-file update: " + app.status_reason;
        return res;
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

    auto dir_st = store_.ensure_directories();
    if (!dir_st.ok) {
        out.message = "Failed to prepare updater directories: " + dir_st.error;
        return out;
    }

    const int64_t now = clock_.now_epoch_seconds();
    const std::string tx_id = make_transaction_id(approval.app_id);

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

    auto cleanup_temp_only = [&]() {
        if (fs_.exists(rec.staged_path)) fs_.remove_file(rec.staged_path);
        if (fs_.exists(rec.recovery_old_path)) fs_.remove_file(rec.recovery_old_path);
    };

    auto fail_before_live_change = [&](ProgressStage stage, const std::string& msg, bool canceled = false) {
        cleanup_temp_only();
        rec.phase = canceled ? TransactionPhase::Canceled : TransactionPhase::Failed;
        rec.outcome = canceled ? "canceled" : "failed";
        rec.error_detail = msg;
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.clear_journal();
        store_.append_history(rec);
        emit_progress(on_progress, stage, canceled ? StageState::Canceled : StageState::Failed, 0, 0, true, msg);
        out.ok = false;
        out.canceled = canceled;
        out.record = rec;
        out.message = msg;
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

    auto cp_st = fs_.copy_file_sync(rec.target_path, rec.backup_path);
    if (!cp_st.ok) {
        if (fs_.exists(rec.backup_path)) fs_.remove_file(rec.backup_path);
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
        auto backups = store_.load_backups();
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
        // Target may still be intact; keep backup & journal if uncertain
        std::string check_h;
        if (fs_.exists(rec.target_path) && compute_file_sha256(fs_, rec.target_path, check_h) &&
            check_h == approval.target_sha256) {
            return fail_before_live_change(ProgressStage::Replacement,
                                           "Could not move live executable: " + mv_old.error);
        }
        writes_blocked_ = true;
        writes_blocked_reason_ = "Move-old failed in uncertain state: " + mv_old.error;
        out.writes_blocked = true;
        out.record = rec;
        out.message = writes_blocked_reason_;
        return out;
    }

    rec.phase = TransactionPhase::OldMoved;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    jst = store_.write_journal(rec);
    if (!jst.ok) {
        // Attempt immediate rollback to original path!
        if (fs_.rename_file(rec.recovery_old_path, rec.target_path).ok) {
            return fail_before_live_change(ProgressStage::Replacement,
                                           "Journal flush failed; rolled back original executable");
        }
        writes_blocked_ = true;
        writes_blocked_reason_ = "Journal flush failed after moving old file; run startup recovery";
        out.writes_blocked = true;
        out.record = rec;
        out.message = writes_blocked_reason_;
        return out;
    }

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Active,
                  1, 2, false, "Installing verified executable");

    auto mv_new = fs_.rename_file(rec.staged_path, rec.target_path);
    if (!mv_new.ok) {
        // Roll back immediately from recovery_old_path
        auto rb = fs_.rename_file(rec.recovery_old_path, rec.target_path);
        std::string rb_hash;
        if (rb.ok && compute_file_sha256(fs_, rec.target_path, rb_hash) && rb_hash == approval.target_sha256) {
            return fail_before_live_change(ProgressStage::Replacement,
                                           "Rename of new file failed (" + mv_new.error +
                                               "); original executable restored");
        }
        writes_blocked_ = true;
        writes_blocked_reason_ = "Rename failed and automatic rollback could not complete; run recovery";
        out.writes_blocked = true;
        out.record = rec;
        out.message = writes_blocked_reason_;
        return out;
    }

    rec.phase = TransactionPhase::NewInstalled;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.write_journal(rec);

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Completed,
                  2, 2, false, "Executable moved into place");

    // --- Final Verification ---
    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Active,
                  0, 1, false, "Verifying installed executable on SD");

    std::string installed_hash;
    if (!compute_file_sha256(fs_, rec.target_path, installed_hash) ||
        installed_hash != approval.expected_sha256) {
        // Attempt immediate rollback from verified backup/recovery_old_path
        fs_.remove_file(rec.target_path);
        auto rb = fs_.exists(rec.recovery_old_path)
            ? fs_.rename_file(rec.recovery_old_path, rec.target_path)
            : fs_.copy_file_sync(rec.backup_path, rec.target_path);
        std::string rb_h;
        if (rb.ok && compute_file_sha256(fs_, rec.target_path, rb_h) && rb_h == approval.target_sha256) {
            return fail_before_live_change(ProgressStage::FinalVerification,
                                           "Final hash check failed; original executable restored");
        }
        writes_blocked_ = true;
        writes_blocked_reason_ = "Final verification failed; manual recovery required";
        out.writes_blocked = true;
        out.record = rec;
        out.message = writes_blocked_reason_;
        return out;
    }

    rec.phase = TransactionPhase::Committed;
    rec.outcome = "success";
    rec.error_detail.clear();
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.append_history(rec);

    // Remove temporary recovery copy ONLY after final verification succeeded (keep permanent backup!)
    if (fs_.exists(rec.recovery_old_path)) {
        fs_.remove_file(rec.recovery_old_path);
    }
    store_.clear_journal();
    prune_old_backups_safe(approval.app_id, rec.backup_path);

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
    if (store_.has_active_journal()) {
        res.error = "Unfinished journal present; recover before restoring";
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

    auto dir_st = store_.ensure_directories();
    if (!dir_st.ok) {
        out.message = "Failed to prepare updater directories: " + dir_st.error;
        return out;
    }

    const int64_t now = clock_.now_epoch_seconds();
    const std::string tx_id = make_transaction_id(approval.app_id + "_restore");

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

    auto fail_clean = [&](ProgressStage stg, const std::string& msg, bool canceled = false) {
        if (fs_.exists(rec.staged_path)) fs_.remove_file(rec.staged_path);
        if (fs_.exists(rec.recovery_old_path)) fs_.remove_file(rec.recovery_old_path);
        rec.phase = canceled ? TransactionPhase::Canceled : TransactionPhase::Failed;
        rec.outcome = canceled ? "canceled" : "failed";
        rec.error_detail = msg;
        rec.updated_at_epoch = clock_.now_epoch_seconds();
        store_.clear_journal();
        store_.append_history(rec);
        emit_progress(on_progress, stg, canceled ? StageState::Canceled : StageState::Failed, 0, 0, true, msg);
        out.ok = false;
        out.canceled = canceled;
        out.record = rec;
        out.message = msg;
        return out;
    };

    // Stage an independent copy of the verified backup so the backup itself stays untouched
    emit_progress(on_progress, ProgressStage::Verification, StageState::Active,
                  0, 1, true, "Verifying offline backup");

    std::string b_hash;
    if (!compute_file_sha256(fs_, backup.backup_file_path, b_hash) || b_hash != backup.sha256) {
        return fail_clean(ProgressStage::Verification, "Backup SHA-256 verification failed");
    }
    auto cp = fs_.copy_file_sync(backup.backup_file_path, rec.staged_path);
    if (!cp.ok) {
        return fail_clean(ProgressStage::Verification, "Failed staging backup copy: " + cp.error);
    }
    std::string staged_hash;
    if (!compute_file_sha256(fs_, rec.staged_path, staged_hash) || staged_hash != backup.sha256) {
        return fail_clean(ProgressStage::Verification, "Staged backup copy failed verification");
    }

    if (is_canceled && is_canceled()) {
        return fail_clean(ProgressStage::Verification, "Restore canceled; live app untouched", true);
    }
    emit_progress(on_progress, ProgressStage::Verification, StageState::Completed,
                  1, 1, false, "Backup verified");

    // Verify current target matches approval before moving
    const bool had_target = fs_.exists(rec.target_path);
    if (had_target) {
        std::string cur_h;
        if (!compute_file_sha256(fs_, rec.target_path, cur_h) || cur_h != approval.target_sha256) {
            out.return_to_review = true;
            return fail_clean(ProgressStage::Backup, "Current executable changed since restore confirmation");
        }
    }

    emit_progress(on_progress, ProgressStage::Replacement, StageState::Active,
                  0, 2, false, "Restoring executable (do not power off)");

    rec.phase = TransactionPhase::MovingOld;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    if (!store_.write_journal(rec).ok) {
        return fail_clean(ProgressStage::Replacement, "Failed writing restore journal");
    }

    if (had_target) {
        auto mv_old = fs_.rename_file(rec.target_path, rec.recovery_old_path);
        if (!mv_old.ok) {
            return fail_clean(ProgressStage::Replacement, "Failed moving current executable: " + mv_old.error);
        }
    }

    rec.phase = TransactionPhase::OldMoved;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.write_journal(rec);

    auto mv_new = fs_.rename_file(rec.staged_path, rec.target_path);
    if (!mv_new.ok) {
        if (had_target && fs_.exists(rec.recovery_old_path)) {
            fs_.rename_file(rec.recovery_old_path, rec.target_path);
        }
        return fail_clean(ProgressStage::Replacement, "Failed installing restored executable: " + mv_new.error);
    }

    rec.phase = TransactionPhase::NewInstalled;
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.write_journal(rec);

    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Active,
                  0, 1, false, "Verifying restored executable");

    std::string restored_hash;
    if (!compute_file_sha256(fs_, rec.target_path, restored_hash) || restored_hash != backup.sha256) {
        fs_.remove_file(rec.target_path);
        if (had_target && fs_.exists(rec.recovery_old_path)) {
            fs_.rename_file(rec.recovery_old_path, rec.target_path);
        }
        return fail_clean(ProgressStage::FinalVerification, "Restored executable failed final SHA-256 check");
    }

    rec.phase = TransactionPhase::Committed;
    rec.outcome = "restore_success";
    rec.error_detail.clear();
    rec.updated_at_epoch = clock_.now_epoch_seconds();
    store_.append_history(rec);

    if (fs_.exists(rec.recovery_old_path)) {
        fs_.remove_file(rec.recovery_old_path);
    }
    store_.clear_journal();

    emit_progress(on_progress, ProgressStage::FinalVerification, StageState::Completed,
                  1, 1, true, "Offline restore verified and complete");

    out.ok = true;
    out.record = rec;
    out.message = "Restored " + backup.display_name + " (" + backup.version + ")";
    return out;
}

std::vector<BackupRecord> UpdaterEngine::list_verified_backups() {
    auto backups = store_.load_backups();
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

void UpdaterEngine::prune_old_backups_safe(const std::string& app_id,
                                           const std::string& protected_backup_path) {
    const int keep_limit = std::max(1, config_.max_backups_per_app);
    auto backups = store_.load_backups();

    std::vector<size_t> app_indices;
    for (size_t i = 0; i < backups.size(); ++i) {
        if (backups[i].app_id == app_id) {
            app_indices.push_back(i);
        }
    }
    if (static_cast<int>(app_indices.size()) <= keep_limit) {
        return;
    }

    // Sort indices newest-first
    std::sort(app_indices.begin(), app_indices.end(), [&](size_t a, size_t b) {
        return backups[a].created_at_epoch > backups[b].created_at_epoch;
    });

    std::vector<bool> drop(backups.size(), false);
    int kept = 0;
    for (size_t idx : app_indices) {
        const auto& b = backups[idx];
        if (b.backup_file_path == protected_backup_path || kept < keep_limit) {
            kept++;
            continue;
        }
        if (fs_.exists(b.backup_file_path)) {
            fs_.remove_file(b.backup_file_path);
        }
        drop[idx] = true;
    }

    std::vector<BackupRecord> remaining;
    remaining.reserve(backups.size());
    for (size_t i = 0; i < backups.size(); ++i) {
        if (!drop[i]) remaining.push_back(std::move(backups[i]));
    }
    store_.save_backups(remaining);
}

} // namespace nshb::core
