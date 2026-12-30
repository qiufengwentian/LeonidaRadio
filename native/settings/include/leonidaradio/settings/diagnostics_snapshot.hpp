#pragma once

#include "leonidaradio/settings/resource_service_port.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace leonidaradio::settings {

enum class DiagnosticAvailability : std::uint8_t {
    available = 0,
    no_samples = 1,
    unmeasurable = 2,
};

struct DiagnosticValue {
    DiagnosticAvailability availability = DiagnosticAvailability::unmeasurable;
    std::wstring text;
    std::string reason;
};

struct DiagnosticChannelState {
    std::string channel;
    std::wstring label;
    std::string state;
    std::string reason;
};

struct RuntimeDiagnosticsSnapshot {
    std::wstring plugin_version;
    DiagnosticValue game_version;
    DiagnosticValue hook_version;
    DiagnosticValue layer;
    DiagnosticValue process_cpu;
    DiagnosticValue host_private_bytes;
    DiagnosticValue game_thread_extra_ms;
    DiagnosticValue hud_render_time;
    DiagnosticValue gpu_extra_ms;
    DiagnosticValue frame_rate_loss_percent;
    DiagnosticValue query_latency_ms;
    DiagnosticValue query_hit_rate;
    DiagnosticValue font_cache_entries;
    DiagnosticValue font_cache_bytes;
    DiagnosticValue sync_error_ms;
    DiagnosticValue plugin_cpu;
    ResourceSnapshot resources;
    std::vector<DiagnosticChannelState> channels;
};

[[nodiscard]] RuntimeDiagnosticsSnapshot empty_runtime_diagnostics() noexcept;

}  // namespace leonidaradio::settings
