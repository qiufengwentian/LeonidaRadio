#pragma once

#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace leonidaradio::settings::detail {

struct UiResourcesDeleter {
    void operator()(void* pointer) const noexcept;
};

using UiResourcesHandle = std::unique_ptr<void, UiResourcesDeleter>;

struct SettingsControl {
    HWND window = nullptr;
    HANDLE exited_event = nullptr;
    HANDLE ui_thread = nullptr;
    DWORD ui_thread_id = 0;
    HANDLE ready_event = nullptr;
    std::atomic<bool> stop_requested{false};
    bool ui_exited = false;
    mutable std::mutex mutex;

    SettingsOptions options;
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    std::unique_ptr<leonidaradio::hud::TextLayoutCache> layouts;
    std::unique_ptr<leonidaradio::hud::HudOverlay> hud;
    SettingsState state_snapshot;
    SettingsState applied_state;
    SettingsDiagnostics diagnostics;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_chinese;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_english;

    std::uint64_t state_revision = 0;
    std::uint64_t save_count = 0;
    std::uint64_t hud_update_count = 0;
    std::uint64_t reset_count = 0;
    std::uint64_t autosave_failures = 0;
    bool open = false;
    bool focused = false;
    bool capture_active = false;
    bool dropdown_open = false;
    bool drag_track = false;
    bool suppress_focus_loss = false;
    SettingsPage page = SettingsPage::appearance;
    CaptionMode preview_channel = CaptionMode::bilingual;
    std::string focused_control;
    std::wstring status;
    std::string last_save_status;
    std::string last_error;
    UiResourcesHandle ui;
};

constexpr UINT kHotkeyId = 0x4C52;
constexpr wchar_t kWindowClass[] = L"LeonidaRadioNativeSettings";
constexpr UINT kMessageOpen = WM_APP + 0x510;
constexpr UINT kMessageClose = WM_APP + 0x511;
constexpr UINT kMessageStop = WM_APP + 0x512;
constexpr UINT kMessageFocusReady = WM_APP + 0x513;

[[nodiscard]] bool same_state(
    const SettingsState& left,
    const SettingsState& right) noexcept;
[[nodiscard]] leonidaradio::hud::HudScene make_hud_scene(
    const SettingsState& state,
    const std::filesystem::path& font_path);
[[nodiscard]] SettingsState state_snapshot(SettingsControl& control) noexcept;
void publish_locked(SettingsControl& control) noexcept;
void refresh_preview(SettingsControl& control);
void update_state(
    SettingsControl& control,
    const SettingsState& requested,
    bool persist) noexcept;
void select_page(SettingsControl& control, SettingsPage page) noexcept;
void reset_page_state(SettingsControl& control, SettingsPage page) noexcept;
void reset_all_state(SettingsControl& control) noexcept;

bool create_settings_window(SettingsControl& control);
DWORD WINAPI settings_ui_thread(void* parameter) noexcept;
void request_window_open(SettingsControl* control) noexcept;
void request_window_close(SettingsControl* control, bool hidden) noexcept;

}  // namespace leonidaradio::settings::detail
