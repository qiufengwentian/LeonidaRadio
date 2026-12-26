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
    identity_mismatch,
    no_cue,
    no_display_text,
    query_failed,
    scene_rejected,
    missing_glyph,
    presentation_unavailable,
    stopped,
};

struct TimelineStatus {
    std::uint64_t generation = 0;
    // Latest processed generation, including rejected submissions.
    std::uint64_t handled_generation = 0;
    // Latest desired generation whose HUD scene was accepted by set_scene.
    std::uint64_t applied_generation = 0;
    // Latest accepted generation confirmed by the presentation observer.
    std::uint64_t presented_generation = 0;
    TimelineHiddenReason hidden_reason = TimelineHiddenReason::no_playback;
    std::string audio_id;
    std::string cue_id;
    bool presentation_observed = false;
    bool accepted_visible = false;
    bool presented_visible = false;
    bool stop_requested = false;

    // A new cue is visible only after its scene was accepted and the real
    // presentation confirms visibility for that same generation.
    [[nodiscard]] bool showing() const noexcept {
        return hidden_reason == TimelineHiddenReason::none && generation != 0 &&
               applied_generation == generation &&
               presented_generation == generation && presentation_observed &&
               accepted_visible && presented_visible && !stop_requested;
    }
};

struct TimelineQueryPort {
    std::function<resources::QueryResult(const std::string& audio_id, double position_seconds)>
        query_at_seconds;
};

struct TimelinePresentationObservation {
    // Queueing a scene with set_scene does not establish visibility. A pending
    // observation has observed=false; explicit failures set observed=true and
    // either missing_glyph or unavailable.
    bool observed = false;
    bool visible = false;
    bool missing_glyph = false;
    bool unavailable = false;
};

struct TimelineScenePort {
    // The adapter checks commit.current() at its actual scene-commit point
    // before installing a new visible scene. A superseded scene returns false
    // and must not become visible. The token is valid only for this call.
    std::function<bool(const hud::HudScene& scene, hud::HudSceneCommitToken commit)> publish;
    // Presentation observation is polled on a dedicated worker so a blocked
    // observer cannot delay publication or stop-time clearing.
    std::function<TimelinePresentationObservation()> observe;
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

    // The runtime retains both objects for its background lifetime. Callers
    // may keep shared references for reloads and diagnostics.
    static TimelineStartError start(
        const resources::ExpectedIdentity& expected,
        std::shared_ptr<const resources::SubtitlePack> pack,
        std::shared_ptr<hud::HudOverlay> overlay,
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

    // Waits for acceptance of the latest submitted generation. A rejected
    // scene or a stop superseding the request returns false.
    [[nodiscard]] bool wait_until_applied(std::uint32_t timeout_ms) const noexcept;
    // Waits until the latest desired generation is accepted or rejected.
    [[nodiscard]] bool wait_until_settled(std::uint32_t timeout_ms) const noexcept;
    // Waits for confirmed presentation of the latest accepted scene.
    [[nodiscard]] bool wait_until_presented(std::uint32_t timeout_ms) const noexcept;
    // Waits for the final clear attempt after request_stop, if needed.
    [[nodiscard]] bool wait_until_stopped(std::uint32_t timeout_ms) const noexcept;

    // Signals query, publication and stop work. It never waits for a blocked
    // query, scene callback, or presentation observer. The last reference
    // releases retained resources after asynchronous workers finish.
    void request_stop() noexcept;

private:
    struct Impl;
    explicit TimelineRuntime(Impl* impl) noexcept;
    static TimelineStartError launch(
        std::unique_ptr<Impl>& impl,
        std::unique_ptr<TimelineRuntime>& out) noexcept;
    Impl* impl_ = nullptr;
};

}  // namespace leonidaradio::timeline
