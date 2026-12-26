#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <thread>
#include <string>
#include <vector>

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

bool composition_enabled() {
    BOOL enabled = FALSE;
    const HRESULT result = DwmIsCompositionEnabled(&enabled);
    if (FAILED(result) || enabled == FALSE) {
        skip_environment("DWM composition is unavailable");
        return false;
    }
    return true;
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::wstring font_path() {
    return (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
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
    COLORREF background = RGB(24, 40, 74);
    std::atomic<int> clicks{0};
    POINT last_click{-1, -1};

    bool create(
        int x, int y, int width, int height, COLORREF color, DWORD ex_style = 0,
        DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE) {
        background = color;
        instance = GetModuleHandleW(nullptr);
        class_name = L"LeonidaRadioHudHostTestWindow." +
                     std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = &HostWindow::proc;
        cls.hInstance = instance;
        cls.lpszClassName = class_name.c_str();
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = nullptr;
        if (RegisterClassExW(&cls) == 0) {
            return false;
        }
        class_registered = true;
        hwnd = CreateWindowExW(
            ex_style,
            class_name.c_str(),
            L"LeonidaRadio HUD Host",
            style,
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

    void paint() {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);
        HBRUSH brush = CreateSolidBrush(background);
        FillRect(dc, &client, brush);
        DeleteObject(brush);
        EndPaint(hwnd, &ps);
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<HostWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(
                hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return TRUE;
        }
        switch (message) {
            case WM_PAINT:
                if (self != nullptr) {
                    self->paint();
                }
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_LBUTTONDOWN:
                if (self != nullptr) {
                    ++self->clicks;
                    self->last_click = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                }
                return 0;
            default:
                return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }
};

bool bring_to_foreground(HWND window) {
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_thread != 0 && foreground_thread != current_thread) {
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
    }
    const bool allowed = AllowSetForegroundWindow(ASFW_ANY) != FALSE;
    (void)allowed;
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(
        window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    BringWindowToTop(window);
    SetFocus(window);
    const bool result = wait_until(1200, [window]() { return GetForegroundWindow() == window; });
    if (attached) {
        AttachThreadInput(current_thread, foreground_thread, FALSE);
    }
    return result;
}

RECT expected_client_screen_rect(HWND window) {
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client)) {
        return {};
    }
    POINT top_left{client.left, client.top};
    POINT bottom_right{client.right, client.bottom};
    if (!ClientToScreen(window, &top_left) || !ClientToScreen(window, &bottom_right)) {
        return {};
    }
    return RECT{top_left.x, top_left.y, bottom_right.x, bottom_right.y};
}

bool same_rect(const RECT& left, const RECT& right) {
    return left.left == right.left && left.top == right.top &&
           left.right == right.right && left.bottom == right.bottom;
}

HWND find_overlay_window() {
    struct Search {
        DWORD process_id = GetCurrentProcessId();
        HWND found = nullptr;
    } search;
    EnumWindows(
        [](HWND window, LPARAM raw) -> BOOL {
            auto* state = reinterpret_cast<Search*>(raw);
            DWORD process_id = 0;
            GetWindowThreadProcessId(window, &process_id);
            if (process_id != state->process_id) {
                return TRUE;
            }
            wchar_t class_name[160]{};
            const int length =
                GetClassNameW(window, class_name, static_cast<int>(std::size(class_name)));
            static constexpr wchar_t prefix[] = L"LeonidaRadioHudNativeOverlay";
            if (length <= 0 ||
                std::wstring_view(class_name, static_cast<std::size_t>(length)).rfind(prefix, 0) != 0) {
                return TRUE;
            }
            state->found = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

leonidaradio::hud::HudScene make_scene() {
    return leonidaradio::hud::HudScene::first_screen(font_path());
}

bool caption_glyph_point(const leonidaradio::hud::HudOverlayDiagnostics& diagnostics,
                         POINT& client_point) {
    using namespace leonidaradio::hud;
    std::unique_ptr<MapleFont> font;
    if (MapleFont::open(font_path(), L"Maple Mono CN", "HUD", font) != FontLoadError::none) {
        return false;
    }
    const HudScene scene = HudScene::first_screen(font_path());
    const HudLineSpec& line = scene.lines.front();
    const double scale = diagnostics.layout_scale;
    TextLayoutCache cache(*font);
    const auto layout = cache.layout_line(
        line.text,
        TextStyle{
            .font_size = line.design_font_size * scale,
            .spacing_percent = scene.spacing_percent,
            .minimum_gap_em = 0.02,
            .text_color = line.color});
    if (!layout || layout->runs.empty()) {
        return false;
    }
    const double origin_x =
        diagnostics.layout_offset_x + line.design_center_x * scale - layout->width / 2.0;
    const double origin_y = diagnostics.layout_offset_y + line.design_baseline_y * scale;
    for (const PositionedGlyphRun& run : layout->runs) {
        for (std::size_t index = 0; index < run.glyph_indices.size(); ++index) {
            const GlyphInkBounds ink = font->measure_glyph(run.glyph_indices[index]);
            if (!ink.has_ink) {
                continue;
            }
            const double offset_x = index < run.glyph_offsets_x.size()
                ? run.glyph_offsets_x[index] : 0.0;
            const double offset_y = index < run.glyph_offsets_y.size()
                ? run.glyph_offsets_y[index] : 0.0;
            client_point = POINT{
                static_cast<LONG>(std::lround(
                    origin_x + run.x + offset_x + (ink.left + ink.right) * 0.5 * run.font_size)),
                static_cast<LONG>(std::lround(
                    origin_y + run.y + offset_y + (ink.top + ink.bottom) * 0.5 * run.font_size))};
            return true;
        }
    }
    return false;
}

bool wait_visible_and_committed(
    const std::unique_ptr<leonidaradio::hud::HudOverlay>& overlay,
    std::uint64_t previous_commits,
    leonidaradio::hud::HudOverlayDiagnostics& diagnostics) {
    return wait_until(4000, [&]() {
        diagnostics = overlay->diagnostics();
        return diagnostics.visible && diagnostics.commit_count > previous_commits;
    });
}

bool wait_hidden(
    const std::unique_ptr<leonidaradio::hud::HudOverlay>& overlay,
    leonidaradio::hud::HudOverlayDiagnostics& diagnostics) {
    return wait_until(3000, [&]() {
        diagnostics = overlay->diagnostics();
        return !diagnostics.visible;
    });
}

bool inject_click(const POINT& screen_point) {
    const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int virtual_width = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int virtual_height = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    INPUT inputs[3]{};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dx = ((screen_point.x - virtual_left) * 65535) / std::max(1, virtual_width - 1);
    inputs[0].mi.dy = ((screen_point.y - virtual_top) * 65535) / std::max(1, virtual_height - 1);
    inputs[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[2].type = INPUT_MOUSE;
    inputs[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(3, inputs, sizeof(INPUT)) == 3;
}

void test_invalid_start_arguments_fail_without_leaking_a_worker() {
    leonidaradio::hud::HudOverlayOptions options;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    auto scene = make_scene();
    scene.spacing_percent = -51;
    CHECK(leonidaradio::hud::HudOverlay::start(
              scene, options, overlay, 1000) == leonidaradio::hud::OverlayError::invalid_argument);
    CHECK(overlay == nullptr);

    scene = make_scene();
    scene.font_path = (source_root() / "demos" / "hud" / "not-maple.ttf").wstring();
    const auto error = leonidaradio::hud::HudOverlay::start(scene, options, overlay, 3000);
    CHECK(error == leonidaradio::hud::OverlayError::font_file_not_found);
    CHECK(overlay == nullptr);

    scene = make_scene();
    scene.font_path = (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
    scene.expected_family = L"Not Maple";
    CHECK(leonidaradio::hud::HudOverlay::start(scene, options, overlay, 3000) ==
          leonidaradio::hud::OverlayError::font_family_mismatch);
    CHECK(overlay == nullptr);

    scene = make_scene();
    scene.lines[0].text.assign(1, static_cast<wchar_t>(0xD800));
    CHECK(leonidaradio::hud::HudOverlay::start(scene, options, overlay, 3000) ==
          leonidaradio::hud::OverlayError::invalid_argument);
    CHECK(overlay == nullptr);

    scene = make_scene();
    scene.lines[0].text = L"\uAC00";
    CHECK(leonidaradio::hud::HudOverlay::start(scene, options, overlay, 3000) ==
          leonidaradio::hud::OverlayError::font_missing_glyph);
    CHECK(overlay == nullptr);

    scene = make_scene();
    options.adapter_name = L"LeonidaRadio Nonexistent Adapter";
    options.allow_warp_fallback = false;
    const auto graphics_error =
        leonidaradio::hud::HudOverlay::start(scene, options, overlay, 3000);
    CHECK(graphics_error == leonidaradio::hud::OverlayError::graphics_unavailable);
    CHECK(overlay == nullptr);
    CHECK(find_overlay_window() == nullptr);
}

void test_failed_graphics_start_accepts_stop_and_leaves_no_worker() {
    std::atomic<int> observer_exits{0};
    leonidaradio::hud::HudOverlayOptions options;
    options.adapter_name = L"LeonidaRadio Nonexistent Adapter";
    options.allow_warp_fallback = false;
    options.exit_observer = [](void* context) noexcept {
        static_cast<std::atomic<int>*>(context)->fetch_add(1, std::memory_order_acq_rel);
    };
    options.exit_observer_context = &observer_exits;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    for (int attempt = 0; attempt < 2; ++attempt) {
        CHECK(leonidaradio::hud::HudOverlay::start(
                  make_scene(), options, overlay, 3000) ==
              leonidaradio::hud::OverlayError::graphics_unavailable);
        CHECK(overlay == nullptr);
    }
    CHECK(observer_exits.load(std::memory_order_acquire) == 2);
    CHECK(find_overlay_window() == nullptr);
}

void test_immediate_stop_during_start_is_non_blocking_and_leaves_no_window() {
    std::atomic<int> observer_exits{0};
    leonidaradio::hud::HudOverlayOptions options;
    options.hold_module_reference = false;
    options.exit_observer = [](void* context) noexcept {
        static_cast<std::atomic<int>*>(context)->fetch_add(1, std::memory_order_acq_rel);
    };
    options.exit_observer_context = &observer_exits;
    for (int attempt = 0; attempt < 12; ++attempt) {
        std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
        const auto error = leonidaradio::hud::HudOverlay::start(
            make_scene(), options, overlay, 4000);
        CHECK(error == leonidaradio::hud::OverlayError::none);
        if (!overlay) {
            continue;
        }
        overlay->request_stop();
        const ULONGLONG started = GetTickCount64();
        CHECK(overlay->wait_until_exited(5000));
        CHECK(GetTickCount64() - started < 5000);
        const auto stopped = overlay->diagnostics();
        CHECK(stopped.worker_exited);
        CHECK(!stopped.running);
        CHECK(!stopped.visible);
        overlay.reset();
        CHECK(observer_exits.load(std::memory_order_acquire) == attempt + 1);
        CHECK(find_overlay_window() == nullptr);
    }
}

void test_concurrent_scene_updates_and_stop_do_not_race_the_worker() {
    std::atomic<int> observer_exits{0};
    leonidaradio::hud::HudOverlayOptions options;
    options.exit_observer = [](void* context) noexcept {
        static_cast<std::atomic<int>*>(context)->fetch_add(1, std::memory_order_acq_rel);
    };
    options.exit_observer_context = &observer_exits;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto error = leonidaradio::hud::HudOverlay::start(
        make_scene(), options, overlay, 5000);
    CHECK(error == leonidaradio::hud::OverlayError::none);
    if (!overlay) {
        return;
    }
    std::atomic<bool> stop{false};
    std::thread updater([&]() {
        leonidaradio::hud::HudScene scene = make_scene();
        for (int index = 0; index < 80 && !stop.load(std::memory_order_acquire); ++index) {
            scene.lines[0].text = L"并发场景更新 Example " + std::to_wstring(index) + L" 海岸公路";
            scene.lines[0].design_font_size = 22.0 + static_cast<double>(index % 8);
            (void)overlay->set_scene(scene);
            Sleep(1);
        }
    });
    std::thread stopper([&]() {
        Sleep(12);
        overlay->request_stop();
        stop.store(true, std::memory_order_release);
    });
    updater.join();
    stopper.join();
    CHECK(overlay->wait_until_exited(5000));
    CHECK(observer_exits.load(std::memory_order_acquire) == 1);
    CHECK(!overlay->set_scene(make_scene()));
    overlay.reset();
    CHECK(find_overlay_window() == nullptr);
}

void test_pinned_target_hides_when_it_is_not_the_foreground_window() {
    HostWindow host;
    CHECK(host.create(80, 80, 1000, 700, RGB(24, 40, 74)));
    if (host.hwnd == nullptr) {
        return;
    }
    HostWindow other;
    CHECK(other.create(180, 180, 1000, 700, RGB(24, 40, 74)));
    if (other.hwnd == nullptr) {
        return;
    }
    bring_to_foreground(other.hwnd);

    leonidaradio::hud::HudOverlayOptions options;
    options.target_window = host.hwnd;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto error = leonidaradio::hud::HudOverlay::start(
        make_scene(), options, overlay, 5000);
    CHECK(error == leonidaradio::hud::OverlayError::none);
    CHECK(overlay != nullptr);
    if (!overlay) {
        return;
    }
    pump_messages(350);
    const auto diagnostics = overlay->diagnostics();
    CHECK(GetForegroundWindow() != host.hwnd);
    CHECK(!diagnostics.visible);
    CHECK(diagnostics.commit_count == 0);
    CHECK(find_overlay_window() != nullptr);
    overlay->request_stop();
    CHECK(overlay->wait_until_exited(5000));
    overlay.reset();
    CHECK(find_overlay_window() == nullptr);
}

void test_hidden_and_non_renderable_start_scenes_are_valid_and_hide() {
    leonidaradio::hud::HudOverlayOptions options;
    const auto try_scene = [&](leonidaradio::hud::HudScene scene, const char* label) {
        std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
        const auto error = leonidaradio::hud::HudOverlay::start(scene, options, overlay, 5000);
        CHECK(error == leonidaradio::hud::OverlayError::none);
        if (!overlay) {
            std::fprintf(stderr, "scene '%s' did not start\n", label);
            return;
        }
        pump_messages(250);
        const auto diagnostics = overlay->diagnostics();
        CHECK(!diagnostics.visible);
        overlay->request_stop();
        CHECK(overlay->wait_until_exited(5000));
        overlay.reset();
    };

    auto zero_opacity = make_scene();
    zero_opacity.lines[0].opacity = 0.0;
    zero_opacity.lines[1].opacity = 0.0;
    try_scene(zero_opacity, "zero-opacity");

    auto hidden_empty = make_scene();
    hidden_empty.visible = false;
    hidden_empty.lines.clear();
    try_scene(hidden_empty, "hidden-empty");

    auto empty_line = make_scene();
    empty_line.lines = {leonidaradio::hud::HudLineSpec{}};
    try_scene(empty_line, "empty-line");
}

void test_scene_cannot_change_the_private_font_identity() {
    leonidaradio::hud::HudOverlayOptions options;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto scene = make_scene();
    CHECK(leonidaradio::hud::HudOverlay::start(scene, options, overlay, 5000) ==
          leonidaradio::hud::OverlayError::none);
    if (!overlay) {
        return;
    }

    auto changed_family = scene;
    changed_family.expected_family = L"Not Maple";
    CHECK(!overlay->set_scene(changed_family));

    auto changed_path = scene;
    changed_path.font_path = (source_root() / "demos" / "hud" / "other.ttf").wstring();
    CHECK(!overlay->set_scene(changed_path));
    CHECK(overlay->set_scene(scene));

    overlay->request_stop();
    CHECK(overlay->wait_until_exited(5000));
    overlay.reset();
}

void test_dynamic_scene_missing_glyph_fails_closed_with_diagnostics() {
    leonidaradio::hud::HudOverlayOptions options;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto scene = make_scene();
    CHECK(leonidaradio::hud::HudOverlay::start(scene, options, overlay, 5000) ==
          leonidaradio::hud::OverlayError::none);
    if (!overlay) {
        return;
    }

    auto missing = scene;
    missing.lines[0].text = L"\uAC00";
    CHECK(overlay->set_scene(missing));
    leonidaradio::hud::HudOverlayDiagnostics diagnostics;
    CHECK(wait_until(2500, [&]() {
        diagnostics = overlay->diagnostics();
        return diagnostics.scene_revision >= 2 && !diagnostics.last_error.empty();
    }));
    CHECK(!diagnostics.visible);
    CHECK(diagnostics.last_error.find("glyph") != std::string::npos ||
          diagnostics.last_error.find("覆盖") != std::string::npos);

    overlay->request_stop();
    CHECK(overlay->wait_until_exited(5000));
    overlay.reset();
}

void test_real_overlay_window_lifecycle_cache_and_input() {
    if (!composition_enabled()) {
        return;
    }
    HostWindow host;
    if (!host.create(80, 80, 1400, 860, RGB(24, 40, 74)) || host.hwnd == nullptr) {
        skip_environment("test host window could not be created");
        return;
    }
    if (!bring_to_foreground(host.hwnd)) {
        skip_environment("test host window could not become foreground");
        return;
    }
    pump_messages(100);

    std::atomic<int> observer_exits{0};
    leonidaradio::hud::HudOverlayOptions options;
    options.hold_module_reference = false;
    options.exit_observer = [](void* context) noexcept {
        static_cast<std::atomic<int>*>(context)->fetch_add(1, std::memory_order_acq_rel);
    };
    options.exit_observer_context = &observer_exits;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto scene = make_scene();
    const auto start_error = leonidaradio::hud::HudOverlay::start(scene, options, overlay, 5000);
    CHECK(start_error == leonidaradio::hud::OverlayError::none);
    CHECK(overlay != nullptr);
    if (!overlay) {
        return;
    }

    auto initial = overlay->diagnostics();
    CHECK(initial.running);
    CHECK(initial.window_created);
    CHECK(initial.graphics_ready);
    CHECK(initial.font_family == "Maple Mono CN");
    CHECK(initial.backend == "directcomposition-bgra-premultiplied");
    CHECK(!initial.adapter_name.empty());

    leonidaradio::hud::HudOverlayDiagnostics diagnostics;
    CHECK(wait_visible_and_committed(overlay, 0, diagnostics));
    CHECK(diagnostics.visible);
    CHECK(diagnostics.draw_count == 1);
    CHECK(diagnostics.commit_count == 1);
    CHECK(diagnostics.line_layout_builds == 2);
    CHECK(diagnostics.layout_cache_hits == 0);
    CHECK(diagnostics.target_client_width > 160);
    CHECK(diagnostics.target_client_height > 90);
    CHECK(diagnostics.surface_width == diagnostics.target_client_width);
    CHECK(diagnostics.surface_height == diagnostics.target_client_height);
    CHECK(diagnostics.window_dpi > 0);
    const RECT host_client = expected_client_screen_rect(host.hwnd);
    CHECK(same_rect(host_client, diagnostics.target_client_screen));
    CHECK(same_rect(host_client, diagnostics.overlay_window_rect));
    const double expected_scale = std::min(
        diagnostics.target_client_width / 1920.0,
        diagnostics.target_client_height / 1080.0);
    CHECK(std::abs(diagnostics.layout_scale - expected_scale) < 1e-9);
    // The centered stage follows the actual client size and gets a
    // letterbox when the window is not 16:9, matching fitStage().
    CHECK(std::abs(diagnostics.layout_offset_x -
                   std::round((diagnostics.target_client_width - 1920.0 * expected_scale) / 2.0)) < 1e-9);
    CHECK(std::abs(diagnostics.layout_offset_y -
                   std::round((diagnostics.target_client_height - 1080.0 * expected_scale) / 2.0)) < 1e-9);

    const HWND overlay_hwnd = find_overlay_window();
    CHECK(overlay_hwnd != nullptr);
    if (overlay_hwnd != nullptr) {
        CHECK(IsWindowVisible(overlay_hwnd) != FALSE);
        const LONG_PTR style = GetWindowLongPtrW(overlay_hwnd, GWL_STYLE);
        const LONG_PTR ex_style = GetWindowLongPtrW(overlay_hwnd, GWL_EXSTYLE);
        CHECK((style & WS_POPUP) != 0);
        CHECK((ex_style & WS_EX_NOREDIRECTIONBITMAP) != 0);
        CHECK((ex_style & WS_EX_NOACTIVATE) != 0);
        CHECK((ex_style & WS_EX_TOOLWINDOW) != 0);
        CHECK((ex_style & WS_EX_TRANSPARENT) != 0);
        CHECK((ex_style & WS_EX_LAYERED) != 0);
        CHECK((ex_style & WS_EX_TOPMOST) != 0);
        RECT window_rect{};
        CHECK(GetWindowRect(overlay_hwnd, &window_rect) != FALSE);
        CHECK(same_rect(window_rect, host_client));
        CHECK(SendMessageW(overlay_hwnd, WM_NCHITTEST, 0, 0) == HTTRANSPARENT);
        CHECK(SendMessageW(overlay_hwnd, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    }

    const auto stable = diagnostics;
    CHECK(overlay->set_scene(scene));
    pump_messages(260);
    const auto after_same = overlay->diagnostics();
    CHECK(after_same.scene_revision == stable.scene_revision);
    CHECK(after_same.draw_count == stable.draw_count);
    CHECK(after_same.commit_count == stable.commit_count);
    CHECK(after_same.line_layout_builds == stable.line_layout_builds);
    CHECK(after_same.layout_cache_hits == stable.layout_cache_hits);

    auto recolored = scene;
    recolored.lines[0].color = 0xFF2FE8C8u;
    recolored.lines[1].opacity = 0.45;
    CHECK(overlay->set_scene(recolored));
    CHECK(wait_visible_and_committed(overlay, stable.commit_count, diagnostics));
    CHECK(diagnostics.draw_count == stable.draw_count + 1);
    CHECK(diagnostics.commit_count == stable.commit_count + 1);
    CHECK(diagnostics.line_layout_builds == stable.line_layout_builds);
    CHECK(diagnostics.layout_cache_hits == stable.layout_cache_hits + 2);
    const auto after_color = diagnostics;

    auto resized_text = scene;
    resized_text.lines[0].design_font_size += 12.0;
    resized_text.lines[1].design_font_size += 10.0;
    CHECK(overlay->set_scene(resized_text));
    CHECK(wait_visible_and_committed(overlay, after_color.commit_count, diagnostics));
    CHECK(diagnostics.draw_count == after_color.draw_count + 1);
    CHECK(diagnostics.commit_count == after_color.commit_count + 1);
    CHECK(diagnostics.line_layout_builds == after_color.line_layout_builds + 2);
    CHECK(diagnostics.layout_last_rebuild_reason == "font_size");
    const auto after_size = diagnostics;

    CHECK(overlay->set_scene(scene));
    CHECK(wait_visible_and_committed(overlay, after_size.commit_count, diagnostics));
    CHECK(diagnostics.draw_count == after_size.draw_count + 1);
    CHECK(diagnostics.commit_count == after_size.commit_count + 1);
    CHECK(diagnostics.line_layout_builds == after_size.line_layout_builds);
    CHECK(diagnostics.layout_cache_hits == after_size.layout_cache_hits + 2);
    const auto restored_original = diagnostics;

    auto tight = scene;
    tight.spacing_percent = -50;
    CHECK(overlay->set_scene(tight));
    CHECK(wait_visible_and_committed(overlay, restored_original.commit_count, diagnostics));
    CHECK(diagnostics.line_layout_builds == restored_original.line_layout_builds + 2);
    CHECK(diagnostics.layout_last_rebuild_reason == "spacing");
    CHECK(overlay->set_scene(scene));
    CHECK(wait_visible_and_committed(overlay, diagnostics.commit_count, diagnostics));
    const auto before_move = diagnostics;

    RECT host_rect{};
    CHECK(GetWindowRect(host.hwnd, &host_rect) != FALSE);
    CHECK(SetWindowPos(
              host.hwnd, nullptr, host_rect.left + 48, host_rect.top + 36, 0, 0,
              SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    RECT moved_client{};
    CHECK(wait_until(2500, [&]() {
        moved_client = expected_client_screen_rect(host.hwnd);
        diagnostics = overlay->diagnostics();
        return same_rect(moved_client, diagnostics.overlay_window_rect);
    }));
    CHECK(diagnostics.draw_count == before_move.draw_count);
    CHECK(diagnostics.commit_count == before_move.commit_count);
    CHECK(diagnostics.line_layout_builds == before_move.line_layout_builds);
    if (overlay_hwnd != nullptr) {
        RECT window_rect{};
        CHECK(GetWindowRect(overlay_hwnd, &window_rect) != FALSE);
        CHECK(same_rect(window_rect, moved_client));
    }

    const auto before_resize = diagnostics;
    CHECK(SetWindowPos(
              host.hwnd, nullptr, 0, 0, 1180, 760,
              SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(wait_until(3000, [&]() {
        diagnostics = overlay->diagnostics();
        return diagnostics.commit_count > before_resize.commit_count &&
               diagnostics.surface_width == diagnostics.target_client_width &&
               diagnostics.surface_width != before_resize.surface_width;
    }));
    CHECK(diagnostics.draw_count == before_resize.draw_count + 1);
    CHECK(diagnostics.commit_count == before_resize.commit_count + 1);
    CHECK(diagnostics.line_layout_builds == before_resize.line_layout_builds + 2);
    const double resized_scale = std::min(
        diagnostics.target_client_width / 1920.0,
        diagnostics.target_client_height / 1080.0);
    CHECK(std::abs(diagnostics.layout_scale - resized_scale) < 1e-9);
    CHECK(std::abs(diagnostics.layout_offset_x -
                   std::round((diagnostics.target_client_width - 1920.0 * resized_scale) / 2.0)) < 1e-9);
    CHECK(std::abs(diagnostics.layout_offset_y -
                   std::round((diagnostics.target_client_height - 1080.0 * resized_scale) / 2.0)) < 1e-9);
    const RECT resized_client = expected_client_screen_rect(host.hwnd);
    CHECK(same_rect(resized_client, diagnostics.target_client_screen));
    CHECK(same_rect(resized_client, diagnostics.overlay_window_rect));
    const auto resized = diagnostics;

    auto hidden = scene;
    hidden.visible = false;
    CHECK(overlay->set_scene(hidden));
    CHECK(wait_hidden(overlay, diagnostics));
    CHECK(diagnostics.hide_count == resized.hide_count + 1);
    CHECK(diagnostics.draw_count == resized.draw_count);
    CHECK(diagnostics.commit_count == resized.commit_count);
    CHECK(diagnostics.line_layout_builds == resized.line_layout_builds);
    if (overlay_hwnd != nullptr) {
        CHECK(IsWindowVisible(overlay_hwnd) == FALSE);
    }
    pump_messages(230);
    CHECK(overlay->diagnostics().commit_count == resized.commit_count);

    CHECK(overlay->set_scene(scene));
    CHECK(wait_visible_and_committed(overlay, resized.commit_count, diagnostics));
    CHECK(diagnostics.draw_count == resized.draw_count + 1);
    CHECK(diagnostics.commit_count == resized.commit_count + 1);
    CHECK(diagnostics.line_layout_builds == resized.line_layout_builds);
    const auto shown_again = diagnostics;

    auto empty = scene;
    empty.lines.clear();
    CHECK(overlay->set_scene(empty));
    CHECK(wait_hidden(overlay, diagnostics));
    CHECK(diagnostics.hide_count == shown_again.hide_count + 1);
    CHECK(diagnostics.commit_count == shown_again.commit_count);
    CHECK(overlay->set_scene(scene));
    CHECK(wait_visible_and_committed(overlay, shown_again.commit_count, diagnostics));
    const auto before_focus_loss = diagnostics;

    HostWindow blocker;
    if (!blocker.create(
            180, 180, 320, 220, RGB(110, 40, 20),
            WS_EX_TOOLWINDOW | WS_EX_TOPMOST, WS_POPUP | WS_VISIBLE) ||
        blocker.hwnd == nullptr) {
        skip_environment("focus blocker window could not be created");
    }
    if (blocker.hwnd != nullptr) {
        const bool focused = wait_until(1200, [&]() {
            SetForegroundWindow(blocker.hwnd);
            return GetForegroundWindow() == blocker.hwnd;
        });
        if (!focused) {
            skip_environment("focus blocker could not become foreground");
        } else {
            CHECK(wait_hidden(overlay, diagnostics));
            CHECK(diagnostics.hide_count == before_focus_loss.hide_count + 1);
            CHECK(diagnostics.commit_count == before_focus_loss.commit_count);
            if (overlay_hwnd != nullptr) {
                CHECK(IsWindowVisible(overlay_hwnd) == FALSE);
            }
        }
    }
    if (bring_to_foreground(host.hwnd)) {
        CHECK(wait_visible_and_committed(overlay, before_focus_loss.commit_count, diagnostics));
        CHECK(diagnostics.draw_count == before_focus_loss.draw_count + 1);
        CHECK(diagnostics.line_layout_builds == before_focus_loss.line_layout_builds);
    } else {
        skip_environment("host window could not regain foreground");
    }
    const auto before_minimize = diagnostics;

    ShowWindow(host.hwnd, SW_MINIMIZE);
    if (!wait_until(1000, [&host]() { return IsIconic(host.hwnd) != FALSE; })) {
        skip_environment("test host window could not be minimized");
    } else {
        CHECK(wait_hidden(overlay, diagnostics));
        CHECK(diagnostics.hide_count == before_minimize.hide_count + 1);
        CHECK(diagnostics.commit_count == before_minimize.commit_count);
    }
    ShowWindow(host.hwnd, SW_RESTORE);
    if (bring_to_foreground(host.hwnd)) {
        CHECK(wait_visible_and_committed(overlay, before_minimize.commit_count, diagnostics));
        CHECK(diagnostics.draw_count == before_minimize.draw_count + 1);
        CHECK(diagnostics.line_layout_builds == before_minimize.line_layout_builds);
    } else {
        skip_environment("restored host window could not become foreground");
    }

    RECT client{};
    CHECK(GetClientRect(host.hwnd, &client) != FALSE);
    const int client_width = client.right - client.left;
    const int client_height = client.bottom - client.top;
    POINT text_client{-1, -1};
    CHECK(caption_glyph_point(diagnostics, text_client));
    POINT blank_client{std::max(6, client_width - 80), std::max(6, client_height - 80)};
    POINT text_screen = text_client;
    POINT blank_screen = blank_client;
    CHECK(ClientToScreen(host.hwnd, &text_screen) != FALSE);
    CHECK(ClientToScreen(host.hwnd, &blank_screen) != FALSE);
    const int clicks_before = host.clicks.load(std::memory_order_acquire);
    const bool text_injected = inject_click(text_screen);
    const bool text_reached = text_injected && wait_until(1200, [&]() {
        return host.clicks.load(std::memory_order_acquire) >= clicks_before + 1;
    });
    const POINT click_after_text = host.last_click;
    const bool blank_injected = inject_click(blank_screen);
    const bool blank_reached = blank_injected && wait_until(1200, [&]() {
        return host.clicks.load(std::memory_order_acquire) >= clicks_before + 2;
    });
    const POINT click_after_blank = host.last_click;
    if (!text_injected || !blank_injected) {
        skip_environment("SendInput is denied or unsupported");
    } else {
        HWND hit_t = WindowFromPoint(text_screen);
        HWND hit_b = WindowFromPoint(blank_screen);
        CHECK(hit_t == host.hwnd);
        CHECK(hit_b == host.hwnd);
        CHECK(text_reached);
        CHECK(std::abs(click_after_text.x - text_client.x) <= 2 &&
              std::abs(click_after_text.y - text_client.y) <= 2);
        CHECK(blank_reached);
        CHECK(std::abs(click_after_blank.x - blank_client.x) <= 2 &&
              std::abs(click_after_blank.y - blank_client.y) <= 2);
        CHECK(GetForegroundWindow() == host.hwnd);
    }

    overlay->request_stop();
    CHECK(overlay->wait_until_exited(5000));
    CHECK(observer_exits.load(std::memory_order_acquire) == 1);
    const auto stopped = overlay->diagnostics();
    CHECK(stopped.worker_exited);
    CHECK(!stopped.running);
    CHECK(!stopped.visible);
    CHECK(!stopped.graphics_ready);
    CHECK(find_overlay_window() == nullptr);
    overlay.reset();
    pump_messages(250);
    CHECK(observer_exits.load(std::memory_order_acquire) == 1);
}

}  // namespace

int main() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        std::fprintf(stderr, "COM init failed: 0x%08lX\n", static_cast<unsigned long>(com));
        return 1;
    }
    test_invalid_start_arguments_fail_without_leaking_a_worker();
    test_failed_graphics_start_accepts_stop_and_leaves_no_worker();
    test_immediate_stop_during_start_is_non_blocking_and_leaves_no_window();
    test_concurrent_scene_updates_and_stop_do_not_race_the_worker();
    test_pinned_target_hides_when_it_is_not_the_foreground_window();
    test_hidden_and_non_renderable_start_scenes_are_valid_and_hide();
    test_scene_cannot_change_the_private_font_identity();
    test_dynamic_scene_missing_glyph_fails_closed_with_diagnostics();
    test_real_overlay_window_lifecycle_cache_and_input();
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d overlay test checks failed\n", failures);
        return 1;
    }
    if (environment_unsupported) {
        std::puts("HUD overlay tests skipped: desktop composition prerequisites unavailable.");
        return 77;
    }
    std::puts("HUD overlay behavior tests passed.");
    return 0;
}
