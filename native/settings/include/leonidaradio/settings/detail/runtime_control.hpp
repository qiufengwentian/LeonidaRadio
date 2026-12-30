#pragma once

#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace leonidaradio::settings::detail {

struct UiResourcesDeleter {
    void operator()(void* pointer) const noexcept;
};

using UiResourcesHandle = std::unique_ptr<void, UiResourcesDeleter>;

enum class PreviewChannel : std::uint8_t {
    lyrics = 0,
    bottom_caption = 1,
};

struct SettingsControl : std::enable_shared_from_this<SettingsControl> {
    ~SettingsControl() noexcept;

    std::atomic<HWND> window{nullptr};
    HANDLE ui_thread = nullptr;
    HANDLE ready_event = nullptr;
    mutable std::mutex mutex;
    std::mutex lifecycle_mutex;
    std::condition_variable resource_changed;
    bool resource_worker_active = false;
    bool resource_stopped = false;
    bool resource_task_running = false;
    bool resource_update_pending = false;
    bool resource_refresh_pending = false;
    // 在线下载在资源服务的后台线程执行；设置侧只跟踪任务是否仍在运行，
    // 用来拒绝并发请求，并在下载结束时收尾任务计数。
    bool resource_download_running = false;
    std::uint64_t resource_wake_generation = 0;
    ResourceRequest pending_resource_request;
    ResourceSnapshot resource_snapshot_value;
    ResourceObserverLease resource_observer_lease;
    HANDLE plugin_update_thread = nullptr;
    bool plugin_update_running = false;
    bool plugin_update_pending = false;
    std::atomic<bool> plugin_update_stop_requested{false};
    // 资源缺失引导的会话内状态；只在内存中，不写入 settings.json。
    bool resource_guidance_deferred = false;
    std::wstring resource_guidance_status;
    bool resource_guidance_status_error = false;
    bool plugin_update_download_open_failed = false;
    bool plugin_update_download_opened = false;

    SettingsOptions options;
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    std::unique_ptr<leonidaradio::hud::TextLayoutCache> layouts;
    std::unique_ptr<leonidaradio::hud::HudOverlay> hud;
    SettingsState state_snapshot;
    SettingsState applied_state;
    bool has_applied_state = false;
    UiLanguage detected_ui_language = UiLanguage::english;
    std::wstring visible_ui_text;
    SettingsDiagnostics diagnostics;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_chinese;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_english;

    bool open = false;
    bool focused = false;
    bool capture_active = false;
    bool hotkey_capture_active = false;
    HotkeyAction hotkey_capture_action = HotkeyAction::toggle_settings;
    bool drag_track = false;
    bool suppress_focus_loss = false;
    bool shutting_down = false;
    SettingsPage page = SettingsPage::appearance;
    PreviewChannel preview_channel = PreviewChannel::lyrics;
    UiResourcesHandle ui;
};

struct SettingsUiThreadStart {
    std::shared_ptr<SettingsControl> control;
    HMODULE module = nullptr;
};

using HotkeyRegisterFunction =
    BOOL (*)(void* context, HWND window, int id, UINT modifiers, UINT virtual_key) noexcept;
using HotkeyUnregisterFunction =
    BOOL (*)(void* context, HWND window, int id) noexcept;

struct HotkeyRegistrationBoundary {
    void* context = nullptr;
    HotkeyRegisterFunction register_hotkey = nullptr;
    HotkeyUnregisterFunction unregister_hotkey = nullptr;
};

constexpr UINT kSettingsHotkeyId = 0x4C52;
constexpr UINT kHotkeyIdBase = 0x4C60;
constexpr UINT kHotkeyActionCount = 7;
constexpr UINT kHotkeyMessage = WM_APP + 0x514;
constexpr UINT kMessageHotkeySync = WM_APP + 0x515;
constexpr UINT kMessageHotkeyCapture = WM_APP + 0x516;
constexpr UINT kMessageHotkeySet = WM_APP + 0x517;
constexpr UINT kMessageHotkeyReset = WM_APP + 0x518;
constexpr wchar_t kWindowClass[] = L"LeonidaRadioNativeSettings";
constexpr UINT kMessageOpen = WM_APP + 0x510;
constexpr UINT kMessageClose = WM_APP + 0x511;
constexpr UINT kMessageStop = WM_APP + 0x512;
constexpr UINT kMessageResourceUpdate = WM_APP + 0x513;
constexpr UINT kMessagePluginUpdate = WM_APP + 0x514;

[[nodiscard]] bool same_state(
    const SettingsState& left,
    const SettingsState& right) noexcept;
[[nodiscard]] bool same_hotkeys(
    const SettingsState& left,
    const SettingsState& right) noexcept;
[[nodiscard]] UINT hotkey_id_for(HotkeyAction action) noexcept;
[[nodiscard]] bool is_hotkey_action(HotkeyAction action) noexcept;
[[nodiscard]] HotkeyBinding capture_hotkey_binding(WPARAM wparam, LPARAM lparam) noexcept;
void set_hotkey_registration_boundary(
    const HotkeyRegistrationBoundary* boundary) noexcept;
[[nodiscard]] BOOL register_hotkey_boundary(
    HWND window, int id, UINT modifiers, UINT virtual_key) noexcept;
[[nodiscard]] BOOL unregister_hotkey_boundary(HWND window, int id) noexcept;
[[nodiscard]] bool has_external_hud(const SettingsControl& control) noexcept;
[[nodiscard]] leonidaradio::hud::HudScene make_hud_scene(
    const SettingsState& state,
    const std::filesystem::path& font_path);
// 所有字段只在 SettingsControl::mutex 持有期间读写。
void publish_locked(SettingsControl& control) noexcept;
void refresh_preview(SettingsControl& control);
void apply_mutation(
    SettingsControl& control,
    const std::function<void(SettingsState&)>& mutate,
    SettingsPage preview_page,
    std::optional<PreviewChannel> preview_channel,
    bool persist) noexcept;
[[nodiscard]] bool try_apply_mutation(
    SettingsControl& control,
    const std::function<void(SettingsState&)>& mutate,
    SettingsPage preview_page,
    std::optional<PreviewChannel> preview_channel,
    bool persist) noexcept;
void select_page(SettingsControl& control, SettingsPage page) noexcept;
[[nodiscard]] bool try_select_page(SettingsControl& control, SettingsPage page) noexcept;
void reset_page_state(SettingsControl& control, SettingsPage page) noexcept;
[[nodiscard]] bool try_reset_page_state(SettingsControl& control, SettingsPage page) noexcept;
void reset_all_state(SettingsControl& control) noexcept;
[[nodiscard]] bool try_reset_all_state(SettingsControl& control) noexcept;
void post_resource_update(SettingsControl& control) noexcept;
void post_plugin_update(SettingsControl& control) noexcept;
DWORD WINAPI plugin_update_worker_entry(void* parameter) noexcept;
void stop_plugin_update_worker(SettingsControl& control) noexcept;
[[nodiscard]] bool wait_plugin_update_worker(
    SettingsControl& control,
    std::uint32_t timeout_ms) noexcept;
[[nodiscard]] bool try_check_plugin_update(SettingsControl& control) noexcept;
[[nodiscard]] bool try_request_resource(
    SettingsControl& control,
    const ResourceRequest& request) noexcept;
DWORD WINAPI resource_worker_entry(void* parameter) noexcept;
void stop_resource_worker(SettingsControl& control) noexcept;
void post_stop_message_locked(SettingsControl& control) noexcept;
void layout_rects(SettingsControl& control) noexcept;
void configure_ui_test_picker(
    std::function<std::wstring(bool folder)> handler) noexcept;
// 系统 URL 打开边界：只接受 http/https，失败时返回 false。
[[nodiscard]] bool is_web_url(std::wstring_view url) noexcept;
[[nodiscard]] bool open_system_url(const std::wstring& url) noexcept;

bool create_settings_window(SettingsControl& control);
DWORD WINAPI settings_ui_thread(void* parameter) noexcept;
void request_window_open(SettingsControl* control) noexcept;
void request_window_close(SettingsControl* control, bool hidden) noexcept;
void sync_hotkey_registrations(SettingsControl& control) noexcept;
bool stop_owned_overlay(
    std::unique_ptr<leonidaradio::hud::HudOverlay>& overlay) noexcept;
[[nodiscard]] bool wait_ui_thread(SettingsControl& control, std::uint32_t timeout_ms) noexcept;

}  // namespace leonidaradio::settings::detail
