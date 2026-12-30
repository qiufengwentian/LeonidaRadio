#include "runtime/runtime_diagnostics_sampler.hpp"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace {

using leonidaradio::hud::HudOverlayDiagnostics;
using leonidaradio::platform::CapabilityReport;
using leonidaradio::platform::PlaybackChannelReport;
using leonidaradio::platform::PlaybackStatus;
using leonidaradio::runtime::QueryDiagnostics;
using leonidaradio::runtime::RuntimeDiagnosticsInputs;
using leonidaradio::runtime::RuntimeDiagnosticsSampler;
using leonidaradio::settings::DiagnosticAvailability;
using leonidaradio::settings::ResourcePackSnapshot;
using leonidaradio::settings::ResourceServiceAvailability;
using leonidaradio::settings::ResourceSnapshot;
using leonidaradio::settings::RuntimeDiagnosticsSnapshot;

int failures = 0;
volatile std::uint32_t spin_sink = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(
            stderr, "CHECK failed at line %d: %s\r\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

CapabilityReport capability_fixture() {
    CapabilityReport report;
    report.environment.plugin_version = "0.1.0";
    report.environment.hook_version = 0x002500u;
    report.environment.game_build = "Xbox Series 1.0.2.1";
    report.environment.layer = "Larp";
    report.channels = {
        PlaybackChannelReport{
            "car_radio",
            PlaybackStatus::unavailable,
            "complete_playback_signals_missing",
            {},
            {"audible_playback"},
            "pending_in_game"},
        PlaybackChannelReport{
            "songs", PlaybackStatus::available, "available",
            {"active_song_source"}, {}, "pending_in_game"},
        PlaybackChannelReport{
            "pedestrians", PlaybackStatus::unknown, "unknown_build",
            {}, {"speaker_binding"}, "unknown"},
        PlaybackChannelReport{
            "police_radio", PlaybackStatus::available, "available",
            {"police_report_interface"}, {}, "pending_in_game"},
    };
    return report;
}

HudOverlayDiagnostics hud_fixture() {
    HudOverlayDiagnostics hud;
    hud.running = true;
    hud.graphics_ready = true;
    hud.draw_count = 7;
    hud.last_draw_microseconds = 120;
    hud.max_draw_microseconds = 240;
    hud.layout_cache_entries = 8;
    hud.raw_cache_entries = 3;
    hud.compressed_cache_entries = 1;
    return hud;
}

QueryDiagnostics query_fixture() {
    QueryDiagnostics queries;
    queries.query_count = 4;
    queries.hit_count = 2;
    queries.last_latency_ms = 0.2;
    queries.average_latency_ms = 0.25;
    queries.max_latency_ms = 0.4;
    return queries;
}

ResourceSnapshot resource_fixture() {
    ResourceSnapshot resources;
    resources.availability = ResourceServiceAvailability::ready;
    resources.packs.push_back(ResourcePackSnapshot{
        "zh-Hans", "1.4.2", L"pack-zh", 1024, L"", L"",
        false, true, true});
    resources.selected_locale = "zh-Hans";
    return resources;
}

void test_runtime_diagnostics_sampler() {
    const CapabilityReport capabilities = capability_fixture();
    const HudOverlayDiagnostics hud = hud_fixture();
    const QueryDiagnostics queries = query_fixture();
    const ResourceSnapshot resources = resource_fixture();
    RuntimeDiagnosticsInputs inputs;
    inputs.capabilities = &capabilities;
    inputs.hud = &hud;
    inputs.queries = &queries;
    inputs.resources = &resources;

    RuntimeDiagnosticsSampler sampler;
    const std::uint64_t first_wall = GetTickCount64();
    const RuntimeDiagnosticsSnapshot first = sampler.sample(first_wall, inputs);

    CHECK(first.plugin_version == L"0.1.0");
    CHECK(first.game_version.availability == DiagnosticAvailability::available);
    CHECK(first.game_version.text.find(L"1.0.2.1") != std::wstring::npos);
    CHECK(first.hook_version.availability == DiagnosticAvailability::available);
    CHECK(first.hook_version.text == L"0.37.0");
    CHECK(first.layer.availability == DiagnosticAvailability::available);
    CHECK(first.layer.text == L"Larp");
    CHECK(first.process_cpu.availability == DiagnosticAvailability::no_samples);
    CHECK(first.process_cpu.reason == "process_cpu_not_sampled");
    CHECK(first.host_private_bytes.availability ==
          DiagnosticAvailability::available);
    CHECK(first.host_private_bytes.reason == "host_process_scope");
    CHECK(first.host_private_bytes.text.find(L"MiB") != std::wstring::npos);
    CHECK(first.host_private_bytes.text.find(L"bytes") != std::wstring::npos);
    CHECK(first.hud_render_time.availability ==
          DiagnosticAvailability::available);
    CHECK(first.hud_render_time.reason == "hud_render_scope");
    CHECK(first.hud_render_time.text ==
          L"last 120 µs · max 240 µs · n=7");
    CHECK(first.font_cache_entries.availability ==
          DiagnosticAvailability::available);
    CHECK(first.font_cache_entries.text ==
          L"12 (layout 8, raw 3, compressed 1)");
    CHECK(first.query_latency_ms.availability ==
          DiagnosticAvailability::available);
    CHECK(first.query_latency_ms.text ==
          L"avg 0.250 ms · last 0.200 ms · max 0.400 ms · n=4");
    CHECK(first.query_hit_rate.availability ==
          DiagnosticAvailability::available);
    CHECK(first.query_hit_rate.text == L"2/4 (50.0%)");
    CHECK(first.gpu_extra_ms.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.gpu_extra_ms.reason == "gpu_extra_not_measurable");
    CHECK(first.game_thread_extra_ms.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.frame_rate_loss_percent.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.font_cache_bytes.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.sync_error_ms.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.sync_error_ms.reason ==
          "trusted_caption_truth_unavailable");
    CHECK(first.plugin_cpu.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(first.plugin_cpu.reason == "plugin_cpu_not_measurable");
    CHECK(first.resources.availability == ResourceServiceAvailability::ready);
    CHECK(first.resources.packs.size() == 1);
    CHECK(first.channels.size() == 4);
    CHECK(first.channels[0].channel == "car_radio");
    CHECK(first.channels[0].state == "unavailable");
    CHECK(first.channels[0].reason ==
          "complete_playback_signals_missing");
    CHECK(first.channels[1].channel == "songs");
    CHECK(first.channels[1].state == "available");
    CHECK(first.channels[2].channel == "pedestrians");
    CHECK(first.channels[2].state == "unknown");
    CHECK(first.channels[3].channel == "police_radio");
    CHECK(first.channels[3].state == "available");

    const auto spin_until =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(60);
    while (std::chrono::steady_clock::now() < spin_until) {
        spin_sink = spin_sink * 1664525u + 1013904223u;
    }
    const std::uint64_t second_wall = GetTickCount64();
    const RuntimeDiagnosticsSnapshot second =
        sampler.sample(second_wall, inputs);
    CHECK(second.process_cpu.availability ==
          DiagnosticAvailability::available);
    CHECK(second.process_cpu.reason == "host_process_scope");
    CHECK(second.process_cpu.text.find(L"%") != std::wstring::npos);

    RuntimeDiagnosticsInputs missing;
    const RuntimeDiagnosticsSnapshot none =
        sampler.sample(second_wall, missing);
    CHECK(none.game_version.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(none.hook_version.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(none.layer.availability ==
          DiagnosticAvailability::unmeasurable);
    CHECK(none.hud_render_time.availability ==
          DiagnosticAvailability::no_samples);
    CHECK(none.hud_render_time.reason == "hud_draw_not_sampled");
    CHECK(none.font_cache_entries.availability ==
          DiagnosticAvailability::no_samples);
    CHECK(none.font_cache_entries.reason == "font_cache_not_sampled");
    CHECK(none.query_latency_ms.availability ==
          DiagnosticAvailability::no_samples);
    CHECK(none.query_latency_ms.reason ==
          "resource_query_no_samples");
    CHECK(none.query_hit_rate.availability ==
          DiagnosticAvailability::no_samples);
    CHECK(none.channels.empty());
}

}  // namespace

int main() {
    test_runtime_diagnostics_sampler();
    return failures == 0 ? 0 : 1;
}
