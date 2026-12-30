#include "leonidaradio/settings/settings.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_inject_controller_allocation_failure{false};
std::atomic<DWORD> g_controller_allocation_thread{0};
std::atomic<int> g_injected_controller_allocations{0};

BOOL CALLBACK find_own_settings_window(HWND window, LPARAM context) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name, 128) == 0 ||
        std::wcscmp(class_name, L"LeonidaRadioNativeSettings") != 0) {
        return TRUE;
    }
    *reinterpret_cast<HWND*>(context) = window;
    return FALSE;
}

HWND own_settings_window() noexcept {
    HWND window = nullptr;
    (void)EnumWindows(
        &find_own_settings_window, reinterpret_cast<LPARAM>(&window));
    return window;
}

}  // namespace

// 标准 C++ 失败注入边界：只在设置窗口已经发布后让下一次 nothrow 控制器分配失败。
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (g_inject_controller_allocation_failure.load(std::memory_order_acquire) &&
        GetCurrentThreadId() ==
            g_controller_allocation_thread.load(std::memory_order_relaxed) &&
        own_settings_window() != nullptr) {
        if (g_inject_controller_allocation_failure.exchange(
                false, std::memory_order_acq_rel)) {
            g_injected_controller_allocations.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
    }
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}

void operator delete(void* pointer, const std::nothrow_t&) noexcept {
    ::operator delete(pointer);
}

namespace {

using namespace leonidaradio::settings;

int failures = 0;
bool environment_unsupported = false;
bool hotkey_injected = false;
bool hotkey_registration_controlled = false;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

bool same_state_values(const SettingsState& left, const SettingsState& right) noexcept {
    return left.schema_version == right.schema_version &&
        left.ui_language == right.ui_language &&
        left.subtitle_language_manual == right.subtitle_language_manual &&
        left.subtitle_language == right.subtitle_language &&
        left.channel_languages == right.channel_languages &&
        left.han_spacing_percent == right.han_spacing_percent &&
        left.lyrics_mode == right.lyrics_mode &&
        left.bottom_caption_mode == right.bottom_caption_mode &&
        left.bilingual_order == right.bilingual_order &&
        left.missing_translation_policy == right.missing_translation_policy &&
        left.police_caption_mode == right.police_caption_mode &&
        left.lyrics_mode_explicit == right.lyrics_mode_explicit &&
        left.hotkeys == right.hotkeys;
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path font_path() {
    return source_root() / "demos" / "hud" / "Maple.ttf";
}

void pump_messages(std::uint32_t milliseconds = 0) {
    const ULONGLONG start = GetTickCount64();
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (milliseconds == 0) {
            break;
        }
        Sleep(2);
    } while (GetTickCount64() - start < milliseconds);
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        pump_messages();
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(4);
    }
}

using CreateThreadSignature = HANDLE(WINAPI*)(
    LPSECURITY_ATTRIBUTES,
    SIZE_T,
    LPTHREAD_START_ROUTINE,
    LPVOID,
    DWORD,
    LPDWORD);

std::atomic<CreateThreadSignature> g_real_create_thread{nullptr};
std::atomic<bool> g_pause_next_created_thread{false};
std::atomic<bool> g_fail_next_created_thread{false};
std::atomic<HANDLE> g_paused_thread_duplicate{nullptr};
std::atomic<DWORD> g_paused_thread_id{0};

// 测试夹具的系统调用边界：只拦截本次 CreateThread，以挂起状态创建后交回测试恢复。
HANDLE WINAPI intercept_create_thread(
    LPSECURITY_ATTRIBUTES attributes,
    SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start_routine,
    LPVOID parameter,
    DWORD creation_flags,
    LPDWORD thread_id) {
    const CreateThreadSignature original =
        g_real_create_thread.load(std::memory_order_acquire);
    if (original == nullptr) {
        SetLastError(ERROR_INVALID_FUNCTION);
        return nullptr;
    }
    if (g_fail_next_created_thread.exchange(false, std::memory_order_acq_rel)) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    const bool pause =
        g_pause_next_created_thread.exchange(false, std::memory_order_acq_rel);
    const DWORD effective_flags =
        pause ? (creation_flags | CREATE_SUSPENDED) : creation_flags;
    DWORD local_thread_id = 0;
    HANDLE thread = original(
        attributes,
        stack_size,
        start_routine,
        parameter,
        effective_flags,
        thread_id != nullptr ? thread_id : &local_thread_id);
    if (thread == nullptr || !pause) {
        return thread;
    }
    const DWORD created_id = thread_id != nullptr ? *thread_id : local_thread_id;
    HANDLE duplicate = nullptr;
    if (DuplicateHandle(
            GetCurrentProcess(),
            thread,
            GetCurrentProcess(),
            &duplicate,
            THREAD_SUSPEND_RESUME | SYNCHRONIZE | THREAD_QUERY_INFORMATION,
            FALSE,
            0) != FALSE) {
        g_paused_thread_duplicate.store(duplicate, std::memory_order_release);
    }
    g_paused_thread_id.store(created_id, std::memory_order_release);
    return thread;
}

void** find_import_slot(
    HMODULE module,
    const char* module_name,
    const char* function_name) noexcept {
    auto* bytes = reinterpret_cast<unsigned char*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
    if (dos == nullptr || dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }
    const auto* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(bytes + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return nullptr;
    }
    const IMAGE_DATA_DIRECTORY directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (directory.VirtualAddress == 0 || directory.Size == 0) {
        return nullptr;
    }
    auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        bytes + directory.VirtualAddress);
    for (; descriptor->Name != 0; ++descriptor) {
        const auto* imported_module =
            reinterpret_cast<const char*>(bytes + descriptor->Name);
        if (_stricmp(imported_module, module_name) != 0) {
            continue;
        }
        const DWORD lookup_rva = descriptor->OriginalFirstThunk != 0
            ? descriptor->OriginalFirstThunk
            : descriptor->FirstThunk;
        auto* lookup = reinterpret_cast<IMAGE_THUNK_DATA*>(bytes + lookup_rva);
        auto* iat =
            reinterpret_cast<IMAGE_THUNK_DATA*>(bytes + descriptor->FirstThunk);
        for (; lookup->u1.AddressOfData != 0; ++lookup, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL64(lookup->u1.Ordinal)) {
                continue;
            }
            const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                bytes + lookup->u1.AddressOfData);
            if (std::strcmp(
                    reinterpret_cast<const char*>(import->Name),
                    function_name) == 0) {
                return reinterpret_cast<void**>(&iat->u1.Function);
            }
        }
    }
    return nullptr;
}

class PausedThreadFixture {
public:
    PausedThreadFixture() = default;
    PausedThreadFixture(const PausedThreadFixture&) = delete;
    PausedThreadFixture& operator=(const PausedThreadFixture&) = delete;

    ~PausedThreadFixture() {
        (void)uninstall();
        close_duplicate();
    }

    bool install() noexcept {
        if (installed_) {
            return true;
        }
        if (g_real_create_thread.load(std::memory_order_acquire) != nullptr ||
            g_paused_thread_duplicate.load(std::memory_order_acquire) != nullptr) {
            return false;
        }
        void** slot = find_import_slot(
            GetModuleHandleW(nullptr), "KERNEL32.dll", "CreateThread");
        if (slot == nullptr || *slot == nullptr) {
            return false;
        }
        const void* original = *slot;
        DWORD page_protection = 0;
        if (VirtualProtect(
                slot, sizeof(void*), PAGE_READWRITE, &page_protection) == FALSE) {
            return false;
        }
        g_real_create_thread.store(
            reinterpret_cast<CreateThreadSignature>(const_cast<void*>(original)),
            std::memory_order_release);
        *slot = reinterpret_cast<void*>(&intercept_create_thread);
        FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
        DWORD ignored = 0;
        if (VirtualProtect(slot, sizeof(void*), page_protection, &ignored) == FALSE) {
            *slot = const_cast<void*>(original);
            FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
            (void)VirtualProtect(slot, sizeof(void*), page_protection, &ignored);
            g_real_create_thread.store(nullptr, std::memory_order_release);
            return false;
        }
        slot_ = slot;
        original_ = original;
        page_protection_ = page_protection;
        g_paused_thread_duplicate.store(nullptr, std::memory_order_release);
        g_paused_thread_id.store(0, std::memory_order_release);
        g_pause_next_created_thread.store(true, std::memory_order_release);
        installed_ = true;
        return true;
    }

    bool uninstall() noexcept {
        if (!installed_) {
            return true;
        }
        DWORD ignored = 0;
        if (VirtualProtect(
                slot_, sizeof(void*), PAGE_READWRITE, &ignored) == FALSE) {
            return false;
        }
        *slot_ = const_cast<void*>(original_);
        FlushInstructionCache(GetCurrentProcess(), slot_, sizeof(void*));
        g_pause_next_created_thread.store(false, std::memory_order_release);
        g_fail_next_created_thread.store(false, std::memory_order_release);
        g_real_create_thread.store(nullptr, std::memory_order_release);
        installed_ = false;
        return VirtualProtect(
            slot_, sizeof(void*), page_protection_, &ignored) != FALSE;
    }

    HANDLE thread() const noexcept {
        return g_paused_thread_duplicate.load(std::memory_order_acquire);
    }

    DWORD thread_id() const noexcept {
        return g_paused_thread_id.load(std::memory_order_acquire);
    }

    DWORD resume() const noexcept {
        const HANDLE handle = thread();
        return handle != nullptr ? ResumeThread(handle) : static_cast<DWORD>(-1);
    }

    bool fail_next() noexcept {
        if (!installed_) {
            return false;
        }
        g_pause_next_created_thread.store(false, std::memory_order_release);
        g_fail_next_created_thread.store(true, std::memory_order_release);
        return true;
    }

    DWORD wait_exited(DWORD timeout_ms) const noexcept {
        const HANDLE handle = thread();
        return handle != nullptr
            ? WaitForSingleObject(handle, timeout_ms)
            : WAIT_FAILED;
    }

    void close_duplicate() noexcept {
        const HANDLE handle =
            g_paused_thread_duplicate.exchange(nullptr, std::memory_order_acq_rel);
        if (handle != nullptr) {
            (void)CloseHandle(handle);
        }
    }

private:
    void** slot_ = nullptr;
    const void* original_ = nullptr;
    DWORD page_protection_ = 0;
    bool installed_ = false;
};

struct HostWindow {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring class_name;
    bool class_registered = false;
    std::atomic<int> clicks{0};

    bool create(int x, int y, int width, int height) {
        instance = GetModuleHandleW(nullptr);
        class_name = L"LeonidaRadioSettingsHost." +
            std::to_wstring(GetCurrentProcessId()) + L"." +
            std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = &HostWindow::proc;
        cls.hInstance = instance;
        cls.lpszClassName = class_name.c_str();
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH));
        if (RegisterClassExW(&cls) == 0) {
            return false;
        }
        class_registered = true;
        hwnd = CreateWindowExW(
            0,
            class_name.c_str(),
            L"LeonidaRadio Settings Host",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            x,
            y,
            width,
            height,
            nullptr,
            nullptr,
            instance,
            this);
        if (hwnd == nullptr) {
            UnregisterClassW(class_name.c_str(), instance);
            class_registered = false;
            return false;
        }
        return true;
    }

    ~HostWindow() {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (class_registered) {
            UnregisterClassW(class_name.c_str(), instance);
        }
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<HostWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<HostWindow*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return TRUE;
        }
        switch (message) {
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                RECT client{};
                GetClientRect(hwnd, &client);
                FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH)));
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_LBUTTONDOWN:
                if (self != nullptr) {
                    ++self->clicks;
                }
                return 0;
            default:
                return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }
};

bool window_has_real_foreground_and_focus(HWND window) noexcept {
    if (window == nullptr || !IsWindow(window) || !IsWindowVisible(window) ||
        GetForegroundWindow() != window) {
        return false;
    }
    DWORD process_id = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &process_id);
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    return thread != 0 && process_id == GetCurrentProcessId() &&
        GetGUIThreadInfo(thread, &info) != FALSE &&
        info.hwndActive == window && info.hwndFocus == window;
}

void report_environment_skip(const char* scenario, HWND window) noexcept {
    const HWND foreground = GetForegroundWindow();
    DWORD foreground_process = 0;
    const DWORD foreground_thread =
        GetWindowThreadProcessId(foreground, &foreground_process);
    DWORD window_process = 0;
    const DWORD window_thread = GetWindowThreadProcessId(window, &window_process);
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    const BOOL info_available =
        window_thread != 0 && GetGUIThreadInfo(window_thread, &info) != FALSE;
    std::fprintf(
        stderr,
        "SKIP %s: could not acquire real system foreground and keyboard focus for own test window "
        "(foreground_pid=%lu foreground_thread=%lu window_pid=%lu window_thread=%lu "
        "foreground_is_window=%d active_is_window=%d focus_is_window=%d)\n",
        scenario,
        (unsigned long)foreground_process,
        (unsigned long)foreground_thread,
        (unsigned long)window_process,
        (unsigned long)window_thread,
        foreground == window ? 1 : 0,
        info_available != FALSE && info.hwndActive == window ? 1 : 0,
        info_available != FALSE && info.hwndFocus == window ? 1 : 0);
}

bool bring_to_foreground(HWND window) {
    const HWND foreground = GetForegroundWindow();
    DWORD foreground_process = 0;
    const DWORD foreground_thread =
        GetWindowThreadProcessId(foreground, &foreground_process);
    const DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_process == GetCurrentProcessId() &&
        foreground_thread != 0 && foreground_thread != current_thread) {
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    BringWindowToTop(window);
    SetFocus(window);
    const bool result = wait_until(1200, [window]() {
        return window_has_real_foreground_and_focus(window);
    });
    if (attached) {
        AttachThreadInput(current_thread, foreground_thread, FALSE);
    }
    return result;
}

bool bring_to_foreground_best_effort(HWND window) {
    if (bring_to_foreground(window)) {
        return true;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(
        window, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(
        window, HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    SetFocus(window);
    return wait_until(600, [window]() {
        return window_has_real_foreground_and_focus(window);
    });
}

struct HotkeyProbeResult {
    bool available = false;
    DWORD error = ERROR_SUCCESS;
};

// 独立核对系统是否允许注册同一组合键；探针成功时立即释放，不能替产品占用热键。
HotkeyProbeResult probe_hotkey_registration(HWND window) noexcept {
    constexpr int kProbeId = 0x4C53;
    constexpr UINT kModifiers = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
    constexpr UINT kVirtualKey = '0';
    SetLastError(ERROR_SUCCESS);
    const bool registered =
        RegisterHotKey(window, kProbeId, kModifiers, kVirtualKey) != FALSE;
    const DWORD error = registered ? ERROR_SUCCESS : GetLastError();
    if (registered) {
        (void)UnregisterHotKey(window, kProbeId);
    }
    return HotkeyProbeResult{registered, error};
}

class ControlledHotkeyRegistration {
public:
    ControlledHotkeyRegistration() noexcept {
        boundary_.context = this;
        boundary_.register_hotkey = &ControlledHotkeyRegistration::register_callback;
        boundary_.unregister_hotkey = &ControlledHotkeyRegistration::unregister_callback;
        detail::set_hotkey_registration_boundary(&boundary_);
    }

    ~ControlledHotkeyRegistration() noexcept {
        detail::set_hotkey_registration_boundary(nullptr);
    }

    void occupy(
        HWND window,
        int id,
        UINT modifiers,
        UINT virtual_key) noexcept {
        std::lock_guard lock(mutex_);
        add_entry(window, id, modifiers, virtual_key);
    }

    void release(HWND window, int id) noexcept {
        std::lock_guard lock(mutex_);
        remove_entries(window, id);
    }

    [[nodiscard]] bool has_registration(
        HWND window,
        int id,
        UINT modifiers,
        UINT virtual_key) const noexcept {
        std::lock_guard lock(mutex_);
        for (std::size_t index = 0; index < count_; ++index) {
            const Entry& entry = entries_[index];
            if (entry.window == window && entry.id == id &&
                entry.modifiers == modifiers &&
                entry.virtual_key == virtual_key) {
                return true;
            }
        }
        return false;
    }

    // 受控边界按 RegisterHotKey 文档模拟按住按键：
    // MOD_NOREPEAT 只产生一次 WM_HOTKEY，否则每个重复事件各产生一次。
    std::size_t hold_registered_key(
        HWND window,
        int id,
        UINT virtual_key,
        std::size_t repeat_events) const noexcept {
        UINT modifiers = 0;
        {
            std::lock_guard lock(mutex_);
            bool found = false;
            for (std::size_t index = 0; index < count_; ++index) {
                const Entry& entry = entries_[index];
                if (entry.window == window && entry.id == id &&
                    entry.virtual_key == virtual_key) {
                    modifiers = entry.modifiers;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return 0;
            }
        }
        const std::size_t deliveries =
            (modifiers & MOD_NOREPEAT) != 0 ? 1 : repeat_events;
        const LPARAM lparam =
            MAKELPARAM(modifiers & ~MOD_NOREPEAT, virtual_key);
        for (std::size_t index = 0; index < deliveries; ++index) {
            if (PostMessageW(window, WM_HOTKEY, id, lparam) == FALSE) {
                return index;
            }
        }
        return deliveries;
    }

private:
    struct Entry {
        HWND window = nullptr;
        int id = 0;
        UINT modifiers = 0;
        UINT virtual_key = 0;
    };

    static BOOL register_callback(
        void* context,
        HWND window,
        int id,
        UINT modifiers,
        UINT virtual_key) noexcept {
        return static_cast<ControlledHotkeyRegistration*>(context)
            ->register_impl(window, id, modifiers, virtual_key);
    }

    static BOOL unregister_callback(
        void* context,
        HWND window,
        int id) noexcept {
        return static_cast<ControlledHotkeyRegistration*>(context)
            ->unregister_impl(window, id);
    }

    static bool same_combination(UINT left_modifiers, const Entry& entry) noexcept {
        return (left_modifiers & ~MOD_NOREPEAT) ==
                   (entry.modifiers & ~MOD_NOREPEAT);
    }

    BOOL register_impl(
        HWND window,
        int id,
        UINT modifiers,
        UINT virtual_key) noexcept {
        std::lock_guard lock(mutex_);
        constexpr UINT kAllowedModifiers =
            MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN | MOD_NOREPEAT;
        if (id < 0 || id > 0xBFFF || virtual_key < 0x01 || virtual_key > 0xFE ||
            (modifiers & ~kAllowedModifiers) != 0u) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        for (std::size_t index = 0; index < count_; ++index) {
            const Entry& entry = entries_[index];
            if (entry.virtual_key == virtual_key &&
                same_combination(modifiers, entry) &&
                (entry.window != window || entry.id != id)) {
                SetLastError(ERROR_HOTKEY_ALREADY_REGISTERED);
                return FALSE;
            }
        }
        if (!add_entry(window, id, modifiers, virtual_key)) {
            SetLastError(ERROR_OUTOFMEMORY);
            return FALSE;
        }
        SetLastError(ERROR_SUCCESS);
        return TRUE;
    }

    BOOL unregister_impl(HWND window, int id) noexcept {
        std::lock_guard lock(mutex_);
        if (!remove_entries(window, id)) {
            SetLastError(ERROR_NOT_FOUND);
            return FALSE;
        }
        SetLastError(ERROR_SUCCESS);
        return TRUE;
    }

    bool add_entry(
        HWND window,
        int id,
        UINT modifiers,
        UINT virtual_key) noexcept {
        if (count_ >= entries_.size()) {
            return false;
        }
        entries_[count_++] = Entry{window, id, modifiers, virtual_key};
        return true;
    }

    bool remove_entries(HWND window, int id) noexcept {
        std::size_t destination = 0;
        bool removed = false;
        for (std::size_t source = 0; source < count_; ++source) {
            if (entries_[source].window == window &&
                entries_[source].id == id) {
                removed = true;
                continue;
            }
            if (destination != source) {
                entries_[destination] = entries_[source];
            }
            ++destination;
        }
        count_ = destination;
        return removed;
    }

    mutable std::mutex mutex_;
    std::array<Entry, 64> entries_{};
    std::size_t count_ = 0;
    detail::HotkeyRegistrationBoundary boundary_{};
};

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root =
        output != nullptr ? std::filesystem::path(output) : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

std::string read_utf8(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void write_utf8(const std::filesystem::path& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void send_key(WORD virtual_key, bool control, bool alt) {
    std::vector<INPUT> inputs;
    auto key = [&](WORD vk, DWORD flags) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.dwFlags = flags;
        inputs.push_back(input);
    };
    if (control) key(VK_CONTROL, 0);
    if (alt) key(VK_MENU, 0);
    key(virtual_key, 0);
    key(virtual_key, KEYEVENTF_KEYUP);
    if (alt) key(VK_MENU, KEYEVENTF_KEYUP);
    if (control) key(VK_CONTROL, KEYEVENTF_KEYUP);
    SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

void click_client(HWND window, POINT point) {
    LRESULT lparam = MAKELPARAM(point.x, point.y);
    PostMessageW(window, WM_MOUSEMOVE, 0, lparam);
    PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
    PostMessageW(window, WM_LBUTTONUP, 0, lparam);
}

std::size_t count_text_occurrences(
    const std::wstring& text,
    const std::wstring& needle) {
    std::size_t count = 0;
    std::size_t offset = 0;
    while ((offset = text.find(needle, offset)) != std::wstring::npos) {
        ++count;
        offset += needle.size();
    }
    return count;
}

void test_defaults_and_spacing_endpoints() {
    const SettingsState defaults = default_settings();
    CHECK(defaults.schema_version == 1);
    CHECK(defaults.ui_language == UiLanguage::simplify_chinese);
    CHECK(defaults.han_spacing_percent == -40);
    CHECK(defaults.lyrics_mode == CaptionMode::bilingual);
    CHECK(defaults.bottom_caption_mode == CaptionMode::translation);
    CHECK(defaults.bilingual_order == BilingualOrder::translation_first);
    CHECK(defaults.missing_translation_policy ==
        MissingTranslationPolicy::fallback_original);
    CHECK(defaults.police_caption_mode == CaptionMode::translation);
    CHECK(!defaults.lyrics_mode_explicit);
    CHECK(valid(defaults));
    SettingsState without_no_repeat = defaults;
    without_no_repeat.hotkeys[
        static_cast<std::size_t>(HotkeyAction::toggle_settings)] =
        HotkeyBinding{MOD_CONTROL | MOD_ALT, '9'};
    CHECK(valid(without_no_repeat));
    CHECK((sanitize(without_no_repeat).hotkeys[
               static_cast<std::size_t>(HotkeyAction::toggle_settings)]
               .modifiers & MOD_NOREPEAT) != 0u);

    SettingsState bad;
    bad.schema_version = 9;
    bad.han_spacing_percent = -99;
    const SettingsState cleaned = sanitize(bad);
    CHECK(cleaned.schema_version == 1);
    CHECK(cleaned.han_spacing_percent == -50);
    bad.han_spacing_percent = 8;
    CHECK(sanitize(bad).han_spacing_percent == 0);
    bad.han_spacing_percent = -17;
    CHECK(sanitize(bad).han_spacing_percent == -17);
}

void test_hotkey_controls_live_hud_autosave_and_restart() {
    HostWindow host;
    CHECK(host.create(80, 60, 1280, 800));
    if (host.hwnd == nullptr) {
        return;
    }
    if (!bring_to_foreground_best_effort(host.hwnd)) {
        report_environment_skip("hotkey", host.hwnd);
        environment_unsupported = true;
        return;
    }
    pump_messages(100);
    const std::filesystem::path config = test_config(L"hotkey-reopen");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    options.allow_warp_fallback = true;
    const HotkeyProbeResult hotkey_probe = probe_hotkey_registration(host.hwnd);
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    if (!controller) {
        return;
    }
    const auto settings_window = [&]() -> HWND {
        SettingsDiagnostics state = controller->diagnostics();
        return state.running ? own_settings_window() : nullptr;
    };
    CHECK(wait_until(3000, [&]() { return controller->diagnostics().running; }));
    SettingsDiagnostics initial = controller->diagnostics();
    if (!initial.hotkey_registered) {
        // 探针成功说明系统允许注册，产品仍失败就是真实缺陷；只有桌面拒绝或已占用
        // 才允许改为验证 WM_HOTKEY 分发，且必须留下明确的环境限制记录。
        CHECK(!hotkey_probe.available);
        CHECK(
            hotkey_probe.error == ERROR_ACCESS_DENIED ||
            hotkey_probe.error == ERROR_HOTKEY_ALREADY_REGISTERED);
        if (!hotkey_probe.available) {
            hotkey_injected = true;
            std::fprintf(
                stderr,
                hotkey_probe.error == ERROR_HOTKEY_ALREADY_REGISTERED
                    ? "RegisterHotKey unavailable: Ctrl+Alt+0 is occupied (error=%lu); "
                      "using WM_HOTKEY injection.\n"
                    : "RegisterHotKey unavailable in this desktop session (error=%lu); "
                      "using WM_HOTKEY injection.\n",
                static_cast<unsigned long>(hotkey_probe.error));
        }
    } else {
        CHECK(hotkey_probe.available);
    }
    if (!initial.hotkey_registered) {
        const HotkeyBinding configured = initial.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)];
        CHECK(controller->set_hotkey(
            HotkeyAction::toggle_settings, configured));
        CHECK(wait_until(2000, [&]() {
            const SettingsDiagnostics current = controller->diagnostics();
            return !current.hotkey_registered &&
                current.hotkey_feedback_error &&
                !current.hotkey_feedback.empty();
        }));
    }
    CHECK(!initial.open);
    CHECK(initial.hud_start_error == leonidaradio::hud::OverlayError::none);
    CHECK(initial.state.han_spacing_percent == -40);
    CHECK(initial.hud_scene.spacing_percent == -40);
    CHECK(initial.hud_scene.lines.size() == 1);
    CHECK(initial.hud_scene.lines[0].text == L"把车窗摇下来吧，让海风陪你走完这一段。");
    CHECK(initial.preview_chinese_visible);
    CHECK(initial.preview_english_visible);
    CHECK(initial.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。");
    CHECK(initial.preview_second_text == L"The coast road is clear. Meet me by the old diner.");

    const auto trigger_hotkey = [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        if (current.hotkey_registered) {
            send_key('0', true, true);
        } else {
            const HWND window = own_settings_window();
            if (window == nullptr) {
                return;
            }
            PostMessageW(
                window,
                WM_HOTKEY,
                0x4C52,
                MAKELPARAM(MOD_CONTROL | MOD_ALT, '0'));
        }
    };
    trigger_hotkey();
    CHECK(wait_until(3000, [&]() {
        const HWND window = settings_window();
        const auto state = controller->diagnostics();
        return state.running && state.open && state.focused &&
            window != nullptr && window_has_real_foreground_and_focus(window);
    }));
    const HWND settings_window_handle = settings_window();
    CHECK(settings_window_handle != nullptr);
    if (settings_window_handle == nullptr) {
        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        return;
    }
    SettingsDiagnostics opened = controller->diagnostics();
    if (!opened.focused || IsWindowVisible(settings_window_handle) == FALSE) {
        const HWND foreground = GetForegroundWindow();
        DWORD foreground_process = 0;
        const DWORD foreground_thread =
            GetWindowThreadProcessId(foreground, &foreground_process);
        const DWORD settings_thread =
            GetWindowThreadProcessId(settings_window_handle, nullptr);
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        const BOOL info_available = settings_thread != 0 &&
            GetGUIThreadInfo(settings_thread, &info) != FALSE;
        std::fprintf(
            stderr,
            "HOTKEYDBG open=%d focused=%d visible=%d foreground=%p settings=%p "
            "host=%p fg_pid=%lu fg_thread=%lu settings_thread=%lu "
            "active_is_settings=%d focus_is_settings=%d last_error=%s\n",
            opened.open ? 1 : 0,
            opened.focused ? 1 : 0,
            IsWindowVisible(settings_window_handle) ? 1 : 0,
            static_cast<void*>(foreground),
            static_cast<void*>(settings_window_handle),
            static_cast<void*>(host.hwnd),
            static_cast<unsigned long>(foreground_process),
            static_cast<unsigned long>(foreground_thread),
            static_cast<unsigned long>(settings_thread),
            info_available != FALSE && info.hwndActive == settings_window_handle ? 1 : 0,
            info_available != FALSE && info.hwndFocus == settings_window_handle ? 1 : 0,
            opened.last_error.c_str());
    }
    CHECK(opened.focused);
    CHECK(IsWindowVisible(settings_window_handle) != FALSE);
    CHECK(opened.panel_rect.right > opened.panel_rect.left + 600);
    CHECK(opened.panel_rect.bottom > opened.panel_rect.top + 500);

    trigger_hotkey();
    CHECK(wait_until(1200, [&]() {
        return !controller->diagnostics().open &&
            IsWindowVisible(settings_window_handle) == FALSE;
    }));
    trigger_hotkey();
    CHECK(wait_until(3000, [&]() {
        const auto state = controller->diagnostics();
        return state.open && state.focused &&
            IsWindowVisible(settings_window_handle) != FALSE &&
            window_has_real_foreground_and_focus(settings_window_handle);
    }));
    const SettingsDiagnostics reopened = controller->diagnostics();

    click_client(settings_window_handle, {
        (reopened.spacing_track_rect.left + reopened.spacing_track_rect.right) / 2,
        (reopened.spacing_track_rect.top + reopened.spacing_track_rect.bottom) / 2,
    });
    click_client(settings_window_handle, {
        (reopened.spacing_track_rect.left + reopened.spacing_track_rect.right) / 2,
        (reopened.spacing_track_rect.top + reopened.spacing_track_rect.bottom) / 2,
    });
    SettingsDiagnostics dragged;
    CHECK(wait_until(1800, [&]() {
        dragged = controller->diagnostics();
        return dragged.state.han_spacing_percent == -25 &&
               dragged.hud_update_count >= reopened.hud_update_count + 1;
    }));
    CHECK(dragged.preview_chinese_width > reopened.preview_chinese_width);
    CHECK(dragged.preview_english_width == reopened.preview_english_width);
    CHECK(dragged.hud_scene.spacing_percent == -25);
    CHECK(dragged.save_count >= 1);
    CHECK(read_utf8(config).find("-25") != std::string::npos);
    // 设置窗取得真实前台焦点时，只跟随游戏宿主的 HUD 自动隐藏；关闭后宿主复前台，
    // 再用实际重建的布局理由确认新间距已送达并呈现在真实 HUD 端口。
    trigger_hotkey();
    CHECK(wait_until(1200, [&]() {
        return !controller->diagnostics().open &&
            IsWindowVisible(settings_window_handle) == FALSE;
    }));
    CHECK(wait_until(1800, [&]() {
        return controller->diagnostics().hud.layout_last_rebuild_reason == "spacing";
    }));

    controller->request_stop();
    CHECK(controller->wait_until_exited(4000));
    CHECK(SettingsDiagnostics{}.running == false);
    CHECK(!controller->diagnostics().running);
    pump_messages(100);

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    CHECK(restarted != nullptr);
    if (restarted) {
        CHECK(wait_until(2500, [&]() { return restarted->diagnostics().running; }));
        const SettingsDiagnostics re = restarted->diagnostics();
        CHECK(re.state.han_spacing_percent == -25);
        CHECK(re.hud_scene.spacing_percent == -25);
        CHECK(re.load_status == LoadStatus::loaded);
        CHECK(restarted->set_open(true));
        const auto restarted_window = [&]() -> HWND {
            SettingsDiagnostics state = restarted->diagnostics();
            return state.running
                ? own_settings_window()
                : nullptr;
        };
        CHECK(wait_until(3000, [&]() {
            const HWND window = restarted_window();
            const auto state = restarted->diagnostics();
            return state.open && state.focused && window != nullptr &&
                window_has_real_foreground_and_focus(window);
        }));
        CHECK(restarted->reset_page(SettingsPage::appearance));
        CHECK(wait_until(1500, [&]() {
            const auto state = restarted->diagnostics();
            return state.state.han_spacing_percent == -40 && state.hud_scene.spacing_percent == -40;
        }));
        restarted->request_stop();
        const bool restarted_exited = restarted->wait_until_exited(3000);
        if (!restarted_exited) {
            const SettingsDiagnostics stalled = restarted->diagnostics();
            const HWND window = own_settings_window();
            std::fprintf(
                stderr,
                "STOPDBG running=%d open=%d hud_running=%d hud_exited=%d "
                "window=%p visible=%d state=%d hud_state=%d\n",
                stalled.running ? 1 : 0,
                stalled.open ? 1 : 0,
                stalled.hud.running ? 1 : 0,
                stalled.hud.worker_exited ? 1 : 0,
                static_cast<void*>(window),
                window != nullptr && IsWindowVisible(window) ? 1 : 0,
                stalled.state.han_spacing_percent,
                stalled.hud_scene.spacing_percent);
        }
        CHECK(restarted_exited);
    }
}

void test_hotkey_rebind_conflict_unbind_and_restart() {
    const SettingsState defaults = default_settings();
    const HotkeyBinding default_settings_binding{
        MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '0'};
    CHECK(defaults.hotkeys[static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
          default_settings_binding);
    for (const auto action : kHotkeyActions) {
        if (action != HotkeyAction::toggle_settings) {
            CHECK(defaults.hotkeys[static_cast<std::size_t>(action)] ==
                  HotkeyBinding{});
        }
    }
    const std::string legacy =
        "{\"schema_version\":1,\"ui_language\":\"en\","
        "\"ui_language_mode\":\"manual\",\"startup_update_check\":true}\n";
    const std::filesystem::path legacy_path = test_config(L"hotkey-legacy");
    write_utf8(legacy_path, legacy);
    SettingsState legacy_state;
    CHECK(load_settings_file(legacy_path, legacy_state) == LoadStatus::loaded);
    CHECK(legacy_state.startup_update_check);
    CHECK(legacy_state.ui_language == UiLanguage::english);
    CHECK(legacy_state.ui_language_manual);
    CHECK(legacy_state.hotkeys == defaults.hotkeys);

    HostWindow host;
    CHECK(host.create(80, 60, 1280, 800));
    if (host.hwnd == nullptr) {
        return;
    }
    if (!bring_to_foreground_best_effort(host.hwnd)) {
        report_environment_skip("hotkey-rebind", host.hwnd);
        environment_unsupported = true;
        return;
    }
    pump_messages(100);
    const std::filesystem::path config = test_config(L"hotkey-rebind");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    const HotkeyProbeResult probe = probe_hotkey_registration(host.hwnd);
    std::unique_ptr<ControlledHotkeyRegistration> controlled_registration;
    if (!probe.available &&
        (probe.error == ERROR_ACCESS_DENIED ||
         probe.error == ERROR_HOTKEY_ALREADY_REGISTERED)) {
        controlled_registration = std::make_unique<ControlledHotkeyRegistration>();
        hotkey_registration_controlled = true;
        std::fprintf(
            stderr,
            "RegisterHotKey unavailable in this desktop session (error=%lu); "
            "using the controlled Win32 registration boundary.\n",
            static_cast<unsigned long>(probe.error));
    }
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    if (!controller) {
        return;
    }
    CHECK(wait_until(3000, [&]() { return controller->diagnostics().running; }));
    CHECK(wait_until(3000, [&]() {
        return controller->diagnostics().hotkey_registered;
    }));
    const SettingsDiagnostics initial = controller->diagnostics();
    if (controlled_registration != nullptr) {
        CHECK(initial.hotkey_registered);
    } else if (!initial.hotkey_registered) {
        CHECK(!probe.available);
        CHECK(probe.error == ERROR_ACCESS_DENIED ||
              probe.error == ERROR_HOTKEY_ALREADY_REGISTERED);
        hotkey_injected = true;
    } else {
        CHECK(probe.available);
    }
    const auto trigger_settings_hotkey = [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        const HotkeyBinding binding = current.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)];
        if (current.hotkey_registered && !hotkey_registration_controlled) {
            send_key(static_cast<WORD>(binding.virtual_key),
                (binding.modifiers & MOD_CONTROL) != 0,
                (binding.modifiers & MOD_ALT) != 0);
        } else {
            const HWND window = own_settings_window();
            if (window != nullptr) {
                PostMessageW(window, WM_HOTKEY,
                    static_cast<WPARAM>(detail::hotkey_id_for(
                        HotkeyAction::toggle_settings)),
                    MAKELPARAM(binding.modifiers & ~MOD_NOREPEAT,
                        binding.virtual_key));
            }
        }
    };
    trigger_settings_hotkey();
    CHECK(wait_until(3000, [&]() {
        return controller->diagnostics().open &&
            own_settings_window() != nullptr &&
            window_has_real_foreground_and_focus(own_settings_window());
    }));
    CHECK(controller->select_page(SettingsPage::hotkeys));
    CHECK(wait_until(2000, [&]() {
        InvalidateRect(own_settings_window(), nullptr, FALSE);
        UpdateWindow(own_settings_window());
        const auto current = controller->diagnostics();
        return current.page == SettingsPage::hotkeys &&
            current.visible_ui_text.find(L"打开/关闭设置窗口") != std::wstring::npos &&
            current.hotkey_bind_rects[0].right > current.hotkey_bind_rects[0].left;
    }));

    const HotkeyBinding ctrl_alt_9{MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '9'};
    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_9));
    SettingsDiagnostics rebound;
    CHECK(wait_until(2000, [&]() {
        rebound = controller->diagnostics();
        return rebound.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] == ctrl_alt_9;
    }));
    SettingsState persisted;
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.hotkeys[
        static_cast<std::size_t>(HotkeyAction::toggle_settings)] == ctrl_alt_9);

    const HotkeyBinding ctrl_alt_8{MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '8'};
    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_8));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] == ctrl_alt_8;
    }));
    const HWND active_settings_window = own_settings_window();
    CHECK(active_settings_window != nullptr);
    PostMessageW(active_settings_window, WM_HOTKEY,
        static_cast<WPARAM>(detail::hotkey_id_for(
            HotkeyAction::toggle_settings)),
        MAKELPARAM(ctrl_alt_9.modifiers & ~MOD_NOREPEAT,
            ctrl_alt_9.virtual_key));
    pump_messages(120);
    CHECK(controller->diagnostics().open);
    if (controlled_registration != nullptr &&
        active_settings_window != nullptr) {
        CHECK(controlled_registration->has_registration(
            active_settings_window,
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_settings)),
            ctrl_alt_8.modifiers,
            ctrl_alt_8.virtual_key));
    }
    // 同动作重复键由 Register/Unregister 显式替换，不保留旧组合。
    const std::string before_duplicate = read_utf8(config);
    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_8));
    pump_messages(120);
    CHECK(read_utf8(config) == before_duplicate);

    const HotkeyBinding ctrl_alt_6{MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '6'};
    CHECK(controller->set_hotkey(HotkeyAction::toggle_lyrics, ctrl_alt_6));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_lyrics)] ==
                ctrl_alt_6;
    }));
    SettingsState before_cross_action_conflict;
    CHECK(load_settings_file(config, before_cross_action_conflict) ==
          LoadStatus::loaded);
    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_6));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.hotkeys[
                   static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                   ctrl_alt_8 &&
               current.state.hotkeys[static_cast<std::size_t>(
                   HotkeyAction::toggle_lyrics)] == ctrl_alt_6 &&
               current.hotkey_feedback_error &&
               !current.hotkey_feedback.empty();
    }));
    SettingsState after_cross_action_conflict;
    CHECK(load_settings_file(config, after_cross_action_conflict) ==
          LoadStatus::loaded);
    CHECK(after_cross_action_conflict.hotkeys ==
          before_cross_action_conflict.hotkeys);
    if (own_settings_window() != nullptr) {
        PostMessageW(
            own_settings_window(),
            WM_HOTKEY,
            static_cast<WPARAM>(detail::hotkey_id_for(HotkeyAction::toggle_lyrics)),
            MAKELPARAM(
                ctrl_alt_6.modifiers & ~MOD_NOREPEAT,
                ctrl_alt_6.virtual_key));
        pump_messages(120);
        CHECK(controller->diagnostics().open);
    }
    trigger_settings_hotkey();
    CHECK(wait_until(3000, [&]() {
        return !controller->diagnostics().open &&
            IsWindowVisible(own_settings_window()) == FALSE;
    }));
    trigger_settings_hotkey();
    CHECK(wait_until(3000, [&]() {
        return controller->diagnostics().open &&
            window_has_real_foreground_and_focus(own_settings_window());
    }));
    CHECK(controller->select_page(SettingsPage::hotkeys));

    // 与外部占用组合冲突时拒绝新键，旧绑定仍保持可用。
    HWND occupied_window = nullptr;
    bool occupied_ready = false;
    HANDLE occupied_thread = nullptr;
    const HWND occupied_owner =
        reinterpret_cast<HWND>(static_cast<std::intptr_t>(0x4C99));
    const HotkeyBinding occupied{MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '7'};
    if (controlled_registration != nullptr) {
        controlled_registration->occupy(
            occupied_owner, 0x4C99, occupied.modifiers, occupied.virtual_key);
        occupied_ready = true;
    } else {
        occupied_thread = CreateThread(nullptr, 0, +[](void*) -> DWORD {
            WNDCLASSEXW cls{};
            cls.cbSize = sizeof(cls);
            cls.lpfnWndProc = [](HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
                if (message == WM_DESTROY) {
                    PostQuitMessage(0);
                    return 0;
                }
                return DefWindowProcW(window, message, wparam, lparam);
            };
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.lpszClassName = L"LeonidaRadioHotkeyOccupier";
            if (RegisterClassExW(&cls) == 0 &&
                GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                return 1;
            }
            const HWND window = CreateWindowExW(0, cls.lpszClassName,
                L"Hotkey Occupier", WS_POPUP, 0, 0, 10, 10,
                nullptr, nullptr, cls.hInstance, nullptr);
            if (window == nullptr) {
                return 2;
            }
            (void)RegisterHotKey(window, 0x4C99,
                MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '7');
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                DispatchMessageW(&message);
            }
            (void)UnregisterHotKey(window, 0x4C99);
            DestroyWindow(window);
            return 0;
        }, nullptr, 0, nullptr);
        if (occupied_thread != nullptr) {
            for (int attempt = 0; attempt < 60; ++attempt) {
                pump_messages(20);
                occupied_window = FindWindowW(L"LeonidaRadioHotkeyOccupier",
                    L"Hotkey Occupier");
                if (occupied_window != nullptr &&
                    RegisterHotKey(occupied_window, 0x4C9A,
                        MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '7') == FALSE &&
                    GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED) {
                    occupied_ready = true;
                    break;
                }
                if (occupied_window != nullptr) {
                    (void)UnregisterHotKey(occupied_window, 0x4C9A);
                }
                Sleep(20);
            }
        }
    }
    if (controlled_registration != nullptr) {
        CHECK(occupied_ready);
    }
    const std::string before_conflict = read_utf8(config);
    if (occupied_ready) {
        CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, occupied));
        CHECK(wait_until(2000, [&]() {
            const auto current = controller->diagnostics();
            return current.state.hotkeys[
                static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                    ctrl_alt_8 &&
                current.hotkey_registered &&
                current.hotkey_feedback_error &&
                !current.hotkey_feedback.empty();
        }));
        CHECK(read_utf8(config) == before_conflict);
        CHECK(wait_until(2000, [&]() {
            const HWND window = own_settings_window();
            if (window != nullptr) {
                InvalidateRect(window, nullptr, FALSE);
                UpdateWindow(window);
            }
            const SettingsDiagnostics current = controller->diagnostics();
            return !current.hotkey_feedback.empty() &&
                current.visible_ui_text.find(current.hotkey_feedback) !=
                    std::wstring::npos;
        }));
        // 冲突提示后旧绑定仍实际打开/关闭设置窗口。
        trigger_settings_hotkey();
        CHECK(wait_until(3000, [&]() {
            return !controller->diagnostics().open &&
                IsWindowVisible(own_settings_window()) == FALSE;
        }));
        trigger_settings_hotkey();
        CHECK(wait_until(3000, [&]() {
            return controller->diagnostics().open &&
                window_has_real_foreground_and_focus(own_settings_window());
        }));
        CHECK(controller->select_page(SettingsPage::hotkeys));
        if (controlled_registration != nullptr &&
            own_settings_window() != nullptr) {
            CHECK(controlled_registration->has_registration(
                own_settings_window(),
                static_cast<int>(detail::hotkey_id_for(
                    HotkeyAction::toggle_settings)),
                ctrl_alt_8.modifiers,
                ctrl_alt_8.virtual_key));
        }
    }
    if (controlled_registration != nullptr) {
        controlled_registration->release(occupied_owner, 0x4C99);
    } else if (occupied_window != nullptr) {
        (void)PostMessageW(occupied_window, WM_CLOSE, 0, 0);
    }
    if (!controlled_registration && occupied_thread != nullptr) {
        CHECK(WaitForSingleObject(occupied_thread, 3000) == WAIT_OBJECT_0);
        (void)CloseHandle(occupied_thread);
    }

    if (controlled_registration != nullptr) {
        // 恢复默认也属于注册事务：默认组合被占用时，旧绑定和配置必须保持。
        CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_8));
        CHECK(wait_until(2000, [&]() {
            const SettingsDiagnostics current = controller->diagnostics();
            return current.state.hotkeys[
                       static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                       ctrl_alt_8 &&
                   !current.hotkey_feedback_error;
        }));
        const HWND default_owner =
            reinterpret_cast<HWND>(static_cast<std::intptr_t>(0x4C9A));
        controlled_registration->occupy(
            default_owner,
            0x4C9A,
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key);
        SettingsState before_reset_conflict;
        CHECK(load_settings_file(config, before_reset_conflict) == LoadStatus::loaded);
        CHECK(controller->reset_hotkeys());
        CHECK(wait_until(2000, [&]() {
            const SettingsDiagnostics current = controller->diagnostics();
            return current.state.hotkeys[
                       static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                       ctrl_alt_8 &&
                   current.hotkey_registered &&
                   current.hotkey_feedback_error &&
                   !current.hotkey_feedback.empty();
        }));
        SettingsState after_reset_conflict;
        CHECK(load_settings_file(config, after_reset_conflict) == LoadStatus::loaded);
        CHECK(after_reset_conflict.hotkeys == before_reset_conflict.hotkeys);
        if (own_settings_window() != nullptr) {
            CHECK(controlled_registration->has_registration(
                own_settings_window(),
                static_cast<int>(detail::hotkey_id_for(
                    HotkeyAction::toggle_settings)),
                ctrl_alt_8.modifiers,
                ctrl_alt_8.virtual_key));
        }
        controlled_registration->release(default_owner, 0x4C9A);
    }

    // 解绑后发送旧排队消息不会切换设置窗口。
    CHECK(controller->clear_hotkey(HotkeyAction::toggle_settings));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                HotkeyBinding{};
    }));
    const HWND settings_window_handle = own_settings_window();
    CHECK(settings_window_handle != nullptr);
    PostMessageW(settings_window_handle, WM_HOTKEY,
        static_cast<WPARAM>(detail::hotkey_id_for(
            HotkeyAction::toggle_settings)),
        MAKELPARAM(ctrl_alt_8.modifiers & ~MOD_NOREPEAT,
            ctrl_alt_8.virtual_key));
    pump_messages(120);
    CHECK(controller->diagnostics().open);

    CHECK(controller->reset_hotkeys());
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys ==
               defaults.hotkeys;
    }));
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.hotkeys == defaults.hotkeys);

    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_9));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                ctrl_alt_9;
    }));
    CHECK(controller->reset_page(SettingsPage::hotkeys));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys == defaults.hotkeys;
    }));
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.hotkeys == defaults.hotkeys);
    if (controlled_registration != nullptr && own_settings_window() != nullptr) {
        CHECK(controlled_registration->has_registration(
            own_settings_window(),
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_settings)),
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key));
    }

    // 另一动作暂持默认组合时，恢复默认必须识别该内部占用并在同一事务内释放。
    CHECK(controller->clear_hotkey(HotkeyAction::toggle_settings));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                HotkeyBinding{};
    }));
    CHECK(controller->set_hotkey(
        HotkeyAction::toggle_lyrics, default_settings_binding));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_lyrics)] ==
                default_settings_binding;
    }));
    CHECK(controller->reset_hotkeys());
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.hotkeys == defaults.hotkeys &&
            !current.hotkey_feedback_error;
    }));
    if (controlled_registration != nullptr && own_settings_window() != nullptr) {
        CHECK(controlled_registration->has_registration(
            own_settings_window(),
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_settings)),
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key));
        CHECK(!controlled_registration->has_registration(
            own_settings_window(),
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_lyrics)),
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key));
    }
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.hotkeys == defaults.hotkeys);

    CHECK(controller->set_hotkey(HotkeyAction::toggle_settings, ctrl_alt_8));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                ctrl_alt_8;
    }));
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().state.han_spacing_percent == -25;
    }));
    const HWND reset_default_owner =
        reinterpret_cast<HWND>(static_cast<std::intptr_t>(0x4C9B));
    if (controlled_registration != nullptr) {
        controlled_registration->occupy(
            reset_default_owner,
            0x4C9B,
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key);
    }
    CHECK(controller->reset_all());
    if (controlled_registration != nullptr) {
        CHECK(wait_until(2000, [&]() {
            const SettingsDiagnostics current = controller->diagnostics();
            return current.state.han_spacing_percent == -40 &&
                current.state.hotkeys[
                    static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
                    ctrl_alt_8 &&
                current.hotkey_registered &&
                current.hotkey_feedback_error &&
                !current.hotkey_feedback.empty();
        }));
        SettingsState after_reset_all_conflict;
        CHECK(load_settings_file(config, after_reset_all_conflict) ==
              LoadStatus::loaded);
        CHECK(after_reset_all_conflict.han_spacing_percent == -40);
        CHECK(after_reset_all_conflict.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_settings)] ==
            ctrl_alt_8);
        if (own_settings_window() != nullptr) {
            CHECK(controlled_registration->has_registration(
                own_settings_window(),
                static_cast<int>(detail::hotkey_id_for(
                    HotkeyAction::toggle_settings)),
                ctrl_alt_8.modifiers,
                ctrl_alt_8.virtual_key));
        }
        controlled_registration->release(reset_default_owner, 0x4C9B);
        CHECK(controller->reset_all());
    }
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.han_spacing_percent == -40 &&
            current.state.hotkeys == defaults.hotkeys &&
            !current.hotkey_feedback_error;
    }));
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.hotkeys == defaults.hotkeys);
    if (controlled_registration != nullptr && own_settings_window() != nullptr) {
        CHECK(controlled_registration->has_registration(
            own_settings_window(),
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_settings)),
            default_settings_binding.modifiers,
            default_settings_binding.virtual_key));
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(4000));
    pump_messages(100);

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    CHECK(restarted != nullptr);
    if (restarted) {
        CHECK(wait_until(2500, [&]() {
            return restarted->diagnostics().running;
        }));
        CHECK(restarted->state().hotkeys == defaults.hotkeys);
        CHECK(restarted->diagnostics().load_status == LoadStatus::loaded);
        restarted->request_stop();
        CHECK(restarted->wait_until_exited(3000));
        pump_messages(60);
    }
}

void test_hotkey_capture_ui_and_unavailable_feedback() {
    HostWindow host;
    CHECK(host.create(80, 60, 1280, 800));
    if (host.hwnd == nullptr || !bring_to_foreground_best_effort(host.hwnd)) {
        report_environment_skip("hotkey-capture-ui", host.hwnd);
        environment_unsupported = true;
        return;
    }
    pump_messages(80);

    ControlledHotkeyRegistration controlled_registration;
    hotkey_registration_controlled = true;
    std::array<std::atomic<int>, 7> dispatch_counts{};
    std::atomic<bool> dispatch_available{true};
    SettingsOptions options;
    options.config_path = test_config(L"hotkey-capture-ui");
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    options.dispatch_hotkey = [&](HotkeyAction action) {
        const std::size_t index = static_cast<std::size_t>(action);
        if (index < dispatch_counts.size()) {
            dispatch_counts[index].fetch_add(1, std::memory_order_relaxed);
        }
        return dispatch_available.load(std::memory_order_acquire);
    };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    if (!controller) {
        return;
    }
    CHECK(wait_until(3000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.running && current.hotkey_registered;
    }));
    CHECK(controller->set_open(true));
    CHECK(wait_until(3000, [&]() {
        const HWND window = own_settings_window();
        return controller->diagnostics().open && window != nullptr &&
            window_has_real_foreground_and_focus(window);
    }));
    CHECK(controller->select_page(SettingsPage::hotkeys));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.page == SettingsPage::hotkeys &&
            current.hotkey_bind_rects[0].right >
                current.hotkey_bind_rects[0].left;
    }));

    const auto force_hotkey_page_paint = [&](
        UiLanguage language,
        const wchar_t* nav) {
        SettingsDiagnostics current;
        return wait_until(2500, [&]() {
            const HWND window = own_settings_window();
            if (window != nullptr) {
                InvalidateRect(window, nullptr, FALSE);
                UpdateWindow(window);
            }
            current = controller->diagnostics();
            return current.page == SettingsPage::hotkeys &&
                current.state.ui_language == language &&
                current.visible_ui_text.find(nav) != std::wstring::npos;
        });
    };

    // 六个空绑定在三种界面语言下都必须显示当地文案，不能把简中当颜色哨兵。
    CHECK(controller->set_ui_language(UiLanguage::simplify_chinese));
    CHECK(force_hotkey_page_paint(UiLanguage::simplify_chinese, L"快捷键"));
    CHECK(count_text_occurrences(
        controller->diagnostics().visible_ui_text, L"未绑定") == 6);
    CHECK(controller->set_ui_language(UiLanguage::traditional_chinese));
    CHECK(force_hotkey_page_paint(UiLanguage::traditional_chinese, L"快速鍵"));
    CHECK(count_text_occurrences(
        controller->diagnostics().visible_ui_text, L"未綁定") == 6);
    CHECK(controller->diagnostics().visible_ui_text.find(L"未绑定") ==
          std::wstring::npos);
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(force_hotkey_page_paint(UiLanguage::english, L"Hotkeys"));
    CHECK(count_text_occurrences(
        controller->diagnostics().visible_ui_text, L"Unbound") == 6);
    CHECK(controller->diagnostics().visible_ui_text.find(L"未绑定") ==
          std::wstring::npos);

    const auto begin_capture_by_click = [&](HotkeyAction action) {
        const HWND window = own_settings_window();
        const SettingsDiagnostics current = controller->diagnostics();
        const std::size_t index = static_cast<std::size_t>(action);
        if (window == nullptr ||
            current.hotkey_bind_rects[index].right <=
                current.hotkey_bind_rects[index].left) {
            return false;
        }
        const RECT& rect = current.hotkey_bind_rects[index];
        click_client(window, {
            (rect.left + rect.right) / 2,
            (rect.top + rect.bottom) / 2,
        });
        return wait_until(1500, [&]() {
            const SettingsDiagnostics state = controller->diagnostics();
            return state.hotkey_capture_active &&
                state.hotkey_capture_action == action;
        });
    };

    // 使用真实的 AttachThreadInput/GetKeyboardState/SetKeyboardState，
    // 向设置窗口同步投递带官方扫描码与 context bit 的键盘消息。
    const auto send_capture_key = [&](
        WORD virtual_key,
        std::initializer_list<WORD> modifiers,
        bool syskey) {
        const HWND window = own_settings_window();
        if (window == nullptr) {
            return false;
        }
        const DWORD target_thread =
            GetWindowThreadProcessId(window, nullptr);
        const DWORD test_thread = GetCurrentThreadId();
        const bool attached = target_thread == test_thread ||
            AttachThreadInput(test_thread, target_thread, TRUE) != FALSE;
        if (!attached) {
            return false;
        }
        std::array<BYTE, 256> original{};
        const bool original_read =
            GetKeyboardState(original.data()) != FALSE;
        std::array<BYTE, 256> pressed = original;
        for (const WORD modifier : modifiers) {
            if (modifier == VK_CONTROL) {
                pressed[VK_CONTROL] = 0x80;
                pressed[VK_LCONTROL] = 0x80;
            } else if (modifier == VK_SHIFT) {
                pressed[VK_SHIFT] = 0x80;
                pressed[VK_LSHIFT] = 0x80;
            } else if (modifier == VK_MENU) {
                pressed[VK_MENU] = 0x80;
                pressed[VK_LMENU] = 0x80;
            } else {
                pressed[modifier] = 0x80;
            }
        }
        pressed[virtual_key] = 0x80;
        bool sent = original_read &&
            SetKeyboardState(pressed.data()) != FALSE;
        if (sent) {
            const UINT scan_code =
                MapVirtualKeyW(virtual_key, MAPVK_VK_TO_VSC);
            LPARAM lparam =
                1 | (static_cast<LPARAM>(scan_code) << 16);
            if (syskey) {
                lparam |= static_cast<LPARAM>(1) << 29;
            }
            (void)SendMessageW(
                window,
                syskey ? WM_SYSKEYDOWN : WM_KEYDOWN,
                virtual_key,
                lparam);
        }
        if (original_read) {
            (void)SetKeyboardState(original.data());
        }
        if (target_thread != test_thread) {
            (void)AttachThreadInput(test_thread, target_thread, FALSE);
        }
        return sent;
    };

    // 修饰键自身不能提交；它保持录入态，等待后续主键。
    CHECK(begin_capture_by_click(HotkeyAction::toggle_lyrics));
    CHECK(send_capture_key(VK_CONTROL, {VK_CONTROL}, false));
    {
        const SettingsDiagnostics current = controller->diagnostics();
        CHECK(current.hotkey_capture_active);
        CHECK(current.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_lyrics)] ==
                HotkeyBinding{});
    }

    // Alt 组合通常通过 WM_SYSKEYDOWN 到达，context bit 必须进入解析。
    const HotkeyBinding alt_f2{MOD_ALT | MOD_NOREPEAT, VK_F2};
    CHECK(begin_capture_by_click(HotkeyAction::toggle_lyrics));
    CHECK(send_capture_key(VK_F2, {VK_MENU}, true));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_lyrics)] ==
                alt_f2 &&
            !current.hotkey_capture_active;
    }));

    // 扫描码 0x0A 本身不是修饰位，Ctrl+9 不得被录成 Ctrl+Win+9。
    const HotkeyBinding ctrl_9{MOD_CONTROL | MOD_NOREPEAT, '9'};
    CHECK(MapVirtualKeyW('9', MAPVK_VK_TO_VSC) != 0);
    CHECK(begin_capture_by_click(HotkeyAction::toggle_layout_edit));
    CHECK(send_capture_key('9', {VK_CONTROL}, false));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_layout_edit)] ==
                ctrl_9 &&
            !current.hotkey_capture_active;
    }));

    // Win 修饰必须来自真实键状态，不能继续借用扫描码低位。
    const HotkeyBinding win_8{MOD_WIN | MOD_NOREPEAT, '8'};
    CHECK(begin_capture_by_click(
        HotkeyAction::toggle_pedestrian_captions));
    CHECK(send_capture_key('8', {VK_LWIN}, false));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.state.hotkeys[static_cast<std::size_t>(
                   HotkeyAction::toggle_pedestrian_captions)] == win_8 &&
            !current.hotkey_capture_active;
    }));

    // 无修饰普通键会被扫描码误判成成功绑定；修正后必须拒绝并保留原值。
    CHECK(begin_capture_by_click(HotkeyAction::toggle_hud_visibility));
    CHECK(send_capture_key('A', {}, false));
    CHECK(wait_until(1500, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return !current.hotkey_capture_active &&
            current.hotkey_feedback_error;
    }));
    CHECK(controller->diagnostics().state.hotkeys[static_cast<std::size_t>(
        HotkeyAction::toggle_hud_visibility)] == HotkeyBinding{});

    // Esc 与公开 cancel API 都退出录入态而保留窗口。
    CHECK(begin_capture_by_click(HotkeyAction::switch_profile));
    CHECK(send_capture_key(VK_ESCAPE, {}, false));
    CHECK(wait_until(1500, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return !current.hotkey_capture_active && current.open;
    }));
    CHECK(begin_capture_by_click(HotkeyAction::toggle_hud_visibility));
    CHECK(controller->cancel_hotkey_capture());
    CHECK(wait_until(1500, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return !current.hotkey_capture_active && current.open;
    }));

    // 公开 begin API 必须真正进入指定动作的录入态。
    CHECK(controller->begin_hotkey_capture(
        HotkeyAction::toggle_pedestrian_captions));
    CHECK(wait_until(1500, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return current.hotkey_capture_active &&
            current.hotkey_capture_action ==
                HotkeyAction::toggle_pedestrian_captions;
    }));
    CHECK(controller->cancel_hotkey_capture());
    CHECK(wait_until(1500, [&]() {
        return !controller->diagnostics().hotkey_capture_active;
    }));

    // 真实失焦关闭后，重开不得继承录入态。
    CHECK(controller->begin_hotkey_capture(HotkeyAction::switch_profile));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().hotkey_capture_active;
    }));
    const HWND active_settings_window = own_settings_window();
    CHECK(active_settings_window != nullptr);
    CHECK(bring_to_foreground(host.hwnd));
    CHECK(wait_until(2000, [&]() {
        const SettingsDiagnostics current = controller->diagnostics();
        return !current.open && !current.hotkey_capture_active;
    }));
    CHECK(active_settings_window == nullptr ||
          IsWindowVisible(active_settings_window) == FALSE);
    CHECK(controller->set_open(true));
    CHECK(wait_until(3000, [&]() {
        const HWND window = own_settings_window();
        return controller->diagnostics().open && window != nullptr &&
            window_has_real_foreground_and_focus(window);
    }));
    CHECK(controller->select_page(SettingsPage::hotkeys));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().page == SettingsPage::hotkeys &&
            controller->diagnostics().hotkey_bind_rects[0].right >
                controller->diagnostics().hotkey_bind_rects[0].left;
    }));
    CHECK(!controller->diagnostics().hotkey_capture_active);

    // 受控注册边界回放按住重复输入：MOD_NOREPEAT 只投递一次，
    // 通用派发计数只落在目标动作。
    const HotkeyBinding repeat_binding{
        MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, '8'};
    const std::size_t repeat_target =
        static_cast<std::size_t>(HotkeyAction::toggle_tactical_board);
    CHECK(controller->set_hotkey(
        HotkeyAction::toggle_tactical_board, repeat_binding));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[repeat_target] ==
            repeat_binding;
    }));
    const HWND repeat_window = own_settings_window();
    CHECK(repeat_window != nullptr);
    if (repeat_window != nullptr) {
        CHECK(controlled_registration.hold_registered_key(
            repeat_window,
            static_cast<int>(detail::hotkey_id_for(
                HotkeyAction::toggle_tactical_board)),
            repeat_binding.virtual_key,
            8) == 1);
    }
    CHECK(wait_until(2000, [&]() {
        return dispatch_counts[repeat_target].load(
            std::memory_order_relaxed) == 1;
    }));
    Sleep(120);
    int total_dispatches = 0;
    for (const auto& count : dispatch_counts) {
        total_dispatches += count.load(std::memory_order_relaxed);
    }
    CHECK(dispatch_counts[repeat_target].load(
        std::memory_order_relaxed) == 1);
    CHECK(total_dispatches == 1);
    CHECK(controller->diagnostics().open);

    // 未接入的动作不能静默无效果；热键触发后显示三语本地化的不可用说明。
    dispatch_available.store(false, std::memory_order_release);
    const HotkeyBinding unavailable_binding{
        MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, '7'};
    CHECK(controller->set_hotkey(
        HotkeyAction::toggle_lyrics, unavailable_binding));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.hotkeys[
            static_cast<std::size_t>(HotkeyAction::toggle_lyrics)] ==
                unavailable_binding;
    }));
    struct UnavailableCase {
        UiLanguage language;
        const wchar_t* nav;
        const wchar_t* expected;
    };
    constexpr std::array<UnavailableCase, 3> unavailable_cases{{
        {UiLanguage::simplify_chinese, L"快捷键", L"尚未接入“歌词开关”"},
        {UiLanguage::traditional_chinese, L"快速鍵", L"尚未接入「歌詞開關」"},
        {UiLanguage::english, L"Hotkeys", L"Not available yet: Toggle lyrics"},
    }};
    for (const UnavailableCase& item : unavailable_cases) {
        CHECK(controller->set_ui_language(item.language));
        CHECK(force_hotkey_page_paint(item.language, item.nav));
        const HWND visible_settings_window = own_settings_window();
        CHECK(visible_settings_window != nullptr);
        if (visible_settings_window != nullptr) {
            PostMessageW(
                visible_settings_window,
                WM_HOTKEY,
                static_cast<WPARAM>(detail::hotkey_id_for(
                    HotkeyAction::toggle_lyrics)),
                MAKELPARAM(
                    unavailable_binding.modifiers & ~MOD_NOREPEAT,
                    unavailable_binding.virtual_key));
        }
        CHECK(wait_until(1800, [&]() {
            const HWND window = own_settings_window();
            if (window != nullptr) {
                InvalidateRect(window, nullptr, FALSE);
                UpdateWindow(window);
            }
            const SettingsDiagnostics current = controller->diagnostics();
            return current.hotkey_feedback.find(item.expected) !=
                       std::wstring::npos &&
                current.visible_ui_text.find(item.expected) !=
                    std::wstring::npos;
        }));
    }

    (void)controller->cancel_hotkey_capture();
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(80);
}

void test_caption_mode_and_order_drive_hud_and_preview() {
    HostWindow host;
    CHECK(host.create(100, 70, 1280, 800));
    if (host.hwnd == nullptr) {
        return;
    }
    pump_messages(80);
    const std::filesystem::path config = test_config(L"captions");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    // 预览与 HUD 同步是页面/状态逻辑，不依赖悬浮窗保持打开。
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(controller->set_lyrics_mode(CaptionMode::bilingual));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::bilingual));
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_until(1800, [&]() {
        const auto state = controller->diagnostics();
        return state.state.bilingual_order == BilingualOrder::original_first &&
               state.hud_scene.lines.size() == 2;
    }));
    const auto changed = controller->diagnostics();
    CHECK(changed.preview_first_text == L"The coast road is clear. Meet me by the old diner.");
    CHECK(changed.preview_second_text == L"海岸公路畅通，在旧餐馆旁会合。");
    CHECK(changed.hud_scene.lines[0].text.find(L"Roll your window down") != std::wstring::npos);
    CHECK(changed.hud_scene.lines[1].text == L"把车窗摇下来吧，让海风陪你走完这一段。");
    CHECK(changed.preview_chinese_width > 0.0 && changed.preview_english_width > 0.0);
    CHECK(changed.save_count >= 3);

    // 最近调整的底部字幕通道决定字幕页预览（译文即中文行），歌词通道不再覆盖它。
    CHECK(controller->set_bottom_caption_mode(CaptionMode::translation));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.bottom_caption_mode == CaptionMode::translation &&
               state.hud_scene.lines.size() == 1 &&
               state.preview_chinese_visible && !state.preview_english_visible &&
               state.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。";
    }));

    // 再调整歌词通道后，预览立即跟随歌词模式，但共享双语顺序。
    CHECK(controller->set_lyrics_mode(CaptionMode::translation));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.lyrics_mode == CaptionMode::translation &&
               state.preview_chinese_visible && !state.preview_english_visible;
    }));
    CHECK(controller->set_lyrics_mode(CaptionMode::bilingual));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_chinese_visible && state.preview_english_visible &&
               state.preview_first_text == L"The coast road is clear. Meet me by the old diner." &&
               state.preview_second_text == L"海岸公路畅通，在旧餐馆旁会合。";
    }));
    // 外观页始终用双语预览，不随字幕页通道切换。
    CHECK(controller->set_ui_language(UiLanguage::simplify_chinese));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::original));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_english_visible && !state.preview_chinese_visible;
    }));
    CHECK(controller->select_page(SettingsPage::appearance));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_chinese_visible && state.preview_english_visible;
    }));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_english_visible && !state.preview_chinese_visible;
    }));

    CHECK(controller->set_bottom_caption_mode(CaptionMode::original));
    CHECK(wait_until(1000, [&]() {
        const auto state = controller->diagnostics();
        return state.state.bottom_caption_mode == CaptionMode::original &&
               state.hud_scene.lines.size() == 1 &&
               state.hud_scene.lines[0].text.find(L"Roll your window down") != std::wstring::npos;
    }));

    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(1000, [&]() {
        return controller->diagnostics().state.ui_language == UiLanguage::english;
    }));
    const auto english = controller->diagnostics();
    CHECK(english.preview_first_text == L"The coast road is clear. Meet me by the old diner.");
    CHECK(!english.preview_chinese_visible);
    CHECK(english.preview_english_visible);
    CHECK(english.hud_scene.lines.size() == 1);
    CHECK(english.hud_scene.lines[0].text.find(L"Roll your window down") != std::wstring::npos);

    CHECK(controller->reset_all());
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -40 &&
               state.state.lyrics_mode == CaptionMode::bilingual &&
               state.state.bottom_caption_mode == CaptionMode::translation &&
               state.state.bilingual_order == BilingualOrder::translation_first &&
               state.state.ui_language == UiLanguage::simplify_chinese;
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
}

// 模拟现有唯一 HUD 会话：真实时间轴字幕保留，设置只覆盖呈现参数。
struct FakeExistingHudSession {
    mutable std::mutex mutex;
    std::vector<SettingsState> states;
    std::vector<leonidaradio::hud::HudScene> scenes;
    bool accept = true;

    bool apply(const SettingsState& state, leonidaradio::hud::HudScene& out) {
        std::lock_guard lock(mutex);
        states.push_back(state);
        if (!accept) {
            return false;
        }
        leonidaradio::hud::HudScene scene;
        scene.font_path = font_path().wstring();
        scene.expected_family = L"Maple Mono CN";
        scene.spacing_percent = state.han_spacing_percent;
        // 与 #7 当前真实字幕一致：按播放快照显示一条活动译文；没有可信播放时隐藏。
        scene.visible = state.han_spacing_percent != -50;
        if (scene.visible) {
            const wchar_t* original = L"Roll your window down. Let the sea breeze take you home.";
            const wchar_t* translation = L"把车窗摇下来吧，让海风陪你走完这一段。";
            if (state.bottom_caption_mode == CaptionMode::original) {
                scene.lines.push_back({
                    .text = original, .design_font_size = 25.0,
                    .design_center_x = 960.0, .design_baseline_y = 934.0});
            } else if (state.bottom_caption_mode == CaptionMode::translation) {
                scene.lines.push_back({
                    .text = translation, .design_font_size = 25.0,
                    .design_center_x = 960.0, .design_baseline_y = 934.0});
            } else {
                const bool translation_first =
                    state.bilingual_order == BilingualOrder::translation_first;
                scene.lines.push_back({
                    .text = translation_first ? translation : original,
                    .design_font_size = 25.0,
                    .design_center_x = 960.0, .design_baseline_y = 909.0});
                scene.lines.push_back({
                    .text = translation_first ? original : translation,
                    .design_font_size = 18.0,
                    .design_center_x = 960.0, .design_baseline_y = 940.0,
                    .color = 0xFFE8E7DFu, .opacity = 0.78});
            }
        }
        scenes.push_back(scene);
        out = scene;
        return true;
    }
};

void test_external_hud_port_applies_settings_without_owning_overlay() {
    const std::filesystem::path config = test_config(L"external-port");
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = true;
    options.hold_module_reference = true;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    if (!controller) {
        return;
    }
    CHECK(wait_until(3000, [&]() { return controller->diagnostics().running; }));
    const auto initial = controller->diagnostics();
    CHECK(initial.hud_start_error == leonidaradio::hud::OverlayError::none);
    CHECK(!initial.hud.running && !initial.hud.window_created);
    {
        std::lock_guard lock(session.mutex);
        CHECK(session.scenes.empty());
    }
    // 端口是应用入口：无外部窗口也能启动设置宿主，修改时驱动已有 HUD。
    const HWND settings_window = own_settings_window();
    CHECK(settings_window != nullptr);
    CHECK(controller->set_open(true));
    CHECK(wait_until(1200, [&]() { return controller->diagnostics().open; }));
    // 本机为无人交互会话，窗口可能因失焦自动收起；先确定关闭再验证页面预览语义。
    CHECK(controller->set_open(false));
    CHECK(wait_until(1200, [&]() { return !controller->diagnostics().open; }));
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1600, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -25 &&
               state.hud_scene.spacing_percent == -25 &&
               state.hud_update_count == 1;
    }));
    {
        std::lock_guard lock(session.mutex);
        CHECK(session.states.size() == 1);
        CHECK(session.states.back().han_spacing_percent == -25);
        CHECK(session.scenes.size() == 1);
        CHECK(session.scenes.back().spacing_percent == -25);
        CHECK(session.scenes.back().lines.size() == 1);
        CHECK(session.scenes.back().lines[0].text == L"把车窗摇下来吧，让海风陪你走完这一段。");
    }
    const auto applied = controller->diagnostics();
    CHECK(applied.preview_chinese_width > initial.preview_chinese_width);
    CHECK(applied.save_count >= 1);
    CHECK(read_utf8(config).find("-25") != std::string::npos);

    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(controller->set_lyrics_mode(CaptionMode::original));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        // 原文模式只显示英文行，预览跟随刚调整的歌词通道。
        return state.state.lyrics_mode == CaptionMode::original &&
               !state.preview_chinese_visible && state.preview_english_visible &&
               state.preview_first_text == L"The coast road is clear. Meet me by the old diner.";
    }));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::bilingual));
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.hud_scene.lines.size() == 2 &&
               state.hud_scene.lines[0].text.find(L"Roll your window down") != std::wstring::npos &&
               state.hud_scene.lines[1].text == L"把车窗摇下来吧，让海风陪你走完这一段。" &&
               state.preview_first_text == L"The coast road is clear. Meet me by the old diner." &&
               state.preview_second_text == L"海岸公路畅通，在旧餐馆旁会合。";
    }));
    {
        std::lock_guard lock(session.mutex);
        CHECK(session.states.back().bottom_caption_mode == CaptionMode::bilingual);
        CHECK(session.states.back().bilingual_order == BilingualOrder::original_first);
        CHECK(session.states.back().lyrics_mode == CaptionMode::original);
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    // 退出设置宿主不会停止或清理现有 HUD 会话。
    pump_messages(80);
    CHECK(own_settings_window() == nullptr);

    // 外部会话拒绝时，不把失败应用计为成功，也不覆盖控制器上次已接受场景。
    FakeExistingHudSession rejecting;
    rejecting.accept = false;
    SettingsOptions reject_options = options;
    reject_options.hud_port.apply =
        [&rejecting](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return rejecting.apply(state, scene);
        };
    std::unique_ptr<SettingsController> rejected;
    CHECK(SettingsController::start(reject_options, rejected));
    if (rejected) {
        CHECK(wait_until(2500, [&]() { return rejected->diagnostics().running; }));
        const auto before = rejected->diagnostics();
        CHECK(before.hud_update_count == 0);
        CHECK(rejected->set_han_spacing(-30));
        CHECK(wait_until(1200, [&]() {
            return rejected->diagnostics().state.han_spacing_percent == -30;
        }));
        CHECK(rejected->diagnostics().hud_update_count == 0);
        CHECK(rejected->diagnostics().hud_scene.spacing_percent == before.hud_scene.spacing_percent);
        rejected->request_stop();
        CHECK(rejected->wait_until_exited(3000));
        pump_messages(80);
    }
}

void test_persistence_and_recovery_contract() {
    const std::filesystem::path path = test_config(L"roundtrip");
    SettingsState state = default_settings();
    state.han_spacing_percent = -50;
    state.lyrics_mode = CaptionMode::original;
    state.bottom_caption_mode = CaptionMode::bilingual;
    state.bilingual_order = BilingualOrder::original_first;
    state.missing_translation_policy = MissingTranslationPolicy::hide;
    state.police_caption_mode = CaptionMode::bilingual;
    state.lyrics_mode_explicit = true;
    state.ui_language = UiLanguage::traditional_chinese;
    state.startup_update_check = true;
    CHECK(save_settings_file(path, state) == SaveStatus::saved);
    SettingsState loaded;
    CHECK(load_settings_file(path, loaded) == LoadStatus::loaded);
    CHECK(loaded.han_spacing_percent == -50);
    CHECK(loaded.lyrics_mode == CaptionMode::original);
    CHECK(loaded.bottom_caption_mode == CaptionMode::bilingual);
    CHECK(loaded.bilingual_order == BilingualOrder::original_first);
    CHECK(loaded.missing_translation_policy == MissingTranslationPolicy::hide);
    CHECK(loaded.police_caption_mode == CaptionMode::bilingual);
    CHECK(loaded.lyrics_mode_explicit);
    CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
    CHECK(loaded.startup_update_check);
    CHECK(save_settings_file(path, sanitize(state)) == SaveStatus::unchanged);

    write_utf8(path, "{broken json");
    SettingsState recovered = default_settings();
    recovered.han_spacing_percent = 0;
    CHECK(load_settings_file(path, recovered) == LoadStatus::recovered_corrupt_file);
    CHECK(recovered.han_spacing_percent == -40);
    CHECK(!recovered.startup_update_check);
    const std::string backup = read_utf8(path);
    CHECK(backup.empty() == false);

    const std::filesystem::path directory_target = path.parent_path() / L"unwritable-target";
    std::error_code ignored;
    std::filesystem::create_directories(directory_target, ignored);
    CHECK(save_settings_file(directory_target, state) == SaveStatus::failed);
}

void test_focus_loss_and_escape_release_the_window() {
    HostWindow host;
    CHECK(host.create(90, 60, 900, 700));
    if (host.hwnd == nullptr) {
        return;
    }
    if (!bring_to_foreground_best_effort(host.hwnd)) {
        report_environment_skip("focus", host.hwnd);
        environment_unsupported = true;
        return;
    }
    pump_messages(80);
    SettingsOptions options;
    options.config_path = test_config(L"focus");
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->set_open(true));
    CHECK(wait_until(1500, [&]() { return controller->diagnostics().open; }));
    HWND window = own_settings_window();
    CHECK(window != nullptr);
    if (window != nullptr) {
        // 打开即应取得键盘焦点，无需先点击窗口；Tab/Esc 直接送到焦点窗口。
        const bool focus_ok = wait_until(1500, [&]() {
            const auto state = controller->diagnostics();
            return state.open && state.focused && GetForegroundWindow() == window;
        });
        if (!focus_ok) {
            const auto dbg = controller->diagnostics();
            std::fprintf(stderr, "FOCUSDBG open=%d focused=%d fg=%p window=%p visible=%d focusedcontrol=%s last_error=%s\n",
                dbg.open ? 1 : 0, dbg.focused ? 1 : 0, (void*)GetForegroundWindow(), (void*)window,
                IsWindowVisible(window) ? 1 : 0, dbg.focused_control.c_str(), dbg.last_error.c_str());
            DWORD pid = 0; const DWORD tid = GetWindowThreadProcessId(window, &pid);
            GUITHREADINFO gi{}; gi.cbSize = sizeof(gi);
            const BOOL got = GetGUIThreadInfo(tid, &gi);
            std::fprintf(stderr, "FOCUSDBG tid=%lu got=%d active=%p focus=%p capture=%p fgthread=%lu curthread=%lu\n",
                tid, got, (void*)gi.hwndActive, (void*)gi.hwndFocus, (void*)gi.hwndCapture,
                GetWindowThreadProcessId(GetForegroundWindow(), nullptr), GetCurrentThreadId());
            wchar_t cls[128]{}; wchar_t title[256]{}; DWORD fpid=0;
            const HWND fgw = GetForegroundWindow();
            GetClassNameW(fgw, cls, 128); GetWindowTextW(fgw, title, 256); GetWindowThreadProcessId(fgw, &fpid);
            std::fprintf(stderr, "FOCUSDBG fg_pid=%lu class=%ls title=%ls hostfg=%d\n", fpid, cls, title, GetForegroundWindow()==host.hwnd ? 1 : 0);
            RECT wr{}; GetWindowRect(window, &wr);
            std::fprintf(stderr, "FOCUSDBG window_rect=%ld,%ld,%ld,%ld style=%08lx exstyle=%08lx fg_ok=%d\n",
                wr.left, wr.top, wr.right, wr.bottom,
                (unsigned long)GetWindowLongPtrW(window, GWL_STYLE),
                (unsigned long)GetWindowLongPtrW(window, GWL_EXSTYLE),
                SetForegroundWindow(window) ? 1 : 0);
            pump_messages(100);
            std::fprintf(stderr, "FOCUSDBG after_set fg=%p focused=%d fg_pid=%lu\n",
                (void*)GetForegroundWindow(), controller->diagnostics().focused ? 1 : 0,
                GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        }
        CHECK(focus_ok);
        DWORD settings_process = 0;
        const DWORD settings_thread = GetWindowThreadProcessId(window, &settings_process);
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(gui);
        CHECK(settings_thread != 0 && settings_process == GetCurrentProcessId());
        CHECK(GetGUIThreadInfo(settings_thread, &gui) != FALSE);
        CHECK(gui.hwndFocus == window);

        // 先验证 Esc 能收起，再重开验证 Tab 能切页且仍保持键盘焦点。
        PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(wait_until(1200, [&]() {
            const auto state = controller->diagnostics();
            return !state.open && !state.focused && !state.capture_active;
        }));
        CHECK(IsWindowVisible(window) == FALSE);
        CHECK(controller->set_open(true));
        CHECK(wait_until(1500, [&]() { return controller->diagnostics().open; }));
        CHECK(wait_until(1500, [&]() { return GetForegroundWindow() == window; }));
        PostMessageW(window, WM_KEYDOWN, VK_TAB, 0);
        CHECK(wait_until(1500, [&]() {
            const auto state = controller->diagnostics();
            return state.page == SettingsPage::captions && state.focused_control == "nav.1";
        }));

        PostMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(wait_until(1200, [&]() {
            const auto state = controller->diagnostics();
            return !state.open && !state.focused && !state.capture_active;
        }));
        CHECK(IsWindowVisible(window) == FALSE);

        CHECK(controller->set_open(true));
        CHECK(wait_until(1500, [&]() { return controller->diagnostics().open; }));
        CHECK(wait_until(1500, [&]() { return GetForegroundWindow() == window; }));
        PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(wait_until(1200, [&]() { return !controller->diagnostics().open; }));
        CHECK(GetCapture() == nullptr);
        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        pump_messages(80);
        CHECK(own_settings_window() == nullptr);
    }
}

// 界面语言不能改写字幕预览的语言模式；字幕与界面语言相互独立。
void test_ui_language_does_not_change_caption_preview() {
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = test_config(L"language-independent");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::bilingual));
    CHECK(controller->set_bilingual_order(BilingualOrder::translation_first));
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.ui_language == UiLanguage::english &&
               state.state.bottom_caption_mode == CaptionMode::bilingual &&
               state.preview_chinese_visible && state.preview_english_visible &&
               state.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。" &&
               state.preview_second_text ==
                   L"The coast road is clear. Meet me by the old diner.";
    }));
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_chinese_visible && state.preview_english_visible &&
               state.preview_first_text ==
                   L"The coast road is clear. Meet me by the old diner." &&
               state.preview_second_text == L"海岸公路畅通，在旧餐馆旁会合。";
    }));
    CHECK(controller->select_page(SettingsPage::appearance));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.ui_language == UiLanguage::english &&
               state.preview_chinese_visible && state.preview_english_visible;
    }));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::original));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_english_visible && !state.preview_chinese_visible &&
               state.preview_first_text ==
                   L"The coast road is clear. Meet me by the old diner.";
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 全部恢复默认必须把预览通道也切回歌词并重绘，即使设置值已经是默认。
void test_reset_all_refreshes_preview_channel() {
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = test_config(L"reset-all-preview");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::original));
    CHECK(controller->set_bottom_caption_mode(CaptionMode::translation));
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.bottom_caption_mode == CaptionMode::translation &&
               state.preview_chinese_visible && !state.preview_english_visible &&
               state.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。" &&
               state.preview_second_text.empty();
    }));
    CHECK(controller->reset_all());
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.state.bottom_caption_mode == CaptionMode::translation &&
               state.preview_chinese_visible && state.preview_english_visible &&
               state.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。" &&
               state.preview_second_text ==
                   L"The coast road is clear. Meet me by the old diner.";
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 普通析构必须释放控制器、UI 资源与端口捕获；启动失败也不能留下持久引用。
void test_controller_destruction_releases_owned_resources() {
    auto token = std::make_shared<int>(42);
    std::weak_ptr<int> watch = token;
    SettingsOptions options;
    options.config_path = test_config(L"lifecycle");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [token](const SettingsState&, leonidaradio::hud::HudScene&) {
            return *token > 0;
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    // 释放测试自身对 options 端口的引用，只保留控制器内部副本，才能证明析构释放它。
    options.hud_port.apply = nullptr;
    if (controller) {
        CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
        token.reset();
        CHECK(!watch.expired());
        // 不显式 request_stop/wait：析构本身必须完成线程退出和所有权释放。
        controller.reset();
        CHECK(watch.expired());
        pump_messages(80);
        CHECK(own_settings_window() == nullptr);
    } else {
        token.reset();
    }

    auto failed_token = std::make_shared<int>(7);
    std::weak_ptr<int> failed_watch = failed_token;
    SettingsOptions failed_options;
    failed_options.config_path = test_config(L"lifecycle-failed");
    failed_options.font_path = font_path().parent_path() / L"missing-maple.ttf";
    failed_options.register_hotkey = false;
    failed_options.hud_port.apply =
        [failed_token](const SettingsState&, leonidaradio::hud::HudScene&) {
            return *failed_token > 0;
        };
    std::unique_ptr<SettingsController> failed;
    CHECK(!SettingsController::start(failed_options, failed));
    failed_options.hud_port.apply = nullptr;
    failed_token.reset();
    CHECK(failed == nullptr);
    CHECK(failed_watch.expired());
}

// 透明叠层不能继续使用整窗常量 alpha，否则透明区会实显黑底。
void test_settings_window_does_not_use_constant_alpha_layer() {
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = test_config(L"transparent-layer");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    if (window != nullptr) {
        const LONG_PTR extended_style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        CHECK((extended_style & WS_EX_LAYERED) != 0);
        COLORREF key = 0;
        BYTE alpha = 0;
        DWORD flags = 0;
        const BOOL constant_attributes =
            GetLayeredWindowAttributes(window, &key, &alpha, &flags);
        CHECK(!(constant_attributes != FALSE && (flags & LWA_ALPHA) != 0));
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 预览卡片沿用基准：内嵌预览样式、完整标题行与圆点，字体为 21/10px。
void test_preview_card_geometry_matches_original_baseline() {
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = test_config(L"preview-baseline");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        const auto state = controller->diagnostics();
        return state.preview_rect.right > state.preview_rect.left &&
               state.preview_dot_rect.right > state.preview_dot_rect.left;
    }));
    SettingsDiagnostics state = controller->diagnostics();
    CHECK(state.preview_meta_visible);
    CHECK(std::abs(state.preview_chinese_font_size - 21.0) < 0.01);
    CHECK(std::abs(state.preview_english_font_size - 10.0) < 0.01);
    CHECK(std::abs(state.preview_meta_font_size - 9.0) < 0.01);
    const LONG preview_width = state.preview_rect.right - state.preview_rect.left;
    const LONG preview_height = state.preview_rect.bottom - state.preview_rect.top;
    CHECK(preview_width >= 544 && preview_width <= 550);
    CHECK(preview_height >= 111 && preview_height <= 115);
    CHECK(state.preview_dot_rect.right - state.preview_dot_rect.left == 4);
    CHECK(state.preview_dot_rect.bottom - state.preview_dot_rect.top == 4);
    CHECK(state.preview_dot_rect.left >= state.preview_rect.left + 12);
    CHECK(state.preview_dot_rect.left <= state.preview_rect.left + 22);
    // 旧外观页顺序：间距卡 -> 预览卡 -> 界面语言/分辨率卡。
    CHECK(state.spacing_track_rect.bottom < state.preview_rect.top);
    CHECK(state.preview_rect.bottom < state.ui_selector_rect.top);
    CHECK(state.preview_chinese_visible && state.preview_english_visible);
    CHECK(state.preview_chinese_width > 0.0 && state.preview_english_width > 0.0);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}


// 公共边界回归：HUD 端口拒绝或抛异常后，同一设置值必须能再次送达并可重试。
void test_hud_port_rejection_and_exception_allow_same_value_retry() {
    const std::filesystem::path config = test_config(L"port-retry");
    FakeExistingHudSession session;
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));

    // 第一次拒绝：同值再次提交必须重新送达端口，接受后成为新的已应用状态。
    session.accept = false;
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1200, [&]() {
        return controller->diagnostics().state.han_spacing_percent == -25;
    }));
    CHECK(controller->diagnostics().hud_update_count == 0);
    {
        std::lock_guard lock(session.mutex);
        CHECK(session.states.size() == 1);
        CHECK(session.states.back().han_spacing_percent == -25);
    }
    session.accept = true;
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.hud_update_count == 1 && state.hud_scene.spacing_percent == -25;
    }));
    {
        std::lock_guard lock(session.mutex);
        CHECK(session.states.size() == 2);
        CHECK(session.states.back().han_spacing_percent == -25);
        CHECK(session.scenes.back().spacing_percent == -25);
    }
    CHECK(controller->diagnostics().last_error.empty());

    // 端口抛异常：同样不能消耗状态，恢复同值提交应送达并清掉错误。
    SettingsOptions throwing_options = options;
    const std::filesystem::path throw_config = test_config(L"port-throw");
    throwing_options.config_path = throw_config;
    FakeExistingHudSession throwing_session;
    std::atomic<int> calls{0};
    std::atomic<bool> should_throw{true};
    throwing_options.hud_port.apply =
        [&](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            ++calls;
            if (should_throw.load()) {
                throw std::runtime_error("existing HUD session unavailable");
            }
            return throwing_session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> throwing;
    CHECK(SettingsController::start(throwing_options, throwing));
    if (throwing) {
        CHECK(wait_until(2500, [&]() { return throwing->diagnostics().running; }));
        CHECK(throwing->set_han_spacing(-30));
        CHECK(wait_until(1200, [&]() {
            return throwing->diagnostics().state.han_spacing_percent == -30;
        }));
        CHECK(calls.load() == 1);
        CHECK(throwing->diagnostics().hud_update_count == 0);
        CHECK(!throwing->diagnostics().last_error.empty());
        should_throw.store(false);
        CHECK(throwing->set_han_spacing(-30));
        CHECK(wait_until(1500, [&]() {
            const auto state = throwing->diagnostics();
            return state.hud_update_count == 1 && state.hud_scene.spacing_percent == -30 &&
                   state.last_error.empty();
        }));
        CHECK(calls.load() == 2);
        throwing->request_stop();
        CHECK(throwing->wait_until_exited(3000));
        pump_messages(80);
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(80);
}

// 公共边界回归：外部线程并发修改不同字段时，不得互相覆盖或丢失保存。
void test_concurrent_controller_updates_preserve_each_field() {
    const std::filesystem::path config = test_config(L"concurrent");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.allow_warp_fallback = true;
    CHECK(save_settings_file(config, default_settings()) == SaveStatus::saved);
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    constexpr int kRounds = 80;
    std::atomic<bool> start_clock{false};
    std::atomic<int> ready_threads{0};
    std::atomic<int> rejected_calls{0};
    const auto worker = [&](auto&& mutate) {
        ++ready_threads;
        while (!start_clock.load(std::memory_order_acquire)) {}
        for (int index = 0; index < kRounds; ++index) {
            if (!mutate(index)) {
                ++rejected_calls;
            }
        }
    };
    std::thread spacing(worker, [&](int index) {
        return controller->set_han_spacing(-50 + (index % 51));
    });
    std::thread language(worker, [&](int index) {
        return controller->set_ui_language(
            index % 2 == 0 ? UiLanguage::english : UiLanguage::traditional_chinese);
    });
    std::thread caption(worker, [&](int index) {
        return controller->set_lyrics_mode(
            index % 2 == 0 ? CaptionMode::original : CaptionMode::translation);
    });
    while (ready_threads.load() < 3) {
        Sleep(1);
    }
    start_clock.store(true, std::memory_order_release);
    spacing.join();
    language.join();
    caption.join();
    CHECK(rejected_calls.load() == 0);
    const SettingsState state = controller->state();
    // 三个线程各写自己的字段，最终每个字段都必须是该线程最后一次写入的值。
    CHECK(state.han_spacing_percent == -50 + ((kRounds - 1) % 51));
    CHECK(state.ui_language == ((kRounds - 1) % 2 == 0 ? UiLanguage::english : UiLanguage::traditional_chinese));
    CHECK(state.lyrics_mode == ((kRounds - 1) % 2 == 0 ? CaptionMode::original : CaptionMode::translation));
    CHECK(state.bottom_caption_mode == CaptionMode::translation);
    CHECK(state.bilingual_order == BilingualOrder::translation_first);
    // 磁盘最终内容必须与内存一致，否则重启会读回被覆盖的旧字段。
    SettingsState persisted;
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(same_state_values(persisted, state));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(80);
}

// 启动等待超时后，晚到创建的设置窗口与 UI 线程必须被取消并清理。
void test_startup_timeout_cancels_late_settings_window() {
    PausedThreadFixture paused_thread;
    CHECK(paused_thread.install());
    if (!paused_thread.install()) {
        return;
    }
    SettingsOptions options;
    options.config_path = test_config(L"startup-timeout");
    options.font_path = font_path();
    options.register_hotkey = false;
    // 外部端口模式也必须由设置 UI 线程自身持模块引用直到线程真实退出。
    options.hold_module_reference = true;
    // 用外部 HUD 端口排除自有 HUD 的工作线程，确保夹具挂起的是设置 UI 线程。
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene& scene) {
            scene.visible = false;
            return true;
        };
    std::unique_ptr<SettingsController> controller;
    const bool started = SettingsController::start(options, controller);
    CHECK(!started);
    CHECK(controller == nullptr);
    CHECK(paused_thread.thread() != nullptr);
    CHECK(paused_thread.thread_id() != 0);
    CHECK(paused_thread.thread_id() != GetCurrentThreadId());
    CHECK(paused_thread.uninstall());
    const DWORD previous_suspend_count = paused_thread.resume();
    CHECK(previous_suspend_count != static_cast<DWORD>(-1));
    // 窗口发布与取消息都发生在恢复后的晚到 UI 线程；必须等它真正退出，
    // 不能只看恢复瞬间尚不存在的窗口而假通过。
    CHECK(paused_thread.wait_exited(3000) == WAIT_OBJECT_0);
    HWND leftover = own_settings_window();
    CHECK(leftover == nullptr);
    if (leftover != nullptr) {
        // 只用于让旧实现失败后退出消息循环，避免夹具本身遗留进程。
        PostMessageW(leftover, 0x8000u + 0x512u, 0, 0);
        CHECK(paused_thread.wait_exited(3000) == WAIT_OBJECT_0);
    }
    pump_messages(60);
    CHECK(own_settings_window() == nullptr);
}

// 启动末段控制器分配失败不能遗留已发布的窗口、线程或自有 HUD。
void test_controller_allocation_failure_releases_started_host() {
    std::atomic<int> hud_exit_observations{0};
    SettingsOptions options;
    options.config_path = test_config(L"allocation-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.allow_warp_fallback = true;
    options.exit_observer = [](void* context) noexcept {
        static_cast<std::atomic<int>*>(context)->fetch_add(
            1, std::memory_order_acq_rel);
    };
    options.exit_observer_context = &hud_exit_observations;
    std::unique_ptr<SettingsController> controller;
    g_injected_controller_allocations.store(0, std::memory_order_release);
    g_controller_allocation_thread.store(
        GetCurrentThreadId(), std::memory_order_release);
    g_inject_controller_allocation_failure.store(true, std::memory_order_release);
    const bool started = SettingsController::start(options, controller);
    g_inject_controller_allocation_failure.store(false, std::memory_order_release);
    CHECK(!started);
    CHECK(controller == nullptr);
    // 先证明夹具确实在窗口发布后拦到一次真实控制器分配，再看清理结果。
    CHECK(g_injected_controller_allocations.load(std::memory_order_acquire) == 1);
    const bool host_closed_before_return =
        own_settings_window() == nullptr;
    const bool hud_stopped_before_return =
        hud_exit_observations.load(std::memory_order_acquire) == 1;
    CHECK(host_closed_before_return);
    CHECK(hud_stopped_before_return);
    if (HWND leftover = own_settings_window();
        leftover != nullptr) {
        // 只清理旧实现遗留窗口，使其持有对象随 UI 线程退出后析构。
        PostMessageW(leftover, 0x8000u + 0x512u, 0, 0);
        (void)wait_until(1500, [&]() {
            return hud_exit_observations.load(std::memory_order_acquire) == 1;
        });
    }
    pump_messages(60);
    if (host_closed_before_return) {
        CHECK(own_settings_window() == nullptr);
    }
}

// 端口拒绝或异常后保存的值不能在重启时冒充已应用；同值提交必须再次送达端口。
void test_port_rejection_and_exception_survive_restart() {
    const std::filesystem::path rejected_config = test_config(L"port-restart-rejected");
    FakeExistingHudSession rejecting;
    rejecting.accept = false;
    SettingsOptions options;
    options.config_path = rejected_config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&rejecting](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return rejecting.apply(state, scene);
        };
    std::unique_ptr<SettingsController> first;
    CHECK(SettingsController::start(options, first));
    if (first) {
        CHECK(wait_until(2500, [&]() { return first->diagnostics().running; }));
        CHECK(first->set_han_spacing(-25));
        CHECK(wait_until(1200, [&]() {
            const auto state = first->diagnostics();
            return state.state.han_spacing_percent == -25 &&
                   state.last_save_status == "saved" &&
                   state.hud_apply_status == HudApplyStatus::rejected &&
                   state.hud_update_count == 0 && !state.last_error.empty();
        }));
        first->request_stop();
        CHECK(first->wait_until_exited(3000));
        pump_messages(60);
    }
    SettingsState persisted;
    CHECK(load_settings_file(rejected_config, persisted) == LoadStatus::loaded);
    CHECK(persisted.han_spacing_percent == -25);

    FakeExistingHudSession accepting;
    SettingsOptions restart_options = options;
    restart_options.hud_port.apply =
        [&accepting](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return accepting.apply(state, scene);
        };
    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(restart_options, restarted));
    if (restarted) {
        CHECK(wait_until(2500, [&]() { return restarted->diagnostics().running; }));
        CHECK(restarted->diagnostics().state.han_spacing_percent == -25);
        CHECK(restarted->diagnostics().load_status == LoadStatus::loaded);
        {
            std::lock_guard lock(accepting.mutex);
            CHECK(accepting.states.empty());
        }
        CHECK(restarted->set_han_spacing(-25));
        CHECK(wait_until(1500, [&]() {
            const auto state = restarted->diagnostics();
            return state.hud_update_count == 1 && state.hud_scene.spacing_percent == -25 &&
                   state.hud_apply_status == HudApplyStatus::applied &&
                   state.last_error.empty();
        }));
        {
            std::lock_guard lock(accepting.mutex);
            CHECK(accepting.states.size() == 1);
            CHECK(accepting.scenes.size() == 1);
            if (!accepting.states.empty()) {
                CHECK(accepting.states.back().han_spacing_percent == -25);
            }
            if (!accepting.scenes.empty()) {
                CHECK(accepting.scenes.back().spacing_percent == -25);
            }
        }
        restarted->request_stop();
        CHECK(restarted->wait_until_exited(3000));
        pump_messages(60);
    }

    const std::filesystem::path throw_config = test_config(L"port-restart-throw");
    std::atomic<int> throwing_calls{0};
    SettingsOptions throwing_options;
    throwing_options.config_path = throw_config;
    throwing_options.font_path = font_path();
    throwing_options.register_hotkey = false;
    throwing_options.hud_port.apply =
        [&throwing_calls](const SettingsState&, leonidaradio::hud::HudScene&) -> bool {
            ++throwing_calls;
            throw std::runtime_error("existing HUD session unavailable");
        };
    std::unique_ptr<SettingsController> throwing;
    CHECK(SettingsController::start(throwing_options, throwing));
    if (throwing) {
        CHECK(wait_until(2500, [&]() { return throwing->diagnostics().running; }));
        CHECK(throwing->set_han_spacing(-30));
        CHECK(wait_until(1200, [&]() {
            const auto state = throwing->diagnostics();
            return state.state.han_spacing_percent == -30 &&
                   state.last_save_status == "saved" &&
                   state.hud_apply_status == HudApplyStatus::rejected &&
                   state.hud_update_count == 0 && !state.last_error.empty();
        }));
        CHECK(throwing_calls.load() == 1);
        throwing->request_stop();
        CHECK(throwing->wait_until_exited(3000));
        pump_messages(60);
        throwing.reset();
    }
    CHECK(load_settings_file(throw_config, persisted) == LoadStatus::loaded);
    CHECK(persisted.han_spacing_percent == -30);

    FakeExistingHudSession retry_session;
    SettingsOptions retry_options = throwing_options;
    retry_options.hud_port.apply =
        [&retry_session](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            return retry_session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> retried;
    CHECK(SettingsController::start(retry_options, retried));
    if (retried) {
        CHECK(wait_until(2500, [&]() { return retried->diagnostics().running; }));
        CHECK(retried->diagnostics().state.han_spacing_percent == -30);
        CHECK(retried->set_han_spacing(-30));
        CHECK(wait_until(1500, [&]() {
            const auto state = retried->diagnostics();
            return state.hud_update_count == 1 && state.hud_scene.spacing_percent == -30 &&
                   state.hud_apply_status == HudApplyStatus::applied &&
                   state.last_error.empty();
        }));
        {
            std::lock_guard lock(retry_session.mutex);
            CHECK(retry_session.states.size() == 1);
            if (!retry_session.states.empty()) {
                CHECK(retry_session.states.back().han_spacing_percent == -30);
            }
        }
        retried->request_stop();
        CHECK(retried->wait_until_exited(3000));
        pump_messages(60);
    }
}

// request_stop/wait 必须与并发改值、端口回调及自有 HUD 释放串行，停止后不再接受改值。
void test_stop_serializes_with_mutations_and_owned_hud_release() {
    const std::filesystem::path port_config = test_config(L"stop-port-race");
    FakeExistingHudSession session;
    std::atomic<bool> callback_entered{false};
    std::atomic<bool> callback_release{false};
    SettingsOptions options;
    options.config_path = port_config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [&](const SettingsState& state, leonidaradio::hud::HudScene& scene) {
            callback_entered.store(true);
            while (!callback_release.load()) {
                Sleep(1);
            }
            return session.apply(state, scene);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (controller) {
        CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
        bool in_flight_result = false;
        std::thread mutate([&]() {
            in_flight_result = controller->set_han_spacing(-25);
        });
        CHECK(wait_until(1500, [&]() { return callback_entered.load(); }));
        std::atomic<bool> stop_requested{false};
        std::thread stop([&]() {
            controller->request_stop();
            stop_requested.store(true);
        });
        Sleep(50);
        CHECK(!stop_requested.load());
        callback_release.store(true);
        mutate.join();
        stop.join();
        CHECK(in_flight_result);
        CHECK(stop_requested.load());
        CHECK(controller->wait_until_exited(5000));
        pump_messages(60);
        const SettingsDiagnostics before = controller->diagnostics();
        CHECK(before.state.han_spacing_percent == -25);
        CHECK(before.hud_apply_status == HudApplyStatus::applied);
        CHECK(!controller->set_han_spacing(-30));
        CHECK(!controller->set_ui_language(UiLanguage::english));
        CHECK(!controller->reset_all());
        const SettingsDiagnostics after = controller->diagnostics();
        CHECK(same_state_values(after.state, before.state));
        {
            std::lock_guard lock(session.mutex);
            CHECK(session.states.size() == 1);
        }
        controller.reset();
        pump_messages(60);
    }

    const std::filesystem::path own_config = test_config(L"stop-owned-hud");
    SettingsOptions own_options;
    own_options.config_path = own_config;
    own_options.font_path = font_path();
    own_options.register_hotkey = false;
    own_options.allow_warp_fallback = true;
    std::unique_ptr<SettingsController> owned;
    CHECK(SettingsController::start(own_options, owned));
    if (owned) {
        CHECK(wait_until(2500, [&]() { return owned->diagnostics().running; }));
        std::atomic<bool> go{false};
        std::atomic<bool> stop_returned{false};
        std::atomic<bool> stop_finished{false};
        std::atomic<std::uint64_t> attempts{0};
        std::atomic<std::uint64_t> accepted_after_stop{0};
        const auto worker = [&](auto&& mutate) {
            while (!go.load(std::memory_order_acquire)) {}
            while (!stop_finished.load(std::memory_order_acquire)) {
                attempts.fetch_add(1, std::memory_order_relaxed);
                if (mutate()) {
                    if (stop_returned.load(std::memory_order_acquire)) {
                        accepted_after_stop.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                Sleep(1);
            }
        };
        std::thread spacing(worker, [&]() {
            return owned->set_han_spacing(-25);
        });
        std::thread language(worker, [&]() {
            return owned->set_ui_language(UiLanguage::english);
        });
        std::thread caption(worker, [&]() {
            return owned->set_lyrics_mode(CaptionMode::original);
        });
        go.store(true, std::memory_order_release);
        CHECK(wait_until(2000, [&]() { return attempts.load() >= 6; }));
        owned->request_stop();
        CHECK(owned->wait_until_exited(5000));
        stop_returned.store(true, std::memory_order_release);
        Sleep(60);
        stop_finished.store(true, std::memory_order_release);
        spacing.join();
        language.join();
        caption.join();
        CHECK(accepted_after_stop.load() == 0);
        const SettingsState final_state = owned->state();
        SettingsState persisted;
        CHECK(load_settings_file(own_config, persisted) == LoadStatus::loaded);
        CHECK(same_state_values(persisted, final_state));
        CHECK(!owned->diagnostics().hud.running);
        owned.reset();
        pump_messages(80);
    }
}

}  // namespace

void test_caption_policy_defaults_persistence_and_runtime_updates() {
    const std::filesystem::path path = test_config(L"caption-policy");
    SettingsState defaults;
    CHECK(load_settings_file(path, defaults) == LoadStatus::defaults);
    CHECK(defaults.lyrics_mode == CaptionMode::bilingual);
    CHECK(!defaults.lyrics_mode_explicit);
    CHECK(defaults.bottom_caption_mode == CaptionMode::translation);
    CHECK(defaults.police_caption_mode == CaptionMode::translation);
    CHECK(defaults.missing_translation_policy ==
        MissingTranslationPolicy::fallback_original);

    const std::string legacy =
        "{\"schema_version\":1,\"lyrics_mode\":\"original\","
        "\"bottom_caption_mode\":\"translation\","
        "\"bilingual_order\":\"translation_first\"}\n";
    write_utf8(path, legacy);
    SettingsState legacy_state;
    CHECK(load_settings_file(path, legacy_state) == LoadStatus::loaded);
    CHECK(legacy_state.lyrics_mode == CaptionMode::original);
    CHECK(legacy_state.lyrics_mode_explicit);
    CHECK(legacy_state.missing_translation_policy ==
        MissingTranslationPolicy::fallback_original);
    CHECK(legacy_state.police_caption_mode == CaptionMode::translation);

    SettingsOptions options;
    options.config_path = path;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene& scene) {
            scene.visible = false;
            return true;
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->set_missing_translation_policy(
        MissingTranslationPolicy::hide));
    CHECK(controller->set_police_caption_mode(CaptionMode::original));
    const SettingsState updated = controller->state();
    CHECK(updated.missing_translation_policy == MissingTranslationPolicy::hide);
    CHECK(updated.police_caption_mode == CaptionMode::original);
    CHECK(updated.lyrics_mode == CaptionMode::original);
    SettingsState reloaded;
    CHECK(load_settings_file(path, reloaded) == LoadStatus::loaded);
    CHECK(same_state_values(reloaded, updated));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    // 旧配置的显式语义与键序无关：显式标志在场时以标志为准。
    const std::filesystem::path order_path = test_config(L"caption-policy-key-order");
    const std::string explicit_false_first =
        "{\"schema_version\":1,\"lyrics_mode_explicit\":false,\"lyrics_mode\":\"bilingual\"}\n";
    write_utf8(order_path, explicit_false_first);
    SettingsState explicit_false_first_state;
    CHECK(load_settings_file(order_path, explicit_false_first_state) == LoadStatus::loaded);
    CHECK(explicit_false_first_state.lyrics_mode == CaptionMode::bilingual);
    CHECK(!explicit_false_first_state.lyrics_mode_explicit);

    const std::string explicit_false_last =
        "{\"schema_version\":1,\"lyrics_mode\":\"bilingual\",\"lyrics_mode_explicit\":false}\n";
    write_utf8(order_path, explicit_false_last);
    SettingsState explicit_false_last_state;
    CHECK(load_settings_file(order_path, explicit_false_last_state) == LoadStatus::loaded);
    CHECK(explicit_false_last_state.lyrics_mode == CaptionMode::bilingual);
    CHECK(!explicit_false_last_state.lyrics_mode_explicit);

    const std::string explicit_true_first =
        "{\"schema_version\":1,\"lyrics_mode_explicit\":true,\"lyrics_mode\":\"original\"}\n";
    write_utf8(order_path, explicit_true_first);
    SettingsState explicit_true_first_state;
    CHECK(load_settings_file(order_path, explicit_true_first_state) == LoadStatus::loaded);
    CHECK(explicit_true_first_state.lyrics_mode == CaptionMode::original);
    CHECK(explicit_true_first_state.lyrics_mode_explicit);

    // 旧配置只有歌词模式时沿用既有显式兼容。
    const std::string legacy_mode_only =
        "{\"schema_version\":1,\"lyrics_mode\":\"bilingual\"}\n";
    write_utf8(order_path, legacy_mode_only);
    SettingsState legacy_mode_only_state;
    CHECK(load_settings_file(order_path, legacy_mode_only_state) == LoadStatus::loaded);
    CHECK(legacy_mode_only_state.lyrics_mode == CaptionMode::bilingual);
    CHECK(legacy_mode_only_state.lyrics_mode_explicit);

    // 仅改变显式歌词标志也必须通知 HUD：默认双语未显式时显式选择同一模式。
    const std::filesystem::path explicit_path = test_config(L"caption-policy-explicit");
    std::uint64_t apply_calls = 0;
    SettingsOptions explicit_options;
    explicit_options.config_path = explicit_path;
    explicit_options.font_path = font_path();
    explicit_options.register_hotkey = false;
    explicit_options.hud_port.apply =
        [&apply_calls](const SettingsState&, leonidaradio::hud::HudScene&) {
            ++apply_calls;
            return true;
        };
    std::unique_ptr<SettingsController> explicit_controller;
    CHECK(SettingsController::start(explicit_options, explicit_controller));
    if (explicit_controller) {
        // 先用一次与歌词无关的改动建立已应用状态，显式标志才是唯一变量。
        CHECK(explicit_controller->set_han_spacing(-35));
        CHECK(wait_until(1200, [&]() {
            return explicit_controller->diagnostics().hud_update_count == 1;
        }));
        const auto before = explicit_controller->diagnostics();
        CHECK(before.state.lyrics_mode == CaptionMode::bilingual);
        CHECK(!before.state.lyrics_mode_explicit);
        const std::uint64_t updates_before = before.hud_update_count;
        const std::uint64_t revision_before = before.state_revision;
        CHECK(explicit_controller->set_lyrics_mode(CaptionMode::bilingual));
        CHECK(wait_until(1200, [&]() {
            return explicit_controller->diagnostics().hud_update_count > updates_before;
        }));
        const auto after = explicit_controller->diagnostics();
        CHECK(after.state.lyrics_mode_explicit);
        CHECK(after.hud_update_count == updates_before + 1);
        CHECK(after.state_revision > revision_before);
        CHECK(apply_calls == 2);
        CHECK(after.state.han_spacing_percent == -35);
        explicit_controller->request_stop();
        CHECK(explicit_controller->wait_until_exited(3000));
        pump_messages(60);
    }
}

void test_channel_language_inheritance_persistence_and_restart() {
    const std::filesystem::path path = test_config(L"channel-languages");
    SettingsState defaults;
    CHECK(load_settings_file(path, defaults) == LoadStatus::defaults);
    CHECK(!defaults.subtitle_language_manual);
    CHECK(defaults.subtitle_language.empty());
    for (const auto channel : leonidaradio::settings::kCaptionChannels) {
        CHECK(defaults.channel_languages[
            static_cast<std::size_t>(channel)].empty());
    }

    const std::string legacy =
        "{\"schema_version\":1,\"ui_language\":\"en\","
        "\"ui_language_mode\":\"manual\","
        "\"lyrics_mode\":\"original\"}\n";
    write_utf8(path, legacy);
    SettingsState legacy_state;
    CHECK(load_settings_file(path, legacy_state) == LoadStatus::loaded);
    CHECK(legacy_state.ui_language == UiLanguage::english);
    CHECK(!legacy_state.subtitle_language_manual);
    CHECK(legacy_state.subtitle_language.empty());
    for (const auto channel : leonidaradio::settings::kCaptionChannels) {
        CHECK(legacy_state.channel_languages[
            static_cast<std::size_t>(channel)].empty());
    }

    SettingsOptions options;
    options.config_path = path;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [] { return std::vector<std::wstring>{L"zh-CN"}; };
    // 资源快照：en 已装可选，zh-Hans 失联不可选，ru 根本没装。
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = []() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.packs.push_back(ResourcePackSnapshot{.locale = "en"});
        snapshot.packs.push_back(
            ResourcePackSnapshot{.locale = "zh-Hans", .selectable = false});
        snapshot.preferred_locale = "en";
        return snapshot;
    };
    options.resource_port.observe = [](std::function<void()> wake) {
        struct State {
            std::function<void()> wake;
        };
        return leonidaradio::settings::ResourceObserverLease(
            std::make_shared<State>(State{std::move(wake)}));
    };
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene& scene) {
            scene.visible = false;
            return true;
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(wait_until(2500, [&]() {
        return controller->resource_snapshot().availability ==
            ResourceServiceAvailability::ready;
    }));
    CHECK(controller->set_ui_language(UiLanguage::english));

    // 交互只允许已装可选语言：失联的 zh-Hans 与未装的 ru 一律拒绝，
    // 拒绝后状态与磁盘都不变。
    const std::string before_reject = read_utf8(path);
    CHECK(!controller->set_global_subtitle_language("zh-Hans"));
    CHECK(!controller->set_channel_language(CaptionChannel::lyrics, "ru"));
    const SettingsState rejected = controller->state();
    CHECK(!rejected.subtitle_language_manual);
    CHECK(rejected.subtitle_language.empty());
    for (const auto channel : leonidaradio::settings::kCaptionChannels) {
        CHECK(rejected.channel_languages[
            static_cast<std::size_t>(channel)].empty());
    }
    CHECK(read_utf8(path) == before_reject);

    // 已装可选的 en 可以选择。
    CHECK(controller->set_global_subtitle_language("en"));
    CHECK(controller->set_channel_language(CaptionChannel::lyrics, "en"));
    SettingsState updated = controller->state();
    CHECK(updated.ui_language == UiLanguage::english);
    CHECK(updated.subtitle_language_manual);
    CHECK(updated.subtitle_language == "en");
    CHECK(updated.channel_languages[static_cast<std::size_t>(CaptionChannel::lyrics)] ==
          "en");
    for (const auto channel : leonidaradio::settings::kCaptionChannels) {
        if (channel != CaptionChannel::lyrics) {
            CHECK(updated.channel_languages[
                static_cast<std::size_t>(channel)].empty());
        }
    }
    // 恢复本页按页面隔离：字幕页恢复只重置本页显示字段，
    // 不得清空语言页的全局与四路语言（状态与磁盘都不变）。
    // 手设歌词显示模式会置 explicit；恢复本页必须连同该标志回到默认，
    // 否则英语歌词仍按双语显示，而不是默认原文。
    CHECK(controller->set_lyrics_mode(CaptionMode::bilingual));
    CHECK(controller->state().lyrics_mode_explicit);
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(controller->reset_page(SettingsPage::captions));
    const SettingsState after_captions_reset = controller->state();
    CHECK(after_captions_reset.lyrics_mode == CaptionMode::bilingual);
    CHECK(!after_captions_reset.lyrics_mode_explicit);
    CHECK(after_captions_reset.bilingual_order ==
          BilingualOrder::translation_first);
    CHECK(after_captions_reset.bottom_caption_mode == CaptionMode::translation);
    CHECK(after_captions_reset.police_caption_mode == CaptionMode::translation);
    CHECK(after_captions_reset.missing_translation_policy ==
          MissingTranslationPolicy::fallback_original);
    CHECK(after_captions_reset.subtitle_language_manual);
    CHECK(after_captions_reset.subtitle_language == "en");
    CHECK(after_captions_reset.channel_languages[
              static_cast<std::size_t>(CaptionChannel::lyrics)] == "en");
    const std::string saved_after_reset = read_utf8(path);
    CHECK(saved_after_reset.find("\"lyrics_mode_explicit\": false") !=
          std::string::npos);
    CHECK(saved_after_reset.find("\"subtitle_language\": \"en\"") !=
          std::string::npos);
    CHECK(saved_after_reset.find("\"lyrics\": \"en\"") != std::string::npos);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    const SettingsState restored = restarted->state();
    // 重启后应与字幕页恢复后的状态一致：语言偏好仍在，显示字段已复位。
    CHECK(same_state_values(restored, after_captions_reset));
    CHECK(!restored.lyrics_mode_explicit);
    CHECK(restored.ui_language == UiLanguage::english);
    CHECK(restored.subtitle_language_manual);
    CHECK(restored.subtitle_language == "en");
    CHECK(restored.channel_languages[static_cast<std::size_t>(CaptionChannel::lyrics)] ==
          "en");
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(60);

    // 合法但当前缺包的偏好：读取只做语法校验，必须原样保留。
    std::string saved = read_utf8(path);
    const std::string marker = "\"subtitle_language\": \"en\"";
    const std::size_t marker_at = saved.find(marker);
    CHECK(marker_at != std::string::npos);
    if (marker_at != std::string::npos) {
        saved.replace(marker_at, marker.size(), "\"subtitle_language\": \"ru\"");
        write_utf8(path, saved);
    }

    std::unique_ptr<SettingsController> missing_pack;
    CHECK(SettingsController::start(options, missing_pack));
    if (!missing_pack) {
        return;
    }
    const SettingsState kept = missing_pack->state();
    CHECK(kept.subtitle_language_manual);
    CHECK(kept.subtitle_language == "ru");
    CHECK(read_utf8(path).find("\"subtitle_language\": \"ru\"") !=
          std::string::npos);
    // 回到自动与清除覆盖始终允许，不受当前已装语言限制。
    CHECK(missing_pack->clear_channel_language(CaptionChannel::lyrics));
    CHECK(missing_pack->set_global_subtitle_language_auto());
    const SettingsState reverted = missing_pack->state();
    CHECK(!reverted.subtitle_language_manual);
    CHECK(reverted.subtitle_language.empty());
    CHECK(reverted.channel_languages[static_cast<std::size_t>(CaptionChannel::lyrics)]
              .empty());
    missing_pack->request_stop();
    CHECK(missing_pack->wait_until_exited(3000));
    pump_messages(60);
}

template <typename Predicate>
bool wait_for_caption_ui(
    SettingsController& controller,
    std::uint32_t timeout_ms,
    Predicate&& predicate) {
    return wait_until(timeout_ms, [&]() {
        if (controller.diagnostics().open && own_settings_window() != nullptr &&
            IsWindowVisible(own_settings_window()) != FALSE) {
            return predicate();
        }
        (void)controller.set_open(true);
        return false;
    });
}

void test_caption_policy_ui_controls_and_preview() {
    HostWindow host;
    CHECK(host.create(100, 70, 1280, 800));
    if (host.hwnd == nullptr) {
        return;
    }
    pump_messages(80);
    SettingsOptions options;
    options.config_path = test_config(L"caption-policy-ui");
    options.font_path = font_path();
    options.owner_window = host.hwnd;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(wait_until(2500, [&]() {
        const auto current = controller->diagnostics();
        if (!current.open || own_settings_window() == nullptr ||
            IsWindowVisible(own_settings_window()) == FALSE) {
            (void)controller->set_open(true);
            return false;
        }
        if (current.page == SettingsPage::captions) {
            return true;
        }
        const RECT nav = current.nav_rects[static_cast<std::size_t>(SettingsPage::captions)];
        click_client(own_settings_window(), {
            (nav.left + nav.right) / 2,
            (nav.top + nav.bottom) / 2,
        });
        return false;
    }));
    CHECK(wait_until(2500, [&]() {
        InvalidateRect(own_settings_window(), nullptr, FALSE);
        UpdateWindow(own_settings_window());
        return controller->diagnostics().visible_ui_text.find(L"缺译策略") !=
               std::wstring::npos &&
               controller->diagnostics().visible_ui_text.find(L"警频字幕") !=
               std::wstring::npos;
    }));
    SettingsDiagnostics initial = controller->diagnostics();
    CHECK(initial.visible_ui_text.find(L"回退原文") != std::wstring::npos);
    CHECK(initial.visible_ui_text.find(L"译文") != std::wstring::npos);
    CHECK(initial.preview_chinese_visible && initial.preview_english_visible);

    CHECK(initial.missing_selector_rect.right > initial.missing_selector_rect.left);
    CHECK(initial.police_selector_rect.right > initial.police_selector_rect.left);
    // 字幕页警频行必须留在选项卡内，且不被下方预览块覆盖。
    CHECK(initial.captions_card_rect.top <= initial.police_selector_rect.top);
    CHECK(initial.captions_card_rect.bottom >= initial.police_selector_rect.bottom);
    CHECK(initial.captions_preview_rect.top >= initial.police_selector_rect.bottom);
    // 预览块必须整块位于页脚两个重置按钮之上，两者都要留出净空。
    constexpr LONG kFooterClearance = 12;
    // 21px 中文行的下伸部约 0.22em，取 8px 作为文字下沿的保守余量。
    constexpr double kPreviewDescentAllowance = 8.0;
    auto preview_clears_footer = [](const SettingsDiagnostics& current) {
        return current.captions_preview_rect.bottom + kFooterClearance <=
                   current.reset_page_rect.top &&
               current.captions_preview_rect.bottom + kFooterClearance <=
                   current.reset_all_rect.top;
    };
    auto preview_text_clears_footer = [](const SettingsDiagnostics& current) {
        const double text_bottom =
            current.preview_second_baseline + kPreviewDescentAllowance;
        return current.preview_first_baseline > current.captions_preview_rect.top &&
               text_bottom <= static_cast<double>(current.captions_preview_rect.bottom) &&
               text_bottom + kFooterClearance <=
                   static_cast<double>(current.reset_page_rect.top) &&
               text_bottom + kFooterClearance <=
                   static_cast<double>(current.reset_all_rect.top);
    };
    CHECK(preview_clears_footer(initial));
    CHECK(wait_until(2000, [&]() {
        const auto current = controller->diagnostics();
        return current.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。" &&
               preview_text_clears_footer(current);
    }));
    // 换成另一种双语顺序后，重绘出来的预览文字同样要让开页脚。
    const double translation_first_baseline =
        controller->diagnostics().preview_first_baseline;
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_until(2000, [&]() {
        const auto current = controller->diagnostics();
        return current.state.bilingual_order == BilingualOrder::original_first &&
               current.preview_first_text ==
                   L"The coast road is clear. Meet me by the old diner." &&
               current.preview_first_baseline > 0.0 &&
               current.preview_first_baseline != translation_first_baseline &&
               preview_text_clears_footer(current);
    }));
    CHECK(preview_clears_footer(controller->diagnostics()));
    const HWND window = own_settings_window();
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD own_thread = GetWindowThreadProcessId(window, nullptr);
    const bool attached = foreground_thread != 0 && foreground_thread != own_thread &&
        AttachThreadInput(own_thread, foreground_thread, TRUE) != FALSE;
    SetForegroundWindow(window);
    SetFocus(window);
    if (attached) {
        AttachThreadInput(own_thread, foreground_thread, FALSE);
    }
    pump_messages(60);
    auto click_rect = [&](const RECT& rect) {
        click_client(window, {
            (rect.left + rect.right) / 2,
            (rect.top + rect.bottom) / 2,
        });
        pump_messages(120);
    };
    click_rect(initial.missing_selector_rect);
    initial = controller->diagnostics();
    CHECK(wait_until(1200, [&]() {
        const auto current = controller->diagnostics();
        return current.state.missing_translation_policy ==
                   MissingTranslationPolicy::hide &&
               current.visible_ui_text.find(L"隐藏") != std::wstring::npos;
    }));
    click_rect(initial.police_selector_rect);
    CHECK(wait_until(1200, [&]() {
        return controller->diagnostics().state.police_caption_mode ==
               CaptionMode::bilingual;
    }));
    click_rect(controller->diagnostics().police_selector_rect);
    CHECK(wait_until(1200, [&]() {
        return controller->diagnostics().state.police_caption_mode ==
               CaptionMode::original;
    }));
    click_rect(controller->diagnostics().police_selector_rect);
    CHECK(wait_until(1200, [&]() {
        return controller->diagnostics().state.police_caption_mode ==
               CaptionMode::translation;
    }));
    CHECK(controller->set_ui_language(UiLanguage::traditional_chinese));
    CHECK(wait_for_caption_ui(
        *controller, 2000, [&]() {
        const auto current = controller->diagnostics();
        return current.state.ui_language == UiLanguage::traditional_chinese &&
               current.visible_ui_text.find(L"缺譯策略") != std::wstring::npos &&
               current.visible_ui_text.find(L"警頻字幕") != std::wstring::npos;
    }));
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_for_caption_ui(
        *controller, 2000, [&]() {
        const auto current = controller->diagnostics();
        return current.state.ui_language == UiLanguage::english &&
               current.visible_ui_text.find(L"Missing translation") !=
                   std::wstring::npos &&
               current.visible_ui_text.find(L"Police captions") !=
                   std::wstring::npos;
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_plugin_update_manual_check_new_version() {
    const std::filesystem::path config = test_config(L"plugin-update-manual");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    options.fetch_plugin_release = [](const std::atomic<bool>&) {
        SettingsOptions::PluginUpdateResponse response;
        response.transport_ok = true;
        response.latest_tag = "v0.2.0";
        response.releases_url =
            L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.2.0";
        return response;
    };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const auto initial = controller->diagnostics();
    CHECK(!initial.state.startup_update_check);
    CHECK(initial.plugin_update.request_count == 0);
    CHECK(initial.plugin_update.state ==
          SettingsDiagnostics::PluginUpdateState::idle);
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        const auto state = controller->diagnostics().plugin_update;
        return state.request_count == 1 &&
               state.state == SettingsDiagnostics::PluginUpdateState::update_available;
    }));
    const auto result = controller->diagnostics().plugin_update;
    CHECK(result.latest_tag == "v0.2.0");
    CHECK(result.download_url ==
          L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.2.0");
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_plugin_update_states_and_startup_switch() {
    const std::filesystem::path config = test_config(L"plugin-update-states");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    std::function<SettingsOptions::PluginUpdateResponse(
        const std::atomic<bool>&)> fetch =
        [](const std::atomic<bool>&) -> SettingsOptions::PluginUpdateResponse {
            return {};
        };
    options.fetch_plugin_release =
        [&fetch](const std::atomic<bool>& stop_requested) {
            return fetch(stop_requested);
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(!controller->diagnostics().state.startup_update_check);
    CHECK(controller->diagnostics().plugin_update.request_count == 0);

    fetch = [](const std::atomic<bool>&)
        -> SettingsOptions::PluginUpdateResponse { return {}; };
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().plugin_update.request_count == 1 &&
               controller->diagnostics().plugin_update.state ==
                   SettingsDiagnostics::PluginUpdateState::offline;
    }));
    const auto offline_state = controller->diagnostics().plugin_update;
    CHECK(offline_state.latest_tag.empty());
    CHECK(offline_state.download_url.empty());

    fetch = [](const std::atomic<bool>&) {
        SettingsOptions::PluginUpdateResponse response;
        response.transport_ok = true;
        response.latest_tag = "v0.1.0";
        response.releases_url =
            L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.1.0";
        return response;
    };
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().plugin_update.request_count == 2 &&
               controller->diagnostics().plugin_update.state ==
                   SettingsDiagnostics::PluginUpdateState::up_to_date;
    }));

    fetch = [](const std::atomic<bool>&) {
        SettingsOptions::PluginUpdateResponse response;
        response.transport_ok = true;
        response.latest_tag = "latest";
        response.releases_url =
            L"https://github.com/qiufengwentian/LeonidaRadio/releases/latest";
        return response;
    };
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().plugin_update.request_count == 3 &&
               controller->diagnostics().plugin_update.state ==
                   SettingsDiagnostics::PluginUpdateState::invalid_response;
    }));
    const auto invalid_state = controller->diagnostics().plugin_update;
    CHECK(invalid_state.latest_tag.empty());
    CHECK(invalid_state.download_url.empty());

    CHECK(controller->set_startup_update_check(true));
    SettingsState persisted;
    CHECK(load_settings_file(config, persisted) == LoadStatus::loaded);
    CHECK(persisted.startup_update_check);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    fetch = [](const std::atomic<bool>&) {
        SettingsOptions::PluginUpdateResponse response;
        response.transport_ok = true;
        response.latest_tag = "v0.3.0";
        response.releases_url =
            L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.3.0";
        return response;
    };
    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (restarted) {
        CHECK(wait_until(2000, [&]() {
            return restarted->diagnostics().plugin_update.request_count == 1 &&
                   restarted->diagnostics().plugin_update.state ==
                       SettingsDiagnostics::PluginUpdateState::update_available;
        }));
        const auto boot = restarted->diagnostics().plugin_update;
        CHECK(boot.latest_tag == "v0.3.0");
        CHECK(boot.download_url ==
              L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.3.0");
        restarted->request_stop();
        CHECK(restarted->wait_until_exited(3000));
    }
    pump_messages(60);
}

void test_plugin_update_worker_stop_waits_for_slow_fetch() {
    const std::filesystem::path config =
        test_config(L"plugin-update-worker-lifecycle");
    std::atomic<bool> fetch_entered{false};
    std::atomic<bool> release_fetch{false};
    std::atomic<bool> fetch_returned{false};
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    options.fetch_plugin_release =
        [&](const std::atomic<bool>&) {
            fetch_entered.store(true, std::memory_order_release);
            while (!release_fetch.load(std::memory_order_acquire)) {
                Sleep(1);
            }
            fetch_returned.store(true, std::memory_order_release);
            return SettingsOptions::PluginUpdateResponse{};
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(1500, [&]() {
        return fetch_entered.load(std::memory_order_acquire);
    }));

    controller->request_stop();
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().running;
    }));
    CHECK(!controller->wait_until_exited(120));

    release_fetch.store(true, std::memory_order_release);
    CHECK(wait_until(3000, [&]() {
        return fetch_returned.load(std::memory_order_acquire);
    }));
    CHECK(controller->wait_until_exited(3000));
    controller.reset();
    pump_messages(60);
}

void test_plugin_update_worker_module_pin_survives_unload() {
    wchar_t executable_path[MAX_PATH]{};
    const DWORD executable_length =
        GetModuleFileNameW(nullptr, executable_path, MAX_PATH);
    CHECK(executable_length > 0 && executable_length < MAX_PATH);
    if (executable_length == 0 || executable_length >= MAX_PATH) {
        return;
    }
    const std::filesystem::path dll_path =
        std::filesystem::path(executable_path).parent_path() /
        L"leonidaradio_settings_plugin_pin_dll.dll";
    HANDLE release_fetch = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(release_fetch != nullptr);
    if (release_fetch == nullptr) {
        return;
    }
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    if (module == nullptr) {
        CloseHandle(release_fetch);
        return;
    }
    using StartSignature = bool(__stdcall*)(const wchar_t*, const wchar_t*, HANDLE);
    using StopSignature = bool(__stdcall*)();
    const auto start = reinterpret_cast<StartSignature>(
        GetProcAddress(module, "LeonidaSettingsPluginPinStart"));
    const auto stop = reinterpret_cast<StopSignature>(
        GetProcAddress(module, "LeonidaSettingsPluginPinStopForUnload"));
    CHECK(start != nullptr && stop != nullptr);
    if (start == nullptr || stop == nullptr) {
        FreeLibrary(module);
        CloseHandle(release_fetch);
        return;
    }

    const std::filesystem::path config =
        test_config(L"plugin-update-module-pin");
    const bool started = start(config.c_str(), font_path().c_str(), release_fetch);
    CHECK(started);
    if (started) {
        CHECK(stop());
        Sleep(100);
        FreeLibrary(module);
        module = nullptr;
        CHECK(GetModuleHandleW(dll_path.c_str()) != nullptr);
        SetEvent(release_fetch);
        CHECK(wait_until(4000, [&]() {
            return GetModuleHandleW(dll_path.c_str()) == nullptr;
        }));
    } else {
        SetEvent(release_fetch);
        FreeLibrary(module);
        module = nullptr;
    }
    CloseHandle(release_fetch);
    pump_messages(60);
}

void test_plugin_update_worker_duplicate_stop_and_restart() {
    std::atomic<int> fetch_calls{0};
    std::atomic<bool> fetch_entered{false};
    std::atomic<bool> release_fetch{false};
    std::atomic<bool> fetch_returned{false};
    SettingsOptions old_options;
    old_options.config_path = test_config(L"plugin-update-worker-old");
    old_options.font_path = font_path();
    old_options.register_hotkey = false;
    old_options.plugin_version = "0.1.0";
    old_options.fetch_plugin_release =
        [&](const std::atomic<bool>&) {
            fetch_calls.fetch_add(1, std::memory_order_acq_rel);
            fetch_entered.store(true, std::memory_order_release);
            while (!release_fetch.load(std::memory_order_acquire)) {
                Sleep(1);
            }
            fetch_returned.store(true, std::memory_order_release);
            SettingsOptions::PluginUpdateResponse response;
            response.transport_ok = true;
            response.latest_tag = "v0.2.0";
            response.releases_url =
                L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.2.0";
            return response;
        };
    std::unique_ptr<SettingsController> old_controller;
    CHECK(SettingsController::start(old_options, old_controller));
    if (!old_controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        return old_controller->diagnostics().running;
    }));

    std::atomic<int> accepted{0};
    std::vector<std::thread> trigger_threads;
    for (int index = 0; index < 4; ++index) {
        trigger_threads.emplace_back([&]() {
            if (old_controller->check_plugin_update()) {
                accepted.fetch_add(1, std::memory_order_acq_rel);
            }
        });
    }
    for (std::thread& thread : trigger_threads) {
        thread.join();
    }
    CHECK(accepted.load(std::memory_order_acquire) == 1);
    CHECK(wait_until(1500, [&]() {
        return fetch_entered.load(std::memory_order_acquire);
    }));
    const auto duplicate_state = old_controller->diagnostics().plugin_update;
    CHECK(duplicate_state.request_count == 0);
    CHECK(duplicate_state.duplicate_rejected_count == 3);
    CHECK(fetch_calls.load(std::memory_order_acquire) == 1);

    old_controller->request_stop();

    SettingsOptions new_options;
    new_options.config_path = test_config(L"plugin-update-worker-new");
    new_options.font_path = font_path();
    new_options.register_hotkey = false;
    new_options.plugin_version = "0.1.0";
    new_options.fetch_plugin_release =
        [](const std::atomic<bool>&) {
            SettingsOptions::PluginUpdateResponse response;
            response.transport_ok = true;
            response.latest_tag = "v0.3.0";
            response.releases_url =
                L"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.3.0";
            return response;
        };
    std::unique_ptr<SettingsController> new_controller;
    CHECK(SettingsController::start(new_options, new_controller));
    if (new_controller) {
        CHECK(wait_until(2500, [&]() {
            return new_controller->diagnostics().running;
        }));
        CHECK(new_controller->check_plugin_update());
        CHECK(wait_until(2000, [&]() {
            const auto state = new_controller->diagnostics().plugin_update;
            return state.request_count == 1 &&
                   state.state ==
                       SettingsDiagnostics::PluginUpdateState::update_available;
        }));
    }

    release_fetch.store(true, std::memory_order_release);
    CHECK(wait_until(3000, [&]() {
        return fetch_returned.load(std::memory_order_acquire);
    }));
    CHECK(old_controller->wait_until_exited(3000));
    const auto stopped_state = old_controller->diagnostics().plugin_update;
    CHECK(stopped_state.request_count == 0);
    CHECK(stopped_state.latest_tag.empty());
    if (new_controller) {
        const auto current = new_controller->diagnostics().plugin_update;
        CHECK(current.request_count == 1);
        CHECK(current.latest_tag == "v0.3.0");
        new_controller->request_stop();
        CHECK(new_controller->wait_until_exited(3000));
    }
    old_controller.reset();
    new_controller.reset();
    pump_messages(60);
}

void test_plugin_update_worker_failures_recover() {
    std::atomic<bool> throw_fetch{true};
    SettingsOptions options;
    options.config_path = test_config(L"plugin-update-worker-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    options.fetch_plugin_release =
        [&](const std::atomic<bool>&) {
            if (throw_fetch.load(std::memory_order_acquire)) {
                throw std::runtime_error("fetch failed");
            }
            SettingsOptions::PluginUpdateResponse response;
            response.transport_ok = true;
            response.latest_tag = "v0.1.0";
            return response;
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        const auto state = controller->diagnostics().plugin_update;
        return state.request_count == 1 &&
               state.state == SettingsDiagnostics::PluginUpdateState::offline;
    }));

    PausedThreadFixture fail_thread;
    CHECK(fail_thread.install());
    if (fail_thread.install()) {
        CHECK(fail_thread.fail_next());
        CHECK(!controller->check_plugin_update());
        const auto failed = controller->diagnostics().plugin_update;
        CHECK(failed.request_count == 1);
        CHECK(failed.state == SettingsDiagnostics::PluginUpdateState::offline);
        CHECK(fail_thread.uninstall());
    }

    throw_fetch.store(false, std::memory_order_release);
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        const auto state = controller->diagnostics().plugin_update;
        return state.request_count == 2 &&
               state.state == SettingsDiagnostics::PluginUpdateState::up_to_date;
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    controller.reset();
    pump_messages(60);
}

void test_plugin_update_worker_destructor_waits_for_fetch() {
    std::atomic<bool> fetch_entered{false};
    std::atomic<bool> release_fetch{false};
    std::atomic<bool> callback_destroyed{false};
    auto lifetime = std::shared_ptr<int>(
        new int(1),
        [&callback_destroyed](int* value) {
            callback_destroyed.store(true, std::memory_order_release);
            delete value;
        });
    SettingsOptions options;
    options.config_path = test_config(L"plugin-update-worker-destructor");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    options.fetch_plugin_release =
        [lifetime, &fetch_entered, &release_fetch](const std::atomic<bool>&) {
            fetch_entered.store(true, std::memory_order_release);
            while (!release_fetch.load(std::memory_order_acquire)) {
                Sleep(1);
            }
            return SettingsOptions::PluginUpdateResponse{};
        };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        lifetime.reset();
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(1500, [&]() {
        return fetch_entered.load(std::memory_order_acquire);
    }));
    options.fetch_plugin_release = {};
    lifetime.reset();

    std::atomic<bool> reset_started{false};
    std::atomic<bool> reset_done{false};
    std::thread resetter([&]() {
        reset_started.store(true, std::memory_order_release);
        controller.reset();
        reset_done.store(true, std::memory_order_release);
    });
    CHECK(wait_until(1500, [&]() {
        return reset_started.load(std::memory_order_acquire);
    }));
    CHECK(!wait_until(120, [&]() {
        return reset_done.load(std::memory_order_acquire);
    }));
    CHECK(!callback_destroyed.load(std::memory_order_acquire));

    release_fetch.store(true, std::memory_order_release);
    resetter.join();
    CHECK(reset_done.load(std::memory_order_acquire));
    CHECK(callback_destroyed.load(std::memory_order_acquire));
    pump_messages(60);
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "all";
    std::fprintf(stderr, "RUN %s\n", only.c_str());
    if (only == "defaults") test_defaults_and_spacing_endpoints();
    else if (only == "caption-policy") test_caption_policy_defaults_persistence_and_runtime_updates();
    else if (only == "channel-languages") test_channel_language_inheritance_persistence_and_restart();
    else if (only == "caption-policy-ui") test_caption_policy_ui_controls_and_preview();
    else if (only == "persistence") test_persistence_and_recovery_contract();
    else if (only == "hotkey") test_hotkey_controls_live_hud_autosave_and_restart();
    else if (only == "hotkey-rebind") test_hotkey_rebind_conflict_unbind_and_restart();
    else if (only == "hotkey-capture-ui")
        test_hotkey_capture_ui_and_unavailable_feedback();
    else if (only == "captions") test_caption_mode_and_order_drive_hud_and_preview();
    else if (only == "port") test_external_hud_port_applies_settings_without_owning_overlay();
    else if (only == "language") test_ui_language_does_not_change_caption_preview();
    else if (only == "resetall") test_reset_all_refreshes_preview_channel();
    else if (only == "lifecycle") test_controller_destruction_releases_owned_resources();
    else if (only == "transparent") test_settings_window_does_not_use_constant_alpha_layer();
    else if (only == "focus") test_focus_loss_and_escape_release_the_window();
    else if (only == "preview") test_preview_card_geometry_matches_original_baseline();
    else if (only == "retry") test_hud_port_rejection_and_exception_allow_same_value_retry();
    else if (only == "concurrent") test_concurrent_controller_updates_preserve_each_field();
    else if (only == "startup-cancel") test_startup_timeout_cancels_late_settings_window();
    else if (only == "allocation-failure") test_controller_allocation_failure_releases_started_host();
    else if (only == "port-restart") test_port_rejection_and_exception_survive_restart();
    else if (only == "stop-race") test_stop_serializes_with_mutations_and_owned_hud_release();
    else if (only == "plugin-update") test_plugin_update_manual_check_new_version();
    else if (only == "plugin-update-states") test_plugin_update_states_and_startup_switch();
    else if (only == "plugin-update-worker-lifecycle")
        test_plugin_update_worker_stop_waits_for_slow_fetch();
    else if (only == "plugin-update-module-pin")
        test_plugin_update_worker_module_pin_survives_unload();
    else if (only == "plugin-update-worker-contention")
        test_plugin_update_worker_duplicate_stop_and_restart();
    else if (only == "plugin-update-worker-failures")
        test_plugin_update_worker_failures_recover();
    else if (only == "plugin-update-worker-destructor")
        test_plugin_update_worker_destructor_waits_for_fetch();
    else {
        test_defaults_and_spacing_endpoints();
        test_persistence_and_recovery_contract();
        test_hotkey_controls_live_hud_autosave_and_restart();
        test_hotkey_capture_ui_and_unavailable_feedback();
        test_caption_mode_and_order_drive_hud_and_preview();
        test_external_hud_port_applies_settings_without_owning_overlay();
        test_ui_language_does_not_change_caption_preview();
        test_reset_all_refreshes_preview_channel();
        test_controller_destruction_releases_owned_resources();
        test_settings_window_does_not_use_constant_alpha_layer();
        test_hud_port_rejection_and_exception_allow_same_value_retry();
        test_concurrent_controller_updates_preserve_each_field();
        test_focus_loss_and_escape_release_the_window();
        test_preview_card_geometry_matches_original_baseline();
        test_startup_timeout_cancels_late_settings_window();
        test_controller_allocation_failure_releases_started_host();
        test_port_rejection_and_exception_survive_restart();
        test_stop_serializes_with_mutations_and_owned_hud_release();
        test_plugin_update_manual_check_new_version();
        test_plugin_update_states_and_startup_switch();
        test_plugin_update_worker_stop_waits_for_slow_fetch();
        test_plugin_update_worker_duplicate_stop_and_restart();
        test_plugin_update_worker_failures_recover();
        test_plugin_update_worker_destructor_waits_for_fetch();
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d settings runtime test checks failed\n", failures);
        return 1;
    }
    if (environment_unsupported) {
        std::fprintf(
            stderr,
            "Environment cannot provide real system foreground and keyboard focus for this "
            "scenario; skipped with exit code 77.\n");
        return 77;
    }
    if (hotkey_injected) {
        std::fprintf(stderr, "Hotkey input path used WM_HOTKEY injection because RegisterHotKey was unavailable.\n");
    }
    if (hotkey_registration_controlled) {
        std::fprintf(
            stderr,
            "Hotkey registration path used the controlled Win32 boundary because RegisterHotKey was unavailable.\n");
    }
    std::puts("Settings runtime tests passed.");
    return 0;
}
