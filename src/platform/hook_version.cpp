#include "platform/hook_version.hpp"

#include <cstdio>

namespace leonidaradio::platform {

std::string format_hook_version(uint32_t version) {
    char text[32];
    const int length = std::snprintf(
        text,
        sizeof(text),
        "%u.%u.%u",
        (version >> 16) & 0xFFu,
        (version >> 8) & 0xFFu,
        version & 0xFFu);
    return length > 0 ? std::string(text, static_cast<size_t>(length)) : std::string("unknown");
}

}  // namespace leonidaradio::platform
