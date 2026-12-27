#include "runtime/hud_presentation_coordinator.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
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

bool same_settings_state(
    const settings::SettingsState& left,
    const settings::SettingsState& right) noexcept {
    return left.schema_version == right.schema_version &&
           left.ui_language == right.ui_language &&
           left.han_spacing_percent == right.han_spacing_percent &&
           left.lyrics_mode == right.lyrics_mode &&
           left.bottom_caption_mode == right.bottom_caption_mode &&
           left.bilingual_order == right.bilingual_order;
}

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
    std::unique_ptr<settings::SettingsController> settings_controller;
    CoordinatorDiagnostics diagnostics;
    hud::HudScene current_scene;
    hud::HudScene published_scene;
    bool has_published_scene = false;
    std::uint64_t expected_scene_revision = 0;
    settings::SettingsState settings_state = settings::default_settings();
    bool settings_accepted = false;
    bool has_timeline_scene = false;
    bool use_owner_sample_scene = false;
    hud::HudScene timeline_scene;
    std::atomic<HANDLE> stop_event{nullptr};
    HMODULE worker_module = nullptr;
    std::atomic<HANDLE> worker_thread{nullptr};
    std::size_t external_port_references = 0;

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

    bool compose_locked(
        const settings::SettingsState& state,
        hud::HudScene& out) const noexcept {
        try {
            if (!has_timeline_scene && !use_owner_sample_scene) {
                return false;
            }
            out = has_timeline_scene
                ? timeline_scene
                : hud::HudScene::first_screen(std::filesystem::path(font_path));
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

    bool apply_settings(
        const settings::SettingsState& state,
        hud::HudScene& applied_scene) noexcept {
        try {
            std::lock_guard lock(mutex);
            if (stop_signal.load(std::memory_order_acquire) || overlay == nullptr) {
                return false;
            }
            if (!overlay->diagnostics().running) {
                diagnostics.last_error = "HUD overlay is unavailable";
                return false;
            }
            if (settings_accepted && has_published_scene &&
                same_settings_state(settings_state, state)) {
                applied_scene = published_scene;
                diagnostics.settings_active = true;
                return true;
            }
            if (!publish_locked(false, state)) {
                diagnostics.last_error = "HUD settings port rejected state";
                return false;
            }
            settings_state = state;
            settings_accepted = true;
            diagnostics.settings_active = true;
            applied_scene = published_scene;
            return true;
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
            timeline_scene = scene;
            has_timeline_scene = true;
            if (!publish_locked(true, settings_state, commit)) {
                timeline_scene = previous_scene;
                has_timeline_scene = had_timeline_scene;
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

    void release_external_references() noexcept {
        std::unique_ptr<settings::SettingsController> settings;
        {
            std::lock_guard lock(mutex);
            settings = std::move(settings_controller);
            diagnostics.settings_active = false;
        }
        if (settings != nullptr) {
            settings->request_stop();
            // The module stays pinned until the settings UI thread has really
            // exited. A bounded wait must never be treated as proof of exit.
            while (!settings->wait_until_exited(INFINITE)) {
                Sleep(10);
            }
            settings.reset();
        }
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

    void run() noexcept {
        const HANDLE stop_handle = stop_event.load(std::memory_order_acquire);
        if (stop_handle != nullptr) {
            (void)WaitForSingleObject(stop_handle, INFINITE);
        }
        {
            std::unique_lock lock(mutex);
            state_changed.wait(lock, [this]() { return !starting; });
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
        {
            std::lock_guard lock(mutex);
            exited = true;
            diagnostics.running = false;
            diagnostics.stop_requested = true;
            diagnostics.exited = true;
        }
        state_changed.notify_all();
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
            impl->diagnostics.running = true;
            impl->diagnostics.font_path = font;
            impl->current_scene = {};
            impl->published_scene = {};
            impl->has_published_scene = false;
            impl->expected_scene_revision = 0;
            impl->settings_state = settings::default_settings();
            impl->settings_accepted = false;
            impl->has_timeline_scene = false;
            impl->use_owner_sample_scene = true;
            impl->timeline_scene = {};
            impl->exited = false;
        }

        internal_lease = impl->acquire_port_lease(false);
        if (internal_lease == nullptr) {
            return cleanup_failed_start_without_worker();
        }
        settings::HudApplyPort port;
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
        std::unique_ptr<settings::SettingsController> controller;
        const bool settings_started =
            settings::SettingsController::start(options, controller) &&
            controller != nullptr;
        internal_lease.reset();
        if (!settings_started) {
            const bool failed = fail_after_worker_created();
            impl->emit_log("event=settings result=failed reason=start_failed");
            return failed;
        }

        {
            std::lock_guard lock(impl->mutex);
            impl->settings_controller = std::move(controller);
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
    } catch (...) {
        return {};
    }
    return port;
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
    const HANDLE event = impl_->stop_event.load(std::memory_order_acquire);
    if (event != nullptr) {
        SetEvent(event);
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
