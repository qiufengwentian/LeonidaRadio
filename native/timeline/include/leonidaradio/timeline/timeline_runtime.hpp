#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/hud/port_module_pin.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>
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

enum class TimelineCaptionChannel : std::uint8_t {
    bottom_caption = 0,
    police = 1,
    lyrics = 2,
    // 汽车电台与回落的行人对白共用中下显示区域，语言解析仍使用各自独立通道。
    radio = bottom_caption,
    pedestrian = 3,
};

struct TimelineDisplayPolicy {
    settings::CaptionMode mode = settings::CaptionMode::translation;
    settings::BilingualOrder order = settings::BilingualOrder::translation_first;
    settings::MissingTranslationPolicy missing =
        settings::MissingTranslationPolicy::fallback_original;
    TimelineCaptionChannel channel = TimelineCaptionChannel::bottom_caption;
    // Effective caption locale used by localized query ports. Formatting keeps
    // using the cue text, while the runtime treats a locale change as a new
    // query revision so an in-flight older-language result cannot publish.
    std::string locale;
};

[[nodiscard]] inline bool operator==(
    const TimelineDisplayPolicy& left,
    const TimelineDisplayPolicy& right) noexcept {
    return left.mode == right.mode && left.order == right.order &&
           left.missing == right.missing && left.channel == right.channel &&
           left.locale == right.locale;
}

// Pure caption formatting result for one raw timeline cue under a display
// policy. The runtime and host-side coordinators share this policy so modes,
// missing-translation fallback, bilingual order, and identical-line
// deduplication exist in one place.
struct TimelineCaption {
    bool visible = false;
    bool bilingual = false;
    std::wstring first_line;
    std::wstring second_line;
};

[[nodiscard]] TimelineCaption format_caption(
    const resources::SubtitleCue& cue,
    TimelineDisplayPolicy policy);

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

using TimelineDisplayPolicyListener =
    std::function<void(std::uint64_t, const TimelineDisplayPolicy&)>;

struct TimelineQueryPort {
    // Keep the loader reference alive until after the std::function members have
    // destroyed the DLL-side PortLease and its callback managers.
    hud::detail::PortModulePin module_pin;
    std::function<resources::QueryResult(const std::string& audio_id, double position_seconds)>
        query_at_seconds;
    // Backward-compatible localized seam. Query implementations receive the
    // runtime's verified resource identity, playback position and complete
    // display policy. The policy carries the effective locale and caption
    // channel, allowing the runtime to re-query the same cue after a language
    // change and reject results tied to an older policy revision.
    std::function<resources::QueryResult(
        const std::string& resource_id,
        const std::string& audio_id,
        double position_seconds,
        const TimelineDisplayPolicy& policy)>
        query_at_seconds_for_policy;
    // Optional backward-compatible display-policy binding. The provider keeps
    // only the weak lifetime token plus an invoker; a runtime owns the strong
    // token and therefore remains alive for every accepted invocation.
    std::function<void(
        std::weak_ptr<void>,
        TimelineDisplayPolicyListener)>
        bind_display_policy;

    TimelineQueryPort() = default;
    TimelineQueryPort(const TimelineQueryPort& other) {
        if (!module_pin.retain_from(other.module_pin)) {
            throw std::runtime_error("module pin retain failed");
        }
        query_at_seconds = other.query_at_seconds;
        query_at_seconds_for_policy = other.query_at_seconds_for_policy;
        bind_display_policy = other.bind_display_policy;
    }
    TimelineQueryPort(TimelineQueryPort&& other) noexcept
        : module_pin(std::move(other.module_pin)),
          query_at_seconds(std::move(other.query_at_seconds)),
          query_at_seconds_for_policy(
              std::move(other.query_at_seconds_for_policy)),
          bind_display_policy(std::move(other.bind_display_policy)) {}
    TimelineQueryPort& operator=(const TimelineQueryPort& other) {
        if (this != &other) {
            TimelineQueryPort temp(other);
            swap(temp);
        }
        return *this;
    }
    TimelineQueryPort& operator=(TimelineQueryPort&& other) noexcept {
        if (this != &other) {
            clear_callbacks();
            module_pin = std::move(other.module_pin);
            query_at_seconds = std::move(other.query_at_seconds);
            query_at_seconds_for_policy =
                std::move(other.query_at_seconds_for_policy);
            bind_display_policy = std::move(other.bind_display_policy);
        }
        return *this;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(query_at_seconds) ||
               static_cast<bool>(query_at_seconds_for_policy);
    }
    void swap(TimelineQueryPort& other) noexcept {
        query_at_seconds.swap(other.query_at_seconds);
        query_at_seconds_for_policy.swap(
            other.query_at_seconds_for_policy);
        bind_display_policy.swap(other.bind_display_policy);
        std::swap(module_pin.handle, other.module_pin.handle);
    }
    void clear_callbacks() noexcept {
        query_at_seconds = {};
        query_at_seconds_for_policy = {};
        bind_display_policy = {};
        module_pin.release_handle();
    }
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
    // Keep the loader reference alive until after the std::function members have
    // destroyed the DLL-side PortLease and its callback managers.
    hud::detail::PortModulePin module_pin;
    std::function<bool(
        const resources::SubtitleCue& cue,
        TimelineDisplayPolicy policy,
        const hud::HudScene& scene,
        hud::HudSceneCommitToken commit)> publish_cue;
    std::function<bool(const hud::HudScene& scene, hud::HudSceneCommitToken commit)> publish;
    std::function<TimelinePresentationObservation()> observe;
    // Invoked after a new playback generation or stop supersedes the last
    // submitted generation. Implementations may use it to drop any cached
    // caption state; the callback must be short and must not call back into
    // the timeline runtime.
    std::function<void()> invalidate_commit;

    TimelineScenePort() = default;
    TimelineScenePort(const TimelineScenePort& other) {
        if (!module_pin.retain_from(other.module_pin)) {
            throw std::runtime_error("module pin retain failed");
        }
        publish_cue = other.publish_cue;
        publish = other.publish;
        observe = other.observe;
        invalidate_commit = other.invalidate_commit;
    }
    TimelineScenePort(TimelineScenePort&& other) noexcept
        : module_pin(std::move(other.module_pin)),
          publish_cue(std::move(other.publish_cue)),
          publish(std::move(other.publish)),
          observe(std::move(other.observe)),
          invalidate_commit(std::move(other.invalidate_commit)) {}
    TimelineScenePort& operator=(const TimelineScenePort& other) {
        if (this != &other) {
            TimelineScenePort temp(other);
            swap(temp);
        }
        return *this;
    }
    TimelineScenePort& operator=(TimelineScenePort&& other) noexcept {
        if (this != &other) {
            clear_callbacks();
            module_pin = std::move(other.module_pin);
            publish_cue = std::move(other.publish_cue);
            publish = std::move(other.publish);
            observe = std::move(other.observe);
            invalidate_commit = std::move(other.invalidate_commit);
        }
        return *this;
    }
    void clear_callbacks() noexcept {
        publish_cue = {};
        publish = {};
        observe = {};
        invalidate_commit = {};
        module_pin.release_handle();
    }
    void swap(TimelineScenePort& other) noexcept {
        std::swap(module_pin.handle, other.module_pin.handle);
        publish_cue.swap(other.publish_cue);
        publish.swap(other.publish);
        observe.swap(other.observe);
        invalidate_commit.swap(other.invalidate_commit);
    }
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

    [[nodiscard]] bool set_display_policy(TimelineDisplayPolicy policy) noexcept;
    // Requests an asynchronous re-format of the cached raw cue under the
    // current policy. Never waits for blocked ports.
    [[nodiscard]] bool refresh_display_policy() noexcept;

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
