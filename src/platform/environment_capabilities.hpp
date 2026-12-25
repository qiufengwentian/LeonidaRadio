#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::platform {

enum class SupportStatus {
    yes,
    no,
    unknown,
};

enum class GameBuildStatus {
    supported,
    unverified,
    unknown,
};

enum class LayerStatus {
    larp,
    unsupported,
    unknown,
};

enum class FeatureStatus {
    available,
    unavailable,
    unknown,
};

enum class PlaybackStatus {
    unavailable,
    unknown,
    available,
};

struct EnvironmentReport {
    std::string plugin_version;
    std::optional<uint32_t> hook_version;
    SupportStatus hook_supported = SupportStatus::unknown;
    std::optional<std::string> hook_build;
    std::optional<uint32_t> game_stamp;
    std::optional<std::string> game_build;
    GameBuildStatus game_build_status = GameBuildStatus::unknown;
    std::optional<std::string> layer;
    LayerStatus layer_status = LayerStatus::unknown;
};

struct HostFeatureReport {
    std::string feature;
    FeatureStatus status = FeatureStatus::unknown;
    std::string reason;
    std::string scope;
    std::optional<int> raw_value;
};

struct PlaybackChannelReport {
    std::string channel;
    PlaybackStatus playback = PlaybackStatus::unavailable;
    std::string reason;
    std::vector<std::string> present;
    std::vector<std::string> missing;
    std::string validation;
};

struct CapabilityReport {
    EnvironmentReport environment;
    std::vector<HostFeatureReport> host_features;
    std::vector<PlaybackChannelReport> channels;
};

// Samples stable environment facts and resolves optional exports once. The
// runtime constructs the monitor only after the first scriptWait has returned,
// then polls at a low frequency on later game ticks. poll() queries only
// discovered exports and returns log lines for changed feature or channel
// reports. ViceHook answers 0 while it is still searching and 0 afterwards
// when a feature cannot work on this build. Since the interface does not
// signal which 0 applies, an unconfirmed 0 stays unknown/host_search_pending.
// A later 1 makes the feature available, without retroactively turning other
// pending features into unavailable. Once observed as available, a later 0 or
// -1 is unavailable; a later 1 restores it.
class EnvironmentCapabilityMonitor final {
public:
    EnvironmentCapabilityMonitor(HMODULE vicehook, std::string_view plugin_version);

    const CapabilityReport& report() const noexcept { return report_; }
    std::vector<std::string> poll();

private:
    uint32_t refresh_features();

    int (*feature_query_)(const char*) = nullptr;
    std::array<bool, 6> feature_export_present_{};
    uint32_t ever_available_ = 0;
    CapabilityReport report_;
};

std::vector<std::string> format_capability_log_lines(const CapabilityReport& report);

}  // namespace leonidaradio::platform
