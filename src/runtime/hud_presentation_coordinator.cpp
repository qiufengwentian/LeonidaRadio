#include "runtime/hud_presentation_coordinator.hpp"

#include "runtime/language_resource_service.hpp"
#include "runtime/plugin_release_source.hpp"
#include "runtime/supported_resource_identity.hpp"

#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <windows.h>
#include <winnls.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace leonidaradio::runtime {

namespace {

bool is_english_subtitle_locale(std::string_view locale) noexcept {
    return locale.rfind("en", 0) == 0 &&
           (locale.size() == 2 || locale[2] == '-' || locale[2] == '_');
}

std::string canonical_caption_locale(std::string_view locale) {
    if (locale.empty()) {
        return {};
    }
    std::wstring wide;
    wide.reserve(locale.size());
    for (const unsigned char character : locale) {
        if (character >= 0x80u) {
            return {};
        }
        wide.push_back(static_cast<wchar_t>(character));
    }
    return preferred_locale_from_locale_name(wide);
}

}  // namespace

std::vector<std::string> installed_caption_locales(
    const settings::ResourceSnapshot& resources) {
    std::vector<std::string> locales;
    if (resources.availability !=
        settings::ResourceServiceAvailability::ready) {
        return locales;
    }
    for (const settings::ResourcePackSnapshot& pack : resources.packs) {
        if (!pack.selectable || pack.locale.empty() ||
            std::find(locales.begin(), locales.end(), pack.locale) !=
                locales.end()) {
            continue;
        }
        locales.push_back(pack.locale);
    }
    return locales;
}

std::string auto_global_caption_locale(
    const settings::ResourceSnapshot& resources,
    const std::string& system_preferred) {
    const std::vector<std::string> installed =
        installed_caption_locales(resources);
    if (installed.empty()) {
        return {};
    }
    const std::string preferred =
        canonical_caption_locale(system_preferred);
    if (!preferred.empty()) {
        for (const std::string& locale : installed) {
            if (canonical_caption_locale(locale) == preferred) {
                return locale;
            }
        }
    }
    for (const std::string& locale : installed) {
        if (is_english_subtitle_locale(locale)) {
            return locale;
        }
    }
    return {};
}

std::string effective_caption_locale(
    const settings::SettingsState& state,
    timeline::TimelineCaptionChannel channel,
    const settings::ResourceSnapshot& resources,
    const std::string& system_preferred) noexcept {
    settings::CaptionChannel settings_channel;
    if (channel == timeline::TimelineCaptionChannel::police) {
        settings_channel = settings::CaptionChannel::police;
    } else if (channel == timeline::TimelineCaptionChannel::lyrics) {
        settings_channel = settings::CaptionChannel::lyrics;
    } else if (channel == timeline::TimelineCaptionChannel::pedestrian) {
        settings_channel = settings::CaptionChannel::pedestrian;
    } else {
        settings_channel = settings::CaptionChannel::radio;
    }
    const auto& inherited = state.channel_languages[static_cast<std::size_t>(
        settings_channel)];
    if (!inherited.empty()) {
        return inherited;
    }
    if (state.subtitle_language_manual && !state.subtitle_language.empty()) {
        return state.subtitle_language;
    }
    return auto_global_caption_locale(resources, system_preferred);
}

namespace {

timeline::TimelineDisplayPolicy display_policy_for(
    const settings::SettingsState& state,
    std::string_view subtitle_locale,
    timeline::TimelineCaptionChannel channel) {
    settings::CaptionMode mode = settings::CaptionMode::translation;
    switch (channel) {
        case timeline::TimelineCaptionChannel::police:
            mode = state.police_caption_mode;
            break;
        case timeline::TimelineCaptionChannel::lyrics:
            mode = is_english_subtitle_locale(subtitle_locale) &&
                       !state.lyrics_mode_explicit
                ? settings::CaptionMode::original
                : state.lyrics_mode;
            break;
        case timeline::TimelineCaptionChannel::bottom_caption:
        case timeline::TimelineCaptionChannel::pedestrian:
        default:
            mode = state.bottom_caption_mode;
            break;
    }
    return timeline::TimelineDisplayPolicy{
        .mode = mode,
        .order = state.bilingual_order,
        .missing = state.missing_translation_policy,
        .channel = channel,
    };
}

hud::HudScene hidden_scene(const hud::HudScene& base) {
    hud::HudScene scene = base;
    scene.visible = false;
    scene.lines.clear();
    return scene;
}

hud::HudScene visible_scene(
    const hud::HudScene& base,
    const std::wstring& first_text,
    const std::wstring* second_text) {
    hud::HudScene scene = base;
    scene.visible = true;
    scene.lines.clear();
    hud::HudLineSpec line;
    line.text = first_text;
    line.design_font_size = 25.0;
    line.design_center_x = 960.0;
    line.design_baseline_y = second_text == nullptr ? 934.0 : 909.0;
    line.color = 0xFFFFFEF5u;
    line.opacity = 1.0;
    scene.lines.push_back(std::move(line));
    if (second_text != nullptr) {
        hud::HudLineSpec second;
        second.text = *second_text;
        second.design_font_size = 18.0;
        second.design_center_x = 960.0;
        second.design_baseline_y = 940.0;
        second.color = 0xFFE8E7DFu;
        second.opacity = 0.78;
        scene.lines.push_back(std::move(second));
    }
    return scene;
}

constexpr wchar_t kCompanionDirectory[] = L"LeonidaRadio";
constexpr wchar_t kConfigDirectory[] = L"config";
constexpr wchar_t kSettingsFile[] = L"settings.json";
constexpr wchar_t kFontsDirectory[] = L"fonts";
constexpr wchar_t kMapleFile[] = L"Maple.ttf";

std::wstring module_directory(HMODULE module) noexcept {
    if (module == nullptr) {
        return {};
    }
    try {
        for (DWORD capacity = 260; capacity <= 32768; capacity *= 2) {
            std::wstring buffer(static_cast<std::size_t>(capacity), L'\0');
            const DWORD length = GetModuleFileNameW(
                module, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0) {
                return {};
            }
            if (length < buffer.size()) {
                buffer.resize(static_cast<std::size_t>(length));
                return std::filesystem::path(buffer).parent_path().wstring();
            }
        }
    } catch (...) {
    }
    return {};
}

std::wstring companion_path(HMODULE module, std::wstring_view leaf) noexcept {
    try {
        const std::wstring directory = module_directory(module);
        if (directory.empty()) {
            return {};
        }
        std::filesystem::path path(directory);
        path /= kCompanionDirectory;
        path /= std::wstring(leaf);
        return path.lexically_normal().wstring();
    } catch (...) {
        return {};
    }
}

std::wstring companion_directory(HMODULE module) noexcept {
    try {
        const std::wstring directory = module_directory(module);
        if (directory.empty()) {
            return {};
        }
        std::filesystem::path path(directory);
        path /= kCompanionDirectory;
        return path.lexically_normal().wstring();
    } catch (...) {
        return {};
    }
}

std::string wide_to_utf8(const std::wstring& value) noexcept {
    if (value.empty()) {
        return {};
    }
    try {
        const int size = WideCharToMultiByte(
            CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
            nullptr, 0, nullptr, nullptr);
        if (size <= 0) {
            return {};
        }
        std::string output(static_cast<std::size_t>(size), '\0');
        if (WideCharToMultiByte(
                CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                output.data(), size, nullptr, nullptr) <= 0) {
            return {};
        }
        return output;
    } catch (...) {
        return {};
    }
}

std::wstring lowercase_wide(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (const wchar_t character : value) {
        result.push_back(static_cast<wchar_t>(
            (character >= L'A' && character <= L'Z')
                ? character - L'A' + L'a'
                : character));
    }
    return result;
}

std::wstring uppercase_wide(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (const wchar_t character : value) {
        result.push_back(static_cast<wchar_t>(
            (character >= L'a' && character <= L'z')
                ? character - L'a' + L'A'
                : character));
    }
    return result;
}

std::vector<std::wstring> split_locale_name(std::wstring_view locale_name) {
    std::vector<std::wstring> tokens;
    std::size_t start = 0;
    while (start <= locale_name.size()) {
        const std::size_t dash = locale_name.find(L'-', start);
        const std::size_t underscore = locale_name.find(L'_', start);
        const std::size_t separator =
            dash == std::wstring_view::npos
                ? underscore
                : underscore == std::wstring_view::npos
                    ? dash
                    : std::min(dash, underscore);
        const std::size_t end =
            separator == std::wstring_view::npos ? locale_name.size() : separator;
        if (end > start) {
            tokens.emplace_back(locale_name.substr(start, end - start));
        }
        if (separator == std::wstring_view::npos) {
            break;
        }
        start = separator + 1;
    }
    return tokens;
}

}  // namespace

std::string preferred_locale_from_locale_name(
    std::wstring_view locale_name) noexcept {
    try {
        if (locale_name.empty()) {
            return {};
        }
        const std::vector<std::wstring> tokens =
            split_locale_name(locale_name);
        if (tokens.empty()) {
            return {};
        }
        const std::wstring language =
            lowercase_wide(tokens.front());
        const bool valid_language =
            language.size() >= 2 && language.size() <= 3 &&
            std::all_of(
                language.begin(), language.end(),
                [](wchar_t character) {
                    return character >= L'a' && character <= L'z';
                });
        if (!valid_language) {
            return {};
        }
        std::wstring script;
        std::wstring region;
        bool numeric_region = false;
        for (std::size_t index = 1; index < tokens.size(); ++index) {
            const std::wstring token = tokens[index];
            const bool alpha = !token.empty() &&
                std::all_of(
                    token.begin(), token.end(), [](wchar_t character) {
                        return (character >= L'a' && character <= L'z') ||
                               (character >= L'A' && character <= L'Z');
                    });
            const bool digits = !token.empty() &&
                std::all_of(
                    token.begin(), token.end(), [](wchar_t character) {
                        return character >= L'0' && character <= L'9';
                    });
            if (alpha && token.size() == 4 && script.empty()) {
                script = uppercase_wide(token);
                continue;
            }
            if (alpha && token.size() == 2 && region.empty()) {
                region = uppercase_wide(token);
                continue;
            }
            if (digits && token.size() == 3 && region.empty()) {
                region = token;
                numeric_region = true;
                continue;
            }
        }
        if (language == L"zh") {
            // script 与 region 都按全大写归一，判定必须使用同一形式，
            // 否则显式 script 会被忽略（例如 zh-Hant-CN 会落到 zh-Hans）。
            if (script == L"HANT") {
                return "zh-Hant";
            }
            if (script == L"HANS") {
                return "zh-Hans";
            }
            if (region == L"TW" || region == L"HK" ||
                region == L"MO") {
                return "zh-Hant";
            }
            return "zh-Hans";
        }
        std::wstring normalized = language;
        if (!script.empty()) {
            normalized += L"-";
            normalized += script;
        } else if (numeric_region && !region.empty()) {
            normalized += L"-";
            normalized += region;
        }
        return wide_to_utf8(normalized);
    } catch (...) {
        return {};
    }
}

std::string preferred_locale_from_system() noexcept {
    wchar_t buffer[LOCALE_NAME_MAX_LENGTH]{};
    const int length = GetUserDefaultLocaleName(
        buffer,
        static_cast<int>(LOCALE_NAME_MAX_LENGTH));
    if (length <= 1) {
        return {};
    }
    return preferred_locale_from_locale_name(
        std::wstring_view(buffer, static_cast<std::size_t>(length - 1)));
}

bool is_english_subtitle_locale(std::string_view locale) noexcept {
    return locale.rfind("en", 0) == 0 &&
           (locale.size() == 2 || locale[2] == '-' || locale[2] == '_');
}

namespace {

std::string quoted_log_value(std::string_view value) {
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
                    quoted += '?';
                } else {
                    quoted.push_back(static_cast<char>(character));
                }
                break;
        }
    }
    quoted.push_back('"');
    return quoted;
}

const char* load_status_name(settings::LoadStatus status) noexcept {
    using settings::LoadStatus;
    switch (status) {
        case LoadStatus::defaults:
            return "defaults";
        case LoadStatus::loaded:
            return "loaded";
        case LoadStatus::recovered_corrupt_file:
            return "recovered_corrupt_file";
        case LoadStatus::unreadable:
            return "unreadable";
    }
    return "unreadable";
}

bool same_settings_state(
    const settings::SettingsState& left,
    const settings::SettingsState& right) noexcept {
    return left.schema_version == right.schema_version &&
           left.ui_language == right.ui_language &&
           left.ui_language_manual == right.ui_language_manual &&
           left.subtitle_language_manual ==
               right.subtitle_language_manual &&
           left.subtitle_language == right.subtitle_language &&
           left.channel_languages == right.channel_languages &&
           left.han_spacing_percent == right.han_spacing_percent &&
           left.lyrics_mode == right.lyrics_mode &&
           left.bottom_caption_mode == right.bottom_caption_mode &&
           left.bilingual_order == right.bilingual_order &&
           left.missing_translation_policy ==
               right.missing_translation_policy &&
           left.police_caption_mode == right.police_caption_mode &&
           left.lyrics_mode_explicit == right.lyrics_mode_explicit &&
           left.startup_update_check == right.startup_update_check;
}

// Owns the loader reference that keeps the module mapped while callback
// copies exist, plus the shared release event. The destructor drops the
// module pin first and only then sets the event, so any waiter that observes
// the event can treat the module reference and all callback copies as gone.
struct CallbackReleaseGate {
    HANDLE released = nullptr;

    ~CallbackReleaseGate() noexcept {
        if (released != nullptr) {
            CloseHandle(released);
            released = nullptr;
        }
    }
};

struct CallbackReleaseSignal {
    std::shared_ptr<CallbackReleaseGate> gate;
    hud::detail::PortModulePin module_pin;

    ~CallbackReleaseSignal() noexcept {
        module_pin.release_handle();
        if (gate != nullptr && gate->released != nullptr) {
            SetEvent(gate->released);
        }
    }
};

// 观察者收到的唤醒由服务长期持有。先声明信号再声明回调，析构时先销毁回调，
// 最后释放模块 pin，避免服务内的 std::function 成为未被 pin 覆盖的尾部引用。
struct PinnedResourceWake {
    std::shared_ptr<CallbackReleaseSignal> signal;
    std::function<void()> wake;
};

// 返回给 Settings 的外层租约同时持有 service 内层租约和回调释放信号。
// inner 声明在后，析构时先注销服务回调，再释放 signal 及其 pin。
struct WrappedResourceObserverState {
    std::shared_ptr<CallbackReleaseSignal> signal;
    settings::ResourceObserverLease inner;
};

}  // namespace

struct HudPresentationCoordinator::Impl {
    using LogSink = void (*)(void* context, const char* line) noexcept;

    struct PortLease {
        Impl* impl = nullptr;

        explicit PortLease(Impl* value) noexcept : impl(value) {}

        ~PortLease() noexcept {
            {
                std::lock_guard lock(impl->mutex);
                if (impl->external_port_references > 0) {
                    --impl->external_port_references;
                }
            }
            impl->state_changed.notify_all();
            impl->release();
        }
    };

    std::atomic<std::uint32_t> references{1};
    std::atomic<bool> stop_signal{false};
    mutable std::mutex mutex;
    std::condition_variable state_changed;
    bool starting = false;
    bool started = false;
    bool exited = false;
    std::wstring font_path;
    HMODULE module = nullptr;
    LogSink log_sink = nullptr;
    void* log_context = nullptr;

    std::shared_ptr<hud::HudOverlay> overlay;
    std::shared_ptr<settings::SettingsController> settings_controller;
    std::shared_ptr<LanguageResourceService> resource_service;
    std::shared_ptr<CallbackReleaseSignal> resource_callback_owner;
    std::shared_ptr<CallbackReleaseGate> callback_gate;
    CoordinatorDiagnostics diagnostics;
    hud::HudScene current_scene;
    hud::HudScene published_scene;
    bool has_published_scene = false;
    std::uint64_t expected_scene_revision = 0;
    hud::HudScene template_scene;
    settings::SettingsState settings_state = settings::default_settings();
    bool settings_accepted = false;
    std::string system_subtitle_preferred;
    std::string effective_subtitle_locale = preferred_locale_from_system();
    bool has_timeline_scene = false;
    bool use_owner_sample_scene = false;
    bool use_hidden_scene = false;
    bool production_resources = false;
    ReleaseSourceOptions release_source;
    hud::HudScene timeline_scene;
    std::optional<resources::SubtitleCue> cached_cue;
    std::atomic<std::uint64_t> commit_epoch{0};
    std::uint64_t cached_cue_epoch = 0;
    bool has_cached_cue_commit = false;
    bool last_cue_visible = false;
    timeline::TimelineCaptionChannel cached_cue_channel =
        timeline::TimelineCaptionChannel::bottom_caption;
    std::string cached_cue_locale;
    std::atomic<HANDLE> stop_event{nullptr};
    HMODULE worker_module = nullptr;
    std::atomic<HANDLE> worker_thread{nullptr};
    std::size_t external_port_references = 0;
    struct TimelinePolicyBinding {
        std::weak_ptr<void> lifetime;
        timeline::TimelineDisplayPolicyListener listener;
    };
    std::vector<TimelinePolicyBinding> timeline_policy_bindings;
    std::uint64_t timeline_policy_sequence = 0;
    mutable std::uint64_t query_count = 0;
    mutable std::uint64_t query_hit_count = 0;
    mutable double query_total_latency_ms = 0.0;
    mutable double query_last_latency_ms = 0.0;
    mutable double query_max_latency_ms = 0.0;

    ~Impl() noexcept {
        const HANDLE stop_handle = stop_event.exchange(nullptr, std::memory_order_acq_rel);
        if (stop_handle != nullptr) {
            CloseHandle(stop_handle);
        }
        const HANDLE thread =
            worker_thread.exchange(nullptr, std::memory_order_acq_rel);
        if (thread != nullptr) {
            CloseHandle(thread);
        }
    }

    void retain() noexcept {
        references.fetch_add(1, std::memory_order_relaxed);
    }

    void record_query(
        const std::chrono::steady_clock::time_point& started_at,
        bool hit) const noexcept {
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started_at).count();
        std::lock_guard lock(mutex);
        ++query_count;
        if (hit) {
            ++query_hit_count;
        }
        query_total_latency_ms += elapsed_ms;
        query_last_latency_ms = elapsed_ms;
        query_max_latency_ms =
            std::max(query_max_latency_ms, elapsed_ms);
    }

    void release() noexcept {
        if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
        }
    }

    std::shared_ptr<PortLease> acquire_port_lease(
        bool require_started) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) ||
                (require_started && (!started || exited))) {
                return {};
            }
            retain();
            ++external_port_references;
            try {
                return std::make_shared<PortLease>(this);
            } catch (...) {
                --external_port_references;
                release();
                state_changed.notify_all();
                return {};
            }
        } catch (...) {
            return {};
        }
    }

    void emit_log(const std::string& line) noexcept {
        if (log_sink == nullptr) {
            return;
        }
        try {
            log_sink(log_context, line.c_str());
        } catch (...) {
        }
    }

    void emit_settings_log(settings::LoadStatus status) noexcept {
        try {
            emit_log(
                "event=settings result=ok state=running load_status=" +
                std::string(load_status_name(status)) +
                " config_path=" + quoted_log_value(wide_to_utf8(
                    companion_path(module, std::wstring(kConfigDirectory) + L"\\" + kSettingsFile))) +
                " font_path=" + quoted_log_value(wide_to_utf8(font_path)));
        } catch (...) {
        }
    }

    void emit_resource_unavailable() noexcept {
        emit_log(
            "event=resources result=unavailable reason=no_selected_pack "
            "detail=playback_and_pack_identity_require_external_selection");
        try {
            std::lock_guard lock(mutex);
            diagnostics.resource_unavailable_reported = true;
        } catch (...) {
        }
    }

    void emit_resource_selected(
        const settings::ResourceSnapshot& snapshot) noexcept {
        try {
            std::string line = "event=resources result=ok state=selected_pack";
            if (snapshot.selected_locale.has_value()) {
                line += " locale=" +
                    quoted_log_value(*snapshot.selected_locale);
            }
            emit_log(line);
            std::lock_guard lock(mutex);
            diagnostics.resource_unavailable_reported = false;
        } catch (...) {
        }
    }

    bool compose_locked(
        const settings::SettingsState& state,
        hud::HudScene& out) const noexcept {
        try {
            if (has_timeline_scene) {
                out = timeline_scene;
            } else if (use_owner_sample_scene) {
                out = hud::HudScene::first_screen(
                    std::filesystem::path(font_path));
            } else if (use_hidden_scene) {
                out = {};
                out.visible = false;
                out.lines.clear();
            } else {
                return false;
            }
            out.font_path = font_path;
            out.spacing_percent = state.han_spacing_percent;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool publish_locked(
        bool from_timeline,
        const settings::SettingsState& state,
        hud::HudSceneCommitToken commit = {}) noexcept {
        if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
            return false;
        }
        hud::HudScene desired;
        if (!compose_locked(state, desired)) {
            return false;
        }
        bool accepted = false;
        try {
            accepted = overlay->set_scene(desired, commit);
        } catch (...) {
            accepted = false;
        }
        auto& diag = diagnostics;
        ++diag.publish_count;
        if (!accepted) {
            ++diag.rejected_count;
            diag.last_error = "HUD overlay rejected composed scene";
            return false;
        }
        try {
            published_scene = desired;
            current_scene = desired;
            has_published_scene = true;
            expected_scene_revision = overlay->pending_scene_revision();
            diag.spacing_percent = state.han_spacing_percent;
            diag.font_path = font_path;
            diag.last_error.clear();
            if (from_timeline) {
                ++diag.timeline_applied_count;
            } else {
                ++diag.settings_applied_count;
            }
            return true;
        } catch (...) {
            diag.last_error = "HUD scene bookkeeping failed";
            return false;
        }
    }

    struct RefreshCommitContext {
        const Impl* impl = nullptr;
        std::uint64_t epoch = 0;
    };

    static bool refresh_commit_is_current(const void* raw) noexcept {
        const auto* context = static_cast<const RefreshCommitContext*>(raw);
        return context != nullptr && context->impl != nullptr &&
               context->impl->commit_epoch.load(std::memory_order_acquire) ==
                   context->epoch;
    }

    void invalidate_commit() noexcept {
        commit_epoch.fetch_add(1, std::memory_order_acq_rel);
    }

    void bind_timeline_display_policy(
        std::weak_ptr<void> lifetime,
        timeline::TimelineDisplayPolicyListener listener) noexcept {
        if (!listener) {
            return;
        }
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) || exited) {
                return;
            }
            timeline_policy_bindings.erase(
                std::remove_if(
                    timeline_policy_bindings.begin(),
                    timeline_policy_bindings.end(),
                    [](const TimelinePolicyBinding& binding) {
                        return binding.lifetime.expired();
                    }),
                timeline_policy_bindings.end());
            timeline_policy_bindings.push_back(
                TimelinePolicyBinding{
                    std::move(lifetime),
                    std::move(listener),
                });
        } catch (...) {
        }
    }

    void dispatch_timeline_policy_update(
        std::uint64_t sequence,
        const settings::SettingsState& state) noexcept {
        try {
            std::string system_preferred;
            std::shared_ptr<settings::SettingsController> controller;
            std::shared_ptr<LanguageResourceService> service;
            std::vector<TimelinePolicyBinding> bindings;
            {
                std::lock_guard lock(mutex);
                if (stop_signal.load(std::memory_order_acquire) ||
                    exited) {
                    return;
                }
                timeline_policy_bindings.erase(
                    std::remove_if(
                        timeline_policy_bindings.begin(),
                        timeline_policy_bindings.end(),
                        [](const TimelinePolicyBinding& binding) {
                            return binding.lifetime.expired();
                        }),
                    timeline_policy_bindings.end());
                if (timeline_policy_bindings.empty()) {
                    return;
                }
                system_preferred = system_subtitle_preferred;
                controller = settings_controller;
                service = resource_service;
                bindings = timeline_policy_bindings;
            }

            settings::ResourceSnapshot resources;
            if (service != nullptr) {
                resources = service->snapshot();
            } else if (controller != nullptr) {
                resources = controller->resource_snapshot();
            }

            const timeline::TimelineCaptionChannel channels[] = {
                timeline::TimelineCaptionChannel::bottom_caption,
                timeline::TimelineCaptionChannel::police,
                timeline::TimelineCaptionChannel::lyrics,
                timeline::TimelineCaptionChannel::pedestrian,
            };
            for (const TimelinePolicyBinding& binding : bindings) {
                const std::shared_ptr<void> lifetime =
                    binding.lifetime.lock();
                if (!lifetime) {
                    continue;
                }
                for (const auto channel : channels) {
                    const std::string locale = effective_caption_locale(
                        state, channel, resources, system_preferred);
                    timeline::TimelineDisplayPolicy policy =
                        display_policy_for(state, locale, channel);
                    policy.locale = locale;
                    try {
                        binding.listener(sequence, policy);
                    } catch (...) {
                    }
                }
            }
        } catch (...) {
        }
    }

    bool apply_settings(
        const settings::SettingsState& state,
        hud::HudScene& applied_scene) noexcept {
        try {
            std::unique_lock lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
                return false;
            }
            if (!overlay->diagnostics().running) {
                diagnostics.last_error = "HUD overlay is unavailable";
                return false;
            }
            const auto finish_apply = [&]() {
                const std::uint64_t sequence =
                    ++timeline_policy_sequence;
                lock.unlock();
                dispatch_timeline_policy_update(sequence, state);
                return true;
            };
            if (settings_accepted && has_published_scene &&
                same_settings_state(settings_state, state)) {
                applied_scene = published_scene;
                diagnostics.settings_active = true;
                return finish_apply();
            }
            if (has_timeline_scene && has_cached_cue_commit &&
                cached_cue.has_value() &&
                cached_cue_epoch ==
                    commit_epoch.load(std::memory_order_acquire)) {
                const hud::HudScene previous_timeline_scene = timeline_scene;
                const bool previous_visible = last_cue_visible;
                const std::string& cue_locale =
                    !cached_cue_locale.empty()
                        ? cached_cue_locale
                        : effective_subtitle_locale;
                const auto policy = display_policy_for(
                    state, cue_locale, cached_cue_channel);
                const auto formatted =
                    timeline::format_caption(*cached_cue, policy);
                timeline_scene = formatted.visible
                    ? visible_scene(
                          template_scene, formatted.first_line,
                          formatted.bilingual ? &formatted.second_line : nullptr)
                    : hidden_scene(template_scene);
                last_cue_visible = formatted.visible;
                RefreshCommitContext refresh_context{
                    this,
                    cached_cue_epoch,
                };
                const hud::HudSceneCommitToken refresh_commit{
                    &refresh_context,
                    &Impl::refresh_commit_is_current,
                };
                if (!publish_locked(false, state, refresh_commit)) {
                    timeline_scene = previous_timeline_scene;
                    last_cue_visible = previous_visible;
                    diagnostics.last_error = "HUD settings port rejected state";
                    return false;
                }
                settings_state = state;
                settings_accepted = true;
                diagnostics.settings_active = true;
                applied_scene = published_scene;
                return finish_apply();
            }
            if (!publish_locked(false, state)) {
                diagnostics.last_error = "HUD settings port rejected state";
                return false;
            }
            settings_state = state;
            settings_accepted = true;
            diagnostics.settings_active = true;
            applied_scene = published_scene;
            return finish_apply();
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                diagnostics.last_error = "settings apply exception";
            } catch (...) {
            }
            return false;
        }
    }

    bool publish_timeline(
        const hud::HudScene& scene,
        hud::HudSceneCommitToken commit) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
                return false;
            }
            if (!commit.current()) {
                return false;
            }
            const hud::HudScene previous_scene = timeline_scene;
            const bool had_timeline_scene = has_timeline_scene;
            const std::optional<resources::SubtitleCue> previous_cue = cached_cue;
            const std::uint64_t previous_epoch = cached_cue_epoch;
            const bool had_cached_commit = has_cached_cue_commit;
            const bool previous_visible = last_cue_visible;
            const auto previous_channel = cached_cue_channel;
            const std::string previous_locale = cached_cue_locale;
            timeline_scene = scene;
            has_timeline_scene = true;
            cached_cue.reset();
            cached_cue_epoch = 0;
            has_cached_cue_commit = false;
            cached_cue_channel =
                timeline::TimelineCaptionChannel::bottom_caption;
            cached_cue_locale.clear();
            last_cue_visible = scene.visible;
            if (!publish_locked(true, settings_state, commit)) {
                timeline_scene = previous_scene;
                has_timeline_scene = had_timeline_scene;
                cached_cue = previous_cue;
                cached_cue_epoch = previous_epoch;
                has_cached_cue_commit = had_cached_commit;
                last_cue_visible = previous_visible;
                cached_cue_channel = previous_channel;
                cached_cue_locale = previous_locale;
                return false;
            }
            return true;
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                diagnostics.last_error = "timeline publish exception";
            } catch (...) {
            }
            return false;
        }
    }

    bool publish_cue(
        const resources::SubtitleCue& cue,
        timeline::TimelineDisplayPolicy policy,
        const hud::HudScene& scene,
        hud::HudSceneCommitToken commit) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
                return false;
            }
            const std::uint64_t publish_epoch =
                commit_epoch.load(std::memory_order_acquire);
            if (!commit.current()) {
                return false;
            }
            template_scene = scene;
            template_scene.visible = true;
            template_scene.lines.clear();
            template_scene.font_path = font_path;
            template_scene.spacing_percent = settings_state.han_spacing_percent;
            const auto channel = policy.channel;
            const std::string cue_locale =
                !policy.locale.empty()
                    ? policy.locale
                    : effective_subtitle_locale;
            const auto effective_policy = display_policy_for(
                settings_state, cue_locale, channel);
            const auto formatted =
                timeline::format_caption(cue, effective_policy);
            const hud::HudScene previous_scene = timeline_scene;
            const bool had_timeline_scene = has_timeline_scene;
            const std::optional<resources::SubtitleCue> previous_cue = cached_cue;
            const std::uint64_t previous_epoch = cached_cue_epoch;
            const bool had_cached_commit = has_cached_cue_commit;
            const bool previous_visible = last_cue_visible;
            const auto previous_channel = cached_cue_channel;
            const std::string previous_locale = cached_cue_locale;
            timeline_scene = scene.visible && formatted.visible
                ? visible_scene(
                      template_scene, formatted.first_line,
                      formatted.bilingual ? &formatted.second_line : nullptr)
                : hidden_scene(template_scene);
            has_timeline_scene = true;
            cached_cue = cue;
            cached_cue_epoch = publish_epoch;
            has_cached_cue_commit = true;
            cached_cue_channel = channel;
            cached_cue_locale = cue_locale;
            last_cue_visible = timeline_scene.visible;
            if (!publish_locked(true, settings_state, commit)) {
                timeline_scene = previous_scene;
                has_timeline_scene = had_timeline_scene;
                cached_cue = previous_cue;
                cached_cue_epoch = previous_epoch;
                has_cached_cue_commit = had_cached_commit;
                last_cue_visible = previous_visible;
                cached_cue_channel = previous_channel;
                cached_cue_locale = previous_locale;
                return false;
            }
            return true;
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                diagnostics.last_error = "timeline cue publish exception";
            } catch (...) {
            }
            return false;
        }
    }

    timeline::TimelinePresentationObservation observe_timeline() const noexcept {
        timeline::TimelinePresentationObservation observation;
        try {
            std::lock_guard lock(mutex);
            if (overlay == nullptr) {
                return observation;
            }
            const auto diag = overlay->diagnostics();
            if (!diag.running) {
                observation.observed = true;
                observation.unavailable = true;
                return observation;
            }
            if (!has_published_scene || expected_scene_revision == 0 ||
                diag.scene_revision < expected_scene_revision) {
                return observation;
            }
            if (!published_scene.visible) {
                if (!diag.visible) {
                    observation.observed = true;
                }
                return observation;
            }
            if (diag.visible && diag.last_error.empty()) {
                observation.observed = true;
                observation.visible = true;
                return observation;
            }
            if (diag.last_error.empty()) {
                return observation;
            }
            observation.observed = true;
            observation.missing_glyph =
                diag.last_error.find("glyph") != std::string::npos;
            observation.unavailable = !observation.missing_glyph;
        } catch (...) {
        }
        return observation;
    }

    std::string active_caption_locale(
        timeline::TimelineCaptionChannel channel) const noexcept {
        try {
            settings::SettingsState state;
            std::string system_preferred;
            std::shared_ptr<settings::SettingsController> controller;
            std::shared_ptr<LanguageResourceService> service;
            {
                std::lock_guard lock(mutex);
                if (stop_signal.load(std::memory_order_acquire) ||
                    exited) {
                    return {};
                }
                state = settings_state;
                system_preferred = system_subtitle_preferred;
                controller = settings_controller;
                service = resource_service;
            }
            settings::ResourceSnapshot resources;
            if (controller != nullptr) {
                resources = controller->resource_snapshot();
            } else if (service != nullptr) {
                resources = service->snapshot();
            }
            return effective_caption_locale(
                state, channel, resources, system_preferred);
        } catch (...) {
            return {};
        }
    }

    resources::QueryResult query_at_time_for_policy(
        const std::string& resource_id,
        const std::string& audio_id,
        double position_seconds,
        const timeline::TimelineDisplayPolicy& policy) const noexcept {
        resources::QueryResult result;
        try {
            std::shared_ptr<LanguageResourceService> service;
            {
                std::lock_guard lock(mutex);
                if (stop_signal.load(std::memory_order_acquire) ||
                    !production_resources || !started || exited) {
                    result.error = resources::ResourceError::query_failed;
                    return result;
                }
                service = resource_service;
            }
            const std::string locale = !policy.locale.empty()
                ? policy.locale
                : active_caption_locale(policy.channel);
            if (service == nullptr || locale.empty()) {
                result.error = resources::ResourceError::query_failed;
                return result;
            }
            const auto query_started = std::chrono::steady_clock::now();
            const resources::ManagerError error =
                service->query_at_time_by_locale(
                    locale, resource_id, audio_id, position_seconds,
                    result);
            if (error != resources::ManagerError::none &&
                result.error == resources::ResourceError::none) {
                result.cue.reset();
                result.error = resources::ResourceError::query_failed;
            }
            record_query(query_started, result.ok());
            return result;
        } catch (...) {
            result = {};
            result.error = resources::ResourceError::query_failed;
            return result;
        }
    }

    void release_external_references() noexcept {
        std::shared_ptr<settings::SettingsController> settings;
        std::shared_ptr<LanguageResourceService> service;
        std::shared_ptr<CallbackReleaseSignal> callback_owner;
        std::shared_ptr<CallbackReleaseGate> gate;
        {
            std::lock_guard lock(mutex);
            settings = std::move(settings_controller);
            service = std::move(resource_service);
            callback_owner = std::move(resource_callback_owner);
            gate = std::move(callback_gate);
            diagnostics.settings_active = false;
        }
        if (settings != nullptr) {
            settings->request_stop();
            // The module stays pinned until the settings UI thread has really
            // exited. A bounded wait must never be treated as proof of exit.
            while (!settings->wait_until_exited(INFINITE)) {
                Sleep(10);
            }
        }
        // request_stop on SettingsController wakes its serial resource worker.
        // The service stop flag is set here on the coordinator worker thread,
        // never from the top-level unload callback.
        if (service != nullptr) {
            service->request_stop();
        }
        const bool wait_for_callbacks = callback_owner != nullptr;
        settings.reset();
        callback_owner.reset();
        if (wait_for_callbacks && gate != nullptr && gate->released != nullptr) {
            // The shared signal releases the module pin before it sets this
            // event. Waiting here therefore proves every copied callback is
            // gone and the DLL reference is already dropped.
            WaitForSingleObject(gate->released, INFINITE);
        }
        gate.reset();
        {
            std::lock_guard lock(mutex);
            resource_service.reset();
        }
        service.reset();
        {
            std::lock_guard lock(mutex);
            overlay.reset();
        }
        // External timeline/settings ports retain Impl and keep the module
        // mapped until every copy is destroyed.
        std::unique_lock lock(mutex);
        state_changed.wait(lock, [this]() {
            return external_port_references == 0;
        });
    }

    void record_start_failure(const char* detail) noexcept {
        try {
            std::lock_guard lock(mutex);
            impl_start_failure(detail);
        } catch (...) {
        }
    }

    void impl_start_failure(const char* detail) noexcept {
        diagnostics.running = false;
        diagnostics.settings_active = false;
        diagnostics.last_error = detail != nullptr ? detail : "start failed";
        starting = false;
        started = false;
    }

    settings::ResourceServicePort wrap_resource_callbacks(
        settings::ResourceServicePort port,
        const std::shared_ptr<CallbackReleaseSignal>& signal) {
        settings::ResourceServicePort guarded;
        // Every callback copy keeps the shared signal alive; the signal in
        // turn owns the loader pin, so the pin outlives the callbacks and is
        // released before the release event is signaled.
        signal->module_pin = std::move(port.module_pin);
        if (port.submit) {
            auto submit = std::move(port.submit);
            guarded.submit = [signal, submit = std::move(submit)](
                                 const settings::ResourceRequest& request) {
                submit(request);
            };
        }
        if (port.snapshot) {
            auto snapshot = std::move(port.snapshot);
            guarded.snapshot = [signal, snapshot = std::move(snapshot)]() {
                return snapshot();
            };
        }
        if (port.observe) {
            auto observe = std::move(port.observe);
            guarded.observe = [signal, observe = std::move(observe)](
                                  std::function<void()> wake)
                -> settings::ResourceObserverLease {
                settings::ResourceObserverLease outer;
                if (!outer.module_pin.retain_from(signal->module_pin)) {
                    return {};
                }
                PinnedResourceWake pinned{
                    signal,
                    std::move(wake),
                };
                settings::ResourceObserverLease inner = observe(
                    [pinned = std::move(pinned)]() mutable {
                    if (pinned.wake) {
                        pinned.wake();
                    }
                });
                if (!inner) {
                    return {};
                }
                auto state = std::make_shared<WrappedResourceObserverState>();
                state->signal = signal;
                state->inner = std::move(inner);
                outer.state = std::move(state);
                return outer;
            };
        }
        return guarded;
    }

    bool initialize_production_resources() noexcept {
        try {
            if (stop_signal.load(std::memory_order_acquire)) {
                return false;
            }
            std::wstring companion;
            std::wstring font;
            std::wstring config;
            {
                std::lock_guard lock(mutex);
                companion = companion_directory(module);
                font = font_path;
                config = companion_path(
                    module,
                    std::wstring(kConfigDirectory) + L"\\" + kSettingsFile);
            }
            if (companion.empty() || font.empty() || config.empty()) {
                record_start_failure("companion paths unavailable");
                emit_log("event=settings result=failed reason=start_failed");
                return false;
            }

            std::shared_ptr<LanguageResourceService> service;
            try {
                settings::SettingsState startup_settings;
                if (load_settings_file(config, startup_settings) !=
                    settings::LoadStatus::loaded) {
                    startup_settings = settings::SettingsState{};
                }
                LanguageResourceServiceOptions resource_options;
                resource_options.companion_directory =
                    std::filesystem::path(companion);
                resource_options.expected_by_resource =
                    supported_v142_expected_identities();
                resource_options.preferred_locale =
                    preferred_locale_from_system();
                resource_options.startup_update_check =
                    startup_settings.startup_update_check;
                // 发行源在工作线程启动前写入，其后只读，无需再加锁。
                resource_options.release_source = release_source;
                service = std::make_shared<LanguageResourceService>(
                    std::move(resource_options));
            } catch (...) {
                record_start_failure("resource service creation failed");
                emit_log(
                    "event=resources result=failed reason=service_start_failed");
                emit_log(
                    "event=settings result=failed reason=resource_service_unavailable");
                return false;
            }
            {
                std::lock_guard lock(mutex);
                resource_service = service;
            }
            if (stop_signal.load(std::memory_order_acquire)) {
                return false;
            }

            auto gate = std::make_shared<CallbackReleaseGate>();
            gate->released = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (gate->released == nullptr) {
                record_start_failure("resource callback release event failed");
                emit_log(
                    "event=settings result=failed reason=start_failed");
                return false;
            }
            {
                std::lock_guard lock(mutex);
                callback_gate = gate;
            }
            auto signal = std::make_shared<CallbackReleaseSignal>();
            signal->gate = gate;
            settings::ResourceServicePort resource_port;
            try {
                resource_port = wrap_resource_callbacks(
                    service->create_port(module), signal);
            } catch (...) {
                record_start_failure("resource port creation failed");
                emit_log(
                    "event=settings result=failed reason=start_failed");
                return false;
            }
            if (!resource_port.submit || !resource_port.snapshot) {
                record_start_failure("resource port callbacks unavailable");
                emit_log(
                    "event=settings result=failed reason=start_failed");
                return false;
            }
            {
                std::lock_guard lock(mutex);
                resource_callback_owner = signal;
            }
            if (stop_signal.load(std::memory_order_acquire)) {
                return false;
            }

            auto internal_lease = acquire_port_lease(false);
            if (internal_lease == nullptr) {
                return false;
            }
            settings::HudApplyPort hud_port;
            HMODULE hud_port_pin = nullptr;
            if (!GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                    &hud_port_pin)) {
                internal_lease.reset();
                return false;
            }
            hud_port.module_pin = hud::detail::PortModulePin(hud_port_pin);
            hud_port.apply = [lease = internal_lease, this](
                                 const settings::SettingsState& state,
                                 hud::HudScene& applied_scene) {
                (void)lease;
                return apply_settings(state, applied_scene);
            };

            settings::SettingsOptions options;
            options.config_path = config;
            options.font_path = font;
            options.hold_module_reference = true;
            options.hud_port = std::move(hud_port);
            options.resource_port = std::move(resource_port);
            options.plugin_version = LEONIDARADIO_PLUGIN_VERSION;
            options.fetch_plugin_release = [](const std::atomic<bool>& stop) {
                return fetch_github_latest_release(stop);
            };

            std::unique_ptr<settings::SettingsController> controller;
            const bool controller_started =
                settings::SettingsController::start(options, controller) &&
                controller != nullptr;
            internal_lease.reset();
            if (!controller_started) {
                record_start_failure("settings controller start failed");
                emit_log("event=settings result=failed reason=start_failed");
                return false;
            }

            std::shared_ptr<settings::SettingsController> shared_controller(
                std::move(controller));
            {
                std::lock_guard lock(mutex);
                settings_controller = shared_controller;
                diagnostics.settings_active = true;
                use_hidden_scene = true;
                use_owner_sample_scene = false;
            }
            if (stop_signal.load(std::memory_order_acquire)) {
                return false;
            }

            const settings::LoadStatus load_status =
                shared_controller->diagnostics().load_status;
            const settings::SettingsState loaded =
                shared_controller->state();
            hud::HudScene applied_scene;
            if (!apply_settings(loaded, applied_scene)) {
                record_start_failure("initial production apply rejected");
                emit_log(
                    "event=settings result=failed reason=initial_apply_rejected");
                return false;
            }
            emit_settings_log(load_status);

            const settings::ResourceSnapshot resources =
                shared_controller->resource_snapshot();
            {
                std::lock_guard lock(mutex);
                effective_subtitle_locale = auto_global_caption_locale(
                    resources, system_subtitle_preferred);
            }
            bool selected = false;
            for (const auto& pack : resources.packs) {
                if (pack.selected) {
                    selected = true;
                    break;
                }
            }
            if (selected) {
                emit_resource_selected(resources);
            } else {
                emit_resource_unavailable();
            }

            {
                std::lock_guard lock(mutex);
                if (stop_signal.load(std::memory_order_acquire)) {
                    return false;
                }
                starting = false;
                started = true;
                diagnostics.running = true;
                diagnostics.last_error.clear();
            }
            state_changed.notify_all();
            return true;
        } catch (...) {
            record_start_failure("production initialization exception");
            emit_log(
                "event=settings result=failed reason=initialization_exception");
            return false;
        }
    }

    void mark_exited() noexcept {
        try {
            std::lock_guard lock(mutex);
            starting = false;
            exited = true;
            diagnostics.running = false;
            diagnostics.stop_requested = true;
            diagnostics.exited = true;
        } catch (...) {
        }
        state_changed.notify_all();
    }

    void run() noexcept {
        if (production_resources) {
            if (!initialize_production_resources()) {
                {
                    std::lock_guard lock(mutex);
                    starting = false;
                    started = false;
                }
                state_changed.notify_all();
            } else {
                const HANDLE stop_handle =
                    stop_event.load(std::memory_order_acquire);
                if (stop_handle != nullptr) {
                    (void)WaitForSingleObject(stop_handle, INFINITE);
                }
            }
        } else {
            const HANDLE stop_handle =
                stop_event.load(std::memory_order_acquire);
            if (stop_handle != nullptr) {
                (void)WaitForSingleObject(stop_handle, INFINITE);
            }
            {
                std::unique_lock lock(mutex);
                state_changed.wait(lock, [this]() { return !starting; });
            }
        }
        try {
            release_external_references();
            emit_log("event=presentation result=ok state=exited");
        } catch (...) {
            try {
                std::lock_guard lock(mutex);
                diagnostics.last_error = "presentation cleanup exception";
            } catch (...) {
            }
        }
        mark_exited();
    }

    static DWORD WINAPI thread_entry(void* raw) noexcept {
        auto* self = static_cast<Impl*>(raw);
        if (self == nullptr) {
            return 0;
        }
        const HMODULE module_ref = self->worker_module;
        {
            std::lock_guard lock(self->mutex);
            self->worker_module = nullptr;
        }
        self->run();
        self->release();
        if (module_ref != nullptr) {
            FreeLibraryAndExitThread(module_ref, 0);
        }
        return 0;
    }
};

HudPresentationCoordinator::HudPresentationCoordinator() noexcept
    : impl_(new (std::nothrow) Impl()) {}

HudPresentationCoordinator::~HudPresentationCoordinator() noexcept {
    if (impl_ != nullptr) {
        request_stop();
        Impl* value = impl_;
        impl_ = nullptr;
        value->release();
    }
}

bool HudPresentationCoordinator::start(
    HMODULE module,
    std::shared_ptr<hud::HudOverlay> overlay,
    LogSink log_sink,
    void* log_context) noexcept {
    if (impl_ == nullptr || overlay == nullptr) {
        return false;
    }
    Impl* impl = impl_;
    HANDLE stop = nullptr;
    HMODULE self = nullptr;
    std::shared_ptr<hud::HudOverlay> owned_overlay = std::move(overlay);
    std::shared_ptr<Impl::PortLease> internal_lease;
    bool worker_created = false;
    const auto cleanup_failed_start_without_worker = [&]() noexcept {
        internal_lease.reset();
        try {
            std::lock_guard lock(impl->mutex);
            impl->overlay.reset();
            impl->worker_module = nullptr;
            impl->starting = false;
            impl->started = false;
            impl->diagnostics.running = false;
            impl->diagnostics.settings_active = false;
            impl->diagnostics.exited = true;
            impl->exited = true;
        } catch (...) {
        }
        if (self != nullptr) {
            FreeLibrary(self);
            self = nullptr;
        }
        impl->state_changed.notify_all();
        return false;
    };
    const auto fail_after_worker_created = [&]() noexcept {
        internal_lease.reset();
        impl->stop_signal.store(true, std::memory_order_release);
        const HANDLE event =
            impl->stop_event.load(std::memory_order_acquire);
        if (event != nullptr) {
            SetEvent(event);
        }
        try {
            std::lock_guard lock(impl->mutex);
            impl->starting = false;
            impl->started = false;
            impl->diagnostics.running = false;
        } catch (...) {
        }
        impl->state_changed.notify_all();
        return false;
    };
    try {
        {
            std::lock_guard lock(impl->mutex);
            if (impl->starting || impl->started) {
                return false;
            }
            if (impl->stop_signal.load(std::memory_order_acquire)) {
                return false;
            }
            impl->starting = true;
        }
        const std::wstring font = companion_path(
            module, std::wstring(kFontsDirectory) + L"\\" + kMapleFile);
        const std::wstring config = companion_path(
            module, std::wstring(kConfigDirectory) + L"\\" + kSettingsFile);
        if (font.empty() || config.empty()) {
            return cleanup_failed_start_without_worker();
        }

        stop = impl->stop_event.load(std::memory_order_acquire);
        if (stop == nullptr) {
            stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (stop == nullptr) {
                return cleanup_failed_start_without_worker();
            }
            impl->stop_event.store(stop, std::memory_order_release);
        } else if (!ResetEvent(stop)) {
            return cleanup_failed_start_without_worker();
        }
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &self) ||
            self == nullptr) {
            return cleanup_failed_start_without_worker();
        }
        if (impl->stop_signal.load(std::memory_order_acquire)) {
            SetEvent(stop);
            return cleanup_failed_start_without_worker();
        }

        {
            std::lock_guard lock(impl->mutex);
            impl->module = module;
            impl->font_path = font;
            impl->log_sink = log_sink;
            impl->log_context = log_context;
            impl->overlay = std::move(owned_overlay);
            impl->diagnostics = CoordinatorDiagnostics{};
            impl->query_count = 0;
            impl->query_hit_count = 0;
            impl->query_total_latency_ms = 0.0;
            impl->query_last_latency_ms = 0.0;
            impl->query_max_latency_ms = 0.0;
            impl->diagnostics.running = true;
            impl->diagnostics.font_path = font;
            impl->current_scene = {};
            impl->published_scene = {};
            impl->has_published_scene = false;
            impl->expected_scene_revision = 0;
            impl->settings_state = settings::default_settings();
            impl->settings_accepted = false;
            impl->system_subtitle_preferred = preferred_locale_from_system();
            impl->effective_subtitle_locale = impl->system_subtitle_preferred;
            impl->has_timeline_scene = false;
            impl->use_owner_sample_scene = true;
            impl->use_hidden_scene = false;
            impl->production_resources = false;
            impl->resource_service.reset();
            impl->resource_callback_owner.reset();
            impl->callback_gate.reset();
            impl->template_scene = {};
            impl->timeline_scene = {};
            impl->cached_cue.reset();
            impl->cached_cue_locale.clear();
            impl->commit_epoch.store(0, std::memory_order_release);
            impl->cached_cue_epoch = 0;
            impl->has_cached_cue_commit = false;
            impl->last_cue_visible = false;
            impl->cached_cue_channel =
                timeline::TimelineCaptionChannel::bottom_caption;
            impl->exited = false;
        }

        internal_lease = impl->acquire_port_lease(false);
        if (internal_lease == nullptr) {
            return cleanup_failed_start_without_worker();
        }
        settings::HudApplyPort port;
        HMODULE port_pin = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &port_pin)) {
            return cleanup_failed_start_without_worker();
        }
        port.module_pin = hud::detail::PortModulePin(port_pin);
        port.apply = [lease = internal_lease, impl](
                         const settings::SettingsState& state,
                         hud::HudScene& applied_scene) {
            (void)lease;
            return impl->apply_settings(state, applied_scene);
        };

        impl->worker_module = self;
        impl->retain();
        const HANDLE thread = CreateThread(
            nullptr, 0, &Impl::thread_entry, impl, 0, nullptr);
        if (thread == nullptr) {
            impl->release();
            port = {};
            return cleanup_failed_start_without_worker();
        }
        worker_created = true;
        impl->worker_thread.store(thread, std::memory_order_release);
        // The worker owns the module pin and overlay cleanup now. The stop
        // event remains owned by Impl until its final reference is released.
        self = nullptr;

        if (impl->stop_signal.load(std::memory_order_acquire)) {
            return fail_after_worker_created();
        }

        settings::SettingsOptions options;
        options.config_path = config;
        options.font_path = font;
        options.hold_module_reference = true;
        options.hud_port = std::move(port);
        options.plugin_version = LEONIDARADIO_PLUGIN_VERSION;
        options.fetch_plugin_release = [](const std::atomic<bool>& stop) {
            return fetch_github_latest_release(stop);
        };
        std::unique_ptr<settings::SettingsController> unique_controller;
        const bool settings_started =
            settings::SettingsController::start(options, unique_controller) &&
            unique_controller != nullptr;
        internal_lease.reset();
        if (!settings_started) {
            const bool failed = fail_after_worker_created();
            impl->emit_log("event=settings result=failed reason=start_failed");
            return failed;
        }

        std::shared_ptr<settings::SettingsController> controller(
            std::move(unique_controller));
        {
            std::lock_guard lock(impl->mutex);
            impl->settings_controller = controller;
            impl->diagnostics.settings_active = true;
        }
        if (impl->stop_signal.load(std::memory_order_acquire)) {
            return fail_after_worker_created();
        }

        const settings::LoadStatus load_status =
            impl->settings_controller->diagnostics().load_status;
        const settings::SettingsState loaded =
            impl->settings_controller->state();
        hud::HudScene applied_scene;
        if (!impl->apply_settings(loaded, applied_scene)) {
            const bool failed = fail_after_worker_created();
            impl->emit_log("event=settings result=failed reason=initial_apply_rejected");
            return failed;
        }
        impl->emit_settings_log(load_status);
        impl->emit_resource_unavailable();
        bool stopped = false;
        {
            std::lock_guard lock(impl->mutex);
            if (impl->stop_signal.load(std::memory_order_acquire)) {
                stopped = true;
            } else {
                impl->starting = false;
                impl->started = true;
                impl->diagnostics.running = true;
            }
        }
        if (stopped) {
            return fail_after_worker_created();
        }
        return true;
    } catch (...) {
        if (worker_created) {
            return fail_after_worker_created();
        }
        return cleanup_failed_start_without_worker();
    }
}

bool HudPresentationCoordinator::start_with_production_resources(
    HMODULE module,
    std::shared_ptr<hud::HudOverlay> overlay,
    LogSink log_sink,
    void* log_context,
    const ReleaseSourceOptions& release_source) noexcept {
    if (impl_ == nullptr || module == nullptr || overlay == nullptr) {
        return false;
    }
    Impl* impl = impl_;
    HMODULE self = nullptr;
    std::shared_ptr<hud::HudOverlay> owned_overlay = std::move(overlay);
    const auto cleanup_failed_start = [&]() noexcept {
        try {
            std::lock_guard lock(impl->mutex);
            impl->overlay.reset();
            impl->resource_service.reset();
            impl->resource_callback_owner.reset();
            impl->callback_gate.reset();
            impl->worker_module = nullptr;
            impl->production_resources = false;
            impl->starting = false;
            impl->started = false;
            impl->diagnostics.running = false;
            impl->diagnostics.settings_active = false;
            impl->diagnostics.last_error = "production coordinator start failed";
            impl->diagnostics.exited = true;
            impl->exited = true;
        } catch (...) {
        }
        if (self != nullptr) {
            FreeLibrary(self);
            self = nullptr;
        }
        impl->state_changed.notify_all();
        return false;
    };
    try {
        {
            std::lock_guard lock(impl->mutex);
            if (impl->starting || impl->started) {
                return false;
            }
            if (impl->stop_signal.load(std::memory_order_acquire)) {
                return false;
            }
            impl->starting = true;
        }

        const std::wstring font = companion_path(
            module, std::wstring(kFontsDirectory) + L"\\" + kMapleFile);
        const std::wstring config = companion_path(
            module, std::wstring(kConfigDirectory) + L"\\" + kSettingsFile);
        const std::wstring companion = companion_directory(module);
        if (font.empty() || config.empty() || companion.empty()) {
            return cleanup_failed_start();
        }

        HANDLE stop = impl->stop_event.load(std::memory_order_acquire);
        if (stop == nullptr) {
            stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (stop == nullptr) {
                return cleanup_failed_start();
            }
            impl->stop_event.store(stop, std::memory_order_release);
        } else if (!ResetEvent(stop)) {
            return cleanup_failed_start();
        }
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &self) ||
            self == nullptr) {
            return cleanup_failed_start();
        }
        if (impl->stop_signal.load(std::memory_order_acquire)) {
            SetEvent(stop);
            return cleanup_failed_start();
        }

        {
            std::lock_guard lock(impl->mutex);
            impl->module = module;
            impl->font_path = font;
            impl->log_sink = log_sink;
            impl->log_context = log_context;
            impl->release_source = release_source;
            impl->overlay = std::move(owned_overlay);
            impl->diagnostics = CoordinatorDiagnostics{};
            impl->query_count = 0;
            impl->query_hit_count = 0;
            impl->query_total_latency_ms = 0.0;
            impl->query_last_latency_ms = 0.0;
            impl->query_max_latency_ms = 0.0;
            impl->diagnostics.running = true;
            impl->diagnostics.font_path = font;
            impl->current_scene = {};
            impl->published_scene = {};
            impl->has_published_scene = false;
            impl->expected_scene_revision = 0;
            impl->settings_state = settings::default_settings();
            impl->settings_accepted = false;
            impl->system_subtitle_preferred = preferred_locale_from_system();
            impl->effective_subtitle_locale = impl->system_subtitle_preferred;
            impl->has_timeline_scene = false;
            impl->use_owner_sample_scene = false;
            impl->use_hidden_scene = true;
            impl->production_resources = true;
            impl->template_scene = {};
            impl->timeline_scene = {};
            impl->cached_cue.reset();
            impl->cached_cue_locale.clear();
            impl->commit_epoch.store(0, std::memory_order_release);
            impl->cached_cue_epoch = 0;
            impl->has_cached_cue_commit = false;
            impl->last_cue_visible = false;
            impl->cached_cue_channel =
                timeline::TimelineCaptionChannel::bottom_caption;
            impl->exited = false;
        }

        impl->worker_module = self;
        impl->retain();
        const HANDLE thread = CreateThread(
            nullptr, 0, &Impl::thread_entry, impl, 0, nullptr);
        if (thread == nullptr) {
            impl->release();
            return cleanup_failed_start();
        }
        impl->worker_thread.store(thread, std::memory_order_release);
        // The worker owns the module pin and all production resources now.
        self = nullptr;
        return true;
    } catch (...) {
        return cleanup_failed_start();
    }
}

timeline::TimelineScenePort HudPresentationCoordinator::timeline_port() noexcept {
    timeline::TimelineScenePort port;
    if (impl_ == nullptr) {
        return port;
    }
    try {
        auto lease = impl_->acquire_port_lease(true);
        if (lease == nullptr) {
            return port;
        }
        HMODULE module_pin = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &module_pin)) {
            return port;
        }
        port.module_pin = hud::detail::PortModulePin(module_pin);
        port.publish_cue = [lease, impl = impl_](
                               const resources::SubtitleCue& cue,
                               timeline::TimelineDisplayPolicy policy,
                               const hud::HudScene& scene,
                               hud::HudSceneCommitToken commit) {
            (void)lease;
            return impl->publish_cue(cue, policy, scene, commit);
        };
        port.publish = [lease, impl = impl_](
                           const hud::HudScene& scene,
                           hud::HudSceneCommitToken commit) {
            (void)lease;
            return impl->publish_timeline(scene, commit);
        };
        port.observe = [lease, impl = impl_]() {
            (void)lease;
            return impl->observe_timeline();
        };
        port.invalidate_commit = [lease, impl = impl_]() {
            (void)lease;
            impl->invalidate_commit();
        };
    } catch (...) {
        return {};
    }
    return port;
}

timeline::TimelineQueryPort
HudPresentationCoordinator::timeline_query_port() noexcept {
    timeline::TimelineQueryPort port;
    if (impl_ == nullptr) {
        return port;
    }
    try {
        auto lease = impl_->acquire_port_lease(true);
        if (lease == nullptr) {
            return port;
        }
        HMODULE module_pin = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &module_pin)) {
            return port;
        }
        port.module_pin = hud::detail::PortModulePin(module_pin);
        port.query_at_seconds_for_policy = [lease, impl = impl_](
                                               const std::string& resource_id,
                                               const std::string& audio_id,
                                               double position_seconds,
                                               const timeline::TimelineDisplayPolicy& policy) {
            (void)lease;
            return impl->query_at_time_for_policy(
                resource_id, audio_id, position_seconds, policy);
        };
        port.bind_display_policy = [lease, impl = impl_](
                                       std::weak_ptr<void> lifetime,
                                       timeline::TimelineDisplayPolicyListener listener) {
            (void)lease;
            impl->bind_timeline_display_policy(
                std::move(lifetime), std::move(listener));
        };
    } catch (...) {
        return {};
    }
    return port;
}

std::string HudPresentationCoordinator::active_caption_locale(
    timeline::TimelineCaptionChannel channel) const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    return impl_->active_caption_locale(channel);
}

settings::HudApplyPort HudPresentationCoordinator::settings_port() noexcept {
    settings::HudApplyPort port;
    if (impl_ == nullptr) {
        return port;
    }
    try {
        auto lease = impl_->acquire_port_lease(true);
        if (lease == nullptr) {
            return port;
        }
        HMODULE module_pin = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Impl::thread_entry), &module_pin)) {
            return port;
        }
        port.module_pin = hud::detail::PortModulePin(module_pin);
        port.apply = [lease, impl = impl_](
                         const settings::SettingsState& state,
                         hud::HudScene& applied_scene) {
            (void)lease;
            return impl->apply_settings(state, applied_scene);
        };
    } catch (...) {
        return {};
    }
    return port;
}

bool HudPresentationCoordinator::request_resource(
    const settings::ResourceRequest& request) noexcept {
    if (impl_ == nullptr) {
        return false;
    }
    try {
        std::shared_ptr<settings::SettingsController> controller;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->started || impl_->exited) {
                return false;
            }
            controller = impl_->settings_controller;
        }
        return controller != nullptr && controller->request_resource(request);
    } catch (...) {
        return false;
    }
}

settings::ResourceSnapshot HudPresentationCoordinator::resource_snapshot()
    const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    try {
        std::shared_ptr<settings::SettingsController> controller;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                impl_->exited) {
                return {};
            }
            controller = impl_->settings_controller;
        }
        return controller != nullptr ? controller->resource_snapshot()
                                     : settings::ResourceSnapshot{};
    } catch (...) {
        return {};
    }
}

resources::ManagerError HudPresentationCoordinator::query_selected_at_time(
    const std::string& resource_id,
    const std::string& audio_id,
    double position_seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_ == nullptr) {
        return resources::ManagerError::invalid_state;
    }
    try {
        std::shared_ptr<LanguageResourceService> service;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->production_resources || !impl_->started ||
                impl_->exited) {
                return resources::ManagerError::invalid_state;
            }
            service = impl_->resource_service;
        }
        if (service == nullptr) {
            return resources::ManagerError::invalid_state;
        }
        const auto query_started = std::chrono::steady_clock::now();
        const resources::ManagerError error =
            service->query_selected_at_time(
                resource_id, audio_id, position_seconds, result);
        impl_->record_query(query_started, result.ok());
        return error;
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError HudPresentationCoordinator::query_at_time_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    double position_seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_ == nullptr || locale.empty()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        std::shared_ptr<LanguageResourceService> service;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->production_resources || !impl_->started ||
                impl_->exited) {
                return resources::ManagerError::invalid_state;
            }
            service = impl_->resource_service;
        }
        if (service == nullptr) {
            return resources::ManagerError::invalid_state;
        }
        const auto query_started = std::chrono::steady_clock::now();
        const resources::ManagerError error =
            service->query_at_time_by_locale(
                locale, resource_id, audio_id, position_seconds, result);
        impl_->record_query(query_started, result.ok());
        return error;
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError HudPresentationCoordinator::query_by_cue_id_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_ == nullptr || locale.empty()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        std::shared_ptr<LanguageResourceService> service;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->production_resources || !impl_->started ||
                impl_->exited) {
                return resources::ManagerError::invalid_state;
            }
            service = impl_->resource_service;
        }
        if (service == nullptr) {
            return resources::ManagerError::invalid_state;
        }
        const auto query_started = std::chrono::steady_clock::now();
        const resources::ManagerError error =
            service->query_by_cue_id_by_locale(
                locale, resource_id, audio_id, cue_id, result);
        impl_->record_query(query_started, result.ok());
        return error;
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError HudPresentationCoordinator::query_at_time_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    double position_seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_ == nullptr || path.empty()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        std::shared_ptr<LanguageResourceService> service;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->production_resources || !impl_->started ||
                impl_->exited) {
                return resources::ManagerError::invalid_state;
            }
            service = impl_->resource_service;
        }
        if (service == nullptr) {
            return resources::ManagerError::invalid_state;
        }
        const auto query_started = std::chrono::steady_clock::now();
        const resources::ManagerError error =
            service->query_at_time_by_path(
                path, resource_id, audio_id, position_seconds, result);
        impl_->record_query(query_started, result.ok());
        return error;
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError HudPresentationCoordinator::query_by_cue_id_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_ == nullptr || path.empty()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        std::shared_ptr<LanguageResourceService> service;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->stop_signal.load(std::memory_order_acquire) ||
                !impl_->production_resources || !impl_->started ||
                impl_->exited) {
                return resources::ManagerError::invalid_state;
            }
            service = impl_->resource_service;
        }
        if (service == nullptr) {
            return resources::ManagerError::invalid_state;
        }
        const auto query_started = std::chrono::steady_clock::now();
        const resources::ManagerError error =
            service->query_by_cue_id_by_path(
                path, resource_id, audio_id, cue_id, result);
        impl_->record_query(query_started, result.ok());
        return error;
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

CoordinatorDiagnostics HudPresentationCoordinator::diagnostics() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->diagnostics;
}

QueryDiagnostics HudPresentationCoordinator::query_diagnostics() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    QueryDiagnostics result;
    result.query_count = impl_->query_count;
    result.hit_count = impl_->query_hit_count;
    result.last_latency_ms = impl_->query_last_latency_ms;
    result.max_latency_ms = impl_->query_max_latency_ms;
    if (result.query_count != 0) {
        result.average_latency_ms =
            impl_->query_total_latency_ms /
            static_cast<double>(result.query_count);
    }
    return result;
}

hud::HudScene HudPresentationCoordinator::current_scene() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->current_scene;
}

std::weak_ptr<settings::SettingsController>
HudPresentationCoordinator::settings_controller() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    try {
        std::lock_guard lock(impl_->mutex);
        return impl_->settings_controller;
    } catch (...) {
        return {};
    }
}

void HudPresentationCoordinator::request_stop() noexcept {
    if (impl_ == nullptr) {
        return;
    }
    impl_->stop_signal.store(true, std::memory_order_release);
    const HANDLE event = impl_->stop_event.load(std::memory_order_acquire);
    if (event != nullptr) {
        SetEvent(event);
    }
}

bool HudPresentationCoordinator::wait_until_ready(
    std::uint32_t timeout_ms) noexcept {
    if (impl_ == nullptr) {
        return false;
    }
    try {
        std::unique_lock lock(impl_->mutex);
        if (impl_->starting) {
            impl_->state_changed.wait_for(
                lock, std::chrono::milliseconds(timeout_ms), [this]() {
                    return !impl_->starting || impl_->exited;
                });
        }
        return impl_->started && !impl_->exited;
    } catch (...) {
        return false;
    }
}

bool HudPresentationCoordinator::wait_until_exited(std::uint32_t timeout_ms) noexcept {
    if (impl_ == nullptr) {
        return true;
    }
    try {
        const ULONGLONG started = GetTickCount64();
        HANDLE thread = nullptr;
        {
            std::unique_lock lock(impl_->mutex);
            if (!impl_->state_changed.wait_for(
                    lock,
                    std::chrono::milliseconds(timeout_ms),
                    [this]() { return impl_->exited; })) {
                return false;
            }
            thread = impl_->worker_thread.load(std::memory_order_acquire);
        }
        if (thread == nullptr) {
            return true;
        }
        const ULONGLONG elapsed = GetTickCount64() - started;
        const DWORD remaining = elapsed >= timeout_ms
            ? 0
            : static_cast<DWORD>(timeout_ms - elapsed);
        return WaitForSingleObject(thread, remaining) == WAIT_OBJECT_0;
    } catch (...) {
        return false;
    }
}

}  // namespace leonidaradio::runtime
