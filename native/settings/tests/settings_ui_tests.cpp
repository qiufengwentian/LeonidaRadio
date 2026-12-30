#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/settings/detail/runtime_control.hpp"
#include "leonidaradio/settings/detail/resource_ui_text.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace leonidaradio::settings;

using namespace leonidaradio::hud;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\r\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

constexpr double kFontAscent = 1.02;
constexpr double kChinesePreviewLineHeight = 1.6;
constexpr double kEnglishPreviewLineHeight = 1.7;
constexpr double kPreviewLineGap = 4.0;
constexpr double kPreviewMetaBaselineOffset = 16.0 + 13.95 + 10.0;
constexpr double kAppearancePreviewTop = 43.0 + 325.0;
constexpr double kCaptionsPreviewTop = 43.0 + 446.0;

double expected_first_baseline(double preview_top, double font_size) {
    return preview_top + kPreviewMetaBaselineOffset + font_size * kFontAscent;
}

double expected_second_baseline(
    double preview_top,
    double first_font_size,
    double first_line_height,
    double second_font_size) {
    return expected_first_baseline(preview_top, first_font_size) +
           first_font_size * first_line_height + kPreviewLineGap +
           second_font_size * kFontAscent - first_font_size * kFontAscent;
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path font_path() {
    return source_root() / "demos" / "hud" / "Maple.ttf";
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

std::filesystem::path unwritable_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path config = root / (name + L"-blocked");
    std::error_code ignored;
    std::filesystem::remove_all(config, ignored);
    std::filesystem::create_directories(root, ignored);
    std::filesystem::create_directory(config, ignored);
    return config;
}

std::string read_utf8(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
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

bool status_matches(
    const SettingsController& controller,
    const std::wstring& expected) {
    return controller.diagnostics().status_text == expected;
}

HWND own_settings_window();

// The production window intentionally hides on real focus loss. Tests running on
// a shared desktop can therefore observe an unrelated focus change; restore the
// window through the public controller seam before expecting painted feedback or
// delivering synthetic input.
template <typename Predicate>
bool wait_for_settings_window(
    SettingsController& controller,
    HWND window,
    SettingsPage page,
    std::uint32_t timeout_ms,
    Predicate&& predicate,
    bool open_request_pending = false) {
    constexpr ULONGLONG kOpenRequestRetryIntervalMs = 250;
    bool opening = open_request_pending;
    ULONGLONG open_requested_at = GetTickCount64();
    return wait_until(timeout_ms, [&]() {
        const auto state = controller.diagnostics();
        const bool visible = window != nullptr && IsWindowVisible(window) != FALSE;
        if (!state.open) {
            const ULONGLONG now = GetTickCount64();
            if (opening && now - open_requested_at >= kOpenRequestRetryIntervalMs) {
                opening = false;
            }
            if (!opening) {
                opening = controller.set_open(true);
                open_requested_at = now;
            }
            return false;
        }
        opening = false;
        if (!visible) {
            return false;
        }
        if (state.page != page) {
            (void)controller.select_page(page);
            return false;
        }
        return predicate();
    });
}

bool ensure_settings_window(
    SettingsController& controller,
    HWND window,
    SettingsPage page) {
    return wait_for_settings_window(
        controller, window, page, 2500, []() { return true; });
}

void open_settings_window(SettingsController& controller) {
    CHECK(controller.set_open(true));
    CHECK(wait_for_settings_window(
        controller, own_settings_window(), SettingsPage::appearance, 2500, [&]() {
        return controller.diagnostics().open &&
               !controller.diagnostics().status_text.empty();
    }, true));
}

void test_rejected_port_reports_saved_only() {
    const std::filesystem::path config = test_config(L"ui-rejected-port");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    bool accept = false;
    options.hud_port.apply =
        [&accept](const SettingsState&, leonidaradio::hud::HudScene&) { return accept; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-25));
    const HWND window = own_settings_window();
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -25 &&
               state.last_save_status == "saved" &&
               state.hud_apply_status == HudApplyStatus::rejected &&
               status_matches(*controller, L"设置已保存，但 HUD 端口拒绝或异常，更改未应用到画面。");
    }));
    const auto rejected = controller->diagnostics();
    CHECK(read_utf8(config).find("-25") != std::string::npos);
    accept = true;
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1500, [&]() {
        return controller->diagnostics().hud_apply_status == HudApplyStatus::applied &&
               status_matches(*controller, L"更改已实时生效");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_save_failure_with_rejected_port_reports_both() {
    const std::filesystem::path config = unwritable_config(L"ui-port");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return false; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-30));
    CHECK(wait_for_settings_window(
        *controller, own_settings_window(), SettingsPage::appearance, 1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -30 &&
               state.last_save_status == "failed" &&
               state.hud_apply_status == HudApplyStatus::rejected &&
               state.status_text != L"更改已实时生效";
    }));
    CHECK(status_matches(*controller, L"无法保存设置，且更改未应用到画面，请重试。"));
    CHECK(std::filesystem::is_directory(config));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_save_failure_with_applied_port_reports_session_only() {
    const std::filesystem::path config = unwritable_config(L"ui-session");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-35));
    CHECK(wait_for_settings_window(
        *controller, own_settings_window(), SettingsPage::appearance, 1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -35 &&
               state.last_save_status == "failed" &&
               state.hud_apply_status == HudApplyStatus::applied &&
               state.status_text == L"无法保存设置，更改仅在本次运行中生效。";
    }));
    CHECK(std::filesystem::is_directory(config));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_preview_first_baseline_uses_first_line_font_size() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-preview-baseline");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1200, [&]() {
        return controller->diagnostics().preview_first_baseline > 0.0;
    }));
    auto state = controller->diagnostics();
    CHECK(state.preview_rect.top == kAppearancePreviewTop);
    const double expected_chinese =
        expected_first_baseline(kAppearancePreviewTop, state.preview_chinese_font_size);
    CHECK(std::abs(state.preview_first_baseline - expected_chinese) < 0.05);
    const double expected_second_chinese =
        expected_second_baseline(
            kAppearancePreviewTop,
            state.preview_chinese_font_size,
            kChinesePreviewLineHeight,
            state.preview_english_font_size);
    CHECK(std::abs(state.preview_second_baseline - expected_second_chinese) < 0.05);
    const double expected_second_english =
        expected_second_baseline(
            kAppearancePreviewTop,
            state.preview_english_font_size,
            kEnglishPreviewLineHeight,
            state.preview_chinese_font_size);

    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1600, [&]() {
        const auto current = controller->diagnostics();
        return current.state.bilingual_order == BilingualOrder::original_first &&
               current.preview_first_baseline > 0.0 &&
               current.preview_second_baseline > 0.0 &&
               std::abs(current.preview_first_baseline -
                        expected_first_baseline(kAppearancePreviewTop, current.preview_english_font_size)) < 0.05 &&
               std::abs(current.preview_second_baseline - expected_second_english) < 0.05;
    }));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::captions, 2000, [&]() {
        const auto current = controller->diagnostics();
        return current.page == SettingsPage::captions &&
               current.preview_rect.top == kCaptionsPreviewTop &&
               current.preview_meta_rect.top == kCaptionsPreviewTop + 16.0 &&
               current.preview_first_baseline > 0.0 &&
               std::abs(current.preview_first_baseline -
                        expected_first_baseline(kCaptionsPreviewTop, current.preview_english_font_size)) < 0.05 &&
               current.preview_second_baseline > 0.0;
    }));
    const auto captions_state = controller->diagnostics();
    CHECK(captions_state.preview_first_text ==
          L"The coast road is clear. Meet me by the old diner.");
    CHECK(std::abs(captions_state.preview_second_baseline -
                   expected_second_baseline(
                       kCaptionsPreviewTop,
                       captions_state.preview_english_font_size,
                       kEnglishPreviewLineHeight,
                       captions_state.preview_chinese_font_size)) < 0.05);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_owned_hud_start_failure_does_not_report_applied() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-hud-start-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.adapter_name = L"LeonidaRadioNoSuchAdapter";
    options.allow_warp_fallback = false;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const auto initial = controller->diagnostics();
    const HWND window = own_settings_window();
    CHECK(controller->set_open(true));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 2500, [&]() {
        return controller->diagnostics().open &&
               !status_matches(*controller, L"更改已实时生效");
    }, true));
    CHECK(controller->diagnostics().last_save_status.empty());
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1500, [&]() {
        return controller->diagnostics().state.ui_language == UiLanguage::english &&
               status_matches(*controller, L"No HUD is available to apply the changes.");
    }));
    CHECK(controller->set_ui_language(UiLanguage::simplify_chinese));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::appearance, 1500, [&]() {
        return controller->diagnostics().state.ui_language == UiLanguage::simplify_chinese &&
               status_matches(*controller, L"无可用的 HUD，更改未应用到画面。");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

RECT rect_at(const SettingsDiagnostics& diag, int index) {
    return diag.resource_action_rects[static_cast<std::size_t>(index)];
}

BOOL CALLBACK find_first_own_settings_window(HWND window, LPARAM context) {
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
    (void)EnumWindows(&find_first_own_settings_window, reinterpret_cast<LPARAM>(&window));
    return window;
}

// 公开 seam 可证伪诊断：同一进程内可能存在多个设置窗口，
// 单看一个 HWND 无法区分“目标窗口已死”“窗口仍可见但控制器已关闭”
// 与“拿到的是上一个控制器遗留的窗口”。这里一次性列出全部窗口、
// 可见性、所属线程与前台窗口归属，用于把红日志收敛到具体成因。
struct OwnWindowInfo {
    HWND window = nullptr;
    bool valid = false;
    bool visible = false;
    bool enabled = false;
    DWORD thread_id = 0;
    DWORD process_id = 0;
};

std::vector<OwnWindowInfo> own_settings_windows() {
    struct Context {
        DWORD process_id = 0;
        std::vector<OwnWindowInfo> windows;
    } context;
    context.process_id = GetCurrentProcessId();
    struct Enumerator {
        static BOOL CALLBACK callback(HWND window, LPARAM parameter) {
            auto* ctx = reinterpret_cast<Context*>(parameter);
            DWORD process_id = 0;
            GetWindowThreadProcessId(window, &process_id);
            if (process_id != ctx->process_id) {
                return TRUE;
            }
            wchar_t class_name[128]{};
            if (GetClassNameW(window, class_name, 128) == 0 ||
                std::wcscmp(
                    class_name,
                    leonidaradio::settings::detail::kWindowClass) != 0) {
                return TRUE;
            }
            OwnWindowInfo info;
            info.window = window;
            info.valid = IsWindow(window) != FALSE;
            info.visible = IsWindowVisible(window) != FALSE;
            info.enabled = IsWindowEnabled(window) != FALSE;
            info.thread_id = GetWindowThreadProcessId(window, &info.process_id);
            ctx->windows.push_back(info);
            return TRUE;
        }
    };
    (void)EnumWindows(
        &Enumerator::callback,
        reinterpret_cast<LPARAM>(&context));
    return context.windows;
}

void dump_window_state(
    const char* stage,
    HWND window,
    const SettingsController* controller) {
    if (controller != nullptr) {
        const auto diag = controller->diagnostics();
        std::fprintf(
            stderr,
            "DIAG stage=%s controller{open=%d focused=%d page=%d revision=%llu}\r\n",
            stage,
            diag.open ? 1 : 0,
            diag.focused ? 1 : 0,
            static_cast<int>(diag.page),
            static_cast<unsigned long long>(diag.state_revision));
    } else {
        std::fprintf(stderr, "DIAG stage=%s controller=none\r\n", stage);
    }
    const auto windows = own_settings_windows();
    std::fprintf(
        stderr,
        "DIAG stage=%s target=%p target_valid=%d target_visible=%d own_windows=%zu\r\n",
        stage,
        static_cast<void*>(window),
        (window != nullptr && IsWindow(window) != FALSE) ? 1 : 0,
        (window != nullptr && IsWindowVisible(window) != FALSE) ? 1 : 0,
        windows.size());
    for (const auto& info : windows) {
        std::fprintf(
            stderr,
            "DIAG stage=%s own_window=%p valid=%d visible=%d enabled=%d tid=%lu\r\n",
            stage,
            static_cast<void*>(info.window),
            info.valid ? 1 : 0,
            info.visible ? 1 : 0,
            info.enabled ? 1 : 0,
            static_cast<unsigned long>(info.thread_id));
    }
    const HWND foreground = GetForegroundWindow();
    DWORD foreground_process = 0;
    GetWindowThreadProcessId(foreground, &foreground_process);
    wchar_t foreground_class[128]{};
    if (foreground != nullptr) {
        (void)GetClassNameW(foreground, foreground_class, 128);
    }
    std::fprintf(
        stderr,
        "DIAG stage=%s foreground=%p foreground_pid=%lu foreground_class=%ls\r\n",
        stage,
        static_cast<void*>(foreground),
        static_cast<unsigned long>(foreground_process),
        foreground_class);
}

bool send_mouse_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    DWORD_PTR result = 0;
    SetLastError(ERROR_SUCCESS);
    const LRESULT sent = SendMessageTimeoutW(
        window, message, wparam, lparam, SMTO_ABORTIFHUNG, 5000, &result);
    if (sent == 0) {
        // 分类证据：1400 表示窗口已失效，1460 表示超时/无响应。
        const unsigned long last_error =
            static_cast<unsigned long>(GetLastError());
        std::fprintf(
            stderr,
            "DIAG send failed hwnd=%p message=%u last_error=%lu\r\n",
            static_cast<void*>(window),
            static_cast<unsigned>(message),
            last_error);
        dump_window_state(
            last_error == ERROR_INVALID_WINDOW_HANDLE
                ? "send-window-dead"
                : "send-timeout",
            window,
            nullptr);
    }
    CHECK(sent != 0);
    return sent != 0;
}

// Keep synthetic input ahead of focus-loss messages already posted to the UI
// thread; the production handler still accepts clicks only while visible.
bool click(HWND window, const RECT& rect) {
    const LONG x = (rect.left + rect.right) / 2;
    const LONG y = (rect.top + rect.bottom) / 2;
    const bool down = send_mouse_message(
        window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    const bool up = send_mouse_message(
        window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    return down && up;
}

bool click_point(HWND window, LONG x, LONG y) {
    const bool down = send_mouse_message(
        window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    const bool up = send_mouse_message(
        window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    return down && up;
}

bool click_resource_action(
    SettingsController& controller,
    HWND window,
    const RECT& rect) {
    if (!ensure_settings_window(controller, window, SettingsPage::resources)) {
        return false;
    }
    return click(window, rect);
}

bool click_resource_point(
    SettingsController& controller,
    HWND window,
    LONG x,
    LONG y) {
    if (!ensure_settings_window(controller, window, SettingsPage::resources)) {
        return false;
    }
    return click_point(window, x, y);
}

void test_channel_language_ui_controls() {
    const std::filesystem::path config = test_config(L"channel-language-ui");
    const std::vector<std::wstring> installed_locales = {
        L"zh-Hans", L"zh-Hant", L"ru"};
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [] { return std::vector<std::wstring>{L"zh-CN"}; };
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = [&]() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        for (const auto& locale : installed_locales) {
            std::string narrow;
            narrow.reserve(locale.size());
            for (const wchar_t character : locale) {
                narrow.push_back(static_cast<char>(character));
            }
            snapshot.packs.push_back(ResourcePackSnapshot{.locale = narrow});
        }
        snapshot.preferred_locale = "zh-Hans";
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
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    // 导航列新增“字幕语言”入口：先在外观页看到该入口，再点击切到语言页。
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().visible_ui_text.find(L"字幕语言") !=
            std::wstring::npos;
    }));
    const RECT languages_nav =
        controller->diagnostics().nav_rects[
            static_cast<std::size_t>(SettingsPage::languages)];
    CHECK(languages_nav.bottom > languages_nav.top);
    CHECK(click(window, languages_nav));
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().page == SettingsPage::languages;
    }));
    CHECK(controller->select_page(SettingsPage::languages));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::languages, 2500, [&]() {
            const auto diag = controller->diagnostics();
            return diag.page == SettingsPage::languages &&
                diag.languages_card_rect.bottom > 0 &&
                diag.global_subtitle_selector_rect.right > 0 &&
                diag.channel_language_selector_rects[3].right > 0 &&
                diag.visible_ui_text.find(L"全局字幕语言") != std::wstring::npos &&
                diag.visible_ui_text.find(L"汽车电台语言") != std::wstring::npos &&
                diag.visible_ui_text.find(L"歌词语言") != std::wstring::npos &&
                diag.visible_ui_text.find(L"行人对白语言") != std::wstring::npos &&
                diag.visible_ui_text.find(L"警频语言") != std::wstring::npos;
        }));
    const auto initial = controller->diagnostics();
    // 五个语言控件都留在语言页卡片内，且彼此不重叠。
    CHECK(initial.languages_card_rect.top <=
          initial.global_subtitle_selector_rect.top);
    CHECK(initial.languages_card_rect.bottom >=
          initial.global_subtitle_selector_rect.bottom);
    CHECK(initial.languages_card_rect.bottom >=
          initial.channel_language_selector_rects[3].bottom);
    for (const auto& rect : initial.channel_language_selector_rects) {
        CHECK(rect.top > initial.global_subtitle_selector_rect.top);
        CHECK(rect.bottom <= initial.languages_card_rect.bottom);
    }
    CHECK(initial.channel_language_selector_rects[0].top >
          initial.global_subtitle_selector_rect.bottom);
    CHECK(initial.channel_language_selector_rects[1].top >
          initial.channel_language_selector_rects[0].bottom);
    CHECK(initial.channel_language_selector_rects[2].top >
          initial.channel_language_selector_rects[1].bottom);
    CHECK(initial.channel_language_selector_rects[3].top >
          initial.channel_language_selector_rects[2].bottom);
    // 语言取值取自已安装语言包快照：清单包含非界面三语的 ru。
    CHECK(initial.visible_ui_text.find(L"ru") != std::wstring::npos);
    CHECK(initial.visible_ui_text.find(L"自动") != std::wstring::npos);
    CHECK(initial.visible_ui_text.find(L"继承全局") != std::wstring::npos);

    const auto click_global = [&]() {
        CHECK(ensure_settings_window(
            *controller, window, SettingsPage::languages));
        const RECT rect =
            controller->diagnostics().global_subtitle_selector_rect;
        CHECK(click(window, rect));
        pump_messages(60);
    };
    const auto click_channel = [&](std::size_t index) {
        CHECK(ensure_settings_window(
            *controller, window, SettingsPage::languages));
        const RECT rect =
            controller->diagnostics().channel_language_selector_rects[index];
        CHECK(click(window, rect));
        pump_messages(60);
    };
    const auto global_locale = [&]() {
        const auto state = controller->state();
        return state.subtitle_language_manual
            ? state.subtitle_language
            : std::string{};
    };
    const auto channel_locale = [&](CaptionChannel channel) {
        return controller->state().channel_languages[
            static_cast<std::size_t>(channel)];
    };

    // 全局语言循环：自动 -> ru -> zh-Hans -> zh-Hant -> 自动（已安装语言按字母序）。
    click_global();
    CHECK(wait_until(2500, [&]() { return global_locale() == "ru"; }));
    click_global();
    CHECK(wait_until(2500, [&]() { return global_locale() == "zh-Hans"; }));
    click_global();
    CHECK(wait_until(2500, [&]() { return global_locale() == "zh-Hant"; }));
    click_global();
    CHECK(wait_until(2500, [&]() {
        return !controller->state().subtitle_language_manual &&
            controller->state().subtitle_language.empty();
    }));

    // 通道语言循环：继承全局 -> ru -> zh-Hans -> zh-Hant -> 继承全局。
    click_channel(1);
    CHECK(wait_until(2500, [&]() {
        return channel_locale(CaptionChannel::lyrics) == "ru";
    }));
    click_channel(1);
    CHECK(wait_until(2500, [&]() {
        return channel_locale(CaptionChannel::lyrics) == "zh-Hans";
    }));
    click_channel(1);
    CHECK(wait_until(2500, [&]() {
        return channel_locale(CaptionChannel::lyrics) == "zh-Hant";
    }));
    click_channel(1);
    CHECK(wait_until(2500, [&]() {
        return channel_locale(CaptionChannel::lyrics).empty();
    }));
    // 其他三路保持继承全局，不因点击被改动。
    CHECK(channel_locale(CaptionChannel::radio).empty());
    CHECK(channel_locale(CaptionChannel::pedestrian).empty());
    CHECK(channel_locale(CaptionChannel::police).empty());

    // 落盘用的取值：全局手选 ru，歌词通道覆盖 ru，其余通道仍继承全局。
    click_global();
    CHECK(wait_until(2500, [&]() { return global_locale() == "ru"; }));
    click_channel(1);
    CHECK(wait_until(2500, [&]() {
        return channel_locale(CaptionChannel::lyrics) == "ru";
    }));

    // 界面语言独立：切换界面语言只改文案，字幕语言取值不变。
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().visible_ui_text.find(
            L"Global subtitle language") != std::wstring::npos;
    }));
    CHECK(controller->diagnostics().visible_ui_text.find(
        L"Pedestrian dialogue language") != std::wstring::npos);
    CHECK(controller->diagnostics().visible_ui_text.find(L"Inherit global") !=
          std::wstring::npos);
    CHECK(global_locale() == "ru");
    CHECK(channel_locale(CaptionChannel::lyrics) == "ru");
    CHECK(controller->set_ui_language(UiLanguage::traditional_chinese));
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().visible_ui_text.find(
            L"全域字幕語言") != std::wstring::npos &&
            controller->diagnostics().visible_ui_text.find(
                L"繼承全域") != std::wstring::npos;
    }));
    CHECK(global_locale() == "ru");
    CHECK(channel_locale(CaptionChannel::lyrics) == "ru");

    // 字幕页保持原样：仍是五行显示策略，预览块仍在卡片下方。
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::captions, 2500, [&]() {
            const auto diag = controller->diagnostics();
            return diag.captions_preview_rect.bottom > 0 &&
                diag.visible_ui_text.find(L"缺譯策略") != std::wstring::npos &&
                diag.visible_ui_text.find(L"警頻字幕") != std::wstring::npos;
        }));
    const auto captions = controller->diagnostics();
    CHECK(captions.captions_card_rect.top <= captions.lyrics_selector_rect.top);
    CHECK(captions.captions_card_rect.bottom >=
          captions.police_selector_rect.bottom);
    CHECK(captions.captions_preview_rect.top >=
          captions.police_selector_rect.bottom);
    CHECK(captions.visible_ui_text.find(L"全域字幕語言") == std::wstring::npos);

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    CHECK(restarted->state().ui_language == UiLanguage::traditional_chinese);
    CHECK(restarted->state().subtitle_language_manual);
    CHECK(restarted->state().subtitle_language == "ru");
    CHECK(restarted->state().channel_languages[
        static_cast<std::size_t>(CaptionChannel::lyrics)] == "ru");
    CHECK(restarted->state().channel_languages[
        static_cast<std::size_t>(CaptionChannel::radio)].empty());
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(60);
}

// 语言页在自动模式下的有效字幕语言观察结果。
struct LanguagePageObservation {
    std::wstring visible_text;
    SettingsState state;
};

// 打开语言页并读取可见文案与当前状态：只经公开 SettingsController seam 驱动。
LanguagePageObservation observe_language_page(
    const std::wstring& config_name,
    const std::vector<ResourcePackSnapshot>& packs,
    const std::string& preferred_locale) {
    const std::filesystem::path config = test_config(config_name);
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [] { return std::vector<std::wstring>{L"zh-CN"}; };
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = [packs, preferred_locale]() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.packs = packs;
        snapshot.preferred_locale = preferred_locale;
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
        return LanguagePageObservation{};
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::languages, 2500, [&]() {
            const auto diag = controller->diagnostics();
            return diag.global_subtitle_selector_rect.right > 0 &&
                diag.visible_ui_text.find(L"全局字幕语言") != std::wstring::npos;
        }));
    LanguagePageObservation observation;
    observation.visible_text = controller->diagnostics().visible_ui_text;
    observation.state = controller->state();
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
    return observation;
}

// 自动模式的有效字幕语言：系统首选已装则首选，否则英语，都没有则空。
void test_global_language_effective_value_falls_back_to_english() {
    // 系统首选语言没有对应发行包、但已装可选英语包时，有效值是英语。
    const auto fallback = observe_language_page(
        L"language-english-fallback",
        {ResourcePackSnapshot{.locale = "en"}},
        std::string{});
    CHECK(fallback.visible_text.find(L"自动 (en)") != std::wstring::npos);
    // 四路通道继承全局时显示同一个有效值。
    CHECK(fallback.visible_text.find(L"继承全局 (en)") != std::wstring::npos);
    // 只显示有效值，不改写持久化的用户偏好。
    CHECK(!fallback.state.subtitle_language_manual);
    CHECK(fallback.state.subtitle_language.empty());

    // 系统首选未命中已装语言时同样回退英语。
    const auto unmatched = observe_language_page(
        L"language-english-unmatched",
        {ResourcePackSnapshot{.locale = "en"}},
        "ja");
    CHECK(unmatched.visible_text.find(L"自动 (en)") != std::wstring::npos);

    // 系统首选已装时优先使用系统首选。
    const auto preferred = observe_language_page(
        L"language-preferred-installed",
        {ResourcePackSnapshot{.locale = "en"}, ResourcePackSnapshot{.locale = "ja"}},
        "ja");
    CHECK(preferred.visible_text.find(L"自动 (ja)") != std::wstring::npos);

    // 失联占位包不可选：既不进已装清单，也不作为英语回退来源。
    const auto unselectable = observe_language_page(
        L"language-english-unselectable",
        {ResourcePackSnapshot{.locale = "en", .selectable = false},
         ResourcePackSnapshot{.locale = "ja"}},
        std::string{});
    CHECK(unselectable.visible_text.find(L"自动 (") == std::wstring::npos);
    CHECK(unselectable.visible_text.find(L"继承全局 (") == std::wstring::npos);
}

// 字幕页“恢复本页”只重置本页显示字段，不得清空语言页的全局与四路语言。
void test_captions_page_restore_keeps_language_settings() {
    const std::filesystem::path config = test_config(L"captions-restore-language");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [] { return std::vector<std::wstring>{L"zh-CN"}; };
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = []() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.packs.push_back(ResourcePackSnapshot{.locale = "ru"});
        snapshot.packs.push_back(ResourcePackSnapshot{.locale = "zh-Hans"});
        snapshot.preferred_locale = "zh-Hans";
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
    // 资源快照就绪后才允许交互选择字幕语言。
    CHECK(wait_until(2500, [&]() {
        return controller->resource_snapshot().availability ==
            ResourceServiceAvailability::ready;
    }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);

    // 语言页设值：全局手选 ru，歌词通道覆盖 ru，其余通道继承全局。
    CHECK(controller->set_global_subtitle_language("ru"));
    CHECK(controller->set_channel_language(CaptionChannel::lyrics, "ru"));
    CHECK(wait_until(2500, [&]() {
        const auto state = controller->state();
        return state.subtitle_language_manual &&
            state.subtitle_language == "ru" &&
            state.channel_languages[
                static_cast<std::size_t>(CaptionChannel::lyrics)] == "ru";
    }));

    // 字幕页改一个显示字段，再点“恢复本页”。
    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(controller->set_lyrics_mode(CaptionMode::original));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(ensure_settings_window(*controller, window, SettingsPage::captions));
    const RECT reset_rect = controller->diagnostics().reset_page_rect;
    CHECK(reset_rect.right > reset_rect.left);
    CHECK(click(window, reset_rect));
    CHECK(wait_until(2500, [&]() {
        const auto state = controller->state();
        return state.bilingual_order == BilingualOrder::translation_first &&
            state.lyrics_mode == CaptionMode::bilingual;
    }));

    // 语言页字段保持不变：字幕页恢复不跨页清空全局与四路语言。
    const auto state = controller->state();
    CHECK(state.subtitle_language_manual);
    CHECK(state.subtitle_language == "ru");
    CHECK(state.channel_languages[
        static_cast<std::size_t>(CaptionChannel::lyrics)] == "ru");
    CHECK(state.channel_languages[
        static_cast<std::size_t>(CaptionChannel::radio)].empty());
    CHECK(state.channel_languages[
        static_cast<std::size_t>(CaptionChannel::pedestrian)].empty());
    CHECK(state.channel_languages[
        static_cast<std::size_t>(CaptionChannel::police)].empty());

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 资源服务未就绪时无法确认语言包是否可用：两条入口都不得产生新选择，
// 已有的失联偏好仍保留在设置里。
void test_language_selection_refused_when_resources_not_ready() {
    const std::filesystem::path config = test_config(L"language-not-ready");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [] { return std::vector<std::wstring>{L"zh-CN"}; };
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = []() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::failed;
        snapshot.packs.push_back(ResourcePackSnapshot{.locale = "en"});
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
            ResourceServiceAvailability::failed;
    }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::languages, 2500, [&]() {
            return controller->diagnostics().global_subtitle_selector_rect.right > 0;
        }));

    // 公共入口：资源状态未就绪时拒绝新选择。
    CHECK(!controller->set_global_subtitle_language("en"));
    CHECK(!controller->set_channel_language(CaptionChannel::lyrics, "en"));

    // 真实 UI 入口：芯片点击同样不得产生新选择。
    const RECT global_rect =
        controller->diagnostics().global_subtitle_selector_rect;
    CHECK(click(window, global_rect));
    pump_messages(60);
    const RECT channel_rect =
        controller->diagnostics().channel_language_selector_rects[0];
    CHECK(click(window, channel_rect));
    pump_messages(60);

    const auto state = controller->state();
    CHECK(!state.subtitle_language_manual);
    CHECK(state.subtitle_language.empty());
    for (const auto channel : kCaptionChannels) {
        CHECK(state.channel_languages[
            static_cast<std::size_t>(channel)].empty());
    }
    const std::string saved = read_utf8(config);
    CHECK(saved.find("\"subtitle_language\": \"en\"") == std::string::npos);

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_resource_page_rects_and_list_requests() {
    std::mutex picker_mutex;
    std::vector<bool> picker_folders;
    HWND picker_window = nullptr;
    bool simulate_picker_focus_loss = true;
    bool picker_focus_loss_recorded = false;
    bool picker_focus_loss_kept_window = false;
    std::vector<std::wstring> picked_paths = {
        L"C:\\custom\\packs",
        L"C:\\offline\\pack.zip",
        L""};
    leonidaradio::settings::detail::configure_ui_test_picker(
        [&](bool folder) -> std::wstring {
            std::wstring path;
            HWND window_to_deactivate = nullptr;
            {
                std::lock_guard lock(picker_mutex);
                picker_folders.push_back(folder);
                if (!picked_paths.empty()) {
                    path = picked_paths.front();
                    picked_paths.erase(picked_paths.begin());
                }
                if (folder && simulate_picker_focus_loss) {
                    simulate_picker_focus_loss = false;
                    window_to_deactivate = picker_window;
                }
            }
            if (window_to_deactivate != nullptr) {
                (void)SendMessageW(
                    window_to_deactivate, WM_ACTIVATE, WA_INACTIVE, 0);
                (void)SendMessageW(
                    window_to_deactivate, WM_KILLFOCUS, 0, 0);
                std::lock_guard lock(picker_mutex);
                picker_focus_loss_kept_window =
                    IsWindowVisible(window_to_deactivate) != FALSE;
                picker_focus_loss_recorded = true;
            }
            return path;
        });
    struct PickerGuard {
        ~PickerGuard() {
            leonidaradio::settings::detail::configure_ui_test_picker({});
        }
    } picker_guard;
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-rects");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };

    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    bool publish = false;
    std::vector<ResourceRequest> baseline_requests;
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.status_message = L"资源服务就绪";
        if (publish) {
            snapshot.packs.push_back({
                .locale = "zh-CN",
                .version = "1.3.0",
                .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
                .size_bytes = 1048576,
                .updated_at = L"2026-12-24 10:00",
                .coverage = L"96%",
                .external_readonly = false,
                .selected = true,
            });
            snapshot.packs.push_back({
                .locale = "zh-CN",
                .version = "1.4.2",
                .path = L"D:\\external\\zh-CN-v142",
                .size_bytes = 2097152,
                .updated_at = L"2026-12-28 12:00",
                .coverage = L"88%",
                .external_readonly = true,
                .selected = false,
            });
        }
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    {
        std::lock_guard lock(picker_mutex);
        picker_window = window;
    }
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 1500, [&]() {
        const auto diag = controller->diagnostics();
        const RECT action0 = rect_at(diag, 0);
        const RECT action1 = rect_at(diag, 1);
        const RECT action2 = rect_at(diag, 2);
        const RECT action3 = rect_at(diag, 3);
        return diag.page == SettingsPage::resources &&
               !IsRectEmpty(&diag.resource_list_rect) &&
               !IsRectEmpty(&action0) &&
               !IsRectEmpty(&action1) &&
               !IsRectEmpty(&action2) &&
               !IsRectEmpty(&action3);
    }));
    {
        const auto diag = controller->diagnostics();
        const LONG right = diag.resource_list_rect.right;
        CHECK(rect_at(diag, 0).right <= right);
        CHECK(rect_at(diag, 1).right <= right);
        CHECK(rect_at(diag, 2).right <= right);
        CHECK(rect_at(diag, 3).right <= right);
    }
    {
        std::lock_guard lock(service_mutex);
        publish = true;
    }
    CHECK(controller->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return !diag.resources.task.running &&
               diag.resources.packs.size() == 2 &&
               diag.resources.task.accepted_count == 1;
    }));
    const auto ready = controller->diagnostics();
    CHECK(ready.resources.packs[0].locale == "zh-CN");
    CHECK(ready.resources.packs[1].locale == "zh-CN");
    CHECK(ready.resources.packs[0].path != ready.resources.packs[1].path);
    CHECK(ready.resources.packs[1].external_readonly);
    CHECK(!IsRectEmpty(&ready.resource_list_rect));
    CHECK(!IsRectEmpty(&ready.startup_update_check_rect));
    CHECK(!ready.state.startup_update_check);
    CHECK(click_resource_action(
        *controller, window, ready.startup_update_check_rect));
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().state.startup_update_check;
    }));
    SettingsState persisted_startup_check;
    CHECK(load_settings_file(options.config_path, persisted_startup_check) ==
          LoadStatus::loaded);
    CHECK(persisted_startup_check.startup_update_check);
    CHECK(click_resource_action(
        *controller, window, ready.startup_update_check_rect));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().state.startup_update_check;
    }));
    {
        std::lock_guard lock(service_mutex);
        baseline_requests = requests;
    }

    auto wait_for_request = [&](std::size_t count, ResourceRequestKind kind,
                                const std::wstring& path, const std::string& locale) {
        return wait_until(2000, [&]() {
            std::lock_guard lock(service_mutex);
            if (requests.size() != baseline_requests.size() + count) {
                return false;
            }
            const auto& request = requests.back();
            return request.kind == kind &&
                   request.request_path == path &&
                   request.locale == locale;
        });
    };

    CHECK(click_resource_action(*controller, window, rect_at(ready, 0)));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 1 && picker_folders[0] &&
               picker_focus_loss_recorded;
    }));
    {
        std::lock_guard lock(picker_mutex);
        CHECK(picker_focus_loss_kept_window);
    }
    CHECK(controller->diagnostics().open);
    CHECK(IsWindowVisible(window) != FALSE);
    CHECK(wait_for_request(1, ResourceRequestKind::select_directory,
                           L"C:\\custom\\packs", ""));
    CHECK(click_resource_action(*controller, window, rect_at(ready, 1)));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 2 && !picker_folders[1];
    }));
    CHECK(wait_for_request(2, ResourceRequestKind::import_archive,
                           L"C:\\offline\\pack.zip", ""));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        publish = false;
    }
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        publish = true;
    }
    CHECK(controller->diagnostics().resources.packs.size() == 2);
    const RECT second_row{
        ready.resource_list_rect.left,
        ready.resource_list_rect.top + 62,
        ready.resource_list_rect.right,
        ready.resource_list_rect.top + 120};
    CHECK(click_resource_action(*controller, window, second_row));
    pump_messages(20);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_for_request(3, ResourceRequestKind::select_pack,
                           L"D:\\external\\zh-CN-v142", "zh-CN"));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    CHECK(click_resource_action(*controller, window, rect_at(ready, 3)));
    CHECK(wait_for_request(4, ResourceRequestKind::unlink_external,
                           L"D:\\external\\zh-CN-v142", "zh-CN"));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    pump_messages(40);
    const ResourceTaskSnapshot before_cancel =
        controller->diagnostics().resources.task;
    CHECK(click_resource_action(*controller, window, rect_at(ready, 0)));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 3 && picker_folders[2];
    }));
    pump_messages(60);
    const ResourceTaskSnapshot after_cancel =
        controller->diagnostics().resources.task;
    CHECK(after_cancel.accepted_count == before_cancel.accepted_count);
    CHECK(after_cancel.completed_count == before_cancel.completed_count);
    CHECK(after_cancel.duplicate_rejected_count ==
          before_cancel.duplicate_rejected_count);
    CHECK(after_cancel.stop_rejected_count == before_cancel.stop_rejected_count);
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == baseline_requests.size() + 4);
    }
    CHECK(!controller->request_resource(
        {ResourceRequestKind::select_directory, L"", ""}));
    CHECK(!controller->request_resource(
        {ResourceRequestKind::import_archive, L"", ""}));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == baseline_requests.size() + 4);
    }
    CHECK(controller->diagnostics().resources.task.accepted_count >= 4);
    CHECK(controller->diagnostics().resources.task.duplicate_rejected_count == 0);
    {
        std::lock_guard lock(picker_mutex);
        CHECK(picker_folders.size() == 3);
        if (picker_folders.size() == 3) {
            CHECK(picker_folders[0]);
            CHECK(!picker_folders[1]);
            CHECK(picker_folders[2]);
        }
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
    (void)picker_guard;
}

void test_resource_list_pages_reach_every_pack_by_path() {
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-pagination");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.selected_locale = "zh-CN";
        snapshot.status_message.clear();
        for (std::size_t index = 0; index < 13; ++index) {
            snapshot.packs.push_back({
                .locale = "zh-CN",
                .version = std::to_string(index + 1),
                .path = L"P" + std::to_wstring(index),
                .size_bytes = 1048576,
                .updated_at = L"2026-12-28 00:00",
                .coverage = L"90%",
                .external_readonly = false,
                .selected = index == 0,
            });
        }
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 1500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.page == SettingsPage::resources &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               diag.resources.packs.size() == 13 &&
               !IsRectEmpty(&diag.resource_list_rect);
    }));
    const auto ready = controller->diagnostics();
    CHECK(ready.resources.packs[10].locale == "zh-CN");
    CHECK(ready.resources.packs[12].locale == "zh-CN");
    CHECK(ready.resources.packs[10].path != ready.resources.packs[12].path);

    auto scroll = [&](int delta) {
        if (!ensure_settings_window(
                *controller, window, SettingsPage::resources)) {
            return false;
        }
        const bool sent = send_mouse_message(
            window,
            WM_MOUSEWHEEL,
            MAKEWPARAM(0, static_cast<WORD>(delta)),
            MAKELPARAM(0, 0));
        pump_messages(20);
        return sent;
    };
    auto wait_for_request = [&](std::size_t count) {
        return wait_until(2000, [&]() {
            std::lock_guard lock(service_mutex);
            return requests.size() == count &&
                   !controller->diagnostics().resources.task.running;
        });
    };
    auto request_path = [&](std::size_t index) {
        std::lock_guard lock(service_mutex);
        return index < requests.size() ? requests[index].request_path : std::wstring{};
    };
    auto click_row = [&](std::size_t row) {
        if (!ensure_settings_window(
                *controller, window, SettingsPage::resources)) {
            return false;
        }
        const auto diag = controller->diagnostics();
        const RECT list = diag.resource_list_rect;
        const bool clicked = click_resource_point(
            *controller,
            window,
            (list.left + list.right) / 2,
            list.top + static_cast<LONG>(row * 58) + 29);
        pump_messages(20);
        return clicked;
    };

    CHECK(scroll(-WHEEL_DELTA));
    CHECK(scroll(-WHEEL_DELTA));
    CHECK(scroll(-WHEEL_DELTA));
    CHECK(click_row(2));
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_for_request(1));
    CHECK(request_path(0) == L"P12");

    const RECT list = controller->diagnostics().resource_list_rect;
    CHECK(click_resource_point(
        *controller, window, (list.left + list.right) / 2, list.bottom - 1));
    pump_messages(20);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_for_request(2));
    CHECK(request_path(1) == L"P12");

    CHECK(scroll(WHEEL_DELTA));
    CHECK(click_row(4));
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_for_request(3));
    CHECK(request_path(2) == L"P9");
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 3);
        for (const auto& request : requests) {
            CHECK(request.kind == ResourceRequestKind::select_pack);
            CHECK(request.locale == "zh-CN");
        }
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_resource_failure_retry_preserves_packs_and_guards_running() {
    std::mutex picker_mutex;
    std::vector<bool> picker_folders;
    std::vector<std::wstring> picked_paths = {
        L"C:\\retry-one",
        L"C:\\retry-two",
        L"C:\\offline\\fail.zip",
        L"C:\\offline\\retry.zip",
        L"C:\\blocked-retry"};
    leonidaradio::settings::detail::configure_ui_test_picker(
        [&](bool folder) -> std::wstring {
            std::lock_guard lock(picker_mutex);
            picker_folders.push_back(folder);
            if (picked_paths.empty()) {
                return {};
            }
            const std::wstring path = picked_paths.front();
            picked_paths.erase(picked_paths.begin());
            return path;
        });
    struct PickerGuard {
        ~PickerGuard() {
            leonidaradio::settings::detail::configure_ui_test_picker({});
        }
    } picker_guard;

    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    std::atomic<bool> fail_next{false};
    std::atomic<bool> fail_this_result{false};
    std::atomic<bool> block_next_submit{false};
    std::atomic<bool> submit_entered{false};
    std::atomic<bool> release_submit{false};

    ResourceSnapshot ready_snapshot;
    ready_snapshot.availability = ResourceServiceAvailability::ready;
    ready_snapshot.selected_locale = "zh-CN";
    ready_snapshot.status_message.clear();
    ready_snapshot.packs.push_back({
        .locale = "zh-CN",
        .version = "1.3.0",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-24 10:00",
        .coverage = L"96%",
        .external_readonly = false,
        .selected = true,
    });
    ready_snapshot.packs.push_back({
        .locale = "zh-CN",
        .version = "1.4.2",
        .path = L"D:\\external\\zh-CN-v142",
        .size_bytes = 2097152,
        .updated_at = L"2026-12-28 12:00",
        .coverage = L"88%",
        .external_readonly = true,
        .selected = false,
    });

    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-failure-retry");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        const bool block = block_next_submit.exchange(false);
        if (fail_next.exchange(false)) {
            fail_this_result.store(true);
        }
        {
            std::lock_guard lock(service_mutex);
            requests.push_back(request);
        }
        if (block) {
            submit_entered.store(true);
            while (!release_submit.load()) {
                Sleep(2);
            }
        }
    };
    options.resource_port.snapshot = [&]() {
        if (fail_this_result.exchange(false)) {
            ResourceSnapshot failed;
            failed.availability = ResourceServiceAvailability::failed;
            failed.status_message = L"磁盘扫描失败";
            return failed;
        }
        return ready_snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 1500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.page == SettingsPage::resources &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               diag.resources.packs.size() == 2 &&
               !IsRectEmpty(&diag.resource_list_rect);
    }));
    const auto ready = controller->diagnostics();

    auto request_count = [&]() -> std::size_t {
        std::lock_guard lock(service_mutex);
        return requests.size();
    };
    auto request_snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return requests;
    };
    auto picker_count = [&]() -> std::size_t {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size();
    };

    fail_next.store(true);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 0)));
    CHECK(wait_until(2000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return resources.availability == ResourceServiceAvailability::failed &&
               !resources.task.running && resources.task.failed_count == 1 &&
               request_count() == 1 && picker_count() == 1;
    }));
    {
        const auto failed = controller->diagnostics().resources;
        CHECK(failed.packs.size() == 2);
        CHECK(failed.selected_locale.has_value());
        if (failed.selected_locale.has_value()) {
            CHECK(*failed.selected_locale == "zh-CN");
        }
        CHECK(failed.packs[1].path == L"D:\\external\\zh-CN-v142");
        CHECK(failed.task.last_error == L"磁盘扫描失败");
    }

    CHECK(click_resource_action(*controller, window, rect_at(ready, 0)));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.availability == ResourceServiceAvailability::ready &&
               !diag.resources.task.running &&
               diag.resources.task.accepted_count == 2 &&
               diag.resources.task.completed_count == 2 &&
               diag.resources.task.failed_count == 1 &&
               request_count() == 2 && picker_count() == 2;
    }));

    fail_next.store(true);
    const RECT second_row{
        ready.resource_list_rect.left,
        ready.resource_list_rect.top + 62,
        ready.resource_list_rect.right,
        ready.resource_list_rect.top + 120};
    CHECK(click_resource_action(*controller, window, second_row));
    pump_messages(20);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_until(2000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return resources.availability == ResourceServiceAvailability::failed &&
               !resources.task.running && resources.task.failed_count == 2 &&
               request_count() == 3;
    }));
    {
        const auto failed = controller->diagnostics().resources;
        CHECK(failed.packs.size() == 2);
        CHECK(failed.selected_locale.has_value());
        if (failed.selected_locale.has_value()) {
            CHECK(*failed.selected_locale == "zh-CN");
        }
    }
    CHECK(click_resource_action(*controller, window, rect_at(ready, 3)));
    CHECK(wait_until(2000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return resources.availability == ResourceServiceAvailability::ready &&
               !resources.task.running && request_count() == 4;
    }));

    fail_next.store(true);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 1)));
    CHECK(wait_until(2000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return resources.availability == ResourceServiceAvailability::failed &&
               !resources.task.running && resources.task.failed_count == 3 &&
               request_count() == 5 && picker_count() == 3;
    }));
    {
        const auto failed = controller->diagnostics().resources;
        CHECK(failed.packs.size() == 2);
        CHECK(failed.selected_locale.has_value());
    }
    CHECK(click_resource_action(*controller, window, rect_at(ready, 1)));
    CHECK(wait_until(2000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return resources.availability == ResourceServiceAvailability::ready &&
               !resources.task.running && request_count() == 6 && picker_count() == 4;
    }));

    block_next_submit.store(true);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 0)));
    CHECK(wait_until(2000, [&]() { return submit_entered.load(); }));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().resources.task.running &&
               request_count() == 7 && picker_count() == 5;
    }));
    CHECK(click_resource_action(*controller, window, rect_at(ready, 1)));
    pump_messages(120);
    CHECK(request_count() == 7);
    CHECK(picker_count() == 5);
    CHECK(controller->diagnostics().resources.task.duplicate_rejected_count == 0);
    release_submit.store(true);
    CHECK(wait_until(2000, [&]() {
        const auto task = controller->diagnostics().resources.task;
        return !task.running && task.accepted_count == 7 &&
               task.completed_count == 7 && task.failed_count == 3 &&
               task.duplicate_rejected_count == 0 && task.stop_rejected_count == 0;
    }));
    {
        const auto recorded = request_snapshot();
        CHECK(recorded.size() == 7);
        if (recorded.size() == 7) {
            CHECK(recorded[0].kind == ResourceRequestKind::select_directory);
            CHECK(recorded[0].request_path == L"C:\\retry-one");
            CHECK(recorded[1].kind == ResourceRequestKind::select_directory);
            CHECK(recorded[1].request_path == L"C:\\retry-two");
            CHECK(recorded[2].kind == ResourceRequestKind::select_pack);
            CHECK(recorded[2].request_path == L"D:\\external\\zh-CN-v142");
            CHECK(recorded[2].locale == "zh-CN");
            CHECK(recorded[3].kind == ResourceRequestKind::unlink_external);
            CHECK(recorded[3].request_path == L"D:\\external\\zh-CN-v142");
            CHECK(recorded[4].kind == ResourceRequestKind::import_archive);
            CHECK(recorded[4].request_path == L"C:\\offline\\fail.zip");
            CHECK(recorded[5].kind == ResourceRequestKind::import_archive);
            CHECK(recorded[5].request_path == L"C:\\offline\\retry.zip");
            CHECK(recorded[6].kind == ResourceRequestKind::select_directory);
            CHECK(recorded[6].request_path == L"C:\\blocked-retry");
        }
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
    (void)picker_guard;
}

void test_resource_page_keeps_unavailable_actions_closed() {
    for (const bool configured : {false, true}) {
        std::mutex picker_mutex;
        int picker_calls = 0;
        leonidaradio::settings::detail::configure_ui_test_picker(
            [&](bool) -> std::wstring {
                std::lock_guard lock(picker_mutex);
                ++picker_calls;
                return L"C:\\unexpected";
            });
        struct PickerGuard {
            ~PickerGuard() {
                leonidaradio::settings::detail::configure_ui_test_picker({});
            }
        } picker_guard;
        std::atomic<int> submit_calls{0};
        SettingsOptions options;
        options.config_path = test_config(
            configured ? L"ui-resource-configured-unavailable" : L"ui-resource-unconfigured");
        options.font_path = font_path();
        options.register_hotkey = false;
        options.hud_port.apply =
            [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
        if (configured) {
            options.resource_port.submit = [&](const ResourceRequest&) {
                submit_calls.fetch_add(1, std::memory_order_acq_rel);
            };
            options.resource_port.snapshot = []() {
                ResourceSnapshot snapshot;
                snapshot.availability = ResourceServiceAvailability::unavailable;
                snapshot.status_message = L"资源服务当前不可用";
                return snapshot;
            };
        }
        std::unique_ptr<SettingsController> controller;
        CHECK(SettingsController::start(options, controller));
        if (!controller) {
            continue;
        }
        CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
        const HWND window = own_settings_window();
        CHECK(window != nullptr);
        open_settings_window(*controller);
        CHECK(controller->select_page(SettingsPage::resources));
        CHECK(wait_for_settings_window(
            *controller, window, SettingsPage::resources, 1500, [&]() {
            const auto diag = controller->diagnostics();
            return diag.page == SettingsPage::resources &&
                   diag.resources.availability == ResourceServiceAvailability::unavailable &&
                   !IsRectEmpty(&diag.resource_action_rects[0]);
        }));
        const auto unavailable = controller->diagnostics();
        CHECK(click_resource_action(*controller, window, rect_at(unavailable, 0)));
        pump_messages(120);
        {
            std::lock_guard lock(picker_mutex);
            CHECK(picker_calls == 0);
        }
        CHECK(submit_calls.load() == 0);
        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        pump_messages(60);
        (void)picker_guard;
    }
}

struct ExpectedResourceUiText {
    std::array<std::wstring_view, 4> actions;
    std::array<std::wstring_view, 4> update_actions;
    std::array<std::wstring_view, 4> guidance_actions;
    std::wstring_view resources_nav;
    std::wstring_view resources_description;
    std::wstring_view processing;
    std::wstring_view ready;
    std::wstring_view request_failed;
    std::wstring_view snapshot_failed;
    std::wstring_view unavailable;
    std::wstring_view empty_list;
    std::wstring_view coverage_label;
    std::wstring_view external_readonly;
    std::wstring_view folder_dialog_title;
    std::wstring_view archive_dialog_title;
    std::wstring_view zip_filter_label;
    std::wstring_view guidance_title;
    std::wstring_view guidance_body;
    std::wstring_view guidance_deferred_title;
    std::wstring_view guidance_deferred_body;
    std::wstring_view download_url_label;
    std::wstring_view download_opened;
    std::wstring_view download_failed;
    std::wstring_view plugin_download_opened;
    std::wstring_view plugin_download_failed;
    std::wstring_view download_progress;
    std::wstring_view download_stage_index;
    std::wstring_view download_stage_install;
    std::wstring_view download_retry;
    std::wstring_view startup_update_check_label;
};

void check_resource_ui_text(
    std::wstring_view actual,
    std::wstring_view expected,
    const char* language,
    const char* field,
    int line) {
    if (actual != expected) {
        std::fprintf(
            stderr,
            "CHECK failed at line %d: %s.%s\r\n",
            line,
            language,
            field);
        ++failures;
    }
}

// 资源缺失时的引导快照：服务可用、发现已结束、没有任何可用语言包。
ResourceSnapshot missing_resource_snapshot() {
    ResourceSnapshot snapshot;
    snapshot.availability = ResourceServiceAvailability::ready;
    snapshot.discovery_completed = true;
    snapshot.discovery.stage = ResourceDiscoveryStage::missing;
    // 管理器会保留指向已消失目录的失效占位；它不应再遮蔽缺库引导。
    snapshot.packs.push_back(ResourcePackSnapshot{
        .locale = "",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\disappeared-placeholder",
    });
    snapshot.guidance.download_url =
        L"https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.4.2";
    snapshot.guidance.allow_select_directory = true;
    snapshot.guidance.allow_offline_import = true;
    snapshot.guidance.allow_later = true;
    return snapshot;
}

// 阶段标记：一旦复现卡死，最后一条 DIAG 与公开诊断快照即可定位阶段。
void dump_guidance_diagnostics(
    const SettingsController& controller,
    const char* stage) {
    const auto diag = controller.diagnostics();
    std::fprintf(
        stderr,
        "DIAG stage=%s revision=%llu visible=%d active=%d deferred=%d status=%ls\r\n",
        stage,
        static_cast<unsigned long long>(diag.state_revision),
        diag.resource_guidance_visible ? 1 : 0,
        diag.resource_guidance_active ? 1 : 0,
        diag.resource_guidance_deferred ? 1 : 0,
        diag.resource_guidance_status.c_str());
}

// 阶段标记：一旦复现卡死，最后一条 DIAG 与公开诊断快照即可定位阶段。
void dump_guidance_diagnostics(
    const SettingsController& controller,
    HWND window,
    const char* stage) {
    dump_guidance_diagnostics(controller, stage);
    dump_window_state(stage, window, &controller);
}

// 缺失引导提供下载官方资源、选择目录、导入 ZIP 与稍后设置四项；
// 稍后设置只跳过本会话，重新启动后仍会再次引导。
void test_resource_guidance_offers_download_and_later() {
    std::mutex service_mutex;
    std::vector<std::wstring> opened_urls;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot snapshot = missing_resource_snapshot();
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-guidance");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return snapshot;
    };
    options.open_url = [&](const std::wstring& url) {
        std::lock_guard lock(service_mutex);
        opened_urls.push_back(url);
        return true;
    };
    std::mutex picker_mutex;
    std::vector<std::wstring> picked_paths = {L"C:\\custom\\packs", L"C:\\offline\\pack.zip"};
    leonidaradio::settings::detail::configure_ui_test_picker(
        [&](bool) -> std::wstring {
            std::lock_guard lock(picker_mutex);
            if (picked_paths.empty()) {
                return {};
            }
            std::wstring path = picked_paths.front();
            picked_paths.erase(picked_paths.begin());
            return path;
        });
    struct PickerGuard {
        ~PickerGuard() {
            leonidaradio::settings::detail::configure_ui_test_picker({});
        }
    } picker_guard;

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resource_guidance_visible && diag.resource_guidance_active &&
            !diag.resource_guidance_deferred &&
            !diag.resources.packs.empty() &&
            diag.resources.discovery.stage == ResourceDiscoveryStage::missing;
    }));

    // 下载官方资源：必须进入真实在线服务流程（提交一次资源请求），
    // 不能只打开发行网页。断言只用请求计数，基线实现（只打开网页）
    // 在同一份测试下会真实失败。
    dump_guidance_diagnostics(*controller, window, "before-download-click");
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(opened_urls.empty());
    }

    // 选择目录与导入 ZIP 沿用既有 picker 与资源服务请求。
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 1)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 2 &&
            !controller->diagnostics().resources.task.running;
    }));
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 2)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 3 &&
            !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 3);
        if (requests.size() == 3) {
            CHECK(requests[1].kind == ResourceRequestKind::select_directory);
            CHECK(requests[1].request_path == L"C:\\custom\\packs");
            CHECK(requests[2].kind == ResourceRequestKind::import_archive);
            CHECK(requests[2].request_path == L"C:\\offline\\pack.zip");
        }
    }

    // 稍后设置：只在本会话跳过引导。
    dump_guidance_diagnostics(*controller, window, "before-later-click");
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 3)));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resource_guidance_deferred && !diag.resource_guidance_active;
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    // 重新启动（新的控制器实例）后仍缺少资源，引导必须再次出现。
    std::fprintf(stderr, "DIAG stage=restart-controller-start\r\n");
    dump_guidance_diagnostics(*controller, window, "before-restart-controller");
    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return restarted->diagnostics().running; }));
    const HWND restarted_window = own_settings_window();
    open_settings_window(*restarted);
    CHECK(restarted->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *restarted, restarted_window, SettingsPage::resources, 2500, [&]() {
        const auto diag = restarted->diagnostics();
        return diag.resource_guidance_visible && diag.resource_guidance_active &&
            !diag.resource_guidance_deferred;
    }));
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(60);
}

// 失效占位快照：发现已结束但没有可用语言包，管理器仍保留若干指向已消失
// 目录的占位行。占位行保留 locale 与 path，便于观察列表选择是否被改写。
ResourceSnapshot stale_placeholder_resource_snapshot() {
    ResourceSnapshot snapshot;
    snapshot.availability = ResourceServiceAvailability::ready;
    snapshot.discovery_completed = true;
    snapshot.discovery.stage = ResourceDiscoveryStage::missing;
    static const char* locales[] = {
        "zh-Hans", "en-US", "zh-Hant", "ja-JP", "ko-KR", "fr-FR"};
    for (std::size_t index = 0; index < 6; ++index) {
        snapshot.packs.push_back(ResourcePackSnapshot{
            .locale = locales[index],
            .version = "1.4.2",
            .path = L"C:\\mods\\LeonidaRadio\\resources\\gone-" +
                std::to_wstring(index),
            .size_bytes = 1048576,
            .updated_at = L"2026-12-29 00:00",
            .coverage = L"90%",
            .external_readonly = false,
            .selected = false,
        });
    }
    snapshot.guidance.download_url =
        L"https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.4.2";
    snapshot.guidance.allow_select_directory = true;
    snapshot.guidance.allow_offline_import = true;
    snapshot.guidance.allow_later = true;
    return snapshot;
}

// 缺库引导卡片必须独占资源列表区域：卡片可见时不能再画出语言包行与分页
// 指示，列表区域的点击也不得改写当前选中的语言包行。
void test_resource_guidance_card_replaces_resource_list() {
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot snapshot = stale_placeholder_resource_snapshot();
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-guidance-list");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    // 引导可见之后至少有一次真实绘制，观测值才代表引导状态下的绘制结果。
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 3000, [&]() {
            const auto diag = controller->diagnostics();
            return diag.resource_guidance_visible &&
                diag.resources.packs.size() == 6 &&
                diag.resource_list_guidance_paint_count >= 1;
        }));

    const auto painted = controller->diagnostics();
    std::fprintf(
        stderr,
        "DIAG stage=guidance-list-paint paints=%llu guidance_paints=%llu rows=%zu pagination=%d\r\n",
        static_cast<unsigned long long>(painted.resource_page_paint_count),
        static_cast<unsigned long long>(painted.resource_list_guidance_paint_count),
        painted.resource_list_rows_drawn,
        painted.resource_list_pagination_drawn ? 1 : 0);
    // 引导卡片正文与路径文字都在列表区域内，行与分页不能再压上来。
    CHECK(painted.resource_list_rows_drawn == 0);
    CHECK(!painted.resource_list_pagination_drawn);

    // 稍后设置之后列表区域依然不可选：点击列表不能改写当前选中的语言包行。
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 3)));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resource_guidance_deferred && !diag.resource_guidance_active;
    }));
    const RECT list = controller->diagnostics().resource_list_rect;
    CHECK(click_resource_point(
        *controller,
        window,
        (list.left + list.right) / 2,
        list.top + static_cast<LONG>(58) + 29));
    pump_messages(20);
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 2)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1 &&
            !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 1);
        CHECK(requests[0].kind == ResourceRequestKind::select_pack);
        // 列表点击被抑制，选择仍停在此前的第一行。
        CHECK(requests[0].locale == "zh-Hans");
        CHECK(requests[0].request_path ==
            L"C:\\mods\\LeonidaRadio\\resources\\gone-0");
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 对照场景：没有引导卡片时，绘制器必须照常画出语言包行与分页指示，
// 证明上一条观测报告的是真实绘制结果而不是恒零。
void test_resource_list_rows_drawn_without_guidance() {
    std::mutex service_mutex;
    ResourceSnapshot snapshot;
    snapshot.availability = ResourceServiceAvailability::ready;
    snapshot.discovery_completed = true;
    snapshot.discovery.stage = ResourceDiscoveryStage::completed;
    snapshot.selected_locale = "zh-Hans";
    for (std::size_t index = 0; index < 13; ++index) {
        snapshot.packs.push_back(ResourcePackSnapshot{
            .locale = "zh-Hans",
            .version = std::to_string(index + 1),
            .path = L"P" + std::to_wstring(index),
            .size_bytes = 1048576,
            .updated_at = L"2026-12-29 00:00",
            .coverage = L"90%",
            .external_readonly = false,
            .selected = index == 0,
        });
    }
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-rows-without-guidance");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest&) {};
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 3000, [&]() {
            const auto diag = controller->diagnostics();
            return !diag.resource_guidance_visible &&
                diag.resources.packs.size() == 13 &&
                diag.resource_page_paint_count >= 1 &&
                diag.resource_list_rows_drawn == 5;
        }));

    const auto painted = controller->diagnostics();
    std::fprintf(
        stderr,
        "DIAG stage=list-without-guidance paints=%llu guidance_paints=%llu rows=%zu pagination=%d\r\n",
        static_cast<unsigned long long>(painted.resource_page_paint_count),
        static_cast<unsigned long long>(painted.resource_list_guidance_paint_count),
        painted.resource_list_rows_drawn,
        painted.resource_list_pagination_drawn ? 1 : 0);
    CHECK(painted.resource_list_guidance_paint_count == 0);
    CHECK(painted.resource_list_rows_drawn == 5);
    CHECK(painted.resource_list_pagination_drawn);

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 正常资源页（无引导卡片）点击新版 ZIP 后，打开失败必须在生产绘制中可见，
// 再次点击同一按钮重试成功后清除该失败反馈。
void test_plugin_update_download_open_failure_and_retry_visible() {
    std::mutex service_mutex;
    std::vector<std::wstring> opened_urls;
    ResourceSnapshot snapshot;
    snapshot.availability = ResourceServiceAvailability::ready;
    snapshot.discovery_completed = true;
    snapshot.discovery.stage = ResourceDiscoveryStage::completed;
    snapshot.selected_locale = "zh-Hans";
    snapshot.packs.push_back(ResourcePackSnapshot{
        .locale = "zh-Hans",
        .version = "1",
        .path = L"P0",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-29 00:00",
        .coverage = L"90%",
        .external_readonly = false,
        .selected = true,
    });
    SettingsOptions options;
    options.config_path = test_config(L"ui-plugin-update-download-open");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.plugin_version = "0.1.0";
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return snapshot;
    };
    options.fetch_plugin_release = [](const std::atomic<bool>&) {
        SettingsOptions::PluginUpdateResponse response;
        response.transport_ok = true;
        response.latest_tag = "v0.2.0";
        response.releases_url =
            L"https://github.com/qiufengwentian/LeonidaRadio/releases/download/v0.2.0/LeonidaRadio-0.2.0-windows-x64.zip";
        return response;
    };
    std::atomic<bool> open_should_succeed{false};
    options.open_url = [&](const std::wstring& url) {
        std::lock_guard lock(service_mutex);
        opened_urls.push_back(url);
        return open_should_succeed.load(std::memory_order_acquire);
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 3000, [&]() {
            const auto diag = controller->diagnostics();
            return !diag.resource_guidance_visible &&
                diag.resource_list_rows_drawn == 1 &&
                diag.resource_page_paint_count >= 1;
        }));
    CHECK(controller->check_plugin_update());
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().plugin_update.state ==
            SettingsDiagnostics::PluginUpdateState::update_available;
    }));
    const RECT plugin_rect = controller->diagnostics().plugin_update_rect;
    CHECK(plugin_rect.right > plugin_rect.left && plugin_rect.bottom > plugin_rect.top);

    std::size_t expected_open_attempts = 0;
    for (const UiLanguage language : {UiLanguage::simplify_chinese,
             UiLanguage::traditional_chinese, UiLanguage::english}) {
        const auto text = leonidaradio::settings::detail::resource_ui_text(language);
        CHECK(controller->set_ui_language(language));
        CHECK(wait_until(2500, [&]() {
            return controller->diagnostics().visible_ui_text.find(
                text.startup_update_check_label) != std::wstring::npos;
        }));
        const auto ink_disjoint = [&]() {
            const auto diag = controller->diagnostics();
            const auto& t = diag.resource_title_ink;
            const auto& a = diag.resource_description_ink;
            const auto& b = diag.plugin_update_ink;
            const auto disjoint = [](const SettingsDiagnostics::InkBBox& x,
                                     const SettingsDiagnostics::InkBBox& y) {
                return x.left >= y.right || x.right <= y.left ||
                    x.top >= y.bottom || x.bottom <= y.top;
            };
            const auto& r = diag.plugin_update_rect;
            return t.right > t.left && a.right > a.left &&
                b.right > b.left && b.bottom > b.top &&
                disjoint(b, t) && disjoint(b, a) &&
                b.left >= r.left + 12.0 && b.right <= r.right - 12.0 &&
                b.bottom <= r.bottom;
        };

        open_should_succeed.store(false, std::memory_order_release);
        CHECK(click_resource_point(*controller, window,
            (plugin_rect.left + plugin_rect.right) / 2,
            (plugin_rect.top + plugin_rect.bottom) / 2));
        const std::wstring expected_failure(text.plugin_download_failed);
        CHECK(wait_until(2500, [&]() {
            return controller->diagnostics().visible_ui_text.find(expected_failure) !=
                std::wstring::npos;
        }));
        CHECK(ink_disjoint());
        expected_open_attempts += 1;
        {
            std::lock_guard lock(service_mutex);
            CHECK(opened_urls.size() == expected_open_attempts);
        }

        open_should_succeed.store(true, std::memory_order_release);
        CHECK(click_resource_point(*controller, window,
            (plugin_rect.left + plugin_rect.right) / 2,
            (plugin_rect.top + plugin_rect.bottom) / 2));
        CHECK(wait_until(2500, [&]() {
            const auto diag = controller->diagnostics();
            return diag.visible_ui_text.find(expected_failure) == std::wstring::npos &&
                diag.visible_ui_text.find(text.plugin_download_opened) !=
                    std::wstring::npos;
        }));
        CHECK(ink_disjoint());
        expected_open_attempts += 1;
        {
            std::lock_guard lock(service_mutex);
            CHECK(opened_urls.size() == expected_open_attempts);
        }
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 下载失败必须可见：失败原因来自资源服务快照（受控源失败），
// 引导卡片必须显示原因，同一入口可以重试。
void test_resource_guidance_download_failure_is_visible() {
    std::mutex service_mutex;
    std::vector<std::wstring> opened_urls;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot snapshot = missing_resource_snapshot();
    // 下载进行中：点击引导按钮后任务保持运行中。
    snapshot.download.stage = ResourceDownloadStage::downloading_pack;
    snapshot.download.running = true;
    snapshot.download.locale = "es-419";
    snapshot.download.received_bytes = 512;
    snapshot.download.expected_bytes = 4096;
    std::atomic<bool> failed{false};
    std::function<void()> wake;
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-guidance-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        ResourceSnapshot view = snapshot;
        if (failed.load(std::memory_order_acquire)) {
            view.download.running = false;
            view.download.stage = ResourceDownloadStage::failed;
            view.download.failure_reason = L"网络请求失败。";
            view.download.retry_available = true;
            view.status_message = L"网络请求失败。";
            view.task.last_error = L"网络请求失败。";
        }
        return view;
    };
    options.resource_port.observe = [&](std::function<void()> callback) {
        wake = std::move(callback);
        // 观察者租约：设置侧持有租约期间回调保持有效，租约析构后释放。
        return ResourceObserverLease(std::make_shared<char>('o'));
    };
    options.open_url = [&](const std::wstring& url) {
        std::lock_guard lock(service_mutex);
        opened_urls.push_back(url);
        return false;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2500, [&]() {
        return controller->diagnostics().resource_guidance_active;
    }));

    // 点击引导下载按钮：进入真实在线流程，任务保持运行中。
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(opened_urls.empty());
    }

    // 受控源失败：失败原因必须可见。
    failed.store(true, std::memory_order_release);
    if (wake) {
        wake();
    }
    CHECK(wait_until(2000, [&]() {
        return controller->diagnostics().resource_guidance_status_error;
    }));
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resource_guidance_status ==
              std::wstring(leonidaradio::settings::detail::resource_ui_text(
                  UiLanguage::simplify_chinese).download_failed) ||
              diag.resource_guidance_status.find(L"网络请求失败") !=
                  std::wstring::npos);
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);

    // 非网页地址必须被拒绝：不提交在线请求，也不交给系统打开。
    std::mutex refused_mutex;
    std::vector<std::wstring> refused_urls;
    std::vector<ResourceRequest> refused_requests;
    ResourceSnapshot refused_snapshot = missing_resource_snapshot();
    refused_snapshot.guidance.download_url =
        L"file:///C:/Windows/System32/cmd.exe";
    SettingsOptions refused_options;
    refused_options.config_path = test_config(L"ui-resource-guidance-refused");
    refused_options.font_path = font_path();
    refused_options.register_hotkey = false;
    refused_options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    refused_options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(refused_mutex);
        refused_requests.push_back(request);
    };
    refused_options.resource_port.snapshot = [&]() {
        std::lock_guard lock(refused_mutex);
        return refused_snapshot;
    };
    refused_options.open_url = [&](const std::wstring& url) {
        std::lock_guard lock(refused_mutex);
        refused_urls.push_back(url);
        return true;
    };
    std::unique_ptr<SettingsController> refused_controller;
    CHECK(SettingsController::start(refused_options, refused_controller));
    if (!refused_controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        return refused_controller->diagnostics().running;
    }));
    const HWND refused_window = own_settings_window();
    open_settings_window(*refused_controller);
    CHECK(refused_controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *refused_controller, refused_window, SettingsPage::resources, 2500, [&]() {
        return refused_controller->diagnostics().resource_guidance_active;
    }));
    CHECK(click_resource_action(
        *refused_controller,
        refused_window,
        rect_at(refused_controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        return refused_controller->diagnostics().resource_guidance_status_error;
    }));
    {
        std::lock_guard lock(refused_mutex);
        CHECK(refused_urls.empty());
        CHECK(refused_requests.empty());
    }
    CHECK(refused_controller->diagnostics().resource_guidance_status ==
          std::wstring(leonidaradio::settings::detail::resource_ui_text(
                           UiLanguage::simplify_chinese)
                           .download_refused));
    refused_controller->request_stop();
    CHECK(refused_controller->wait_until_exited(3000));
    pump_messages(60);
}

// 资源页的在线发行入口：可下载完整包与索引入口出现在资源列表里，
// 选中后必须提交真实在线请求（获取索引 / 下载所选完整包）。
void test_resource_page_offers_online_release_rows() {
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot snapshot;
    snapshot.availability = ResourceServiceAvailability::ready;
    snapshot.discovery_completed = true;
    snapshot.discovery.stage = ResourceDiscoveryStage::completed;
    snapshot.online_release_available = true;
    snapshot.selected_locale = "zh-CN";
    snapshot.packs.push_back(ResourcePackSnapshot{
        .locale = "zh-CN",
        .version = "1.4.2",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 2048,
        .coverage = L"radio",
        .selected = true});
    snapshot.release_packs.push_back(ResourceReleasePackSnapshot{
        .locale = "es-419",
        .subtitle_revision = "1.4.2",
        .bundle_bytes = 133460581});
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-online-rows");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::fprintf(
            stderr,
            "DIAG online-rows fake-submit kind=%d locale=%s\r\n",
            static_cast<int>(request.kind),
            request.locale.c_str());
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.page == SettingsPage::resources &&
               !diag.resource_guidance_active &&
               diag.resources.packs.size() == 1 &&
               diag.resources.release_packs.size() == 1 &&
               !IsRectEmpty(&diag.resource_list_rect);
    }));

    // 可下载完整包在已安装包之后：选中该行后“选择包”动作变成下载整包。
    const auto ready = controller->diagnostics();
    const RECT release_row{
        ready.resource_list_rect.left,
        ready.resource_list_rect.top + 58,
        ready.resource_list_rect.right,
        ready.resource_list_rect.top + 116};
    CHECK(click_resource_action(*controller, window, release_row));
    pump_messages(20);
    CHECK(click_resource_action(*controller, window, rect_at(ready, 2)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 1);
        if (requests.size() == 1) {
            CHECK(requests[0].kind == ResourceRequestKind::download_release);
            CHECK(requests[0].locale == "es-419");
            CHECK(requests[0].request_path.empty());
        }
    }
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));

    // 索引尚未获取：列表提供获取入口，提交获取发行索引请求。
    const ResourceTaskSnapshot before_refresh =
        controller->diagnostics().resources.task;
    {
        std::lock_guard lock(service_mutex);
        snapshot.release_packs.clear();
    }
    CHECK(controller->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.release_packs.empty() &&
               diag.resources.packs.size() == 1 &&
               diag.resources.task.accepted_count ==
                   before_refresh.accepted_count + 1 &&
               diag.resources.task.completed_count ==
                   before_refresh.completed_count + 1;
    }));
    const auto after_refresh = controller->diagnostics();
    const std::size_t before_fetch = [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size();
    }();
    const RECT fetch_row{
        after_refresh.resource_list_rect.left,
        after_refresh.resource_list_rect.top + 58,
        after_refresh.resource_list_rect.right,
        after_refresh.resource_list_rect.top + 116};
    CHECK(click_resource_action(*controller, window, fetch_row));
    pump_messages(20);
    CHECK(click_resource_action(*controller, window, rect_at(after_refresh, 2)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == before_fetch + 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == before_fetch + 1);
        if (requests.size() == before_fetch + 1) {
            CHECK(requests[before_fetch].kind ==
                  ResourceRequestKind::fetch_release_catalog);
            CHECK(requests[before_fetch].locale.empty());
            CHECK(requests[before_fetch].request_path.empty());
        }
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 首次没有可用语言包时，在线完整包必须可达：在线入口先取回发行目录，
// 列表区域随后交给发行包行，玩家可以改选别的完整语言包并下载；
// 失败原因可见，同一个入口可以重试，成功后语言包被启用。
void test_resource_guidance_online_selection_reaches_release_packs() {
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot snapshot = missing_resource_snapshot();
    // 系统语言没有对应发行语言包：首选为空，旧的直连下载会被立即拒绝。
    snapshot.preferred_locale.clear();
    snapshot.online_release_available = true;
    std::atomic<bool> download_failed{false};
    std::function<void()> wake;
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-guidance-online-selection");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
        if (request.kind == ResourceRequestKind::fetch_release_catalog) {
            // 受控发行源取回目录：发布可下载完整包列表。
            snapshot.release_packs.clear();
            snapshot.release_packs.push_back(ResourceReleasePackSnapshot{
                .locale = "es-419",
                .subtitle_revision = "1.4.2",
                .bundle_bytes = 133460581});
            snapshot.release_packs.push_back(ResourceReleasePackSnapshot{
                .locale = "fr-FR",
                .subtitle_revision = "1.4.2",
                .bundle_bytes = 120000000});
            snapshot.download.stage = ResourceDownloadStage::succeeded;
            snapshot.download.running = false;
        } else if (request.kind == ResourceRequestKind::download_release) {
            snapshot.download.stage = ResourceDownloadStage::downloading_pack;
            snapshot.download.running = true;
            snapshot.download.locale = request.locale;
            snapshot.download.received_bytes = 16;
            snapshot.download.expected_bytes = 1024;
        }
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        ResourceSnapshot view = snapshot;
        if (download_failed.load(std::memory_order_acquire)) {
            view.download.running = false;
            view.download.stage = ResourceDownloadStage::failed;
            view.download.failure_reason = L"网络请求失败。";
            view.download.retry_available = true;
            view.status_message = L"网络请求失败。";
            view.task.last_error = L"网络请求失败。";
        }
        return view;
    };
    options.resource_port.observe = [&](std::function<void()> callback) {
        wake = std::move(callback);
        return ResourceObserverLease(std::make_shared<char>('o'));
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resource_guidance_visible && diag.resource_guidance_active &&
            diag.resource_list_guidance_paint_count >= 1;
    }));
    // 发行目录尚未取回：列表区域仍由引导卡片独占。
    CHECK(controller->diagnostics().resource_list_rows_drawn == 0);

    // 在线入口先取回发行目录，让玩家能看见并改选完整语言包。
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 1);
        if (requests.size() == 1) {
            CHECK(requests[0].kind == ResourceRequestKind::fetch_release_catalog);
            CHECK(requests[0].locale.empty());
            CHECK(requests[0].request_path.empty());
        }
    }

    // 发行目录已取回：列表区域交给发行包行，引导卡片不再与列表叠绘。
    CHECK(wait_for_settings_window(
        *controller, window, SettingsPage::resources, 2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.release_packs.size() == 2 &&
            diag.resource_list_rows_drawn == 2;
    }));
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resource_guidance_visible);
        CHECK(diag.resource_list_rows_drawn == 2);
    }

    // 选中第二个完整语言包：列表点击必须真的改写选择。
    const auto chooser = controller->diagnostics();
    const RECT second_pack{
        chooser.resource_list_rect.left,
        chooser.resource_list_rect.top + 58,
        chooser.resource_list_rect.right,
        chooser.resource_list_rect.top + 116};
    CHECK(click_resource_point(
        *controller,
        window,
        (second_pack.left + second_pack.right) / 2,
        (second_pack.top + second_pack.bottom) / 2));
    pump_messages(20);

    // 下载所选完整包：目标必须是玩家选中的语言包，不是首选、也不是空。
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 2;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 2);
        if (requests.size() == 2) {
            CHECK(requests[1].kind == ResourceRequestKind::download_release);
            CHECK(requests[1].locale == "fr-FR");
            CHECK(requests[1].request_path.empty());
        }
    }

    // 失败原因可见，同一个入口可以重试同一个完整语言包。
    download_failed.store(true, std::memory_order_release);
    if (wake) {
        wake();
    }
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resource_guidance_status_error &&
            diag.resources.task.failed_count >= 1;
    }));
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resource_guidance_status.find(L"网络请求失败") !=
              std::wstring::npos);
        CHECK(!diag.resources.task.last_error.empty());
        CHECK(diag.resources.download.retry_available);
    }
    CHECK(click_resource_action(
        *controller, window, rect_at(controller->diagnostics(), 0)));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 3;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 3);
        if (requests.size() == 3) {
            CHECK(requests[2].kind == ResourceRequestKind::download_release);
            CHECK(requests[2].locale == "fr-FR");
        }
    }

    // 下载并启用之后：引导卡片退场，语言包成为当前选择。
    {
        std::lock_guard lock(service_mutex);
        download_failed.store(false, std::memory_order_release);
        snapshot.packs.clear();
        snapshot.packs.push_back(ResourcePackSnapshot{
            .locale = "fr-FR",
            .version = "1.4.2",
            .path = L"C:\\mods\\LeonidaRadio\\resources\\fr-FR",
            .size_bytes = 120000000,
            .updated_at = L"2026-12-29 00:00",
            .coverage = L"radio",
            .external_readonly = false,
            .selected = true});
        snapshot.selected_locale = "fr-FR";
        snapshot.discovery.stage = ResourceDiscoveryStage::completed;
        snapshot.status_message = L"已下载并启用语言包";
        snapshot.download.stage = ResourceDownloadStage::succeeded;
        snapshot.download.running = false;
        snapshot.download.retry_available = false;
        snapshot.download.failure_reason.clear();
    }
    if (wake) {
        wake();
    }
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return !diag.resource_guidance_visible &&
            diag.resources.selected_locale.has_value() &&
            *diag.resources.selected_locale == "fr-FR";
    }));

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_resource_page_ui_language_texts() {
    const ExpectedResourceUiText simplified{
        .actions = {L"选择目录", L"导入 ZIP", L"选择包", L"解除外部关联"},
        .update_actions = {L"检查更新", L"更新所选包", L"重装导入", L"移除受管包"},
        .guidance_actions = {L"下载官方资源", L"选择目录", L"导入 ZIP", L"稍后设置"},
        .resources_nav = L"资源管理",
        .resources_description = L"查看已安装语言包，选择目录或导入离线 ZIP。",
        .processing = L"正在处理资源请求…",
        .ready = L"资源服务已就绪",
        .request_failed = L"资源服务请求失败，已保留当前选择。",
        .snapshot_failed = L"资源快照读取失败。",
        .unavailable = L"资源服务尚未接入，请在资源管理后续接线完成后使用。",
        .empty_list = L"尚未安装语言包，请选择目录或导入离线 ZIP。",
        .coverage_label = L"覆盖",
        .external_readonly = L"外部只读",
        .folder_dialog_title = L"选择语言包目录",
        .archive_dialog_title = L"导入离线语言包",
        .zip_filter_label = L"ZIP 压缩包 (*.zip)",
        .guidance_title = L"未找到可用的语言包",
        .guidance_body = L"下载官方 v1.4.2 资源包，或选择已有目录、导入离线 ZIP。",
        .guidance_deferred_title = L"本次会话已跳过资源设置",
        .guidance_deferred_body = L"重启后若仍缺少资源会再次引导；游戏可照常启动。",
        .download_url_label = L"下载地址",
        .download_opened = L"已打开下载页面。",
        .download_failed = L"无法打开下载页面，请手动访问下方地址。",
        .plugin_download_opened = L"已打开发行页。",
        .plugin_download_failed = L"打开失败，点击重试。",
        .startup_update_check_label = L"启动时检查插件与语言包更新",
    };
    const ExpectedResourceUiText traditional{
        .actions = {L"選擇目錄", L"匯入 ZIP", L"選擇包", L"解除外部關聯"},
        .update_actions = {L"檢查更新", L"更新所選包", L"重裝匯入", L"移除受管包"},
        .guidance_actions = {L"下載官方資源", L"選擇目錄", L"匯入 ZIP", L"稍後設定"},
        .resources_nav = L"資源管理",
        .resources_description = L"檢視已安裝語言包，選擇目錄或匯入離線 ZIP。",
        .processing = L"正在處理資源請求…",
        .ready = L"資源服務已就緒",
        .request_failed = L"資源服務請求失敗，已保留目前選擇。",
        .snapshot_failed = L"資源快照讀取失敗。",
        .unavailable = L"資源服務尚未接入，請在資源管理後續接線完成後使用。",
        .empty_list = L"尚未安裝語言包，請選擇目錄或匯入離線 ZIP。",
        .coverage_label = L"覆蓋",
        .external_readonly = L"外部唯讀",
        .folder_dialog_title = L"選擇語言包目錄",
        .archive_dialog_title = L"匯入離線語言包",
        .zip_filter_label = L"ZIP 壓縮檔 (*.zip)",
        .guidance_title = L"找不到可用的語言包",
        .guidance_body = L"下載官方 v1.4.2 資源包，或選擇既有目錄、匯入離線 ZIP。",
        .guidance_deferred_title = L"本次工作階段已略過資源設定",
        .guidance_deferred_body = L"重新啟動後若仍缺少資源會再次引導；遊戲可照常啟動。",
        .download_url_label = L"下載網址",
        .download_opened = L"已開啟下載頁面。",
        .download_failed = L"無法開啟下載頁面，請手動造訪下方網址。",
        .plugin_download_opened = L"已開啟發行頁。",
        .plugin_download_failed = L"開啟失敗，點擊重試。",
        .startup_update_check_label = L"啟動時檢查外掛與語言包更新",
    };
    const ExpectedResourceUiText english{
        .actions = {L"Select folder", L"Import ZIP", L"Select pack", L"Unlink external"},
        .update_actions = {L"Check updates", L"Update pack", L"Reinstall ZIP", L"Remove managed"},
        .guidance_actions = {
            L"Download official pack",
            L"Select folder",
            L"Import ZIP",
            L"Set up later"},
        .resources_nav = L"Resources",
        .resources_description =
            L"Inspect installed language packs, choose a directory, or import an offline ZIP.",
        .processing = L"Processing resource request...",
        .ready = L"Resource service ready",
        .request_failed =
            L"Resource request failed. The installed packs and current selection were kept.",
        .snapshot_failed = L"Could not read the resource snapshot.",
        .unavailable =
            L"The resource service is not connected yet. Use it after resource management is wired.",
        .empty_list =
            L"No language packs installed. Choose a directory or import an offline ZIP.",
        .coverage_label = L"Coverage",
        .external_readonly = L"External read-only",
        .folder_dialog_title = L"Select language pack folder",
        .archive_dialog_title = L"Import offline language pack",
        .zip_filter_label = L"ZIP archives (*.zip)",
        .guidance_title = L"No usable language pack found",
        .guidance_body =
            L"Download the official v1.4.2 pack, or choose an existing folder or import an offline ZIP.",
        .guidance_deferred_title = L"Resource setup skipped for this session",
        .guidance_deferred_body =
            L"After a restart the guidance returns if resources are still missing; the game can start as usual.",
        .download_url_label = L"Download page",
        .download_opened = L"Opened the download page.",
        .download_failed =
            L"Could not open the download page. Open the address below manually.",
        .plugin_download_opened = L"Release page opened.",
        .plugin_download_failed = L"Open failed. Click to retry.",
        .startup_update_check_label = L"Check for plugin and language pack updates at startup",
    };

    const auto check_language = [&](UiLanguage language,
                                    const char* name,
                                    const ExpectedResourceUiText& expected) {
        const leonidaradio::settings::detail::ResourceUiText actual =
            leonidaradio::settings::detail::resource_ui_text(language);
        for (std::size_t index = 0; index < actual.actions.size(); ++index) {
            check_resource_ui_text(
                actual.actions[index], expected.actions[index], name, "action", __LINE__);
            check_resource_ui_text(
                actual.update_actions[index], expected.update_actions[index],
                name, "update_action", __LINE__);
            check_resource_ui_text(
                actual.guidance_actions[index],
                expected.guidance_actions[index],
                name,
                "guidance_action",
                __LINE__);
        }
        check_resource_ui_text(actual.resources_nav, expected.resources_nav, name, "nav", __LINE__);
        check_resource_ui_text(
            actual.resources_description,
            expected.resources_description,
            name,
            "description",
            __LINE__);
        check_resource_ui_text(actual.processing, expected.processing, name, "processing", __LINE__);
        check_resource_ui_text(actual.ready, expected.ready, name, "ready", __LINE__);
        check_resource_ui_text(
            actual.request_failed, expected.request_failed, name, "request_failed", __LINE__);
        check_resource_ui_text(
            actual.snapshot_failed, expected.snapshot_failed, name, "snapshot_failed", __LINE__);
        check_resource_ui_text(
            actual.unavailable, expected.unavailable, name, "unavailable", __LINE__);
        check_resource_ui_text(actual.empty_list, expected.empty_list, name, "empty_list", __LINE__);
        check_resource_ui_text(
            actual.coverage_label, expected.coverage_label, name, "coverage", __LINE__);
        check_resource_ui_text(
            actual.external_readonly,
            expected.external_readonly,
            name,
            "external_readonly",
            __LINE__);
        check_resource_ui_text(
            actual.folder_dialog_title,
            expected.folder_dialog_title,
            name,
            "folder_title",
            __LINE__);
        check_resource_ui_text(
            actual.archive_dialog_title,
            expected.archive_dialog_title,
            name,
            "archive_title",
            __LINE__);
        check_resource_ui_text(
            actual.zip_filter_label,
            expected.zip_filter_label,
            name,
            "zip_filter",
            __LINE__);
        check_resource_ui_text(
            actual.guidance_title,
            expected.guidance_title,
            name,
            "guidance_title",
            __LINE__);
        check_resource_ui_text(
            actual.guidance_body,
            expected.guidance_body,
            name,
            "guidance_body",
            __LINE__);
        check_resource_ui_text(
            actual.guidance_deferred_title,
            expected.guidance_deferred_title,
            name,
            "guidance_deferred_title",
            __LINE__);
        check_resource_ui_text(
            actual.guidance_deferred_body,
            expected.guidance_deferred_body,
            name,
            "guidance_deferred_body",
            __LINE__);
        check_resource_ui_text(
            actual.download_url_label,
            expected.download_url_label,
            name,
            "download_url_label",
            __LINE__);
        check_resource_ui_text(
            actual.download_opened,
            expected.download_opened,
            name,
            "download_opened",
            __LINE__);
        check_resource_ui_text(
            actual.download_failed,
            expected.download_failed,
            name,
            "download_failed",
            __LINE__);
        check_resource_ui_text(
            actual.plugin_download_opened,
            expected.plugin_download_opened,
            name,
            "plugin_download_opened",
            __LINE__);
        check_resource_ui_text(
            actual.plugin_download_failed,
            expected.plugin_download_failed,
            name,
            "plugin_download_failed",
            __LINE__);
        check_resource_ui_text(
            actual.startup_update_check_label,
            expected.startup_update_check_label,
            name,
            "startup_update_check_label",
            __LINE__);
    };
    check_language(UiLanguage::simplify_chinese, "simplified", simplified);
    check_language(UiLanguage::traditional_chinese, "traditional", traditional);
    check_language(UiLanguage::english, "english", english);

    ResourceSnapshot running;
    running.task.running = true;
    ResourceSnapshot ready;
    ready.availability = ResourceServiceAvailability::ready;
    ResourceSnapshot request_failed;
    request_failed.availability = ResourceServiceAvailability::failed;
    request_failed.task.last_error = L"资源服务请求失败，已保留当前选择。";
    ResourceSnapshot snapshot_failed;
    snapshot_failed.availability = ResourceServiceAvailability::failed;
    snapshot_failed.status_message = L"资源快照读取失败。";
    ResourceSnapshot unavailable;
    unavailable.availability = ResourceServiceAvailability::unavailable;
    unavailable.status_message =
        L"资源服务尚未接入，请在资源管理后续接线完成后使用。";
    ResourceSnapshot opaque_error;
    opaque_error.availability = ResourceServiceAvailability::failed;
    opaque_error.task.last_error = L"磁盘扫描失败";

    const auto check_status = [&](UiLanguage language,
                                  const char* name,
                                  const ExpectedResourceUiText& expected) {
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, running),
            expected.processing,
            name,
            "status.running",
            __LINE__);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, ready),
            expected.ready,
            name,
            "status.ready",
            __LINE__);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, request_failed),
            expected.request_failed,
            name,
            "status.request_failed",
            __LINE__);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, snapshot_failed),
            expected.snapshot_failed,
            name,
            "status.snapshot_failed",
            __LINE__);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, unavailable),
            expected.unavailable,
            name,
            "status.unavailable",
            __LINE__);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(language, opaque_error),
            L"磁盘扫描失败",
            name,
            "status.opaque_error",
            __LINE__);
    };
    check_status(UiLanguage::simplify_chinese, "simplified", simplified);
    check_status(UiLanguage::traditional_chinese, "traditional", traditional);
    check_status(UiLanguage::english, "english", english);
}

struct ExpectedServiceStatus {
    std::wstring_view simplified;
    std::wstring_view traditional;
    std::wstring_view english;
};

struct ServiceStatusCase {
    std::wstring_view producer;
    ExpectedServiceStatus expected;
};

void test_resource_status_localizes_runtime_service_messages() {
    const std::array<ServiceStatusCase, 7> successes{{
        {L"已刷新语言包列表",
            {L"已刷新语言包列表", L"已重新整理語言包清單", L"Language pack list refreshed"}},
        {L"已关联并选择语言包",
            {L"已关联并选择语言包", L"已關聯並選擇語言包", L"Language pack associated and selected"}},
        {L"已导入并切换语言包",
            {L"已导入并切换语言包", L"已匯入並切換語言包", L"Language pack imported and selected"}},
        {L"已复用已验证快照并切换选择",
            {L"已复用已验证快照并切换选择", L"已重用已驗證快照並切換選擇",
                L"Verified snapshot reused and selected"}},
        {L"已切换语言包",
            {L"已切换语言包", L"已切換語言包", L"Language pack selected"}},
        {L"已解除外部目录关联（外部文件保持只读未改）",
            {L"已解除外部目录关联（外部文件保持只读未改）",
                L"已解除外部目錄關聯（外部檔案保持唯讀未改）",
                L"External directory unlinked (external files left read-only)"}},
        {L"initial refresh", {L"初始刷新", L"初始重新整理", L"initial refresh"}},
    }};
    const std::array<ServiceStatusCase, 10> stops_and_configuration{{
        {L"resource service is stopped",
            {L"资源服务已停止", L"資源服務已停止", L"resource service is stopped"}},
        {L"resource service is stopped; 未应用本次操作，已保留当前选择。",
            {L"资源服务已停止；未应用本次操作，已保留当前选择。",
                L"資源服務已停止；未套用本次操作，已保留目前選擇。",
                L"resource service is stopped; the operation was not applied and the current selection was kept."}},
        {L"资源服务发生未预期异常，已保留当前选择。",
            {L"资源服务发生未预期异常，已保留当前选择。",
                L"資源服務發生未預期例外，已保留目前選擇。",
                L"The resource service encountered an unexpected error. The current selection was kept."}},
        {L"资源服务管理器不可用，已保留当前选择。",
            {L"资源服务管理器不可用，已保留当前选择。",
                L"資源服務管理員不可用，已保留目前選擇。",
                L"The resource service manager is unavailable. The current selection was kept."}},
        {L"资源管理器初始化失败；未修改既有伴随状态，当前服务不可用。",
            {L"资源管理器初始化失败；未修改既有伴随状态，当前服务不可用。",
                L"資源管理員初始化失敗；未修改既有伴隨狀態，目前服務不可用。",
                L"The resource manager failed to initialize; the companion state was left untouched and the service is unavailable."}},
        {L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。",
            {L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。",
                L"獨立 ExpectedIdentity 缺失，無法驗證已安裝語言包；請提供獨立身分來源。",
                L"Independent ExpectedIdentity is missing; installed language packs cannot be verified. Provide an independent identity source."}},
        {L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。",
            {L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。",
                L"獨立 ExpectedIdentity 缺失，無法驗證語言包；不從待驗證資料庫自填。",
                L"Independent ExpectedIdentity is missing; language packs cannot be verified and are not filled from the unverified database."}},
        {L"companion_directory 不能为空；必须提供绝对伴随目录。",
            {L"companion_directory 不能为空；必须提供绝对伴随目录。",
                L"companion_directory 不得為空；必須提供絕對伴隨目錄。",
                L"companion_directory cannot be empty; an absolute companion directory is required."}},
        {L"companion_directory 必须是完整绝对目录路径，不能依赖 CWD。",
            {L"companion_directory 必须是完整绝对目录路径，不能依赖 CWD。",
                L"companion_directory 必須是完整絕對目錄路徑，不能依賴 CWD。",
                L"companion_directory must be a complete absolute directory path and cannot depend on CWD."}},
        {L"companion_directory 指向现有非目录文件，无法作为伴随目录。",
            {L"companion_directory 指向现有非目录文件，无法作为伴随目录。",
                L"companion_directory 指向現有非目錄檔案，無法作為伴隨目錄。",
                L"companion_directory points to an existing non-directory file and cannot be used as a companion directory."}},
    }};
    const std::array<ServiceStatusCase, 24> known_errors{{
        {L"manager state is invalid",
            {L"资源管理器状态无效", L"資源管理員狀態無效", L"manager state is invalid"}},
        {L"directory rejected: pack.json, SQLite identity or independent ExpectedIdentity failed",
            {L"目录被拒绝：pack.json、SQLite 身份或独立 ExpectedIdentity 验证失败",
                L"目錄被拒絕：pack.json、SQLite 身分或獨立 ExpectedIdentity 驗證失敗",
                L"directory rejected: pack.json, SQLite identity or independent ExpectedIdentity failed"}},
        {L"language pack is not associated",
            {L"语言包未关联", L"語言包未關聯", L"language pack is not associated"}},
        {L"language pack is incomplete or has rejected resources",
            {L"语言包不完整或存在被拒绝资源", L"語言包不完整或存在被拒絕資源",
                L"language pack is incomplete or has rejected resources"}},
        {L"subtitle query failed",
            {L"字幕查询失败", L"字幕查詢失敗", L"subtitle query failed"}},
        {L"companion state persistence failed",
            {L"伴随状态保存失败", L"伴隨狀態儲存失敗",
                L"companion state persistence failed"}},
        {L"unknown manager error",
            {L"未知的资源管理器错误", L"未知的資源管理員錯誤", L"unknown manager error"}},
        {L"invalid ZIP or managed resource root",
            {L"无效的 ZIP 或受管理资源根", L"無效的 ZIP 或受管理資源根",
                L"invalid ZIP or managed resource root"}},
        {L"official ZIP extraction failed",
            {L"官方 ZIP 解压失败", L"官方 ZIP 解壓縮失敗",
                L"official ZIP extraction failed"}},
        {L"pack.json is missing or invalid",
            {L"pack.json 缺失或无效", L"pack.json 缺失或無效",
                L"pack.json is missing or invalid"}},
        {L"SQLite metadata disagrees with manifest",
            {L"SQLite 元数据与清单不一致", L"SQLite 中繼資料與清單不一致",
                L"SQLite metadata disagrees with manifest"}},
        {L"language pack catalog rejected the snapshot",
            {L"语言包目录清单拒绝了该快照", L"語言包目錄清單拒絕了該快照",
                L"language pack catalog rejected the snapshot"}},
        {L"independent ExpectedIdentity is missing or mismatch",
            {L"独立 ExpectedIdentity 缺失或不匹配", L"獨立 ExpectedIdentity 缺失或不匹配",
                L"independent ExpectedIdentity is missing or mismatch"}},
        {L"existing snapshot failed verification",
            {L"现有快照验证失败", L"現有快照驗證失敗",
                L"existing snapshot failed verification"}},
        {L"managed snapshot installation failed",
            {L"受管理快照安装失败", L"受管理快照安裝失敗",
                L"managed snapshot installation failed"}},
        {L"staging cleanup failed",
            {L"暂存清理失败", L"暫存清理失敗", L"staging cleanup failed"}},
        {L"requested language pack path is not associated",
            {L"请求的语言包路径未关联", L"請求的語言包路徑未關聯",
                L"requested language pack path is not associated"}},
        {L"language pack path is required; locale alone is ambiguous",
            {L"必须提供语言包路径；仅凭 locale 无法唯一确定",
                L"必須提供語言包路徑；僅憑 locale 無法唯一確定",
                L"language pack path is required; locale alone is ambiguous"}},
        {L"目录路径为空；请选择语言包目录。",
            {L"目录路径为空；请选择语言包目录。", L"目錄路徑為空；請選擇語言包目錄。",
                L"The directory path is empty; choose a language pack directory."}},
        {L"ZIP 路径为空；请选择离线语言包。",
            {L"ZIP 路径为空；请选择离线语言包。", L"ZIP 路徑為空；請選擇離線語言包。",
                L"The ZIP path is empty; choose an offline language pack."}},
        {L"无法创建受管理资源根，已保留当前选择。",
            {L"无法创建受管理资源根，已保留当前选择。",
                L"無法建立受管理資源根，已保留目前選擇。",
                L"Could not create the managed resource root. The current selection was kept."}},
        {L"语言包不完整或存在被拒绝资源，不能选择。",
            {L"语言包不完整或存在被拒绝资源，不能选择。",
                L"語言包不完整或存在被拒絕資源，不能選擇。",
                L"The language pack is incomplete or contains rejected resources and cannot be selected."}},
        {L"该包位于伴随目录内，仅支持解除外部目录关联。",
            {L"该包位于伴随目录内，仅支持解除外部目录关联。",
                L"該包位於伴隨目錄內，僅支援解除外部目錄關聯。",
                L"This pack is inside the companion directory; only external directory unlinking is supported."}},
        {L"未知资源请求类型",
            {L"未知资源请求类型", L"未知資源請求類型", L"unknown resource request kind"}},
    }};

    const auto check_case = [&](std::wstring_view producer_message,
                                const ExpectedServiceStatus& expected,
                                const char* label,
                                int line) {
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::failed;
        snapshot.task.last_error = std::wstring(producer_message);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(
                UiLanguage::simplify_chinese, snapshot),
            expected.simplified, label, "simplified", line);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(
                UiLanguage::traditional_chinese, snapshot),
            expected.traditional, label, "traditional", line);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(
                UiLanguage::english, snapshot),
            expected.english, label, "english", line);
        snapshot.task.last_error.clear();
        snapshot.status_message = std::wstring(producer_message);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(
                UiLanguage::traditional_chinese, snapshot),
            expected.traditional, label, "status.traditional", line);
        check_resource_ui_text(
            leonidaradio::settings::detail::resource_status_line(
                UiLanguage::english, snapshot),
            expected.english, label, "status.english", line);
    };

    int index = 0;
    for (const auto& item : successes) {
        check_case(item.producer, item.expected, "success", __LINE__ + index);
        ++index;
    }
    index = 0;
    for (const auto& item : stops_and_configuration) {
        check_case(item.producer, item.expected, "stop_or_config", __LINE__ + index);
        ++index;
    }
    index = 0;
    for (const auto& item : known_errors) {
        check_case(item.producer, item.expected, "known_error", __LINE__ + index);
        ++index;
    }

    const std::array<std::pair<std::wstring, ExpectedServiceStatus>, 7> dynamic_cases{{
        {L"目录路径必须是完整绝对路径，不能依赖 CWD。",
            {L"目录路径必须是完整绝对路径，不能依赖 CWD。",
                L"目錄路徑必須是完整絕對路徑，不能依賴 CWD。",
                L"The directory path must be a complete absolute path and cannot depend on CWD."}},
        {L"ZIP 路径必须是完整绝对路径，不能依赖 CWD。",
            {L"ZIP 路径必须是完整绝对路径，不能依赖 CWD。",
                L"ZIP 路徑必須是完整絕對路徑，不能依賴 CWD。",
                L"The ZIP path must be a complete absolute path and cannot depend on CWD."}},
        {L"语言包路径必须是完整绝对路径，不能依赖 CWD。",
            {L"语言包路径必须是完整绝对路径，不能依赖 CWD。",
                L"語言包路徑必須是完整絕對路徑，不能依賴 CWD。",
                L"The language pack path must be a complete absolute path and cannot depend on CWD."}},
        {L"no associated language pack matches locale zh-TW",
            {L"no associated language pack matches locale zh-TW",
                L"no associated language pack matches locale zh-TW",
                L"no associated language pack matches locale zh-TW"}},
        {L"ambiguous locale zh-TW: multiple associated directories; select by exact path",
            {L"ambiguous locale zh-TW: multiple associated directories; select by exact path",
                L"ambiguous locale zh-TW: multiple associated directories; select by exact path",
                L"ambiguous locale zh-TW: multiple associated directories; select by exact path"}},
        {L"pack.json is missing or invalid: C:\\mods\\broken\\pack.json",
            {L"pack.json 缺失或无效: C:\\mods\\broken\\pack.json",
                L"pack.json 缺失或無效: C:\\mods\\broken\\pack.json",
                L"pack.json is missing or invalid: C:\\mods\\broken\\pack.json"}},
        {L"official ZIP extraction failed: 0x80070005",
            {L"官方 ZIP 解压失败: 0x80070005",
                L"官方 ZIP 解壓縮失敗: 0x80070005",
                L"official ZIP extraction failed: 0x80070005"}},
    }};
    index = 0;
    for (const auto& [producer_message, expected] : dynamic_cases) {
        check_case(producer_message, expected, "dynamic", __LINE__ + index);
        ++index;
    }

    ResourceSnapshot coverage;
    coverage.status_message = L"cues 12/12";
    check_resource_ui_text(
        leonidaradio::settings::detail::resource_status_line(
            UiLanguage::english, coverage),
        L"cues 12/12", "coverage", "english", __LINE__);
}

void test_settings_window_recovers_after_focus_loss_during_open() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-open-focus-loss");
    options.font_path = font_path();
    options.register_hotkey = false;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    if (window != nullptr) {
        CHECK(controller->set_open(true));
        CHECK(wait_until(2500, [&]() {
            return controller->diagnostics().open &&
                   IsWindowVisible(window) != FALSE;
        }));
        for (int attempt = 0;
             attempt < 20 && controller->diagnostics().open;
             ++attempt) {
            (void)SendMessageW(
                window, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
            Sleep(2);
        }
        // 失焦隐藏契约的判定前先固定证据：窗口是否仍存在、是否仍可见、
        // 同进程是否残留其他设置窗口、前台窗口归属哪个进程。
        dump_window_state("focus-loss-after-deactivate", window, &*controller);
        CHECK(!controller->diagnostics().open);
        CHECK(IsWindowVisible(window) == FALSE);
        (void)SendMessageW(window, WM_KILLFOCUS, 0, 0);
        CHECK(wait_for_settings_window(
            *controller, window, SettingsPage::appearance, 2500, [&]() {
            const auto state = controller->diagnostics();
            return state.open && !state.status_text.empty();
        }, true));
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

std::atomic<int> probe_window_clicks{0};

// 关闭状态发布与 OS 隐藏的先后契约：控制器公开 open=false 时窗口必须已经隐藏。
// 只走既有公共 seam（set_open/diagnostics）与 OS 可见性，紧自旋不泵消息，
// 因为泵消息会让出线程、抹平待检测的顺序窗口。
void test_close_publishes_open_false_only_after_window_hidden() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-close-hide-order");
    options.font_path = font_path();
    options.register_hotkey = false;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    if (window != nullptr) {
        // 界限：40 轮开合。返修前同一观测连续 200 轮全部违约，
        // 该轮数足以稳定捕获顺序缺口而不依赖偶发调度。
        constexpr int kCycles = 40;
        constexpr std::uint32_t kCloseDeadlineMs = 2000;
        int violations = 0;
        for (int cycle = 0; cycle < kCycles; ++cycle) {
            open_settings_window(*controller);
            CHECK(controller->set_open(false));
            const ULONGLONG deadline = GetTickCount64() + kCloseDeadlineMs;
            for (;;) {
                if (!controller->diagnostics().open) {
                    if (IsWindowVisible(window) != FALSE) {
                        ++violations;
                        std::fprintf(
                            stderr,
                            "open=false already published while window still visible: cycle %d\n",
                            cycle);
                    }
                    break;
                }
                if (GetTickCount64() >= deadline) {
                    ++violations;
                    std::fprintf(stderr, "close never published: cycle %d\n", cycle);
                    break;
                }
            }
        }
        CHECK(violations == 0);
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

LRESULT CALLBACK probe_window_proc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_LBUTTONDOWN) {
        probe_window_clicks.fetch_add(1);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

HWND create_hidden_probe_window() {
    constexpr wchar_t kProbeClass[] = L"LeonidaRadioSettingsClickProbe";
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &probe_window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = kProbeClass;
    if (RegisterClassExW(&window_class) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return nullptr;
    }
    return CreateWindowExW(
        0, kProbeClass, L"", WS_OVERLAPPED, 0, 0, 100, 100,
        nullptr, nullptr, window_class.hInstance, nullptr);
}

void test_resource_click_stops_when_window_cannot_be_restored() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-click-restore-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND probe = create_hidden_probe_window();
    CHECK(probe != nullptr);
    if (probe != nullptr) {
        CHECK(IsWindowVisible(probe) == FALSE);
        probe_window_clicks.store(0);
        CHECK(!click_resource_action(*controller, probe, RECT{0, 0, 10, 10}));
        pump_messages(20);
        CHECK(probe_window_clicks.load() == 0);
        CHECK(DestroyWindow(probe) != FALSE);
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

}  // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*run)();
    };
    const TestCase cases[] = {
        {"rejected_port_reports_saved_only", test_rejected_port_reports_saved_only},
        {"save_failure_rejected_port", test_save_failure_with_rejected_port_reports_both},
        {"save_failure_applied_port", test_save_failure_with_applied_port_reports_session_only},
        {"preview_first_baseline", test_preview_first_baseline_uses_first_line_font_size},
        {"owned_hud_start_failure", test_owned_hud_start_failure_does_not_report_applied},
        {"resource_page_rects", test_resource_page_rects_and_list_requests},
        {"resource_list_pages", test_resource_list_pages_reach_every_pack_by_path},
        {"resource_failure_retry", test_resource_failure_retry_preserves_packs_and_guards_running},
        {"resource_page_unavailable_actions", test_resource_page_keeps_unavailable_actions_closed},
        {"resource_guidance_download_and_later", test_resource_guidance_offers_download_and_later},
        {"resource_guidance_download_failure", test_resource_guidance_download_failure_is_visible},
        {"resource_page_online_release_rows", test_resource_page_offers_online_release_rows},
        {"resource_guidance_online_selection", test_resource_guidance_online_selection_reaches_release_packs},
        {"resource_guidance_card_replaces_list", test_resource_guidance_card_replaces_resource_list},
        {"resource_rows_drawn_without_guidance", test_resource_list_rows_drawn_without_guidance},
        {"plugin_update_download_open_failure", test_plugin_update_download_open_failure_and_retry_visible},
        {"resource_page_ui_language", test_resource_page_ui_language_texts},
        {"channel_language_ui_controls", test_channel_language_ui_controls},
        {"global_language_english_fallback", test_global_language_effective_value_falls_back_to_english},
        {"captions_restore_keeps_languages", test_captions_page_restore_keeps_language_settings},
        {"language_selection_refused_when_not_ready", test_language_selection_refused_when_resources_not_ready},
        {"resource_status_localization", test_resource_status_localizes_runtime_service_messages},
        {"focus_loss_recovery", test_settings_window_recovers_after_focus_loss_during_open},
        {"close_publishes_after_hidden", test_close_publishes_open_false_only_after_window_hidden},
        {"resource_click_window_restore", test_resource_click_stops_when_window_cannot_be_restored},
    };
    // 单场景筛选只缩小执行范围，不改变任何断言与超时；
    // 用于把偶发红收敛到具体场景（例如失焦隐藏契约是否被前序场景污染）。
    const char* filter = std::getenv("LEONIDARADIO_SETTINGS_UI_TEST");
    for (const auto& test_case : cases) {
        if (filter != nullptr && filter[0] != '\0' &&
            std::strstr(test_case.name, filter) == nullptr) {
            continue;
        }
        test_case.run();
    }
    if (failures != 0) {
        return 1;
    }
    return 0;
}
