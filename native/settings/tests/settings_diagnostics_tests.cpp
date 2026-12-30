#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/settings/detail/runtime_control.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace {

using namespace leonidaradio::settings;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\r\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-diagnostics";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

void pump_messages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

BOOL CALLBACK find_own_settings_window(HWND window, LPARAM context) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name, 128) == 0 ||
        std::wcscmp(class_name, leonidaradio::settings::detail::kWindowClass) != 0) {
        return TRUE;
    }
    *reinterpret_cast<HWND*>(context) = window;
    return FALSE;
}

HWND own_settings_window() {
    HWND window = nullptr;
    (void)EnumWindows(&find_own_settings_window, reinterpret_cast<LPARAM>(&window));
    return window;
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

void test_diagnostics_page_reports_available_and_unmeasurable() {
    SettingsOptions options;
    options.config_path = test_config(L"diagnostics-page");
    options.font_path = source_root() / "demos" / "hud" / "Maple.ttf";
    options.register_hotkey = false;

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    CHECK(controller->set_open(true));
    CHECK(wait_until(2500, [&]() {
        pump_messages();
        return controller->diagnostics().open && IsWindowVisible(window) != FALSE;
    }));
    CHECK(controller->select_page(SettingsPage::diagnostics));
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.page == SettingsPage::diagnostics &&
            diag.open &&
            IsWindowVisible(window) != FALSE &&
            diag.visible_ui_text.find(L"运行诊断") != std::wstring::npos;
    }));
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.visible_ui_text.find(L"不可用") != std::wstring::npos ||
               diag.visible_ui_text.find(L"无样本") != std::wstring::npos;
    }));
    const auto diag = controller->diagnostics();
    CHECK(diag.visible_ui_text.find(L"不可用") != std::wstring::npos ||
          diag.visible_ui_text.find(L"无样本") != std::wstring::npos);
    CHECK(diag.visible_ui_text.find(L"后续设置票") == std::wstring::npos);
    CHECK(controller->set_open(false));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
}

}  // namespace

int main() {
    test_diagnostics_page_reports_available_and_unmeasurable();
    return failures == 0 ? 0 : 1;
}
