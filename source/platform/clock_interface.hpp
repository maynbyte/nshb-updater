#pragma once

#include <cstdint>
#include <ctime>

namespace nshb::platform {

class IClock {
public:
    virtual ~IClock() = default;
    virtual int64_t now_epoch_seconds() const = 0;
};

class SystemClock final : public IClock {
public:
    int64_t now_epoch_seconds() const override {
        return static_cast<int64_t>(std::time(nullptr));
    }
};

} // namespace nshb::platform
