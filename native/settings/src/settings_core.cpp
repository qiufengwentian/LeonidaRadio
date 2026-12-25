#include "leonidaradio/settings/settings.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"

#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace leonidaradio::settings {

namespace detail {

using namespace leonidaradio::hud;

namespace {

constexpr char kRequiredGlyphs[] =
    "海岸公路畅通，在旧餐馆旁会合。"
    "把车窗摇下来吧，让海风陪你走完这一段。"
    "Roll your window down. Let the sea breeze take you home."
    "The coast road is clear. Meet me by the old diner.";

constexpr wchar_t kPreviewChinese[] = L"海岸公路畅通，在旧餐馆旁会合。";
constexpr wchar_t kPreviewEnglish[] =
    L"The coast road is clear. Meet me by the old diner.";
constexpr wchar_t kHudChinese[] = L"把车窗摇下来吧，让海风陪你走完这一段。";
constexpr wchar_t kHudEnglish[] =
    L"Roll your window down. Let the sea breeze take you home.";

struct PreviewLines {
    std::wstring first;
    std::wstring second;
    bool chinese_visible = false;
    bool english_visible = false;
};

PreviewLines preview_for(
    const SettingsState& state,
    SettingsPage page,
    PreviewChannel preview_channel) noexcept {
    PreviewLines result;
    const bool english_ui = state.ui_language == UiLanguage::english;
    CaptionMode mode = state.lyrics_mode;
    if (page == SettingsPage::appearance) {
        mode = CaptionMode::bilingual;
    } else if (page == SettingsPage::captions) {
        mode = preview_channel == PreviewChannel::bottom_caption
            ? state.bottom_caption_mode
            : state.lyrics_mode;
    }
    bool show_chinese = mode != CaptionMode::original;
    bool show_english = mode != CaptionMode::translation;
    if (english_ui) {
        show_chinese = false;
        show_english = true;
    }
    result.chinese_visible = show_chinese;
    result.english_visible = show_english;
    const bool chinese_first =
        state.bilingual_order == BilingualOrder::translation_first;
    if (show_chinese && show_english) {
        result.first = chinese_first ? kPreviewChinese : kPreviewEnglish;
        result.second = chinese_first ? kPreviewEnglish : kPreviewChinese;
    } else if (show_chinese) {
        result.first = kPreviewChinese;
    } else if (show_english) {
        result.first = kPreviewEnglish;
    }
    return result;
}

void apply_state_locked(
    SettingsControl& control,
    const SettingsState& requested,
    bool persist) {
    const SettingsState state = sanitize(requested);
    const bool changed = !same_state(state, control.applied_state);
    control.state_snapshot = state;
    if (changed) {
        control.applied_state = state;
        control.state_revision += 1;
        if (control.hud != nullptr) {
            control.diagnostics.hud_scene =
                make_hud_scene(state, control.options.font_path);
            if (control.hud->set_scene(control.diagnostics.hud_scene)) {
                control.hud_update_count += 1;
            }
        } else if (control.options.hud_port.apply) {
            // 端口模式：由现有唯一 HUD 会话把设置写入真实场景与字幕状态。
            bool accepted = false;
            HudScene applied_scene;
            try {
                accepted = control.options.hud_port.apply(state, applied_scene);
            } catch (...) {
                accepted = false;
                control.last_error = "HUD settings port rejected state";
            }
            if (accepted) {
                control.diagnostics.hud_scene = std::move(applied_scene);
                control.last_error.clear();
                control.hud_update_count += 1;
            } else if (control.last_error.empty()) {
                control.last_error = "HUD settings port rejected state";
            }
        }
        refresh_preview(control);
    }
    if (persist) {
        const SaveStatus saved =
            save_settings_file(control.options.config_path, state);
        if (saved == SaveStatus::failed) {
            control.autosave_failures += 1;
            control.last_save_status = "failed";
        } else if (saved == SaveStatus::saved) {
            control.save_count += 1;
            control.last_save_status = "saved";
        } else {
            control.last_save_status = "unchanged";
        }
    }
    publish_locked(control);
}

void invalidate_window(SettingsControl& control) noexcept {
    if (control.window != nullptr) {
        InvalidateRect(control.window, nullptr, FALSE);
    }
}

}  // namespace

bool same_state(
    const SettingsState& left,
    const SettingsState& right) noexcept {
    return left.schema_version == right.schema_version &&
        left.ui_language == right.ui_language &&
        left.han_spacing_percent == right.han_spacing_percent &&
        left.lyrics_mode == right.lyrics_mode &&
        left.bottom_caption_mode == right.bottom_caption_mode &&
        left.bilingual_order == right.bilingual_order;
}

HudScene make_hud_scene(
    const SettingsState& state,
    const std::filesystem::path& font_path) {
    HudScene scene;
    scene.font_path = font_path.wstring();
    scene.expected_family = L"Maple Mono CN";
    scene.spacing_percent = state.han_spacing_percent;
    scene.visible = true;

    if (state.bottom_caption_mode == CaptionMode::original) {
        scene.lines.push_back({
            .text = kHudEnglish,
            .design_font_size = 25.0,
            .design_center_x = 960.0,
            .design_baseline_y = 934.0,
            .color = 0xFFFFFEF5u,
            .opacity = 1.0,
        });
    } else if (state.bottom_caption_mode == CaptionMode::translation) {
        scene.lines.push_back({
            .text = kHudChinese,
            .design_font_size = 25.0,
            .design_center_x = 960.0,
            .design_baseline_y = 934.0,
            .color = 0xFFFFFEF5u,
            .opacity = 1.0,
        });
    } else {
        const bool chinese_first =
            state.bilingual_order == BilingualOrder::translation_first;
        scene.lines.push_back({
            .text = chinese_first ? kHudChinese : kHudEnglish,
            .design_font_size = 25.0,
            .design_center_x = 960.0,
            .design_baseline_y = 909.0,
            .color = 0xFFFFFEF5u,
            .opacity = 1.0,
        });
        scene.lines.push_back({
            .text = chinese_first ? kHudEnglish : kHudChinese,
            .design_font_size = 18.0,
            .design_center_x = 960.0,
            .design_baseline_y = 940.0,
            .color = 0xFFE8E7DFu,
            .opacity = 0.78,
        });
    }
    return scene;
}

void publish_locked(SettingsControl& control) noexcept {
    auto& diag = control.diagnostics;
    diag.open = control.open;
    diag.page = control.page;
    diag.focused = control.focused;
    diag.capture_active = control.capture_active;
    diag.focused_control = control.focused_control;
    diag.state_revision = control.state_revision;
    diag.save_count = control.save_count;
    diag.hud_update_count = control.hud_update_count;
    diag.reset_count = control.reset_count;
    diag.autosave_failures = control.autosave_failures;
    diag.last_save_status = control.last_save_status;
    diag.last_error = control.last_error;
    diag.state = control.state_snapshot;
}

void refresh_preview(SettingsControl& control) {
    if (control.layouts == nullptr) {
        return;
    }
    const PreviewLines preview = preview_for(
        control.state_snapshot, control.page, control.preview_channel);
    control.diagnostics.preview_first_text = preview.first;
    control.diagnostics.preview_second_text = preview.second;
    control.diagnostics.preview_chinese_visible = preview.chinese_visible;
    control.diagnostics.preview_english_visible = preview.english_visible;
    if (preview.chinese_visible) {
        control.preview_chinese = control.layouts->layout_line(
            kPreviewChinese,
            {.font_size = 31.5,
             .spacing_percent = control.state_snapshot.han_spacing_percent});
        control.diagnostics.preview_chinese_width =
            control.preview_chinese != nullptr ? control.preview_chinese->width : 0.0;
    } else {
        control.preview_chinese.reset();
        control.diagnostics.preview_chinese_width = 0.0;
    }
    if (preview.english_visible) {
        control.preview_english = control.layouts->layout_line(
            kPreviewEnglish,
            {.font_size = 15.0,
             .spacing_percent = control.state_snapshot.han_spacing_percent});
        control.diagnostics.preview_english_width =
            control.preview_english != nullptr ? control.preview_english->width : 0.0;
    } else {
        control.preview_english.reset();
        control.diagnostics.preview_english_width = 0.0;
    }
    const auto& stats = control.layouts->statistics();
    control.diagnostics.preview_layout_builds = stats.line_layout_builds;
    control.diagnostics.preview_cache_hits = stats.cache_hits;
}

void update_state(
    SettingsControl& control,
    const SettingsState& requested,
    bool persist) noexcept {
    try {
        std::lock_guard lock(control.mutex);
        apply_state_locked(control, requested, persist);
    } catch (...) {
        std::lock_guard lock(control.mutex);
        control.last_error = "settings state update failed";
        control.autosave_failures += 1;
        publish_locked(control);
    }
    invalidate_window(control);
}

void select_page(SettingsControl& control, SettingsPage page) noexcept {
    {
        std::lock_guard lock(control.mutex);
        control.page = page;
        control.focused_control =
            "nav." + std::to_string(static_cast<int>(page));
        refresh_preview(control);
        publish_locked(control);
    }
    invalidate_window(control);
}

void reset_page_state(SettingsControl& control, SettingsPage page) noexcept {
    const SettingsState current = [&]() {
        std::lock_guard lock(control.mutex);
        return control.state_snapshot;
    }();
    SettingsState state = current;
    const SettingsState defaults = default_settings();
    if (page == SettingsPage::appearance) {
        state.han_spacing_percent = defaults.han_spacing_percent;
        state.ui_language = defaults.ui_language;
    } else if (page == SettingsPage::captions) {
        state.lyrics_mode = defaults.lyrics_mode;
        state.bottom_caption_mode = defaults.bottom_caption_mode;
        state.bilingual_order = defaults.bilingual_order;
    }
    update_state(control, state, true);
    {
        std::lock_guard lock(control.mutex);
        control.reset_count += 1;
        publish_locked(control);
    }
}

void reset_all_state(SettingsControl& control) noexcept {
    {
        std::lock_guard lock(control.mutex);
        control.preview_channel = PreviewChannel::lyrics;
    }
    update_state(control, default_settings(), true);
    {
        std::lock_guard lock(control.mutex);
        control.reset_count += 1;
        publish_locked(control);
    }
}

}  // namespace detail

using namespace leonidaradio::hud;

bool detail::has_external_hud(const detail::SettingsControl& control) noexcept {
    return static_cast<bool>(control.options.hud_port.apply);
}

SettingsController::SettingsController(detail::SettingsControl* control) noexcept
    : control_(control) {}

SettingsController::~SettingsController() {
    request_stop();
    (void)wait_until_exited(5000);
}

bool SettingsController::start(
    const SettingsOptions& options,
    std::unique_ptr<SettingsController>& out) noexcept {
    out.reset();
    if (options.config_path.empty() || options.font_path.empty()) {
        return false;
    }
    try {
        auto control = std::make_unique<detail::SettingsControl>();
        control->options = options;
        control->diagnostics.load_status =
            load_settings_file(options.config_path, control->state_snapshot);
        control->state_snapshot = sanitize(control->state_snapshot);
        control->applied_state = control->state_snapshot;

        std::unique_ptr<MapleFont> font;
        const auto font_result = MapleFont::open(
            options.font_path.wstring(),
            L"Maple Mono CN",
            detail::kRequiredGlyphs,
            font);
        if (font_result != FontLoadError::none || font == nullptr) {
            return false;
        }
        control->font = std::move(font);
        control->layouts = std::make_unique<TextLayoutCache>(*control->font, 256);

        control->diagnostics.hud_scene = detail::make_hud_scene(
            control->state_snapshot, options.font_path);
        if (!detail::has_external_hud(*control)) {
            HudOverlayOptions hud_options;
            hud_options.target_window = options.owner_window;
            hud_options.adapter_name = options.adapter_name;
            hud_options.allow_warp_fallback = options.allow_warp_fallback;
            hud_options.hold_module_reference = options.hold_module_reference;
            hud_options.exit_observer = options.exit_observer;
            hud_options.exit_observer_context = options.exit_observer_context;
            control->diagnostics.hud_start_error = HudOverlay::start(
                control->diagnostics.hud_scene,
                hud_options,
                control->hud,
                5000);
            if (control->diagnostics.hud_start_error != OverlayError::none) {
                control->last_error = "HUD overlay start failed";
            }
        } else {
            // 生产模式不创建第二个 HUD 所有者；初始状态由外部会话按自身节奏应用。
            control->diagnostics.hud_start_error = OverlayError::none;
        }

        control->diagnostics.running = true;
        {
            std::lock_guard lock(control->mutex);
            detail::refresh_preview(*control);
            detail::publish_locked(*control);
        }
        control->ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (control->ready_event == nullptr) {
            control->diagnostics.running = false;
            if (control->hud != nullptr) {
                control->hud->request_stop();
                (void)control->hud->wait_until_exited(5000);
                control->hud.reset();
            }
            return false;
        }
        detail::SettingsControl* raw = control.get();
        control->ui_thread = CreateThread(
            nullptr,
            0,
            &detail::settings_ui_thread,
            raw,
            0,
            nullptr);
        if (control->ui_thread == nullptr) {
            control->diagnostics.running = false;
            if (control->hud != nullptr) {
                control->hud->request_stop();
                (void)control->hud->wait_until_exited(5000);
                control->hud.reset();
            }
            return false;
        }
        const DWORD wait = WaitForSingleObject(control->ready_event, 5000);
        bool window_ready = false;
        {
            std::lock_guard lock(control->mutex);
            window_ready = control->window != nullptr && control->diagnostics.running;
        }
        if (wait != WAIT_OBJECT_0 || !window_ready) {
            if (control->window != nullptr) {
                (void)PostMessageW(control->window, detail::kMessageStop, 0, 0);
            }
            if (control->ui_thread != nullptr) {
                (void)WaitForSingleObject(control->ui_thread, 5000);
                CloseHandle(control->ui_thread);
                control->ui_thread = nullptr;
            }
            if (control->hud != nullptr) {
                control->hud->request_stop();
                (void)control->hud->wait_until_exited(5000);
                control->hud.reset();
            }
            return false;
        }
        {
            std::lock_guard lock(control->mutex);
            detail::publish_locked(*control);
        }
        out.reset(new (std::nothrow) SettingsController(control.release()));
        if (out == nullptr) {
            return false;
        }
        return true;
    } catch (...) {
        out.reset();
        return false;
    }
}

SettingsState SettingsController::state() const noexcept {
    if (control_ == nullptr) {
        return default_settings();
    }
    std::lock_guard lock(control_->mutex);
    return control_->state_snapshot;
}

SettingsDiagnostics SettingsController::diagnostics() const noexcept {
    if (control_ == nullptr) {
        return {};
    }
    std::lock_guard lock(control_->mutex);
    SettingsDiagnostics result = control_->diagnostics;
    if (control_->hud != nullptr && !detail::has_external_hud(*control_)) {
        result.hud = control_->hud->diagnostics();
    }
    return result;
}

HudScene SettingsController::hud_scene() const noexcept {
    if (control_ == nullptr) {
        return {};
    }
    std::lock_guard lock(control_->mutex);
    return control_->diagnostics.hud_scene;
}

bool SettingsController::toggle_open() noexcept {
    if (control_ == nullptr) {
        return false;
    }
    bool open = false;
    {
        std::lock_guard lock(control_->mutex);
        open = control_->open;
    }
    return set_open(!open);
}

bool SettingsController::set_open(bool open) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    if (control_->window == nullptr) {
        return false;
    }
    return PostMessageW(
        control_->window,
        open ? detail::kMessageOpen : detail::kMessageClose,
        0,
        0) != FALSE;
}

bool SettingsController::select_page(SettingsPage page) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    detail::select_page(*control_, page);
    return true;
}

bool SettingsController::set_han_spacing(int percent) noexcept {
    if (control_ == nullptr || percent < -50 || percent > 0) {
        return false;
    }
    SettingsState state = this->state();
    state.han_spacing_percent = percent;
    detail::update_state(*control_, state, true);
    return true;
}

bool SettingsController::set_ui_language(UiLanguage language) noexcept {
    if (control_ == nullptr ||
        language < UiLanguage::simplify_chinese ||
        language > UiLanguage::english) {
        return false;
    }
    SettingsState state = this->state();
    state.ui_language = language;
    detail::update_state(*control_, state, true);
    return true;
}

bool SettingsController::set_lyrics_mode(CaptionMode mode) noexcept {
    if (control_ == nullptr ||
        mode < CaptionMode::bilingual ||
        mode > CaptionMode::translation) {
        return false;
    }
    SettingsState state = this->state();
    state.lyrics_mode = mode;
    {
        std::lock_guard lock(control_->mutex);
        if (control_->page == SettingsPage::captions) {
            control_->preview_channel = detail::PreviewChannel::lyrics;
        }
    }
    detail::update_state(*control_, state, true);
    return true;
}

bool SettingsController::set_bottom_caption_mode(CaptionMode mode) noexcept {
    if (control_ == nullptr ||
        mode < CaptionMode::bilingual ||
        mode > CaptionMode::translation) {
        return false;
    }
    SettingsState state = this->state();
    state.bottom_caption_mode = mode;
    {
        std::lock_guard lock(control_->mutex);
        if (control_->page == SettingsPage::captions) {
            control_->preview_channel = detail::PreviewChannel::bottom_caption;
        }
    }
    detail::update_state(*control_, state, true);
    return true;
}

bool SettingsController::set_bilingual_order(BilingualOrder order) noexcept {
    if (control_ == nullptr ||
        order < BilingualOrder::translation_first ||
        order > BilingualOrder::original_first) {
        return false;
    }
    SettingsState state = this->state();
    state.bilingual_order = order;
    detail::update_state(*control_, state, true);
    return true;
}

bool SettingsController::reset_page(SettingsPage page) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    detail::reset_page_state(*control_, page);
    return true;
}

bool SettingsController::reset_all() noexcept {
    if (control_ == nullptr) {
        return false;
    }
    detail::reset_all_state(*control_);
    return true;
}

void SettingsController::request_stop() noexcept {
    if (control_ == nullptr) {
        return;
    }
    if (control_->window != nullptr) {
        (void)PostMessageW(
            control_->window, detail::kMessageStop, 0, 0);
    }
}

bool SettingsController::wait_until_exited(
    std::uint32_t timeout_ms) noexcept {
    if (control_ == nullptr) {
        return true;
    }
    if (control_->ui_thread != nullptr) {
        const DWORD wait = WaitForSingleObject(control_->ui_thread, timeout_ms);
        if (wait != WAIT_OBJECT_0) {
            return false;
        }
        CloseHandle(control_->ui_thread);
        control_->ui_thread = nullptr;
    }
    if (control_->hud != nullptr && !detail::has_external_hud(*control_)) {
        control_->hud->request_stop();
        (void)control_->hud->wait_until_exited(5000);
        control_->hud.reset();
    }
    if (control_->ready_event != nullptr) {
        CloseHandle(control_->ready_event);
        control_->ready_event = nullptr;
    }
    return true;
}

}  // namespace leonidaradio::settings
