#pragma once

#include <cstdint>

namespace leonidaradio::platform {

// The platform monotonic clock boundary used by runtime polling and caches.
uint64_t monotonic_milliseconds() noexcept;

}  // namespace leonidaradio::platform
