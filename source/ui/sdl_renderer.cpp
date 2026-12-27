#include "ui/sdl_renderer.hpp"

#ifdef NSHB_USE_SDL2
#include "ui/bitmap_font.hpp"

#include <algorithm>
#include <cstdio>

namespace nshb::ui {

namespace {

std::string format_bytes_ui(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return buf;
    }
    if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
        return buf;
    }
    return std::to_string(bytes) + " B";
}

} // namespace

bool SdlRenderer::initialize(bool docked) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        return false;
    }
    width_ = docked ? 1920 : 1280;
    height_ = docked ? 1080 : 720;
    window_ = SDL_CreateWindow("NSHB Updater",
                               SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               width_, height_, SDL_WINDOW_SHOWN);
    if (!window_) {
        SDL_Quit();
        return false;
    }
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        SDL_Quit();
        return false;
    }
    SDL_RenderSetLogicalSize(renderer_, 1280, 720);
    return true;
}

void SdlRenderer::shutdown() {
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    SDL_Quit();
}

void SdlRenderer::draw_rect(int x, int y, int w, int h, Color c) {
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_Rect r{x, y, w, h};
    SDL_RenderFillRect(renderer_, &r);
}

void SdlRenderer::draw_outline(int x, int y, int w, int h, int thickness, Color c) {
    draw_rect(x, y, w, thickness, c);
    draw_rect(x, y + h - thickness, w, thickness, c);
    draw_rect(x, y, thickness, h, c);
    draw_rect(x + w - thickness, y, thickness, h, c);
}

void SdlRenderer::draw_text(int x, int y, int scale, Color c, const std::string& text, int max_chars) {
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    int cx = x;
    int count = 0;
    for (char ch : text) {
        if (count >= max_chars) break;
        const uint8_t* glyph = glyph_8x8(ch);
        for (int row = 0; row < 8; ++row) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < 8; ++col) {
                // Bit 0 is leftmost pixel in this bitmap table
                if (bits & (1U << col)) {
                    SDL_Rect px{cx + col * scale, y + row * scale, scale, scale};
                    SDL_RenderFillRect(renderer_, &px);
                }
            }
        }
        cx += 8 * scale;
        ++count;
    }
}

SdlRenderer::Color SdlRenderer::status_color(core::EligibilityStatus s) const {
    switch (s) {
        case core::EligibilityStatus::ReadyToInstall: return {46, 160, 67, 255};
        case core::EligibilityStatus::NewReleaseFound: return {210, 153, 34, 255};
        case core::EligibilityStatus::NeedsReview: return {227, 130, 38, 255};
        case core::EligibilityStatus::UpToDate: return {56, 139, 253, 255};
        case core::EligibilityStatus::LocalNewer: return {137, 87, 229, 255};
        case core::EligibilityStatus::InfoOnly: return {90, 130, 160, 255};
        case core::EligibilityStatus::InvalidFile:
        case core::EligibilityStatus::Blocked: return {218, 54, 51, 255};
        default: return {110, 118, 129, 255};
    }
}

void SdlRenderer::render(const AppController& controller, bool) {
    if (!renderer_) return;

    const Color kBg{18, 22, 28, 255};
    const Color kPanel{28, 34, 44, 255};
    const Color kCard{36, 44, 58, 255};
    const Color kFocus{88, 166, 255, 255};
    const Color kText{240, 246, 252, 255};
    const Color kMuted{158, 170, 184, 255};
    const Color kWarn{227, 130, 38, 255};
    const Color kErr{218, 54, 51, 255};
    const Color kOk{46, 160, 67, 255};

    SDL_SetRenderDrawColor(renderer_, kBg.r, kBg.g, kBg.b, kBg.a);
    SDL_RenderClear(renderer_);

    // Top Header Bar
    draw_rect(0, 0, 1280, 68, kPanel);
    draw_text(24, 18, 3, kText, std::string("NSHB Updater v") + core::kAppVersion);

    // Tab pills
    struct TabDef { Screen scr; const char* label; int x; };
    const TabDef tabs[4] = {
        {Screen::Installed, "Installed", 490},
        {Screen::Updates,   "Updates",   675},
        {Screen::History,   "History",   845},
        {Screen::Settings,  "Settings",  1015},
    };
    for (const auto& t : tabs) {
        bool active = (controller.active_screen() == t.scr);
        draw_rect(t.x, 14, 158, 40, active ? kFocus : kCard);
        draw_text(t.x + 14, 26, 2, active ? Color{15, 20, 28, 255} : kText, t.label);
    }

    // Summary & Notice Strip
    const auto& sum = controller.summary();
    draw_rect(0, 72, 1280, 44, {22, 28, 36, 255});
    std::string sum_line = "Installed: " + std::to_string(sum.total) +
                           " | Ready: " + std::to_string(sum.ready_updates) +
                           " | Review: " + std::to_string(sum.needs_review) +
                           " | Unchecked: " + std::to_string(sum.unchecked) +
                           " | Unsupported: " + std::to_string(sum.unsupported);
    draw_text(24, 86, 2, kMuted, sum_line, 76);

    int content_top = 124;
    if (controller.writes_blocked()) {
        draw_rect(24, content_top, 1232, 36, kErr);
        draw_text(36, content_top + 10, 2, kText, "WRITES BLOCKED: Manual recovery required - check History/Journal", 74);
        content_top += 44;
    } else if (!controller.status_banner().empty()) {
        draw_rect(24, content_top, 1232, 34, kCard);
        draw_text(36, content_top + 9, 2, kText, controller.status_banner(), 74);
        content_top += 42;
    }

    // Main Content Area
    if (controller.active_screen() == Screen::Installed || controller.active_screen() == Screen::Updates) {
        auto vis = controller.visible_apps();
        if (vis.empty()) {
            draw_text(40, content_top + 40, 2, kMuted, "No apps match the current tab/filter. Press X to check GitHub or Y to change filter.");
        } else {
            int sel = controller.selected_index();
            const int rows_per_page = 7;
            int start = std::max(0, sel - rows_per_page / 2);
            if (start + rows_per_page > static_cast<int>(vis.size())) {
                start = std::max(0, static_cast<int>(vis.size()) - rows_per_page);
            }
            int end = std::min(static_cast<int>(vis.size()), start + rows_per_page);

            int y = content_top;
            for (int i = start; i < end; ++i) {
                const auto& app = *vis[i];
                bool focused = (i == sel);
                draw_rect(24, y, 1232, 66, focused ? Color{46, 58, 76, 255} : kCard);
                if (focused) {
                    draw_outline(24, y, 1232, 66, 3, kFocus);
                }

                std::string title = app.installed.matched_display_name.empty()
                    ? (app.installed.metadata.title.empty() ? app.installed.filename : app.installed.metadata.title)
                    : app.installed.matched_display_name;
                std::string ver = app.installed.metadata.display_version.empty()
                    ? "Unknown version"
                    : app.installed.metadata.display_version;
                if (app.installed.duplicate_count > 1) {
                    title += " [DUP x" + std::to_string(app.installed.duplicate_count) + "]";
                }

                draw_text(40, y + 10, 2, kText, title + "  (" + ver + ")", 54);
                std::string sub = app.installed.relative_path;
                if (app.release && !app.release->tag_name.empty()) {
                    sub += "  |  Latest: " + app.release->tag_name;
                    if (app.matched_asset) sub += " (" + format_bytes_ui(app.matched_asset->size) + ")";
                }
                draw_text(40, y + 38, 2, kMuted, sub, 60);

                // Status badge with text label alongside color
                Color sc = status_color(app.eligibility);
                std::string badge = core::to_string(app.eligibility);
                draw_rect(976, y + 15, 264, 36, sc);
                draw_text(988, y + 25, 2, kText, badge, 15);
                y += 74;
            }
        }
    } else if (controller.active_screen() == Screen::Review) {
        const auto& r = controller.review();
        draw_rect(48, content_top, 1184, 490, kPanel);
        draw_outline(48, content_top, 1184, 490, 2, kFocus);

        int y = content_top + 20;
        if (r.is_restore && r.backup) {
            draw_text(72, y, 3, kText, "OFFLINE RESTORE CONFIRMATION");
            y += 42;
            draw_text(72, y, 2, kText, "App: " + r.backup->display_name + " (" + r.backup->variant + ")"); y += 28;
            draw_text(72, y, 2, kText, "Restore Version: " + r.backup->version); y += 28;
            draw_text(72, y, 2, kText, "Exact Destination: " + r.backup->original_target_path, 68); y += 28;
            draw_text(72, y, 2, kMuted, "Verified SHA-256: " + r.backup->sha256.substr(0, 32) + "..."); y += 32;
            draw_text(72, y, 2, kWarn, "Note: Restores the executable only; app settings changed after launch may persist.", 70);
        } else if (r.app) {
            const auto& a = *r.app;
            draw_text(72, y, 3, kText, "UPDATE REVIEW");
            y += 42;
            draw_text(72, y, 2, kText, "Target File: " + a.installed.original_path, 68); y += 28;
            std::string cur_v = a.installed.metadata.display_version.empty() ? "Unknown version" : a.installed.metadata.display_version;
            std::string new_v = (a.release && !a.release->tag_name.empty()) ? a.release->tag_name : "Unchecked";
            draw_text(72, y, 2, kText, "Version: " + cur_v + "  ->  " + new_v, 68); y += 28;
            if (a.catalog_entry) {
                draw_text(72, y, 2, kText, "Build/Variant: " + a.catalog_entry->app_id + " / " + a.catalog_entry->variant, 68); y += 28;
            }
            if (a.release && !a.release->html_url.empty()) {
                draw_text(72, y, 2, kMuted, "Publisher: " + a.release->html_url, 68); y += 28;
            }
            if (r.preflight.ok) {
                draw_text(72, y, 2, kOk,
                          "Space Check OK: " + format_bytes_ui(r.preflight.available_free_bytes) +
                              " free / " + format_bytes_ui(r.preflight.required_free_bytes) + " required");
                y += 32;
            } else {
                draw_text(72, y, 2, kWarn, "Install Blocked: " + r.preflight.error, 68);
                y += 32;
            }
            if (a.release && !a.release->body_plain.empty()) {
                draw_text(72, y, 2, kMuted, "Release Notes (plain text):"); y += 24;
                draw_text(72, y, 2, kText, a.release->body_plain.substr(0, 66), 66);
            }
        }

        // Cancel (DEFAULT) and Confirm buttons
        int by = content_top + 412;
        draw_rect(360, by, 240, 54, !r.confirm_focused ? kFocus : kCard);
        if (!r.confirm_focused) draw_outline(360, by, 240, 54, 3, kText);
        draw_text(432, by + 18, 2, !r.confirm_focused ? Color{15, 20, 28, 255} : kText, "CANCEL");

        Color conf_bg = r.preflight.ok ? (r.confirm_focused ? kOk : kCard) : Color{60, 60, 66, 255};
        draw_rect(680, by, 260, 54, conf_bg);
        if (r.confirm_focused) draw_outline(680, by, 260, 54, 3, kText);
        draw_text(720, by + 18, 2, kText, r.preflight.ok ? (r.is_restore ? "CONFIRM RESTORE" : "CONFIRM UPDATE") : "UNAVAILABLE");
    } else if (controller.active_screen() == Screen::Progress) {
        const auto& p = controller.progress();
        draw_rect(48, content_top, 1184, 490, kPanel);
        draw_text(72, content_top + 20, 3, kText, p.title, 46);
        draw_text(72, content_top + 58, 2, kMuted, "Target: " + p.target_path, 70);

        int y = content_top + 104;
        for (const auto& st : p.stages) {
            Color c = kMuted;
            std::string badge = "PENDING";
            if (st.state == core::StageState::Active) { c = kFocus; badge = "ACTIVE"; }
            else if (st.state == core::StageState::Completed) { c = kOk; badge = "DONE"; }
            else if (st.state == core::StageState::Failed) { c = kErr; badge = "FAILED"; }
            else if (st.state == core::StageState::Canceled) { c = kWarn; badge = "CANCELED"; }

            draw_rect(72, y, 1136, 54, kCard);
            draw_rect(84, y + 10, 140, 34, c);
            draw_text(96, y + 19, 2, kText, badge);
            draw_text(244, y + 10, 2, kText, st.label);
            draw_text(244, y + 32, 2, kMuted, st.detail, 56);

            if (st.bytes_total > 0) {
                int bar_w = 240;
                int fill_w = static_cast<int>((std::min(st.bytes_done, st.bytes_total) * static_cast<uint64_t>(bar_w)) / st.bytes_total);
                draw_rect(948, y + 18, bar_w, 18, kBg);
                draw_rect(948, y + 18, fill_w, 18, c);
            }
            y += 64;
        }
        if (p.finished) {
            draw_text(72, content_top + 440, 2, p.succeeded ? kOk : kErr, "Outcome: " + p.final_message, 70);
        }
    } else if (controller.active_screen() == Screen::History) {
        draw_rect(24, content_top, 260, 38, controller.history_focus_backups() ? kFocus : kCard);
        draw_text(38, content_top + 10, 2, controller.history_focus_backups() ? Color{15, 20, 28, 255} : kText, "Verified Backups");

        draw_rect(296, content_top, 260, 38, !controller.history_focus_backups() ? kFocus : kCard);
        draw_text(310, content_top + 10, 2, !controller.history_focus_backups() ? Color{15, 20, 28, 255} : kText, "Transaction Log");

        int y = content_top + 50;
        if (controller.history_focus_backups()) {
            const auto& bks = controller.backups();
            if (bks.empty()) {
                draw_text(40, y + 20, 2, kMuted, "No verified backups stored yet.");
            }
            for (size_t i = 0; i < bks.size() && i < 6; ++i) {
                bool foc = static_cast<int>(i) == controller.history_selected_index();
                draw_rect(24, y, 1232, 64, foc ? Color{46, 58, 76, 255} : kCard);
                if (foc) draw_outline(24, y, 1232, 64, 3, kFocus);
                draw_text(40, y + 10, 2, kText, bks[i].display_name + "  v" + bks[i].version, 54);
                draw_text(40, y + 36, 2, kMuted, bks[i].original_target_path, 60);
                draw_rect(1030, y + 14, 210, 36, bks[i].verified ? kOk : kErr);
                draw_text(1046, y + 24, 2, kText, bks[i].verified ? "VERIFIED" : "INVALID");
                y += 72;
            }
        } else {
            const auto& hist = controller.history();
            if (hist.empty()) {
                draw_text(40, y + 20, 2, kMuted, "No transactions recorded yet.");
            }
            for (size_t i = 0; i < hist.size() && i < 6; ++i) {
                const auto& h = hist[hist.size() - 1 - i];
                bool foc = static_cast<int>(i) == controller.history_selected_index();
                draw_rect(24, y, 1232, 64, foc ? Color{46, 58, 76, 255} : kCard);
                if (foc) draw_outline(24, y, 1232, 64, 3, kFocus);
                draw_text(40, y + 10, 2, kText, core::to_string(h.kind) + ": " + h.app_id + " (" + h.old_version + " -> " + h.new_version + ")", 56);
                draw_text(40, y + 36, 2, kMuted, h.outcome + (h.error_detail.empty() ? "" : (" - " + h.error_detail)), 70);
                y += 72;
            }
        }
    } else if (controller.active_screen() == Screen::Settings) {
        auto rows = controller.settings_rows();
        int y = content_top;
        for (size_t i = 0; i < rows.size() && i < 7; ++i) {
            bool foc = static_cast<int>(i) == controller.settings_selected_index();
            draw_rect(24, y, 1232, 62, foc ? Color{46, 58, 76, 255} : kCard);
            if (foc) draw_outline(24, y, 1232, 62, 3, kFocus);
            draw_text(40, y + 10, 2, kText, rows[i].label, 48);
            draw_text(40, y + 36, 2, kMuted, rows[i].action_hint, 48);
            draw_text(900, y + 20, 2, kFocus, rows[i].value, 22);
            y += 70;
        }
    }

    // Persistent Bottom Button Legend
    draw_rect(0, 668, 1280, 52, kPanel);
    draw_text(24, 686, 2, kText, controller.current_button_legend(), 76);

    SDL_RenderPresent(renderer_);
}

} // namespace nshb::ui
#endif
