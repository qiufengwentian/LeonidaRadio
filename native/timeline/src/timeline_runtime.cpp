#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <windows.h>

#include <algorithm>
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
constexpr auto kClearRetryInterval = std::chrono::milliseconds(100);
constexpr int kMaxTransitionAttempts = 4;
constexpr auto kStopObservationTimeout = std::chrono::milliseconds(150);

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
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
            output.data(), size) <= 0) {
        return {};
    }
    return output;
}

bool has_valid_text(const std::string& text) {
    return !utf16_from_utf8(text).empty();
}

bool is_unicode_space(std::uint32_t codepoint) noexcept {
    return (codepoint >= 0x09u && codepoint <= 0x0Du) || codepoint == 0x20u ||
           codepoint == 0x85u || codepoint == 0xA0u || codepoint == 0x1680u ||
           (codepoint >= 0x2000u && codepoint <= 0x200Au) ||
           codepoint == 0x2028u || codepoint == 0x2029u ||
           codepoint == 0x202Fu || codepoint == 0x205Fu ||
           codepoint == 0x3000u || codepoint == 0xFEFFu;
}

bool is_blank(const std::string& text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[index]);
        std::uint32_t codepoint = 0;
        std::size_t length = 0;
        if (first < 0x80u) {
            codepoint = first;
            length = 1;
        } else if ((first & 0xE0u) == 0xC0u && index + 1 < text.size()) {
            codepoint = first & 0x1Fu;
            length = 2;
        } else if ((first & 0xF0u) == 0xE0u && index + 2 < text.size()) {
            codepoint = first & 0x0Fu;
            length = 3;
        } else if ((first & 0xF8u) == 0xF0u && index + 3 < text.size()) {
            codepoint = first & 0x07u;
            length = 4;
        } else {
            return false;
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const unsigned char continuation =
                static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xC0u) != 0x80u) return false;
            codepoint = (codepoint << 6) | (continuation & 0x3Fu);
        }
        if (!is_unicode_space(codepoint)) return false;
        index += length;
    }
    return true;
}

hud::HudScene hidden_scene(const hud::HudScene& template_scene) {
    hud::HudScene scene = template_scene;
    scene.visible = false;
    scene.lines.clear();
    return scene;
}

hud::HudScene visible_scene(
    const hud::HudScene& template_scene,
    const TimelineCaption& caption) {
    hud::HudScene scene = template_scene;
    scene.visible = true;
    scene.lines.clear();
    hud::HudLineSpec line;
    line.text = caption.first_line;
    line.design_font_size = 25.0;
    line.design_center_x = 960.0;
    line.design_baseline_y = caption.bilingual ? 909.0 : 934.0;
    line.color = 0xFFFFFEF5u;
    line.opacity = 1.0;
    scene.lines.push_back(std::move(line));
    if (caption.bilingual) {
        hud::HudLineSpec second;
        second.text = caption.second_line;
        second.design_font_size = 18.0;
        second.design_center_x = 960.0;
        second.design_baseline_y = 940.0;
        second.color = 0xFFE8E7DFu;
        second.opacity = 0.78;
        scene.lines.push_back(std::move(second));
    }
    return scene;
}

bool same_scene(const hud::HudScene& left, const hud::HudScene& right) {
    if (left.font_path != right.font_path ||
        left.expected_family != right.expected_family ||
        left.spacing_percent != right.spacing_percent ||
        left.visible != right.visible ||
        left.lines.size() != right.lines.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.lines.size(); ++i) {
        const auto& a = left.lines[i];
        const auto& b = right.lines[i];
        if (a.text != b.text || a.design_font_size != b.design_font_size ||
            a.design_center_x != b.design_center_x ||
            a.design_baseline_y != b.design_baseline_y ||
            a.color != b.color || a.opacity != b.opacity) {
            return false;
        }
    }
    return true;
}

struct QueryOutcome {
    // True when a trusted raw cue matched the snapshot and timing. Display
    // policy is applied later from the cached raw cue so a policy update can
    // re-format without re-entering the query port.
    bool matched = false;
    TimelineHiddenReason reason = TimelineHiddenReason::no_playback;
    resources::SubtitleCue cue;
};

TimelineHiddenReason map_resource_error(resources::ResourceError error) {
    using resources::ResourceError;
    switch (error) {
        case ResourceError::none:
            return TimelineHiddenReason::none;
        case ResourceError::audio_revision_mismatch:
        case ResourceError::resource_mismatch:
            return TimelineHiddenReason::revision_mismatch;
        case ResourceError::identity_mismatch:
            return TimelineHiddenReason::identity_mismatch;
        case ResourceError::identity_unavailable:
            return TimelineHiddenReason::missing_mapping;
        case ResourceError::open_failed:
        case ResourceError::invalid_schema:
        case ResourceError::query_failed:
        case ResourceError::language_mismatch:
            return TimelineHiddenReason::query_failed;
    }
    return TimelineHiddenReason::query_failed;
}

TimelineHiddenReason snapshot_rejection(const PlaybackSnapshot& snapshot) {
    if (!snapshot.playing) return TimelineHiddenReason::not_playing;
    if (snapshot.position_ms < 0) return TimelineHiddenReason::invalid_position;
    if (snapshot.audio_revision.empty()) {
        return TimelineHiddenReason::missing_mapping;
    }
    if (snapshot.audio_id.empty() || !has_valid_text(snapshot.audio_id)) {
        return TimelineHiddenReason::missing_mapping;
    }
    return TimelineHiddenReason::none;
}

QueryOutcome evaluate_snapshot(
    const resources::ExpectedIdentity& expected,
    const PlaybackSnapshot& snapshot,
    const TimelineDisplayPolicy& policy,
    const std::function<resources::QueryResult(const std::string&, double)>& query,
    const std::function<resources::QueryResult(
        const std::string&,
        const std::string&,
        double,
        const TimelineDisplayPolicy&)>& policy_query) {
    QueryOutcome outcome;
    const auto rejection = snapshot_rejection(snapshot);
    if (rejection != TimelineHiddenReason::none) {
        outcome.reason = rejection;
        return outcome;
    }
    if (snapshot.audio_revision != expected.audio_revision) {
        outcome.reason = TimelineHiddenReason::revision_mismatch;
        return outcome;
    }
    resources::QueryResult result;
    try {
        const double position_seconds =
            static_cast<double>(snapshot.position_ms) / 1000.0;
        result = policy_query
            ? policy_query(
                  expected.resource_id, snapshot.audio_id,
                  position_seconds, policy)
            : query(snapshot.audio_id, position_seconds);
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
    const auto& cue = *result.cue;
    if (cue.audio_id != snapshot.audio_id) {
        outcome.reason = TimelineHiddenReason::identity_mismatch;
        return outcome;
    }
    // Six-column packs without catalog identity can return text and timing but
    // no trusted cue identity; such a match must not be displayed as confirmed.
    if (is_blank(cue.cue_id) || !cue.source_rev.has_value() ||
        *cue.source_rev < 1) {
        outcome.reason = TimelineHiddenReason::missing_mapping;
        return outcome;
    }
    const double position_seconds =
        static_cast<double>(snapshot.position_ms) / 1000.0;
    if (position_seconds < cue.start_seconds ||
        position_seconds >= cue.end_seconds) {
        outcome.reason = TimelineHiddenReason::no_cue;
        return outcome;
    }
    outcome.matched = true;
    outcome.reason = TimelineHiddenReason::none;
    outcome.cue = cue;
    return outcome;
}

TimelinePresentationObservation observe_overlay(
    const hud::HudOverlayDiagnostics& d,
    std::uint64_t expected_revision,
    bool expected_visible) noexcept {
    TimelinePresentationObservation observation;
    if (!d.running) {
        observation.observed = true;
        observation.unavailable = true;
        return observation;
    }
    if (d.scene_revision < expected_revision) return observation;
    if (!expected_visible) {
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
    const bool glyph_failure =
        d.last_error.find("glyph") != std::string::npos;
    observation.observed = true;
    observation.missing_glyph = glyph_failure;
    observation.unavailable = !glyph_failure;
    return observation;
}

struct OverlayBridge {
    mutable std::mutex state_mutex;
    std::shared_ptr<hud::HudOverlay> overlay;
    hud::HudScene template_scene;
    hud::HudScene last_scene;
    std::uint64_t expected_revision = 0;
    bool initialized = false;

    void initialize() {
        std::lock_guard state_lock(state_mutex);
        expected_revision =
            overlay != nullptr ? overlay->diagnostics().scene_revision : 0;
        last_scene = template_scene;
        initialized = true;
    }

    bool publish(
        const hud::HudScene& scene, hud::HudSceneCommitToken commit) {
        std::lock_guard state_lock(state_mutex);
        if (!initialized || overlay == nullptr) return false;
        const bool changed = !same_scene(last_scene, scene);
        if (!overlay->set_scene(scene, commit)) return false;
        if (changed) {
            ++expected_revision;
            last_scene = scene;
        }
        return true;
    }

    TimelinePresentationObservation observe() const {
        if (overlay == nullptr) return {};
        std::uint64_t expected = 0;
        bool expected_visible = false;
        {
            std::lock_guard state_lock(state_mutex);
            if (!initialized) return {};
            expected = expected_revision;
            expected_visible = last_scene.visible;
        }
        return observe_overlay(
            overlay->diagnostics(), expected, expected_visible);
    }
};

}  // namespace

TimelineCaption format_caption(
    const resources::SubtitleCue& cue,
    TimelineDisplayPolicy policy) {
    TimelineCaption caption;
    const std::wstring source = utf16_from_utf8(cue.source_text);
    const std::wstring translation = utf16_from_utf8(cue.translated_text);
    const bool has_source = !source.empty();
    const bool has_translation = !translation.empty();
    if (!has_source && !has_translation) {
        return caption;
    }
    if (policy.mode == settings::CaptionMode::original) {
        if (!has_source) {
            return caption;
        }
        caption.visible = true;
        caption.first_line = source;
        return caption;
    }
    if (!has_translation) {
        if (policy.missing == settings::MissingTranslationPolicy::hide ||
            !has_source) {
            return caption;
        }
        caption.visible = true;
        caption.first_line = source;
        return caption;
    }
    if (policy.mode == settings::CaptionMode::translation ||
        !has_source || source == translation) {
        caption.visible = true;
        caption.first_line = translation;
        return caption;
    }
    const bool translation_first =
        policy.order == settings::BilingualOrder::translation_first;
    caption.visible = true;
    caption.bilingual = true;
    caption.first_line = translation_first ? translation : source;
    caption.second_line = translation_first ? source : translation;
    return caption;
}

struct TimelineRuntime::Impl {
    struct QueryTask {
        Impl* impl = nullptr;
        PlaybackSnapshot snapshot;
        std::uint64_t generation = 0;
        TimelineDisplayPolicy policy;
        HMODULE module = nullptr;
    };

    struct QueryResultMessage {
        std::uint64_t generation = 0;
        std::string locale;
        std::string audio_id;
        QueryOutcome outcome;
    };

    struct CommitContext {
        Impl* impl = nullptr;
        std::uint64_t generation = 0;
        std::uint64_t policy_revision = 0;
    };

    resources::ExpectedIdentity expected;
    std::function<resources::QueryResult(const std::string&, double)> query;
    std::function<resources::QueryResult(
        const std::string&,
        const std::string&,
        double,
        const TimelineDisplayPolicy&)>
        policy_query;
    std::function<void(
        std::weak_ptr<void>,
        TimelineDisplayPolicyListener)>
        bind_display_policy;
    TimelineScenePort scenes;
    hud::HudScene template_scene;
    std::shared_ptr<hud::HudOverlay> overlay_owner;
    std::shared_ptr<OverlayBridge> bridge;

    std::atomic<std::uint32_t> references{1};
    mutable std::mutex mutex;
    std::condition_variable coordinator_wake;
    std::condition_variable applied;
    std::condition_variable observer_wake;
    std::optional<PlaybackSnapshot> pending;
    std::optional<QueryResultMessage> query_result;
    std::uint64_t submitted_generation = 0;
    std::uint64_t handled_generation = 0;
    std::uint64_t applied_generation = 0;
    std::uint64_t observed_generation = 0;
    std::uint64_t presentation_epoch = 0;
    std::uint64_t stop_clear_target_epoch = 0;
    bool stop_clear_waiting = false;
    bool stop_clear_success = false;
    bool clear_pending = false;
    bool stop = false;
    bool observer_exit = false;
    bool final_clear_done = false;
    HMODULE coordinator_module = nullptr;
    HMODULE observer_module = nullptr;
    std::uint64_t visible_cue_start_ms = 0;
    std::uint64_t visible_cue_end_ms = 0;
    bool visible_cue_valid = false;
    TimelineDisplayPolicy display_policy;
    std::uint64_t display_policy_revision = 0;
    std::uint64_t external_policy_sequence = 0;
    bool policy_refresh_pending = false;
    bool cached_cue_valid = false;
    std::uint64_t cached_cue_generation = 0;
    std::string cached_cue_locale;
    std::string cached_audio_id;
    resources::SubtitleCue cached_cue;
    std::optional<PlaybackSnapshot> active_query_snapshot;
    std::uint64_t active_query_generation = 0;
    std::string active_query_locale;
    TimelineStatus status;
    hud::HudScene current;

    struct DisplayPolicyLifetime {
        Impl* impl = nullptr;
        ~DisplayPolicyLifetime() noexcept;
    };
    std::shared_ptr<DisplayPolicyLifetime> display_policy_lifetime;

    bool set_display_policy(
        TimelineDisplayPolicy policy,
        bool preserve_channel) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop) return false;
            if (preserve_channel &&
                policy.channel != display_policy.channel) {
                return true;
            }
            if (!(policy == display_policy)) {
                display_policy = std::move(policy);
                ++display_policy_revision;
                policy_refresh_pending = true;
                coordinator_wake.notify_all();
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    bool apply_display_policy_update(
        std::uint64_t sequence,
        TimelineDisplayPolicy policy) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop || sequence == 0 ||
                sequence < external_policy_sequence) {
                return false;
            }
            if (policy.channel != display_policy.channel) {
                return true;
            }
            external_policy_sequence = sequence;
            if (!(policy == display_policy)) {
                display_policy = std::move(policy);
                ++display_policy_revision;
                policy_refresh_pending = true;
                coordinator_wake.notify_all();
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    void bind_policy_listener() noexcept {
        if (!bind_display_policy || display_policy_lifetime) {
            return;
        }
        auto lifetime = std::shared_ptr<DisplayPolicyLifetime>(
            new (std::nothrow) DisplayPolicyLifetime{this});
        if (!lifetime) {
            return;
        }
        add_reference();
        display_policy_lifetime = lifetime;
        try {
            std::weak_ptr<void> weak_lifetime = display_policy_lifetime;
            bind_display_policy(
                weak_lifetime,
                [raw = this](
                    std::uint64_t sequence,
                    const TimelineDisplayPolicy& policy) {
                    (void)raw->apply_display_policy_update(
                        sequence, policy);
                });
        } catch (...) {
            display_policy_lifetime.reset();
        }
    }

    void add_reference() noexcept {
        references.fetch_add(1, std::memory_order_relaxed);
    }

    void release() noexcept {
        if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
        }
    }

    void notify_commit_invalidated() noexcept {
        try {
            if (scenes.invalidate_commit) {
                scenes.invalidate_commit();
            }
        } catch (...) {
        }
    }

    void signal_stop() noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop) return;
            stop = true;
            pending.reset();
            query_result.reset();
            policy_refresh_pending = false;
            cached_cue_valid = false;
            status.stop_requested = true;
            notify_commit_invalidated();
            coordinator_wake.notify_all();
            applied.notify_all();
            observer_wake.notify_all();
        } catch (...) {
        }
    }

    void abort_start() noexcept {
        try {
            std::lock_guard lock(mutex);
            stop = true;
            observer_exit = true;
            pending.reset();
            query_result.reset();
            policy_refresh_pending = false;
            cached_cue_valid = false;
            status.stop_requested = true;
            final_clear_done = true;
            notify_commit_invalidated();
            coordinator_wake.notify_all();
            applied.notify_all();
            observer_wake.notify_all();
        } catch (...) {
        }
    }

    static bool commit_is_current(const void* raw) noexcept {
        const auto* context = static_cast<const CommitContext*>(raw);
        if (context == nullptr || context->impl == nullptr) return false;
        try {
            std::lock_guard lock(context->impl->mutex);
            return !context->impl->stop && context->generation != 0 &&
                   context->generation ==
                       context->impl->submitted_generation &&
                   !context->impl->pending.has_value() &&
                   context->policy_revision ==
                       context->impl->display_policy_revision;
        } catch (...) {
            return false;
        }
    }

    hud::HudSceneCommitToken commit_token(
        CommitContext& context,
        std::uint64_t generation,
        std::uint64_t policy_revision) noexcept {
        context = CommitContext{this, generation, policy_revision};
        if (generation == 0) return {};
        return hud::HudSceneCommitToken{&context, &commit_is_current};
    }

    bool call_publish(const hud::HudScene& scene,
        hud::HudSceneCommitToken commit = {}) noexcept {
        try {
            if (bridge) return bridge->publish(scene, commit);
            return scenes.publish ? scenes.publish(scene, commit) : false;
        } catch (...) {
            return false;
        }
    }

    bool call_publish_cue(
        const resources::SubtitleCue& cue,
        const TimelineDisplayPolicy& policy,
        const hud::HudScene& scene,
        hud::HudSceneCommitToken commit) noexcept {
        try {
            if (scenes.publish_cue) {
                return scenes.publish_cue(cue, policy, scene, commit);
            }
            return call_publish(scene, commit);
        } catch (...) {
            return false;
        }
    }

    TimelinePresentationObservation sample_presentation() const noexcept {
        try {
            if (bridge) return bridge->observe();
            if (scenes.observe) return scenes.observe();
        } catch (...) {
        }
        return {};
    }

    bool has_observer() const noexcept {
        return bridge != nullptr || static_cast<bool>(scenes.observe);
    }

    void clear_visible_tracking_locked() noexcept {
        visible_cue_valid = false;
        visible_cue_start_ms = 0;
        visible_cue_end_ms = 0;
    }

    void clear_cached_cue_locked() noexcept {
        cached_cue_valid = false;
        cached_cue_generation = 0;
        cached_cue_locale.clear();
        cached_audio_id.clear();
        cached_cue = {};
    }

    bool needs_preclear_locked(const PlaybackSnapshot& snapshot) const noexcept {
        if (!current.visible) return false;
        if (!visible_cue_valid) return true;
        if (!snapshot.playing || snapshot.position_ms < 0) return true;
        if (snapshot.audio_revision != expected.audio_revision) return true;
        if (snapshot.audio_id != status.audio_id) return true;
        const auto position = static_cast<std::uint64_t>(snapshot.position_ms);
        return position < visible_cue_start_ms ||
               position >= visible_cue_end_ms;
    }

    bool clear_current_scene_bounded(bool stop_mode) noexcept {
        std::optional<hud::HudScene> cleared;
        try {
            cleared.emplace(hidden_scene(template_scene));
        } catch (...) {
            return false;
        }
        for (int attempt = 0; attempt < kMaxTransitionAttempts; ++attempt) {
            bool stopping = false;
            try {
                std::lock_guard lock(mutex);
                stopping = stop;
            } catch (...) {
                return false;
            }
            if (stopping && !stop_mode) return false;
            const bool accepted = call_publish(*cleared);
            if (accepted) {
                try {
                    std::lock_guard lock(mutex);
                    current = std::move(*cleared);
                    status.accepted_visible = false;
                    status.cue_id.clear();
                    status.presentation_observed = false;
                    status.presented_visible = false;
                    status.presented_generation = 0;
                    observed_generation = 0;
                    clear_visible_tracking_locked();
                    clear_pending = false;
                    ++presentation_epoch;
                    observer_wake.notify_all();
                    applied.notify_all();
                } catch (...) {
                }
                return true;
            }
            if (attempt + 1 < kMaxTransitionAttempts) {
                bool stopping_now = false;
                try {
                    std::lock_guard lock(mutex);
                    stopping_now = stop;
                } catch (...) {
                    return false;
                }
                if (stopping_now && !stop_mode) return false;
                Sleep(kObservationIntervalMs);
            }
        }
        return false;
    }

    void post_result(std::uint64_t generation,
        std::string locale,
        std::string audio_id,
        QueryOutcome outcome) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop || generation != submitted_generation ||
                pending.has_value() ||
                locale != display_policy.locale) {
                return;
            }
            query_result.emplace(QueryResultMessage{
                generation,
                std::move(locale),
                std::move(audio_id),
                std::move(outcome)});
            coordinator_wake.notify_all();
        } catch (...) {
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
            std::string locale;
            QueryOutcome outcome;
            try {
                audio_id = task->snapshot.audio_id;
                locale = task->policy.locale;
                outcome = evaluate_snapshot(
                    impl->expected, task->snapshot, task->policy,
                    impl->query, impl->policy_query);
            } catch (...) {
                outcome = {};
                outcome.reason = TimelineHiddenReason::query_failed;
            }
            task.reset();
            try {
                impl->post_result(
                    generation, std::move(locale), std::move(audio_id),
                    std::move(outcome));
            } catch (...) {
            }
        }
        impl->release();
        if (module != nullptr) FreeLibraryAndExitThread(module, 0);
        return 0;
    }

    bool start_query(
        PlaybackSnapshot snapshot,
        std::uint64_t generation,
        TimelineDisplayPolicy policy) noexcept {
        HMODULE module = nullptr;
        if (!acquire_worker_module(module)) return false;
        QueryTask* task = nullptr;
        try {
            task = new (std::nothrow)
                QueryTask{
                    this,
                    std::move(snapshot),
                    generation,
                    std::move(policy),
                    module};
        } catch (...) {
            task = nullptr;
        }
        if (task == nullptr) {
            if (module != nullptr) FreeLibrary(module);
            return false;
        }
        add_reference();
        const HANDLE thread =
            CreateThread(nullptr, 0, &query_entry, task, 0, nullptr);
        if (thread == nullptr) {
            if (module != nullptr) FreeLibrary(module);
            delete task;
            release();
            return false;
        }
        CloseHandle(thread);
        return true;
    }

    void settle_failure_locked(std::uint64_t generation,
        TimelineHiddenReason reason) noexcept {
        handled_generation = std::max(handled_generation, generation);
        status.generation = generation;
        status.handled_generation = handled_generation;
        status.hidden_reason = reason;
        status.accepted_visible = false;
        status.cue_id.clear();
        status.presentation_observed = false;
        status.presented_visible = false;
        status.presented_generation = 0;
        observed_generation = 0;
        applied.notify_all();
    }

    void apply_result(QueryResultMessage message) noexcept {
        const std::uint64_t generation = message.generation;
        try {
            bool current_generation = false;
            TimelineDisplayPolicy current_policy;
            std::uint64_t current_policy_revision = 0;
            {
                std::lock_guard lock(mutex);
                current_generation =
                    !stop && generation != 0 &&
                    generation == submitted_generation &&
                    !pending.has_value() &&
                    message.locale == display_policy.locale;
                if (current_generation) {
                    current_policy = display_policy;
                    current_policy_revision = display_policy_revision;
                }
            }
            if (!current_generation) return;
            QueryOutcome& outcome = message.outcome;
            TimelineHiddenReason hidden_reason = outcome.reason;
            bool shown = false;
            std::string shown_cue_id;
            std::uint64_t shown_start_ms = 0;
            std::uint64_t shown_end_ms = 0;
            hud::HudScene next;
            if (outcome.matched) {
                const TimelineCaption caption =
                    format_caption(outcome.cue, current_policy);
                shown = caption.visible;
                if (!shown) {
                    hidden_reason = TimelineHiddenReason::no_display_text;
                }
                next = shown ? visible_scene(template_scene, caption)
                             : hidden_scene(template_scene);
                if (shown) {
                    shown_cue_id = outcome.cue.cue_id;
                    shown_start_ms = static_cast<std::uint64_t>(
                        std::max(0.0, outcome.cue.start_seconds) * 1000.0);
                    shown_end_ms = static_cast<std::uint64_t>(
                        std::max(0.0, outcome.cue.end_seconds) * 1000.0);
                }
            } else {
                next = hidden_scene(template_scene);
            }
            Impl::CommitContext commit_context;
            bool accepted = shown
                ? call_publish_cue(
                      outcome.cue, current_policy, next,
                      commit_token(
                          commit_context, generation, current_policy_revision))
                : call_publish(
                      next,
                      commit_token(
                          commit_context, generation, current_policy_revision));
            if (accepted) {
                try {
                    std::lock_guard lock(mutex);
                    const bool stale = stop ||
                        generation != submitted_generation ||
                        pending.has_value();
                    const bool policy_stale =
                        current_policy_revision != display_policy_revision;
                    current = std::move(next);
                    clear_pending = false;
                    ++presentation_epoch;
                    observer_wake.notify_all();
                    if (shown) {
                        visible_cue_valid = true;
                        visible_cue_start_ms = shown_start_ms;
                        visible_cue_end_ms = shown_end_ms;
                    } else {
                        clear_visible_tracking_locked();
                    }
                    if (stale) {
                        return;
                    }
                    if (policy_stale) {
                        policy_refresh_pending = true;
                    } else {
                        if (outcome.matched) {
                            try {
                                cached_cue = outcome.cue;
                                cached_audio_id = message.audio_id;
                                cached_cue_generation = generation;
                                cached_cue_locale = message.locale;
                                cached_cue_valid = true;
                            } catch (...) {
                                clear_cached_cue_locked();
                            }
                        } else {
                            clear_cached_cue_locked();
                        }
                        if (policy_refresh_pending &&
                            current_policy_revision ==
                                display_policy_revision) {
                            policy_refresh_pending = false;
                        }
                        handled_generation =
                            std::max(handled_generation, generation);
                        status.generation = generation;
                        status.handled_generation = handled_generation;
                        status.audio_id = std::move(message.audio_id);
                        applied_generation = generation;
                        status.applied_generation = generation;
                        status.hidden_reason = hidden_reason;
                        status.accepted_visible = shown;
                        if (shown) {
                            status.cue_id = std::move(shown_cue_id);
                        } else {
                            status.cue_id.clear();
                        }
                        status.presentation_observed = false;
                        status.presented_generation = 0;
                        status.presented_visible = false;
                        status.stop_requested = false;
                        observed_generation = 0;
                        applied.notify_all();
                        return;
                    }
                } catch (...) {
                    return;
                }
                accepted = false;
            }
            bool had_visible = false;
            {
                std::lock_guard lock(mutex);
                had_visible = current.visible;
            }
            bool cleared_now = !had_visible;
            if (had_visible) {
                cleared_now = clear_current_scene_bounded(false);
            }
            try {
                std::lock_guard lock(mutex);
                const bool still_current = !stop &&
                    generation != 0 &&
                    generation == submitted_generation &&
                    !pending.has_value();
                if (!still_current) return;
                if (outcome.matched) {
                    try {
                        cached_cue = outcome.cue;
                        cached_audio_id = message.audio_id;
                        cached_cue_generation = generation;
                        cached_cue_locale = message.locale;
                        cached_cue_valid = true;
                    } catch (...) {
                        clear_cached_cue_locked();
                    }
                } else {
                    clear_cached_cue_locked();
                }
                if (policy_refresh_pending &&
                    current_policy_revision == display_policy_revision) {
                    policy_refresh_pending = false;
                }
                const bool hidden_now = !had_visible || cleared_now;
                handled_generation = std::max(handled_generation, generation);
                status.generation = generation;
                status.handled_generation = handled_generation;
                status.audio_id = std::move(message.audio_id);
                status.accepted_visible = false;
                status.cue_id.clear();
                status.presentation_observed = false;
                status.presented_visible = false;
                status.presented_generation = 0;
                observed_generation = 0;
                if (!shown && hidden_now) {
                    applied_generation = generation;
                    status.applied_generation = generation;
                    status.hidden_reason = hidden_reason;
                } else {
                    status.hidden_reason = TimelineHiddenReason::scene_rejected;
                    if (!hidden_now) {
                        clear_pending = true;
                    }
                }
                applied.notify_all();
            } catch (...) {
            }
        } catch (...) {
            try {
                bool had_visible = false;
                {
                    std::lock_guard lock(mutex);
                    had_visible = current.visible;
                }
                if (had_visible) {
                    if (!clear_current_scene_bounded(false)) {
                        std::lock_guard lock(mutex);
                        if (!stop) clear_pending = true;
                    }
                }
                std::lock_guard lock(mutex);
                if (!stop && generation == submitted_generation &&
                    !pending.has_value()) {
                    settle_failure_locked(
                        generation, TimelineHiddenReason::presentation_unavailable);
                }
            } catch (...) {
            }
        }
    }

    void sample_and_record() noexcept {
        try {
            std::uint64_t epoch = 0;
            std::uint64_t generation = 0;
            std::uint64_t submitted = 0;
            bool stopped = false;
            {
                std::lock_guard lock(mutex);
                epoch = presentation_epoch;
                generation = applied_generation;
                submitted = submitted_generation;
                stopped = stop;
            }
            const TimelinePresentationObservation observation =
                sample_presentation();
            std::lock_guard lock(mutex);
            if (epoch != presentation_epoch) return;
            if (stop_clear_waiting && epoch == stop_clear_target_epoch) {
                stop_clear_success = observation.observed &&
                    !observation.visible && !observation.unavailable &&
                    !observation.missing_glyph;
                applied.notify_all();
            }
            if (stopped || stop) return;
            if (generation == 0 || generation != applied_generation ||
                generation != submitted || observed_generation >= generation) {
                return;
            }
            if (!observation.observed) return;
            const bool expected_visible = status.accepted_visible;
            if (!expected_visible) {
                if (observation.visible || observation.unavailable ||
                    observation.missing_glyph) {
                    return;
                }
                observed_generation = generation;
                status.presented_generation = generation;
                status.presentation_observed = true;
                status.presented_visible = false;
            } else if (observation.visible && !observation.unavailable &&
                       !observation.missing_glyph) {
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
            } else {
                return;
            }
            applied.notify_all();
        } catch (...) {
        }
    }

    static DWORD WINAPI observer_entry(void* raw) noexcept {
        auto* self = static_cast<Impl*>(raw);
        const HMODULE module = self->observer_module;
        {
            try {
                for (;;) {
                    {
                        std::unique_lock lock(self->mutex);
                        self->observer_wake.wait_for(
                            lock,
                            std::chrono::milliseconds(kObservationIntervalMs),
                            [self]() { return self->observer_exit; });
                        if (self->observer_exit) break;
                    }
                    self->sample_and_record();
                }
            } catch (...) {
            }
        }
        self->release();
        if (module != nullptr) FreeLibraryAndExitThread(module, 0);
        return 0;
    }

    bool start_observer() noexcept {
        if (!has_observer()) return true;
        HMODULE module = nullptr;
        if (!acquire_worker_module(module)) return false;
        add_reference();
        observer_module = module;
        const HANDLE thread =
            CreateThread(nullptr, 0, &observer_entry, this, 0, nullptr);
        if (thread == nullptr) {
            observer_module = nullptr;
            release();
            if (module != nullptr) FreeLibrary(module);
            return false;
        }
        CloseHandle(thread);
        return true;
    }

    void finish_stop_clear() noexcept {
        bool any_clear_accepted = false;
        bool confirmed_hidden = false;
        bool cleared_built = false;
        hud::HudScene cleared;
        try {
            cleared = hidden_scene(template_scene);
            cleared_built = true;
        } catch (...) {
        }
        if (cleared_built) {
            for (int attempt = 0; attempt < kMaxTransitionAttempts; ++attempt) {
                const bool accepted = call_publish(cleared);
                if (!accepted) {
                    if (attempt + 1 < kMaxTransitionAttempts) {
                        Sleep(kObservationIntervalMs);
                    }
                    continue;
                }
                any_clear_accepted = true;
                std::uint64_t epoch = 0;
                try {
                    std::lock_guard lock(mutex);
                    current = cleared;
                    status.accepted_visible = false;
                    status.cue_id.clear();
                    status.presentation_observed = false;
                    status.presented_visible = false;
                    status.presented_generation = 0;
                    observed_generation = 0;
                    clear_visible_tracking_locked();
                    ++presentation_epoch;
                    epoch = presentation_epoch;
                    stop_clear_target_epoch = epoch;
                    stop_clear_waiting = true;
                    stop_clear_success = false;
                    observer_wake.notify_all();
                } catch (...) {
                }
                if (!has_observer()) {
                    confirmed_hidden = true;
                } else {
                    try {
                        std::unique_lock lock(mutex);
                        applied.wait_for(lock, kStopObservationTimeout,
                            [this, epoch]() {
                                return stop_clear_target_epoch == epoch &&
                                       stop_clear_success;
                            });
                        confirmed_hidden = stop_clear_target_epoch == epoch &&
                                           stop_clear_success;
                    } catch (...) {
                    }
                }
                break;
            }
        }
        try {
            std::lock_guard lock(mutex);
            const auto final_generation = submitted_generation;
            handled_generation = std::max(handled_generation, final_generation);
            status.generation = final_generation;
            status.handled_generation = handled_generation;
            status.hidden_reason = any_clear_accepted
                ? (confirmed_hidden ? TimelineHiddenReason::stopped
                                    : TimelineHiddenReason::presentation_unavailable)
                : TimelineHiddenReason::scene_rejected;
            status.cue_id.clear();
            status.stop_requested = true;
            status.accepted_visible = false;
            status.presentation_observed = confirmed_hidden;
            status.presented_visible = false;
            if (confirmed_hidden) {
                status.presented_generation = final_generation;
                observed_generation = final_generation;
            } else {
                status.presented_generation = 0;
                observed_generation = 0;
            }
            if (any_clear_accepted && cleared_built) {
                current = std::move(cleared);
            }
            stop_clear_waiting = false;
            observer_exit = true;
            observer_wake.notify_all();
            final_clear_done = true;
            applied.notify_all();
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                status.hidden_reason =
                    TimelineHiddenReason::presentation_unavailable;
                status.stop_requested = true;
                status.accepted_visible = false;
                status.presentation_observed = false;
                status.presented_visible = false;
                stop_clear_waiting = false;
                observer_exit = true;
                observer_wake.notify_all();
                final_clear_done = true;
                applied.notify_all();
            } catch (...) {
            }
        }
    }

    void run_coordinator_impl() noexcept {
        for (;;) {
            try {
                std::optional<PlaybackSnapshot> snapshot;
                std::optional<QueryResultMessage> message;
                bool retry_pending_clear = false;
                std::uint64_t generation = 0;
                bool needs_preclear = false;
                TimelineDisplayPolicy query_policy;
                {
                    std::unique_lock lock(mutex);
                    const auto ready = [this]() {
                        return stop || pending.has_value() ||
                               query_result.has_value() ||
                               policy_refresh_pending;
                    };
                    if (clear_pending) {
                        coordinator_wake.wait_for(
                            lock, kClearRetryInterval, ready);
                    } else {
                        coordinator_wake.wait(lock, ready);
                    }
                    if (stop) break;
                    if (pending.has_value()) {
                        snapshot.emplace(std::move(*pending));
                        pending.reset();
                        generation = submitted_generation;
                        query_policy = display_policy;
                        needs_preclear = needs_preclear_locked(*snapshot);
                        policy_refresh_pending = false;
                    } else if (query_result.has_value()) {
                        message.emplace(std::move(*query_result));
                        query_result.reset();
                        if (message->generation != submitted_generation) {
                            message.reset();
                            if (!clear_pending) continue;
                        }
                    } else if (policy_refresh_pending) {
                        if (cached_cue_valid &&
                            cached_cue_generation == submitted_generation &&
                            !pending.has_value() &&
                            cached_cue_locale == display_policy.locale) {
                            try {
                                QueryResultMessage refresh;
                                refresh.generation = cached_cue_generation;
                                refresh.locale = display_policy.locale;
                                refresh.audio_id = cached_audio_id;
                                refresh.outcome.matched = true;
                                refresh.outcome.reason =
                                    TimelineHiddenReason::none;
                                refresh.outcome.cue = cached_cue;
                                message.emplace(std::move(refresh));
                            } catch (...) {
                                policy_refresh_pending = false;
                            }
                        } else if (
                            active_query_snapshot.has_value() &&
                            active_query_generation == submitted_generation &&
                            active_query_locale != display_policy.locale &&
                            !pending.has_value()) {
                            try {
                                snapshot.emplace(*active_query_snapshot);
                                generation = submitted_generation;
                                query_policy = display_policy;
                                needs_preclear = false;
                                policy_refresh_pending = false;
                            } catch (...) {
                                policy_refresh_pending = false;
                            }
                        } else {
                            policy_refresh_pending = false;
                        }
                    }
                    if (!snapshot.has_value() && !message.has_value() &&
                        clear_pending) {
                        retry_pending_clear = true;
                    }
                }
                if (retry_pending_clear) {
                    (void)clear_current_scene_bounded(false);
                    continue;
                }
                if (snapshot.has_value()) {
                    if (needs_preclear &&
                        !clear_current_scene_bounded(false)) {
                        std::lock_guard lock(mutex);
                        if (!stop) clear_pending = true;
                    }
                    bool still_current = false;
                    {
                        std::lock_guard lock(mutex);
                        still_current =
                            !stop && generation == submitted_generation;
                        if (still_current) {
                            try {
                                active_query_snapshot.emplace(*snapshot);
                                active_query_generation = generation;
                                active_query_locale = query_policy.locale;
                            } catch (...) {
                                active_query_snapshot.reset();
                                active_query_generation = 0;
                                active_query_locale.clear();
                            }
                        }
                    }
                    if (!still_current) continue;
                    const std::string query_locale = query_policy.locale;
                    if (!start_query(
                            std::move(*snapshot), generation,
                            std::move(query_policy))) {
                        QueryResultMessage failure;
                        failure.generation = generation;
                        failure.locale = query_locale;
                        failure.outcome.reason =
                            TimelineHiddenReason::query_failed;
                        apply_result(std::move(failure));
                    }
                    continue;
                }
                if (message.has_value()) {
                    apply_result(std::move(*message));
                }
            } catch (...) {
                try {
                    std::lock_guard lock(mutex);
                    if (stop) break;
                    const std::uint64_t failed_generation =
                        submitted_generation;
                    handled_generation =
                        std::max(handled_generation, failed_generation);
                    status.generation = failed_generation;
                    status.handled_generation = handled_generation;
                    status.hidden_reason =
                        TimelineHiddenReason::scene_rejected;
                    status.accepted_visible = false;
                    status.cue_id.clear();
                    status.presentation_observed = false;
                    status.presented_visible = false;
                    status.presented_generation = 0;
                    observed_generation = 0;
                    applied.notify_all();
                } catch (...) {
                }
            }
        }
        finish_stop_clear();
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
        if (!acquire_worker_module(module)) return false;
        add_reference();
        coordinator_module = module;
        const HANDLE thread =
            CreateThread(nullptr, 0, &coordinator_entry, this, 0, nullptr);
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

TimelineRuntime::Impl::DisplayPolicyLifetime::~DisplayPolicyLifetime() noexcept {
    if (impl != nullptr) {
        impl->release();
    }
}

TimelineRuntime::TimelineRuntime(Impl* impl) noexcept : impl_(impl) {}

TimelineRuntime::~TimelineRuntime() {
    request_stop();
    if (impl_ != nullptr) {
        impl_->display_policy_lifetime.reset();
        impl_->release();
        impl_ = nullptr;
    }
}

namespace {
bool valid_query_and_scene(
    const TimelineQueryPort& query,
    const TimelineScenePort& scenes,
    const hud::HudScene& template_scene) {
    return static_cast<bool>(query) && scenes.publish &&
           !template_scene.font_path.empty() &&
           !template_scene.expected_family.empty() &&
           template_scene.spacing_percent >= -50 &&
           template_scene.spacing_percent <= 0;
}
}  // namespace

TimelineStartError TimelineRuntime::launch(
    std::unique_ptr<Impl>& impl,
    std::unique_ptr<TimelineRuntime>& out) noexcept {
    try {
        impl->current = hidden_scene(impl->template_scene);
        impl->status.hidden_reason =
            TimelineHiddenReason::no_playback_provider;
        if (!impl->call_publish(impl->current)) {
            impl.reset();
            return TimelineStartError::scene_rejected;
        }
        Impl* const raw = impl.release();
        try {
            if (!raw->start_observer() || !raw->start_coordinator()) {
                raw->abort_start();
                raw->release();
                return TimelineStartError::worker_failed;
            }
            auto runtime = std::unique_ptr<TimelineRuntime>(
                new (std::nothrow) TimelineRuntime(raw));
            if (!runtime) {
                raw->abort_start();
                raw->release();
                return TimelineStartError::worker_failed;
            }
            runtime->impl_->bind_policy_listener();
            out = std::move(runtime);
            return TimelineStartError::none;
        } catch (...) {
            raw->abort_start();
            raw->release();
            return TimelineStartError::worker_failed;
        }
    } catch (...) {
        impl.reset();
        return TimelineStartError::worker_failed;
    }
}

TimelineStartError TimelineRuntime::start(
    const resources::ExpectedIdentity& expected,
    std::shared_ptr<const resources::SubtitlePack> pack,
    std::shared_ptr<hud::HudOverlay> overlay,
    const hud::HudScene& template_scene,
    std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    if (!pack || !overlay || template_scene.font_path.empty() ||
        template_scene.expected_family.empty() ||
        template_scene.spacing_percent < -50 ||
        template_scene.spacing_percent > 0) {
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
        impl->query = [pack = std::move(pack)](
                          const std::string& audio_id, double seconds) {
            resources::QueryResult result;
            const auto error =
                pack->query_at_time(audio_id, seconds, result);
            if (error != resources::ResourceError::none) {
                result.error = error;
                result.cue.reset();
            }
            return result;
        };
        impl->bridge = std::move(bridge);
        impl->overlay_owner = std::move(overlay);
        impl->template_scene = template_scene;
    } catch (...) {
        return TimelineStartError::worker_failed;
    }
    return launch(impl, out);
}

TimelineStartError TimelineRuntime::start(
    const resources::ExpectedIdentity& expected,
    TimelineQueryPort query,
    TimelineScenePort scenes,
    const hud::HudScene& template_scene,
    std::unique_ptr<TimelineRuntime>& out) {
    out.reset();
    if (!valid_query_and_scene(query, scenes, template_scene)) {
        return TimelineStartError::invalid_argument;
    }
    std::unique_ptr<TimelineRuntime::Impl> impl;
    try {
        auto* fresh = new (std::nothrow) TimelineRuntime::Impl();
        if (fresh == nullptr) {
            return TimelineStartError::worker_failed;
        }
        impl.reset(fresh);
        impl->expected = expected;
        impl->query = std::move(query.query_at_seconds);
        impl->policy_query =
            std::move(query.query_at_seconds_for_policy);
        impl->bind_display_policy =
            std::move(query.bind_display_policy);
        impl->scenes = std::move(scenes);
        impl->template_scene = template_scene;
    } catch (...) {
        return TimelineStartError::worker_failed;
    }
    return launch(impl, out);
}

void TimelineRuntime::submit_playback(PlaybackSnapshot snapshot) noexcept {
    if (impl_ == nullptr) return;
    std::optional<PlaybackSnapshot> incoming;
    try {
        incoming.emplace(std::move(snapshot));
    } catch (...) {
        return;
    }
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stop) return;
        impl_->pending = std::move(incoming);
        ++impl_->submitted_generation;
        impl_->query_result.reset();
        impl_->policy_refresh_pending = false;
        impl_->clear_cached_cue_locked();
        impl_->status.generation = impl_->submitted_generation;
        impl_->status.hidden_reason = TimelineHiddenReason::no_playback;
        impl_->status.presentation_observed = false;
        impl_->status.presented_visible = false;
        impl_->status.presented_generation = 0;
        impl_->status.accepted_visible = false;
        impl_->status.cue_id.clear();
        impl_->observed_generation = 0;
        ++impl_->presentation_epoch;
        impl_->notify_commit_invalidated();
        impl_->coordinator_wake.notify_all();
        impl_->observer_wake.notify_all();
        impl_->applied.notify_all();
    } catch (...) {
    }
}

TimelineStatus TimelineRuntime::status() const {
    if (impl_ == nullptr) return {};
    try {
        std::lock_guard lock(impl_->mutex);
        return impl_->status;
    } catch (...) {
        return {};
    }
}

bool TimelineRuntime::set_display_policy(TimelineDisplayPolicy policy) noexcept {
    if (impl_ == nullptr) return false;
    return impl_->set_display_policy(std::move(policy), false);
}

bool TimelineRuntime::refresh_display_policy() noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stop) return false;
        impl_->policy_refresh_pending = true;
        impl_->coordinator_wake.notify_all();
        return true;
    } catch (...) {
        return false;
    }
}

hud::HudScene TimelineRuntime::current_scene() const {
    if (impl_ == nullptr) return {};
    try {
        std::lock_guard lock(impl_->mutex);
        return impl_->current;
    } catch (...) {
        return {};
    }
}

bool TimelineRuntime::wait_until_applied(
    std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return !impl_->stop;
        impl_->applied.wait_for(
            lock, std::chrono::milliseconds(timeout_ms),
            [this, wanted]() {
                return impl_->handled_generation >= wanted || impl_->stop;
            });
        return impl_->applied_generation >= wanted;
    } catch (...) {
        return false;
    }
}

bool TimelineRuntime::wait_until_settled(
    std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return !impl_->stop;
        return impl_->applied.wait_for(
            lock, std::chrono::milliseconds(timeout_ms),
            [this, wanted]() {
                return impl_->handled_generation >= wanted || impl_->stop;
            });
    } catch (...) {
        return false;
    }
}

bool TimelineRuntime::wait_until_presented(
    std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        const auto wanted = impl_->submitted_generation;
        if (wanted == 0) return false;
        return impl_->applied.wait_for(
                   lock, std::chrono::milliseconds(timeout_ms),
                   [this, wanted]() {
                       return impl_->observed_generation >= wanted ||
                              (impl_->handled_generation >= wanted &&
                               impl_->applied_generation < wanted) ||
                              impl_->stop;
                   }) &&
               impl_->observed_generation >= wanted;
    } catch (...) {
        return false;
    }
}

bool TimelineRuntime::wait_until_stopped(
    std::uint32_t timeout_ms) const noexcept {
    if (impl_ == nullptr) return false;
    try {
        std::unique_lock lock(impl_->mutex);
        return impl_->applied.wait_for(
            lock, std::chrono::milliseconds(timeout_ms),
            [this]() { return impl_->final_clear_done; });
    } catch (...) {
        return false;
    }
}

void TimelineRuntime::request_stop() noexcept {
    if (impl_ == nullptr) return;
    impl_->signal_stop();
}

}  // namespace leonidaradio::timeline
