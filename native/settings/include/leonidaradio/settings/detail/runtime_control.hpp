#pragma once

#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace leonidaradio::settings::detail {

struct UiResourcesDeleter {
    void operator()(void* pointer) const noexcept;
};

using UiResourcesHandle = std::unique_ptr<void, UiResourcesDeleter>;

enum class PreviewChannel : std::uint8_t {
    lyrics = 0,
    bottom_caption = 1,
};

struct SettingsControl {
    ~SettingsControl();

    std::atomic<HWND> window{nullptr};
    HANDLE ui_thread = nullptr;
    HANDLE ready_event = nullptr;
    mutable std::mutex mutex;
    std::mutex lifecycle_mutex;

    SettingsOptions options;
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    std::unique_ptr<leonidaradio::hud::TextLayoutCache> layouts;
    std::unique_ptr<leonidaradio::hud::HudOverlay> hud;
    SettingsState state_snapshot;
    SettingsState applied_state;
    bool has_applied_state = false;
    SettingsDiagnostics diagnostics;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_chinese;
    std::shared_ptr<const leonidaradio::hud::LineLayout> preview_english;

    bool open = false;
    bool focused = false;
    bool capture_active = false;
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

constexpr UINT kHotkeyId = 0x4C52;
constexpr wchar_t kWindowClass[] = L"LeonidaRadioNativeSettings";
constexpr UINT kMessageOpen = WM_APP + 0x510;
constexpr UINT kMessageClose = WM_APP + 0x511;
constexpr UINT kMessageStop = WM_APP + 0x512;

[[nodiscard]] bool same_state(
    const SettingsState& left,
    const SettingsState& right) noexcept;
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
void post_stop_message_locked(SettingsControl& control) noexcept;
void layout_rects(SettingsControl& control) noexcept;

bool create_settings_window(SettingsControl& control);
DWORD WINAPI settings_ui_thread(void* parameter) noexcept;
void request_window_open(SettingsControl* control) noexcept;
void request_window_close(SettingsControl* control, bool hidden) noexcept;
bool stop_owned_overlay(
    std::unique_ptr<leonidaradio::hud::HudOverlay>& overlay) noexcept;
[[nodiscard]] bool wait_ui_thread(SettingsControl& control, std::uint32_t timeout_ms) noexcept;

}  // namespace leonidaradio::settings::detail
