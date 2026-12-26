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
    HMODULE thread_module = nullptr;
    HANDLE owner_thread = nullptr;
    std::shared_ptr<hud::HudOverlay> overlay;
    hud::HudOverlayDiagnostics last_overlay;
    bool has_last_overlay = false;
    std::atomic<bool> stop_requested{false};
    std::atomic<HANDLE> stop_event{nullptr};
    std::atomic<HANDLE> hud_exit_event{nullptr};
    std::atomic<bool> log_emitted{false};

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
        CloseThreadHandle(&owner_thread);
    }

    static void CloseThreadHandle(HANDLE* thread) noexcept {
        if (thread != nullptr && *thread != nullptr) {
            CloseHandle(*thread);
            *thread = nullptr;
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

    // 观察者运行在 HUD worker 线程上，只负责非阻塞地唤醒 owner 线程。
    // owner 线程会在 HUD worker 真实线程终止前一直持有 Impl 引用，因此这里
    // 不等待外部 shared_ptr，也不释放引用。
    static void observe_hud_exit(void* context) noexcept {
        auto* self = static_cast<Impl*>(context);
        if (self == nullptr) {
            return;
        }
        const HANDLE event = self->hud_exit_event.load(std::memory_order_acquire);
        if (event != nullptr) {
            SetEvent(event);
        }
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

    void wait_for_overlay_worker() noexcept {
        std::shared_ptr<hud::HudOverlay> active;
        {
            std::lock_guard lock(mutex);
            active = overlay;
        }
        if (active == nullptr) {
            return;
        }
        active->request_stop();
        while (!active->wait_until_exited(1000)) {
        }
        const hud::HudOverlayDiagnostics latest = active->diagnostics();
        {
            std::lock_guard lock(mutex);
            last_overlay = latest;
            has_last_overlay = true;
        }
    }

    void finish_overlay(HudOwnerState next, std::string detail = {}) noexcept {
        try {
            std::shared_ptr<hud::HudOverlay> active;
            {
                std::lock_guard lock(mutex);
                active = overlay;
            }
            hud::HudOverlayDiagnostics latest;
            bool has_latest = false;
            if (active != nullptr) {
                latest = active->diagnostics();
                has_latest = true;
            }
            active.reset();
            {
                std::lock_guard lock(mutex);
                if (has_latest) {
                    last_overlay = latest;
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

    // owner 线程在模块引用仍被持有时等待外部 shared_ptr 归还；卸载回调只
    // 调用 request_stop()，不会在这里等待或持有最终引用。
    void retire_overlay() noexcept {
        std::shared_ptr<hud::HudOverlay> owned;
        {
            std::lock_guard lock(mutex);
            owned = std::move(overlay);
        }
        if (owned == nullptr) {
            return;
        }
        while (owned.use_count() > 1) {
            Sleep(1);
        }
        owned.reset();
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
                logged = true;
            } else {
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
                    const std::string failure_detail = overlay_error_name(error);
                    {
                        std::lock_guard lock(mutex);
                        state = HudOwnerState::failed;
                        start_error = error;
                        overlay_started = false;
                        error_detail = failure_detail;
                    }
                    state_changed.notify_all();
                    emit_failure(error, failure_detail);
                    logged = true;
                } else {
                    std::shared_ptr<hud::HudOverlay> converted;
                    try {
                        converted = std::shared_ptr<hud::HudOverlay>(std::move(created));
                    } catch (...) {
                        if (created != nullptr) {
                            created->request_stop();
                            while (!created->wait_until_exited(1000)) {
                            }
                        }
                        throw;
                    }
                    const hud::HudOverlayDiagnostics initial = converted->diagnostics();
                    {
                        std::lock_guard lock(mutex);
                        overlay = std::move(converted);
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
                    const HANDLE hud_exit_handle =
                        hud_exit_event.load(std::memory_order_acquire);
                    HANDLE handles[2] = {stop_handle, hud_exit_handle};
                    const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                    stop_overlay();
                    wait_for_overlay_worker();
                    if (wait == WAIT_OBJECT_0 + 1) {
                        std::string failure;
                        {
                            std::lock_guard lock(mutex);
                            failure = has_last_overlay && !last_overlay.last_error.empty()
                                ? last_overlay.last_error
                                : "HUD overlay worker exited unexpectedly";
                        }
                        finish_overlay(HudOwnerState::failed, std::move(failure));
                    } else if (wait == WAIT_OBJECT_0) {
                        finish_overlay(HudOwnerState::stopped);
                    } else {
                        finish_overlay(HudOwnerState::failed, "HUD owner wait failed");
                    }
                }
            }
        } catch (...) {
            stop_overlay();
            wait_for_overlay_worker();
            finish_overlay(HudOwnerState::failed, "HUD owner worker exception");
            if (!logged) {
                emit_failure(hud::OverlayError::render_failed, "HUD owner worker exception");
            }
        }
        retire_overlay();
    }

    static DWORD WINAPI thread_entry(void* raw) noexcept {
        auto* impl = static_cast<Impl*>(raw);
        if (impl == nullptr) {
            return 0;
        }
        HMODULE module = impl->thread_module;
        impl->run();
        // 真实 HUD worker 线程及外部 overlay 引用都已结束，才归还线程引用
        // 并释放模块 pin；等待方以本线程句柄信号确认已真正退出。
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
            return impl_->owner_thread != nullptr;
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
            impl_->state = HudOwnerState::failed;
            impl_->start_error = hud::OverlayError::thread_failed;
            impl_->error_detail = overlay_error_name(impl_->start_error);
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
            impl_->state = HudOwnerState::failed;
            impl_->start_error = hud::OverlayError::thread_failed;
            impl_->error_detail = overlay_error_name(impl_->start_error);
            return false;
        }
        impl_->thread_module = self;
        impl_->retain();
        const HANDLE thread = CreateThread(
            nullptr, 0, &Impl::thread_entry, impl_.get(), 0, nullptr);
        if (thread == nullptr) {
            impl_->thread_module = nullptr;
            FreeLibrary(self);
            impl_->release();
            impl_->state = HudOwnerState::failed;
            impl_->start_error = hud::OverlayError::thread_failed;
            impl_->error_detail = overlay_error_name(impl_->start_error);
            return false;
        }
        impl_->owner_thread = thread;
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
        HANDLE thread = nullptr;
        {
            std::lock_guard lock(impl_->mutex);
            thread = impl_->owner_thread;
        }
        if (thread == nullptr) {
            return true;
        }
        return WaitForSingleObject(thread, timeout_ms) == WAIT_OBJECT_0;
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
        HANDLE thread = nullptr;
        {
            std::lock_guard lock(impl_->mutex);
            result.state = impl_->state;
            result.start_requested = impl_->start_attempted;
            result.overlay_started = impl_->overlay_started;
            result.stop_requested = impl_->stop_requested.load(std::memory_order_acquire);
            result.start_error = impl_->start_error;
            result.error_detail = impl_->error_detail;
            result.font_path = wide_to_utf8(impl_->font_path);
            active = impl_->overlay;
            thread = impl_->owner_thread;
            if (active == nullptr && impl_->has_last_overlay) {
                result.overlay = impl_->last_overlay;
            }
        }
        if (active != nullptr) {
            result.overlay = active->diagnostics();
            active.reset();
        }
        result.owner_exited = thread == nullptr ||
            WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
        if (result.overlay.worker_exited && result.error_detail.empty()) {
            result.error_detail = result.overlay.last_error;
        }
    } catch (...) {
    }
    return result;
}

}  // namespace leonidaradio::runtime
