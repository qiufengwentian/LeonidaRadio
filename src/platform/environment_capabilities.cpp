#include "platform/environment_capabilities.hpp"
#include "platform/hook_version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace leonidaradio::platform {

namespace {

constexpr uint32_t kSupportedGameStamp = 1794606036u;
constexpr std::string_view kSupportedGameBuild = "Xbox Series 1.0.2.1";
constexpr size_t kInitialTextCapacity = 256;
constexpr size_t kMaximumHostTextBytes = 2048;

using HookVersionFn = uint32_t (*)();
using GameVersionFn = uint32_t (*)();
using TextFn = int (*)(char*, int);
using HookFeatureFn = int (*)(const char*);

struct FeatureSpec {
    const char* name;
    const char* scope;
    uint32_t mask;
};

constexpr uint32_t bit(uint32_t index) {
    return uint32_t{1} << index;
}

constexpr std::array<FeatureSpec, 6> kFeatureSpecs{{
    {"radioStationNow", "station_selection_only", bit(0)},
    {"gameState", "state_gate_candidate_pending_validation", bit(1)},
    {"worldToScreen", "screen_projection_candidate_width_candidates", bit(2)},
    {"raycast", "occlusion_query_candidate_width_candidates", bit(3)},
    {"worldGetNear", "nearby_entities_candidate_width_candidates", bit(4)},
    {"phoneCall", "phone_call_only_pending_validation", bit(5)},
}};

template <typename Function>
Function resolve_export(HMODULE vicehook, const char* name) {
    if (vicehook == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<Function>(GetProcAddress(vicehook, name));
}

std::optional<std::string> read_host_text(TextFn function) {
    if (function == nullptr) {
        return std::nullopt;
    }
    std::array<char, kInitialTextCapacity> first{};
    int length = function(first.data(), static_cast<int>(first.size()));
    if (length < 0) {
        return std::nullopt;
    }
    if (static_cast<size_t>(length) >= first.size() &&
        static_cast<size_t>(length) < kMaximumHostTextBytes) {
        std::vector<char> complete(static_cast<size_t>(length) + 1, '\0');
        length = function(complete.data(), static_cast<int>(complete.size()));
        if (length < 0) {
            return std::nullopt;
        }
        const size_t copied = std::min(static_cast<size_t>(length), complete.size() - 1);
        return std::string(complete.data(), copied);
    }
    const size_t copied = std::min(static_cast<size_t>(length), first.size() - 1);
    return std::string(first.data(), copied);
}

LayerStatus classify_layer(const std::optional<std::string>& layer) {
    if (!layer.has_value() || layer->empty()) {
        return LayerStatus::unknown;
    }
    size_t offset = 0;
    while (offset < layer->size() &&
           std::isspace(static_cast<unsigned char>((*layer)[offset])) != 0) {
        ++offset;
    }
    const size_t start = offset;
    while (offset < layer->size() &&
           std::isspace(static_cast<unsigned char>((*layer)[offset])) == 0) {
        ++offset;
    }
    std::string token = layer->substr(start, offset - start);
    std::transform(token.begin(), token.end(), token.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    if (token == "larp") {
        return LayerStatus::larp;
    }
    return token.empty() ? LayerStatus::unknown : LayerStatus::unsupported;
}

GameBuildStatus classify_game_build(
    const std::optional<std::string>& name,
    const std::optional<uint32_t>& stamp) {
    if (!name.has_value() || name->empty()) {
        return GameBuildStatus::unknown;
    }
    if (*name == kSupportedGameBuild && stamp.has_value() && *stamp == kSupportedGameStamp) {
        return GameBuildStatus::supported;
    }
    return GameBuildStatus::unverified;
}

const char* support_token(SupportStatus status) {
    switch (status) {
        case SupportStatus::yes:
            return "yes";
        case SupportStatus::no:
            return "no";
        case SupportStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

const char* game_build_token(GameBuildStatus status) {
    switch (status) {
        case GameBuildStatus::supported:
            return "supported";
        case GameBuildStatus::unverified:
            return "unverified";
        case GameBuildStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

const char* layer_token(LayerStatus status) {
    switch (status) {
        case LayerStatus::larp:
            return "larp";
        case LayerStatus::unsupported:
            return "unsupported";
        case LayerStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

const char* feature_status_token(FeatureStatus status) {
    switch (status) {
        case FeatureStatus::available:
            return "available";
        case FeatureStatus::unavailable:
            return "unavailable";
        case FeatureStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

const char* playback_token(PlaybackStatus status) {
    switch (status) {
        case PlaybackStatus::available:
            return "available";
        case PlaybackStatus::unavailable:
            return "unavailable";
        case PlaybackStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

std::string quoted_text(const std::string& value) {
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back('"');
    for (const unsigned char character : value) {
        switch (character) {
            case '"':
                quoted += "\\\"";
                break;
            case '\\':
                quoted += "\\\\";
                break;
            case '\n':
                quoted += "\\n";
                break;
            case '\r':
                quoted += "\\r";
                break;
            case '\t':
                quoted += "\\t";
                break;
            default:
                if (character < 0x20u || character == 0x7Fu) {
                    char escaped[8];
                    const int length = std::snprintf(
                        escaped, sizeof(escaped), "\\x%02X", static_cast<unsigned int>(character));
                    if (length > 0) {
                        quoted.append(escaped, static_cast<size_t>(length));
                    }
                } else {
                    quoted.push_back(static_cast<char>(character));
                }
                break;
        }
    }
    quoted.push_back('"');
    return quoted;
}

std::string optional_text_token(const std::optional<std::string>& value) {
    return value.has_value() ? quoted_text(*value) : std::string("unknown");
}

std::string join_tokens(const std::vector<std::string>& values) {
    if (values.empty()) {
        return "none";
    }
    std::string joined;
    for (size_t index = 0; index < values.size(); ++index) {
        if (index != 0) {
            joined.push_back(',');
        }
        joined += values[index];
    }
    return joined;
}

bool feature_available(const CapabilityReport& report, std::string_view feature) {
    return std::any_of(
        report.host_features.begin(),
        report.host_features.end(),
        [feature](const HostFeatureReport& entry) {
            return entry.feature == feature && entry.status == FeatureStatus::available;
        });
}

std::string channel_reason(const EnvironmentReport& environment) {
    switch (environment.layer_status) {
        case LayerStatus::unsupported:
            return "unsupported_layer";
        case LayerStatus::unknown:
            return "layer_unknown";
        case LayerStatus::larp:
            break;
    }
    if (environment.hook_supported == SupportStatus::no) {
        return "unsupported_vicehook";
    }
    if (environment.hook_supported == SupportStatus::unknown) {
        return "hook_version_unknown";
    }
    if (environment.game_build_status == GameBuildStatus::unknown) {
        return "unknown_build";
    }
    if (environment.game_build_status == GameBuildStatus::unverified) {
        return "unverified_build";
    }
    return "complete_playback_signals_missing";
}

std::string format_host_feature_line(const HostFeatureReport& feature);
std::string format_channel_line(const PlaybackChannelReport& channel);

void analyze_playback_channels(CapabilityReport& report, uint32_t changed_features) {
    const std::string reason = channel_reason(report.environment);
    const char* validation = "pending_in_game";
    if (report.environment.layer_status == LayerStatus::unsupported) {
        validation = "out_of_scope";
    } else if (report.environment.layer_status == LayerStatus::unknown ||
               report.environment.hook_supported == SupportStatus::unknown) {
        validation = "unknown";
    }

    auto update_channel = [&report, &reason, validation, changed_features](
                             size_t index,
                             const char* channel,
                             uint32_t dependencies,
                             std::vector<std::string> present,
                             std::vector<std::string> missing) {
        if (index < report.channels.size() && (changed_features & dependencies) == 0) {
            return;
        }
        PlaybackChannelReport entry;
        entry.channel = channel;
        entry.playback = PlaybackStatus::unavailable;
        entry.reason = reason;
        entry.present = std::move(present);
        entry.missing = std::move(missing);
        entry.validation = validation;
        if (index < report.channels.size()) {
            report.channels[index] = std::move(entry);
        } else {
            report.channels.push_back(std::move(entry));
        }
    };

    std::vector<std::string> car_radio_present;
    if (feature_available(report, "radioStationNow")) {
        car_radio_present.push_back("station_selection");
    }
    update_channel(
        0,
        "car_radio",
        kFeatureSpecs[0].mask,
        std::move(car_radio_present),
        {"audible_playback", "recording_identity", "playback_position"});

    update_channel(
        1,
        "songs",
        0,
        {},
        {"active_song_source", "song_identity", "recording_revision", "playback_position"});

    std::vector<std::string> pedestrian_present;
    if (feature_available(report, "worldToScreen")) {
        pedestrian_present.push_back("screen_projection");
    }
    if (feature_available(report, "raycast")) {
        pedestrian_present.push_back("occlusion_query");
    }
    if (feature_available(report, "worldGetNear")) {
        pedestrian_present.push_back("nearby_entities");
    }
    update_channel(
        2,
        "pedestrians",
        kFeatureSpecs[2].mask | kFeatureSpecs[3].mask | kFeatureSpecs[4].mask,
        std::move(pedestrian_present),
        {"audible_speech_instance", "recording_identity", "playback_position", "speaker_binding"});

    update_channel(
        3,
        "police_radio",
        0,
        {},
        {"police_report_interface", "audible_playback", "recording_identity", "playback_position"});
}

std::string format_host_feature_line(const HostFeatureReport& feature) {
    std::string line = "event=capability kind=host feature=" + feature.feature;
    line += " status=" + std::string(feature_status_token(feature.status));
    line += " reason=" + feature.reason;
    if (feature.reason == "unexpected_feature_result" && feature.raw_value.has_value()) {
        line += " value=" + std::to_string(*feature.raw_value);
    }
    line += " scope=" + feature.scope;
    return line;
}

std::string format_channel_line(const PlaybackChannelReport& channel) {
    std::string line = "event=capability kind=channel channel=" + channel.channel;
    line += " playback=" + std::string(playback_token(channel.playback));
    line += " reason=" + channel.reason;
    line += " present=" + join_tokens(channel.present);
    line += " missing=" + join_tokens(channel.missing);
    line += " validation=" + channel.validation;
    return line;
}

}  // namespace

EnvironmentCapabilityMonitor::EnvironmentCapabilityMonitor(
    HMODULE vicehook, std::string_view plugin_version)
    : feature_query_(resolve_export<HookFeatureFn>(vicehook, "getHookFeature")) {
    report_.environment.plugin_version = std::string(plugin_version);

    const HookVersionFn hook_version = resolve_export<HookVersionFn>(vicehook, "getHookVersion");
    if (hook_version != nullptr) {
        report_.environment.hook_version = hook_version();
        report_.environment.hook_supported =
            is_supported_hook_version(*report_.environment.hook_version) ? SupportStatus::yes
                                                                          : SupportStatus::no;
    }

    report_.environment.hook_build =
        read_host_text(resolve_export<TextFn>(vicehook, "getHookBuild"));

    const GameVersionFn game_version = resolve_export<GameVersionFn>(vicehook, "getGameVersion");
    if (game_version != nullptr) {
        report_.environment.game_stamp = game_version();
    }
    report_.environment.game_build =
        read_host_text(resolve_export<TextFn>(vicehook, "getGameBuildName"));
    report_.environment.game_build_status =
        classify_game_build(report_.environment.game_build, report_.environment.game_stamp);

    report_.environment.layer =
        read_host_text(resolve_export<TextFn>(vicehook, "getLayerName"));
    report_.environment.layer_status = classify_layer(report_.environment.layer);

    for (size_t index = 0; index < kFeatureSpecs.size(); ++index) {
        const FeatureSpec& spec = kFeatureSpecs[index];
        HostFeatureReport feature;
        feature.feature = spec.name;
        feature.scope = spec.scope;
        report_.host_features.push_back(std::move(feature));
        feature_export_present_[index] = resolve_export<void*>(vicehook, spec.name) != nullptr;
    }
    refresh_features();
    analyze_playback_channels(report_, 0);
}

uint32_t EnvironmentCapabilityMonitor::refresh_features() {
    uint32_t changed = 0;
    for (size_t index = 0; index < kFeatureSpecs.size(); ++index) {
        const FeatureSpec& spec = kFeatureSpecs[index];
        FeatureStatus status = FeatureStatus::unavailable;
        std::string reason;
        std::optional<int> raw;
        if (!feature_export_present_[index]) {
            reason = "export_missing";
        } else if (feature_query_ == nullptr) {
            status = FeatureStatus::unknown;
            reason = "feature_query_unavailable";
        } else {
            const int result = feature_query_(spec.name);
            raw = result;
            if (result == 1) {
                status = FeatureStatus::available;
                reason = "available";
                ever_available_ |= spec.mask;
            } else if (result == 0) {
                if ((ever_available_ & spec.mask) != 0) {
                    reason = "host_reports_unavailable";
                } else {
                    status = FeatureStatus::unknown;
                    reason = "host_search_pending";
                }
            } else if (result == -1) {
                reason = "host_reports_not_exported";
            } else {
                status = FeatureStatus::unknown;
                reason = "unexpected_feature_result";
            }
        }
        HostFeatureReport& feature = report_.host_features[index];
        if (status == feature.status && reason == feature.reason &&
            (reason != "unexpected_feature_result" || raw == feature.raw_value)) {
            continue;
        }
        feature.status = status;
        feature.reason = std::move(reason);
        feature.raw_value = raw;
        changed |= spec.mask;
    }
    return changed;
}

std::vector<std::string> EnvironmentCapabilityMonitor::poll() {
    std::vector<std::string> lines;
    uint32_t changed = refresh_features();
    if (changed == 0) {
        return lines;
    }
    for (size_t index = 0; index < kFeatureSpecs.size(); ++index) {
        if ((changed & kFeatureSpecs[index].mask) != 0) {
            lines.push_back(format_host_feature_line(report_.host_features[index]));
        }
    }
    const uint32_t channel_changes =
        ((changed & kFeatureSpecs[0].mask) != 0 ? kFeatureSpecs[0].mask : 0) |
        (((changed & (kFeatureSpecs[2].mask | kFeatureSpecs[3].mask | kFeatureSpecs[4].mask)) != 0)
             ? (kFeatureSpecs[2].mask | kFeatureSpecs[3].mask | kFeatureSpecs[4].mask)
             : 0);
    if (channel_changes == 0) {
        return lines;
    }
    std::vector<PlaybackChannelReport> previous_channels = report_.channels;
    analyze_playback_channels(report_, channel_changes);
    if (previous_channels.size() != report_.channels.size()) {
        for (const PlaybackChannelReport& channel : report_.channels) {
            lines.push_back(format_channel_line(channel));
        }
        return lines;
    }
    for (size_t index = 0; index < report_.channels.size(); ++index) {
        const PlaybackChannelReport& previous = previous_channels[index];
        const PlaybackChannelReport& channel = report_.channels[index];
        if (previous.channel != channel.channel || previous.playback != channel.playback ||
            previous.reason != channel.reason || previous.present != channel.present ||
            previous.missing != channel.missing || previous.validation != channel.validation) {
            lines.push_back(format_channel_line(channel));
        }
    }
    return lines;
}

std::vector<std::string> format_capability_log_lines(const CapabilityReport& report) {
    std::vector<std::string> lines;
    const EnvironmentReport& environment = report.environment;

    std::string line = "event=capability kind=environment hook=";
    line += environment.hook_version.has_value()
        ? format_hook_version(*environment.hook_version)
        : std::string("unknown");
    line += " hook_build=" + optional_text_token(environment.hook_build);
    line += " hook_supported=" + std::string(support_token(environment.hook_supported));
    line += " game_stamp=";
    if (environment.game_stamp.has_value()) {
        line += std::to_string(*environment.game_stamp);
    } else {
        line += "unknown";
    }
    line += " game_build=" + optional_text_token(environment.game_build);
    line += " game_build_status=" + std::string(game_build_token(environment.game_build_status));
    line += " layer=" + optional_text_token(environment.layer);
    line += " layer_status=" + std::string(layer_token(environment.layer_status));
    line += " plugin=" + quoted_text(environment.plugin_version);
    lines.push_back(std::move(line));

    for (const HostFeatureReport& feature : report.host_features) {
        lines.push_back(format_host_feature_line(feature));
    }

    for (const PlaybackChannelReport& channel : report.channels) {
        lines.push_back(format_channel_line(channel));
    }
    return lines;
}

}  // namespace leonidaradio::platform
