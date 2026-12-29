#include "ui/app_controller.hpp"

#include "core/eligibility.hpp"
#include "core/path_utils.hpp"

#include <algorithm>

namespace nshb::ui {

namespace {

constexpr int64_t kCacheLifetimePresets[] = {
    1 * 3600,
    6 * 3600,
    12 * 3600,
    24 * 3600,
};

std::string format_hours(int64_t seconds) {
    return std::to_string(seconds / 3600) + " hours";
}

int updates_sort_rank(core::EligibilityStatus s) {
    switch (s) {
        case core::EligibilityStatus::ReadyToInstall: return 0;
        case core::EligibilityStatus::NewReleaseFound: return 1;
        case core::EligibilityStatus::NeedsReview: return 2;
        case core::EligibilityStatus::Unchecked: return 3;
        case core::EligibilityStatus::UpToDate: return 4;
        case core::EligibilityStatus::LocalNewer: return 5;
        case core::EligibilityStatus::InfoOnly: return 6;
        case core::EligibilityStatus::SkippedRelease: return 7;
        case core::EligibilityStatus::Ignored: return 8;
        case core::EligibilityStatus::Blocked: return 9;
        case core::EligibilityStatus::Unsupported: return 10;
        case core::EligibilityStatus::InvalidFile: return 11;
    }
    return 12;
}

} // namespace

AppController::AppController(platform::IFileSystem& fs,
                             platform::IHttpClient& http,
                             const platform::IClock& clock,
                             core::StateStore& store,
                             core::Catalog catalog,
                             std::string sd_root,
                             std::string self_exe_path)
    : fs_(fs),
      http_(http),
      clock_(clock),
      store_(store),
      catalog_(std::move(catalog)),
      sd_root_(std::move(sd_root)),
      self_exe_path_(std::move(self_exe_path)),
      updater_(fs_, http_, clock_, store_, catalog_, core::UpdaterConfig{self_exe_path_}) {}

void AppController::initialize() {
    std::vector<std::string> warnings;
    settings_ = store_.load_settings(&warnings);
    release_cache_ = store_.load_cache(&warnings, settings_.cache_lifetime_seconds);

    // Step 6: Resolve any unfinished recovery journal on startup before allowing writes!
    recovery_report_ = updater_.recover_on_startup();
    if (recovery_report_.had_pending_journal) {
        status_banner_ = recovery_report_.summary;
    }

    last_check_epoch_ = 0;
    for (const auto& kv : release_cache_) {
        if (kv.second.checked_at_epoch > last_check_epoch_) {
            last_check_epoch_ = kv.second.checked_at_epoch;
        }
    }

    history_ = store_.load_history();
    backups_ = updater_.list_verified_backups(&warnings);
    if (!warnings.empty() && !recovery_report_.had_pending_journal) status_banner_ = warnings.back();

    rescan_offline();
}

void AppController::rescan_offline(const RedrawCallback& on_step_redraw) {
    core::ScanOptions opts;
    opts.sd_root = sd_root_;
    opts.self_executable_path = self_exe_path_;

    scan_result_ = core::scan_installed_nros(
        fs_, opts,
        [&](const core::InstalledEntry&) {
            if (on_step_redraw) on_step_redraw();
        });

    catalog_.match_inventory(fs_, scan_result_.entries);
    rebuild_evaluated_apps();
    clamp_selection();

    if (scan_result_.incomplete && status_banner_.empty()) {
        status_banner_ = "Scan incomplete: " +
            (scan_result_.warnings.empty() ? "entry or depth limit reached" : scan_result_.warnings[0]);
    }
}

void AppController::rebuild_evaluated_apps() {
    evaluated_apps_ = core::evaluate_inventory(
        scan_result_.entries, catalog_, release_cache_, settings_, clock_.now_epoch_seconds());
    summary_ = SummaryCounts{};
    summary_.total = static_cast<int>(evaluated_apps_.size());

    for (const auto& a : evaluated_apps_) {
        switch (a.eligibility) {
            case core::EligibilityStatus::ReadyToInstall:
                summary_.ready_updates++;
                break;
            case core::EligibilityStatus::NewReleaseFound:
                summary_.new_releases_blocked++;
                break;
            case core::EligibilityStatus::NeedsReview:
                summary_.needs_review++;
                break;
            case core::EligibilityStatus::Unsupported:
            case core::EligibilityStatus::InvalidFile:
                summary_.unsupported++;
                break;
            case core::EligibilityStatus::Unchecked:
                summary_.unchecked++;
                break;
            case core::EligibilityStatus::InfoOnly:
                summary_.info_only++;
                break;
            default:
                break;
        }
    }
}

core::ReleaseCheckSummary AppController::check_for_updates(bool force_refresh) {
    std::vector<core::CatalogEntry> matched_rules;
    for (const auto& app : evaluated_apps_) {
        if (app.catalog_entry.has_value()) {
            matched_rules.push_back(*app.catalog_entry);
        }
    }

    core::GitHubReleaseChecker checker(http_, clock_);
    auto res = checker.check_repositories(
        matched_rules, release_cache_, settings_.cache_lifetime_seconds, force_refresh);

    store_.save_cache(release_cache_);
    last_check_epoch_ = 0;
    for (const auto& kv : release_cache_) {
        if (kv.second.checked_at_epoch > last_check_epoch_) {
            last_check_epoch_ = kv.second.checked_at_epoch;
        }
    }
    rebuild_evaluated_apps();
    clamp_selection();

    if (res.repos_failed > 0 || res.repos_rate_limited > 0) {
        status_banner_ = "Checked " + std::to_string(res.repos_requested) + " repo(s): " +
                         std::to_string(res.repos_fresh) + " updated, " +
                         std::to_string(res.repos_failed) + " failed, " +
                         std::to_string(res.repos_rate_limited) + " rate-limited.";
    } else {
        status_banner_ = "Release check complete (" + std::to_string(res.repos_fresh) +
                         " fresh, " + std::to_string(res.repos_cached) + " cached).";
    }
    return res;
}

std::vector<const core::EvaluatedApp*> AppController::visible_apps() const {
    std::vector<const core::EvaluatedApp*> list;
    for (const auto& a : evaluated_apps_) {
        if (screen_ == Screen::Updates) {
            if (a.eligibility == core::EligibilityStatus::ReadyToInstall ||
                a.eligibility == core::EligibilityStatus::NewReleaseFound ||
                a.eligibility == core::EligibilityStatus::NeedsReview ||
                a.eligibility == core::EligibilityStatus::InfoOnly) {
                list.push_back(&a);
            }
            continue;
        }

        switch (filter_) {
            case AppFilter::All:
                list.push_back(&a);
                break;
            case AppFilter::UpdatesOnly:
                if (a.eligibility == core::EligibilityStatus::ReadyToInstall ||
                    a.eligibility == core::EligibilityStatus::NewReleaseFound) {
                    list.push_back(&a);
                }
                break;
            case AppFilter::NeedsReviewOnly:
                if (a.eligibility == core::EligibilityStatus::NeedsReview) {
                    list.push_back(&a);
                }
                break;
            case AppFilter::UnsupportedOnly:
                if (a.eligibility == core::EligibilityStatus::Unsupported ||
                    a.eligibility == core::EligibilityStatus::InvalidFile) {
                    list.push_back(&a);
                }
                break;
        }
    }

    if (screen_ == Screen::Updates) {
        std::stable_sort(list.begin(), list.end(),
                         [](const core::EvaluatedApp* a, const core::EvaluatedApp* b) {
                             return updates_sort_rank(a->eligibility) < updates_sort_rank(b->eligibility);
                         });
    }
    return list;
}

std::vector<SettingsRow> AppController::settings_rows() const {
    std::vector<SettingsRow> rows;
    rows.push_back({
        SettingsRow::Kind::CacheLifetime,
        "cache_lifetime",
        "Release cache lifetime",
        format_hours(settings_.cache_lifetime_seconds),
        "Left/Right to change",
    });
    rows.push_back({
        SettingsRow::Kind::AllowPilotUpdates,
        "allow_pilot_updates",
        "Allow experimental pilot updates",
        settings_.allow_pilot_updates ? "Enabled (experimental)" : "Disabled (read-only)",
        "A to toggle (unverified on hardware)",
    });

    for (const auto& id : settings_.ignored_app_ids) {
        rows.push_back({
            SettingsRow::Kind::IgnoredApp,
            id,
            "Ignored app: " + id,
            "Ignored",
            "A to undo ignore",
        });
    }
    for (const auto& kv : settings_.skipped_releases) {
        rows.push_back({
            SettingsRow::Kind::SkippedRelease,
            kv.first,
            "Skipped release: " + kv.first + " (" + kv.second + ")",
            "Skipped",
            "A to undo skip",
        });
    }
    return rows;
}

void AppController::commit_settings(core::UserSettings next, const std::string& message) {
    auto st = store_.save_settings(next);
    if (!st.ok) {
        status_banner_ = "Settings not saved: " + st.error;
        return;
    }
    settings_ = std::move(next);
    status_banner_ = message;
    rebuild_evaluated_apps();
    clamp_selection();
}

void AppController::toggle_ignore_app(const std::string& app_id) {
    if (app_id.empty()) return;
    auto next = settings_;
    auto& ids = next.ignored_app_ids;
    auto it = std::find(ids.begin(), ids.end(), app_id);
    if (it != ids.end()) {
        ids.erase(it);
        commit_settings(std::move(next), "Removed " + app_id + " from ignored apps");
    } else {
        ids.push_back(app_id);
        commit_settings(std::move(next), "Ignored " + app_id + " (undo anytime in Settings)");
    }
}

void AppController::toggle_skip_release(const std::string& app_id, const std::string& tag) {
    if (app_id.empty() || tag.empty()) return;
    auto next = settings_;
    auto it = next.skipped_releases.find(app_id);
    if (it != next.skipped_releases.end() && it->second == tag) {
        next.skipped_releases.erase(it);
        commit_settings(std::move(next), "Un-skipped release " + tag + " for " + app_id);
    } else {
        next.skipped_releases[app_id] = tag;
        commit_settings(std::move(next), "Skipped release " + tag + " for " + app_id + " (undo in Settings)");
    }
}

void AppController::open_update_review(const core::EvaluatedApp& app) {
    return_screen_ = screen_;
    review_ = ReviewContext{};
    review_.is_restore = false;
    review_.app = app;
    // Keep both renderers and controller bounds on the same wrapped lines.
    const auto& body = app.release && !app.release->body_plain.empty()
        ? app.release->body_plain : app.status_reason;
    size_t pos = 0;
    while (pos < body.size()) {
        size_t end = body.find('\n', pos);
        if (end == std::string::npos) end = body.size();
        if (end == pos) review_.notes.emplace_back();
        while (pos < end) {
            size_t cut = std::min(end, pos + 32);
            if (cut < end) {
                auto space = body.rfind(' ', cut);
                if (space != std::string::npos && space > pos) cut = space;
                while (cut > pos && (static_cast<unsigned char>(body[cut]) & 0xc0) == 0x80) --cut;
                if (cut == pos) cut = std::min(end, pos + 32);
            }
            review_.notes.push_back(body.substr(pos, cut - pos));
            pos = cut;
            if (pos < end && body[pos] == ' ') ++pos;
        }
        pos = end + 1;
    }
    review_.confirm_focused = false; // ALWAYS default to Cancel!
    if (app.eligibility == core::EligibilityStatus::ReadyToInstall) {
        review_.preflight = updater_.preflight_update(app);
    } else {
        review_.preflight.ok = false;
        review_.preflight.error = app.status_reason;
    }
    screen_ = Screen::Review;
}

void AppController::open_restore_review(const core::BackupRecord& backup) {
    return_screen_ = Screen::History;
    review_ = ReviewContext{};
    review_.is_restore = true;
    review_.backup = backup;
    review_.confirm_focused = false; // ALWAYS default to Cancel!
    review_.preflight = updater_.preflight_restore(backup);
    screen_ = Screen::Review;
}

void AppController::reset_progress_stages(bool is_restore,
                                          const std::string& title,
                                          const std::string& target) {
    progress_ = ProgressContext{};
    progress_.is_restore = is_restore;
    progress_.title = title;
    progress_.target_path = target;
    progress_.active = true;
    progress_.cancel_allowed = true;

    progress_.stages[0] = {core::ProgressStage::Download,
                           is_restore ? "Offline Source" : "Download",
                           is_restore ? core::StageState::Completed : core::StageState::Pending,
                           0, 0, is_restore ? "Using local verified backup" : "Waiting"};
    progress_.stages[1] = {core::ProgressStage::Verification, "Verification", core::StageState::Pending, 0, 0, "Waiting"};
    progress_.stages[2] = {core::ProgressStage::Backup, "Backup",
                           is_restore ? core::StageState::Completed : core::StageState::Pending,
                           0, 0, is_restore ? "Backup preserved" : "Waiting"};
    progress_.stages[3] = {core::ProgressStage::Replacement, "Replacement", core::StageState::Pending, 0, 0, "Waiting"};
    progress_.stages[4] = {core::ProgressStage::FinalVerification, "Final Verification", core::StageState::Pending, 0, 0, "Waiting"};
}

void AppController::start_confirmed_operation(const RedrawCallback& on_progress_redraw) {
    if (!review_.preflight.ok) {
        status_banner_ = "Blocked: " + review_.preflight.error;
        screen_ = return_screen_;
        return;
    }

    std::string title = review_.is_restore
        ? ("Restore " + review_.backup->display_name + " (" + review_.backup->version + ")")
        : ("Update " + review_.app->catalog_entry->display_name + " -> " + review_.app->release->tag_name);

    reset_progress_stages(review_.is_restore, title, review_.preflight.approval.target_path);
    screen_ = Screen::Progress;
    if (on_progress_redraw) on_progress_redraw();

    auto on_prog = [&](const core::UpdateProgress& p) {
        size_t idx = static_cast<size_t>(p.stage);
        if (idx < progress_.stages.size()) {
            progress_.stages[idx].state = p.state;
            progress_.stages[idx].bytes_done = p.bytes_done;
            progress_.stages[idx].bytes_total = p.bytes_total;
            progress_.stages[idx].detail = p.message;
        }
        progress_.cancel_allowed = p.cancel_allowed;
        if (on_progress_redraw) on_progress_redraw();
    };

    auto is_canceled = [&]() -> bool {
        if (!progress_.cancel_allowed) return false;
        if (cancel_poll_ && cancel_poll_()) progress_.cancel_requested = true;
        return progress_.cancel_requested;
    };

    core::TransactionOutcome outcome = review_.is_restore
        ? updater_.execute_restore(*review_.backup, review_.preflight.approval, on_prog, is_canceled)
        : updater_.execute_update(*review_.app, review_.preflight.approval, on_prog, is_canceled);

    progress_.active = false;
    progress_.finished = true;
    progress_.succeeded = outcome.ok;
    progress_.cancel_allowed = true;
    progress_.final_message = outcome.message;
    status_banner_ = outcome.message;

    history_ = store_.load_history();
    backups_ = updater_.list_verified_backups();
    rescan_offline();

    if (on_progress_redraw) on_progress_redraw();
}

void AppController::cycle_tab(int delta) {
    static constexpr Screen kTabs[4] = {
        Screen::Installed,
        Screen::Updates,
        Screen::History,
        Screen::Settings,
    };
    int cur = 0;
    for (int i = 0; i < 4; ++i) {
        if (kTabs[i] == screen_) {
            cur = i;
            break;
        }
    }
    int next = (cur + delta + 4) % 4;
    screen_ = kTabs[next];
    clamp_selection();
}

void AppController::cycle_filter() {
    int next = (static_cast<int>(filter_) + 1) % 4;
    filter_ = static_cast<AppFilter>(next);
    selected_index_ = 0;
    clamp_selection();
}

void AppController::cycle_cache_lifetime(int delta) {
    int cur = 1; // 6h default
    for (int i = 0; i < 4; ++i) {
        if (kCacheLifetimePresets[i] == settings_.cache_lifetime_seconds) {
            cur = i;
            break;
        }
    }
    auto next = settings_;
    auto duration = kCacheLifetimePresets[std::clamp(cur + delta, 0, 3)];
    next.cache_lifetime_seconds = duration;
    commit_settings(std::move(next), "Cache lifetime set to " + format_hours(duration));
}

size_t AppController::first_visible_row(size_t capacity) const {
    const auto selected = static_cast<size_t>(screen_ == Screen::Settings
        ? settings_selected_index_ : history_selected_index_);
    return selected >= capacity ? selected + 1 - capacity : 0;
}

void AppController::clamp_selection() {
    auto vis = visible_apps();
    if (vis.empty()) {
        selected_index_ = 0;
    } else {
        selected_index_ = std::clamp(selected_index_, 0, static_cast<int>(vis.size()) - 1);
    }

    int hist_max = history_focus_backups_
        ? static_cast<int>(backups_.size())
        : static_cast<int>(history_.size());
    if (hist_max <= 0) {
        history_selected_index_ = 0;
    } else {
        history_selected_index_ = std::clamp(history_selected_index_, 0, hist_max - 1);
    }

    auto srows = settings_rows();
    if (srows.empty()) {
        settings_selected_index_ = 0;
    } else {
        settings_selected_index_ = std::clamp(settings_selected_index_, 0, static_cast<int>(srows.size()) - 1);
    }
}

void AppController::handle_button(platform::Button btn, const RedrawCallback& on_progress_redraw) {
    if (btn == platform::Button::None) return;

    // '+' exits ONLY when file operations have reached a safe stopping point!
    if (btn == platform::Button::Plus) {
        if (progress_.active) {
            status_banner_ = "Cannot exit while file operation is in progress";
            return;
        }
        exit_requested_ = true;
        return;
    }

    if (screen_ == Screen::Progress) {
        if (btn == platform::Button::B) {
            if (progress_.active && progress_.cancel_allowed) {
                progress_.cancel_requested = true;
                status_banner_ = "Cancel requested...";
            } else if (progress_.finished) {
                screen_ = return_screen_;
            }
        } else if (btn == platform::Button::A && progress_.finished) {
            screen_ = return_screen_;
        }
        return;
    }

    if (screen_ == Screen::Review) {
        switch (btn) {
            case platform::Button::B:
                screen_ = return_screen_;
                break;
            case platform::Button::Left:
                review_.confirm_focused = false;
                break;
            case platform::Button::Right:
                if (review_.preflight.ok) {
                    review_.confirm_focused = true;
                }
                break;
            case platform::Button::Up:
                if (review_.notes_scroll_line > 0) review_.notes_scroll_line--;
                break;
            case platform::Button::Down:
                if (review_.notes_scroll_line + ReviewContext::visible_lines <
                    static_cast<int>(review_.notes.size())) ++review_.notes_scroll_line;
                break;
            case platform::Button::X:
                if (!review_.is_restore && review_.app && review_.app->catalog_entry && review_.app->release) {
                    toggle_skip_release(review_.app->catalog_entry->app_id, review_.app->release->tag_name);
                    screen_ = return_screen_;
                }
                break;
            case platform::Button::Y:
                if (!review_.is_restore && review_.app && review_.app->catalog_entry) {
                    toggle_ignore_app(review_.app->catalog_entry->app_id);
                    screen_ = return_screen_;
                }
                break;
            case platform::Button::A:
                if (!review_.confirm_focused) {
                    screen_ = return_screen_;
                } else if (review_.preflight.ok) {
                    start_confirmed_operation(on_progress_redraw);
                }
                break;
            default:
                break;
        }
        return;
    }

    // Top-level tabs: Installed, Updates, History, Settings
    if (btn == platform::Button::L) {
        cycle_tab(-1);
        return;
    }
    if (btn == platform::Button::R) {
        cycle_tab(+1);
        return;
    }
    if (btn == platform::Button::X && (screen_ == Screen::Installed || screen_ == Screen::Updates)) {
        check_for_updates(false);
        return;
    }

    if (screen_ == Screen::Installed || screen_ == Screen::Updates) {
        auto vis = visible_apps();
        const int count = static_cast<int>(vis.size());
        switch (btn) {
            case platform::Button::Left:
                if (count > 0) {
                    selected_index_ = (selected_index_ > 0) ? selected_index_ - 1 : count - 1;
                }
                break;
            case platform::Button::Right:
                if (count > 0) {
                    selected_index_ = (selected_index_ + 1) % count;
                }
                break;
            case platform::Button::Up:
                if (count > 0) {
                    if (selected_index_ >= kGridColumns) {
                        selected_index_ -= kGridColumns;
                    } else if (selected_index_ > 0) {
                        selected_index_ = 0;
                    } else {
                        selected_index_ = count - 1;
                    }
                }
                break;
            case platform::Button::Down:
                if (count > 0) {
                    if (selected_index_ + kGridColumns < count) {
                        selected_index_ += kGridColumns;
                    } else if (selected_index_ + 1 < count) {
                        selected_index_ = count - 1;
                    } else {
                        selected_index_ = 0;
                    }
                }
                break;
            case platform::Button::Y:
                if (screen_ == Screen::Installed) {
                    cycle_filter();
                }
                break;
            case platform::Button::A:
                if (count > 0 && selected_index_ >= 0 && selected_index_ < count) {
                    open_update_review(*vis[selected_index_]);
                }
                break;
            default:
                break;
        }
        return;
    }

    if (screen_ == Screen::History) {
        switch (btn) {
            case platform::Button::Left:
            case platform::Button::Right:
            case platform::Button::Y:
                history_focus_backups_ = !history_focus_backups_;
                history_selected_index_ = 0;
                clamp_selection();
                break;
            case platform::Button::Up:
                if (history_selected_index_ > 0) history_selected_index_--;
                break;
            case platform::Button::Down: {
                int count = history_focus_backups_
                    ? static_cast<int>(backups_.size())
                    : static_cast<int>(history_.size());
                if (history_selected_index_ + 1 < count) history_selected_index_++;
                break;
            }
            case platform::Button::A:
                if (history_focus_backups_ &&
                    history_selected_index_ >= 0 &&
                    history_selected_index_ < static_cast<int>(backups_.size())) {
                    const auto& b = backups_[history_selected_index_];
                    if (b.verified) {
                        open_restore_review(b);
                    } else {
                        status_banner_ = "Backup failed verification and cannot be restored";
                    }
                }
                break;
            default:
                break;
        }
        return;
    }

    if (screen_ == Screen::Settings) {
        auto rows = settings_rows();
        switch (btn) {
            case platform::Button::Up:
                if (settings_selected_index_ > 0) settings_selected_index_--;
                break;
            case platform::Button::Down:
                if (settings_selected_index_ + 1 < static_cast<int>(rows.size())) settings_selected_index_++;
                break;
            case platform::Button::Left:
                if (!rows.empty() && rows[settings_selected_index_].kind == SettingsRow::Kind::CacheLifetime) {
                    cycle_cache_lifetime(-1);
                }
                break;
            case platform::Button::Right:
                if (!rows.empty() && rows[settings_selected_index_].kind == SettingsRow::Kind::CacheLifetime) {
                    cycle_cache_lifetime(+1);
                }
                break;
            case platform::Button::A:
                if (!rows.empty()) {
                    const auto& row = rows[settings_selected_index_];
                    if (row.kind == SettingsRow::Kind::CacheLifetime) {
                        cycle_cache_lifetime(+1);
                    } else if (row.kind == SettingsRow::Kind::AllowPilotUpdates) {
                        auto next = settings_;
                        const bool enable = !settings_.allow_pilot_updates;
                        next.allow_pilot_updates = enable;
                        next.pilot_updates_explicit_consent = enable;
                        commit_settings(std::move(next), enable
                            ? "Experimental pilot updates enabled (explicit opt-in saved)"
                            : "Experimental pilot updates disabled (read-only mode)");
                    } else if (row.kind == SettingsRow::Kind::IgnoredApp) {
                        toggle_ignore_app(row.key);
                    } else if (row.kind == SettingsRow::Kind::SkippedRelease) {
                        auto it = settings_.skipped_releases.find(row.key);
                        if (it != settings_.skipped_releases.end()) {
                            toggle_skip_release(row.key, it->second);
                        }
                    }
                }
                break;
            default:
                break;
        }
    }
}

std::string AppController::filter_label() const {
    switch (filter_) {
        case AppFilter::All: return "All";
        case AppFilter::UpdatesOnly: return "Updates";
        case AppFilter::NeedsReviewOnly: return "Needs review";
        case AppFilter::UnsupportedOnly: return "Unsupported";
    }
    return "All";
}

std::string AppController::current_button_legend() const {
    switch (screen_) {
        case Screen::Installed:
            return "[L/R] Tabs  [D-Pad] Move  [A] Inspect/Review  [X] Check GitHub  [Y] Filter (" +
                   filter_label() + ")  [+] Exit";
        case Screen::Updates:
            return "[L/R] Tabs  [D-Pad] Move  [A] Review Update  [X] Refresh GitHub  [+] Exit";
        case Screen::Review:
            if (review_.is_restore) {
                return "[Left/Right] Cancel/Confirm  [A] Activate  [B] Back  [+] Exit";
            }
            return "[Left/Right] Cancel/Confirm  [A] Activate  [X] Skip Release  [Y] Ignore App  [B] Back";
        case Screen::Progress:
            if (progress_.active) {
                return progress_.cancel_allowed
                    ? "[B] Cancel (live app untouched)   Exit disabled during operation"
                    : "Replacing file safely... Cancel and Exit deferred until verified";
            }
            return "[A/B] Return  [+] Exit";
        case Screen::History:
            return "[L/R] Tabs  [Y/Left/Right] Backups/Log  [A] Preview Restore  [+] Exit";
        case Screen::Settings:
            return "[L/R] Tabs  [D-Pad] Move/Adjust  [A] Toggle/Undo  [+] Exit";
    }
    return "[+] Exit";
}

} // namespace nshb::ui
