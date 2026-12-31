#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/settings/diagnostics_snapshot.hpp"
#include "platform/environment_capabilities.hpp"
#include "runtime/hud_presentation_coordinator.hpp"

#include <cstdint>

namespace leonidaradio::runtime {

struct RuntimeDiagnosticsInputs {
    const platform::CapabilityReport* capabilities = nullptr;
    const hud::HudOverlayDiagnostics* hud = nullptr;
    const QueryDiagnostics* queries = nullptr;
    const settings::ResourceSnapshot* resources = nullptr;
};

// Samples host-scoped process counters and composes read-only settings
// snapshots from already-owned runtime facts. It runs on the game thread at
// the runtime's bounded polling interval.
class RuntimeDiagnosticsSampler final {
public:
    [[nodiscard]] settings::RuntimeDiagnosticsSnapshot sample(
        std::uint64_t now_ms,
        const RuntimeDiagnosticsInputs& inputs) noexcept;

private:
    bool has_process_cpu_baseline_ = false;
    std::uint64_t previous_process_time_100ns_ = 0;
    std::uint64_t previous_wall_ms_ = 0;
};

}  // namespace leonidaradio::runtime
