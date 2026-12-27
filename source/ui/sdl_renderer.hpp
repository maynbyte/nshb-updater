#pragma once

#include "ui/renderer_interface.hpp"

#ifdef NSHB_USE_SDL2
#include <SDL2/SDL.h>

namespace nshb::ui {

class SdlRenderer final : public IRenderer {
public:
    bool initialize(bool docked) override;
    void shutdown() override;
    void render(const AppController& controller, bool docked) override;

private:
    struct Color {
        uint8_t r, g, b, a;
    };

    void draw_rect(int x, int y, int w, int h, Color c);
    void draw_outline(int x, int y, int w, int h, int thickness, Color c);
    void draw_text(int x, int y, int scale, Color c, const std::string& text, int max_chars = 120);
    Color status_color(core::EligibilityStatus s) const;

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 1280;
    int height_ = 720;
};

} // namespace nshb::ui
#endif
