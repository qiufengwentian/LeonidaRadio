#include "runtime/hud_presentation_coordinator.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <new>
#include <string>
#include <utility>

namespace leonidaradio::runtime {

namespace {

constexpr wchar_t kCompanionDirectory[] = L"LeonidaRadio";
constexpr wchar_t kConfigDirectory[] = L"config";
constexpr wchar_t kSettingsFile[] = L"settings.json";
constexpr wchar_t kFontsDirectory[] = L"fonts";
constexpr wchar_t kMapleFile[] = L"Maple.ttf";
constexpr std::uint32_t kCleanupTimeoutMs = 5000;
constexpr int kInitialHanSpacingPercent = -40;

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
    const std::wstring directory = module_directory(module);
    if (directory.empty()) {
        return {};
    }
    try {
        std::filesystem::path path(directory);
        path /= kCompanionDirectory;
        path /= std::wstring(leaf);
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

}  // namespace

struct HudPresentationCoordinator::Impl {
    using LogSink = void (*)(void* context, const char* line) noexcept;

    std::atomic<std::uint32_t> references{1};
    std::atomic<bool> stop_signal{false};
    mutable std::mutex mutex;
    std::condition_variable state_changed;
    bool started = false;
    bool exited = false;
    std::wstring font_path;
    HMODULE module = nullptr;
    LogSink log_sink = nullptr;
    void* log_context = nullptr;

    std::shared_ptr<hud::HudOverlay> overlay;
    std::unique_ptr<settings::SettingsController> settings_controller;
    CoordinatorDiagnostics diagnostics;
    hud::HudScene current_scene;
    hud::HudScene published_scene;
    bool has_published_scene = false;
    settings::SettingsState settings_state = settings::default_settings();
    bool settings_accepted = false;
    bool settings_changed = false;
    bool has_timeline_scene = false;
    bool use_owner_sample_scene = false;
    hud::HudScene timeline_scene;
    HANDLE stop_event = nullptr;
    HMODULE worker_module = nullptr;
    HANDLE worker_thread = nullptr;

    ~Impl() noexcept {
        if (stop_event != nullptr) {
            CloseHandle(stop_event);
        }
        if (worker_thread != nullptr) {
            CloseHandle(worker_thread);
        }
    }

    void retain() noexcept {
        references.fetch_add(1, std::memory_order_relaxed);
    }

    void release() noexcept {
        if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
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
        diagnostics.resource_unavailable_reported = true;
    }

    bool compose_locked(hud::HudScene& out) const noexcept {
        if (!has_timeline_scene && !use_owner_sample_scene) {
            return false;
        }
        out = has_timeline_scene ? timeline_scene : hud::HudScene::first_screen(
            std::filesystem::path(font_path));
        out.font_path = font_path;
        out.spacing_percent = settings_state.han_spacing_percent;
        return true;
    }

    bool publish_locked(
        bool from_timeline,
        hud::HudSceneCommitToken commit = {}) noexcept {
        if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
            return false;
        }
        hud::HudScene desired;
        if (!compose_locked(desired)) {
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
        if (accepted) {
            published_scene = desired;
            has_published_scene = true;
            current_scene = desired;
            diag.spacing_percent = desired.spacing_percent;
            diag.font_path = font_path;
            diag.last_error.clear();
            if (from_timeline) {
                ++diag.timeline_applied_count;
            } else {
                ++diag.settings_applied_count;
            }
        } else {
            ++diag.rejected_count;
            diag.last_error = "HUD overlay rejected composed scene";
        }
        return accepted;
    }

    bool apply_settings(
        const settings::SettingsState& state,
        hud::HudScene& applied_scene) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire)) {
                return false;
            }
            const bool changed = settings_changed ||
                state.han_spacing_percent != settings_state.han_spacing_percent;
            settings_state = state;
            if (!changed) {
                if (has_published_scene) {
                    applied_scene = published_scene;
                }
                settings_accepted = true;
                diagnostics.settings_active = true;
                return true;
            }
            if (!publish_locked(false)) {
                settings_accepted = false;
                diagnostics.last_error = "HUD settings port rejected state";
                return false;
            }
            settings_accepted = true;
            settings_changed = true;
            diagnostics.settings_active = true;
            applied_scene = published_scene;
            return true;
        } catch (...) {
            std::lock_guard lock(mutex);
            diagnostics.last_error = "settings apply exception";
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
            timeline_scene = scene;
            has_timeline_scene = true;
            if (!publish_locked(true, commit)) {
                timeline_scene = previous_scene;
                has_timeline_scene = had_timeline_scene;
                return false;
            }
            return true;
        } catch (...) {
            std::lock_guard lock(mutex);
            diagnostics.last_error = "timeline publish exception";
            return false;
        }
    }

    timeline::TimelinePresentationObservation observe_timeline() const noexcept {
        timeline::TimelinePresentationObservation observation;
        try {
            std::lock_guard lock(mutex);
            if (!has_published_scene || overlay == nullptr) {
                return observation;
            }
            const auto diag = overlay->diagnostics();
            if (!diag.running) {
                observation.observed = true;
                observation.unavailable = true;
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

    void release_external_references() noexcept {
        auto settings = std::move(settings_controller);
        {
            std::lock_guard lock(mutex);
            diagnostics.settings_active = false;
        }
        if (settings) {
            settings->request_stop();
            (void)settings->wait_until_exited(kCleanupTimeoutMs);
        }
        settings.reset();
        {
            std::lock_guard lock(mutex);
            overlay.reset();
        }
    }

    void run() noexcept {
        const HANDLE stop_handle = stop_event;
        if (stop_handle != nullptr) {
            (void)WaitForSingleObject(stop_handle, INFINITE);
        }
        try {
            release_external_references();
            emit_log("event=presentation result=ok state=exited");
        } catch (...) {
            diagnostics.last_error = "presentation cleanup exception";
        }
        {
            std::lock_guard lock(mutex);
            exited = true;
            diagnostics.running = false;
            diagnostics.stop_requested = true;
            diagnostics.exited = true;
        }
        state_changed.notify_all();
        release();
    }

    static DWORD WINAPI thread_entry(void* raw) noexcept {
        auto* self = static_cast<Impl*>(raw);
        if (self == nullptr) {
            return 0;
        }
        HMODULE module_ref = self->worker_module;
        self->run();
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
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->started) {
            return false;
        }
        if (impl_->stop_signal.load(std::memory_order_acquire)) {
            return false;
        }
        const std::wstring font = companion_path(
            module, std::wstring(kFontsDirectory) + L"\\" + kMapleFile);
        const std::wstring config = companion_path(
            module, std::wstring(kConfigDirectory) + L"\\" + kSettingsFile);
        if (font.empty() || config.empty()) {
            return false;
        }

        HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop == nullptr) {
            return false;
        }
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &self) || self == nullptr) {
            CloseHandle(stop);
            return false;
        }

        impl_->module = module;
        impl_->font_path = font;
        impl_->log_sink = log_sink;
        impl_->log_context = log_context;
        impl_->overlay = std::move(overlay);
        impl_->stop_event = stop;
        impl_->worker_module = self;
        impl_->started = true;
        impl_->diagnostics.running = true;
        impl_->diagnostics.font_path = font;
        impl_->settings_state.han_spacing_percent = kInitialHanSpacingPercent;
        impl_->use_owner_sample_scene = true;

        settings::HudApplyPort port;
        port.apply = [impl = impl_](const settings::SettingsState& state,
                                    hud::HudScene& applied_scene) {
            return impl->apply_settings(state, applied_scene);
        };
        settings::SettingsOptions options;
        options.config_path = config;
        options.font_path = font;
        options.hold_module_reference = true;
        options.hud_port = std::move(port);
        std::unique_ptr<settings::SettingsController> controller;
        if (!settings::SettingsController::start(options, controller) ||
            controller == nullptr) {
            impl_->started = false;
            impl_->diagnostics.running = false;
            impl_->overlay.reset();
            impl_->stop_event = nullptr;
            FreeLibrary(self);
            impl_->worker_module = nullptr;
            CloseHandle(stop);
            impl_->emit_log("event=settings result=failed reason=start_failed");
            return false;
        }
        impl_->settings_controller = std::move(controller);
        impl_->diagnostics.settings_active = true;
        impl_->emit_settings_log(
            impl_->settings_controller->diagnostics().load_status);
        impl_->retain();
        const HANDLE thread = CreateThread(
            nullptr, 0, &Impl::thread_entry, impl_, 0, nullptr);
        if (thread == nullptr) {
            impl_->release();
            impl_->stop_event = nullptr;
            FreeLibrary(self);
            impl_->worker_module = nullptr;
            CloseHandle(stop);
            impl_->started = false;
            impl_->diagnostics.running = false;
            impl_->diagnostics.settings_active = false;
            return false;
        }
        impl_->worker_thread = thread;
        impl_->emit_resource_unavailable();
        return true;
    } catch (...) {
        return false;
    }
}

timeline::TimelineScenePort HudPresentationCoordinator::timeline_port() noexcept {
    timeline::TimelineScenePort port;
    if (impl_ == nullptr) {
        return port;
    }
    port.publish = [impl = impl_](
                       const hud::HudScene& scene,
                       hud::HudSceneCommitToken commit) {
        return impl->publish_timeline(scene, commit);
    };
    port.observe = [impl = impl_]() {
        return impl->observe_timeline();
    };
    return port;
}

CoordinatorDiagnostics HudPresentationCoordinator::diagnostics() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->diagnostics;
}

hud::HudScene HudPresentationCoordinator::current_scene() const noexcept {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->mutex);
    return impl_->current_scene;
}

void HudPresentationCoordinator::request_stop() noexcept {
    if (impl_ == nullptr) {
        return;
    }
    impl_->stop_signal.store(true, std::memory_order_release);
    const HANDLE event = impl_->stop_event;
    if (event != nullptr) {
        SetEvent(event);
    }
}

bool HudPresentationCoordinator::wait_until_exited(std::uint32_t timeout_ms) noexcept {
    if (impl_ == nullptr) {
        return true;
    }
    try {
        std::unique_lock lock(impl_->mutex);
        impl_->state_changed.wait_for(
            lock, std::chrono::milliseconds(timeout_ms),
            [this]() { return impl_->exited; });
        return impl_->exited;
    } catch (...) {
        return false;
    }
}

}  // namespace leonidaradio::runtime
