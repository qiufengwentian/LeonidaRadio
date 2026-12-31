#pragma once

#include "leonidaradio/settings/settings.hpp"

#include <array>
#include <string_view>

namespace leonidaradio::settings::detail {

struct DiagnosticsUiText {
    std::wstring_view description;
    std::wstring_view environment_heading;
    std::wstring_view performance_heading;
    std::wstring_view plugin_label;
    std::wstring_view game_label;
    std::wstring_view hook_label;
    std::wstring_view layer_label;
    std::wstring_view process_cpu_label;
    std::wstring_view host_private_memory_label;
    std::wstring_view game_thread_extra_label;
    std::wstring_view hud_render_label;
    std::wstring_view gpu_extra_label;
    std::wstring_view frame_rate_loss_label;
    std::wstring_view query_latency_label;
    std::wstring_view hit_rate_label;
    std::wstring_view font_cache_entries_label;
    std::wstring_view font_cache_bytes_label;
    std::wstring_view sync_error_label;
    std::wstring_view plugin_cpu_label;
    std::wstring_view resources_heading;
    std::wstring_view channels_heading;
    std::wstring_view available;
    std::wstring_view no_samples;
    std::wstring_view unmeasurable;
    std::wstring_view unavailable;
    std::wstring_view unknown;
    std::wstring_view failed;
    std::wstring_view plugin_unavailable;
    std::array<std::wstring_view, 4> channel_names;
    std::array<std::wstring_view, 23> reasons;
};

[[nodiscard]] DiagnosticsUiText diagnostics_ui_text(UiLanguage language) noexcept;

[[nodiscard]] std::size_t diagnostic_reason_index(std::string_view key) noexcept;

}  // namespace leonidaradio::settings::detail
