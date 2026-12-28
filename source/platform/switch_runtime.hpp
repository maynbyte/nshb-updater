#pragma once

#include "platform/input_interface.hpp"

#include <string>

namespace nshb::platform {

struct RuntimePaths {
    std::string sd_root;
    std::string data_root;
    std::string catalog_path;
    std::string ca_bundle_path;
    std::string self_executable_path;
};

class SwitchRuntime {
public:
    SwitchRuntime() = default;
    ~SwitchRuntime();

    bool initialize(int argc, char* argv[]);
    void shutdown();

    bool is_running() const;
    bool is_docked() const;
    Button poll_button();
    const RuntimePaths& paths() const { return paths_; }

private:
    bool initialized_ = false;
    bool romfs_ok_ = false;
    bool socket_ok_ = false;
    bool pl_ok_ = false;
    RuntimePaths paths_;
};

} // namespace nshb::platform
