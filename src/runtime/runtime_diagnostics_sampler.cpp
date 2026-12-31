#include "runtime/runtime_diagnostics_sampler.hpp"

#include "platform/hook_version.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace leonidaradio::runtime {

namespace {

using settings::DiagnosticAvailability;
using settings::DiagnosticChannelState;
using settings::DiagnosticValue;

std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()),
            result.data(), size) != size) {
        return {};
    }
    return result;
}

DiagnosticValue unmeasurable(std::string reason) {
    return DiagnosticValue{
        DiagnosticAvailability::unmeasurable, {}, std::move(reason)};
}

DiagnosticValue no_samples(std::string reason) {
    return DiagnosticValue{
        DiagnosticAvailability::no_samples, {}, std::move(reason)};
}

DiagnosticValue available(
    std::wstring text,
    std::string reason = {}) {
    return DiagnosticValue{
        DiagnosticAvailability::available,
        std::move(text),
        std::move(reason)};
}

std::wstring format_percent(double value) {
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(1) << value << L'%';
    return stream.str();
}

std::wstring format_private_bytes(std::uint64_t bytes) {
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    const double mebibytes =
        static_cast<double>(bytes) / (1024.0 * 1024.0);
    stream << std::fixed << std::setprecision(1)
           << mebibytes << L" MiB (" << bytes << L" bytes)";
    return stream.str();
}

std::wstring format_hud_draw(
    const hud::HudOverlayDiagnostics& diagnostics) {
    return L"last " +
        std::to_wstring(diagnostics.last_draw_microseconds) +
        L" µs · max " +
        std::to_wstring(diagnostics.max_draw_microseconds) +
        L" µs · n=" + std::to_wstring(diagnostics.draw_count);
}

std::wstring format_font_cache_entries(
    const hud::HudOverlayDiagnostics& diagnostics) {
    const std::uint64_t total =
        diagnostics.layout_cache_entries +
        diagnostics.raw_cache_entries +
        diagnostics.compressed_cache_entries;
    return std::to_wstring(total) +
        L" (layout " +
        std::to_wstring(diagnostics.layout_cache_entries) +
        L", raw " +
        std::to_wstring(diagnostics.raw_cache_entries) +
        L", compressed " +
        std::to_wstring(diagnostics.compressed_cache_entries) +
        L")";
}

std::wstring format_query_latency(
    const QueryDiagnostics& diagnostics) {
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(3)
           << L"avg " << diagnostics.average_latency_ms
           << L" ms · last " << diagnostics.last_latency_ms
           << L" ms · max " << diagnostics.max_latency_ms
           << L" ms · n=" << diagnostics.query_count;
    return stream.str();
}

std::wstring format_query_hit_rate(
    const QueryDiagnostics& diagnostics) {
    const double percentage = diagnostics.query_count == 0
        ? 0.0
        : 100.0 * static_cast<double>(diagnostics.hit_count) /
            static_cast<double>(diagnostics.query_count);
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    stream << diagnostics.hit_count << L'/' << diagnostics.query_count
           << L" (" << std::fixed << std::setprecision(1)
           << percentage << L"%)";
    return stream.str();
}

std::uint64_t filetime_100ns(const FILETIME& value) noexcept {
    ULARGE_INTEGER integer{};
    integer.LowPart = value.dwLowDateTime;
    integer.HighPart = value.dwHighDateTime;
    return integer.QuadPart;
}

DiagnosticValue sample_host_private_bytes() noexcept {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(
            GetCurrentProcess(),
            reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters),
            sizeof(counters)) == FALSE) {
        return unmeasurable("private_usage_not_sampled");
    }
    return available(
        format_private_bytes(
            static_cast<std::uint64_t>(counters.PrivateUsage)),
        "host_process_scope");
}

std::string playback_state(platform::PlaybackStatus status) {
    switch (status) {
        case platform::PlaybackStatus::available:
            return "available";
        case platform::PlaybackStatus::unavailable:
            return "unavailable";
        case platform::PlaybackStatus::unknown:
            return "unknown";
    }
    return "unknown";
}

std::optional<std::string> optional_text(
    const std::optional<std::string>& value) {
    if (!value.has_value() || value->empty()) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

settings::RuntimeDiagnosticsSnapshot RuntimeDiagnosticsSampler::sample(
    std::uint64_t now_ms,
    const RuntimeDiagnosticsInputs& inputs) noexcept {
    settings::RuntimeDiagnosticsSnapshot snapshot =
        settings::empty_runtime_diagnostics();
    try {
        const platform::EnvironmentReport environment =
            inputs.capabilities != nullptr
                ? inputs.capabilities->environment
                : platform::EnvironmentReport{};
        const std::string plugin_version =
            environment.plugin_version.empty()
                ? std::string(LEONIDARADIO_PLUGIN_VERSION)
                : environment.plugin_version;
        snapshot.plugin_version = utf8_to_wide(plugin_version);

        if (const auto game = optional_text(environment.game_build)) {
            std::string reason;
            if (environment.game_build_status ==
                platform::GameBuildStatus::unverified) {
                reason = "unverified_build";
            } else if (environment.game_build_status ==
                       platform::GameBuildStatus::unknown) {
                reason = "unknown_build";
            }
            snapshot.game_version =
                available(utf8_to_wide(*game), std::move(reason));
        }
        if (environment.hook_version.has_value()) {
            std::string reason;
            if (environment.hook_supported ==
                platform::SupportStatus::no) {
                reason = "unsupported_vicehook";
            } else if (environment.hook_supported ==
                       platform::SupportStatus::unknown) {
                reason = "hook_version_unknown";
            }
            snapshot.hook_version = available(
                utf8_to_wide(platform::format_hook_version(
                    *environment.hook_version)),
                std::move(reason));
        }
        if (const auto layer = optional_text(environment.layer)) {
            std::string reason;
            if (environment.layer_status ==
                platform::LayerStatus::unsupported) {
                reason = "unsupported_layer";
            } else if (environment.layer_status ==
                       platform::LayerStatus::unknown) {
                reason = "layer_unknown";
            }
            snapshot.layer =
                available(utf8_to_wide(*layer), std::move(reason));
        }

        if (inputs.capabilities != nullptr) {
            snapshot.channels.reserve(
                inputs.capabilities->channels.size());
            for (const platform::PlaybackChannelReport& channel :
                 inputs.capabilities->channels) {
                DiagnosticChannelState state;
                state.channel = channel.channel;
                state.state = playback_state(channel.playback);
                if (state.state != "available" ||
                    channel.reason != "available") {
                    state.reason = channel.reason;
                }
                snapshot.channels.push_back(std::move(state));
            }
        }

        if (inputs.resources != nullptr) {
            snapshot.resources = *inputs.resources;
        }

        if (inputs.hud != nullptr) {
            const hud::HudOverlayDiagnostics& hud = *inputs.hud;
            if (hud.draw_count != 0) {
                snapshot.hud_render_time =
                    available(format_hud_draw(hud), "hud_render_scope");
            } else {
                snapshot.hud_render_time =
                    no_samples("hud_draw_not_sampled");
            }
            if (hud.running || hud.graphics_ready ||
                hud.draw_count != 0) {
                snapshot.font_cache_entries = available(
                    format_font_cache_entries(hud));
            } else {
                snapshot.font_cache_entries =
                    no_samples("font_cache_not_sampled");
            }
        } else {
            snapshot.hud_render_time =
                no_samples("hud_draw_not_sampled");
            snapshot.font_cache_entries =
                no_samples("font_cache_not_sampled");
        }

        if (inputs.queries != nullptr &&
            inputs.queries->query_count != 0) {
            snapshot.query_latency_ms =
                available(format_query_latency(*inputs.queries));
            snapshot.query_hit_rate =
                available(format_query_hit_rate(*inputs.queries));
        } else {
            snapshot.query_latency_ms =
                no_samples("resource_query_no_samples");
            snapshot.query_hit_rate =
                no_samples("resource_query_no_samples");
        }

        FILETIME creation{};
        FILETIME exit{};
        FILETIME kernel{};
        FILETIME user{};
        if (GetProcessTimes(
                GetCurrentProcess(),
                &creation, &exit, &kernel, &user) == FALSE) {
            snapshot.process_cpu =
                unmeasurable("process_cpu_not_sampled");
        } else {
            const std::uint64_t process_time =
                filetime_100ns(kernel) + filetime_100ns(user);
            SYSTEM_INFO system_info{};
            GetSystemInfo(&system_info);
            const DWORD processors = system_info.dwNumberOfProcessors;
            bool sampled_cpu = false;
            if (has_process_cpu_baseline_ &&
                now_ms > previous_wall_ms_ &&
                process_time >= previous_process_time_100ns_ &&
                processors != 0) {
                const double cpu_seconds =
                    static_cast<double>(
                        process_time -
                        previous_process_time_100ns_) *
                    1.0e-7;
                const double wall_seconds =
                    static_cast<double>(
                        now_ms - previous_wall_ms_) *
                    1.0e-3;
                const double percentage =
                    cpu_seconds /
                    (wall_seconds *
                     static_cast<double>(processors)) *
                    100.0;
                if (std::isfinite(percentage) &&
                    percentage >= 0.0) {
                    snapshot.process_cpu = available(
                        format_percent(
                            std::min(percentage, 100.0)),
                        "host_process_scope");
                    sampled_cpu = true;
                }
            }
            if (!sampled_cpu) {
                snapshot.process_cpu =
                    no_samples("process_cpu_not_sampled");
            }
            previous_process_time_100ns_ = process_time;
            previous_wall_ms_ = now_ms;
            has_process_cpu_baseline_ = true;
        }

        snapshot.host_private_bytes = sample_host_private_bytes();
        snapshot.game_thread_extra_ms =
            unmeasurable("game_thread_extra_not_measurable");
        snapshot.gpu_extra_ms =
            unmeasurable("gpu_extra_not_measurable");
        snapshot.frame_rate_loss_percent =
            unmeasurable("frame_rate_loss_not_measurable");
        snapshot.font_cache_bytes =
            unmeasurable("font_cache_bytes_not_measurable");
        snapshot.sync_error_ms =
            unmeasurable("trusted_caption_truth_unavailable");
        snapshot.plugin_cpu =
            unmeasurable("plugin_cpu_not_measurable");
        return snapshot;
    } catch (...) {
        return settings::empty_runtime_diagnostics();
    }
}

}  // namespace leonidaradio::runtime
