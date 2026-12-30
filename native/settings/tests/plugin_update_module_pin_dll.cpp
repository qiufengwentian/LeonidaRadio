#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <atomic>
#include <memory>

namespace {

using namespace leonidaradio::settings;

std::atomic<bool> g_fetch_entered{false};
SettingsController* g_controller = nullptr;

}  // namespace

extern "C" {

__declspec(dllexport) bool __stdcall LeonidaSettingsPluginPinStart(
    const wchar_t* config_path,
    const wchar_t* font_path,
    HANDLE release_fetch) {
    if (g_controller != nullptr || config_path == nullptr ||
        font_path == nullptr || release_fetch == nullptr) {
        return false;
    }
    g_fetch_entered.store(false, std::memory_order_release);
    SettingsOptions options;
    options.config_path = config_path;
    options.font_path = font_path;
    options.register_hotkey = false;
    options.hold_module_reference = true;
    options.plugin_version = "0.1.0";
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene& scene) {
            scene.visible = false;
            return true;
        };
    options.fetch_plugin_release =
        [release_fetch](const std::atomic<bool>&) {
            g_fetch_entered.store(true, std::memory_order_release);
            (void)WaitForSingleObject(release_fetch, INFINITE);
            return SettingsOptions::PluginUpdateResponse{};
        };

    std::unique_ptr<SettingsController> controller;
    if (!SettingsController::start(options, controller) ||
        !controller->check_plugin_update()) {
        return false;
    }
    bool entered = false;
    for (int attempt = 0; attempt < 3000; ++attempt) {
        if (g_fetch_entered.load(std::memory_order_acquire)) {
            entered = true;
            break;
        }
        Sleep(1);
    }
    if (!entered) {
        controller->request_stop();
        SetEvent(release_fetch);
        (void)controller->wait_until_exited(3000);
        return false;
    }
    // 由 worker pin 与 UI pin 保活 DLL；故意保留控制器原始对象，避免在
    // 宿主卸载 DLL 时从其他线程析构 DLL 内对象。
    g_controller = controller.release();
    return true;
}

__declspec(dllexport) bool __stdcall LeonidaSettingsPluginPinStopForUnload() noexcept {
    if (g_controller == nullptr) {
        return false;
    }
    g_controller->request_stop();
    for (int attempt = 0; attempt < 3000; ++attempt) {
        if (!g_controller->diagnostics().running) {
            return true;
        }
        Sleep(1);
    }
    return false;
}

}  // extern "C"
