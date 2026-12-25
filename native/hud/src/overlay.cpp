#include "leonidaradio/hud/overlay.hpp"

#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"
#include "leonidaradio/hud/render.hpp"

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace leonidaradio::hud {

namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClassNamePrefix[] = L"LeonidaRadioHudNativeOverlay";
constexpr UINT kGeometryIntervalMs = 33;
constexpr char kRequiredSample[] =
    "海岸公路畅通，在旧餐馆旁会合。 Late night radio on the coastal road. 123";
constexpr char kBackendName[] = "directcomposition-bgra-premultiplied";
constexpr char kGlyphCoverageError[] =
    "scene glyph coverage failed: Maple private font missing required glyph";

std::uint64_t now_microseconds() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

OverlayError map_font_error(FontLoadError error) noexcept {
    switch (error) {
        case FontLoadError::none:
            return OverlayError::none;
        case FontLoadError::file_not_found:
            return OverlayError::font_file_not_found;
        case FontLoadError::unsupported_file:
            return OverlayError::font_unsupported;
        case FontLoadError::invalid_face:
            return OverlayError::font_invalid_face;
        case FontLoadError::family_mismatch:
            return OverlayError::font_family_mismatch;
        case FontLoadError::missing_glyph:
            return OverlayError::font_missing_glyph;
        case FontLoadError::factory_unavailable:
            return OverlayError::directwrite_unavailable;
    }
    return OverlayError::directwrite_unavailable;
}

bool same_scene(const HudScene& left, const HudScene& right) noexcept {
    if (left.font_path != right.font_path ||
        left.expected_family != right.expected_family ||
        left.spacing_percent != right.spacing_percent ||
        left.visible != right.visible ||
        left.style != right.style ||
        left.lines.size() != right.lines.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.lines.size(); ++index) {
        const HudLineSpec& first = left.lines[index];
        const HudLineSpec& second = right.lines[index];
        if (first.text != second.text ||
            first.design_font_size != second.design_font_size ||
            first.design_center_x != second.design_center_x ||
            first.design_baseline_y != second.design_baseline_y ||
            first.color != second.color ||
            first.opacity != second.opacity) {
            return false;
        }
    }
    return true;
}

bool same_rect(const RECT& left, const RECT& right) noexcept {
    return left.left == right.left && left.top == right.top &&
           left.right == right.right && left.bottom == right.bottom;
}

bool valid_scene(const HudScene& scene) noexcept {
    return !scene.font_path.empty() && !scene.expected_family.empty() &&
           scene.spacing_percent >= -50 && scene.spacing_percent <= 0 &&
           scene.lines.size() <= 4096;
}

bool has_renderable_lines(const HudScene& scene) noexcept {
    for (const HudLineSpec& line : scene.lines) {
        if (!line.text.empty() && line.opacity > 0.0) {
            return true;
        }
    }
    return false;
}

char32_t decode_utf32(const wchar_t* value, std::size_t size, std::size_t& index) noexcept {
    const wchar_t first = value[index++];
    if (first >= 0xD800 && first <= 0xDBFF && index < size) {
        const wchar_t second = value[index];
        if (second >= 0xDC00 && second <= 0xDFFF) {
            ++index;
            return 0x10000u + ((static_cast<char32_t>(first) - 0xD800u) << 10) +
                   (static_cast<char32_t>(second) - 0xDC00u);
        }
    }
    return static_cast<char32_t>(first);
}

bool font_covers_scene(const MapleFont& font, const HudScene& scene) noexcept {
    for (const HudLineSpec& line : scene.lines) {
        if (line.text.empty()) {
            continue;
        }
        for (std::size_t index = 0; index < line.text.size();) {
            const char32_t code_point = decode_utf32(line.text.data(), line.text.size(), index);
            if (code_point >= 0x3400u && code_point <= 0x4DBFu ||
                code_point >= 0x4E00u && code_point <= 0x9FFFu ||
                code_point >= 0xF900u && code_point <= 0xFAFFu ||
                code_point >= 0x20000u && code_point <= 0x3134Fu) {
                if (font.glyph_index(static_cast<std::uint32_t>(code_point)) == 0) {
                    return false;
                }
            } else if (code_point != 0 &&
                       font.glyph_index(static_cast<std::uint32_t>(code_point)) == 0) {
                return false;
            }
        }
    }
    return true;
}

bool has_valid_text_encoding(const HudScene& scene) noexcept {
    for (const HudLineSpec& line : scene.lines) {
        for (std::size_t index = 0; index < line.text.size(); ++index) {
            const wchar_t value = line.text[index];
            if (value >= 0xD800 && value <= 0xDBFF) {
                if (index + 1 >= line.text.size()) {
                    return false;
                }
                const wchar_t low = line.text[index + 1];
                if (low < 0xDC00 || low > 0xDFFF) {
                    return false;
                }
                ++index;
            } else if (value >= 0xDC00 && value <= 0xDFFF) {
                return false;
            }
        }
    }
    return true;
}

bool valid_start_scene(const HudScene& scene) noexcept {
    if (!valid_scene(scene)) {
        return false;
    }
    if (!has_valid_text_encoding(scene)) {
        return false;
    }
    for (const HudLineSpec& line : scene.lines) {
        if (!std::isfinite(line.design_font_size) || line.design_font_size <= 0.0 ||
            !std::isfinite(line.design_center_x) ||
            !std::isfinite(line.design_baseline_y) ||
            !std::isfinite(line.opacity) || line.opacity < 0.0 || line.opacity > 1.0) {
            return false;
        }
    }
    return true;
}

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string output(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), size, nullptr, nullptr);
    return output;
}

class ScopedCom {
public:
    ScopedCom() noexcept {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized_ = SUCCEEDED(result);
        succeeded_ = SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
    }
    ~ScopedCom() {
        if (initialized_) {
            CoUninitialize();
        }
    }
    ScopedCom(const ScopedCom&) = delete;
    ScopedCom& operator=(const ScopedCom&) = delete;

    [[nodiscard]] bool succeeded() const noexcept { return succeeded_; }

private:
    bool initialized_ = false;
    bool succeeded_ = false;
};

struct GraphicsState {
    ComPtr<ID3D11Device> d3d;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext> d2d_context;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDCompositionSurface> surface;
    std::uint32_t surface_width = 0;
    std::uint32_t surface_height = 0;
    std::string adapter_name;
    bool warp_device = false;

    void reset_surface() noexcept {
        if (d2d_context != nullptr) {
            d2d_context->SetTarget(nullptr);
        }
        if (visual != nullptr) {
            visual->SetContent(nullptr);
        }
        surface.Reset();
        surface_width = 0;
        surface_height = 0;
    }

    void reset_device() noexcept {
        reset_surface();
        visual.Reset();
        target.Reset();
        composition.Reset();
        d2d_context.Reset();
        d2d_device.Reset();
        d2d_factory.Reset();
        dxgi.Reset();
        d3d.Reset();
        adapter_name.clear();
        warp_device = false;
    }
};

struct OverlayWindow {
    HWND window = nullptr;
    std::wstring class_name;
    HINSTANCE instance = nullptr;
    bool class_registered = false;
    bool* module_unload_safe = nullptr;

    ~OverlayWindow();
};

LRESULT CALLBACK overlay_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ACTIVATE:
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SETCURSOR:
            return TRUE;
        default:
            return DefWindowProcW(window, message, wparam, lparam);
    }
}

bool create_overlay_window(OverlayWindow& state, HINSTANCE instance) {
    HMODULE owner = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&overlay_window_proc),
            &owner) == FALSE ||
        owner == nullptr) {
        owner = instance;
    }
    state.class_name = std::wstring(kWindowClassNamePrefix) + L"." +
                       std::to_wstring(GetCurrentProcessId()) + L"." +
                       std::to_wstring(GetCurrentThreadId()) + L"." +
                       std::to_wstring(reinterpret_cast<std::uintptr_t>(&state));
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &overlay_window_proc;
    window_class.hInstance = owner;
    window_class.lpszClassName = state.class_name.c_str();
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (RegisterClassExW(&window_class) == 0) {
        return false;
    }
    state.class_registered = true;
    state.instance = owner;
    state.window = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
            WS_EX_TRANSPARENT | WS_EX_TOPMOST,
        state.class_name.c_str(),
        L"LeonidaRadio HUD",
        WS_POPUP,
        0,
        0,
        1,
        1,
        nullptr,
        nullptr,
        owner,
        nullptr);
    if (state.window == nullptr) {
        UnregisterClassW(state.class_name.c_str(), state.instance);
        state.class_registered = false;
        state.class_name.clear();
        return false;
    }
    return true;
}

void destroy_overlay_window(OverlayWindow& state) noexcept {
    if (state.window != nullptr) {
        ShowWindow(state.window, SW_HIDE);
        if (DestroyWindow(state.window) == FALSE) {
            // Keep the original HWND so teardown can retry instead of leaking
            // a live window whose class would then be referenced by a new one.
            return;
        }
        state.window = nullptr;
    }
    if (state.class_registered) {
        UnregisterClassW(state.class_name.c_str(), state.instance);
        state.class_registered = false;
    }
    state.class_name.clear();
}

OverlayWindow::~OverlayWindow() {
    destroy_overlay_window(*this);
    if ((window != nullptr || class_registered) && module_unload_safe != nullptr) {
        // Never unload a module whose window procedure can still be called.
        // Keeping this module reference alive is safer than leaving a live
        // window pointing at unmapped code.
        *module_unload_safe = false;
    }
}

bool create_graphics(GraphicsState& graphics, HWND overlay,
                     const HudOverlayOptions& options) {
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL requested_levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL actual_level = D3D_FEATURE_LEVEL_11_0;
    HRESULT result = E_FAIL;
    auto try_hardware = [&]() -> bool {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
            return false;
        }
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(index, adapter.GetAddressOf()))) {
                break;
            }
            DXGI_ADAPTER_DESC1 description{};
            if (FAILED(adapter->GetDesc1(&description))) {
                continue;
            }
            if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                continue;
            }
            if (!options.adapter_name.empty() && options.adapter_name != description.Description) {
                continue;
            }
            result = D3D11CreateDevice(
                adapter.Get(),
                D3D_DRIVER_TYPE_UNKNOWN,
                nullptr,
                flags,
                requested_levels,
                static_cast<UINT>(std::size(requested_levels)),
                D3D11_SDK_VERSION,
                graphics.d3d.GetAddressOf(),
                &actual_level,
                nullptr);
            if (SUCCEEDED(result)) {
                graphics.adapter_name = wide_to_utf8(description.Description);
                return true;
            }
            if (!options.adapter_name.empty()) {
                break;
            }
        }
        return false;
    };
    if (!try_hardware() && options.allow_warp_fallback) {
        result = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            flags,
            requested_levels,
            static_cast<UINT>(std::size(requested_levels)),
            D3D11_SDK_VERSION,
            graphics.d3d.GetAddressOf(),
            &actual_level,
            nullptr);
        if (SUCCEEDED(result)) {
            graphics.warp_device = true;
            graphics.adapter_name = "Microsoft Basic Render Driver (WARP)";
        }
    }
    if (FAILED(result) || FAILED(graphics.d3d.As(&graphics.dxgi))) {
        graphics.reset_device();
        return false;
    }
    if (FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory1),
            nullptr,
            reinterpret_cast<void**>(graphics.d2d_factory.GetAddressOf()))) ||
        FAILED(graphics.d2d_factory->CreateDevice(
            graphics.dxgi.Get(), graphics.d2d_device.GetAddressOf())) ||
        FAILED(graphics.d2d_device->CreateDeviceContext(
            D2D1_DEVICE_CONTEXT_OPTIONS_NONE, graphics.d2d_context.GetAddressOf())) ||
        FAILED(DCompositionCreateDevice(
            graphics.dxgi.Get(), IID_PPV_ARGS(graphics.composition.GetAddressOf()))) ||
        FAILED(graphics.composition->CreateTargetForHwnd(
            overlay, TRUE, graphics.target.GetAddressOf())) ||
        FAILED(graphics.composition->CreateVisual(graphics.visual.GetAddressOf())) ||
        FAILED(graphics.target->SetRoot(graphics.visual.Get()))) {
        graphics.reset_device();
        return false;
    }
    return true;
}

bool ensure_surface(GraphicsState& graphics, std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0 || graphics.composition == nullptr ||
        graphics.visual == nullptr) {
        return false;
    }
    if (graphics.surface != nullptr && graphics.surface_width == width &&
        graphics.surface_height == height) {
        return true;
    }
    graphics.reset_surface();
    if (FAILED(graphics.composition->CreateSurface(
            width,
            height,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_ALPHA_MODE_PREMULTIPLIED,
            graphics.surface.GetAddressOf())) ||
        FAILED(graphics.visual->SetContent(graphics.surface.Get()))) {
        graphics.reset_surface();
        return false;
    }
    graphics.surface_width = width;
    graphics.surface_height = height;
    return true;
}

enum class DrawOutcome {
    ok,
    target_lost,
    failed,
};

DrawOutcome draw_scene(GraphicsState& graphics, NativeTextRenderer& renderer,
                       TextLayoutCache& layouts, const HudScene& scene,
                       std::uint32_t width, std::uint32_t height,
                       HudOverlayDiagnostics& diagnostics) {
    if (!ensure_surface(graphics, width, height)) {
        return DrawOutcome::failed;
    }
    const std::uint64_t started = now_microseconds();
    const DesignStage stage = fit_design_stage(width, height);
    const double scale = stage.scale;
    std::vector<std::shared_ptr<const LineLayout>> line_layouts;
    line_layouts.reserve(scene.lines.size());
    for (const HudLineSpec& line : scene.lines) {
        if (line.opacity <= 0.0 || line.text.empty()) {
            continue;
        }
        line_layouts.push_back(layouts.layout_line(
            line.text,
            TextStyle{
                .font_size = line.design_font_size * scale,
                .spacing_percent = scene.spacing_percent,
                .minimum_gap_em = 0.02,
                .text_color = line.color}));
    }

    ComPtr<IDXGISurface> dxgi_surface;
    POINT update_offset{};
    HRESULT result = graphics.surface->BeginDraw(
        nullptr,
        __uuidof(IDXGISurface),
        reinterpret_cast<void**>(dxgi_surface.GetAddressOf()),
        &update_offset);
    if (FAILED(result)) {
        return DrawOutcome::failed;
    }
    ComPtr<ID2D1Bitmap1> bitmap;
    const D2D1_BITMAP_PROPERTIES1 bitmap_properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    result = graphics.d2d_context->CreateBitmapFromDxgiSurface(
        dxgi_surface.Get(), &bitmap_properties, bitmap.GetAddressOf());
    if (FAILED(result)) {
        graphics.surface->EndDraw();
        return DrawOutcome::failed;
    }
    graphics.d2d_context->SetTarget(bitmap.Get());
    graphics.d2d_context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const RenderOutcome clear_outcome = renderer.clear_target(graphics.d2d_context.Get());
    if (clear_outcome != RenderOutcome::ok) {
        graphics.d2d_context->SetTarget(nullptr);
        bitmap.Reset();
        dxgi_surface.Reset();
        graphics.surface->EndDraw();
        return clear_outcome == RenderOutcome::target_lost
            ? DrawOutcome::target_lost : DrawOutcome::failed;
    }
    bool drew_any = false;
    TextShadowStyle shadow;
    shadow.design_scale = scale;
    RadioCaptionBackdrop backdrop;
    if (scene.style == HudSceneStyle::radio_caption) {
        shadow.offset_x = 0.0;
        shadow.offset_y = 2.0;
        shadow.blur_sigma = 2.0;
        shadow.color = 0xFF000000u;
        shadow.second_enabled = true;
        shadow.second_offset_x = 0.0;
        shadow.second_offset_y = 0.0;
        shadow.second_blur_sigma = 7.5;
        shadow.second_color = 0x99000000u;
        // The Demo centers the radial background on the real text block and
        // extends it by `.radio-caption` padding: 15px 37px 21px. LineLayout
        // reports the measured vertical ink bounds; text starts at the
        // centered origin and extends by its laid-out width.
        double text_left = std::numeric_limits<double>::infinity();
        double text_top = std::numeric_limits<double>::infinity();
        double text_right = -std::numeric_limits<double>::infinity();
        double text_bottom = -std::numeric_limits<double>::infinity();
        std::size_t candidate = 0;
        for (const HudLineSpec& line : scene.lines) {
            if (line.opacity <= 0.0 || line.text.empty()) {
                continue;
            }
            const std::shared_ptr<const LineLayout>& line_layout = line_layouts[candidate++];
            if (line_layout == nullptr) {
                continue;
            }
            const double origin_x =
                stage.offset_x + line.design_center_x * scale - line_layout->width / 2.0;
            const double origin_y = stage.offset_y + line.design_baseline_y * scale;
            text_left = std::min(text_left, origin_x);
            text_top = std::min(text_top, origin_y + line_layout->top);
            text_right = std::max(text_right, origin_x + line_layout->width);
            text_bottom = std::max(text_bottom, origin_y + line_layout->bottom);
        }
        if (std::isfinite(text_left) && std::isfinite(text_top) &&
            std::isfinite(text_right) && std::isfinite(text_bottom)) {
            backdrop.left = text_left - 37.0 * scale;
            backdrop.top = text_top - 15.0 * scale;
            backdrop.right = text_right + 37.0 * scale;
            backdrop.bottom = text_bottom + 21.0 * scale;
            const RenderOutcome backdrop_outcome = renderer.draw_radio_caption_backdrop(
                graphics.d2d_context.Get(), backdrop);
            if (backdrop_outcome != RenderOutcome::ok) {
                graphics.d2d_context->SetTarget(nullptr);
                bitmap.Reset();
                dxgi_surface.Reset();
                (void)graphics.surface->EndDraw();
                return backdrop_outcome == RenderOutcome::target_lost
                    ? DrawOutcome::target_lost : DrawOutcome::failed;
            }
        }
    }
    std::size_t layout_index = 0;
    for (std::size_t index = 0; index < scene.lines.size(); ++index) {
        const HudLineSpec& line = scene.lines[index];
        if (line.opacity <= 0.0 || line.text.empty()) {
            continue;
        }
        const std::shared_ptr<const LineLayout>& line_layout = line_layouts[layout_index++];
        if (line_layout == nullptr) {
            continue;
        }
        const double origin_x =
            stage.offset_x + line.design_center_x * scale - line_layout->width / 2.0;
        const double origin_y = stage.offset_y + line.design_baseline_y * scale;
        const RenderOutcome draw_outcome = renderer.draw_glyph_runs(
            graphics.d2d_context.Get(),
            *line_layout,
            origin_x,
            origin_y,
            line.color,
            line.opacity,
            shadow);
        if (draw_outcome != RenderOutcome::ok) {
            graphics.d2d_context->SetTarget(nullptr);
            bitmap.Reset();
            dxgi_surface.Reset();
            (void)graphics.surface->EndDraw();
            return draw_outcome == RenderOutcome::target_lost
                ? DrawOutcome::target_lost : DrawOutcome::failed;
        }
        drew_any = true;
    }
    if (!drew_any) {
        graphics.d2d_context->SetTarget(nullptr);
        bitmap.Reset();
        dxgi_surface.Reset();
        graphics.surface->EndDraw();
        return DrawOutcome::failed;
    }
    graphics.d2d_context->SetTarget(nullptr);
    bitmap.Reset();
    dxgi_surface.Reset();
    const HRESULT surface_result = graphics.surface->EndDraw();
    if (surface_result == D2DERR_RECREATE_TARGET) {
        return DrawOutcome::target_lost;
    }
    if (FAILED(surface_result)) {
        return DrawOutcome::failed;
    }
    if (FAILED(graphics.composition->Commit())) {
        return DrawOutcome::failed;
    }
    const std::uint64_t elapsed = now_microseconds() - started;
    ++diagnostics.draw_count;
    ++diagnostics.commit_count;
    diagnostics.last_draw_microseconds = elapsed;
    diagnostics.max_draw_microseconds =
        std::max(diagnostics.max_draw_microseconds, elapsed);
    diagnostics.surface_width = width;
    diagnostics.surface_height = height;
    return DrawOutcome::ok;
}

RECT client_screen_rect(HWND window) noexcept {
    RECT client{};
    if (window == nullptr || !IsWindow(window) || !GetClientRect(window, &client)) {
        return {};
    }
    POINT top_left{client.left, client.top};
    POINT bottom_right{client.right, client.bottom};
    if (!ClientToScreen(window, &top_left) || !ClientToScreen(window, &bottom_right)) {
        return {};
    }
    return RECT{top_left.x, top_left.y, bottom_right.x, bottom_right.y};
}

HWND valid_target(HWND target, HWND overlay) noexcept;

HWND foreground_target(HWND overlay) noexcept {
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr || foreground == overlay) {
        return nullptr;
    }
    return valid_target(foreground, overlay);
}

HWND foreground_target(HWND overlay, HWND requested) noexcept {
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr || foreground == overlay || foreground != requested) {
        return nullptr;
    }
    return valid_target(requested, overlay);
}

HWND valid_target(HWND target, HWND overlay) noexcept {
    if (target == nullptr || target == overlay) {
        return nullptr;
    }
    if (!IsWindow(target) || !IsWindowVisible(target) || IsIconic(target)) {
        return nullptr;
    }
    if (GetWindow(target, GW_OWNER) != nullptr) {
        return nullptr;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(target, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return nullptr;
    }
    const LONG_PTR ex_style = GetWindowLongPtrW(target, GWL_EXSTYLE);
    if ((ex_style & WS_EX_TOOLWINDOW) != 0 || (ex_style & WS_EX_NOACTIVATE) != 0 ||
        (ex_style & WS_EX_TRANSPARENT) != 0) {
        return nullptr;
    }
    RECT client{};
    if (!GetClientRect(target, &client) ||
        client.right - client.left < 160 || client.bottom - client.top < 90) {
        return nullptr;
    }
    return target;
}

}  // namespace

struct HudOverlayControl {
    std::atomic<std::uint32_t> references{1};
    std::mutex snapshot_mutex;
    HudScene pending_scene;
    std::uint64_t pending_revision = 0;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> worker_finished{false};
    std::atomic<HWND> hwnd{nullptr};
    HANDLE wake_event = nullptr;
    HANDLE ready_event = nullptr;
    HANDLE exited_event = nullptr;
    HMODULE held_module = nullptr;
    HudOverlayOptions options;
    mutable std::mutex diagnostics_mutex;
    HudOverlayDiagnostics diagnostics;
};

namespace {

void add_control_reference(HudOverlayControl* control) noexcept {
    control->references.fetch_add(1, std::memory_order_relaxed);
}

void release_control_reference(HudOverlayControl* control) noexcept {
    if (control->references.fetch_sub(1, std::memory_order_acq_rel) != 1) {
        return;
    }
    if (control->ready_event != nullptr) {
        CloseHandle(control->ready_event);
    }
    if (control->wake_event != nullptr) {
        CloseHandle(control->wake_event);
    }
    if (control->exited_event != nullptr) {
        CloseHandle(control->exited_event);
    }
    delete control;
}

void publish_diagnostics(HudOverlayControl* control,
                         const HudOverlayDiagnostics& state) noexcept {
    try {
        std::lock_guard lock(control->diagnostics_mutex);
        control->diagnostics = state;
    } catch (...) {
    }
}

void publish_layout_stats(HudOverlayControl* control,
                          const TextLayoutCache* layouts) noexcept {
    if (layouts == nullptr) {
        return;
    }
    const LayoutStatistics& stats = layouts->statistics();
    try {
        std::lock_guard lock(control->diagnostics_mutex);
        control->diagnostics.line_layout_builds = stats.line_layout_builds;
        control->diagnostics.shaping_token_builds = stats.shaping_token_builds;
        control->diagnostics.compressed_han_builds = stats.compressed_han_builds;
        control->diagnostics.layout_cache_entries = stats.cache_entries;
        control->diagnostics.raw_cache_entries = stats.raw_cache_entries;
        control->diagnostics.compressed_cache_entries = stats.compressed_cache_entries;
        control->diagnostics.layout_cache_hits = stats.cache_hits;
        control->diagnostics.layout_last_rebuild_reason = stats.last_rebuild_reason;
    } catch (...) {
    }
}

void signal_control(HudOverlayControl* control, bool stop) noexcept {
    if (stop) {
        control->stop_requested.store(true, std::memory_order_release);
    }
    if (control->wake_event != nullptr) {
        SetEvent(control->wake_event);
    }
}

void finish_worker(HudOverlayControl* control, bool module_unload_safe) noexcept {
    control->hwnd.store(nullptr, std::memory_order_release);
    HMODULE module = control->held_module;
    control->held_module = nullptr;
    if (control->options.exit_observer != nullptr) {
        control->options.exit_observer(control->options.exit_observer_context);
    }
    if (control->ready_event != nullptr) {
        SetEvent(control->ready_event);
    }
    if (control->wake_event != nullptr) {
        SetEvent(control->wake_event);
    }
    control->worker_finished.store(true, std::memory_order_release);
    if (control->exited_event != nullptr) {
        SetEvent(control->exited_event);
    }
    release_control_reference(control);
    if (module != nullptr && module_unload_safe) {
        // All nontrivial worker objects have been unwound before this point.
        FreeLibraryAndExitThread(module, 0);
    }
}

void mark_worker_exception(HudOverlayControl* control) noexcept {
    control->hwnd.store(nullptr, std::memory_order_release);
    try {
        std::lock_guard lock(control->diagnostics_mutex);
        if (!control->diagnostics.running) {
            control->diagnostics.start_error = OverlayError::render_failed;
        }
        control->diagnostics.running = false;
        control->diagnostics.visible = false;
        control->diagnostics.window_created = false;
        control->diagnostics.graphics_ready = false;
        control->diagnostics.overlay_window_rect = {};
        control->diagnostics.worker_exited = true;
        control->diagnostics.last_error = "unexpected HUD worker exception";
    } catch (...) {
    }
}

void run_worker(HudOverlayControl* control, bool& module_unload_safe) {
    HudOverlayDiagnostics state;
    state.running = true;
    state.window_created = false;
    state.graphics_ready = false;
    state.backend = kBackendName;

    const ScopedCom com;
    if (!com.succeeded()) {
        state.running = false;
        state.start_error = OverlayError::device_unavailable;
        state.last_error = "COM initialization failed";
        state.worker_exited = true;
        publish_diagnostics(control, state);
        return;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (control->stop_requested.load(std::memory_order_acquire)) {
        state.running = false;
        state.worker_exited = true;
        publish_diagnostics(control, state);
        return;
    }

    OverlayWindow window;
    window.module_unload_safe = &module_unload_safe;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!create_overlay_window(window, instance)) {
        state.running = false;
        state.start_error = OverlayError::window_create_failed;
        state.last_error = "RegisterClassExW/CreateWindowExW failed";
        state.worker_exited = true;
        publish_diagnostics(control, state);
        return;
    }
    control->hwnd.store(window.window, std::memory_order_release);
    state.window_created = true;
    state.window_dpi = GetDpiForWindow(window.window);
    state.backend = kBackendName;

    std::unique_ptr<MapleFont> font;
    std::unique_ptr<TextLayoutCache> layouts;
    NativeTextRenderer renderer;
    GraphicsState graphics;
    HudScene scene;
    bool has_scene = false;
    std::uint64_t applied_revision = 0;
    std::uint64_t drawn_revision = 0;
    RECT last_window_rect{};
    std::uint32_t last_surface_width = 0;
    std::uint32_t last_surface_height = 0;
    bool shown = false;
    bool drawn_while_visible = false;
    bool retry_graphics = false;
    bool scene_has_missing_glyph = false;
    const char* pending_rebuild_reason = "device";

    const auto read_scene = [&]() {
        std::lock_guard lock(control->snapshot_mutex);
        const std::uint64_t revision = control->pending_revision;
        if (revision == applied_revision) {
            return false;
        }
        scene = control->pending_scene;
        applied_revision = revision;
        has_scene = true;
        scene_has_missing_glyph = false;
        if (font != nullptr && !font_covers_scene(*font, scene)) {
            scene_has_missing_glyph = true;
            state.last_error = kGlyphCoverageError;
        } else if (state.last_error == kGlyphCoverageError) {
            state.last_error.clear();
        }
        state.scene_revision = revision;
        return true;
    };

    const auto initialize_graphics = [&](bool during_startup, const char* reason) -> bool {
        if (!has_scene) {
            return false;
        }
        if (font == nullptr) {
            const FontLoadError font_error = MapleFont::open(
                scene.font_path,
                scene.expected_family,
                kRequiredSample,
                font);
            const OverlayError mapped = map_font_error(font_error);
            OverlayError content_error = OverlayError::none;
            if (mapped == OverlayError::none && font != nullptr) {
                if (!font_covers_scene(*font, scene)) {
                    content_error = OverlayError::font_missing_glyph;
                }
            }
            if (mapped != OverlayError::none || content_error != OverlayError::none ||
                font == nullptr) {
                const OverlayError error = mapped != OverlayError::none ? mapped : content_error;
                if (during_startup) {
                    state.start_error = error != OverlayError::none
                        ? error : OverlayError::font_invalid_face;
                }
                state.last_error = "Maple private font loading failed";
                state.running = false;
                return false;
            }
            layouts = std::make_unique<TextLayoutCache>(*font, 256);
            state.font_family = font->identity().family_name;
        }
        if (layouts == nullptr) {
            layouts = std::make_unique<TextLayoutCache>(*font, 256);
        }
        if (graphics.d3d == nullptr) {
            if (!create_graphics(graphics, window.window, control->options)) {
                if (during_startup) {
                    state.start_error = OverlayError::graphics_unavailable;
                }
                state.last_error = "D3D11/D2D1/DirectComposition creation failed";
                state.running = false;
                return false;
            }
            state.adapter_name = graphics.adapter_name;
            state.warp_software_device = graphics.warp_device;
            ++state.device_rebuilds;
            state.last_rebuild_reason = reason;
        }
        state.graphics_ready = true;
        state.backend = kBackendName;
        return true;
    };

    (void)read_scene();
    if (control->stop_requested.load(std::memory_order_acquire)) {
        destroy_overlay_window(window);
        state.running = false;
        state.worker_exited = true;
        publish_diagnostics(control, state);
        return;
    }
    if (!initialize_graphics(true, "device")) {
        state.running = false;
        state.worker_exited = true;
        destroy_overlay_window(window);
        publish_diagnostics(control, state);
        if (control->ready_event != nullptr) {
            SetEvent(control->ready_event);
        }
        return;
    }
    if (control->stop_requested.load(std::memory_order_acquire)) {
        destroy_overlay_window(window);
        graphics.reset_device();
        layouts.reset();
        font.reset();
        state.running = false;
        state.graphics_ready = false;
        state.worker_exited = true;
        publish_diagnostics(control, state);
        return;
    }
    state.running = true;
    state.worker_exited = false;
    publish_diagnostics(control, state);
    if (control->ready_event != nullptr) {
        SetEvent(control->ready_event);
    }

    for (;;) {
        if (control->stop_requested.load(std::memory_order_acquire)) {
            break;
        }
        if (retry_graphics) {
            retry_graphics = false;
            graphics.reset_device();
            state.graphics_ready = false;
            state.last_rebuild_reason = pending_rebuild_reason;
        }
        read_scene();
        if (has_scene && graphics.d3d == nullptr) {
            if (!initialize_graphics(false, pending_rebuild_reason)) {
                publish_diagnostics(control, state);
                break;
            }
        }
        const HWND target = has_scene
            ? (control->options.target_window != nullptr
                ? foreground_target(window.window, control->options.target_window)
                : foreground_target(window.window))
            : nullptr;
        const RECT target_rect = client_screen_rect(target);
        const std::int64_t width_value =
            static_cast<std::int64_t>(target_rect.right) - target_rect.left;
        const std::int64_t height_value =
            static_cast<std::int64_t>(target_rect.bottom) - target_rect.top;
        const std::uint32_t width =
            width_value > 0 && width_value <= 16384
            ? static_cast<std::uint32_t>(width_value) : 0;
        const std::uint32_t height =
            height_value > 0 && height_value <= 16384
            ? static_cast<std::uint32_t>(height_value) : 0;
        const bool target_ok = target != nullptr && width >= 160 && height >= 90;
        const bool can_show = target_ok && has_scene && scene.visible &&
                              has_renderable_lines(scene) && !scene_has_missing_glyph &&
                              graphics.d3d != nullptr;
        state.target_client_screen = target_rect;
        state.target_client_width = width;
        state.target_client_height = height;
        const DesignStage stage = fit_design_stage(width, height);
        state.layout_scale = stage.scale;
        state.layout_offset_x = stage.offset_x;
        state.layout_offset_y = stage.offset_y;

        if (!can_show) {
            if (shown) {
                ShowWindow(window.window, SW_HIDE);
                shown = false;
                ++state.hide_count;
            }
            state.visible = false;
            state.overlay_window_rect = {};
            drawn_while_visible = false;
        } else {
            if (!same_rect(target_rect, last_window_rect)) {
                const BOOL moved = SetWindowPos(
                    window.window,
                    HWND_TOPMOST,
                    target_rect.left,
                    target_rect.top,
                    static_cast<int>(width),
                    static_cast<int>(height),
                    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
                if (moved == FALSE) {
                    state.last_error = "SetWindowPos failed";
                    publish_diagnostics(control, state);
                    break;
                }
                last_window_rect = target_rect;
                state.window_dpi = GetDpiForWindow(window.window);
            }
            if (!shown) {
                ShowWindow(window.window, SW_SHOWNOACTIVATE);
                shown = true;
                drawn_while_visible = false;
            }
            state.visible = true;
            state.overlay_window_rect = target_rect;
            const bool geometry_changed =
                width != last_surface_width || height != last_surface_height;
            const bool needs_draw = geometry_changed || drawn_revision != applied_revision ||
                                    !drawn_while_visible;
            if (needs_draw) {
                const DrawOutcome result = draw_scene(
                    graphics,
                    renderer,
                    *layouts,
                    scene,
                    width,
                    height,
                    state);
                if (result != DrawOutcome::ok) {
                    const bool target_lost = result == DrawOutcome::target_lost;
                    state.last_error = target_lost
                        ? "Direct2D target was recreated"
                        : "Direct2D/DirectComposition frame failed";
                    state.graphics_ready = false;
                    retry_graphics = true;
                    state.visible = false;
                    if (shown) {
                        ShowWindow(window.window, SW_HIDE);
                        shown = false;
                    }
                    drawn_while_visible = false;
                    last_window_rect = {};
                    last_surface_width = 0;
                    last_surface_height = 0;
                    state.surface_width = 0;
                    state.surface_height = 0;
                    pending_rebuild_reason = target_lost ? "device_lost" : "draw_failed";
                    state.last_rebuild_reason = pending_rebuild_reason;
                } else {
                    drawn_revision = applied_revision;
                    drawn_while_visible = true;
                    last_surface_width = width;
                    last_surface_height = height;
                    state.visible = true;
                    state.last_error.clear();
                }
                publish_layout_stats(control, layouts.get());
            }
        }
        publish_diagnostics(control, state);
        publish_layout_stats(control, layouts.get());
        const DWORD wait_result = WaitForSingleObject(control->wake_event, kGeometryIntervalMs);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                control->stop_requested.store(true, std::memory_order_release);
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (control->stop_requested.load(std::memory_order_acquire)) {
            break;
        }
        if (wait_result == WAIT_FAILED) {
            break;
        }
    }

    if (control->stop_requested.load(std::memory_order_acquire)) {
        // Do not leave a stale visual on the frame while teardown is running.
        if (window.window != nullptr) {
            ShowWindow(window.window, SW_HIDE);
        }
    }
    destroy_overlay_window(window);
    graphics.reset_device();
    layouts.reset();
    font.reset();
    state.running = false;
    state.visible = false;
    state.window_created = false;
    state.graphics_ready = false;
    state.overlay_window_rect = {};
    state.worker_exited = true;
    publish_diagnostics(control, state);
    control->hwnd.store(nullptr, std::memory_order_release);
}

DWORD WINAPI worker_proc(void* raw) noexcept {
    auto* control = static_cast<HudOverlayControl*>(raw);
    bool module_unload_safe = true;
    try {
        run_worker(control, module_unload_safe);
    } catch (...) {
        mark_worker_exception(control);
    }
    finish_worker(control, module_unload_safe);
    return 0;
}

}  // namespace

HudScene HudScene::first_screen(const std::filesystem::path& maple_font_path) {
    HudScene scene;
    scene.font_path = maple_font_path.wstring();
    scene.spacing_percent = -40;
    // Keep this first-screen sample transparent. The radio caption style is
    // opted into by the presenter that owns the actual bottom-caption channel.
    scene.style = HudSceneStyle::standard;
    scene.lines = {
        {.text = L"把车窗摇下来吧，让海风陪你走完这一段。",
         .design_font_size = 25.0,
         .design_center_x = 960.0,
         .design_baseline_y = 934.0,
         .color = 0xFFFFFEF5u,
         .opacity = 1.0},
        {.text = L"Roll your window down. Let the sea breeze take you home.",
         .design_font_size = 18.0,
         .design_center_x = 960.0,
         .design_baseline_y = 961.0,
         .color = 0xFFE8E7DFu,
         .opacity = 0.78},
    };
    return scene;
}

HudOverlay::HudOverlay(HudOverlayControl* control) noexcept : control_(control) {}

HudOverlay::~HudOverlay() {
    request_stop();
    if (control_ == nullptr) {
        return;
    }
    if (control_->options.hold_module_reference) {
        release_control_reference(control_);
        control_ = nullptr;
        return;
    }
    (void)wait_until_exited(15000);
    release_control_reference(control_);
    control_ = nullptr;
}

OverlayError HudOverlay::start(
    const HudScene& scene,
    const HudOverlayOptions& options,
    std::unique_ptr<HudOverlay>& out,
    std::uint32_t startup_timeout_ms) noexcept {
    out.reset();
    if (!valid_start_scene(scene)) {
        return OverlayError::invalid_argument;
    }
    auto* control = new (std::nothrow) HudOverlayControl();
    if (control == nullptr) {
        return OverlayError::thread_failed;
    }
    try {
        control->pending_scene = scene;
        control->pending_revision = 1;
        control->options = options;
    } catch (...) {
        release_control_reference(control);
        return OverlayError::thread_failed;
    }
    control->ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    control->wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    control->exited_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (control->ready_event == nullptr || control->wake_event == nullptr ||
        control->exited_event == nullptr) {
        release_control_reference(control);
        return OverlayError::thread_failed;
    }
    if (options.hold_module_reference) {
        HMODULE module = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&worker_proc),
                &module) == FALSE ||
            module == nullptr) {
            release_control_reference(control);
            return OverlayError::thread_failed;
        }
        control->held_module = module;
    }
    add_control_reference(control);
    const HANDLE thread = CreateThread(nullptr, 0, &worker_proc, control, 0, nullptr);
    if (thread == nullptr) {
        if (control->held_module != nullptr) {
            FreeLibrary(control->held_module);
            control->held_module = nullptr;
        }
        release_control_reference(control);
        release_control_reference(control);
        return OverlayError::thread_failed;
    }
    CloseHandle(thread);
    const DWORD wait = WaitForSingleObject(control->ready_event, startup_timeout_ms);
    if (wait != WAIT_OBJECT_0) {
        signal_control(control, true);
        release_control_reference(control);
        return OverlayError::startup_timeout;
    }
    OverlayError error = OverlayError::none;
    {
        std::lock_guard lock(control->diagnostics_mutex);
        error = control->diagnostics.start_error;
        control->diagnostics.running = (error == OverlayError::none);
    }
    if (error != OverlayError::none) {
        signal_control(control, true);
        (void)WaitForSingleObject(control->exited_event, 5000);
        release_control_reference(control);
        return error;
    }
    out.reset(new (std::nothrow) HudOverlay(control));
    if (!out) {
        signal_control(control, true);
        release_control_reference(control);
        return OverlayError::thread_failed;
    }
    return OverlayError::none;
}

bool HudOverlay::set_scene(const HudScene& scene) noexcept {
    try {
        if (control_ == nullptr || !valid_start_scene(scene)) {
            return false;
        }
        if (control_->stop_requested.load(std::memory_order_acquire)) {
            return false;
        }
        {
            std::lock_guard lock(control_->snapshot_mutex);
            if (control_->stop_requested.load(std::memory_order_acquire)) {
                return false;
            }
            if (control_->pending_scene.font_path != scene.font_path ||
                control_->pending_scene.expected_family != scene.expected_family) {
                return false;
            }
            if (same_scene(control_->pending_scene, scene)) {
                return true;
            }
            control_->pending_scene = scene;
            ++control_->pending_revision;
        }
        signal_control(control_, false);
        return true;
    } catch (...) {
        return false;
    }
}

void HudOverlay::request_stop() noexcept {
    if (control_ == nullptr) {
        return;
    }
    signal_control(control_, true);
}

bool HudOverlay::wait_until_exited(std::uint32_t timeout_ms) noexcept {
    if (control_ == nullptr) {
        return true;
    }
    if (control_->exited_event == nullptr) {
        return control_->worker_finished.load(std::memory_order_acquire);
    }
    return WaitForSingleObject(control_->exited_event, timeout_ms) == WAIT_OBJECT_0;
}

HudOverlayDiagnostics HudOverlay::diagnostics() const noexcept {
    if (control_ == nullptr) {
        return {};
    }
    try {
        std::lock_guard lock(control_->diagnostics_mutex);
        return control_->diagnostics;
    } catch (...) {
        return {};
    }
}

}  // namespace leonidaradio::hud
