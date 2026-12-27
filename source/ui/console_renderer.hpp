#pragma once

#include "ui/renderer_interface.hpp"

#include <string>

namespace nshb::ui {

// Simple libnx console / ANSI text renderer for M1-style console builds and desktop previews.
class ConsoleRenderer final : public IRenderer {
public:
    bool initialize(bool docked) override;
    void shutdown() override;
    void render(const AppController& controller, bool docked) override;

    // Produce a deterministic plain-text frame snapshot (also useful for testing/logging).
    static std::string format_frame(const AppController& controller);

private:
    bool initialized_ = false;
};

} // namespace nshb::ui
