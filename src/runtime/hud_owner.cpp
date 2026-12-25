#include "runtime/hud_owner.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <utility>

namespace leonidaradio::runtime {

namespace {

constexpr wchar_t kCompanionDirectory[] = L"LeonidaRadio";
constexpr wchar_t kFontsDirectory[] = L"fonts";
constexpr wchar_t kMapleFile[] = L"Maple.ttf";
constexpr std::uint32_t kStartupTimeoutMs = 5000;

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

std::wstring maple_font_path(HMODULE module) noexcept {
    const std::wstring directory = module_directory(module);
    if (directory.empty()) {
        return {};
    }
    try {
        std::filesystem::path path(directory);
        path /= kCompanionDirectory;
        path /= kFontsDirectory;
        path /= kMapleFile;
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

const char* overlay_error_name(hud::OverlayError error) noexcept {
    using hud::OverlayError;
    switch (error) {
        case OverlayError::none:
            return "none";
        case OverlayError::invalid_argument:
            return "invalid_argument";
        case OverlayError::thread_failed:
            return "thread_failed";
        case OverlayError::startup_timeout:
            return "startup_timeout";
        case OverlayError::font_file_not_found:
            return "font_file_not_found";
        case OverlayError::font_unsupported:
            return "font_unsupported";
        case OverlayError::font_invalid_face:
            return "font_invalid_face";
        case OverlayError::font_family_mismatch:
            return "font_family_mismatch";
        case OverlayError::font_missing_glyph:
            return "font_missing_glyph";
        case OverlayError::directwrite_unavailable:
            return "directwrite_unavailable";
        case OverlayError::window_class_failed:
            return "window_class_failed";
        case OverlayError::window_create_failed:
            return "window_create_failed";
        case OverlayError::device_unavailable:
            return "device_unavailable";
        case OverlayError::graphics_unavailable:
            return "graphics_unavailable";
        case OverlayError::composition_unavailable:
            return "composition_unavailable";
        case OverlayError::render_failed:
            return "render_failed";
    }
    return "render_failed";
}

}  // namespace

struct HudOwner::Impl {
    std::atomic<std::uint32_t> references{1};
    mutable std::mutex mutex;
    std::condition_variable state_changed;
    bool start_attempted = false;
    HudOwnerState state = HudOwnerState::stopped;
    bool overlay_started = false;
    hud::OverlayError start_error = hud::OverlayError::none;
    std::string error_detail;
    std::wstring font_path;
    HMODULE install_module = nullptr;
    LogSink log_sink = nullptr;
    void* log_context = nullptr;
    HMODULE owner_module = nullptr;
    std::shared_ptr<hud::HudOverlay> overlay;
    hud::HudOverlayDiagnostics last_overlay;
    bool has_last_overlay = false;
    std::atomic<bool> stop_requested{false};
    std::atomic<HANDLE> stop_event{nullptr};
    std::atomic<HANDLE> hud_exit_event{nullptr};
    std::atomic<bool> log_emitted{false};
    std::atomic<bool> owner_exited{false};
    std::atomic<bool> observer_retired{false};
    std::atomic<bool> cleanup_finished{false};

    ~Impl() noexcept {
        overlay.reset();
        const HANDLE stop_handle = stop_event.exchange(nullptr, std::memory_order_acq_rel);
        const HANDLE hud_exit_handle = hud_exit_event.exchange(nullptr, std::memory_order_acq_rel);
        if (stop_handle != nullptr) {
            CloseHandle(stop_handle);
        }
        if (hud_exit_handle != nullptr) {
            CloseHandle(hud_exit_handle);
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

    // The HUD worker owns its exit observer contract. This context stays alive
    // through that callback even after the wrapper and owner thread are gone.
    static void observe_hud_exit(void* context) noexcept {
        auto* self = static_cast<Impl*>(context);
        if (self == nullptr) {
            return;
        }
        std::shared_ptr<hud::HudOverlay> active;
        try {
            {
                std::lock_guard lock(self->mutex);
                active = std::move(self->overlay);
            }
        } catch (...) {
        }
        if (active != nullptr) {
            self->record_overlay_diagnostics();
            while (active.use_count() > 1) {
                Sleep(1);
            }
            active.reset();
        }
        const HANDLE event = self->hud_exit_event.load(std::memory_order_acquire);
        if (event != nullptr) {
            SetEvent(event);
        }
        self->observer_retired.store(true, std::memory_order_release);
        self->cleanup_finished.store(true, std::memory_order_release);
        self->release();
    }

    void emit_log(const std::string& line) noexcept {
        if (log_emitted.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        LogSink sink = nullptr;
        void* context = nullptr;
        {
            std::lock_guard lock(mutex);
            sink = log_sink;
            context = log_context;
        }
        if (sink != nullptr) {
            sink(context, line.c_str());
        }
    }

    void emit_success(const hud::HudOverlayDiagnostics& diagnostics) noexcept {
        try {
            std::string line;
            line.reserve(320);
            line += "event=hud result=ok state=running";
            line += " font_path=" + quoted_log_value(wide_to_utf8(font_path));
            line += " font_family=" + quoted_log_value(diagnostics.font_family);
            line += " backend=" + quoted_log_value(diagnostics.backend);
            line += " window_created=" + std::string(diagnostics.window_created ? "1" : "0");
            line += " graphics_ready=" + std::string(diagnostics.graphics_ready ? "1" : "0");
            line += " visible=" + std::string(diagnostics.visible ? "1" : "0");
            line += " draw_count=" + std::to_string(diagnostics.draw_count);
            line += " line_layout_builds=" + std::to_string(diagnostics.line_layout_builds);
            emit_log(line);
        } catch (...) {
        }
    }

    void emit_failure(hud::OverlayError error, std::string_view detail) noexcept {
        try {
            std::string line;
            line.reserve(256);
            line += "event=hud result=failed state=failed reason=";
            line += overlay_error_name(error);
            line += " detail=" + quoted_log_value(detail);
            line += " font_path=" + quoted_log_value(wide_to_utf8(font_path));
            emit_log(line);
        } catch (...) {
        }
    }

    void set_state(HudOwnerState next, std::string detail = {}) noexcept {
        try {
            {
                std::lock_guard lock(mutex);
                state = next;
                if (!detail.empty()) {
                    error_detail = std::move(detail);
                }
            }
            state_changed.notify_all();
        } catch (...) {
        }
    }

    void record_overlay_diagnostics() noexcept {
        try {
            std::lock_guard lock(mutex);
            if (overlay != nullptr) {
                last_overlay = overlay->diagnostics();
            } else if (observer_retired.load(std::memory_order_acquire)) {
                return;
            }
            if (has_last_overlay || overlay != nullptr) {
                has_last_overlay = true;
            }
        } catch (...) {
        }
    }

    void stop_overlay() noexcept {
        std::shared_ptr<hud::HudOverlay> active;
        {
            std::lock_guard lock(mutex);
            active = overlay;
        }
        if (active != nullptr) {
            active->request_stop();
        }
    }

    void finish_overlay(HudOwnerState next, std::string detail = {}) noexcept {
        try {
            {
                std::lock_guard lock(mutex);
                if (overlay != nullptr) {
                    last_overlay = overlay->diagnostics();
                    has_last_overlay = true;
                }
                state = next;
                if (!detail.empty()) {
                    error_detail = std::move(detail);
                }
            }
            state_changed.notify_all();
        } catch (...) {
        }
    }

    void run() noexcept {
        bool logged = false;
        try {
            {
                std::lock_guard lock(mutex);
                state = HudOwnerState::starting;
                font_path = maple_font_path(install_module);
                overlay_started = false;
                start_error = hud::OverlayError::none;
                error_detail.clear();
            }
            state_changed.notify_all();

            if (stop_requested.load(std::memory_order_acquire)) {
                set_state(HudOwnerState::stopped);
                emit_log("event=hud result=cancelled state=stopped reason=stop_requested");
                return;
            }

            const hud::HudScene scene =
                hud::HudScene::first_screen(std::filesystem::path(font_path));
            hud::HudOverlayOptions options;
            options.hold_module_reference = true;
            options.exit_observer = &Impl::observe_hud_exit;
            options.exit_observer_context = this;

            std::unique_ptr<hud::HudOverlay> created;
            hud::OverlayError error = hud::HudOverlay::start(
                scene, options, created, kStartupTimeoutMs);
            if (error == hud::OverlayError::none && created == nullptr) {
                error = hud::OverlayError::thread_failed;
            }
            if (error != hud::OverlayError::none) {
                std::string failure_detail;
                {
                    std::lock_guard lock(mutex);
                    state = HudOwnerState::failed;
                    start_error = error;
                    overlay_started = false;
                    error_detail = overlay_error_name(error);
                    failure_detail = overlay_error_name(error);
                }
                state_changed.notify_all();
                emit_failure(error, failure_detail);
                logged = true;
                return;
            }

            const hud::HudOverlayDiagnostics initial = created->diagnostics();
            {
                std::lock_guard lock(mutex);
                overlay = std::shared_ptr<hud::HudOverlay>(std::move(created));
                overlay_started = true;
                start_error = hud::OverlayError::none;
                error_detail.clear();
            }
            emit_success(initial);
            logged = true;
            {
                std::lock_guard lock(mutex);
                state = HudOwnerState::running;
            }
            state_changed.notify_all();

            const HANDLE stop_handle = stop_event.load(std::memory_order_acquire);
            const HANDLE hud_exit_handle = hud_exit_event.load(std::memory_order_acquire);
            HANDLE handles[2] = {stop_handle, hud_exit_handle};
            const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            stop_overlay();
            if (wait == WAIT_OBJECT_0 + 1) {
                std::string failure;
                {
                    std::lock_guard lock(mutex);
                    record_overlay_diagnostics();
                    failure = last_overlay.last_error.empty()
                        ? "HUD overlay worker exited unexpectedly"
                        : last_overlay.last_error;
                }
                finish_overlay(HudOwnerState::failed, std::move(failure));
            } else if (wait == WAIT_OBJECT_0) {
                finish_overlay(HudOwnerState::stopped);
            } else {
                finish_overlay(HudOwnerState::failed, "HUD owner wait failed");
            }
        } catch (...) {
            stop_overlay();
            finish_overlay(HudOwnerState::failed, "HUD owner worker exception");
            if (!logged) {
                emit_failure(hud::OverlayError::render_failed, "HUD owner worker exception");
            }
        }
        // owner_exited 在退出原因已写入状态后发布；wait_until_exited 观察到
        // 它就表示 diagnostics() 已能读取最终状态，不会再等待线程自释放。
        while (!observer_retired.load(std::memory_order_acquire)) {
            Sleep(1);
        }
        cleanup_finished.store(true, std::memory_order_release);
        state_changed.notify_all();
        owner_exited.store(true, std::memory_order_release);
    }

    static DWORD WINAPI thread_entry(void* raw) noexcept {
        auto* impl = static_cast<Impl*>(raw);
        if (impl == nullptr) {
            return 0;
        }
        HMODULE module = impl->owner_module;
        impl->retain();
        impl->run();
        // worker 的退出观察者持有一份引用，并已等待外部 overlay 引用释放。
        // owner 线程退出前再次确认观察者已归还引用，避免回调访问已释放上下文。
        while (!impl->observer_retired.load(std::memory_order_acquire)) {
            Sleep(1);
        }
        impl->release();
        impl->release();
        if (module != nullptr) {
            FreeLibraryAndExitThread(module, 0);
        }
        return 0;
    }
};
HudOwner::HudOwner() noexcept
    : impl_(new (std::nothrow) Impl()) {}

HudOwner::~HudOwner() noexcept {
    if (impl_) {
        request_stop();
        // 包装对象和 owner 线程各持一份引用。这里只归还包装对象的引用，
        // 不等待线程、HUD worker 或外部 shared_ptr，可在卸载回调中非阻塞调用。
        // 先放弃 unique_ptr 的所有权，避免其析构再次无条件 delete Impl。
        Impl* impl = impl_.release();
        impl->release();
    }
}
bool HudOwner::start(HMODULE module, LogSink log_sink, void* log_context) noexcept {
    if (!impl_ || module == nullptr) {
        return false;
    }
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->start_attempted) {
            return impl_->owner_module != nullptr;
        }
        impl_->start_attempted = true;
        impl_->install_module = module;
        impl_->log_sink = log_sink;
        impl_->log_context = log_context;

        HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE hud_exit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop == nullptr || hud_exit == nullptr) {
            if (stop != nullptr) CloseHandle(stop);
            if (hud_exit != nullptr) CloseHandle(hud_exit);
            return false;
        }
        impl_->stop_event.store(stop, std::memory_order_release);
        impl_->hud_exit_event.store(hud_exit, std::memory_order_release);
        if (impl_->stop_requested.load(std::memory_order_acquire)) {
            SetEvent(stop);
        }

        HMODULE self = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &self) || self == nullptr) {
            impl_->start_attempted = false;
            return false;
        }
        impl_->owner_module = self;
        impl_->retain();
        impl_->retain();
        const HANDLE thread = CreateThread(
            nullptr, 0, &Impl::thread_entry, impl_.get(), 0, nullptr);
        if (thread == nullptr) {
            impl_->owner_module = nullptr;
            FreeLibrary(self);
            impl_->release();
            impl_->release();
            return false;
        }
        CloseHandle(thread);
        return true;
    } catch (...) {
        return false;
    }
}

bool HudOwner::wait_until_ready(std::uint32_t timeout_ms) noexcept {
    if (!impl_) {
        return false;
    }
    try {
        std::unique_lock lock(impl_->mutex);
        if (!impl_->start_attempted) {
            return false;
        }
        const auto ready = [this]() {
            return impl_->state != HudOwnerState::starting;
        };
        if (impl_->state != HudOwnerState::starting) {
            return impl_->state == HudOwnerState::running && impl_->overlay != nullptr;
        }
        impl_->state_changed.wait_for(
            lock, std::chrono::milliseconds(timeout_ms), ready);
        return impl_->state == HudOwnerState::running && impl_->overlay != nullptr;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<hud::HudOverlay> HudOwner::overlay() const noexcept {
    if (!impl_) {
        return {};
    }
    try {
        std::lock_guard lock(impl_->mutex);
        return impl_->overlay;
    } catch (...) {
        return {};
    }
}

bool HudOwner::set_scene(const hud::HudScene& scene) noexcept {
    if (!impl_) {
        return false;
    }
    try {
        std::shared_ptr<hud::HudOverlay> active;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->state != HudOwnerState::running ||
                impl_->stop_requested.load(std::memory_order_acquire)) {
                return false;
            }
            active = impl_->overlay;
        }
        return active != nullptr && active->set_scene(scene);
    } catch (...) {
        return false;
    }
}

void HudOwner::request_stop() noexcept {
    if (!impl_) {
        return;
    }
    impl_->stop_requested.store(true, std::memory_order_release);
    const HANDLE event = impl_->stop_event.load(std::memory_order_acquire);
    if (event != nullptr) {
        SetEvent(event);
    }
}

bool HudOwner::wait_until_exited(std::uint32_t timeout_ms) noexcept {
    if (!impl_) {
        return true;
    }
    try {
        std::unique_lock lock(impl_->mutex);
        const bool finished = impl_->state_changed.wait_for(
            lock,
            std::chrono::milliseconds(timeout_ms),
            [this]() {
                return impl_->owner_exited.load(std::memory_order_acquire);
            });
        return finished && impl_->owner_exited.load(std::memory_order_acquire);
    } catch (...) {
        return false;
    }
}

HudOwnerDiagnostics HudOwner::diagnostics() const noexcept {
    HudOwnerDiagnostics result;
    if (!impl_) {
        return result;
    }
    try {
        std::shared_ptr<hud::HudOverlay> active;
        {
            std::lock_guard lock(impl_->mutex);
            impl_->record_overlay_diagnostics();
            result.state = impl_->state;
            result.start_requested = impl_->start_attempted;
            result.overlay_started = impl_->overlay_started;
            result.stop_requested = impl_->stop_requested.load(std::memory_order_acquire);
            result.owner_exited = impl_->owner_exited.load(std::memory_order_acquire);
            result.start_error = impl_->start_error;
            result.error_detail = impl_->error_detail;
            result.font_path = wide_to_utf8(impl_->font_path);
            active = impl_->overlay;
            result.overlay = impl_->last_overlay;
        }
        if (active != nullptr) {
            active.reset();
        }
        if (result.overlay.worker_exited && result.error_detail.empty()) {
            result.error_detail = result.overlay.last_error;
        }
    } catch (...) {
    }
    return result;
}

}  // namespace leonidaradio::runtime
