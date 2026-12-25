#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace leonidaradio::settings;

int failures = 0;
bool environment_unsupported = false;
bool hotkey_injected = false;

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
        left.han_spacing_percent == right.han_spacing_percent &&
        left.lyrics_mode == right.lyrics_mode &&
        left.bottom_caption_mode == right.bottom_caption_mode &&
        left.bilingual_order == right.bilingual_order;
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

void test_defaults_and_spacing_endpoints() {
    const SettingsState defaults = default_settings();
    CHECK(defaults.schema_version == 1);
    CHECK(defaults.ui_language == UiLanguage::simplify_chinese);
    CHECK(defaults.han_spacing_percent == -40);
    CHECK(defaults.lyrics_mode == CaptionMode::bilingual);
    CHECK(defaults.bottom_caption_mode == CaptionMode::translation);
    CHECK(defaults.bilingual_order == BilingualOrder::translation_first);
    CHECK(valid(defaults));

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
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    if (!controller) {
        return;
    }
    const auto settings_window = [&]() -> HWND {
        SettingsDiagnostics state = controller->diagnostics();
        return state.running ? FindWindowW(L"LeonidaRadioNativeSettings", nullptr) : nullptr;
    };
    CHECK(wait_until(3000, [&]() { return controller->diagnostics().running; }));
    SettingsDiagnostics initial = controller->diagnostics();
    if (!initial.hotkey_registered) {
        hotkey_injected = true;
        std::fprintf(
            stderr,
            "RegisterHotKey unavailable in this desktop session; using WM_HOTKEY injection.\n");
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
            const HWND window =
                FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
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
    CHECK(wait_until(1800, [&]() {
        const auto state = controller->diagnostics();
        return state.running && state.open;
    }));
    const HWND settings_window_handle = settings_window();
    CHECK(settings_window_handle != nullptr);
    if (settings_window_handle == nullptr) {
        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        return;
    }
    SettingsDiagnostics opened = controller->diagnostics();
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
    CHECK(wait_until(1200, [&]() {
        const auto state = controller->diagnostics();
        return state.open && IsWindowVisible(settings_window_handle) != FALSE;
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
    CHECK(wait_until(1800, [&]() {
        return controller->diagnostics().hud.layout_last_rebuild_reason == "spacing";
    }));
    CHECK(dragged.save_count >= 1);
    CHECK(read_utf8(config).find("-25") != std::string::npos);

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
        CHECK(wait_until(1500, [&]() { return restarted->diagnostics().open; }));
        CHECK(restarted->reset_page(SettingsPage::appearance));
        CHECK(wait_until(1500, [&]() {
            const auto state = restarted->diagnostics();
            return state.state.han_spacing_percent == -40 && state.hud_scene.spacing_percent == -40;
        }));
        restarted->request_stop();
        CHECK(restarted->wait_until_exited(3000));
    }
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
    const HWND settings_window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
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
    CHECK(FindWindowW(L"LeonidaRadioNativeSettings", nullptr) == nullptr);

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
    state.ui_language = UiLanguage::traditional_chinese;
    CHECK(save_settings_file(path, state) == SaveStatus::saved);
    SettingsState loaded;
    CHECK(load_settings_file(path, loaded) == LoadStatus::loaded);
    CHECK(loaded.han_spacing_percent == -50);
    CHECK(loaded.lyrics_mode == CaptionMode::original);
    CHECK(loaded.bottom_caption_mode == CaptionMode::bilingual);
    CHECK(loaded.bilingual_order == BilingualOrder::original_first);
    CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
    CHECK(save_settings_file(path, sanitize(state)) == SaveStatus::unchanged);

    write_utf8(path, "{broken json");
    SettingsState recovered = default_settings();
    recovered.han_spacing_percent = 0;
    CHECK(load_settings_file(path, recovered) == LoadStatus::recovered_corrupt_file);
    CHECK(recovered.han_spacing_percent == -40);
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
    HWND window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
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
        CHECK(FindWindowW(L"LeonidaRadioNativeSettings", nullptr) == nullptr);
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
        CHECK(FindWindowW(L"LeonidaRadioNativeSettings", nullptr) == nullptr);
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
    const HWND window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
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

}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "all";
    std::fprintf(stderr, "RUN %s\n", only.c_str());
    if (only == "defaults") test_defaults_and_spacing_endpoints();
    else if (only == "persistence") test_persistence_and_recovery_contract();
    else if (only == "hotkey") test_hotkey_controls_live_hud_autosave_and_restart();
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
    else {
        test_defaults_and_spacing_endpoints();
        test_persistence_and_recovery_contract();
        test_hotkey_controls_live_hud_autosave_and_restart();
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
    std::puts("Settings runtime tests passed.");
    return 0;
}
