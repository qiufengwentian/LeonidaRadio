#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <utility>

namespace leonidaradio::timeline {
namespace {

constexpr DWORD kObservationIntervalMs = 5;
constexpr int kMaxTransitionAttempts = 4;
constexpr auto kObservationConfirmTimeout = std::chrono::milliseconds(150);

// A background worker executes code from the DLL or ASI that contains this
// translation unit. Keep that module mapped until the worker has completely
// left module code. Executables have no unload transition, so tests linked
// directly into an EXE do not need an extra loader reference.
bool acquire_worker_module(HMODULE& pinned_module) noexcept {
    pinned_module = nullptr;
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&acquire_worker_module),
            &owner) ||
        owner == nullptr) {
        return false;
    }
    if (owner == GetModuleHandleW(nullptr)) {
        return true;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&acquire_worker_module),
            &pinned) ||
        pinned == nullptr) {
        return false;
    }
    pinned_module = pinned;
    return true;
}

std::wstring utf16_from_utf8(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), size) <= 0) return {};
    return output;
}

bool has_valid_text(const std::string& text) { return !utf16_from_utf8(text).empty(); }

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

bool same_scene(const hud::HudScene& left, const hud::HudScene& right) {
    if (left.font_path != right.font_path || left.expected_family != right.expected_family ||
        left.spacing_percent != right.spacing_percent || left.visible != right.visible ||
        left.lines.size() != right.lines.size()) return false;
    for (std::size_t i = 0; i < left.lines.size(); ++i) {
        const auto& a = left.lines[i];
        const auto& b = right.lines[i];
        if (a.text != b.text || a.design_font_size != b.design_font_size ||
            a.design_center_x != b.design_center_x || a.design_baseline_y != b.design_baseline_y ||
            a.color != b.color || a.opacity != b.opacity) return false;
    }
    return true;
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
        case ResourceError::none: return TimelineHiddenReason::none;
        case ResourceError::audio_revision_mismatch:
        case ResourceError::resource_mismatch: return TimelineHiddenReason::revision_mismatch;
        case ResourceError::identity_mismatch: return TimelineHiddenReason::identity_mismatch;
        case ResourceError::identity_unavailable: return TimelineHiddenReason::missing_mapping;
        case ResourceError::open_failed:
        case ResourceError::invalid_schema:
        case ResourceError::query_failed:
        case ResourceError::language_mismatch: return TimelineHiddenReason::query_failed;
    }
    return TimelineHiddenReason::query_failed;
}

TimelineHiddenReason snapshot_rejection(const PlaybackSnapshot& snapshot) {
    if (!snapshot.playing) return TimelineHiddenReason::not_playing;
    if (snapshot.position_ms < 0) return TimelineHiddenReason::invalid_position;
    if (snapshot.audio_revision.empty()) return TimelineHiddenReason::missing_mapping;
    if (snapshot.audio_id.empty() || !has_valid_text(snapshot.audio_id)) return TimelineHiddenReason::missing_mapping;
    return TimelineHiddenReason::none;
}

QueryOutcome evaluate_snapshot(const resources::ExpectedIdentity& expected,
    const PlaybackSnapshot& snapshot,
    const std::function<resources::QueryResult(const std::string&, double)>& query) {
    QueryOutcome outcome;
    const auto rejection = snapshot_rejection(snapshot);
    if (rejection != TimelineHiddenReason::none) { outcome.reason = rejection; return outcome; }
    if (snapshot.audio_revision != expected.audio_revision) { outcome.reason = TimelineHiddenReason::revision_mismatch; return outcome; }
    resources::QueryResult result;
    try { result = query(snapshot.audio_id, static_cast<double>(snapshot.position_ms) / 1000.0); }
    catch (...) { outcome.reason = TimelineHiddenReason::query_failed; return outcome; }
    if (result.error != resources::ResourceError::none) { outcome.reason = map_resource_error(result.error); return outcome; }
    if (!result.cue.has_value()) { outcome.reason = TimelineHiddenReason::no_cue; return outcome; }
    const auto& cue = *result.cue;
    if (cue.audio_id != snapshot.audio_id) {
        outcome.reason = TimelineHiddenReason::identity_mismatch;
        return outcome;
    }
    // Six-column packs without catalog identity can return text and timing but
    // no trusted cue identity; such a match must not be displayed as confirmed.
    if (cue.cue_id.empty() || !cue.source_rev.has_value() || *cue.source_rev < 1) {
        outcome.reason = TimelineHiddenReason::missing_mapping;
        return outcome;
    }
    const double position_seconds = static_cast<double>(snapshot.position_ms) / 1000.0;
    if (position_seconds < cue.start_seconds || position_seconds >= cue.end_seconds) {
        outcome.reason = TimelineHiddenReason::no_cue;
        return outcome;
    }
    // #7 only drives the default translated bottom subtitle. Display-mode policy
    // and bilingual fallback belong to #18.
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

struct OverlayBridge {
    std::shared_ptr<hud::HudOverlay> overlay;
    hud::HudScene template_scene;
    hud::HudScene last_scene;
    std::uint64_t expected_revision = 0;
    bool initialized = false;

    void initialize() {
        expected_revision = overlay != nullptr ? overlay->diagnostics().scene_revision : 0;
        last_scene = template_scene;
        initialized = true;
    }

    bool publish(const hud::HudScene& scene) {
        if (!initialized || overlay == nullptr) return false;
        const bool changed = !same_scene(last_scene, scene);
        if (!overlay->set_scene(scene)) return false;
        if (changed) {
            ++expected_revision;
            last_scene = scene;
        }
        return true;
    }

    TimelinePresentationObservation observe() const {
        TimelinePresentationObservation observation;
        if (!initialized || overlay == nullptr) return observation;
        const hud::HudOverlayDiagnostics d = overlay->diagnostics();
        if (!d.running) { observation.observed = true; observation.unavailable = true; return observation; }
        if (d.scene_revision < expected_revision) return observation;
        if (!last_scene.visible) {
            if (!d.visible) {
                observation.observed = true;
            }
            return observation;
        }
        if (d.visible && d.last_error.empty()) {
            observation.observed = true;
            observation.visible = true;
            return observation;
        }
        if (d.last_error.empty()) return observation;
        const bool glyph_failure = d.last_error.find("glyph") != std::string::npos;
        observation.observed = true;
        observation.missing_glyph = glyph_failure;
        observation.unavailable = !glyph_failure;
        return observation;
    }
};

}  // namespace

struct TimelineRuntime::Impl {
    struct QueryTask {
        Impl* impl = nullptr;
        PlaybackSnapshot snapshot;
        std::uint64_t generation = 0;
        HMODULE module = nullptr;
    };

    resources::ExpectedIdentity expected;
    std::function<resources::QueryResult(const std::string&, double)> query;
    TimelineScenePort scenes;
    hud::HudScene template_scene;
    std::shared_ptr<hud::HudOverlay> overlay_owner;
    std::shared_ptr<OverlayBridge> bridge;

    std::atomic<std::uint32_t> references{1};
    mutable std::mutex mutex;
    std::mutex publish_mutex;
    std::condition_variable wake;
    std::condition_variable applied;
    std::optional<PlaybackSnapshot> pending;
    std::uint64_t submitted_generation = 0;
    std::uint64_t handled_generation = 0;
    std::uint64_t applied_generation = 0;
    std::uint64_t observed_generation = 0;
    bool retry_clear_pending = false;
    std::uint64_t retry_clear_generation = 0;
    TimelineHiddenReason retry_clear_reason = TimelineHiddenReason::scene_rejected;
    bool retry_clear_is_applied = false;
    std::string retry_audio_id;
    int retry_clear_attempts = 0;
    bool stop = false;
    bool final_clear_done = false;
    HMODULE coordinator_module = nullptr;
    TimelineStatus status;
    hud::HudScene current;

    void add_reference() noexcept { references.fetch_add(1, std::memory_order_relaxed); }
    void release() noexcept { if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }

    bool is_current(std::uint64_t generation) const {
        std::lock_guard lock(mutex);
        return !stop && generation == submitted_generation;
    }

    std::uint64_t presentation_settled_generation() const noexcept {
        return status.presentation_observed ? status.presented_generation : 0;
    }

    TimelinePresentationObservation sample_presentation() const noexcept {
        try {
            if (bridge) return bridge->observe();
            if (scenes.observe) return scenes.observe();
        } catch (...) {}
        return {};
    }

    void poll_presentation() noexcept {
        try {
            std::unique_lock<std::mutex> publish_lock(publish_mutex);
            std::uint64_t generation = 0;
            bool expected_visible = false;
            {
                std::lock_guard lock(mutex);
                if (stop || applied_generation == 0 || observed_generation >= applied_generation) return;
                generation = applied_generation;
                expected_visible = status.accepted_visible;
            }
            const auto observation = sample_presentation();
            if (!observation.observed) return;
            std::lock_guard lock(mutex);
            if (stop || generation != applied_generation || generation != submitted_generation) return;
            if (!expected_visible) {
                if (observation.visible || observation.unavailable || observation.missing_glyph) return;
                observed_generation = generation;
                status.presented_generation = generation;
                status.presentation_observed = true;
                status.presented_visible = false;
                applied.notify_all();
                return;
            }
            if (observation.visible && !observation.unavailable && !observation.missing_glyph) {
                observed_generation = generation;
                status.presented_generation = generation;
                status.presentation_observed = true;
                status.presented_visible = true;
                status.hidden_reason = TimelineHiddenReason::none;
            } else if (observation.missing_glyph || observation.unavailable) {
                observed_generation = generation;
                status.presented_generation = generation;
                status.presentation_observed = true;
                status.presented_visible = false;
                status.hidden_reason = observation.missing_glyph
                    ? TimelineHiddenReason::missing_glyph
                    : TimelineHiddenReason::presentation_unavailable;
                applied.notify_all();
            } else {
                return;
            }
            applied.notify_all();
        } catch (...) {
        }
    }

    bool call_publish(const hud::HudScene& scene) noexcept {
        try {
            if (bridge) return bridge->publish(scene);
            return scenes.publish ? scenes.publish(scene) : false;
        } catch (...) { return false; }
    }

    void schedule_clear_retry_locked(
        std::uint64_t generation,
        TimelineHiddenReason reason,
        bool is_applied,
        std::string audio_id,
        bool immediately_cleared) noexcept {
        handled_generation = std::max(handled_generation, generation);
        status.generation = submitted_generation;
        status.handled_generation = handled_generation;
        status.audio_id = std::move(audio_id);
        status.hidden_reason = TimelineHiddenReason::scene_rejected;
        status.accepted_visible = false;
        status.cue_id.clear();
        status.presentation_observed = false;
        status.presented_visible = false;
        status.presented_generation = 0;
        observed_generation = 0;
        retry_clear_pending = !immediately_cleared;
        retry_clear_attempts = immediately_cleared ? 0 : retry_clear_attempts + 1;
        retry_clear_generation = generation;
        retry_clear_reason = reason;
        retry_clear_is_applied = is_applied;
        retry_audio_id = status.audio_id;
        if (immediately_cleared) {
            current = hidden_scene(template_scene);
        }
        applied.notify_all();
    }

    void publish_outcome(std::uint64_t generation, const QueryOutcome& outcome, const std::string& audio_id) noexcept {
        try {
            hud::HudScene next = outcome.shown ? visible_scene(template_scene, outcome.text) : hidden_scene(template_scene);
            std::unique_lock<std::mutex> publish_lock(publish_mutex);
            {
                std::lock_guard lock(mutex);
                if (stop || generation != submitted_generation) return;
            }
            const bool accepted = call_publish(next);
            bool superseded = false;
            bool newer_pending = false;
            {
                std::lock_guard lock(mutex);
                superseded = stop || generation != submitted_generation;
                newer_pending = pending.has_value();
            }
            if (superseded || newer_pending) {
                if (accepted) {
                    const hud::HudScene cleared = hidden_scene(template_scene);
                    const bool cleared_now = call_publish(cleared);
                    std::lock_guard lock(mutex);
                    if (cleared_now) {
                        retry_clear_attempts = 0;
                        current = cleared;
                        status.accepted_visible = false;
                        status.cue_id.clear();
                    } else if (!stop) {
                        retry_clear_pending = true;
                        retry_clear_generation = generation;
                        retry_clear_reason = TimelineHiddenReason::scene_rejected;
                        retry_clear_is_applied = false;
                        retry_audio_id.clear();
                    }
                }
                return;
            }
            if (accepted) {
                bool stale = false;
                {
                    std::lock_guard lock(mutex);
                    stale = stop || generation != submitted_generation;
                    if (!stale) {
                        retry_clear_pending = false;
                        handled_generation = std::max(handled_generation, generation);
                        status.generation = generation;
                        status.handled_generation = handled_generation;
                        status.audio_id = audio_id;
                        applied_generation = generation;
                        status.applied_generation = generation;
                        status.hidden_reason = outcome.reason;
                        status.accepted_visible = outcome.shown;
                        status.cue_id = outcome.shown ? outcome.cue_id : std::string{};
                        status.presentation_observed = false;
                        status.presented_generation = 0;
                        status.presented_visible = false;
                        status.stop_requested = false;
                        observed_generation = 0;
                        current = next;
                        applied.notify_all();
                    }
                }
                if (!stale && (scenes.observe || bridge)) {
                    publish_lock.unlock();
                    poll_presentation();
                }
            } else {
                bool cleared_now = false;
                if (next.visible) {
                    cleared_now = call_publish(hidden_scene(template_scene));
                }
                std::lock_guard lock(mutex);
                bool still_current = !stop && generation == submitted_generation && !pending.has_value();
                if (cleared_now && status.accepted_visible) {
                    current = hidden_scene(template_scene);
                    status.accepted_visible = false;
                    status.cue_id.clear();
                    status.presentation_observed = false;
                    status.presented_generation = 0;
                    status.presented_visible = false;
                    observed_generation = 0;
                }
                if (still_current) {
                    schedule_clear_retry_locked(
                        generation,
                        outcome.shown ? TimelineHiddenReason::scene_rejected : outcome.reason,
                        !outcome.shown,
                        audio_id,
                        cleared_now);
                } else {
                    retry_clear_pending = !cleared_now;
                    retry_clear_generation = generation;
                    retry_clear_reason = TimelineHiddenReason::scene_rejected;
                    retry_clear_is_applied = false;
                    retry_audio_id.clear();
                }
            }
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                if (!stop && generation == submitted_generation && !pending.has_value()) {
                    schedule_clear_retry_locked(
                        generation,
                        TimelineHiddenReason::scene_rejected,
                        false,
                        {},
                        false);
                }
            } catch (...) {}
        }
    }

    void retry_pending_clear() noexcept {
        std::unique_lock<std::mutex> publish_lock(publish_mutex);
        try {
            std::uint64_t generation = 0;
            TimelineHiddenReason reason = TimelineHiddenReason::scene_rejected;
            bool is_applied = false;
            std::string audio_id;
            {
                std::lock_guard lock(mutex);
                if (!retry_clear_pending || stop || retry_clear_generation != submitted_generation) return;
                if (retry_clear_attempts >= kMaxTransitionAttempts) return;
                generation = retry_clear_generation;
                reason = retry_clear_reason;
                is_applied = retry_clear_is_applied;
                audio_id = retry_audio_id;
            }
            {
                std::lock_guard lock(mutex);
                if (stop || !retry_clear_pending || generation != submitted_generation) return;
                ++retry_clear_attempts;
            }
            const hud::HudScene cleared = hidden_scene(template_scene);
            const bool cleared_now = call_publish(cleared);
            {
                std::lock_guard lock(mutex);
                if (stop && cleared_now) return;
                if (!cleared_now) {
                    if (generation == submitted_generation) {
                        status.hidden_reason = TimelineHiddenReason::scene_rejected;
                    }
                    if (generation == submitted_generation &&
                        retry_clear_attempts >= kMaxTransitionAttempts) {
                        retry_clear_pending = false;
                    }
                    applied.notify_all();
                    return;
                }
                current = cleared;
                status.accepted_visible = false;
                status.cue_id.clear();
                status.presentation_observed = false;
                status.presented_generation = 0;
                status.presented_visible = false;
                observed_generation = 0;
                if (generation == submitted_generation && !pending.has_value()) {
                    retry_clear_pending = false;
                    retry_clear_attempts = 0;
                    handled_generation = std::max(handled_generation, generation);
                    status.generation = generation;
                    status.handled_generation = handled_generation;
                    status.audio_id = audio_id;
                    if (is_applied) {
                        applied_generation = generation;
                        status.applied_generation = generation;
                        status.hidden_reason = reason;
                    } else {
                        status.hidden_reason = TimelineHiddenReason::scene_rejected;
                    }
                } else {
                    retry_clear_pending = false;
                    retry_clear_attempts = 0;
                }
                applied.notify_all();
            }
            publish_lock.unlock();
            if ((scenes.observe || bridge) && generation == submitted_generation && !pending.has_value()) {
                poll_presentation();
            }
        } catch (...) {
            if (publish_lock.owns_lock()) publish_lock.unlock();
        }
    }

    static DWORD WINAPI query_entry(void* raw) noexcept {
        std::unique_ptr<QueryTask> task(static_cast<QueryTask*>(raw));
        Impl* impl = task->impl;
        const auto generation = task->generation;
        const HMODULE module = task->module;
        // All objects with nontrivial destructors live inside this nested scope.
        // The final module-pinned worker must not run CRT destructors after
        // releasing the DLL.
        {
            std::string audio_id;
            QueryOutcome outcome;
            try {
                audio_id = task->snapshot.audio_id;
                outcome = evaluate_snapshot(impl->expected, task->snapshot, impl->query);
            }
            catch (...) { outcome.reason = TimelineHiddenReason::query_failed; }
            task.reset();
            try {
                if (impl->is_current(generation)) {
                    impl->publish_outcome(generation, outcome, audio_id);
                }
            } catch (...) {}
        }
        impl->release();
        if (module != nullptr) FreeLibraryAndExitThread(module, 0);
        return 0;
    }

    void start_query(PlaybackSnapshot snapshot, std::uint64_t generation) noexcept {
        HMODULE module = nullptr;
        if (!acquire_worker_module(module)) {
            publish_outcome(generation, QueryOutcome{false, TimelineHiddenReason::query_failed, {}, {}}, {});
            return;
        }
        auto* task = new (std::nothrow) QueryTask{this, std::move(snapshot), generation, module};
        if (task == nullptr) {
            if (module != nullptr) FreeLibrary(module);
            publish_outcome(generation, QueryOutcome{false, TimelineHiddenReason::query_failed, {}, {}}, {});
            return;
        }
        add_reference();
        const HANDLE thread = CreateThread(nullptr, 0, &query_entry, task, 0, nullptr);
        if (thread == nullptr) {
            if (module != nullptr) FreeLibrary(module);
            delete task;
            release();
            publish_outcome(generation, QueryOutcome{false, TimelineHiddenReason::query_failed, {}, {}}, {});
            return;
        }
        CloseHandle(thread);
    }

    void run_coordinator_impl() noexcept {
        try {
            for (;;) {
                std::optional<PlaybackSnapshot> snapshot;
                std::uint64_t generation = 0;
                {
                    std::unique_lock lock(mutex);
                    wake.wait_for(lock, std::chrono::milliseconds(kObservationIntervalMs), [this]() {
                        return stop || pending.has_value();
                    });
                    if (stop) break;
                    if (pending.has_value()) {
                        snapshot = std::move(pending);
                        pending.reset();
                        generation = submitted_generation;
                    }
                }
                if (snapshot.has_value()) {
                    {
                        std::lock_guard lock(mutex);
                        retry_clear_pending = false;
                        retry_clear_attempts = 0;
                    }
                    bool clear_needed = false;
                    {
                        std::lock_guard lock(mutex);
                        clear_needed = current.visible &&
                            (snapshot->audio_id != status.audio_id ||
                             snapshot->audio_revision != expected.audio_revision ||
                             !snapshot->playing || snapshot->position_ms < 0);
                    }
                    bool clear_accepted = false;
                    if (clear_needed) {
                        std::unique_lock<std::mutex> publish_lock(publish_mutex);
                        clear_accepted = call_publish(hidden_scene(template_scene));
                    }
                    if (clear_needed && clear_accepted) {
                        {
                            std::lock_guard lock(mutex);
                            current = hidden_scene(template_scene);
                            status.accepted_visible = false;
                            status.presentation_observed = false;
                            status.presented_visible = false;
                            status.presented_generation = 0;
                            observed_generation = 0;
                            applied.notify_all();
                        }
                        poll_presentation();
                    }
                    start_query(std::move(*snapshot), generation);
                } else {
                    retry_pending_clear();
                    poll_presentation();
                }
            }
            const hud::HudScene cleared = hidden_scene(template_scene);
            bool any_clear_accepted = false;
            for (int attempt = 0; attempt < kMaxTransitionAttempts; ++attempt) {
                bool accept_stop_clear = false;
                {
                    std::lock_guard lock(mutex);
                    accept_stop_clear = stop;
                }
                if (!accept_stop_clear) break;
                bool clear_accepted = false;
                {
                    std::unique_lock<std::mutex> publish_lock(publish_mutex);
                    clear_accepted = call_publish(cleared);
                }
                if (clear_accepted) {
                    any_clear_accepted = true;
                    bool confirmed_hidden = true;
                    const auto deadline = std::chrono::steady_clock::now() + kObservationConfirmTimeout;
                    if (scenes.observe || bridge) {
                        confirmed_hidden = false;
                        while (!confirmed_hidden && std::chrono::steady_clock::now() < deadline) {
                            const auto observation = sample_presentation();
                            if (observation.observed) {
                                confirmed_hidden = !observation.visible && !observation.unavailable &&
                                                   !observation.missing_glyph;
                                if (!confirmed_hidden) break;
                            }
                            if (!confirmed_hidden) Sleep(kObservationIntervalMs);
                        }
                    }
                    if (confirmed_hidden) {
                        std::lock_guard lock(mutex);
                        const auto final_generation = submitted_generation;
                        handled_generation = std::max(handled_generation, final_generation);
                        status.generation = final_generation;
                        status.handled_generation = handled_generation;
                        status.hidden_reason = TimelineHiddenReason::stopped;
                        status.cue_id.clear();
                        status.stop_requested = true;
                        status.accepted_visible = false;
                        status.presentation_observed = true;
                        status.presented_visible = false;
                        status.presented_generation = final_generation;
                        observed_generation = final_generation;
                        retry_clear_pending = false;
                        current = cleared;
                        final_clear_done = true;
                        applied.notify_all();
                        return;
                    }
                }
                Sleep(kObservationIntervalMs);
            }
            std::lock_guard lock(mutex);
            const auto final_generation = submitted_generation;
            status.generation = final_generation;
            status.hidden_reason = any_clear_accepted
                ? TimelineHiddenReason::presentation_unavailable
                : TimelineHiddenReason::scene_rejected;
            status.cue_id.clear();
            status.stop_requested = true;
            status.accepted_visible = false;
            status.presentation_observed = false;
            status.presented_visible = false;
            retry_clear_pending = false;
            final_clear_done = true;
            applied.notify_all();
        } catch (...) {
            {
                std::lock_guard lock(mutex);
                status.hidden_reason = TimelineHiddenReason::presentation_unavailable;
                status.stop_requested = true;
                status.accepted_visible = false;
                status.presentation_observed = false;
                status.presented_visible = false;
                final_clear_done = true;
                applied.notify_all();
            }
        }
    }

    static DWORD WINAPI coordinator_entry(void* raw) noexcept {
        auto* self = static_cast<Impl*>(raw);
        const HMODULE module = self->coordinator_module;
        self->run_coordinator_impl();
        self->release();
        if (module != nullptr) FreeLibraryAndExitThread(module, 0);
        return 0;
    }

    bool start_coordinator() noexcept {
        HMODULE module = nullptr;
        if (!acquire_worker_module(module)) {
            return false;
        }
        add_reference();
        coordinator_module = module;
        const HANDLE thread = CreateThread(nullptr, 0, &coordinator_entry, this, 0, nullptr);
        if (thread == nullptr) {
            coordinator_module = nullptr;
            release();
            if (module != nullptr) FreeLibrary(module);
            return false;
        }
        CloseHandle(thread);
        return true;
    }
};

TimelineRuntime::TimelineRuntime(Impl* impl) noexcept : impl_(impl) {}

TimelineRuntime::~TimelineRuntime() {
    request_stop();
    if (impl_ != nullptr) {
        impl_->release();
        impl_ = nullptr;
    }
}

namespace {
bool valid_query_and_scene(const std::function<resources::QueryResult(const std::string&, double)>& query,
    const TimelineScenePort& scenes, const hud::HudScene& template_scene) {
    return query && scenes.publish && !template_scene.font_path.empty() && !template_scene.expected_family.empty() &&
           template_scene.spacing_percent >= -50 && template_scene.spacing_percent <= 0;
}
}  // namespace

TimelineStartError TimelineRuntime::launch(
    std::unique_ptr<Impl>& impl, std::unique_ptr<TimelineRuntime>& out) noexcept {
    impl->current = hidden_scene(impl->template_scene);
    impl->status.hidden_reason = TimelineHiddenReason::no_playback_provider;
    if (!impl->call_publish(impl->current)) {
        impl.reset();
        return TimelineStartError::scene_rejected;
    }
    if (impl->bridge) {
        try { impl->poll_presentation(); } catch (...) {}
    }
    Impl* const raw = impl.release();
    if (!raw->start_coordinator()) {
        raw->release();
        return TimelineStartError::worker_failed;
    }
    auto runtime = std::unique_ptr<TimelineRuntime>(new (std::nothrow) TimelineRuntime(raw));
    if (!runtime) {
        {
            std::lock_guard lock(raw->mutex);
            raw->stop = true;
            raw->status.stop_requested = true;
            raw->wake.notify_all();
            raw->applied.notify_all();
        }
        raw->release();
        return TimelineStartError::worker_failed;
    }
    out = std::move(runtime);
    return TimelineStartError::none;
}
TimelineStartError TimelineRuntime::start(const resources::ExpectedIdentity& expected,
    std::shared_ptr<const resources::SubtitlePack> pack, std::shared_ptr<hud::HudOverlay> overlay,
    const hud::HudScene& template_scene, std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    if (!pack || !overlay || template_scene.font_path.empty() || template_scene.expected_family.empty() ||
        template_scene.spacing_percent < -50 || template_scene.spacing_percent > 0) {
        return TimelineStartError::invalid_argument;
    }
    std::unique_ptr<TimelineRuntime::Impl> impl;
    try {
        auto bridge = std::make_shared<OverlayBridge>();
        bridge->overlay = overlay;
        bridge->template_scene = template_scene;
        bridge->initialize();
        impl.reset(new TimelineRuntime::Impl());
        impl->expected = expected;
        impl->query = [pack = std::move(pack)](const std::string& audio_id, double seconds) {
            resources::QueryResult result;
            const auto error = pack->query_at_time(audio_id, seconds, result);
            if (error != resources::ResourceError::none) { result.error = error; result.cue.reset(); }
            return result;
        };
        impl->bridge = std::move(bridge);
        impl->overlay_owner = std::move(overlay);
        impl->template_scene = template_scene;
    } catch (...) { return TimelineStartError::worker_failed; }
    return launch(impl, out);
}

TimelineStartError TimelineRuntime::start(const resources::ExpectedIdentity& expected,
    TimelineQueryPort query, TimelineScenePort scenes, const hud::HudScene& template_scene,
    std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    if (!valid_query_and_scene(query.query_at_seconds, scenes, template_scene)) return TimelineStartError::invalid_argument;
    std::unique_ptr<TimelineRuntime::Impl> impl;
    try {
        impl.reset(new TimelineRuntime::Impl());
        impl->expected = expected;
        impl->query = std::move(query.query_at_seconds);
        impl->scenes = std::move(scenes);
        impl->template_scene = template_scene;
    } catch (...) { return TimelineStartError::worker_failed; }
    return launch(impl, out);
}

void TimelineRuntime::submit_playback(PlaybackSnapshot snapshot) noexcept {
    if (impl_ == nullptr) return;
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stop) return;
        impl_->pending = std::move(snapshot);
        ++impl_->submitted_generation;
        impl_->status.generation = impl_->submitted_generation;
        impl_->status.hidden_reason = TimelineHiddenReason::no_playback;
        impl_->status.presentation_observed = false;
        impl_->status.presented_visible = false;
        impl_->status.presented_generation = 0;
        impl_->status.accepted_visible = false;
        impl_->status.cue_id.clear();
        impl_->observed_generation = 0;
        impl_->wake.notify_one();
        impl_->applied.notify_all();
    } catch (...) {}
}

TimelineStatus TimelineRuntime::status() const {
    if (impl_ == nullptr) return {};
    std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

hud::HudScene TimelineRuntime::current_scene() const {
    if (impl_ == nullptr) return {};
    std::lock_guard lock(impl_->mutex);
    return impl_->current;
}

bool TimelineRuntime::wait_until_applied(std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return !impl_->stop;
        impl_->applied.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this, wanted]() {
            return impl_->handled_generation >= wanted || impl_->stop;
        });
        return impl_->applied_generation >= wanted;
    } catch (...) { return false; }
}

bool TimelineRuntime::wait_until_settled(std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return !impl_->stop;
        return impl_->applied.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this, wanted]() {
            return impl_->handled_generation >= wanted || impl_->stop;
        });
    } catch (...) { return false; }
}

bool TimelineRuntime::wait_until_presented(std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return false;
        return impl_->applied.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this, wanted]() {
        return impl_->observed_generation >= wanted ||
                   (impl_->handled_generation >= wanted && impl_->applied_generation < wanted) ||
                   impl_->stop;
        }) && impl_->observed_generation >= wanted;
    } catch (...) { return false; }
}

bool TimelineRuntime::wait_until_stopped(std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        return impl_->applied.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this]() {
            return impl_->final_clear_done;
        });
    } catch (...) { return false; }
}

void TimelineRuntime::request_stop() noexcept {
    if (impl_ == nullptr) return;
    std::lock_guard lock(impl_->mutex);
    if (impl_->stop) return;
    impl_->stop = true;
    impl_->pending.reset();
    impl_->status.stop_requested = true;
    impl_->wake.notify_all();
    impl_->applied.notify_all();
}

}  // namespace leonidaradio::timeline
