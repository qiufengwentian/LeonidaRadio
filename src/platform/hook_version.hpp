#pragma once

#include <cstdint>
#include <string>

namespace leonidaradio::platform {

inline constexpr uint32_t kMinimumSupportedHookVersion = 0x001F00u;

inline bool is_supported_hook_version(uint32_t version) noexcept {
    return version >= kMinimumSupportedHookVersion;
}

std::string format_hook_version(uint32_t version);

}  // namespace leonidaradio::platform
