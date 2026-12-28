#pragma once

#include "ui/renderer_interface.hpp"

#ifdef NSHB_USE_SDL2
#include <SDL2/SDL.h>
#include <string>
#include <unordered_map>

#ifdef NSHB_USE_SDL2_TTF
#include <SDL2/SDL_ttf.h>
#endif

#ifdef NSHB_USE_SDL2_IMAGE
#include <SDL2/SDL_image.h>
#endif

namespace nshb::ui {

// Option B Switch UI Renderer: Left Sidebar + 3-Column Icon Card Grid,
// Horizon OS shared TrueType font (SDL2_ttf), lazy embedded NRO JPEG icons (SDL2_image),
// rounded cards, Review modal (Cancel default), 5-stage Progress stepper, History, and Settings.
class SdlRenderer final : public IRenderer {
public:
    bool initialize(bool docked) override;
    void shutdown() override;
    void render(const AppController& controller, bool docked) override;

private:
    enum class FontSize {
        Small,  // 14pt
        Medium, // 17pt
        Large,  // 21pt
        Title,  // 26pt
    };

    struct Color {
        uint8_t r, g, b, a;
    };

    struct CachedText {
        SDL_Texture* texture = nullptr;
        int w = 0;
        int h = 0;
    };

    void draw_rect(int x, int y, int w, int h, Color c);
    void draw_rounded_rect(int x, int y, int w, int h, int radius, Color c);
    void draw_rounded_outline(int x, int y, int w, int h, int radius, int thickness, Color c);

    int measure_text_width(FontSize size, const std::string& text);
    std::string ellipsize(FontSize size, const std::string& text, int max_width_px);
    void draw_text(int x, int y, FontSize size, Color c, const std::string& text, int max_width_px = 0);
    void draw_text_centered(int x, int y, int w, int h, FontSize size, Color c, const std::string& text);
    void draw_wrapped_text(int x, int y, int max_w, int max_lines, int line_h, FontSize size, Color c, const std::string& text);

    SDL_Texture* get_or_load_nro_icon(const AppController& controller, const core::InstalledEntry& entry);
    void draw_app_icon(const AppController& controller, const core::InstalledEntry& entry, int x, int y, int sz);

    void render_sidebar(const AppController& controller);
    void render_grid_screen(const AppController& controller);
    void render_review_modal(const AppController& controller);
    void render_progress_screen(const AppController& controller);
    void render_history_screen(const AppController& controller);
    void render_settings_screen(const AppController& controller);
    void render_footer(const AppController& controller);

    Color status_color(core::EligibilityStatus s) const;
    std::string short_status_label(core::EligibilityStatus s) const;
    Color monogram_color(const std::string& key) const;
    void clear_caches();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 1280;
    int height_ = 720;

#ifdef NSHB_USE_SDL2_TTF
    bool ttf_ready_ = false;
    TTF_Font* font_sm_ = nullptr;
    TTF_Font* font_md_ = nullptr;
    TTF_Font* font_lg_ = nullptr;
    TTF_Font* font_xl_ = nullptr;
    TTF_Font* pick_font(FontSize size) const;
#endif

#ifdef NSHB_USE_SDL2_IMAGE
    bool img_ready_ = false;
#endif

    std::unordered_map<std::string, CachedText> text_cache_;
    std::unordered_map<std::string, SDL_Texture*> icon_cache_;
};

} // namespace nshb::ui
#endif
