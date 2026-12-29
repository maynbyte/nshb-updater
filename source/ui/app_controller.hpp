#pragma once

#include "core/catalog.hpp"
#include "core/github_client.hpp"
#include "core/scanner.hpp"
#include "core/state_store.hpp"
#include "core/types.hpp"
#include "core/updater.hpp"
#include "platform/clock_interface.hpp"
#include "platform/fs_interface.hpp"
#include "platform/http_interface.hpp"
#include "platform/input_interface.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nshb::ui {

enum class Screen {
    Installed,
    Updates,
    Review,
    Progress,
    History,
    Settings,
};

enum class AppFilter {
    All,
    UpdatesOnly,
    NeedsReviewOnly,
    UnsupportedOnly,
};

struct SummaryCounts {
    int total = 0;
    int ready_updates = 0;
    int new_releases_blocked = 0;
    int needs_review = 0;
    int unsupported = 0;
    int unchecked = 0;
    int info_only = 0;
};

struct StageProgressInfo {
    core::ProgressStage stage = core::ProgressStage::Download;
    std::string label;
    core::StageState state = core::StageState::Pending;
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
    std::string detail;
};

struct ReviewContext {
    bool is_restore = false;
    std::optional<core::EvaluatedApp> app;
    std::optional<core::BackupRecord> backup;
    core::PreflightResult preflight;
    bool confirm_focused = false; // ALWAYS defaults to false (Cancel)
    static constexpr int visible_lines = 7;
    std::vector<std::string> notes;
    int notes_scroll_line = 0;
};

struct ProgressContext {
    bool is_restore = false;
    std::string title;
    std::string target_path;
    bool active = false;
    bool cancel_allowed = true;
    bool cancel_requested = false;
    bool finished = false;
    bool succeeded = false;
    std::string final_message;
    std::array<StageProgressInfo, 5> stages;
};

struct SettingsRow {
    enum class Kind {
        CacheLifetime,
        AllowPilotUpdates,
        IgnoredApp,
        SkippedRelease,
    };
    Kind kind = Kind::CacheLifetime;
    std::string key;
    std::string label;
    std::string value;
    std::string action_hint;
};

class AppController {
public:
    // Poll from transfer checkpoints while the synchronous operation owns the main loop.
    void set_cancel_poll(std::function<bool()> poll) { cancel_poll_ = std::move(poll); }

    using RedrawCallback = std::function<void()>;

    AppController(platform::IFileSystem& fs,
                  platform::IHttpClient& http,
                  const platform::IClock& clock,
                  core::StateStore& store,
                  core::Catalog catalog,
                  std::string sd_root,
                  std::string self_exe_path);

    // Run startup recovery (Step 6) and initial offline scan (Step 1). Never contacts GitHub!
    void initialize();

    // Re-scan SD card offline (read-only).
    void rescan_offline(const RedrawCallback& on_step_redraw = nullptr);

    // Manual online check triggered by X button.
    core::ReleaseCheckSummary check_for_updates(bool force_refresh = false);

    // Handle one controller button press.
    void handle_button(platform::Button btn, const RedrawCallback& on_progress_redraw = nullptr);

    // Accessors for renderers and tests
    Screen active_screen() const { return screen_; }
    AppFilter active_filter() const { return filter_; }
    bool should_exit() const { return exit_requested_; }
    bool is_operation_in_progress() const { return progress_.active; }
    bool writes_blocked() const { return updater_.writes_blocked(); }

    const core::RecoveryReport& recovery_report() const { return recovery_report_; }
    const core::ScanResult& scan_result() const { return scan_result_; }
    const SummaryCounts& summary() const { return summary_; }
    const std::string& status_banner() const { return status_banner_; }
    const std::string& privacy_notice() const { return privacy_notice_; }
    int64_t last_check_epoch() const { return last_check_epoch_; }

    static constexpr int kGridColumns = 3;

    std::vector<const core::EvaluatedApp*> visible_apps() const;
    int selected_index() const { return selected_index_; }
    const platform::IFileSystem& filesystem() const { return fs_; }

    const ReviewContext& review() const { return review_; }
    const ProgressContext& progress() const { return progress_; }
    const std::vector<core::TransactionRecord>& history() const { return history_; }
    const std::vector<core::BackupRecord>& backups() const { return backups_; }
    bool history_focus_backups() const { return history_focus_backups_; }
    size_t first_visible_row(size_t capacity) const;
    int history_selected_index() const { return history_selected_index_; }
    std::vector<SettingsRow> settings_rows() const;
    int settings_selected_index() const { return settings_selected_index_; }
    const core::UserSettings& settings() const { return settings_; }

    std::string current_button_legend() const;
    std::string filter_label() const;

    // Convenience actions for Settings / tests
    void toggle_ignore_app(const std::string& app_id);
    void toggle_skip_release(const std::string& app_id, const std::string& tag);

private:
    void rebuild_evaluated_apps();
    void open_update_review(const core::EvaluatedApp& app);
    void open_restore_review(const core::BackupRecord& backup);
    void start_confirmed_operation(const RedrawCallback& on_progress_redraw);
    void reset_progress_stages(bool is_restore, const std::string& title, const std::string& target);
    void clamp_selection();
    void cycle_tab(int delta);
    void cycle_filter();
    void cycle_cache_lifetime(int delta);
    void commit_settings(core::UserSettings next, const std::string& message);

    platform::IFileSystem& fs_;
    platform::IHttpClient& http_;
    const platform::IClock& clock_;
    core::StateStore& store_;
    core::Catalog catalog_;
    std::string sd_root_;
    std::string self_exe_path_;
    core::UpdaterEngine updater_;

    Screen screen_ = Screen::Installed;
    Screen return_screen_ = Screen::Installed;
    AppFilter filter_ = AppFilter::All;
    bool exit_requested_ = false;

    core::RecoveryReport recovery_report_;
    core::ScanResult scan_result_;
    core::UserSettings settings_;
    std::map<std::string, core::CachedRelease> release_cache_;
    std::vector<core::EvaluatedApp> evaluated_apps_;
    std::vector<core::TransactionRecord> history_;
    std::vector<core::BackupRecord> backups_;
    SummaryCounts summary_;

    int selected_index_ = 0;
    bool history_focus_backups_ = true;
    int history_selected_index_ = 0;
    int settings_selected_index_ = 0;
    int64_t last_check_epoch_ = 0;

    std::function<bool()> cancel_poll_;
    ReviewContext review_;
    ProgressContext progress_;
    std::string status_banner_;
    std::string privacy_notice_ =
        "Offline by default. Pressing X queries GitHub only for recognized catalog repos (no SD paths or console IDs sent).";
};

} // namespace nshb::ui
