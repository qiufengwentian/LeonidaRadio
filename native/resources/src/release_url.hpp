#pragma once

#include <string_view>

namespace leonidaradio::resources::detail {

[[nodiscard]] inline bool is_allowed_release_url(std::string_view url) {
    if (url.rfind("https://", 0) != 0 &&
        url.rfind("http://127.0.0.1:", 0) != 0) {
        return false;
    }
    for (const char character : url) {
        if (character <= ' ' || character == 0x7f) {
            return false;
        }
    }
    return true;
}

}  // namespace leonidaradio::resources::detail
