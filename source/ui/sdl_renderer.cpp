#include "ui/sdl_renderer.hpp"

#ifdef NSHB_USE_SDL2
#include "ui/bitmap_font.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace nshb::ui {

namespace {

// Option B Palette (modern Switch dark slate + crisp sky-blue focus)
constexpr int kLogicalW = 1280;
constexpr int kLogicalH = 720;
constexpr int kSidebarW = 248;
constexpr int kFooterH = 52;
constexpr int kMainX = kSidebarW;
constexpr int kMainW = kLogicalW - kSidebarW;
constexpr int kMainH = kLogicalH - kFooterH;

std::string format_bytes_ui(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f GiB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        return buf;
    }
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

std::string app_display_name(const core::EvaluatedApp& app) {
    if (!app.installed.matched_display_name.empty()) return app.installed.matched_display_name;
    if (!app.installed.metadata.title.empty()) return app.installed.metadata.title;
    return app.installed.filename;
}

std::string make_monogram(const std::string& name) {
    std::string out;
    bool take_next = true;
    for (unsigned char c : name) {
        if (std::isalnum(c)) {
            if (take_next) {
                out.push_back(static_cast<char>(std::toupper(c)));
                if (out.size() == 2) return out;
                take_next = false;
            }
        } else {
            take_next = true;
        }
    }
    if (out.size() < 2) {
        for (unsigned char c : name) {
            if (std::isalnum(c)) {
                char up = static_cast<char>(std::toupper(c));
                if (out.empty() || out.back() != up) {
                    out.push_back(up);
                    if (out.size() == 2) return out;
                }
            }
        }
    }
    return out.empty() ? "HB" : out;
}

int bitmap_scale_for(int font_idx) {
    switch (font_idx) {
        case 0: return 1;
        case 1: return 2;
        case 2: return 2;
        default: return 3;
    }
}

} // namespace

bool SdlRenderer::initialize(bool docked) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        return false;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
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

    SDL_RenderSetLogicalSize(renderer_, kLogicalW, kLogicalH);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

#ifdef NSHB_USE_SDL2_TTF
    if (TTF_Init() == 0) {
#ifdef __SWITCH__
        PlFontData std_font{};
        if (R_SUCCEEDED(plGetSharedFontByType(&std_font, PlSharedFontType_Standard)) &&
            std_font.address != nullptr && std_font.size > 0) {
            font_sm_ = TTF_OpenFontRW(SDL_RWFromConstMem(std_font.address, static_cast<int>(std_font.size)), 1, 14);
            font_md_ = TTF_OpenFontRW(SDL_RWFromConstMem(std_font.address, static_cast<int>(std_font.size)), 1, 17);
            font_lg_ = TTF_OpenFontRW(SDL_RWFromConstMem(std_font.address, static_cast<int>(std_font.size)), 1, 21);
            font_xl_ = TTF_OpenFontRW(SDL_RWFromConstMem(std_font.address, static_cast<int>(std_font.size)), 1, 26);
            ttf_ready_ = (font_sm_ && font_md_ && font_lg_ && font_xl_);
        }
#else
        const char* fallbacks[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        };
        for (const char* path : fallbacks) {
            font_sm_ = TTF_OpenFont(path, 14);
            if (font_sm_) {
                font_md_ = TTF_OpenFont(path, 17);
                font_lg_ = TTF_OpenFont(path, 21);
                font_xl_ = TTF_OpenFont(path, 26);
                ttf_ready_ = (font_sm_ && font_md_ && font_lg_ && font_xl_);
                break;
            }
        }
#endif
    }
#endif

#ifdef NSHB_USE_SDL2_IMAGE
    img_ready_ = ((IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG) & (IMG_INIT_JPG | IMG_INIT_PNG)) != 0);
#endif

    return true;
}

void SdlRenderer::clear_caches() {
    for (auto& kv : text_cache_) {
        if (kv.second.texture) SDL_DestroyTexture(kv.second.texture);
    }
    text_cache_.clear();

    for (auto& kv : icon_cache_) {
        if (kv.second) SDL_DestroyTexture(kv.second);
    }
    icon_cache_.clear();
}

void SdlRenderer::shutdown() {
    clear_caches();

#ifdef NSHB_USE_SDL2_IMAGE
    if (img_ready_) {
        IMG_Quit();
        img_ready_ = false;
    }
#endif

#ifdef NSHB_USE_SDL2_TTF
    if (font_sm_) { TTF_CloseFont(font_sm_); font_sm_ = nullptr; }
    if (font_md_) { TTF_CloseFont(font_md_); font_md_ = nullptr; }
    if (font_lg_) { TTF_CloseFont(font_lg_); font_lg_ = nullptr; }
    if (font_xl_) { TTF_CloseFont(font_xl_); font_xl_ = nullptr; }
    if (ttf_ready_) {
        TTF_Quit();
        ttf_ready_ = false;
    }
#endif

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

#ifdef NSHB_USE_SDL2_TTF
TTF_Font* SdlRenderer::pick_font(FontSize size) const {
    switch (size) {
        case FontSize::Small: return font_sm_;
        case FontSize::Medium: return font_md_;
        case FontSize::Large: return font_lg_;
        case FontSize::Title: return font_xl_;
    }
    return font_md_;
}
#endif

void SdlRenderer::draw_rect(int x, int y, int w, int h, Color c) {
    if (w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_Rect r{x, y, w, h};
    SDL_RenderFillRect(renderer_, &r);
}

void SdlRenderer::draw_rounded_rect(int x, int y, int w, int h, int radius, Color c) {
    if (w <= 0 || h <= 0) return;
    int r = std::min(radius, std::min(w / 2, h / 2));
    if (r <= 1) {
        draw_rect(x, y, w, h, c);
        return;
    }
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    // Center band
    SDL_Rect mid{x, y + r, w, h - 2 * r};
    SDL_RenderFillRect(renderer_, &mid);
    // Top & bottom rounded corner scanlines
    for (int dy = 0; dy < r; ++dy) {
        double yoff = static_cast<double>(r - dy) - 0.5;
        int dx = r - static_cast<int>(std::floor(std::sqrt(static_cast<double>(r * r) - yoff * yoff) + 0.5));
        SDL_Rect top{x + dx, y + dy, w - 2 * dx, 1};
        SDL_Rect bot{x + dx, y + h - 1 - dy, w - 2 * dx, 1};
        SDL_RenderFillRect(renderer_, &top);
        SDL_RenderFillRect(renderer_, &bot);
    }
}

void SdlRenderer::draw_rounded_outline(int x, int y, int w, int h, int radius, int thickness, Color c) {
    if (thickness <= 0 || w <= 0 || h <= 0) return;
    int r = std::min(radius, std::min(w / 2, h / 2));
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);

    // Straight edges
    SDL_Rect top{x + r, y, w - 2 * r, thickness};
    SDL_Rect bot{x + r, y + h - thickness, w - 2 * r, thickness};
    SDL_Rect left{x, y + r, thickness, h - 2 * r};
    SDL_Rect right{x + w - thickness, y + r, thickness, h - 2 * r};
    SDL_RenderFillRect(renderer_, &top);
    SDL_RenderFillRect(renderer_, &bot);
    SDL_RenderFillRect(renderer_, &left);
    SDL_RenderFillRect(renderer_, &right);

    // Rounded corner arcs
    for (int dy = 0; dy < r; ++dy) {
        double yoff = static_cast<double>(r - dy) - 0.5;
        int outer_dx = r - static_cast<int>(std::floor(std::sqrt(static_cast<double>(r * r) - yoff * yoff) + 0.5));
        int inner_r = std::max(0, r - thickness);
        int inner_dx = r;
        if (dy >= thickness && inner_r > 0) {
            double iy = static_cast<double>(inner_r - (dy - thickness)) - 0.5;
            if (iy < static_cast<double>(inner_r)) {
                inner_dx = r - static_cast<int>(std::floor(std::sqrt(static_cast<double>(inner_r * inner_r) - iy * iy) + 0.5));
            }
        }
        int span = std::max(thickness, inner_dx - outer_dx);
        SDL_Rect tl{x + outer_dx, y + dy, span, 1};
        SDL_Rect tr{x + w - outer_dx - span, y + dy, span, 1};
        SDL_Rect bl{x + outer_dx, y + h - 1 - dy, span, 1};
        SDL_Rect br{x + w - outer_dx - span, y + h - 1 - dy, span, 1};
        SDL_RenderFillRect(renderer_, &tl);
        SDL_RenderFillRect(renderer_, &tr);
        SDL_RenderFillRect(renderer_, &bl);
        SDL_RenderFillRect(renderer_, &br);
    }
}

int SdlRenderer::measure_text_width(FontSize size, const std::string& text) {
    if (text.empty()) return 0;
#ifdef NSHB_USE_SDL2_TTF
    if (ttf_ready_) {
        TTF_Font* f = pick_font(size);
        int w = 0, h = 0;
        if (f && TTF_SizeUTF8(f, text.c_str(), &w, &h) == 0) {
            return w;
        }
    }
#endif
    int scale = bitmap_scale_for(static_cast<int>(size));
    return static_cast<int>(text.size()) * 8 * scale;
}

std::string SdlRenderer::ellipsize(FontSize size, const std::string& text, int max_width_px) {
    if (max_width_px <= 0 || measure_text_width(size, text) <= max_width_px) {
        return text;
    }
    const std::string dots = "...";
    std::string trimmed = text;
    while (!trimmed.empty() && measure_text_width(size, trimmed + dots) > max_width_px) {
        trimmed.pop_back();
    }
    return trimmed + dots;
}

void SdlRenderer::draw_text(int x, int y, FontSize size, Color c, const std::string& text, int max_width_px) {
    if (text.empty()) return;
    std::string shown = (max_width_px > 0) ? ellipsize(size, text, max_width_px) : text;

#ifdef NSHB_USE_SDL2_TTF
    if (ttf_ready_) {
        TTF_Font* f = pick_font(size);
        if (f) {
            char key_hdr[32];
            std::snprintf(key_hdr, sizeof(key_hdr), "%d|%u,%u,%u|",
                          static_cast<int>(size), c.r, c.g, c.b);
            std::string cache_key = std::string(key_hdr) + shown;

            auto it = text_cache_.find(cache_key);
            if (it == text_cache_.end()) {
                if (text_cache_.size() >= 320) {
                    for (auto& kv : text_cache_) {
                        if (kv.second.texture) SDL_DestroyTexture(kv.second.texture);
                    }
                    text_cache_.clear();
                }
                SDL_Color sc{c.r, c.g, c.b, c.a};
                SDL_Surface* surf = TTF_RenderUTF8_Blended(f, shown.c_str(), sc);
                if (surf) {
                    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surf);
                    CachedText ct{tex, surf->w, surf->h};
                    SDL_FreeSurface(surf);
                    it = text_cache_.emplace(std::move(cache_key), ct).first;
                }
            }
            if (it != text_cache_.end() && it->second.texture) {
                SDL_Rect dst{x, y, it->second.w, it->second.h};
                SDL_RenderCopy(renderer_, it->second.texture, nullptr, &dst);
                return;
            }
        }
    }
#endif

    // Bitmap fallback if SDL2_ttf or Horizon OS shared font is unavailable
    int scale = bitmap_scale_for(static_cast<int>(size));
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    int cx = x;
    for (char ch : shown) {
        const uint8_t* glyph = glyph_8x8(ch);
        for (int row = 0; row < 8; ++row) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < 8; ++col) {
                if (bits & (1U << col)) {
                    SDL_Rect px{cx + col * scale, y + row * scale, scale, scale};
                    SDL_RenderFillRect(renderer_, &px);
                }
            }
        }
        cx += 8 * scale;
    }
}

void SdlRenderer::draw_text_centered(int x, int y, int w, int h, FontSize size, Color c, const std::string& text) {
    std::string shown = ellipsize(size, text, w - 8);
    int tw = measure_text_width(size, shown);
    int th = 18;
#ifdef NSHB_USE_SDL2_TTF
    if (ttf_ready_) {
        TTF_Font* f = pick_font(size);
        if (f) th = TTF_FontHeight(f);
    } else {
        th = 8 * bitmap_scale_for(static_cast<int>(size));
    }
#else
    th = 8 * bitmap_scale_for(static_cast<int>(size));
#endif
    draw_text(x + (w - tw) / 2, y + (h - th) / 2, size, c, shown);
}

void SdlRenderer::draw_wrapped_text(int x, int y, int max_w, int max_lines, int line_h,
                                    FontSize size, Color c, const std::string& text) {
    int line_idx = 0;
    size_t pos = 0;
    while (pos < text.size() && line_idx < max_lines) {
        size_t nl = text.find('\n', pos);
        std::string para = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;

        if (para.empty()) {
            line_idx++;
            continue;
        }

        // Greedy word wrap
        size_t wpos = 0;
        while (wpos < para.size() && line_idx < max_lines) {
            std::string cur;
            while (wpos < para.size()) {
                size_t sp = para.find(' ', wpos);
                std::string word = (sp == std::string::npos) ? para.substr(wpos) : para.substr(wpos, sp - wpos);
                std::string trial = cur.empty() ? word : (cur + " " + word);
                if (!cur.empty() && measure_text_width(size, trial) > max_w) {
                    break;
                }
                cur = std::move(trial);
                wpos = (sp == std::string::npos) ? para.size() : sp + 1;
            }
            if (cur.empty()) break;
            draw_text(x, y + line_idx * line_h, size, c, cur, max_w);
            line_idx++;
        }
    }
}

SDL_Texture* SdlRenderer::get_or_load_nro_icon(const AppController& controller,
                                               const core::InstalledEntry& entry) {
#ifdef NSHB_USE_SDL2_IMAGE
    if (!img_ready_ || entry.metadata.icon_size == 0 || entry.original_path.empty()) {
        return nullptr;
    }
    auto it = icon_cache_.find(entry.original_path);
    if (it != icon_cache_.end()) {
        return it->second;
    }
    if (icon_cache_.size() >= 96) {
        for (auto& kv : icon_cache_) {
            if (kv.second) SDL_DestroyTexture(kv.second);
        }
        icon_cache_.clear();
    }

    SDL_Texture* tex = nullptr;
    std::vector<uint8_t> jpeg;
    auto st = controller.filesystem().read_file_range(
        entry.original_path,
        entry.metadata.icon_offset,
        static_cast<size_t>(entry.metadata.icon_size),
        jpeg);
    if (st.ok && !jpeg.empty()) {
        SDL_RWops* rw = SDL_RWFromConstMem(jpeg.data(), static_cast<int>(jpeg.size()));
        if (rw) {
            tex = IMG_LoadTexture_RW(renderer_, rw, 1);
        }
    }
    icon_cache_[entry.original_path] = tex;
    return tex;
#else
    (void)controller;
    (void)entry;
    return nullptr;
#endif
}

SdlRenderer::Color SdlRenderer::monogram_color(const std::string& key) const {
    static constexpr Color kSwatches[8] = {
        {31, 111, 235, 255}, // blue
        {137, 87, 229, 255}, // purple
        {14, 165, 233, 255}, // sky
        {217, 119, 6, 255},  // amber
        {225, 29, 72, 255},  // rose
        {16, 185, 129, 255}, // emerald
        {71, 85, 105, 255},  // slate
        {99, 102, 241, 255}, // indigo
    };
    size_t h = 0;
    for (unsigned char c : key) h = h * 31 + c;
    return kSwatches[h % 8];
}

void SdlRenderer::draw_app_icon(const AppController& controller,
                                const core::InstalledEntry& entry,
                                int x, int y, int sz) {
    SDL_Texture* tex = get_or_load_nro_icon(controller, entry);
    if (tex) {
        draw_rounded_rect(x - 1, y - 1, sz + 2, sz + 2, 10, {255, 255, 255, 36});
        SDL_Rect dst{x, y, sz, sz};
        SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        return;
    }
    std::string label = !entry.matched_display_name.empty()
        ? entry.matched_display_name
        : (!entry.metadata.title.empty() ? entry.metadata.title : entry.filename);
    draw_rounded_rect(x, y, sz, sz, 12, monogram_color(label));
    draw_rounded_outline(x, y, sz, sz, 12, 1, {255, 255, 255, 45});
    draw_text_centered(x, y, sz, sz, sz >= 72 ? FontSize::Large : FontSize::Medium,
                       {255, 255, 255, 255}, make_monogram(label));
}

SdlRenderer::Color SdlRenderer::status_color(core::EligibilityStatus s) const {
    switch (s) {
        case core::EligibilityStatus::ReadyToInstall: return {35, 134, 54, 255};
        case core::EligibilityStatus::NewReleaseFound: return {194, 120, 12, 255};
        case core::EligibilityStatus::NeedsReview: return {217, 119, 6, 255};
        case core::EligibilityStatus::UpToDate: return {37, 99, 235, 255};
        case core::EligibilityStatus::LocalNewer: return {124, 58, 237, 255};
        case core::EligibilityStatus::InfoOnly: return {59, 130, 246, 255};
        case core::EligibilityStatus::InvalidFile:
        case core::EligibilityStatus::Blocked: return {207, 46, 46, 255};
        default: return {75, 85, 99, 255};
    }
}

std::string SdlRenderer::short_status_label(core::EligibilityStatus s) const {
    switch (s) {
        case core::EligibilityStatus::ReadyToInstall: return "Update";
        case core::EligibilityStatus::NewReleaseFound: return "Blocked";
        case core::EligibilityStatus::NeedsReview: return "Review";
        case core::EligibilityStatus::UpToDate: return "Current";
        case core::EligibilityStatus::LocalNewer: return "Local+";
        case core::EligibilityStatus::InfoOnly: return "Info";
        case core::EligibilityStatus::Unchecked: return "Unchecked";
        case core::EligibilityStatus::Ignored: return "Ignored";
        case core::EligibilityStatus::SkippedRelease: return "Skipped";
        case core::EligibilityStatus::Unsupported: return "Unsupported";
        case core::EligibilityStatus::InvalidFile: return "Invalid";
        case core::EligibilityStatus::Blocked: return "Blocked";
    }
    return "Unknown";
}

void SdlRenderer::render_sidebar(const AppController& controller) {
    const Color kSidebarBg{22, 28, 40, 255};
    const Color kAccent{76, 194, 255, 255};
    const Color kDarkInk{11, 16, 24, 255};
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kSummaryBg{16, 21, 31, 255};
    const Color kGreen{35, 134, 54, 255};

    draw_rect(0, 0, kSidebarW, kMainH, kSidebarBg);
    draw_rect(kSidebarW - 1, 0, 1, kMainH, {255, 255, 255, 26});

    // Brand title
    draw_rounded_rect(20, 22, 38, 38, 10, {76, 194, 255, 42});
    draw_rounded_outline(20, 22, 38, 38, 10, 1, {76, 194, 255, 110});
    draw_text_centered(20, 22, 38, 38, FontSize::Medium, kAccent, "NS");
    draw_text(68, 22, FontSize::Large, kText, "NSHB Updater");
    draw_text(68, 46, FontSize::Small, kMuted, std::string("v") + core::kAppVersion + "  •  Switch 1");

    // Sidebar Navigation Tabs
    struct NavTab { Screen scr; const char* label; };
    const NavTab tabs[4] = {
        {Screen::Installed, "Installed"},
        {Screen::Updates,   "Updates"},
        {Screen::History,   "History"},
        {Screen::Settings,  "Settings"},
    };

    const auto& sum = controller.summary();
    int ty = 92;
    for (const auto& t : tabs) {
        bool active = (controller.active_screen() == t.scr);
        if (active) {
            draw_rounded_rect(18, ty, kSidebarW - 36, 46, 12, kAccent);
            draw_text(34, ty + 13, FontSize::Medium, kDarkInk, t.label);
        } else {
            draw_rounded_rect(18, ty, kSidebarW - 36, 46, 12, {255, 255, 255, 10});
            draw_text(34, ty + 13, FontSize::Medium, {203, 213, 225, 255}, t.label);
        }

        if (t.scr == Screen::Updates && sum.ready_updates > 0) {
            std::string badge = std::to_string(sum.ready_updates);
            draw_rounded_rect(kSidebarW - 60, ty + 11, 32, 24, 12, active ? kDarkInk : kGreen);
            draw_text_centered(kSidebarW - 60, ty + 11, 32, 24, FontSize::Small,
                               active ? kAccent : kText, badge);
        }
        ty += 56;
    }

    // L / R switch hint
    draw_text(24, ty + 6, FontSize::Small, {100, 116, 139, 255}, "Use [L] / [R] to switch tabs");

    // Bottom SD Inventory Summary Card
    int sy = kMainH - 186;
    draw_rounded_rect(18, sy, kSidebarW - 36, 168, 14, kSummaryBg);
    draw_rounded_outline(18, sy, kSidebarW - 36, 168, 14, 1, {255, 255, 255, 20});

    draw_text(32, sy + 14, FontSize::Medium, kText, "SD Inventory");
    draw_text(32, sy + 42, FontSize::Small, kMuted,
              "Total installed: " + std::to_string(sum.total));
    draw_text(32, sy + 64, FontSize::Small, {52, 211, 153, 255},
              "Ready to install: " + std::to_string(sum.ready_updates));
    draw_text(32, sy + 86, FontSize::Small, {251, 191, 36, 255},
              "Needs review: " + std::to_string(sum.needs_review));
    draw_text(32, sy + 108, FontSize::Small, kMuted,
              "Unchecked: " + std::to_string(sum.unchecked) + "  •  Other: " + std::to_string(sum.unsupported));
    draw_text(32, sy + 138, FontSize::Small, {56, 189, 248, 255},
              controller.writes_blocked() ? "WRITES LOCKED" : "Offline-first safe mode");
}

void SdlRenderer::render_grid_screen(const AppController& controller) {
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kCard{25, 33, 48, 255};
    const Color kCardFocus{34, 48, 74, 255};
    const Color kAccent{76, 194, 255, 255};
    const Color kErr{207, 46, 46, 255};

    // Main header row
    int hx = kMainX + 28;
    int hy = 22;
    std::string heading = (controller.active_screen() == Screen::Updates)
        ? "Available Updates"
        : ("Installed Homebrew (" + controller.filter_label() + ")");
    draw_text(hx, hy, FontSize::Title, kText, heading);

    // Filter pill on Installed tab
    if (controller.active_screen() == Screen::Installed) {
        draw_rounded_rect(kLogicalW - 210, hy + 2, 182, 30, 15, {34, 48, 74, 255});
        draw_rounded_outline(kLogicalW - 210, hy + 2, 182, 30, 15, 1, {76, 194, 255, 120});
        draw_text_centered(kLogicalW - 210, hy + 2, 182, 30, FontSize::Small, kAccent,
                           "Y: " + controller.filter_label());
    }

    int top_y = 66;
    if (controller.writes_blocked()) {
        draw_rounded_rect(hx, top_y, kMainW - 56, 36, 10, kErr);
        std::string rec_msg = !controller.recovery_report().summary.empty()
            ? ("WRITES BLOCKED: " + controller.recovery_report().summary)
            : "WRITES BLOCKED: Manual recovery required (inspect config/nshb-updater/recovery_required.json & docs/RECOVERY.md)";
        draw_text(hx + 14, top_y + 9, FontSize::Small, kText, rec_msg, kMainW - 84);
        top_y += 46;
    } else if (!controller.status_banner().empty()) {
        draw_rounded_rect(hx, top_y, kMainW - 56, 34, 10, {22, 30, 44, 255});
        draw_rounded_outline(hx, top_y, kMainW - 56, 34, 10, 1, {255, 255, 255, 20});
        draw_text(hx + 14, top_y + 8, FontSize::Small, {203, 213, 225, 255},
                  controller.status_banner(), kMainW - 84);
        top_y += 44;
    }

    auto vis = controller.visible_apps();
    if (vis.empty()) {
        draw_rounded_rect(hx, top_y + 24, kMainW - 56, 120, 16, kCard);
        draw_text_centered(hx, top_y + 24, kMainW - 56, 120, FontSize::Medium, kMuted,
                           controller.active_screen() == Screen::Updates
                               ? "No updates found yet. Press X to check GitHub for recognized catalog apps."
                               : "No apps match the current filter. Press Y to switch filters.");
        return;
    }

    // 3-Column Icon Card Grid (3 visible rows = 9 cards per screen)
    const int cols = AppController::kGridColumns;
    const int visible_rows = 3;
    const int gap_x = 16;
    const int gap_y = 14;
    const int grid_w = kMainW - 56;
    const int card_w = (grid_w - gap_x * (cols - 1)) / cols;
    const int avail_h = kMainH - top_y - 16;
    const int card_h = (avail_h - gap_y * (visible_rows - 1)) / visible_rows;

    const int total = static_cast<int>(vis.size());
    const int total_rows = (total + cols - 1) / cols;
    const int sel = controller.selected_index();
    const int sel_row = sel / cols;

    int first_row = std::max(0, sel_row - 1);
    if (first_row + visible_rows > total_rows) {
        first_row = std::max(0, total_rows - visible_rows);
    }

    for (int r = 0; r < visible_rows; ++r) {
        int row_idx = first_row + r;
        if (row_idx >= total_rows) break;

        for (int c = 0; c < cols; ++c) {
            int idx = row_idx * cols + c;
            if (idx >= total) break;

            const auto& app = *vis[idx];
            bool focused = (idx == sel);

            int cx = hx + c * (card_w + gap_x);
            int cy = top_y + r * (card_h + gap_y);

            if (focused) {
                // Soft outer focus glow + focused card fill
                draw_rounded_rect(cx - 3, cy - 3, card_w + 6, card_h + 6, 18, {76, 194, 255, 65});
                draw_rounded_rect(cx, cy, card_w, card_h, 15, kCardFocus);
                draw_rounded_outline(cx, cy, card_w, card_h, 15, 2, kAccent);
            } else {
                draw_rounded_rect(cx, cy, card_w, card_h, 15, kCard);
                draw_rounded_outline(cx, cy, card_w, card_h, 15, 1, {255, 255, 255, 18});
            }

            // Icon (64x64)
            draw_app_icon(controller, app.installed, cx + 14, cy + 14, 64);

            // Title + Author
            int tx = cx + 90;
            int tw = card_w - 104;
            std::string title = app_display_name(app);
            if (app.installed.duplicate_count > 1) {
                title += " [x" + std::to_string(app.installed.duplicate_count) + "]";
            }
            draw_text(tx, cy + 16, FontSize::Medium, kText, title, tw);

            std::string author = app.installed.metadata.author.empty()
                ? "Unknown author"
                : app.installed.metadata.author;
            if (app.catalog_entry && app.catalog_entry->support_status == core::SupportStatus::PilotCandidate) {
                author += " • Experimental pilot";
            }
            draw_text(tx, cy + 42, FontSize::Small, kMuted, author, tw);

            // Relative path (subtle)
            draw_text(tx, cy + 62, FontSize::Small, {100, 116, 139, 255},
                      app.installed.relative_path, tw);

            // Bottom version + status pill row
            int by = cy + card_h - 42;
            std::string cur_v = app.installed.metadata.display_version.empty()
                ? "Unknown ver"
                : app.installed.metadata.display_version;
            if (app.eligibility == core::EligibilityStatus::ReadyToInstall &&
                app.release && !app.release->tag_name.empty()) {
                draw_text(cx + 14, by + 6, FontSize::Small, {52, 211, 153, 255},
                          cur_v + " -> " + app.release->tag_name, card_w - 122);
            } else {
                draw_text(cx + 14, by + 6, FontSize::Small, {203, 213, 225, 255},
                          cur_v, card_w - 122);
            }

            std::string badge = short_status_label(app.eligibility);
            int bw = 96;
            draw_rounded_rect(cx + card_w - bw - 14, by, bw, 28, 8, status_color(app.eligibility));
            draw_text_centered(cx + card_w - bw - 14, by, bw, 28, FontSize::Small, kText, badge);
        }
    }

    // Subtle scroll indicator if more than 3 rows exist
    if (total_rows > visible_rows) {
        int sb_x = kLogicalW - 14;
        int sb_h = avail_h;
        draw_rounded_rect(sb_x, top_y, 5, sb_h, 2, {255, 255, 255, 20});
        int thumb_h = std::max(36, (sb_h * visible_rows) / total_rows);
        int thumb_y = top_y + ((sb_h - thumb_h) * first_row) / std::max(1, total_rows - visible_rows);
        draw_rounded_rect(sb_x, thumb_y, 5, thumb_h, 2, kAccent);
    }
}

void SdlRenderer::render_review_modal(const AppController& controller) {
    // Dimmed overlay over background grid
    draw_rect(0, 0, kLogicalW, kMainH, {8, 12, 18, 200});

    const int mx = 140;
    const int my = 46;
    const int mw = kLogicalW - 280;
    const int mh = kMainH - 92;

    const Color kModalBg{24, 32, 48, 255};
    const Color kBoxBg{17, 23, 36, 255};
    const Color kAccent{76, 194, 255, 255};
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kOk{35, 134, 54, 255};
    const Color kDarkInk{11, 16, 24, 255};

    draw_rounded_rect(mx, my, mw, mh, 18, kModalBg);
    draw_rounded_outline(mx, my, mw, mh, 18, 2, {76, 194, 255, 140});

    const auto& r = controller.review();
    int px = mx + 28;
    int py = my + 24;
    int inner_w = mw - 56;

    if (r.is_restore && r.backup) {
        draw_text(px, py, FontSize::Small, kAccent, "OFFLINE RESTORE CONFIRMATION");
        draw_text(px, py + 22, FontSize::Title, kText, r.backup->display_name + " (" + r.backup->variant + ")");
        draw_text(px, py + 56, FontSize::Small, kMuted, r.backup->original_target_path, inner_w);

        int by = py + 96;
        draw_rounded_rect(px, by, inner_w, 124, 12, kBoxBg);
        draw_text(px + 16, by + 16, FontSize::Medium, kText, "Restore Version: " + r.backup->version);
        draw_text(px + 16, by + 48, FontSize::Small, {52, 211, 153, 255},
                  "Verified SHA-256: " + r.backup->sha256.substr(0, 40) + "...");
        draw_text(px + 16, by + 78, FontSize::Small, kMuted,
                  "Backup File: " + r.backup->backup_file_path, inner_w - 32);

        draw_rounded_rect(px, by + 144, inner_w, 64, 12, {217, 119, 6, 35});
        draw_rounded_outline(px, by + 144, inner_w, 64, 12, 1, {251, 191, 36, 90});
        draw_wrapped_text(px + 16, by + 156, inner_w - 32, 2, 22, FontSize::Small, {253, 230, 138, 255},
                          "Note: Rollback restores the .nro executable only. Settings or files changed by a newer version after launch may persist.");
    } else if (r.app) {
        const auto& a = *r.app;
        draw_app_icon(controller, a.installed, px, py, 76);

        bool is_pilot = a.catalog_entry && a.catalog_entry->support_status == core::SupportStatus::PilotCandidate;
        draw_text(px + 92, py, FontSize::Small, is_pilot ? Color{251, 191, 36, 255} : kAccent,
                  is_pilot ? "EXPERIMENTAL PILOT UPDATE REVIEW (UNVERIFIED ON HARDWARE)" : "SINGLE-FILE UPDATE REVIEW");
        draw_text(px + 92, py + 20, FontSize::Title, kText, app_display_name(a), inner_w - 240);
        draw_text(px + 92, py + 54, FontSize::Small, kMuted, a.installed.original_path, inner_w - 110);

        draw_rounded_rect(mx + mw - 178, py + 6, 150, 32, 16, status_color(a.eligibility));
        draw_text_centered(mx + mw - 178, py + 6, 150, 32, FontSize::Small, kText, core::to_string(a.eligibility));

        // 3 Metric Cards
        int gy = py + 94;
        int col_w = (inner_w - 24) / 3;
        draw_rounded_rect(px, gy, col_w, 72, 12, kBoxBg);
        draw_text(px + 14, gy + 12, FontSize::Small, kMuted, "Version Change");
        std::string lv = a.installed.metadata.display_version.empty() ? "Unknown" : a.installed.metadata.display_version;
        std::string rv = (a.release && !a.release->tag_name.empty()) ? a.release->tag_name : "Unchecked";
        draw_text(px + 14, gy + 36, FontSize::Medium, kText, lv + " -> " + rv, col_w - 24);

        draw_rounded_rect(px + col_w + 12, gy, col_w, 72, 12, kBoxBg);
        draw_text(px + col_w + 26, gy + 12, FontSize::Small, kMuted, "Selected Asset & Size");
        std::string asset_info = a.matched_asset
            ? (a.matched_asset->name + " (" + format_bytes_ui(a.matched_asset->size) + ")")
            : (a.catalog_entry ? a.catalog_entry->asset_rule.exact_name : "None");
        draw_text(px + col_w + 26, gy + 36, FontSize::Small, kText, asset_info, col_w - 24);

        draw_rounded_rect(px + 2 * (col_w + 12), gy, col_w, 72, 12, kBoxBg);
        draw_text(px + 2 * (col_w + 12) + 14, gy + 12, FontSize::Small, kMuted, "SD Free Space Check");
        if (r.preflight.ok) {
            draw_text(px + 2 * (col_w + 12) + 14, gy + 36, FontSize::Small, {52, 211, 153, 255},
                      format_bytes_ui(r.preflight.available_free_bytes) + " free / " +
                          format_bytes_ui(r.preflight.required_free_bytes) + " req",
                      col_w - 24);
        } else {
            draw_text(px + 2 * (col_w + 12) + 14, gy + 36, FontSize::Small, {251, 191, 36, 255},
                      "Blocked (see details)", col_w - 24);
        }

        // 2 Detail Boxes (Verification/Source + Release Notes)
        int dy = gy + 86;
        int half_w = (inner_w - 14) / 2;
        int box_h = 200;

        draw_rounded_rect(px, dy, half_w, box_h, 12, kBoxBg);
        draw_text(px + 14, dy + 12, FontSize::Small, kMuted, "Verification & Source");
        int vy = dy + 38;
        if (a.catalog_entry) {
            draw_text(px + 14, vy, FontSize::Small, kText,
                      "Repo: " + a.catalog_entry->owner + "/" + a.catalog_entry->repo, half_w - 28);
            vy += 24;
            draw_text(px + 14, vy, FontSize::Small, kMuted,
                      "Build/Variant: " + a.catalog_entry->app_id + " (" + a.catalog_entry->variant + ")", half_w - 28);
            vy += 24;
        }
        if (!a.expected_sha256.empty()) {
            draw_text(px + 14, vy, FontSize::Small, {52, 211, 153, 255},
                      "SHA-256 (" + a.digest_source + "): " + a.expected_sha256.substr(0, 18) + "...", half_w - 28);
            vy += 24;
        }
        draw_wrapped_text(px + 14, vy + 4, half_w - 28, 3, 22, FontSize::Small,
                          r.preflight.ok ? Color{203, 213, 225, 255} : Color{251, 191, 36, 255},
                          r.preflight.ok
                              ? "Independent verified backup is saved before replacement. Live app stays untouched on cancel or error."
                              : r.preflight.error);

        draw_rounded_rect(px + half_w + 14, dy, half_w, box_h, 12, kBoxBg);
        std::string label = "Release Notes";
        if (r.notes.size() > ReviewContext::visible_lines) {
            label += "   [Up/Down] " + std::to_string(r.notes_scroll_line + 1) +
                     " / " + std::to_string(r.notes.size());
        }
        draw_text(px + half_w + 28, dy + 12, FontSize::Small, kMuted, label);
        for (int row = 0; row < ReviewContext::visible_lines; ++row) {
            const size_t i = r.notes_scroll_line + row;
            if (i >= r.notes.size()) break;
            draw_text(px + half_w + 28, dy + 38 + row * 22, FontSize::Small,
                      {226, 232, 240, 255}, r.notes[i], half_w - 28);
        }
    }

    // Bottom Cancel (DEFAULT) and Confirm Buttons
    int by = my + mh - 70;
    draw_text(px, by + 16, FontSize::Small, kMuted,
              "Defaults to Cancel. Press [Right] then [A] to confirm.");

    int cancel_x = mx + mw - 468;
    int confirm_x = mx + mw - 236;

    draw_rounded_rect(cancel_x, by, 214, 48, 12, !r.confirm_focused ? kAccent : Color{36, 47, 69, 255});
    if (!r.confirm_focused) draw_rounded_outline(cancel_x - 2, by - 2, 218, 52, 14, 2, kText);
    draw_text_centered(cancel_x, by, 214, 48, FontSize::Medium,
                       !r.confirm_focused ? kDarkInk : kText, "Cancel (Default)");

    Color conf_col = r.preflight.ok
        ? (r.confirm_focused ? kOk : Color{25, 76, 44, 255})
        : Color{55, 65, 81, 255};
    draw_rounded_rect(confirm_x, by, 208, 48, 12, conf_col);
    if (r.confirm_focused && r.preflight.ok) {
        draw_rounded_outline(confirm_x - 2, by - 2, 212, 52, 14, 2, kText);
    }
    draw_text_centered(confirm_x, by, 208, 48, FontSize::Medium,
                       r.preflight.ok ? kText : kMuted,
                       r.preflight.ok ? (r.is_restore ? "Confirm Restore" : "Confirm Update") : "Install Blocked");
}

void SdlRenderer::render_progress_screen(const AppController& controller) {
    const auto& p = controller.progress();
    const Color kPanel{24, 32, 48, 255};
    const Color kCard{18, 24, 38, 255};
    const Color kActive{31, 44, 66, 255};
    const Color kAccent{76, 194, 255, 255};
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kOk{35, 134, 54, 255};
    const Color kWarn{217, 119, 6, 255};
    const Color kErr{207, 46, 46, 255};

    int px = kMainX + 36;
    int py = 32;
    int pw = kMainW - 72;
    int ph = kMainH - 64;

    draw_rounded_rect(px, py, pw, ph, 18, kPanel);
    draw_rounded_outline(px, py, pw, ph, 18, 1, {255, 255, 255, 24});

    draw_text(px + 28, py + 24, FontSize::Title, kText, p.title, pw - 320);
    draw_text(px + 28, py + 58, FontSize::Small, kMuted, p.target_path, pw - 320);

    // Live safety pill
    bool locked = p.active && !p.cancel_allowed;
    Color pill_bg = locked ? Color{217, 119, 6, 45} : Color{35, 134, 54, 45};
    Color pill_fg = locked ? Color{253, 230, 138, 255} : Color{110, 231, 183, 255};
    std::string pill_txt = p.finished
        ? (p.succeeded ? "Completed Safely" : "Finished with Notice")
        : (locked ? "LOCKED: Do not power off" : "Live app untouched • B to Cancel");
    draw_rounded_rect(px + pw - 294, py + 26, 266, 36, 10, pill_bg);
    draw_rounded_outline(px + pw - 294, py + 26, 266, 36, 10, 1, pill_fg);
    draw_text_centered(px + pw - 294, py + 26, 266, 36, FontSize::Small, pill_fg, pill_txt);

    int sy = py + 106;
    for (const auto& st : p.stages) {
        bool active = (st.state == core::StageState::Active);
        Color badge_col = {51, 65, 85, 255};
        std::string badge_txt = "WAIT";
        if (active) { badge_col = {2, 132, 199, 255}; badge_txt = "ACTIVE"; }
        else if (st.state == core::StageState::Completed) { badge_col = kOk; badge_txt = "DONE"; }
        else if (st.state == core::StageState::Failed) { badge_col = kErr; badge_txt = "FAIL"; }
        else if (st.state == core::StageState::Canceled) { badge_col = kWarn; badge_txt = "CANC"; }

        draw_rounded_rect(px + 28, sy, pw - 56, 70, 12, active ? kActive : kCard);
        if (active) draw_rounded_outline(px + 28, sy, pw - 56, 70, 12, 2, kAccent);

        draw_rounded_rect(px + 44, sy + 19, 88, 32, 8, badge_col);
        draw_text_centered(px + 44, sy + 19, 88, 32, FontSize::Small, kText, badge_txt);

        draw_text(px + 150, sy + 12, FontSize::Medium, kText, st.label);
        draw_text(px + 150, sy + 38, FontSize::Small, kMuted, st.detail, pw - 440);

        if (st.bytes_total > 0) {
            int bar_w = 210;
            int bar_x = px + pw - bar_w - 48;
            int fill_w = static_cast<int>((std::min(st.bytes_done, st.bytes_total) * static_cast<uint64_t>(bar_w)) / st.bytes_total);
            draw_rounded_rect(bar_x, sy + 24, bar_w, 10, 5, {15, 23, 42, 255});
            draw_rounded_rect(bar_x, sy + 24, fill_w, 10, 5, kAccent);
            draw_text(bar_x, sy + 40, FontSize::Small, kMuted,
                      format_bytes_ui(st.bytes_done) + " / " + format_bytes_ui(st.bytes_total), bar_w);
        }
        sy += 82;
    }

    if (p.finished) {
        draw_text(px + 28, py + ph - 48, FontSize::Medium, p.succeeded ? Color{52, 211, 153, 255} : kWarn,
                  "Outcome: " + p.final_message, pw - 56);
    }
}

void SdlRenderer::render_history_screen(const AppController& controller) {
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kCard{25, 33, 48, 255};
    const Color kFocus{34, 48, 74, 255};
    const Color kAccent{76, 194, 255, 255};
    const Color kOk{35, 134, 54, 255};
    const Color kErr{207, 46, 46, 255};

    int hx = kMainX + 28;
    draw_text(hx, 22, FontSize::Title, kText, "History & Offline Rollback");

    int col_gap = 18;
    int left_w = 560;
    int right_w = kMainW - 56 - left_w - col_gap;
    int top_y = 74;

    // Left column: Verified Backups
    draw_text(hx, top_y, FontSize::Small, controller.history_focus_backups() ? kAccent : kMuted,
              "VERIFIED OFFLINE BACKUPS (A TO PREVIEW RESTORE)");
    const auto& bks = controller.backups();
    int by = top_y + 28;
    if (bks.empty()) {
        draw_rounded_rect(hx, by, left_w, 96, 14, kCard);
        draw_text_centered(hx, by, left_w, 96, FontSize::Small, kMuted,
                           "No verified backups yet. Backups are created automatically before every update.");
    } else {
        const size_t bks_start = controller.history_focus_backups() ? controller.first_visible_row(5) : 0;
        for (size_t i = bks_start; i < bks.size() && i < bks_start + 5; ++i) {
            bool foc = controller.history_focus_backups() &&
                       static_cast<int>(i) == controller.history_selected_index();
            draw_rounded_rect(hx, by, left_w, 84, 14, foc ? kFocus : kCard);
            if (foc) draw_rounded_outline(hx, by, left_w, 84, 14, 2, kAccent);
            draw_text(hx + 16, by + 12, FontSize::Medium, kText,
                      bks[i].display_name + "  v" + bks[i].version, left_w - 140);
            draw_text(hx + 16, by + 38, FontSize::Small, kMuted,
                      bks[i].original_target_path, left_w - 140);
            draw_text(hx + 16, by + 58, FontSize::Small, {100, 116, 139, 255},
                      "SHA-256: " + bks[i].sha256.substr(0, 20) + "...");
            draw_rounded_rect(hx + left_w - 114, by + 26, 98, 30, 8, bks[i].verified ? kOk : kErr);
            draw_text_centered(hx + left_w - 114, by + 26, 98, 30, FontSize::Small, kText,
                               bks[i].verified ? "VERIFIED" : "INVALID");
            by += 94;
        }
    }

    // Executable-only rollback callout at bottom of left column
    draw_rounded_rect(hx, kMainH - 76, left_w, 56, 12, {217, 119, 6, 32});
    draw_rounded_outline(hx, kMainH - 76, left_w, 56, 12, 1, {251, 191, 36, 90});
    draw_wrapped_text(hx + 14, kMainH - 66, left_w - 28, 2, 19, FontSize::Small, {253, 230, 138, 255},
                      "Rollback restores the .nro executable only. App settings modified after launch may persist.");

    // Right column: Recent Transactions
    int rx = hx + left_w + col_gap;
    draw_text(rx, top_y, FontSize::Small, !controller.history_focus_backups() ? kAccent : kMuted,
              "RECENT TRANSACTIONS (Y / LEFT / RIGHT TO SWITCH)");
    int ry = top_y + 28;
    const auto& hist = controller.history();
    if (hist.empty()) {
        draw_rounded_rect(rx, ry, right_w, 96, 14, kCard);
        draw_text_centered(rx, ry, right_w, 96, FontSize::Small, kMuted, "No transactions recorded yet.");
    } else {
        const size_t hist_start = !controller.history_focus_backups() ? controller.first_visible_row(6) : 0;
        for (size_t i = hist_start; i < hist.size() && i < hist_start + 6; ++i) {
            const auto& h = hist[hist.size() - 1 - i];
            bool foc = !controller.history_focus_backups() &&
                       static_cast<int>(i) == controller.history_selected_index();
            draw_rounded_rect(rx, ry, right_w, 76, 12, foc ? kFocus : kCard);
            if (foc) draw_rounded_outline(rx, ry, right_w, 76, 12, 2, kAccent);
            bool ok = (h.outcome.find("success") != std::string::npos || h.outcome.find("recovered") != std::string::npos);
            draw_text(rx + 14, ry + 10, FontSize::Small, ok ? Color{52, 211, 153, 255} : Color{251, 191, 36, 255},
                      core::to_string(h.kind) + " • " + h.outcome, right_w - 28);
            draw_text(rx + 14, ry + 32, FontSize::Small, kText,
                      h.app_id + " (" + h.old_version + " -> " + h.new_version + ")", right_w - 28);
            if (!h.error_detail.empty()) {
                draw_text(rx + 14, ry + 52, FontSize::Small, kMuted, h.error_detail, right_w - 28);
            }
            ry += 84;
        }
    }
}

void SdlRenderer::render_settings_screen(const AppController& controller) {
    const Color kText{240, 246, 252, 255};
    const Color kMuted{148, 163, 184, 255};
    const Color kCard{25, 33, 48, 255};
    const Color kFocus{34, 48, 74, 255};
    const Color kAccent{76, 194, 255, 255};

    int hx = kMainX + 28;
    int rw = kMainW - 56;
    draw_text(hx, 22, FontSize::Title, kText, "Settings & Overrides");

    auto rows = controller.settings_rows();
    if (!controller.status_banner().empty()) {
        draw_text(hx + 350, 30, FontSize::Small, kText, controller.status_banner(), rw - 350);
    }
    int y = 78;
    const size_t rows_start = controller.first_visible_row(6);
    for (size_t i = rows_start; i < rows.size() && i < rows_start + 6; ++i) {
        bool foc = (static_cast<int>(i) == controller.settings_selected_index());
        draw_rounded_rect(hx, y, rw, 74, 14, foc ? kFocus : kCard);
        if (foc) draw_rounded_outline(hx, y, rw, 74, 14, 2, kAccent);
        draw_text(hx + 20, y + 14, FontSize::Medium, kText, rows[i].label, rw - 280);
        draw_text(hx + 20, y + 42, FontSize::Small, kMuted, rows[i].action_hint, rw - 280);
        draw_text(hx + rw - 240, y + 24, FontSize::Medium, kAccent, rows[i].value, 220);
        y += 86;
    }

    draw_rounded_rect(hx, kMainH - 74, rw, 54, 12, {17, 23, 36, 255});
    draw_text(hx + 16, kMainH - 56, FontSize::Small, kMuted, controller.privacy_notice(), rw - 32);
}

void SdlRenderer::render_footer(const AppController& controller) {
    const Color kFooterBg{21, 27, 38, 255};
    const Color kText{226, 232, 240, 255};

    draw_rect(0, kMainH, kLogicalW, kFooterH, kFooterBg);
    draw_rect(0, kMainH, kLogicalW, 1, {255, 255, 255, 26});
    draw_text(24, kMainH + 16, FontSize::Small, kText, controller.current_button_legend(), kLogicalW - 48);
}

void SdlRenderer::render(const AppController& controller, bool) {
    if (!renderer_) return;

    SDL_SetRenderDrawColor(renderer_, 18, 22, 31, 255);
    SDL_RenderClear(renderer_);

    render_sidebar(controller);

    switch (controller.active_screen()) {
        case Screen::Installed:
        case Screen::Updates:
            render_grid_screen(controller);
            break;
        case Screen::Review:
            render_grid_screen(controller);
            render_review_modal(controller);
            break;
        case Screen::Progress:
            render_progress_screen(controller);
            break;
        case Screen::History:
            render_history_screen(controller);
            break;
        case Screen::Settings:
            render_settings_screen(controller);
            break;
    }

    render_footer(controller);
    SDL_RenderPresent(renderer_);
}

} // namespace nshb::ui
#endif
