#include "platform/switch_runtime.hpp"

#include "core/path_utils.hpp"

#include <cstdlib>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace nshb::platform {

namespace {
#ifdef __SWITCH__
PadState g_pad;
#endif
} // namespace

SwitchRuntime::~SwitchRuntime() {
    shutdown();
}

bool SwitchRuntime::initialize(int argc, char* argv[]) {
    if (initialized_) return true;

#ifdef __SWITCH__
    Result rc = romfsInit();
    romfs_ok_ = R_SUCCEEDED(rc);

    rc = socketInitializeDefault();
    socket_ok_ = R_SUCCEEDED(rc);

    rc = plInitialize(PlServiceType_User);
    pl_ok_ = R_SUCCEEDED(rc);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    paths_.sd_root = "sdmc:/";
    paths_.data_root = "sdmc:/config/nshb-updater";
    paths_.catalog_path = romfs_ok_ ? "romfs:/catalog.json" : "sdmc:/config/nshb-updater/catalog.json";
    paths_.ca_bundle_path = romfs_ok_ ? "romfs:/cacert.pem" : "";
    if (argc > 0 && argv && argv[0]) {
        paths_.self_executable_path = core::normalize_slashes(argv[0]);
    } else {
        paths_.self_executable_path = "sdmc:/switch/NSHB-Updater/NSHB-Updater.nro";
    }
#else
    const char* env_sd = std::getenv("NSHB_SD_ROOT");
    paths_.sd_root = (env_sd && env_sd[0] != '\0') ? env_sd : "./sdmc";
    paths_.data_root = core::path_join(paths_.sd_root, "config/nshb-updater");
    const char* env_cat = std::getenv("NSHB_CATALOG_PATH");
    paths_.catalog_path = (env_cat && env_cat[0] != '\0') ? env_cat : "romfs/catalog.json";
    paths_.ca_bundle_path = "";
    if (argc > 0 && argv && argv[0]) {
        paths_.self_executable_path = core::normalize_slashes(argv[0]);
    }
#endif

    initialized_ = true;
    return true;
}

void SwitchRuntime::shutdown() {
    if (!initialized_) return;
#ifdef __SWITCH__
    if (pl_ok_) {
        plExit();
        pl_ok_ = false;
    }
    if (socket_ok_) {
        socketExit();
        socket_ok_ = false;
    }
    if (romfs_ok_) {
        romfsExit();
        romfs_ok_ = false;
    }
#endif
    initialized_ = false;
}

bool SwitchRuntime::is_running() const {
#ifdef __SWITCH__
    return appletMainLoop();
#else
    return initialized_;
#endif
}

bool SwitchRuntime::is_docked() const {
#ifdef __SWITCH__
    return appletGetOperationMode() == AppletOperationMode_Console;
#else
    return false;
#endif
}

Button SwitchRuntime::poll_button() {
#ifdef __SWITCH__
    padUpdate(&g_pad);
    u64 kDown = padGetButtonsDown(&g_pad);
    if (kDown & HidNpadButton_Plus) return Button::Plus;
    if (kDown & HidNpadButton_A) return Button::A;
    if (kDown & HidNpadButton_B) return Button::B;
    if (kDown & HidNpadButton_X) return Button::X;
    if (kDown & HidNpadButton_Y) return Button::Y;
    if (kDown & HidNpadButton_L) return Button::L;
    if (kDown & HidNpadButton_R) return Button::R;
    if (kDown & (HidNpadButton_Up | HidNpadButton_StickLUp)) return Button::Up;
    if (kDown & (HidNpadButton_Down | HidNpadButton_StickLDown)) return Button::Down;
    if (kDown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) return Button::Left;
    if (kDown & (HidNpadButton_Right | HidNpadButton_StickLRight)) return Button::Right;
    return Button::None;
#else
    return Button::None;
#endif
}

} // namespace nshb::platform
