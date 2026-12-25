#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace leonidaradio::timeline {

struct PlaybackSnapshot {
    std::string audio_id;
    std::string audio_revision;
    std::int64_t position_ms = 0;
    bool playing = true;
};

enum class TimelineHiddenReason {
    none,
    no_playback_provider,
    no_playback,
    not_playing,
    invalid_position,
    missing_mapping,
    revision_mismatch,
    no_cue,
    no_display_text,
    query_failed,
    scene_rejected,
    stopped,
};

struct TimelineStatus {
    std::uint64_t generation = 0;
    std::uint64_t applied_generation = 0;
    TimelineHiddenReason hidden_reason = TimelineHiddenReason::no_playback;
    std::string audio_id;
    std::string cue_id;

    [[nodiscard]] bool showing() const noexcept {
        return hidden_reason == TimelineHiddenReason::none &&
               applied_generation == generation;
    }
};

struct TimelineQueryPort {
    std::function<resources::QueryResult(const std::string& audio_id, double position_seconds)>
        query_at_seconds;
};

struct TimelineScenePort {
    std::function<bool(const hud::HudScene& scene)> publish;
};

enum class TimelineStartError {
    none,
    invalid_argument,
    scene_rejected,
    worker_failed,
};

class TimelineRuntime {
public:
    ~TimelineRuntime();
    TimelineRuntime(const TimelineRuntime&) = delete;
    TimelineRuntime& operator=(const TimelineRuntime&) = delete;
    TimelineRuntime(TimelineRuntime&&) = delete;
    TimelineRuntime& operator=(TimelineRuntime&&) = delete;

    static TimelineStartError start(
        const resources::ExpectedIdentity& expected,
        const resources::SubtitlePack& pack,
        hud::HudOverlay& overlay,
        const hud::HudScene& template_scene,
        std::unique_ptr<TimelineRuntime>& out);

    static TimelineStartError start(
        const resources::ExpectedIdentity& expected,
        TimelineQueryPort query,
        TimelineScenePort scenes,
        const hud::HudScene& template_scene,
        std::unique_ptr<TimelineRuntime>& out);

    void submit_playback(PlaybackSnapshot snapshot) noexcept;
    [[nodiscard]] TimelineStatus status() const;
    [[nodiscard]] hud::HudScene current_scene() const;
    [[nodiscard]] bool wait_until_applied(std::uint32_t timeout_ms) const noexcept;
    void request_stop() noexcept;

private:
    struct Impl;
    explicit TimelineRuntime(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace leonidaradio::timeline
