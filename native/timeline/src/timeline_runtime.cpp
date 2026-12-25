#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace leonidaradio::timeline {

namespace {

std::wstring utf16_from_utf8(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), size) <= 0) {
        return {};
    }
    return output;
}

bool has_valid_text(const std::string& text) {
    return !utf16_from_utf8(text).empty();
}

hud::HudScene hidden_scene(const hud::HudScene& template_scene) {
    hud::HudScene scene = template_scene;
    scene.visible = false;
    scene.lines.clear();
    return scene;
}

hud::HudScene visible_scene(const hud::HudScene& template_scene, const std::string& text) {
    hud::HudScene scene = template_scene;
    scene.visible = true;
    scene.lines.clear();
    hud::HudLineSpec line;
    line.text = utf16_from_utf8(text);
    line.design_font_size = 25.0;
    line.design_center_x = 960.0;
    line.design_baseline_y = 934.0;
    line.color = 0xFFFFFEF5u;
    line.opacity = 1.0;
    scene.lines.push_back(std::move(line));
    return scene;
}

struct QueryOutcome {
    bool shown = false;
    TimelineHiddenReason reason = TimelineHiddenReason::no_playback;
    std::string cue_id;
    std::string text;
};

TimelineHiddenReason map_resource_error(resources::ResourceError error) {
    using resources::ResourceError;
    switch (error) {
        case ResourceError::none:
            return TimelineHiddenReason::none;
        case ResourceError::audio_revision_mismatch:
        case ResourceError::resource_mismatch:
            return TimelineHiddenReason::revision_mismatch;
        case ResourceError::identity_unavailable:
        case ResourceError::identity_mismatch:
            return TimelineHiddenReason::missing_mapping;
        case ResourceError::open_failed:
        case ResourceError::invalid_schema:
        case ResourceError::query_failed:
        case ResourceError::language_mismatch:
            return TimelineHiddenReason::query_failed;
    }
    return TimelineHiddenReason::query_failed;
}

QueryOutcome evaluate_snapshot(
    const resources::ExpectedIdentity& expected,
    const PlaybackSnapshot& snapshot,
    const std::function<resources::QueryResult(const std::string&, double)>& query) {
    QueryOutcome outcome;
    if (!snapshot.playing) {
        outcome.reason = TimelineHiddenReason::not_playing;
        return outcome;
    }
    if (snapshot.position_ms < 0) {
        outcome.reason = TimelineHiddenReason::invalid_position;
        return outcome;
    }
    if (snapshot.audio_revision != expected.audio_revision) {
        outcome.reason = snapshot.audio_revision.empty()
            ? TimelineHiddenReason::missing_mapping
            : TimelineHiddenReason::revision_mismatch;
        return outcome;
    }
    if (snapshot.audio_id.empty() || !has_valid_text(snapshot.audio_id)) {
        outcome.reason = TimelineHiddenReason::missing_mapping;
        return outcome;
    }
    resources::QueryResult result;
    try {
        result = query(snapshot.audio_id, static_cast<double>(snapshot.position_ms) / 1000.0);
    } catch (...) {
        outcome.reason = TimelineHiddenReason::query_failed;
        return outcome;
    }
    if (result.error != resources::ResourceError::none) {
        outcome.reason = map_resource_error(result.error);
        return outcome;
    }
    if (!result.cue.has_value()) {
        outcome.reason = TimelineHiddenReason::no_cue;
        return outcome;
    }
    const resources::SubtitleCue& cue = *result.cue;
    if (cue.audio_id != snapshot.audio_id) {
        outcome.reason = TimelineHiddenReason::missing_mapping;
        return outcome;
    }
    const double position_seconds = static_cast<double>(snapshot.position_ms) / 1000.0;
    if (position_seconds < cue.start_seconds || position_seconds >= cue.end_seconds) {
        outcome.reason = TimelineHiddenReason::no_cue;
        return outcome;
    }
    // #7 only drives the default translated bottom subtitle. Display-mode
    // policy and bilingual fallback belong to #18.
    if (cue.translated_text.empty() || !has_valid_text(cue.translated_text)) {
        outcome.reason = TimelineHiddenReason::no_display_text;
        return outcome;
    }
    outcome.shown = true;
    outcome.reason = TimelineHiddenReason::none;
    outcome.cue_id = cue.cue_id;
    outcome.text = cue.translated_text;
    return outcome;
}

}  // namespace

struct TimelineRuntime::Impl {
    resources::ExpectedIdentity expected;
    std::function<resources::QueryResult(const std::string&, double)> query;
    TimelineScenePort scenes;
    hud::HudScene template_scene;
    std::thread worker;

    mutable std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable applied;
    std::optional<PlaybackSnapshot> pending;
    std::uint64_t submitted_generation = 0;
    std::uint64_t handled_generation = 0;
    TimelineStatus status;
    hud::HudScene current;
    bool stop = false;

    void run() noexcept {
        for (;;) {
            std::optional<PlaybackSnapshot> snapshot;
            std::uint64_t generation = 0;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [this]() { return stop || pending.has_value(); });
                if (stop) {
                    break;
                }
                snapshot = pending;
                pending.reset();
                generation = submitted_generation;
            }

            QueryOutcome outcome = evaluate_snapshot(expected, *snapshot, query);

            {
                std::lock_guard lock(mutex);
                if (stop || generation != submitted_generation) {
                    // A newer playback snapshot was submitted while this
                    // query was in flight. Its result must not reach the HUD.
                    continue;
                }
            }

            hud::HudScene next = outcome.shown
                ? visible_scene(template_scene, outcome.text)
                : hidden_scene(template_scene);
            bool accepted = false;
            try {
                accepted = scenes.publish ? scenes.publish(next) : false;
            } catch (...) {
                accepted = false;
            }

            {
                std::lock_guard lock(mutex);
                if (stop || generation != submitted_generation) {
                    continue;
                }
                handled_generation = generation;
                if (!accepted) {
                    outcome.shown = false;
                    outcome.reason = TimelineHiddenReason::scene_rejected;
                    next = hidden_scene(template_scene);
                }
                current = next;
                status.generation = generation;
                status.applied_generation = generation;
                status.hidden_reason = outcome.reason;
                status.audio_id = snapshot->audio_id;
                status.cue_id = outcome.cue_id;
                applied.notify_all();
            }
        }

        const hud::HudScene cleared = hidden_scene(template_scene);
        bool accepted = false;
        try {
            accepted = scenes.publish ? scenes.publish(cleared) : false;
        } catch (...) {
            accepted = false;
        }
        (void)accepted;
        std::lock_guard lock(mutex);
        const std::uint64_t final_generation = submitted_generation;
        handled_generation = final_generation;
        status.generation = final_generation;
        status.applied_generation = final_generation;
        status.hidden_reason = TimelineHiddenReason::stopped;
        status.cue_id.clear();
        current = cleared;
        applied.notify_all();
    }
};

TimelineRuntime::TimelineRuntime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

TimelineRuntime::~TimelineRuntime() {
    if (impl_) {
        request_stop();
    }
}

namespace {

bool valid_query_and_scene(
    const std::function<resources::QueryResult(const std::string&, double)>& query,
    const TimelineScenePort& scenes,
    const hud::HudScene& template_scene) {
    return query && scenes.publish && !template_scene.font_path.empty() &&
           !template_scene.expected_family.empty() &&
           template_scene.spacing_percent >= -50 && template_scene.spacing_percent <= 0;
}

}  // namespace

TimelineStartError TimelineRuntime::start(
    const resources::ExpectedIdentity& expected,
    const resources::SubtitlePack& pack,
    hud::HudOverlay& overlay,
    const hud::HudScene& template_scene,
    std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    TimelineScenePort scenes;
    scenes.publish = [&overlay](const hud::HudScene& scene) {
        return overlay.set_scene(scene);
    };
    std::function<resources::QueryResult(const std::string&, double)> query =
        [&pack](const std::string& audio_id, double seconds) {
            resources::QueryResult result;
            const resources::ResourceError error = pack.query_at_time(audio_id, seconds, result);
            if (error != resources::ResourceError::none) {
                result.error = error;
                result.cue.reset();
            }
            return result;
        };
    if (!valid_query_and_scene(query, scenes, template_scene)) {
        return TimelineStartError::invalid_argument;
    }
    auto impl = std::make_unique<Impl>();
    impl->expected = expected;
    impl->query = std::move(query);
    impl->scenes = std::move(scenes);
    impl->template_scene = template_scene;
    impl->current = hidden_scene(template_scene);
    impl->status.hidden_reason = TimelineHiddenReason::no_playback_provider;
    if (!impl->scenes.publish(impl->current)) {
        return TimelineStartError::scene_rejected;
    }
    try {
        impl->worker = std::thread([raw = impl.get()]() { raw->run(); });
    } catch (...) {
        return TimelineStartError::worker_failed;
    }
    if (!impl->worker.joinable()) {
        return TimelineStartError::worker_failed;
    }
    out.reset(new TimelineRuntime(std::move(impl)));
    return TimelineStartError::none;
}

TimelineStartError TimelineRuntime::start(
    const resources::ExpectedIdentity& expected,
    TimelineQueryPort query,
    TimelineScenePort scenes,
    const hud::HudScene& template_scene,
    std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    if (!valid_query_and_scene(query.query_at_seconds, scenes, template_scene)) {
        return TimelineStartError::invalid_argument;
    }
    auto impl = std::make_unique<Impl>();
    impl->expected = expected;
    impl->query = std::move(query.query_at_seconds);
    impl->scenes = std::move(scenes);
    impl->template_scene = template_scene;
    impl->current = hidden_scene(template_scene);
    impl->status.hidden_reason = TimelineHiddenReason::no_playback_provider;
    if (!impl->scenes.publish(impl->current)) {
        return TimelineStartError::scene_rejected;
    }
    try {
        impl->worker = std::thread([raw = impl.get()]() { raw->run(); });
    } catch (...) {
        return TimelineStartError::worker_failed;
    }
    if (!impl->worker.joinable()) {
        return TimelineStartError::worker_failed;
    }
    out.reset(new TimelineRuntime(std::move(impl)));
    return TimelineStartError::none;
}

void TimelineRuntime::submit_playback(PlaybackSnapshot snapshot) noexcept {
    if (!impl_) {
        return;
    }
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stop) {
            return;
        }
        impl_->pending = std::move(snapshot);
        ++impl_->submitted_generation;
        impl_->status.generation = impl_->submitted_generation;
        impl_->wake.notify_one();
    } catch (...) {
    }
}

TimelineStatus TimelineRuntime::status() const {
    if (!impl_) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

hud::HudScene TimelineRuntime::current_scene() const {
    if (!impl_) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->current;
}

bool TimelineRuntime::wait_until_applied(std::uint32_t timeout_ms) const noexcept {
    if (!impl_) {
        return false;
    }
    try {
        std::unique_lock lock(impl_->mutex);
        const std::uint64_t wanted = impl_->submitted_generation;
        return impl_->applied.wait_for(
            lock,
            std::chrono::milliseconds(timeout_ms),
            [this, wanted]() {
                return impl_->handled_generation >= wanted;
            });
    } catch (...) {
        return false;
    }
}

void TimelineRuntime::request_stop() noexcept {
    if (!impl_) {
        return;
    }
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stop) {
            return;
        }
        impl_->stop = true;
        impl_->pending.reset();
        impl_->wake.notify_all();
        impl_->applied.notify_all();
    }
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

}  // namespace leonidaradio::timeline
