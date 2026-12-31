#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/hud/port_module_pin.hpp"
#include "leonidaradio/settings/diagnostics_snapshot.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace leonidaradio::settings {

enum class UiLanguage : std::uint8_t {
    simplify_chinese = 0,
    traditional_chinese = 1,
    english = 2,
};

enum class CaptionChannel : std::uint8_t {
    radio = 0,
    lyrics = 1,
    pedestrian = 2,
    police = 3,
};

inline constexpr std::array<CaptionChannel, 4> kCaptionChannels{{
    CaptionChannel::radio,
    CaptionChannel::lyrics,
    CaptionChannel::pedestrian,
    CaptionChannel::police,
}};

enum class CaptionMode : std::uint8_t {
    bilingual = 0,
    original = 1,
    translation = 2,
};

enum class BilingualOrder : std::uint8_t {
    translation_first = 0,
    original_first = 1,
};

enum class MissingTranslationPolicy : std::uint8_t {
    fallback_original = 0,
    hide = 1,
};

enum class SettingsPage : std::uint8_t {
    appearance = 0,
    captions = 1,
    lyric_settings = 2,
    tactical = 3,
    resources = 4,
    diagnostics = 5,
    languages = 6,
    hotkeys = 7,
};

enum class HotkeyAction : std::uint8_t {
    toggle_settings = 0,
    toggle_hud_visibility = 1,
    toggle_lyrics = 2,
    toggle_tactical_board = 3,
    toggle_pedestrian_captions = 4,
    switch_profile = 5,
    toggle_layout_edit = 6,
};

inline constexpr std::array<HotkeyAction, 7> kHotkeyActions{{
    HotkeyAction::toggle_settings,
    HotkeyAction::toggle_hud_visibility,
    HotkeyAction::toggle_lyrics,
    HotkeyAction::toggle_tactical_board,
    HotkeyAction::toggle_pedestrian_captions,
    HotkeyAction::switch_profile,
    HotkeyAction::toggle_layout_edit,
}};

struct HotkeyBinding {
    UINT modifiers = 0;
    UINT virtual_key = 0;

    [[nodiscard]] bool operator==(const HotkeyBinding& other) const noexcept {
        return modifiers == other.modifiers && virtual_key == other.virtual_key;
    }
    [[nodiscard]] bool operator!=(const HotkeyBinding& other) const noexcept {
        return !(*this == other);
    }
};

[[nodiscard]] HotkeyBinding default_hotkey(HotkeyAction action) noexcept;
[[nodiscard]] std::string_view hotkey_action_key(HotkeyAction action) noexcept;

struct SettingsState {
    std::uint32_t schema_version = 1;
    UiLanguage ui_language = UiLanguage::simplify_chinese;
    bool ui_language_manual = false;
    // 全局字幕语言：auto 时随系统；manual 时为已安装有效语言包的 locale。
    bool subtitle_language_manual = false;
    std::string subtitle_language;
    // 四路覆盖：空字符串表示继承全局；仅保存已安装有效语言包的 locale。
    std::array<std::string, 4> channel_languages{};
    int han_spacing_percent = -40;
    CaptionMode lyrics_mode = CaptionMode::bilingual;
    CaptionMode bottom_caption_mode = CaptionMode::translation;
    BilingualOrder bilingual_order = BilingualOrder::translation_first;
    MissingTranslationPolicy missing_translation_policy =
        MissingTranslationPolicy::fallback_original;
    CaptionMode police_caption_mode = CaptionMode::translation;
    bool lyrics_mode_explicit = false;
    bool startup_update_check = false;
    std::array<HotkeyBinding, 7> hotkeys{};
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

enum class HudApplyStatus : std::uint8_t {
    not_configured = 0,
    applied = 1,
    rejected = 2,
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
    bool preview_chinese_visible = true;
    bool preview_english_visible = true;
    bool preview_meta_visible = false;
    double preview_chinese_width = 0.0;
    double preview_english_width = 0.0;
    double preview_chinese_font_size = 0.0;
    double preview_english_font_size = 0.0;
    double preview_meta_font_size = 0.0;
    std::wstring preview_first_text;
    std::wstring preview_second_text;
    // status_text 与两条预览基线是最近一次生产绘制计算出的快照，不代表已提交像素。
    double preview_first_baseline = 0.0;
    double preview_second_baseline = 0.0;
    std::string focused_control;
    std::string last_save_status;
    std::string last_error;
    std::wstring status_text;
    // 插件更新检查：状态与结果均为最近一次绘制可见快照或后台完成后的公开结果。
    enum class PluginUpdateState : std::uint8_t {
        idle = 0,
        checking = 1,
        up_to_date = 2,
        update_available = 3,
        offline = 4,
        invalid_response = 5,
    };
    struct PluginUpdateSnapshot {
        PluginUpdateState state = PluginUpdateState::idle;
        std::string latest_tag;
        std::wstring download_url;
        std::uint64_t request_count = 0;
        std::uint64_t duplicate_rejected_count = 0;
    };
    PluginUpdateSnapshot plugin_update;
    // 最近一次生产绘制实际写出的界面文案，供可见语言切换回归核对。
    std::wstring visible_ui_text;
    RuntimeDiagnosticsSnapshot runtime_diagnostics = empty_runtime_diagnostics();
    HudApplyStatus hud_apply_status = HudApplyStatus::not_configured;
    ResourceSnapshot resources;
    // 资源缺失引导：visible 表示资源页正在展示引导卡片；
    // deferred 表示本会话已选择“稍后设置”，只存在于内存，重启后仍会重新引导。
    bool resource_guidance_visible = false;
    bool resource_guidance_active = false;
    bool resource_guidance_deferred = false;
    std::wstring resource_guidance_status;
    bool resource_guidance_status_error = false;
    bool plugin_update_download_open_failed = false;
    bool plugin_update_download_opened = false;
    // 资源页绘制观测：全部来自生产绘制路径，不是引导布尔的再推导。
    // paint_count 是资源页实际绘制次数；guidance_paint_count 是引导卡片可见时的绘制次数；
    // rows_drawn 是最近一次资源页绘制画出的语言包行数；
    // pagination_drawn 表示最近一次资源页绘制是否写出过分页指示。
    // 用它们可以判断引导卡片是否与语言包行叠绘，而不必只看引导布尔。
    std::uint64_t resource_page_paint_count = 0;
    std::uint64_t resource_list_guidance_paint_count = 0;
    std::size_t resource_list_rows_drawn = 0;
    bool resource_list_pagination_drawn = false;
    RECT panel_rect{};
    RECT spacing_track_rect{};
    std::array<RECT, 8> nav_rects{};
    std::array<RECT, 7> hotkey_bind_rects{};
    std::array<RECT, 7> hotkey_clear_rects{};
    RECT hotkey_reset_rect{};
    bool hotkey_capture_active = false;
    HotkeyAction hotkey_capture_action = HotkeyAction::toggle_settings;
    std::wstring hotkey_feedback;
    bool hotkey_feedback_error = false;
    RECT close_rect{};
    RECT preset_compact_rect{};
    RECT preset_standard_rect{};
    RECT ui_selector_rect{};
    RECT global_subtitle_selector_rect{};
    RECT channel_language_selector_rects[4]{};
    RECT lyrics_selector_rect{};
    RECT bottom_selector_rect{};
    RECT order_selector_rect{};
    RECT missing_selector_rect{};
    RECT police_selector_rect{};
    RECT reset_page_rect{};
    RECT reset_all_rect{};
    RECT spacing_card_rect{};
    RECT preview_rect{};
    RECT preview_meta_rect{};
    RECT preview_dot_rect{};
    RECT language_card_rect{};
    // 字幕页选项卡片的真实绘制矩形，用于核对各行是否仍在卡片内。
    RECT captions_card_rect{};
    // 字幕页实时预览块的布局矩形，与卡片分开，便于核对遮挡关系。
    RECT captions_preview_rect{};
    // 字幕语言页的选项卡片矩形，与字幕页卡片同风格同几何。
    RECT languages_card_rect{};
    RECT resource_list_rect{};
    std::array<RECT, 4> resource_action_rects{};
    RECT startup_update_check_rect{};
    RECT plugin_update_rect{};
    // 资源页标题描述与插件更新反馈的真实字形墨迹边界（像素，生产绘制时记录）。
    struct InkBBox {
        double left = 0.0;
        double top = 0.0;
        double right = 0.0;
        double bottom = 0.0;
    };
    InkBBox resource_title_ink{};
    InkBBox resource_description_ink{};
    InkBBox plugin_update_ink{};
    SettingsState state;
    leonidaradio::hud::HudScene hud_scene;
    leonidaradio::hud::OverlayError hud_start_error =
        leonidaradio::hud::OverlayError::none;
    leonidaradio::hud::HudOverlayDiagnostics hud;
};

// 可选端口：把设置即时应用到现有唯一 HUD 会话（runtime 实际使用的 HUD 与字幕状态）。
// apply 接受完整设置状态；接受时把现有会话当前实际发布的场景写入 applied_scene 并返回 true。
// 调用可能来自设置 UI 线程或任意外部线程，实现须自行保证线程安全，且不得回调
// SettingsController。端口非空时，SettingsController 不创建、不停止自有 HUD。
struct HudApplyPort {
    hud::detail::PortModulePin module_pin;
    std::function<bool(
        const SettingsState& state,
        leonidaradio::hud::HudScene& applied_scene)> apply;

    HudApplyPort() = default;
    HudApplyPort(const HudApplyPort& other) {
        if (!module_pin.retain_from(other.module_pin)) {
            throw std::runtime_error("module pin retain failed");
        }
        apply = other.apply;
    }
    HudApplyPort(HudApplyPort&& other) noexcept
        : module_pin(std::move(other.module_pin)), apply(std::move(other.apply)) {}
    HudApplyPort& operator=(const HudApplyPort& other) {
        if (this != &other) {
            HudApplyPort temp(other);
            swap(temp);
        }
        return *this;
    }
    HudApplyPort& operator=(HudApplyPort&& other) noexcept {
        if (this != &other) {
            apply = {};
            module_pin.release_handle();
            module_pin = std::move(other.module_pin);
            apply = std::move(other.apply);
        }
        return *this;
    }
    void swap(HudApplyPort& other) noexcept {
        std::swap(module_pin.handle, other.module_pin.handle);
        apply.swap(other.apply);
    }
};
struct SettingsOptions {
    std::filesystem::path config_path;
    std::filesystem::path font_path;
    HWND owner_window = nullptr;
    std::wstring adapter_name;
    bool allow_warp_fallback = true;
    bool register_hotkey = true;
    // 非设置动作的通用派发边界，在设置窗口线程调用；
    // 返回 false 或缺省时窗口显示本地化不可用反馈。
    std::function<bool(HotkeyAction)> dispatch_hotkey;
    bool hold_module_reference = false;
    void (*exit_observer)(void*) noexcept = nullptr;
    void* exit_observer_context = nullptr;
    // 非空时由现有 HUD 会话负责实际呈现；仅端口为空时控制器才启动独立测试宿主。
    HudApplyPort hud_port;
    // 非空时由后续资源集成者提供扫描、导入与选择；缺省时资源页诚实提示不可用。
    ResourceServicePort resource_port;
    // 系统 URL 打开边界：缺省时控制器安装 ShellExecuteW 实现。
    // 回调返回 false 表示打开失败，资源页据此显示可见反馈。
    std::function<bool(const std::wstring& url)> open_url;
    // 系统界面首选语言边界：缺省时使用 Windows 用户首选界面语言列表。
    // 列表按优先级排列，为空或全部未命中时回退英语；区域格式不参与判定。
    std::function<std::vector<std::wstring>()> preferred_ui_languages;
    // 显式版本与 GitHub Releases 边界：生产由 coordinator 注入实际版本与
    // WinHTTP/JSON 实现；缺省时禁用插件更新检查，普通设置窗口启动不联网。
    std::string plugin_version;
    struct PluginUpdateResponse {
        bool transport_ok = false;
        std::string latest_tag;
        std::wstring releases_url;
    };
    // 在后台线程调用；回调须在退出信号置位后尽快返回，以便安全停退。
    std::function<PluginUpdateResponse(const std::atomic<bool>& stop_requested)>
        fetch_plugin_release;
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
    [[nodiscard]] RuntimeDiagnosticsSnapshot runtime_diagnostics() const noexcept;
    void publish_runtime_diagnostics(RuntimeDiagnosticsSnapshot snapshot) noexcept;
    [[nodiscard]] UiLanguage detected_ui_language() const noexcept;
    [[nodiscard]] leonidaradio::hud::HudScene hud_scene() const noexcept;

    [[nodiscard]] bool toggle_open() noexcept;
    [[nodiscard]] bool set_open(bool open) noexcept;
    [[nodiscard]] bool select_page(SettingsPage page) noexcept;
    [[nodiscard]] bool set_han_spacing(int percent) noexcept;
    [[nodiscard]] bool set_ui_language(UiLanguage language) noexcept;
    [[nodiscard]] bool set_global_subtitle_language(const std::string& locale) noexcept;
    [[nodiscard]] bool set_global_subtitle_language_auto() noexcept;
    [[nodiscard]] bool set_channel_language(
        CaptionChannel channel,
        const std::string& locale) noexcept;
    [[nodiscard]] bool clear_channel_language(CaptionChannel channel) noexcept;
    [[nodiscard]] bool set_lyrics_mode(CaptionMode mode) noexcept;
    [[nodiscard]] bool set_bottom_caption_mode(CaptionMode mode) noexcept;
    [[nodiscard]] bool set_bilingual_order(BilingualOrder order) noexcept;
    [[nodiscard]] bool set_missing_translation_policy(
        MissingTranslationPolicy policy) noexcept;
    [[nodiscard]] bool set_police_caption_mode(CaptionMode mode) noexcept;
    [[nodiscard]] bool set_startup_update_check(bool enabled) noexcept;
    [[nodiscard]] bool set_hotkey(HotkeyAction action, const HotkeyBinding& binding) noexcept;
    [[nodiscard]] bool clear_hotkey(HotkeyAction action) noexcept;
    [[nodiscard]] bool reset_hotkeys() noexcept;
    [[nodiscard]] bool begin_hotkey_capture(HotkeyAction action) noexcept;
    [[nodiscard]] bool cancel_hotkey_capture() noexcept;
    [[nodiscard]] bool check_plugin_update() noexcept;
    [[nodiscard]] bool reset_page(SettingsPage page) noexcept;
    [[nodiscard]] bool reset_all() noexcept;
    [[nodiscard]] bool request_resource(const ResourceRequest& request) noexcept;
    [[nodiscard]] ResourceSnapshot resource_snapshot() const noexcept;
    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;

private:
    explicit SettingsController(std::shared_ptr<detail::SettingsControl> control) noexcept;
    std::shared_ptr<detail::SettingsControl> control_;
};

}  // namespace leonidaradio::settings
