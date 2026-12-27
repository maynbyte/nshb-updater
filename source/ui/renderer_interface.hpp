#pragma once

#include "ui/app_controller.hpp"

namespace nshb::ui {

class IRenderer {
public:
    virtual ~IRenderer() = default;
    virtual bool initialize(bool docked) = 0;
    virtual void shutdown() = 0;
    virtual void render(const AppController& controller, bool docked) = 0;
};

} // namespace nshb::ui
