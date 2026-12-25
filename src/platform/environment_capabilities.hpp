#pragma once

#include <windows.h>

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

CapabilityReport probe_environment_capabilities(HMODULE vicehook, std::string_view plugin_version);
std::vector<std::string> format_capability_log_lines(const CapabilityReport& report);

}  // namespace leonidaradio::platform
