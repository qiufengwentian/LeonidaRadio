#include "platform/environment_capabilities.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace leonidaradio::platform {

namespace {

constexpr uint32_t kMinimumHookVersion = 0x001F00u;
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
};

constexpr std::array<FeatureSpec, 6> kFeatureSpecs{{
    {"radioStationNow", "station_selection_only"},
    {"gameState", "state_gate_candidate_pending_validation"},
    {"worldToScreen", "screen_projection_candidate_width_candidates"},
    {"raycast", "occlusion_query_candidate_width_candidates"},
    {"worldGetNear", "nearby_entities_candidate_width_candidates"},
    {"phoneCall", "phone_call_only_pending_validation"},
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

std::string format_version(uint32_t version) {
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

void probe_host_features(HMODULE vicehook, CapabilityReport& report) {
    const HookFeatureFn query = resolve_export<HookFeatureFn>(vicehook, "getHookFeature");
    for (const FeatureSpec& spec : kFeatureSpecs) {
        HostFeatureReport feature;
        feature.feature = spec.name;
        feature.scope = spec.scope;
        if (resolve_export<void*>(vicehook, spec.name) == nullptr) {
            feature.status = FeatureStatus::unavailable;
            feature.reason = "export_missing";
        } else if (query == nullptr) {
            feature.status = FeatureStatus::unknown;
            feature.reason = "feature_query_unavailable";
        } else {
            const int result = query(spec.name);
            feature.raw_value = result;
            if (result == 1) {
                feature.status = FeatureStatus::available;
                feature.reason = "available";
            } else if (result == 0) {
                feature.status = FeatureStatus::unavailable;
                feature.reason = "host_reports_unavailable";
            } else if (result == -1) {
                feature.status = FeatureStatus::unavailable;
                feature.reason = "host_reports_not_exported";
            } else {
                feature.status = FeatureStatus::unknown;
                feature.reason = "unexpected_feature_result";
            }
        }
        report.host_features.push_back(std::move(feature));
    }
}

void add_channel(
    CapabilityReport& report,
    const char* channel,
    const char* reason,
    const char* validation,
    std::vector<std::string> present,
    std::vector<std::string> missing) {
    PlaybackChannelReport entry;
    entry.channel = channel;
    entry.playback = PlaybackStatus::unavailable;
    entry.reason = reason;
    entry.present = std::move(present);
    entry.missing = std::move(missing);
    entry.validation = validation;
    report.channels.push_back(std::move(entry));
}

void analyze_playback_channels(CapabilityReport& report) {
    const std::string reason = channel_reason(report.environment);
    const char* validation = "pending_in_game";
    if (report.environment.layer_status == LayerStatus::unsupported) {
        validation = "out_of_scope";
    } else if (report.environment.layer_status == LayerStatus::unknown ||
               report.environment.hook_supported == SupportStatus::unknown) {
        validation = "unknown";
    }

    std::vector<std::string> car_radio_present;
    if (feature_available(report, "radioStationNow")) {
        car_radio_present.push_back("station_selection");
    }
    add_channel(
        report,
        "car_radio",
        reason.c_str(),
        validation,
        std::move(car_radio_present),
        {"audible_playback", "recording_identity", "playback_position"});

    add_channel(
        report,
        "songs",
        reason.c_str(),
        validation,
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
    add_channel(
        report,
        "pedestrians",
        reason.c_str(),
        validation,
        std::move(pedestrian_present),
        {"audible_speech_instance", "recording_identity", "playback_position", "speaker_binding"});

    add_channel(
        report,
        "police_radio",
        reason.c_str(),
        validation,
        {},
        {"police_report_interface", "audible_playback", "recording_identity", "playback_position"});
}

}  // namespace

CapabilityReport probe_environment_capabilities(HMODULE vicehook, std::string_view plugin_version) {
    CapabilityReport report;
    report.environment.plugin_version = std::string(plugin_version);

    const HookVersionFn hook_version = resolve_export<HookVersionFn>(vicehook, "getHookVersion");
    if (hook_version != nullptr) {
        report.environment.hook_version = hook_version();
        report.environment.hook_supported =
            *report.environment.hook_version >= kMinimumHookVersion
                ? SupportStatus::yes
                : SupportStatus::no;
    }

    report.environment.hook_build =
        read_host_text(resolve_export<TextFn>(vicehook, "getHookBuild"));

    const GameVersionFn game_version = resolve_export<GameVersionFn>(vicehook, "getGameVersion");
    if (game_version != nullptr) {
        report.environment.game_stamp = game_version();
    }
    report.environment.game_build =
        read_host_text(resolve_export<TextFn>(vicehook, "getGameBuildName"));
    report.environment.game_build_status =
        classify_game_build(report.environment.game_build, report.environment.game_stamp);

    report.environment.layer =
        read_host_text(resolve_export<TextFn>(vicehook, "getLayerName"));
    report.environment.layer_status = classify_layer(report.environment.layer);

    probe_host_features(vicehook, report);
    analyze_playback_channels(report);
    return report;
}

std::vector<std::string> format_capability_log_lines(const CapabilityReport& report) {
    std::vector<std::string> lines;
    const EnvironmentReport& environment = report.environment;

    std::string line = "event=capability kind=environment hook=";
    line += environment.hook_version.has_value()
        ? format_version(*environment.hook_version)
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
        std::string feature_line = "event=capability kind=host feature=" + feature.feature;
        feature_line += " status=" + std::string(feature_status_token(feature.status));
        feature_line += " reason=" + feature.reason;
        if (feature.reason == "unexpected_feature_result" && feature.raw_value.has_value()) {
            feature_line += " value=" + std::to_string(*feature.raw_value);
        }
        feature_line += " scope=" + feature.scope;
        lines.push_back(std::move(feature_line));
    }

    for (const PlaybackChannelReport& channel : report.channels) {
        std::string channel_line = "event=capability kind=channel channel=" + channel.channel;
        channel_line += " playback=" + std::string(playback_token(channel.playback));
        channel_line += " reason=" + channel.reason;
        channel_line += " present=" + join_tokens(channel.present);
        channel_line += " missing=" + join_tokens(channel.missing);
        channel_line += " validation=" + channel.validation;
        lines.push_back(std::move(channel_line));
    }
    return lines;
}

}  // namespace leonidaradio::platform
