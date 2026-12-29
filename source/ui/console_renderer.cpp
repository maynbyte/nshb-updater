#include "ui/console_renderer.hpp"

#include <cstdio>
#include <sstream>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace nshb::ui {

namespace {

std::string format_bytes(uint64_t bytes) {
    if (bytes >= 1024ULL * 1024ULL) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return buf;
    }
    if (bytes >= 1024ULL) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
        return buf;
    }
    return std::to_string(bytes) + " B";
}

std::string stage_state_label(core::StageState s) {
    switch (s) {
        case core::StageState::Pending: return "[WAIT]";
        case core::StageState::Active: return "[RUN ]";
        case core::StageState::Completed: return "[DONE]";
        case core::StageState::Failed: return "[FAIL]";
        case core::StageState::Canceled: return "[CANC]";
    }
    return "[WAIT]";
}

} // namespace

bool ConsoleRenderer::initialize(bool) {
#ifdef __SWITCH__
    consoleInit(nullptr);
#endif
    initialized_ = true;
    return true;
}

void ConsoleRenderer::shutdown() {
#ifdef __SWITCH__
    if (initialized_) {
        consoleExit(nullptr);
    }
#endif
    initialized_ = false;
}

std::string ConsoleRenderer::format_frame(const AppController& controller) {
    std::ostringstream out;
    const auto& sum = controller.summary();

    out << "==============================================================================\n";
    out << " NSHB Updater v" << core::kAppVersion << " | ";
    out << (controller.active_screen() == Screen::Installed ? "[INSTALLED]" : " Installed ") << " ";
    out << (controller.active_screen() == Screen::Updates ? "[UPDATES]" : " Updates ") << " ";
    out << (controller.active_screen() == Screen::History ? "[HISTORY]" : " History ") << " ";
    out << (controller.active_screen() == Screen::Settings ? "[SETTINGS]" : " Settings ") << "\n";
    out << " Summary: " << sum.total << " total | "
        << sum.ready_updates << " ready | "
        << sum.needs_review << " review | "
        << sum.unsupported << " unsupported | "
        << sum.unchecked << " unchecked\n";
    if (!controller.status_banner().empty()) {
        out << " Notice: " << controller.status_banner() << "\n";
    }
    if (controller.writes_blocked()) {
        out << " [!] WRITES BLOCKED - MANUAL RECOVERY REQUIRED (see docs/RECOVERY.md)\n";
        for (const auto& p : controller.recovery_report().manual_recovery_paths) {
            out << "     " << p << "\n";
        }
    }
    out << "------------------------------------------------------------------------------\n";

    if (controller.active_screen() == Screen::Installed || controller.active_screen() == Screen::Updates) {
        auto vis = controller.visible_apps();
        if (vis.empty()) {
            out << " (No entries match the current view/filter)\n";
        } else {
            int sel = controller.selected_index();
            int start = std::max(0, sel - 8);
            int end = std::min(static_cast<int>(vis.size()), start + 18);
            for (int i = start; i < end; ++i) {
                const auto& app = *vis[i];
                std::string name = app.installed.matched_display_name.empty()
                    ? (app.installed.metadata.title.empty() ? app.installed.filename : app.installed.metadata.title)
                    : app.installed.matched_display_name;
                std::string ver = app.installed.metadata.display_version.empty()
                    ? "Unknown version"
                    : app.installed.metadata.display_version;
                out << (i == sel ? " > " : "   ")
                    << name << " [" << ver << "] "
                    << "(" << core::to_string(app.eligibility) << ")";
                if (app.catalog_entry && app.catalog_entry->support_status == core::SupportStatus::PilotCandidate) {
                    out << " [EXPERIMENTAL PILOT]";
                }
                if (app.installed.duplicate_count > 1) {
                    out << " [DUP x" << app.installed.duplicate_count << "]";
                }
                if (controller.active_screen() == Screen::Updates && app.release && !app.release->tag_name.empty()) {
                    out << " -> " << app.release->tag_name;
                    if (app.matched_asset) {
                        out << " (" << format_bytes(app.matched_asset->size) << ")";
                    }
                }
                out << "\n     Path: " << app.installed.relative_path << "\n";
            }
        }
    } else if (controller.active_screen() == Screen::Review) {
        const auto& r = controller.review();
        if (r.is_restore && r.backup) {
            out << " RESTORE PREVIEW (OFFLINE)\n";
            out << "   App:         " << r.backup->display_name << " (" << r.backup->variant << ")\n";
            out << "   Version:     " << r.backup->version << "\n";
            out << "   Destination: " << r.backup->original_target_path << "\n";
            out << "   Backup SHA:  " << r.backup->sha256.substr(0, 16) << "...\n";
        } else if (r.app) {
            const auto& a = *r.app;
            out << " UPDATE REVIEW\n";
            out << "   Target Path: " << a.installed.original_path << "\n";
            out << "   Installed:   " << (a.installed.metadata.display_version.empty() ? "Unknown" : a.installed.metadata.display_version) << "\n";
            if (a.release && !a.release->tag_name.empty()) {
                out << "   Proposed:    " << a.release->tag_name << "\n";
                out << "   Publisher:   " << a.release->html_url << "\n";
            }
            if (a.catalog_entry) {
                out << "   Build/Var:   " << a.catalog_entry->app_id << " (" << a.catalog_entry->variant << ")\n";
                if (a.catalog_entry->support_status == core::SupportStatus::PilotCandidate) {
                    out << "   Support:     Experimental pilot candidate (unverified on Switch hardware)\n";
                }
            }
            if (r.preflight.ok) {
                out << "   Free Space:  " << format_bytes(r.preflight.available_free_bytes)
                    << " free / " << format_bytes(r.preflight.required_free_bytes) << " required\n";
            } else {
                out << "   Status:      " << r.preflight.error << "\n";
            }
            out << "   Notes [Up/Down]:\n";
            for (int row = 0; row < ReviewContext::visible_lines; ++row) {
                size_t i = r.notes_scroll_line + row;
                if (i >= r.notes.size()) break;
                out << "     " << r.notes[i] << "\n";
            }
        }
        out << "\n   Action: "
            << (!r.confirm_focused ? "[ CANCEL ]" : "  Cancel  ") << "    "
            << (r.confirm_focused ? "[ CONFIRM ]" : (r.preflight.ok ? "  Confirm  " : " (Blocked) ")) << "\n";
    } else if (controller.active_screen() == Screen::Progress) {
        const auto& p = controller.progress();
        out << " " << p.title << "\n";
        out << " Target: " << p.target_path << "\n\n";
        for (const auto& st : p.stages) {
            out << "   " << stage_state_label(st.state) << " " << st.label << ": " << st.detail;
            if (st.bytes_total > 0) {
                out << " (" << format_bytes(st.bytes_done) << "/" << format_bytes(st.bytes_total) << ")";
            }
            out << "\n";
        }
        if (p.finished) {
            out << "\n Result: " << p.final_message << "\n";
        }
    } else if (controller.active_screen() == Screen::History) {
        out << (controller.history_focus_backups() ? " [VERIFIED BACKUPS]  Transaction Log\n"
                                                   : "  Verified Backups  [TRANSACTION LOG]\n");
        if (controller.history_focus_backups()) {
            const auto& bks = controller.backups();
            if (bks.empty()) {
                out << " (No verified backups yet)\n";
            }
            const size_t bks_start = controller.first_visible_row(10);
            for (size_t i = bks_start; i < bks.size() && i < bks_start + 10; ++i) {
                const auto& b = bks[i];
                out << (static_cast<int>(i) == controller.history_selected_index() ? " > " : "   ")
                    << b.display_name << " v" << b.version << " [" << (b.verified ? "VERIFIED" : "INVALID") << "]\n"
                    << "     Dest: " << b.original_target_path << "\n";
            }
        } else {
            const auto& hist = controller.history();
            if (hist.empty()) {
                out << " (No transactions recorded yet)\n";
            }
            const size_t hist_start = controller.first_visible_row(10);
            for (size_t i = hist_start; i < hist.size() && i < hist_start + 10; ++i) {
                const auto& h = hist[hist.size() - 1 - i];
                out << (static_cast<int>(i) == controller.history_selected_index() ? " > " : "   ")
                    << core::to_string(h.kind) << " " << h.app_id << " (" << h.old_version << " -> " << h.new_version
                    << ") : " << h.outcome;
                if (!h.error_detail.empty()) out << " - " << h.error_detail;
                out << "\n";
            }
        }
    } else if (controller.active_screen() == Screen::Settings) {
        auto rows = controller.settings_rows();
        const size_t rows_start = controller.first_visible_row(10);
        for (size_t i = rows_start; i < rows.size() && i < rows_start + 10; ++i) {
            out << (static_cast<int>(i) == controller.settings_selected_index() ? " > " : "   ")
                << rows[i].label << ": " << rows[i].value << " (" << rows[i].action_hint << ")\n";
        }
    }

    out << "------------------------------------------------------------------------------\n";
    out << " " << controller.current_button_legend() << "\n";
    out << "==============================================================================\n";
    return out.str();
}

void ConsoleRenderer::render(const AppController& controller, bool) {
    std::string frame = format_frame(controller);
#ifdef __SWITCH__
    consoleClear();
    std::fputs(frame.c_str(), stdout);
    consoleUpdate(nullptr);
#else
    std::fputs("\033[2J\033[H", stdout);
    std::fputs(frame.c_str(), stdout);
    std::fflush(stdout);
#endif
}

} // namespace nshb::ui
