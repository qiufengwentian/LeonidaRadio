#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace leonidaradio::runtime {

struct CoordinatorDiagnostics {
    bool running = false;
    bool stop_requested = false;
    bool exited = false;
    bool settings_active = false;
    bool resource_unavailable_reported = false;
    std::uint64_t publish_count = 0;
    std::uint64_t rejected_count = 0;
    std::uint64_t settings_applied_count = 0;
    std::uint64_t timeline_applied_count = 0;
    std::wstring font_path;
    int spacing_percent = -40;
    std::string last_error;
};

class HudPresentationCoordinator final {
public:
    using LogSink = void (*)(void* context, const char* line) noexcept;

    HudPresentationCoordinator() noexcept;
    ~HudPresentationCoordinator() noexcept;
    HudPresentationCoordinator(const HudPresentationCoordinator&) = delete;
    HudPresentationCoordinator& operator=(const HudPresentationCoordinator&) = delete;
    HudPresentationCoordinator(HudPresentationCoordinator&&) = delete;
    HudPresentationCoordinator& operator=(HudPresentationCoordinator&&) = delete;

    [[nodiscard]] bool start(
        HMODULE module,
        std::shared_ptr<hud::HudOverlay> overlay,
        LogSink log_sink = nullptr,
        void* log_context = nullptr) noexcept;

    [[nodiscard]] timeline::TimelineScenePort timeline_port() noexcept;
    // Binds a real SettingsController to this coordinator's shared HUD session.
    [[nodiscard]] settings::HudApplyPort settings_port() noexcept;
    [[nodiscard]] CoordinatorDiagnostics diagnostics() const noexcept;
    [[nodiscard]] hud::HudScene current_scene() const noexcept;

    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace leonidaradio::runtime
