#include "platform/monotonic_clock.hpp"

#include <windows.h>

namespace leonidaradio::platform {

uint64_t monotonic_milliseconds() noexcept {
    return static_cast<uint64_t>(GetTickCount64());
}

}  // namespace leonidaradio::platform
