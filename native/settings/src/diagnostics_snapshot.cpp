#include "leonidaradio/settings/diagnostics_snapshot.hpp"

namespace leonidaradio::settings {

namespace {

DiagnosticValue unavailable(std::string reason) {
    return DiagnosticValue{
        DiagnosticAvailability::unmeasurable, {}, std::move(reason)};
}

}  // namespace

RuntimeDiagnosticsSnapshot empty_runtime_diagnostics() noexcept {
    try {
        RuntimeDiagnosticsSnapshot snapshot;
        snapshot.game_version = unavailable("game_version_not_observed");
        snapshot.hook_version = unavailable("hook_version_not_observed");
        snapshot.layer = unavailable("layer_not_observed");
        snapshot.process_cpu = unavailable("process_cpu_not_sampled");
        snapshot.host_private_bytes = unavailable("private_usage_not_sampled");
        snapshot.game_thread_extra_ms = unavailable("game_thread_extra_not_measurable");
        snapshot.render_extra_ms = unavailable("hud_draw_not_sampled");
        snapshot.gpu_extra_ms = unavailable("gpu_extra_not_measurable");
        snapshot.frame_rate_loss_percent = unavailable("frame_rate_loss_not_measurable");
        snapshot.query_latency_ms = unavailable("resource_query_no_samples");
        snapshot.query_hit_rate = unavailable("resource_query_no_samples");
        snapshot.font_cache_entries = unavailable("font_cache_not_sampled");
        snapshot.font_cache_bytes = unavailable("font_cache_bytes_not_measurable");
        snapshot.sync_error_ms = unavailable("trusted_caption_truth_unavailable");
        snapshot.plugin_cpu = unavailable("plugin_cpu_not_measurable");
        return snapshot;
    } catch (...) {
        return {};
    }
}

}  // namespace leonidaradio::settings
