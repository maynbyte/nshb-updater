#pragma once

#include "core/types.hpp"
#include "platform/clock_interface.hpp"
#include "platform/fs_interface.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

struct StatePaths {
    std::string root_dir;           // e.g. "sdmc:/config/nshb-updater"
    std::string settings_file;      // root_dir/settings.json
    std::string cache_file;         // root_dir/cache.json
    std::string history_file;       // root_dir/history.json
    std::string journal_file;       // root_dir/journal.json
    std::string recovery_lock_file; // root_dir/recovery_required.json
    std::string backups_dir;        // root_dir/backups
    std::string backups_index;      // root_dir/backups/index.json
    std::string staging_dir;        // root_dir/staging
    std::string corrupt_dir;        // root_dir/corrupt

    static StatePaths from_data_root(const std::string& data_root);
};

struct RecoveryLockRecord {
    int schema_version = kCurrentSchemaVersion;
    int64_t created_at_epoch = 0;
    std::string reason;
    std::string original_journal_path;
    std::string preserved_journal_path;
    std::string resolution_procedure;
};

class StateStore {
public:
    StateStore(platform::IFileSystem& fs,
               const platform::IClock& clock,
               const std::string& data_root);

    const StatePaths& paths() const { return paths_; }
    platform::FsStatus ensure_directories();

    // Settings
    UserSettings load_settings(std::vector<std::string>* warnings = nullptr);
    UserSettings load_settings_readonly() const;
    platform::FsStatus save_settings(const UserSettings& settings);

    // Release cache
    std::map<std::string, CachedRelease> load_cache(std::vector<std::string>* warnings = nullptr,
                                                    int64_t cache_lifetime_seconds = 6 * 3600);
    platform::FsStatus save_cache(const std::map<std::string, CachedRelease>& cache);

    // Transaction history
    std::vector<TransactionRecord> load_history(std::vector<std::string>* warnings = nullptr);
    platform::FsStatus append_history(const TransactionRecord& record);

    // Active transaction journal and durable unresolved recovery lock
    bool has_active_journal() const;
    bool has_recovery_lock() const;
    bool has_unresolved_recovery() const;

    struct JournalLoadResult {
        bool exists = false;
        bool valid = false;
        bool temporary = false;
        TransactionRecord record;
        std::string preserved_corrupt_path;
        std::string error;
    };
    JournalLoadResult load_journal();
    platform::FsStatus write_journal(const TransactionRecord& record);
    platform::FsStatus clear_journal();

    struct RecoveryLockLoadResult {
        bool exists = false;
        bool valid = false;
        RecoveryLockRecord record;
        std::string error;
    };
    RecoveryLockLoadResult load_recovery_lock() const;
    platform::FsStatus write_recovery_lock(const RecoveryLockRecord& record);

    // Durably persist recovery_required.json before moving an invalid/unreadable journal aside.
    // If persisting the recovery marker fails, leaves journal.json intact in place and returns false.
    bool quarantine_corrupt_journal(const std::string& reason,
                                    std::string& preserved_path_out,
                                    std::string& marker_error_out);

    // Backups index
    platform::FsStatus read_backup_index(std::vector<BackupRecord>& out) const;
    std::vector<BackupRecord> load_backups(std::vector<std::string>* warnings = nullptr);
    platform::FsStatus save_backups(const std::vector<BackupRecord>& backups);

    // Preserve unreadable/corrupt non-journal file under corrupt/ without discarding data
    std::string preserve_corrupt_file(const std::string& file_path, const std::string& tag);

private:
    platform::IFileSystem& fs_;
    const platform::IClock& clock_;
    StatePaths paths_;
};

} // namespace nshb::core
