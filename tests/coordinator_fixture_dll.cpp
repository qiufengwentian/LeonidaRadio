#include "import_hook.hpp"
#include "runtime/hud_presentation_coordinator.hpp"

#include <windows.h>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <new>

namespace {

using CreateThreadFn = HANDLE(WINAPI*)(
    LPSECURITY_ATTRIBUTES,
    SIZE_T,
    LPTHREAD_START_ROUTINE,
    LPVOID,
    DWORD,
    LPDWORD);
using GetModuleHandleExWFn = BOOL(WINAPI*)(DWORD, LPCWSTR, HMODULE*);

thread_local bool t_fail_next_allocation = false;
std::atomic<int> g_failure_mode{0};
std::atomic<int> g_create_thread_calls{0};
CreateThreadFn g_create_thread_original = nullptr;
GetModuleHandleExWFn g_get_module_handle_ex_original = nullptr;

enum FailureMode : int {
    none = 0,
    fail_coordinator_thread = 1,
    fail_settings_thread = 2,
    fail_after_pin = 3,
    fail_pin_acquisition = 4,
};

HANDLE WINAPI hooked_create_thread(
    LPSECURITY_ATTRIBUTES attributes,
    SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start_address,
    LPVOID parameter,
    DWORD flags,
    LPDWORD thread_id) {
    const int call = g_create_thread_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
    const int mode = g_failure_mode.load(std::memory_order_acquire);
    if ((mode == fail_coordinator_thread && call == 1) ||
        (mode == fail_settings_thread && call == 2)) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    const CreateThreadFn original = g_create_thread_original;
    if (original == nullptr) {
        SetLastError(ERROR_INVALID_FUNCTION);
        return nullptr;
    }
    return original(
        attributes,
        stack_size,
        start_address,
        parameter,
        flags,
        thread_id);
}

BOOL WINAPI hooked_get_module_handle_ex(
    DWORD flags,
    LPCWSTR module_name,
    HMODULE* module) {
    const GetModuleHandleExWFn original = g_get_module_handle_ex_original;
    if (original == nullptr) {
        SetLastError(ERROR_INVALID_FUNCTION);
        return FALSE;
    }
    if (g_failure_mode.load(std::memory_order_acquire) == fail_pin_acquisition) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    const BOOL result = original(flags, module_name, module);
    if (result != FALSE && g_failure_mode.load(std::memory_order_acquire) == fail_after_pin) {
        t_fail_next_allocation = true;
    }
    return result;
}

struct Session {
    std::shared_ptr<leonidaradio::hud::HudOverlay> overlay;
};

struct LatePortHolder {
    std::unique_ptr<leonidaradio::runtime::HudPresentationCoordinator> coordinator;
    leonidaradio::timeline::TimelineScenePort port;
};

struct DualPortHolder {
    std::unique_ptr<leonidaradio::runtime::HudPresentationCoordinator> coordinator;
    leonidaradio::timeline::TimelineScenePort timeline_port;
    leonidaradio::settings::HudApplyPort settings_port;
};

template <typename Predicate>
bool wait_until(Predicate&& predicate, std::uint32_t timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return predicate();
        }
        Sleep(5);
    }
}

}  // namespace

void* operator new(std::size_t size) {
    if (t_fail_next_allocation) {
        t_fail_next_allocation = false;
        throw std::bad_alloc();
    }
    void* pointer = std::malloc(size == 0 ? 1 : size);
    if (pointer == nullptr) {
        throw std::bad_alloc();
    }
    return pointer;
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (t_fail_next_allocation) {
        t_fail_next_allocation = false;
        return nullptr;
    }
    return std::malloc(size == 0 ? 1 : size);
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return ::operator new(size, std::nothrow);
}

void operator delete(void* pointer) noexcept {
    std::free(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    std::free(pointer);
}

void operator delete[](void* pointer) noexcept {
    std::free(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    std::free(pointer);
}

extern "C" __declspec(dllexport) void* coordinator_fixture_create_session(
    HWND host,
    const wchar_t* font_path) {
    try {
        if (host == nullptr || font_path == nullptr) {
            return nullptr;
        }
        auto session = std::make_unique<Session>();
        const leonidaradio::hud::HudScene initial =
            leonidaradio::hud::HudScene::first_screen(font_path);
        leonidaradio::hud::HudOverlayOptions options;
        options.target_window = host;
        options.hold_module_reference = false;
        std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
        if (leonidaradio::hud::HudOverlay::start(
                initial, options, overlay, 5000) !=
                leonidaradio::hud::OverlayError::none ||
            overlay == nullptr) {
            return nullptr;
        }
        session->overlay =
            std::shared_ptr<leonidaradio::hud::HudOverlay>(std::move(overlay));
        if (!wait_until([&]() {
                const auto diagnostics = session->overlay->diagnostics();
                return diagnostics.running && diagnostics.visible;
            }, 5000)) {
            return nullptr;
        }
        return session.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void* coordinator_fixture_create_background_session(
    HWND host,
    const wchar_t* font_path) {
    try {
        if (host == nullptr || font_path == nullptr) {
            return nullptr;
        }
        auto session = std::make_unique<Session>();
        const leonidaradio::hud::HudScene initial =
            leonidaradio::hud::HudScene::first_screen(font_path);
        leonidaradio::hud::HudOverlayOptions options;
        options.target_window = host;
        options.hold_module_reference = false;
        std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
        if (leonidaradio::hud::HudOverlay::start(
                initial, options, overlay, 5000) !=
                leonidaradio::hud::OverlayError::none ||
            overlay == nullptr) {
            return nullptr;
        }
        session->overlay =
            std::shared_ptr<leonidaradio::hud::HudOverlay>(std::move(overlay));
        if (!wait_until([&]() {
                const auto diagnostics = session->overlay->diagnostics();
                return diagnostics.running;
            }, 5000)) {
            return nullptr;
        }
        return session.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void coordinator_fixture_destroy_session(
    void* raw) {
    auto* session = static_cast<Session*>(raw);
    if (session == nullptr) {
        return;
    }
    if (session->overlay != nullptr) {
        session->overlay->request_stop();
        (void)session->overlay->wait_until_exited(5000);
        session->overlay.reset();
    }
    delete session;
}

extern "C" __declspec(dllexport) int coordinator_fixture_probe_start(
    void* raw,
    int failure_mode,
    int* started_out,
    int* exited_out) {
    auto* session = static_cast<Session*>(raw);
    if (session == nullptr || session->overlay == nullptr ||
        started_out == nullptr || exited_out == nullptr) {
        return 1;
    }
    try {
        if (failure_mode < none || failure_mode > fail_pin_acquisition) {
            return 2;
        }
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&coordinator_fixture_probe_start),
                &self) ||
            self == nullptr) {
            return 3;
        }

        g_failure_mode.store(failure_mode, std::memory_order_release);
        g_create_thread_calls.store(0, std::memory_order_release);
        t_fail_next_allocation = false;

        leonidaradio::test::ScopedImportHook hook;
        if (failure_mode == fail_coordinator_thread ||
            failure_mode == fail_settings_thread) {
            if (!hook.install(
                    self,
                    nullptr,
                    "CreateThread",
                    reinterpret_cast<void*>(&hooked_create_thread))) {
                return 4;
            }
            g_create_thread_original =
                reinterpret_cast<CreateThreadFn>(hook.original());
        } else if (failure_mode == fail_after_pin ||
                   failure_mode == fail_pin_acquisition) {
            if (!hook.install(
                    self,
                    nullptr,
                    "GetModuleHandleExW",
                    reinterpret_cast<void*>(&hooked_get_module_handle_ex))) {
                return 5;
            }
            g_get_module_handle_ex_original =
                reinterpret_cast<GetModuleHandleExWFn>(hook.original());
        }

        auto coordinator =
            std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
        const bool started = coordinator->start(
            self, session->overlay, nullptr, nullptr);
        hook.restore();
        t_fail_next_allocation = false;
        g_create_thread_original = nullptr;
        g_get_module_handle_ex_original = nullptr;
        g_failure_mode.store(none, std::memory_order_release);

        *started_out = started ? 1 : 0;
        coordinator->request_stop();
        *exited_out = coordinator->wait_until_exited(5000) ? 1 : 0;
        coordinator.reset();
        return 0;
    } catch (...) {
        t_fail_next_allocation = false;
        g_create_thread_original = nullptr;
        g_get_module_handle_ex_original = nullptr;
        g_failure_mode.store(none, std::memory_order_release);
        return 6;
    }
}

extern "C" __declspec(dllexport) int coordinator_fixture_start_late_port(
    void* raw,
    void** holder_out,
    int* started_out) {
    auto* session = static_cast<Session*>(raw);
    if (session == nullptr || session->overlay == nullptr ||
        holder_out == nullptr || started_out == nullptr) {
        return 1;
    }
    *holder_out = nullptr;
    *started_out = 0;
    try {
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&coordinator_fixture_start_late_port),
                &self) ||
            self == nullptr) {
            return 2;
        }
        auto holder = std::make_unique<LatePortHolder>();
        holder->coordinator =
            std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
        if (!holder->coordinator->start(
                self, session->overlay, nullptr, nullptr)) {
            return 3;
        }
        holder->port = holder->coordinator->timeline_port();
        if (!holder->port.publish || !holder->port.observe) {
            holder->coordinator->request_stop();
            (void)holder->coordinator->wait_until_exited(5000);
            return 4;
        }
        holder->coordinator->request_stop();
        *started_out = 1;
        *holder_out = holder.release();
        return 0;
    } catch (...) {
        return 5;
    }
}

extern "C" __declspec(dllexport) int coordinator_fixture_late_port_wait(
    void* raw,
    unsigned int timeout_ms,
    int* exited_out) {
    auto* holder = static_cast<LatePortHolder*>(raw);
    if (holder == nullptr || holder->coordinator == nullptr ||
        exited_out == nullptr) {
        return 1;
    }
    *exited_out = holder->coordinator->wait_until_exited(timeout_ms) ? 1 : 0;
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_finish_late_port(
    void* raw,
    int* exited_out) {
    auto* holder = static_cast<LatePortHolder*>(raw);
    if (holder == nullptr || holder->coordinator == nullptr ||
        exited_out == nullptr) {
        return 1;
    }
    holder->port = {};
    *exited_out = holder->coordinator->wait_until_exited(5000) ? 1 : 0;
    delete holder;
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_export_late_port(
    void* raw,
    leonidaradio::timeline::TimelineScenePort* out_port) {
    auto* holder = static_cast<LatePortHolder*>(raw);
    if (holder == nullptr || out_port == nullptr) {
        return 1;
    }
    *out_port = std::move(holder->port);
    return holder->port.publish || holder->port.observe ? 2 : 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_destroy_late_holder(
    void* raw) {
    auto* holder = static_cast<LatePortHolder*>(raw);
    if (holder == nullptr) {
        return 1;
    }
    if (holder->port.publish || holder->port.observe) {
        return 2;
    }
    delete holder;
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_wait_late_worker(
    void* raw,
    unsigned int timeout_ms,
    int* exited_out) {
    auto* holder = static_cast<LatePortHolder*>(raw);
    if (holder == nullptr || holder->coordinator == nullptr ||
        exited_out == nullptr) {
        return 1;
    }
    *exited_out = holder->coordinator->wait_until_exited(timeout_ms) ? 1 : 0;
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_start_dual_port(
    void* raw,
    void** holder_out,
    int* started_out) {
    auto* session = static_cast<Session*>(raw);
    if (session == nullptr || session->overlay == nullptr ||
        holder_out == nullptr || started_out == nullptr) {
        return 1;
    }
    *holder_out = nullptr;
    *started_out = 0;
    try {
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&coordinator_fixture_start_dual_port),
                &self) ||
            self == nullptr) {
            return 2;
        }
        auto holder = std::make_unique<DualPortHolder>();
        holder->coordinator =
            std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
        if (!holder->coordinator->start(
                self, session->overlay, nullptr, nullptr)) {
            return 3;
        }
        holder->timeline_port = holder->coordinator->timeline_port();
        holder->settings_port = holder->coordinator->settings_port();
        if (!holder->timeline_port.publish || !holder->timeline_port.observe) {
            holder->coordinator->request_stop();
            (void)holder->coordinator->wait_until_exited(5000);
            return 4;
        }
        if (!holder->settings_port.apply) {
            holder->coordinator->request_stop();
            (void)holder->coordinator->wait_until_exited(5000);
            return 5;
        }
        holder->coordinator->request_stop();
        *started_out = 1;
        *holder_out = holder.release();
        return 0;
    } catch (...) {
        return 6;
    }
}

extern "C" __declspec(dllexport) int coordinator_fixture_export_dual_timeline_port(
    void* raw,
    leonidaradio::timeline::TimelineScenePort* out_port) {
    auto* holder = static_cast<DualPortHolder*>(raw);
    if (holder == nullptr || out_port == nullptr) {
        return 1;
    }
    *out_port = std::move(holder->timeline_port);
    if (holder->timeline_port.module_pin.handle != nullptr ||
        holder->timeline_port.publish || holder->timeline_port.observe) {
        return 2;
    }
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_export_dual_settings_port(
    void* raw,
    leonidaradio::settings::HudApplyPort* out_port) {
    auto* holder = static_cast<DualPortHolder*>(raw);
    if (holder == nullptr || out_port == nullptr) {
        return 1;
    }
    *out_port = std::move(holder->settings_port);
    if (holder->settings_port.module_pin.handle != nullptr ||
        holder->settings_port.apply) {
        return 2;
    }
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_wait_dual_port_worker(
    void* raw,
    unsigned int timeout_ms,
    int* exited_out) {
    auto* holder = static_cast<DualPortHolder*>(raw);
    if (holder == nullptr || holder->coordinator == nullptr ||
        exited_out == nullptr) {
        return 1;
    }
    *exited_out = holder->coordinator->wait_until_exited(timeout_ms) ? 1 : 0;
    return 0;
}

extern "C" __declspec(dllexport) int coordinator_fixture_destroy_dual_port_holder(
    void* raw) {
    auto* holder = static_cast<DualPortHolder*>(raw);
    if (holder == nullptr) {
        return 1;
    }
    if (holder->timeline_port.module_pin.handle != nullptr ||
        holder->timeline_port.publish || holder->timeline_port.observe ||
        holder->settings_port.module_pin.handle != nullptr ||
        holder->settings_port.apply) {
        return 2;
    }
    delete holder;
    return 0;
}
