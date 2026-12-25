#include "leonidaradio/hud/overlay.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace {

std::atomic<std::uint32_t> g_exits{0};
std::unique_ptr<leonidaradio::hud::HudOverlay> g_overlay;
leonidaradio::hud::HudScene g_scene;

void observe_exit(void*) noexcept {
    g_exits.fetch_add(1, std::memory_order_acq_rel);
}

void __stdcall reset_state() noexcept {
    if (g_overlay) {
        g_overlay->request_stop();
        (void)g_overlay->wait_until_exited(10000);
        g_overlay.reset();
    }
    g_exits.store(0, std::memory_order_release);
}

std::uint32_t __stdcall start_hud(const wchar_t* font_path, int mode) noexcept {
    reset_state();
    try {
        leonidaradio::hud::HudOverlayOptions options;
        options.hold_module_reference = true;
        options.exit_observer = &observe_exit;
        if (mode == 3) {
            options.adapter_name = L"LeonidaRadio Nonexistent Adapter";
            options.allow_warp_fallback = false;
        }
        auto scene = leonidaradio::hud::HudScene::first_screen(font_path);
        g_scene = scene;
        if (mode == 2) {
            scene.visible = false;
        }
        const auto error = leonidaradio::hud::HudOverlay::start(scene, options, g_overlay, 5000);
        if (error != leonidaradio::hud::OverlayError::none || !g_overlay) {
            return 0x80000000u | static_cast<std::uint32_t>(error);
        }
        if (mode == 2 && !g_overlay->set_scene(scene)) {
            return 0x7FFFFFFFu;
        }
        return 0;
    } catch (...) {
        return 0x7FFFFFFEu;
    }
}

void __stdcall request_stop_and_release() noexcept {
    // The host drops its own loader reference immediately after this call.
    // The worker keeps this module mapped until its window and graphics
    // objects are gone.
    if (g_overlay) {
        g_overlay->request_stop();
        g_overlay.reset();
    }
}

void __stdcall release_only() noexcept {
    if (g_overlay) {
        g_overlay.reset();
    }
}

std::uint64_t __stdcall exit_count() noexcept {
    return g_exits.load(std::memory_order_acquire);
}

std::uint64_t __stdcall draw_count() noexcept {
    return g_overlay ? g_overlay->diagnostics().draw_count : 0;
}

std::uint64_t __stdcall commit_count() noexcept {
    return g_overlay ? g_overlay->diagnostics().commit_count : 0;
}

std::uint64_t __stdcall line_layout_builds() noexcept {
    return g_overlay ? g_overlay->diagnostics().line_layout_builds : 0;
}

bool __stdcall use_larger_text() noexcept {
    if (!g_overlay) {
        return false;
    }
    try {
        auto scene = g_scene;
        for (auto& line : scene.lines) {
            line.design_font_size += 9.0;
        }
        return g_overlay->set_scene(scene);
    } catch (...) {
        return false;
    }
}

}  // namespace

extern "C" {

__declspec(dllexport) void __stdcall LeonidaHudTestReset() { reset_state(); }
__declspec(dllexport) std::uint32_t __stdcall LeonidaHudTestStart(
    const wchar_t* font_path, int mode) { return start_hud(font_path, mode); }
__declspec(dllexport) void __stdcall LeonidaHudTestStopAndRelease() { request_stop_and_release(); }
__declspec(dllexport) void __stdcall LeonidaHudTestRelease() { release_only(); }
__declspec(dllexport) std::uint64_t __stdcall LeonidaHudTestExitCount() { return exit_count(); }
__declspec(dllexport) std::uint64_t __stdcall LeonidaHudTestDrawCount() { return draw_count(); }
__declspec(dllexport) std::uint64_t __stdcall LeonidaHudTestCommitCount() { return commit_count(); }
__declspec(dllexport) std::uint64_t __stdcall LeonidaHudTestLineLayoutBuilds() {
    return line_layout_builds();
}
__declspec(dllexport) bool __stdcall LeonidaHudTestUseLargerText() { return use_larger_text(); }
__declspec(dllexport) void __stdcall LeonidaHudTestDropOwner() {
    // The owner disappears without request_stop(); the destructor is the only
    // shutdown request and must not wait inside the loader path.
    g_overlay.reset();
}

}
