#pragma once

#include "core/catalog.hpp"
#include "core/state_store.hpp"
#include "core/types.hpp"
#include "platform/clock_interface.hpp"
#include "platform/fs_interface.hpp"
#include "platform/http_interface.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace nshb::core {

struct ApprovalToken {
    std::string app_id;
    std::string variant;
    std::string target_path;
    std::string target_sha256;
    uint64_t target_size = 0;
    std::string old_version;
    std::string new_version;
    uint64_t release_id = 0;
    uint64_t asset_id = 0;
    std::string download_url;
    uint64_t expected_size = 0;
    std::string expected_sha256;
};

struct PreflightResult {
    bool ok = false;
    uint64_t required_free_bytes = 0;
    uint64_t available_free_bytes = 0;
    ApprovalToken approval;
    std::string error;
};

enum class ProgressStage {
    Download,
    Verification,
    Backup,
    Replacement,
    FinalVerification,
};

enum class StageState {
    Pending,
    Active,
    Completed,
    Failed,
    Canceled,
};

struct UpdateProgress {
    ProgressStage stage = ProgressStage::Download;
    StageState state = StageState::Pending;
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
    bool cancel_allowed = true; // True while live app is untouched; false during critical replacement
    std::string message;
};

using ProgressCallback = std::function<void(const UpdateProgress&)>;
using CancelCheckCallback = std::function<bool()>;

struct TransactionOutcome {
    bool ok = false;
    bool canceled = false;
    bool return_to_review = false;
    bool writes_blocked = false;
    TransactionRecord record;
    std::string message;
    std::vector<std::string> manual_recovery_paths;
};

struct RecoveryReport {
    bool had_pending_journal = false;
    bool recovered_cleanly = true;
    bool writes_blocked = false;
    std::string summary;
    std::vector<std::string> manual_recovery_paths;
    std::optional<TransactionRecord> resolved_record;
};

struct UpdaterConfig {
    std::string self_executable_path;
    uint64_t reserve_free_bytes = 16ULL * 1024ULL * 1024ULL; // 16 MiB reserve
    uint64_t journal_overhead_bytes = 1ULL * 1024ULL * 1024ULL; // 1 MiB
    int max_backups_per_app = 3; // Always keeps >= 1 verified backup
};

class UpdaterEngine {
public:
    UpdaterEngine(platform::IFileSystem& fs,
                  platform::IHttpClient& http,
                  const platform::IClock& clock,
                  StateStore& store,
                  const Catalog& catalog,
                  UpdaterConfig config = {});

    bool writes_blocked() const { return writes_blocked_; }
    const std::string& writes_blocked_reason() const { return writes_blocked_reason_; }

    // Step 6: Must be called on startup before allowing any update or restore.
    RecoveryReport recover_on_startup();

    // Step 1: Preflight single-file update and bind ApprovalToken.
    PreflightResult preflight_update(const EvaluatedApp& app) const;

    // Steps 2-5: Download -> Verify -> Backup -> Replace -> FinalVerify.
    // Never uses remote filenames or tags for destination paths.
    TransactionOutcome execute_update(const EvaluatedApp& app,
                                      const ApprovalToken& approval,
                                      const ProgressCallback& on_progress = nullptr,
                                      const CancelCheckCallback& is_canceled = nullptr);

    // Step 7: Offline verified backup restore using the same journaled replacement process.
    PreflightResult preflight_restore(const BackupRecord& backup) const;
    TransactionOutcome execute_restore(const BackupRecord& backup,
                                       const ApprovalToken& approval,
                                       const ProgressCallback& on_progress = nullptr,
                                       const CancelCheckCallback& is_canceled = nullptr);

    // Verify all backups in index against actual files and SHA-256 digests.
    std::vector<BackupRecord> list_verified_backups(std::vector<std::string>* warnings = nullptr);

private:
    std::string make_transaction_id(const std::string& app_id, const std::vector<BackupRecord>& backups);
    void prune_old_backups_safe(const TransactionRecord& current);

    platform::IFileSystem& fs_;
    platform::IHttpClient& http_;
    const platform::IClock& clock_;
    StateStore& store_;
    const Catalog& catalog_;
    UpdaterConfig config_;

    bool writes_blocked_ = false;
    std::string writes_blocked_reason_;
    uint64_t tx_counter_ = 0;
};

} // namespace nshb::core
