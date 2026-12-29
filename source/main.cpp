#include "core/catalog.hpp"
#include "core/state_store.hpp"
#include "platform/clock_interface.hpp"
#include "platform/curl_http.hpp"
#include "platform/posix_fs.hpp"
#include "platform/switch_runtime.hpp"
#include "ui/app_controller.hpp"
#include "ui/console_renderer.hpp"
#include "ui/sdl_renderer.hpp"

#include <cstdio>
#include <memory>
#include <string>

#ifdef __SWITCH__
#include <switch.h>
#endif

int main(int argc, char* argv[]) {
    nshb::platform::SwitchRuntime runtime;
    runtime.initialize(argc, argv);

    nshb::platform::PosixFileSystem fs;
    nshb::platform::SystemClock clock;

#ifdef NSHB_HAS_CURL
    std::unique_ptr<nshb::platform::IHttpClient> http =
        std::make_unique<nshb::platform::CurlHttpClient>(runtime.paths().ca_bundle_path);
#else
    std::unique_ptr<nshb::platform::IHttpClient> http =
        std::make_unique<nshb::platform::OfflineHttpClient>();
#endif

    nshb::core::StateStore store(fs, clock, runtime.paths().data_root);

    auto cat_res = nshb::core::Catalog::load_from_file(fs, runtime.paths().catalog_path);
    nshb::core::Catalog catalog(cat_res.ok ? std::move(cat_res.entries) : std::vector<nshb::core::CatalogEntry>{});

    nshb::ui::AppController controller(
        fs,
        *http,
        clock,
        store,
        std::move(catalog),
        runtime.paths().sd_root,
        runtime.paths().self_executable_path);

    std::unique_ptr<nshb::ui::IRenderer> renderer;
#ifdef NSHB_USE_SDL2
    auto sdl = std::make_unique<nshb::ui::SdlRenderer>();
    if (sdl->initialize(runtime.is_docked())) {
        renderer = std::move(sdl);
    }
#endif
    if (!renderer) {
        auto con = std::make_unique<nshb::ui::ConsoleRenderer>();
        con->initialize(runtime.is_docked());
        renderer = std::move(con);
    }

    controller.initialize();

#ifdef __SWITCH__
    controller.set_cancel_poll([&runtime]() {
        return runtime.poll_button() == nshb::platform::Button::B;
    });
    auto redraw = [&]() {
        renderer->render(controller, runtime.is_docked());
    };
    redraw();
    while (runtime.is_running() && !controller.should_exit()) {
        nshb::platform::Button btn = runtime.poll_button();
        if (btn != nshb::platform::Button::None) {
            controller.handle_button(btn, redraw);
            redraw();
        }
        svcSleepThread(16'000'000ULL);
    }
#else
    // Desktop preview mode: print read-only offline inventory snapshot and exit cleanly.
    std::fputs(nshb::ui::ConsoleRenderer::format_frame(controller).c_str(), stdout);
#endif

    renderer->shutdown();
    runtime.shutdown();
    return 0;
}
