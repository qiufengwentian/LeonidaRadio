#include "leonidaradio/hud/overlay.hpp"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;
namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
using Microsoft::WRL::ComPtr;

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

void skip_environment(const std::string& reason) {
    environment_unsupported = true;
    std::fprintf(stderr, "ENVIRONMENT_UNSUPPORTED: %s\n", reason.c_str());
}

std::string hresult_text(HRESULT result) {
    char buffer[64]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "0x%08lX",
        static_cast<unsigned long>(result));
    return buffer;
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::wstring font_path() {
    return (source_root() / "demos" / "hud" / "Maple.ttf").wstring();
}

void pump_messages(std::uint32_t milliseconds) {
    const ULONGLONG deadline = GetTickCount64() + milliseconds;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (milliseconds == 0) {
            break;
        }
        Sleep(5);
    } while (GetTickCount64() < deadline);
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        pump_messages(0);
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(5);
    }
}

struct HostWindow {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring class_name;
    bool class_registered = false;
    COLORREF background = RGB(24, 40, 74);

    bool create(int x, int y, int width, int height) {
        instance = GetModuleHandleW(nullptr);
        class_name = L"LeonidaRadioHudCaptureHost." +
                     std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = &HostWindow::proc;
        cls.hInstance = instance;
        cls.lpszClassName = class_name.c_str();
        if (RegisterClassExW(&cls) == 0) {
            return false;
        }
        class_registered = true;
        hwnd = CreateWindowExW(
            0, class_name.c_str(), L"LeonidaRadio HUD Capture Host",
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

    static void paint(HWND window, COLORREF background) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        RECT client{};
        GetClientRect(window, &client);
        HBRUSH brush = CreateSolidBrush(background);
        FillRect(dc, &client, brush);
        DeleteObject(brush);
        EndPaint(window, &ps);
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_PAINT) {
            paint(hwnd, RGB(24, 40, 74));
            return 0;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

bool bring_to_foreground(HWND window) {
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    BringWindowToTop(window);
    SetFocus(window);
    return wait_until(1500, [window]() { return GetForegroundWindow() == window; });
}

RECT client_screen_rect(HWND window) {
    RECT client{};
    if (!GetClientRect(window, &client)) {
        return {};
    }
    POINT top_left{client.left, client.top};
    POINT bottom_right{client.right, client.bottom};
    if (!ClientToScreen(window, &top_left) || !ClientToScreen(window, &bottom_right)) {
        return {};
    }
    return RECT{top_left.x, top_left.y, bottom_right.x, bottom_right.y};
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
            if (length <= 0 || std::wstring_view(
                    class_name, static_cast<std::size_t>(length)).rfind(prefix, 0) != 0) {
                return TRUE;
            }
            state->found = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

struct RegionImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bgra;
};

// Captures a monitor through the public Windows.Graphics.Capture API. The
// captured frame is copied to a staging texture on this process's own D3D11
// device and cropped to the host client area. This observes the real desktop
// composition and never reads the overlay's private swap/commit surfaces.
class MonitorCapture {
public:
    ~MonitorCapture() {
        try {
            if (session_) {
                session_.Close();
            }
            if (pool_) {
                pool_.Close();
            }
        } catch (...) {
        }
    }

    bool start(HMONITOR monitor, std::string& error) noexcept {
        try {
            const D3D_FEATURE_LEVEL levels[] = {
                D3D_FEATURE_LEVEL_11_1,
                D3D_FEATURE_LEVEL_11_0,
            };
            D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
            HRESULT result = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels,
                static_cast<UINT>(std::size(levels)),
                D3D11_SDK_VERSION,
                device_.ReleaseAndGetAddressOf(),
                &obtained,
                context_.ReleaseAndGetAddressOf());
            if (FAILED(result)) {
                result = D3D11CreateDevice(
                    nullptr,
                    D3D_DRIVER_TYPE_WARP,
                    nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    levels,
                    static_cast<UINT>(std::size(levels)),
                    D3D11_SDK_VERSION,
                    device_.ReleaseAndGetAddressOf(),
                    &obtained,
                    context_.ReleaseAndGetAddressOf());
            }
            if (FAILED(result)) {
                error = "D3D11CreateDevice failed " + hresult_text(result);
                return false;
            }
            ComPtr<IDXGIDevice> dxgi;
            result = device_.As(&dxgi);
            if (FAILED(result)) {
                error = "ID3D11Device::QueryInterface(IDXGIDevice) failed " + hresult_text(result);
                return false;
            }
            wd3d::IDirect3DDevice direct_device = nullptr;
            result = CreateDirect3D11DeviceFromDXGIDevice(
                dxgi.Get(), reinterpret_cast<IInspectable**>(winrt::put_abi(direct_device)));
            if (FAILED(result)) {
                error = "CreateDirect3D11DeviceFromDXGIDevice failed " + hresult_text(result);
                return false;
            }
            auto interop =
                winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item = nullptr;
            result = interop->CreateForMonitor(
                monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
            if (FAILED(result)) {
                error = "IGraphicsCaptureItemInterop::CreateForMonitor failed " + hresult_text(result);
                return false;
            }
            pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                direct_device,
                wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                2,
                item.Size());
            session_ = pool_.CreateCaptureSession(item);
            session_.IsCursorCaptureEnabled(false);
            session_.StartCapture();
            return true;
        } catch (const winrt::hresult_error& exception) {
            error = "GraphicsCapture activation/session failed " + hresult_text(exception.code().value);
            return false;
        } catch (...) {
            error = "GraphicsCapture activation/session failed with a non-HRESULT exception";
            return false;
        }
    }

    bool wait_for_frame(
        const RECT& monitor_rect,
        const RECT& screen_region,
        std::uint32_t timeout_ms,
        const std::function<bool(const RegionImage&)>& predicate,
        RegionImage& out,
        std::string& error) noexcept {
        const ULONGLONG deadline = GetTickCount64() + timeout_ms;
        for (;;) {
            const Result result = try_grab(monitor_rect, screen_region, out, error);
            if (result == Result::failed) {
                return false;
            }
            if (result == Result::frame && predicate(out)) {
                return true;
            }
            if (GetTickCount64() >= deadline) {
                return false;
            }
            pump_messages(5);
        }
    }

private:
    enum class Result {
        no_frame,
        frame,
        failed,
    };

    Result try_grab(
        const RECT& monitor_rect,
        const RECT& screen_region,
        RegionImage& out,
        std::string& error) noexcept {
        try {
            wgc::Direct3D11CaptureFrame frame = pool_.TryGetNextFrame();
            if (!frame) {
                return Result::no_frame;
            }
            const auto surface = frame.Surface();
            auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::com_ptr<ID3D11Texture2D> texture;
            const HRESULT result = access->GetInterface(IID_PPV_ARGS(texture.put()));
            if (FAILED(result)) {
                error = "captured surface did not expose ID3D11Texture2D " + hresult_text(result);
                return Result::failed;
            }
            D3D11_TEXTURE2D_DESC description{};
            texture->GetDesc(&description);
            frame.Close();
            if (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
                error = "capture returned a non-BGRA texture format " +
                        std::to_string(static_cast<int>(description.Format));
                return Result::failed;
            }
            const int left = static_cast<int>(screen_region.left - monitor_rect.left);
            const int top = static_cast<int>(screen_region.top - monitor_rect.top);
            const int right = static_cast<int>(screen_region.right - monitor_rect.left);
            const int bottom = static_cast<int>(screen_region.bottom - monitor_rect.top);
            if (left < 0 || top < 0 || right <= left || bottom <= top ||
                right > static_cast<int>(description.Width) ||
                bottom > static_cast<int>(description.Height)) {
                error = "host client region lies outside the captured monitor frame";
                return Result::failed;
            }
            if (!staging_ || staging_width_ != description.Width ||
                staging_height_ != description.Height) {
                D3D11_TEXTURE2D_DESC staging_description = description;
                staging_description.Usage = D3D11_USAGE_STAGING;
                staging_description.BindFlags = 0;
                staging_description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                staging_description.MiscFlags = 0;
                staging_description.MipLevels = 1;
                staging_description.ArraySize = 1;
                staging_description.SampleDesc.Count = 1;
                staging_description.SampleDesc.Quality = 0;
                staging_.Reset();
                const HRESULT created = device_->CreateTexture2D(
                    &staging_description, nullptr, staging_.ReleaseAndGetAddressOf());
                if (FAILED(created)) {
                    error = "CreateTexture2D(staging) failed " + hresult_text(created);
                    return Result::failed;
                }
                staging_width_ = description.Width;
                staging_height_ = description.Height;
            }
            context_->CopyResource(staging_.Get(), texture.get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT mapped_result =
                context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(mapped_result)) {
                error = "Map(staging) failed " + hresult_text(mapped_result);
                return Result::failed;
            }
            out.width = right - left;
            out.height = bottom - top;
            const std::size_t row_bytes = static_cast<std::size_t>(out.width) * 4u;
            out.bgra.resize(row_bytes * static_cast<std::size_t>(out.height));
            const auto* source = static_cast<const std::uint8_t*>(mapped.pData);
            for (int row = 0; row < out.height; ++row) {
                std::copy_n(
                    source + static_cast<std::size_t>(top + row) * mapped.RowPitch +
                        static_cast<std::size_t>(left) * 4u,
                    row_bytes,
                    out.bgra.data() + static_cast<std::size_t>(row) * row_bytes);
            }
            context_->Unmap(staging_.Get(), 0);
            return Result::frame;
        } catch (const winrt::hresult_error& exception) {
            error = "capture frame read failed " + hresult_text(exception.code().value);
            return Result::failed;
        } catch (...) {
            error = "capture frame read failed with a non-HRESULT exception";
            return Result::failed;
        }
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    wgc::Direct3D11CaptureFramePool pool_{nullptr};
    wgc::GraphicsCaptureSession session_{nullptr};
    ComPtr<ID3D11Texture2D> staging_;
    UINT staging_width_ = 0;
    UINT staging_height_ = 0;
};

bool same_size(const RegionImage& left, const RegionImage& right) {
    return left.width == right.width && left.height == right.height &&
           left.bgra.size() == right.bgra.size();
}

// Counts pixels whose visible B, G, R bytes changed beyond capture tolerance.
std::uint64_t changed_pixels(const RegionImage& baseline, const RegionImage& shown, int tolerance) {
    if (!same_size(baseline, shown)) {
        return 0;
    }
    std::uint64_t changed = 0;
    for (std::size_t index = 0; index < baseline.bgra.size(); index += 4) {
        bool differs = false;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            if (std::abs(static_cast<int>(baseline.bgra[index + channel]) -
                         static_cast<int>(shown.bgra[index + channel])) > tolerance) {
                differs = true;
                break;
            }
        }
        if (differs) {
            ++changed;
        }
    }
    return changed;
}

std::uint64_t bright_text_pixels(const RegionImage& baseline, const RegionImage& shown) {
    if (!same_size(baseline, shown)) {
        return 0;
    }
    std::uint64_t bright = 0;
    for (std::size_t index = 0; index < shown.bgra.size(); index += 4) {
        const double blue = shown.bgra[index];
        const double green = shown.bgra[index + 1];
        const double red = shown.bgra[index + 2];
        const double luminance = 0.2126 * red + 0.7152 * green + 0.0722 * blue;
        if (luminance >= 180.0) {
            ++bright;
        }
    }
    return bright;
}

std::uint64_t border_mismatches(const RegionImage& baseline, const RegionImage& shown, int margin) {
    if (!same_size(baseline, shown)) {
        return UINT64_MAX;
    }
    std::uint64_t mismatches = 0;
    for (int y = 0; y < shown.height; ++y) {
        for (int x = 0; x < shown.width; ++x) {
            if (x >= margin && x < shown.width - margin && y >= margin &&
                y < shown.height - margin) {
                continue;
            }
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(shown.width) +
                 static_cast<std::size_t>(x)) * 4u;
            for (std::size_t channel = 0; channel < 3; ++channel) {
                if (baseline.bgra[index + channel] != shown.bgra[index + channel]) {
                    ++mismatches;
                    break;
                }
            }
        }
    }
    return mismatches;
}

std::uint64_t background_pixels(const RegionImage& image, COLORREF background, int tolerance) {
    const int expected_blue = GetBValue(background);
    const int expected_green = GetGValue(background);
    const int expected_red = GetRValue(background);
    std::uint64_t matching = 0;
    for (std::size_t index = 0; index < image.bgra.size(); index += 4) {
        if (std::abs(static_cast<int>(image.bgra[index]) - expected_blue) <= tolerance &&
            std::abs(static_cast<int>(image.bgra[index + 1]) - expected_green) <= tolerance &&
            std::abs(static_cast<int>(image.bgra[index + 2]) - expected_red) <= tolerance) {
            ++matching;
        }
    }
    return matching;
}

void test_public_desktop_capture_sees_hud_pixels_and_real_layout_rebuilds() {
    BOOL composition = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composition)) || composition == FALSE) {
        skip_environment("DWM composition is unavailable");
        return;
    }
    const auto invalidate = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (invalidate == FALSE && GetLastError() == ERROR_ACCESS_DENIED) {
        // The process may already have a compatible awareness context.
    }
    POINT primary_origin{0, 0};
    HMONITOR primary = MonitorFromPoint(primary_origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    if (primary == nullptr || !GetMonitorInfoW(primary, &monitor_info)) {
        skip_environment("primary monitor information is unavailable");
        return;
    }
    const int monitor_width = monitor_info.rcMonitor.right - monitor_info.rcMonitor.left;
    const int monitor_height = monitor_info.rcMonitor.bottom - monitor_info.rcMonitor.top;
    if (monitor_width < 1440 || monitor_height < 900) {
        skip_environment("primary monitor is smaller than the 1440x900 capture host");
        return;
    }
    HostWindow host;
    CHECK(host.create(
        monitor_info.rcMonitor.left + 70,
        monitor_info.rcMonitor.top + 50,
        1280,
        820));
    if (host.hwnd == nullptr) {
        skip_environment("capture host window could not be created");
        return;
    }
    if (!bring_to_foreground(host.hwnd)) {
        skip_environment("capture host window could not become foreground");
        return;
    }
    pump_messages(120);
    const RECT region = client_screen_rect(host.hwnd);
    const HMONITOR host_monitor = MonitorFromWindow(host.hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO host_monitor_info{};
    host_monitor_info.cbSize = sizeof(host_monitor_info);
    if (!GetMonitorInfoW(host_monitor, &host_monitor_info)) {
        skip_environment("capture monitor information is unavailable");
        return;
    }
    const RECT capture_monitor = host_monitor_info.rcMonitor;

    MonitorCapture capture;
    std::string error;
    if (!capture.start(host_monitor, error)) {
        skip_environment(error);
        return;
    }

    RegionImage baseline;
    const std::uint64_t region_pixels =
        static_cast<std::uint64_t>(region.right - region.left) *
        static_cast<std::uint64_t>(region.bottom - region.top);
    const auto baseline_is_host = [&](const RegionImage& image) {
        return background_pixels(image, host.background, 8) * 100u >= region_pixels * 95u;
    };
    if (!capture.wait_for_frame(capture_monitor, region, 5000, baseline_is_host, baseline, error)) {
        if (!error.empty()) {
            skip_environment(error);
        } else {
            skip_environment(
                "public monitor capture did not expose the visible test host within 5 seconds");
        }
        return;
    }
    std::printf(
        "public capture baseline: %dx%d background_pixels=%llu/%llu\n",
        baseline.width,
        baseline.height,
        static_cast<unsigned long long>(background_pixels(baseline, host.background, 8)),
        static_cast<unsigned long long>(region_pixels));

    leonidaradio::hud::HudOverlayOptions options;
    options.target_window = host.hwnd;
    options.hold_module_reference = false;
    const auto scene = leonidaradio::hud::HudScene::first_screen(font_path());
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;
    const auto start_error =
        leonidaradio::hud::HudOverlay::start(scene, options, overlay, 5000);
    CHECK(start_error == leonidaradio::hud::OverlayError::none);
    CHECK(overlay != nullptr);
    if (!overlay) {
        return;
    }
    leonidaradio::hud::HudOverlayDiagnostics first_diagnostics;
    CHECK(wait_until(4000, [&]() {
        first_diagnostics = overlay->diagnostics();
        return first_diagnostics.visible && first_diagnostics.commit_count >= 1;
    }));
    CHECK(first_diagnostics.backend == "directcomposition-bgra-premultiplied");
    CHECK(first_diagnostics.graphics_ready);
    CHECK(first_diagnostics.surface_width ==
          static_cast<std::uint32_t>(region.right - region.left));
    CHECK(first_diagnostics.surface_height ==
          static_cast<std::uint32_t>(region.bottom - region.top));

    RegionImage shown;
    const auto hud_is_visible = [&](const RegionImage& image) {
        return changed_pixels(baseline, image, 2) >= 500u && bright_text_pixels(baseline, image) >= 200u;
    };
    CHECK(capture.wait_for_frame(capture_monitor, region, 5000, hud_is_visible, shown, error));
    if (shown.bgra.empty()) {
        std::fprintf(stderr, "public capture did not see HUD pixels: %s\n", error.c_str());
        overlay->request_stop();
        (void)overlay->wait_until_exited(5000);
        return;
    }
    const std::uint64_t changed = changed_pixels(baseline, shown, 2);
    const std::uint64_t bright = bright_text_pixels(baseline, shown);
    const std::uint64_t border = border_mismatches(baseline, shown, 12);
    const std::uint64_t unchanged = region_pixels - changed;
    std::printf(
        "public capture HUD: changed_pixels=%llu bright_text_pixels=%llu "
        "unchanged_pixels=%llu/%llu border_mismatches=%llu\n",
        static_cast<unsigned long long>(changed),
        static_cast<unsigned long long>(bright),
        static_cast<unsigned long long>(unchanged),
        static_cast<unsigned long long>(region_pixels),
        static_cast<unsigned long long>(border));
    CHECK(changed >= 500u);
    CHECK(bright >= 200u);
    // A transparent HUD changes glyph pixels only. A black/gray opaque backing
    // would alter the 12px frame and almost all of the host background.
    CHECK(border == 0u);
    CHECK(unchanged * 100u >= region_pixels * 88u);
    CHECK(GetForegroundWindow() == host.hwnd);

    const auto settled = overlay->diagnostics();
    CHECK(settled.draw_count >= 1);
    CHECK(settled.commit_count >= 1);
    CHECK(settled.line_layout_builds >= 2);
    pump_messages(500);
    const auto idle = overlay->diagnostics();
    CHECK(idle.draw_count == settled.draw_count);
    CHECK(idle.commit_count == settled.commit_count);
    CHECK(idle.line_layout_builds == settled.line_layout_builds);
    CHECK(idle.layout_cache_hits == settled.layout_cache_hits);
    std::printf(
        "public capture idle: draws=%llu commits=%llu line_layout_builds=%llu\n",
        static_cast<unsigned long long>(idle.draw_count),
        static_cast<unsigned long long>(idle.commit_count),
        static_cast<unsigned long long>(idle.line_layout_builds));

    auto larger = scene;
    larger.lines[0].design_font_size += 12.0;
    larger.lines[1].design_font_size += 10.0;
    CHECK(overlay->set_scene(larger));
    leonidaradio::hud::HudOverlayDiagnostics resized;
    CHECK(wait_until(4000, [&]() {
        resized = overlay->diagnostics();
        return resized.commit_count > idle.commit_count && resized.visible;
    }));
    CHECK(resized.draw_count == idle.draw_count + 1);
    CHECK(resized.commit_count == idle.commit_count + 1);
    CHECK(resized.line_layout_builds == idle.line_layout_builds + 2);
    CHECK(resized.layout_last_rebuild_reason == "font_size");
    RegionImage updated;
    const auto pixels_changed = [&](const RegionImage& image) {
        return changed_pixels(shown, image, 2) >= 200u;
    };
    CHECK(capture.wait_for_frame(capture_monitor, region, 5000, pixels_changed, updated, error));
    if (!updated.bgra.empty()) {
        std::printf(
            "public capture larger font: changed_from_first_pixels=%llu "
            "bright_text_pixels=%llu draws=%llu commits=%llu line_layout_builds=%llu reason=%s\n",
            static_cast<unsigned long long>(changed_pixels(shown, updated, 2)),
            static_cast<unsigned long long>(bright_text_pixels(baseline, updated)),
            static_cast<unsigned long long>(resized.draw_count),
            static_cast<unsigned long long>(resized.commit_count),
            static_cast<unsigned long long>(resized.line_layout_builds),
            resized.layout_last_rebuild_reason.c_str());
        CHECK(changed_pixels(shown, updated, 2) >= 200u);
    }

    overlay->request_stop();
    CHECK(overlay->wait_until_exited(5000));
    const auto stopped = overlay->diagnostics();
    CHECK(stopped.worker_exited);
    CHECK(!stopped.visible);
    overlay.reset();
    CHECK(find_overlay_window() == nullptr);
    RegionImage restored;
    const auto overlay_removed = [&](const RegionImage& image) {
        return changed_pixels(baseline, image, 2) <= 100u;
    };
    CHECK(capture.wait_for_frame(capture_monitor, region, 5000, overlay_removed, restored, error));
    if (!restored.bgra.empty()) {
        std::printf(
            "public capture after stop: changed_from_baseline_pixels=%llu\n",
            static_cast<unsigned long long>(changed_pixels(baseline, restored, 2)));
        CHECK(changed_pixels(baseline, restored, 2) <= 100u);
    }
}

}  // namespace

int main() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    test_public_desktop_capture_sees_hud_pixels_and_real_layout_rebuilds();
    winrt::uninit_apartment();
    if (failures != 0) {
        std::fprintf(stderr, "%d public capture test checks failed\n", failures);
        return 1;
    }
    if (environment_unsupported) {
        std::puts("HUD public capture test skipped: Windows.Graphics.Capture environment unavailable.");
        return 77;
    }
    std::puts("HUD public desktop capture tests passed.");
    return 0;
}
