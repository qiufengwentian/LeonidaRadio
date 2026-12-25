#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace {

int failures = 0;
bool environment_unsupported = false;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void skip_environment(const char* reason) {
    environment_unsupported = true;
    std::fprintf(stderr, "ENVIRONMENT_UNSUPPORTED: %s\n", reason);
}

std::filesystem::path module_path() {
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return std::filesystem::path(std::wstring(path, length)).parent_path();
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

struct HostWindow {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring class_name;
    bool class_registered = false;

    bool create(int x, int y, int width, int height) {
        instance = GetModuleHandleW(nullptr);
        class_name = L"LeonidaRadioHudLifecycleHost." +
                     std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = &HostWindow::proc;
        cls.hInstance = instance;
        cls.lpszClassName = class_name.c_str();
        cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH));
        if (RegisterClassExW(&cls) == 0) {
            return false;
        }
        class_registered = true;
        hwnd = CreateWindowExW(
            0, class_name.c_str(), L"LeonidaRadio HUD Lifecycle Host",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, width, height,
            nullptr, nullptr, instance, this);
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
        if (message == WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT client{};
            GetClientRect(hwnd, &client);
            FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH)));
            EndPaint(hwnd, &ps);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

bool bring_to_foreground(HWND window) {
    if (const char* forced = std::getenv("LEONIDARADIO_HUD_TEST_FORCE_NO_FOREGROUND");
        forced != nullptr && std::string(forced) == "1") {
        return false;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    BringWindowToTop(window);
    SetFocus(window);
    const ULONGLONG deadline = GetTickCount64() + 1500;
    while (GetTickCount64() < deadline) {
        if (GetForegroundWindow() == window) {
            return true;
        }
        Sleep(10);
    }
    return GetForegroundWindow() == window;
}

struct DllApi {
    HMODULE module = nullptr;
    void (__stdcall *reset)() = nullptr;
    std::uint32_t (__stdcall *start)(const wchar_t*, int) = nullptr;
    void (__stdcall *stop_and_release)() = nullptr;
    void (__stdcall *release)() = nullptr;
    void (__stdcall *drop_owner)() = nullptr;
    std::uint64_t (__stdcall *exit_count)() = nullptr;
    std::uint64_t (__stdcall *draw_count)() = nullptr;
    std::uint64_t (__stdcall *commit_count)() = nullptr;
    std::uint64_t (__stdcall *line_layout_builds)() = nullptr;
    bool (__stdcall *use_larger_text)() = nullptr;
};

bool load(DllApi& api) {
    const auto path = module_path() / L"leonidaradio_hud_lifecycle_dll.dll";
    api.module = LoadLibraryW(path.c_str());
    if (api.module == nullptr) {
        return false;
    }
    api.reset = reinterpret_cast<decltype(api.reset)>(
        GetProcAddress(api.module, "LeonidaHudTestReset"));
    api.start = reinterpret_cast<decltype(api.start)>(
        GetProcAddress(api.module, "LeonidaHudTestStart"));
    api.stop_and_release = reinterpret_cast<decltype(api.stop_and_release)>(
        GetProcAddress(api.module, "LeonidaHudTestStopAndRelease"));
    api.release = reinterpret_cast<decltype(api.release)>(
        GetProcAddress(api.module, "LeonidaHudTestRelease"));
    api.exit_count = reinterpret_cast<decltype(api.exit_count)>(
        GetProcAddress(api.module, "LeonidaHudTestExitCount"));
    api.drop_owner = reinterpret_cast<decltype(api.drop_owner)>(
        GetProcAddress(api.module, "LeonidaHudTestDropOwner"));
    api.draw_count = reinterpret_cast<decltype(api.draw_count)>(
        GetProcAddress(api.module, "LeonidaHudTestDrawCount"));
    api.commit_count = reinterpret_cast<decltype(api.commit_count)>(
        GetProcAddress(api.module, "LeonidaHudTestCommitCount"));
    api.line_layout_builds = reinterpret_cast<decltype(api.line_layout_builds)>(
        GetProcAddress(api.module, "LeonidaHudTestLineLayoutBuilds"));
    api.use_larger_text = reinterpret_cast<decltype(api.use_larger_text)>(
        GetProcAddress(api.module, "LeonidaHudTestUseLargerText"));
    return api.reset && api.start && api.stop_and_release && api.release &&
           api.drop_owner && api.exit_count && api.draw_count && api.commit_count &&
           api.line_layout_builds && api.use_larger_text;
}

bool module_is_loaded(const std::filesystem::path& path) {
    return GetModuleHandleW(path.c_str()) != nullptr;
}

bool wait_for_unload(const std::filesystem::path& path) {
    const ULONGLONG deadline = GetTickCount64() + 8000;
    while (GetTickCount64() < deadline) {
        if (!module_is_loaded(path)) {
            return true;
        }
        Sleep(10);
    }
    return !module_is_loaded(path);
}

void unload(DllApi& api) {
    if (api.module != nullptr) {
        FreeLibrary(api.module);
        api.module = nullptr;
    }
}

void test_module_stays_mapped_until_worker_finishes_and_unloads() {
    const auto dll_path = module_path() / L"leonidaradio_hud_lifecycle_dll.dll";
    for (int mode : {0, 1, 2}) {
        DllApi api;
        CHECK(load(api));
        if (api.module == nullptr) {
            return;
        }
        const auto font = (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
        const ULONGLONG started = GetTickCount64();
        const std::uint32_t result = api.start(font.c_str(), mode);
        CHECK(result == 0);
        CHECK(GetTickCount64() - started < 6000);
        api.stop_and_release();
        CHECK(GetTickCount64() - started < 6500);
        unload(api);
        const bool unloaded = wait_for_unload(dll_path);
        CHECK(unloaded);
    }
}

bool wait_for_counts(const DllApi& api, std::uint64_t draws, std::uint64_t commits,
                     std::uint64_t layouts) {
    const ULONGLONG deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline) {
        if (api.draw_count() >= draws && api.commit_count() >= commits &&
            api.line_layout_builds() >= layouts) {
            return true;
        }
        Sleep(20);
    }
    return false;
}

bool wait_for_exit_count(const DllApi& api, std::uint64_t expected) {
    const ULONGLONG deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline) {
        if (api.exit_count() >= expected) {
            return true;
        }
        Sleep(20);
    }
    return api.exit_count() >= expected;
}

void test_reload_stop_after_resize_redraws_through_the_real_worker() {
    const auto dll_path = module_path() / L"leonidaradio_hud_lifecycle_dll.dll";
    HostWindow host;
    CHECK(host.create(80, 80, 1200, 760));
    if (host.hwnd == nullptr) {
        return;
    }
    DllApi api;
    CHECK(load(api));
    if (api.module == nullptr) {
        return;
    }
    const auto font = (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
    if (!bring_to_foreground(host.hwnd)) {
        skip_environment("lifecycle host could not become foreground");
        unload(api);
        return;
    }
    CHECK(api.start(font.c_str(), 1) == 0);
    CHECK(wait_for_counts(api, 1, 1, 2));
    const std::uint64_t first_draws = api.draw_count();
    const std::uint64_t first_commits = api.commit_count();
    const std::uint64_t first_layouts = api.line_layout_builds();
    CHECK(first_draws >= 1);
    CHECK(first_commits >= 1);
    CHECK(first_layouts >= 2);
    CHECK(api.use_larger_text());
    CHECK(wait_for_counts(api, first_draws + 1, first_commits + 1, first_layouts + 2));
    CHECK(api.draw_count() >= first_draws + 1);
    CHECK(api.commit_count() >= first_commits + 1);
    CHECK(api.line_layout_builds() >= first_layouts + 2);
    api.stop_and_release();
    CHECK(wait_for_exit_count(api, 1));
    unload(api);
    CHECK(wait_for_unload(dll_path));
}

void test_destructor_without_request_stop_owns_shutdown() {
    const auto dll_path = module_path() / L"leonidaradio_hud_lifecycle_dll.dll";
    HostWindow host;
    CHECK(host.create(80, 80, 1200, 760));
    if (host.hwnd == nullptr) {
        return;
    }
    DllApi api;
    CHECK(load(api));
    if (api.module == nullptr) {
        return;
    }
    const auto font = (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
    if (!bring_to_foreground(host.hwnd)) {
        skip_environment("lifecycle host could not become foreground");
        unload(api);
        return;
    }
    CHECK(api.start(font.c_str(), 0) == 0);
    CHECK(wait_for_counts(api, 1, 1, 2));
    const ULONGLONG started = GetTickCount64();
    api.drop_owner();
    CHECK(GetTickCount64() - started < 1500);
    CHECK(wait_for_exit_count(api, 1));
    unload(api);
    CHECK(wait_for_unload(dll_path));
}

void test_failed_graphics_start_still_releases_module() {
    const auto dll_path = module_path() / L"leonidaradio_hud_lifecycle_dll.dll";
    DllApi api;
    CHECK(load(api));
    if (api.module == nullptr) {
        return;
    }
    const auto font = (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
    const std::uint32_t result = api.start(font.c_str(), 3);
    CHECK((result & 0x80000000u) != 0u);
    CHECK(api.exit_count() == 1);
    api.stop_and_release();
    unload(api);
    CHECK(wait_for_unload(dll_path));
}

}  // namespace

int main() {
    test_module_stays_mapped_until_worker_finishes_and_unloads();
    test_reload_stop_after_resize_redraws_through_the_real_worker();
    test_destructor_without_request_stop_owns_shutdown();
    test_failed_graphics_start_still_releases_module();
    if (failures != 0) {
        std::fprintf(stderr, "%d lifecycle test checks failed\n", failures);
        return 1;
    }
    if (environment_unsupported) {
        std::fprintf(stderr,
            "ENVIRONMENT_UNSUPPORTED: lifecycle test run incomplete; foreground-dependent scenarios did not execute\n");
        return 77;
    }
    std::puts("HUD DLL lifecycle tests passed.");
    return 0;
}
