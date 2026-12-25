#pragma once

#include "leonidaradio/hud/overlay.hpp"

#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace leonidaradio::settings {

enum class UiLanguage : std::uint8_t {
    simplify_chinese = 0,
    traditional_chinese = 1,
    english = 2,
};

enum class CaptionMode : std::uint8_t {
    bilingual = 0,
    original = 1,
    translation = 2,
};

enum class BilingualOrder : std::uint8_t {
    translation_first = 0,
    original_first = 1,
};

enum class SettingsPage : std::uint8_t {
    appearance = 0,
    captions = 1,
    lyric_settings = 2,
    tactical = 3,
    resources = 4,
    diagnostics = 5,
};

struct SettingsState {
    std::uint32_t schema_version = 1;
    UiLanguage ui_language = UiLanguage::simplify_chinese;
    int han_spacing_percent = -40;
    CaptionMode lyrics_mode = CaptionMode::bilingual;
    CaptionMode bottom_caption_mode = CaptionMode::translation;
    BilingualOrder bilingual_order = BilingualOrder::translation_first;
};

[[nodiscard]] SettingsState default_settings() noexcept;
[[nodiscard]] bool valid(const SettingsState& state) noexcept;
[[nodiscard]] SettingsState sanitize(SettingsState state) noexcept;

enum class LoadStatus : std::uint8_t {
    defaults,
    loaded,
    recovered_corrupt_file,
    unreadable,
};

enum class SaveStatus : std::uint8_t {
    saved,
    unchanged,
    failed,
};

[[nodiscard]] LoadStatus load_settings_file(
    const std::filesystem::path& path,
    SettingsState& out) noexcept;
[[nodiscard]] SaveStatus save_settings_file(
    const std::filesystem::path& path,
    const SettingsState& state) noexcept;

struct SettingsDiagnostics {
    bool running = false;
    bool open = false;
    SettingsPage page = SettingsPage::appearance;
    LoadStatus load_status = LoadStatus::defaults;
    std::uint64_t state_revision = 0;
    std::uint64_t save_count = 0;
    std::uint64_t hud_update_count = 0;
    std::uint64_t reset_count = 0;
    std::uint64_t autosave_failures = 0;
    std::uint64_t preview_layout_builds = 0;
    std::uint64_t preview_cache_hits = 0;
    bool focused = false;
    bool capture_active = false;
    bool hotkey_registered = false;
    bool dropdown_open = false;
    bool preview_chinese_visible = true;
    bool preview_english_visible = true;
    double preview_chinese_width = 0.0;
    double preview_english_width = 0.0;
    std::wstring preview_first_text;
    std::wstring preview_second_text;
    std::string focused_control;
    std::string last_save_status;
    std::string last_error;
    RECT panel_rect{};
    RECT spacing_track_rect{};
    std::array<RECT, 6> nav_rects{};
    RECT close_rect{};
    RECT preset_compact_rect{};
    RECT preset_standard_rect{};
    RECT ui_selector_rect{};
    RECT lyrics_selector_rect{};
    RECT bottom_selector_rect{};
    RECT order_selector_rect{};
    RECT reset_page_rect{};
    RECT reset_all_rect{};
    SettingsState state;
    leonidaradio::hud::HudScene hud_scene;
    leonidaradio::hud::OverlayError hud_start_error =
        leonidaradio::hud::OverlayError::none;
    leonidaradio::hud::HudOverlayDiagnostics hud;
};

struct SettingsOptions {
    std::filesystem::path config_path;
    std::filesystem::path font_path;
    HWND owner_window = nullptr;
    std::wstring adapter_name;
    bool allow_warp_fallback = true;
    bool register_hotkey = true;
    bool hold_module_reference = false;
    void (*exit_observer)(void*) noexcept = nullptr;
    void* exit_observer_context = nullptr;
};

namespace detail {
struct SettingsControl;
}

class SettingsController {
public:
    ~SettingsController();
    SettingsController(const SettingsController&) = delete;
    SettingsController& operator=(const SettingsController&) = delete;
    SettingsController(SettingsController&&) = delete;
    SettingsController& operator=(SettingsController&&) = delete;

    [[nodiscard]] static bool start(
        const SettingsOptions& options,
        std::unique_ptr<SettingsController>& out) noexcept;

    [[nodiscard]] SettingsState state() const noexcept;
    [[nodiscard]] SettingsDiagnostics diagnostics() const noexcept;
    [[nodiscard]] leonidaradio::hud::HudScene hud_scene() const noexcept;

    [[nodiscard]] bool toggle_open() noexcept;
    [[nodiscard]] bool set_open(bool open) noexcept;
    [[nodiscard]] bool select_page(SettingsPage page) noexcept;
    [[nodiscard]] bool set_han_spacing(int percent) noexcept;
    [[nodiscard]] bool set_ui_language(UiLanguage language) noexcept;
    [[nodiscard]] bool set_lyrics_mode(CaptionMode mode) noexcept;
    [[nodiscard]] bool set_bottom_caption_mode(CaptionMode mode) noexcept;
    [[nodiscard]] bool set_bilingual_order(BilingualOrder order) noexcept;
    [[nodiscard]] bool reset_page(SettingsPage page) noexcept;
    [[nodiscard]] bool reset_all() noexcept;
    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;

private:
    explicit SettingsController(detail::SettingsControl* control) noexcept;
    detail::SettingsControl* control_ = nullptr;
};

}  // namespace leonidaradio::settings
