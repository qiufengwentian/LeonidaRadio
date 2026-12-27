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

}

void post_stop_message_locked(SettingsControl& control) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window != nullptr) {
        (void)PostMessageW(window, kMessageStop, 0, 0);
    }
}

namespace {

void apply_state_locked(
    SettingsControl& control,
    const SettingsState& requested,
    bool persist) {
    const SettingsState state = sanitize(requested);
    const bool snapshot_changed = !same_state(state, control.state_snapshot);
    const bool changed =
        !control.has_applied_state || !same_state(state, control.applied_state);
    control.state_snapshot = state;
    if (snapshot_changed) {
        control.diagnostics.state_revision += 1;
    }
    bool has_port = false;
    if (control.hud != nullptr) {
        has_port = true;
    } else if (control.options.hud_port.apply) {
        has_port = true;
    }
    if (changed) {
        bool accepted = false;
        HudScene applied_scene;
        if (control.hud != nullptr) {
            applied_scene = make_hud_scene(state, control.options.font_path);
            try {
                accepted = control.hud->set_scene(applied_scene);
            } catch (...) {
                accepted = false;
            }
        } else if (control.options.hud_port.apply) {
            // 端口模式：由现有唯一 HUD 会话把设置写入真实场景与字幕状态。
            try {
                accepted = control.options.hud_port.apply(state, applied_scene);
            } catch (...) {
                accepted = false;
            }
        }
        if (accepted) {
            // 只有端口/宿主实际接受后，才推进“已应用”状态并允许后续同值短路。
            control.has_applied_state = true;
            control.applied_state = state;
            control.diagnostics.hud_scene = std::move(applied_scene);
            control.diagnostics.hud_update_count += 1;
            control.diagnostics.hud_apply_status = HudApplyStatus::applied;
            control.diagnostics.last_error.clear();
        } else if (has_port) {
            control.diagnostics.hud_apply_status = HudApplyStatus::rejected;
            control.diagnostics.last_error = "HUD settings port rejected state";
        }
    } else if (has_port) {
        // 设置值已回到上次实际接受的状态，界面不再是失败待重试状态。
        control.diagnostics.hud_apply_status = HudApplyStatus::applied;
        if (control.diagnostics.last_error == "HUD settings port rejected state") {
            control.diagnostics.last_error.clear();
        }
    }
    // 无论设置值是否变化，预览通道/页面切换都必须重绘预览。
    refresh_preview(control);
    if (persist) {
        const SaveStatus saved =
            save_settings_file(control.options.config_path, state);
        if (saved == SaveStatus::failed) {
            control.diagnostics.autosave_failures += 1;
            control.diagnostics.last_save_status = "failed";
        } else if (saved == SaveStatus::saved) {
            control.diagnostics.save_count += 1;
            control.diagnostics.last_save_status = "saved";
        } else {
            control.diagnostics.last_save_status = "unchanged";
        }
    }
    publish_locked(control);
}

void invalidate_window(SettingsControl& control) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}


}  // namespace

bool stop_owned_overlay(std::unique_ptr<HudOverlay>& overlay) noexcept {
    if (overlay == nullptr) {
        return true;
    }
    overlay->request_stop();
    const bool exited = overlay->wait_until_exited(5000);
    // 析构只释放控制器自己的引用；即便工作线程超时，其自有引用仍会保活到退出。
    overlay.reset();
    return exited;
}

bool wait_ui_thread(SettingsControl& control, std::uint32_t timeout_ms) noexcept {
    HANDLE thread = nullptr;
    {
        std::lock_guard lock(control.mutex);
        thread = control.ui_thread;
    }
    if (thread == nullptr) {
        return true;
    }
    if (WaitForSingleObject(thread, timeout_ms) != WAIT_OBJECT_0) {
        return false;
    }
    {
        std::lock_guard lock(control.mutex);
        if (control.ui_thread == thread) {
            control.ui_thread = nullptr;
            CloseHandle(thread);
        }
    }
    return true;
}

bool shutdown_ui_thread(SettingsControl& control, std::uint32_t timeout_ms) noexcept {
    {
        std::lock_guard lock(control.mutex);
        control.shutting_down = true;
        post_stop_message_locked(control);
    }
    return wait_ui_thread(control, timeout_ms);
}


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
    diag.state = control.state_snapshot;
    if (control.shutting_down) {
        post_stop_message_locked(control);
    }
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
    control.diagnostics.preview_meta_visible = true;
    control.diagnostics.preview_chinese_font_size = 21.0;
    control.diagnostics.preview_english_font_size = 10.0;
    control.diagnostics.preview_meta_font_size = 9.0;
    if (preview.chinese_visible) {
        control.preview_chinese = control.layouts->layout_line(
            kPreviewChinese,
            {.font_size = 21.0,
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
            {.font_size = 10.0,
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

bool try_apply_mutation(
    SettingsControl& control,
    const std::function<void(SettingsState&)>& mutate,
    SettingsPage preview_page,
    std::optional<PreviewChannel> preview_channel,
    bool persist) noexcept {
    bool succeeded = false;
    try {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        SettingsState state = control.state_snapshot;
        mutate(state);
        if (preview_channel.has_value() &&
            control.page == preview_page) {
            control.preview_channel = *preview_channel;
        }
        apply_state_locked(control, state, persist);
        succeeded = true;
    } catch (...) {
        std::lock_guard lock(control.mutex);
        control.diagnostics.last_error = "settings state update failed";
        control.diagnostics.autosave_failures += 1;
        publish_locked(control);
    }
    invalidate_window(control);
    return succeeded;
}

void apply_mutation(
    SettingsControl& control,
    const std::function<void(SettingsState&)>& mutate,
    SettingsPage preview_page,
    std::optional<PreviewChannel> preview_channel,
    bool persist) noexcept {
    (void)try_apply_mutation(
        control, mutate, preview_page, preview_channel, persist);
}

bool try_select_page(SettingsControl& control, SettingsPage page) noexcept {
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        control.page = page;
        control.diagnostics.focused_control =
            "nav." + std::to_string(static_cast<int>(page));
        layout_rects(control);
        refresh_preview(control);
        publish_locked(control);
    }
    invalidate_window(control);
    return true;
}

void select_page(SettingsControl& control, SettingsPage page) noexcept {
    (void)try_select_page(control, page);
}

bool try_reset_page_state(SettingsControl& control, SettingsPage page) noexcept {
    bool succeeded = false;
    try {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        SettingsState state = control.state_snapshot;
        const SettingsState defaults = default_settings();
        if (page == SettingsPage::appearance) {
            state.han_spacing_percent = defaults.han_spacing_percent;
            state.ui_language = defaults.ui_language;
        } else if (page == SettingsPage::captions) {
            state.lyrics_mode = defaults.lyrics_mode;
            state.bottom_caption_mode = defaults.bottom_caption_mode;
            state.bilingual_order = defaults.bilingual_order;
            control.preview_channel = PreviewChannel::lyrics;
        }
        control.diagnostics.reset_count += 1;
        apply_state_locked(control, state, true);
        succeeded = true;
    } catch (...) {
        std::lock_guard lock(control.mutex);
        control.diagnostics.last_error = "settings reset failed";
        publish_locked(control);
    }
    invalidate_window(control);
    return succeeded;
}

void reset_page_state(SettingsControl& control, SettingsPage page) noexcept {
    (void)try_reset_page_state(control, page);
}

bool try_reset_all_state(SettingsControl& control) noexcept {
    bool succeeded = false;
    try {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        control.preview_channel = PreviewChannel::lyrics;
        control.diagnostics.reset_count += 1;
        apply_state_locked(control, default_settings(), true);
        succeeded = true;
    } catch (...) {
        std::lock_guard lock(control.mutex);
        control.diagnostics.last_error = "settings reset failed";
        publish_locked(control);
    }
    invalidate_window(control);
    return succeeded;
}

void reset_all_state(SettingsControl& control) noexcept {
    (void)try_reset_all_state(control);
}

}  // namespace detail

using namespace leonidaradio::hud;

detail::SettingsControl::~SettingsControl() {
    if (ui_thread != nullptr) {
        // 析构只在调用方已经证明 UI 线程退出后发生；安全关闭遗留句柄。
        CloseHandle(ui_thread);
        ui_thread = nullptr;
    }
    if (ready_event != nullptr) {
        CloseHandle(ready_event);
        ready_event = nullptr;
    }
}

bool detail::has_external_hud(const detail::SettingsControl& control) noexcept {
    return static_cast<bool>(control.options.hud_port.apply);
}

SettingsController::SettingsController(
    std::shared_ptr<detail::SettingsControl> control) noexcept
    : control_(std::move(control)) {}

SettingsController::~SettingsController() {
    request_stop();
    (void)wait_until_exited(5000);
    // 有界等待超时时控制块由 UI 线程最后释放；线程已退出时在此同步释放全部资源。
    control_.reset();
}

bool SettingsController::start(
    const SettingsOptions& options,
    std::unique_ptr<SettingsController>& out) noexcept {
    out.reset();
    if (options.config_path.empty() || options.font_path.empty()) {
        return false;
    }
    try {
        auto control = std::make_shared<detail::SettingsControl>();
        control->options = options;
        control->diagnostics.load_status =
            load_settings_file(options.config_path, control->state_snapshot);
        control->state_snapshot = sanitize(control->state_snapshot);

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
                control->diagnostics.last_error = "HUD overlay start failed";
            } else if (control->hud != nullptr) {
                control->applied_state = control->state_snapshot;
                control->has_applied_state = true;
                control->diagnostics.hud_apply_status = HudApplyStatus::applied;
            }
        } else {
            // 生产模式不创建第二个 HUD 所有者；初始状态由外部会话按自身节奏应用。
            control->diagnostics.hud_start_error = OverlayError::none;
            control->has_applied_state = false;
        }

        {
            std::lock_guard lock(control->mutex);
            detail::layout_rects(*control);
            detail::refresh_preview(*control);
            detail::publish_locked(*control);
        }
        control->ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (control->ready_event == nullptr) {
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        auto* thread_start = new (std::nothrow) detail::SettingsUiThreadStart;
        if (thread_start == nullptr) {
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        thread_start->control = control;
        if (options.hold_module_reference) {
            HMODULE module = nullptr;
            if (GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(&detail::settings_ui_thread),
                    &module) == FALSE ||
                module == nullptr) {
                delete thread_start;
                std::lock_guard lock(control->mutex);
                detail::stop_owned_overlay(control->hud);
                return false;
            }
            thread_start->module = module;
        }
        control->ui_thread = CreateThread(
            nullptr,
            0,
            &detail::settings_ui_thread,
            thread_start,
            0,
            nullptr);
        if (control->ui_thread == nullptr) {
            if (thread_start->module != nullptr) {
                FreeLibrary(thread_start->module);
            }
            delete thread_start;
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        const DWORD wait = WaitForSingleObject(control->ready_event, 5000);
        bool window_ready = false;
        {
            std::lock_guard lock(control->mutex);
            window_ready = control->window.load(std::memory_order_acquire) != nullptr &&
                control->diagnostics.running;
        }
        if (wait != WAIT_OBJECT_0 || !window_ready) {
            (void)detail::shutdown_ui_thread(*control, 5000);
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        {
            std::lock_guard lock(control->mutex);
            detail::publish_locked(*control);
        }
        out.reset(new (std::nothrow) SettingsController(control));
        if (out == nullptr) {
            (void)detail::shutdown_ui_thread(*control, 5000);
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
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
        if (control_->shutting_down) {
            return false;
        }
        open = control_->open;
    }
    return set_open(!open);
}

bool SettingsController::set_open(bool open) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    HWND window = nullptr;
    {
        std::lock_guard lock(control_->mutex);
        if (control_->shutting_down) {
            return false;
        }
        window = control_->window.load(std::memory_order_acquire);
    }
    if (window == nullptr) {
        return false;
    }
    return PostMessageW(
        window,
        open ? detail::kMessageOpen : detail::kMessageClose,
        0,
        0) != FALSE;
}

bool SettingsController::select_page(SettingsPage page) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_select_page(*control_, page);
}

bool SettingsController::set_han_spacing(int percent) noexcept {
    if (control_ == nullptr || percent < -50 || percent > 0) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [percent](SettingsState& state) { state.han_spacing_percent = percent; },
        SettingsPage::appearance,
        std::nullopt,
        true);
}

bool SettingsController::set_ui_language(UiLanguage language) noexcept {
    if (control_ == nullptr ||
        language < UiLanguage::simplify_chinese ||
        language > UiLanguage::english) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [language](SettingsState& state) { state.ui_language = language; },
        SettingsPage::appearance,
        std::nullopt,
        true);
}

bool SettingsController::set_lyrics_mode(CaptionMode mode) noexcept {
    if (control_ == nullptr ||
        mode < CaptionMode::bilingual ||
        mode > CaptionMode::translation) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [mode](SettingsState& state) { state.lyrics_mode = mode; },
        SettingsPage::captions,
        detail::PreviewChannel::lyrics,
        true);
}

bool SettingsController::set_bottom_caption_mode(CaptionMode mode) noexcept {
    if (control_ == nullptr ||
        mode < CaptionMode::bilingual ||
        mode > CaptionMode::translation) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [mode](SettingsState& state) { state.bottom_caption_mode = mode; },
        SettingsPage::captions,
        detail::PreviewChannel::bottom_caption,
        true);
}

bool SettingsController::set_bilingual_order(BilingualOrder order) noexcept {
    if (control_ == nullptr ||
        order < BilingualOrder::translation_first ||
        order > BilingualOrder::original_first) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [order](SettingsState& state) { state.bilingual_order = order; },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::reset_page(SettingsPage page) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_reset_page_state(*control_, page);
}

bool SettingsController::reset_all() noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_reset_all_state(*control_);
}

void SettingsController::request_stop() noexcept {
    if (control_ == nullptr) {
        return;
    }
    {
        std::lock_guard lock(control_->mutex);
        control_->shutting_down = true;
        detail::post_stop_message_locked(*control_);
    }
}

bool SettingsController::wait_until_exited(
    std::uint32_t timeout_ms) noexcept {
    if (control_ == nullptr) {
        return true;
    }
    std::lock_guard lifecycle_lock(control_->lifecycle_mutex);
    if (!detail::wait_ui_thread(*control_, timeout_ms)) {
        return false;
    }
    std::unique_ptr<HudOverlay> owned_overlay;
    {
        std::lock_guard lock(control_->mutex);
        control_->shutting_down = true;
        if (!detail::has_external_hud(*control_)) {
            // 在锁内摘除所有权：诊断读取与自有 HUD 的停止/释放不会再指向同一对象。
            owned_overlay = std::move(control_->hud);
        }
    }
    return detail::stop_owned_overlay(owned_overlay);
}

}  // namespace leonidaradio::settings
