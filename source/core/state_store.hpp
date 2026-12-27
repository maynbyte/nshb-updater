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
    std::string root_dir;      // e.g. "sdmc:/config/nshb-updater"
    std::string settings_file; // root_dir/settings.json
    std::string cache_file;    // root_dir/cache.json
    std::string history_file;  // root_dir/history.json
    std::string journal_file;  // root_dir/journal.json
    std::string backups_dir;   // root_dir/backups
    std::string backups_index; // root_dir/backups/index.json
    std::string staging_dir;   // root_dir/staging
    std::string corrupt_dir;   // root_dir/corrupt

    static StatePaths from_data_root(const std::string& data_root);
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
    platform::FsStatus save_settings(const UserSettings& settings);

    // Release cache
    std::map<std::string, CachedRelease> load_cache(std::vector<std::string>* warnings = nullptr);
    platform::FsStatus save_cache(const std::map<std::string, CachedRelease>& cache);

    // Transaction history
    std::vector<TransactionRecord> load_history(std::vector<std::string>* warnings = nullptr);
    platform::FsStatus append_history(const TransactionRecord& record);

    // Active transaction journal (flushed + synced before every filesystem step)
    bool has_active_journal() const;
    struct JournalLoadResult {
        bool exists = false;
        bool valid = false;
        TransactionRecord record;
        std::string preserved_corrupt_path;
        std::string error;
    };
    JournalLoadResult load_journal();
    platform::FsStatus write_journal(const TransactionRecord& record);
    platform::FsStatus clear_journal();

    // Backups index
    std::vector<BackupRecord> load_backups(std::vector<std::string>* warnings = nullptr);
    platform::FsStatus save_backups(const std::vector<BackupRecord>& backups);

    // Preserve unreadable/corrupt file under corrupt/ without discarding data
    std::string preserve_corrupt_file(const std::string& file_path, const std::string& tag);

private:
    platform::IFileSystem& fs_;
    const platform::IClock& clock_;
    StatePaths paths_;
};

} // namespace nshb::core
