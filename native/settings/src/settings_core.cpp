#include "leonidaradio/settings/settings.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"
#include "leonidaradio/settings/detail/resource_ui_text.hpp"

#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <utility>
#include <vector>

namespace leonidaradio::settings {

namespace detail {

UiLanguage ui_language_from_preference(
    const std::vector<std::wstring>& preferred_names) noexcept;
UiLanguage detect_ui_language(
    const std::vector<std::wstring>& preferred) noexcept;
UiLanguage detect_system_ui_language();

UiLanguage redetect_ui_language(SettingsControl& control) noexcept {
    UiLanguage detected = control.options.preferred_ui_languages
        ? detail::detect_ui_language(control.options.preferred_ui_languages())
        : detail::detect_system_ui_language();
    control.detected_ui_language = detected;
    return detected;
}

using namespace leonidaradio::hud;

namespace {

std::atomic<const HotkeyRegistrationBoundary*> g_hotkey_registration_boundary{
    nullptr};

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
    if (mode == CaptionMode::bilingual) {
        const bool chinese_first =
            state.bilingual_order == BilingualOrder::translation_first;
        result.first = chinese_first ? kPreviewChinese : kPreviewEnglish;
        result.second = chinese_first ? kPreviewEnglish : kPreviewChinese;
        result.chinese_visible = true;
        result.english_visible = true;
        return result;
    }
    bool show_chinese = mode != CaptionMode::original;
    bool show_english = mode != CaptionMode::translation;
    result.chinese_visible = show_chinese;
    result.english_visible = show_english;
    if (show_chinese) {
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
        !control.has_applied_state ||
        state.ui_language != control.applied_state.ui_language ||
        state.subtitle_language_manual !=
            control.applied_state.subtitle_language_manual ||
        state.subtitle_language != control.applied_state.subtitle_language ||
        state.channel_languages != control.applied_state.channel_languages ||
        state.han_spacing_percent != control.applied_state.han_spacing_percent ||
        state.lyrics_mode != control.applied_state.lyrics_mode ||
        state.lyrics_mode_explicit != control.applied_state.lyrics_mode_explicit ||
        state.bottom_caption_mode != control.applied_state.bottom_caption_mode ||
        state.bilingual_order != control.applied_state.bilingual_order ||
        state.missing_translation_policy !=
            control.applied_state.missing_translation_policy ||
        state.police_caption_mode != control.applied_state.police_caption_mode ||
        !same_hotkeys(state, control.applied_state);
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
        left.subtitle_language_manual == right.subtitle_language_manual &&
        left.subtitle_language == right.subtitle_language &&
        left.channel_languages == right.channel_languages &&
        left.han_spacing_percent == right.han_spacing_percent &&
        left.lyrics_mode == right.lyrics_mode &&
        left.lyrics_mode_explicit == right.lyrics_mode_explicit &&
        left.bottom_caption_mode == right.bottom_caption_mode &&
        left.bilingual_order == right.bilingual_order &&
        left.missing_translation_policy == right.missing_translation_policy &&
        left.police_caption_mode == right.police_caption_mode &&
        same_hotkeys(left, right);
}

bool same_hotkeys(
    const SettingsState& left,
    const SettingsState& right) noexcept {
    for (const auto action : kHotkeyActions) {
        const std::size_t index = static_cast<std::size_t>(action);
        if (left.hotkeys[index] != right.hotkeys[index]) {
            return false;
        }
    }
    return true;
}

bool detail::is_hotkey_action(HotkeyAction action) noexcept {
    return action >= HotkeyAction::toggle_settings &&
        action <= HotkeyAction::toggle_layout_edit;
}

UINT detail::hotkey_id_for(HotkeyAction action) noexcept {
    return kHotkeyIdBase + static_cast<UINT>(action);
}

HotkeyBinding detail::capture_hotkey_binding(WPARAM wparam, LPARAM lparam) noexcept {
    const UINT key = static_cast<UINT>(wparam);
    if (key < 0x01 || key > 0xFE) {
        return {};
    }
    switch (key) {
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
        case VK_LWIN:
        case VK_RWIN:
            return {};
        default:
            break;
    }
    UINT modifiers = MOD_NOREPEAT;
    constexpr LPARAM kAltContextBit = static_cast<LPARAM>(1) << 29;
    if ((lparam & kAltContextBit) != 0 ||
        (GetKeyState(VK_MENU) & 0x8000) != 0) {
        modifiers |= MOD_ALT;
    }
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
        modifiers |= MOD_CONTROL;
    }
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) {
        modifiers |= MOD_SHIFT;
    }
    if ((GetKeyState(VK_LWIN) & 0x8000) != 0 ||
        (GetKeyState(VK_RWIN) & 0x8000) != 0) {
        modifiers |= MOD_WIN;
    }
    return HotkeyBinding{modifiers, key};
}

void detail::set_hotkey_registration_boundary(
    const HotkeyRegistrationBoundary* boundary) noexcept {
    g_hotkey_registration_boundary.store(
        boundary, std::memory_order_release);
}

BOOL detail::register_hotkey_boundary(
    HWND window,
    int id,
    UINT modifiers,
    UINT virtual_key) noexcept {
    const HotkeyRegistrationBoundary* boundary =
        g_hotkey_registration_boundary.load(std::memory_order_acquire);
    if (boundary != nullptr && boundary->register_hotkey != nullptr) {
        return boundary->register_hotkey(
            boundary->context, window, id, modifiers, virtual_key);
    }
    return RegisterHotKey(window, id, modifiers, virtual_key);
}

BOOL detail::unregister_hotkey_boundary(HWND window, int id) noexcept {
    const HotkeyRegistrationBoundary* boundary =
        g_hotkey_registration_boundary.load(std::memory_order_acquire);
    if (boundary != nullptr && boundary->unregister_hotkey != nullptr) {
        return boundary->unregister_hotkey(boundary->context, window, id);
    }
    return UnregisterHotKey(window, id);
}

void detail::sync_hotkey_registrations(SettingsControl& control) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window == nullptr || !control.options.register_hotkey) {
        return;
    }
    for (const auto action : kHotkeyActions) {
        const UINT id = hotkey_id_for(action);
        const HotkeyBinding binding =
            control.state_snapshot.hotkeys[static_cast<std::size_t>(action)];
        (void)unregister_hotkey_boundary(window, id);
        if (binding == HotkeyBinding{}) {
            continue;
        }
        const bool registered = register_hotkey_boundary(
            window, id, binding.modifiers, binding.virtual_key) != FALSE;
        if (action == HotkeyAction::toggle_settings) {
            control.diagnostics.hotkey_registered = registered;
        }
    }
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
    diag.hotkey_capture_active = control.hotkey_capture_active;
    diag.hotkey_capture_action = control.hotkey_capture_action;
    diag.state = control.state_snapshot;
    diag.resources = control.resource_snapshot_value;
    diag.resource_guidance_deferred = control.resource_guidance_deferred;
    diag.resource_guidance_visible =
        detail::resource_guidance_card_visible(diag.resources);
    diag.resource_guidance_active = detail::resource_guidance_active(
        diag.resources,
        control.resource_guidance_deferred);
    diag.resource_guidance_status = control.resource_guidance_status;
    diag.resource_guidance_status_error =
        control.resource_guidance_status_error;
    diag.plugin_update_download_open_failed =
        control.plugin_update_download_open_failed;
    diag.plugin_update_download_opened =
        control.plugin_update_download_opened;
    if (control.shutting_down) {
        post_stop_message_locked(control);
    }
}

void post_resource_update(SettingsControl& control) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window != nullptr && IsWindowVisible(window)) {
        (void)PostMessageW(window, kMessageResourceUpdate, 0, 0);
    }
}

namespace {

const wchar_t* action_name(ResourceRequestKind kind) noexcept {
    switch (kind) {
        case ResourceRequestKind::refresh:
            return L"refresh";
        case ResourceRequestKind::select_directory:
            return L"select_directory";
        case ResourceRequestKind::import_archive:
            return L"import_archive";
        case ResourceRequestKind::select_pack:
            return L"select_pack";
        case ResourceRequestKind::unlink_external:
            return L"unlink_external";
        case ResourceRequestKind::fetch_release_catalog:
            return L"fetch_release_catalog";
        case ResourceRequestKind::download_release:
            return L"download_release";
        case ResourceRequestKind::check_updates:
            return L"check_updates";
        case ResourceRequestKind::update_pack:
            return L"update_pack";
        case ResourceRequestKind::reinstall_pack:
            return L"reinstall_pack";
        case ResourceRequestKind::remove_pack:
            return L"remove_pack";
    }
    return L"unknown";
}

bool valid_request(const ResourceRequest& request) noexcept {
    switch (request.kind) {
        case ResourceRequestKind::refresh:
        case ResourceRequestKind::unlink_external:
        case ResourceRequestKind::fetch_release_catalog:
        case ResourceRequestKind::download_release:
        case ResourceRequestKind::check_updates:
        case ResourceRequestKind::update_pack:
        case ResourceRequestKind::remove_pack:
            return true;
        case ResourceRequestKind::select_directory:
        case ResourceRequestKind::import_archive:
            return !request.request_path.empty();
        case ResourceRequestKind::select_pack:
            return !request.locale.empty();
        case ResourceRequestKind::reinstall_pack:
            return !request.request_path.empty();
    }
    return false;
}

struct ResourceWorkerContext {
    std::shared_ptr<SettingsControl> control;
    ResourceServicePort resource_port;
};

bool same_resource_pack(
    const ResourcePackSnapshot& left,
    const ResourcePackSnapshot& right) noexcept {
    return left.locale == right.locale &&
        left.version == right.version &&
        left.path == right.path &&
        left.size_bytes == right.size_bytes &&
        left.updated_at == right.updated_at &&
        left.coverage == right.coverage &&
        left.external_readonly == right.external_readonly &&
        left.selected == right.selected;
}

bool same_resource_payload(
    const ResourceSnapshot& left,
    const ResourceSnapshot& right) noexcept {
    if (left.availability != right.availability ||
        left.selected_locale != right.selected_locale ||
        left.status_message != right.status_message ||
        left.discovery_completed != right.discovery_completed ||
        left.discovery.stage != right.discovery.stage ||
        left.discovery.candidates_visited !=
            right.discovery.candidates_visited ||
        left.discovery.links_skipped != right.discovery.links_skipped ||
        left.discovery.errors_ignored != right.discovery.errors_ignored ||
        left.discovery.last_error != right.discovery.last_error ||
        left.guidance.download_url != right.guidance.download_url ||
        left.guidance.allow_select_directory !=
            right.guidance.allow_select_directory ||
        left.guidance.allow_offline_import !=
            right.guidance.allow_offline_import ||
        left.guidance.allow_later != right.guidance.allow_later ||
        left.preferred_locale != right.preferred_locale ||
        left.download.stage != right.download.stage ||
        left.download.running != right.download.running ||
        left.download.locale != right.download.locale ||
        left.download.received_bytes != right.download.received_bytes ||
        left.download.expected_bytes != right.download.expected_bytes ||
        left.download.failure_reason != right.download.failure_reason ||
        left.download.failure_detail != right.download.failure_detail ||
        left.download.retry_available != right.download.retry_available ||
        left.online_release_available != right.online_release_available ||
        left.packs.size() != right.packs.size() ||
        left.release_packs.size() != right.release_packs.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.packs.size(); ++index) {
        if (!same_resource_pack(left.packs[index], right.packs[index])) {
            return false;
        }
    }
    for (std::size_t index = 0; index < left.release_packs.size(); ++index) {
        const ResourceReleasePackSnapshot& mine = left.release_packs[index];
        const ResourceReleasePackSnapshot& theirs =
            right.release_packs[index];
        if (mine.locale != theirs.locale ||
            mine.subtitle_revision != theirs.subtitle_revision ||
            mine.bundle_bytes != theirs.bundle_bytes) {
            return false;
        }
    }
    return true;
}

const wchar_t* resource_failure_message() noexcept {
    return L"资源服务请求失败，已保留当前选择。";
}

void resource_worker(ResourceWorkerContext& context) noexcept {
    SettingsControl& control = *context.control;
    ResourceServicePort& port = context.resource_port;
    for (;;) {
        ResourceRequest request;
        bool user_request = false;
        {
            std::unique_lock lock(control.mutex);
            control.resource_changed.wait(lock, [&]() {
                return control.resource_stopped ||
                       control.resource_task_running ||
                       control.resource_refresh_pending;
            });
            if (control.resource_stopped) {
                break;
            }
            if (control.resource_task_running) {
                user_request = true;
                request = control.pending_resource_request;
                control.pending_resource_request = {};
            }
            // 用户请求会在 submit 后读取最新 snapshot；后台唤醒只读取一次
            // snapshot 并合并，不把发现通知伪装成一次用户资源操作。
            control.resource_refresh_pending = false;
        }

        ResourceSnapshot result;
        bool snapshot_read = false;
        try {
            if (port.snapshot) {
                if (user_request && port.submit) {
                    port.submit(request);
                }
                result = port.snapshot();
                snapshot_read = true;
            }
        } catch (...) {
            snapshot_read = false;
            result = {};
        }

        // 服务侧受理请求时清空 last_error，被立即拒绝时写入失败原因，
        // 但在线流程被拒不会改 availability。只按 availability 判失败
        // 会把这种请求记成成功，因此在线请求另外认这条失败原因。
        const std::wstring service_failure = result.task.last_error;
        const bool online_request =
            request.kind == ResourceRequestKind::fetch_release_catalog ||
            request.kind == ResourceRequestKind::download_release ||
            request.kind == ResourceRequestKind::check_updates ||
            request.kind == ResourceRequestKind::update_pack;
        const bool rejected = online_request && !service_failure.empty();

        if (!user_request) {
            bool stopped = false;
            bool changed = false;
            {
                std::lock_guard lock(control.mutex);
                stopped = control.resource_stopped;
                if (!stopped) {
                    const ResourceSnapshot previous =
                        control.resource_snapshot_value;
                    if (!snapshot_read) {
                        result = previous;
                        result.availability =
                            ResourceServiceAvailability::failed;
                        if (result.status_message.empty()) {
                            result.status_message = resource_failure_message();
                        }
                    }
                    result.task = previous.task;
                    // 下载在资源服务的后台线程执行：观察唤醒带来的快照里
                    // 下载已结束时在这里收尾任务计数，不靠轮询。
                    bool download_finished = false;
                    if (control.resource_download_running &&
                        !result.download.running) {
                        control.resource_download_running = false;
                        result.task.running = false;
                        result.task.completed_count += 1;
                        if (result.download.stage ==
                            ResourceDownloadStage::failed) {
                            result.task.failed_count += 1;
                            result.task.last_error = result.status_message;
                            // 失败原因在引导卡片里保持可见，玩家可重试。
                            control.resource_guidance_status =
                                result.status_message;
                            control.resource_guidance_status_error = true;
                        } else {
                            result.task.last_error.clear();
                            control.resource_guidance_status.clear();
                            control.resource_guidance_status_error = false;
                        }
                        download_finished = true;
                    }
                    if (!same_resource_payload(previous, result) ||
                        download_finished) {
                        control.resource_snapshot_value = std::move(result);
                        control.resource_update_pending = true;
                        publish_locked(control);
                        changed = true;
                    }
                }
            }
            control.resource_changed.notify_all();
            if (stopped) {
                break;
            }
            if (changed) {
                post_resource_update(control);
            }
        } else {
            const bool failed =
                !snapshot_read ||
                result.availability != ResourceServiceAvailability::ready ||
                rejected;
            // availability 描述服务本身是否可用：只有服务不可用或快照读
            // 失败才降级。被立即拒绝的在线请求里服务仍然健康，不改它。
            if (!snapshot_read ||
                result.availability != ResourceServiceAvailability::ready) {
                result.availability = ResourceServiceAvailability::failed;
                if (result.status_message.empty()) {
                    result.status_message = resource_failure_message();
                }
            }

            bool stopped = false;
            {
                std::lock_guard lock(control.mutex);
                stopped = control.resource_stopped;
                ResourceTaskSnapshot task = control.resource_snapshot_value.task;
                const bool download_in_flight =
                    snapshot_read && result.download.running;
                if (download_in_flight) {
                    // 下载请求已被资源服务接受并转入后台：任务保持运行中，
                    // 完成与失败由观察唤醒后的刷新路径收尾。
                    task.running = true;
                    control.resource_download_running = true;
                    control.resource_guidance_status.clear();
                    control.resource_guidance_status_error = false;
                } else {
                    task.running = false;
                    task.completed_count += 1;
                    if (failed) {
                        task.failed_count += 1;
                    }
                }
                task.last_action = action_name(request.kind);
                if (stopped) {
                    if (failed) {
                        task.last_error = service_failure.empty()
                            ? result.status_message
                            : service_failure;
                    } else {
                        task.last_error.clear();
                    }
                    control.resource_snapshot_value.task = std::move(task);
                    control.resource_task_running = false;
                    control.resource_download_running = false;
                    control.resource_update_pending = false;
                    publish_locked(control);
                } else {
                    const ResourceSnapshot previous =
                        control.resource_snapshot_value;
                    if (failed) {
                        result.packs = previous.packs;
                        result.selected_locale = previous.selected_locale;
                        // 服务侧给出的失败原因优先：立即被拒的在线请求
                        // 不改 status_message，只有它能说明真实原因。
                        task.last_error = service_failure.empty()
                            ? result.status_message
                            : service_failure;
                        if (online_request) {
                            // 失败原因同时出现在缺库引导里，玩家可以就地
                            // 重试同一个入口。
                            control.resource_guidance_status = task.last_error;
                            control.resource_guidance_status_error = true;
                        }
                    } else {
                        task.last_error.clear();
                    }
                    result.task = std::move(task);
                    control.resource_snapshot_value = std::move(result);
                    control.resource_task_running = false;
                    control.resource_update_pending = true;
                    publish_locked(control);
                }
            }
            control.resource_changed.notify_all();
            if (stopped) {
                break;
            }
            post_resource_update(control);
        }
    }

    {
        std::lock_guard lock(control.mutex);
        control.resource_worker_active = false;
        control.resource_update_pending = false;
        control.resource_refresh_pending = false;
        control.resource_snapshot_value.task.running = false;
        control.resource_download_running = false;
        if (control.resource_task_running) {
            control.resource_task_running = false;
            control.pending_resource_request = {};
            publish_locked(control);
        }
    }
    control.resource_changed.notify_all();
}

}  // namespace

bool try_request_resource(
    SettingsControl& control,
    const ResourceRequest& request) noexcept {
    if (!valid_request(request)) {
        return false;
    }
    bool update = false;
    bool accepted = false;
    {
        std::lock_guard lock(control.mutex);
        if (!control.options.resource_port.submit ||
            !control.options.resource_port.snapshot) {
            return false;
        }
        if (control.shutting_down ||
            control.resource_stopped ||
            !control.resource_worker_active) {
            control.resource_snapshot_value.task.stop_rejected_count += 1;
            control.resource_update_pending = true;
            publish_locked(control);
            update = true;
        } else if (control.resource_task_running ||
                   control.resource_download_running) {
            control.resource_snapshot_value.task.duplicate_rejected_count += 1;
            control.resource_update_pending = true;
            publish_locked(control);
            update = true;
        } else {
            control.resource_task_running = true;
            control.pending_resource_request = request;
            control.resource_snapshot_value.task.running = true;
            control.resource_snapshot_value.task.accepted_count += 1;
            control.resource_snapshot_value.task.last_action =
                action_name(request.kind);
            control.resource_snapshot_value.task.last_error.clear();
            control.resource_update_pending = true;
            publish_locked(control);
            accepted = true;
            update = true;
        }
    }
    if (accepted) {
        control.resource_changed.notify_one();
    }
    if (update) {
        post_resource_update(control);
    }
    return accepted;
}

void stop_resource_worker(SettingsControl& control) noexcept {
    ResourceObserverLease released_observer;
    {
        std::lock_guard lock(control.mutex);
        released_observer = std::move(control.resource_observer_lease);
        control.resource_stopped = true;
    }
    control.resource_changed.notify_all();
    released_observer = {};
}

DWORD WINAPI resource_worker_entry(void* parameter) noexcept {
    std::unique_ptr<ResourceWorkerContext> context(
        static_cast<ResourceWorkerContext*>(parameter));
    if (context != nullptr) {
        resource_worker(*context);
    }
    return 0;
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

namespace {

std::string version_tag_of(const std::string& version) {
    if (version.empty()) {
        return {};
    }
    return version.front() == 'v' || version.front() == 'V'
        ? version
        : "v" + version;
}

bool parse_semver_triple(
    std::string_view version,
    std::uint64_t& major,
    std::uint64_t& minor,
    std::uint64_t& patch) {
    if (!version.empty() && (version.front() == 'v' || version.front() == 'V')) {
        version.remove_prefix(1);
    }
    std::uint64_t parts[3]{};
    std::size_t part = 0;
    std::size_t index = 0;
    while (index < version.size() && part < 3) {
        if (version[index] < '0' || version[index] > '9') {
            return false;
        }
        const std::size_t start = index;
        std::uint64_t value = 0;
        while (index < version.size() && version[index] >= '0' &&
               version[index] <= '9') {
            const unsigned digit = static_cast<unsigned>(version[index] - '0');
            if (value > (UINT64_MAX - digit) / 10) {
                return false;
            }
            value = value * 10 + digit;
            ++index;
        }
        if (index - start > 1 && version[start] == '0') {
            return false;
        }
        parts[part++] = value;
        if (part == 3) {
            break;
        }
        if (index >= version.size() || version[index] != '.') {
            return false;
        }
        ++index;
    }
    if (part != 3 || index != version.size()) {
        return false;
    }
    major = parts[0];
    minor = parts[1];
    patch = parts[2];
    return true;
}

bool plugin_tag_is_newer(
    const std::string& current,
    const std::string& latest) {
    std::uint64_t current_parts[3]{};
    std::uint64_t latest_parts[3]{};
    if (!parse_semver_triple(current, current_parts[0], current_parts[1],
                             current_parts[2]) ||
        !parse_semver_triple(latest, latest_parts[0], latest_parts[1],
                             latest_parts[2])) {
        return false;
    }
    for (std::size_t index = 0; index < 3; ++index) {
        if (latest_parts[index] != current_parts[index]) {
            return latest_parts[index] > current_parts[index];
        }
    }
    return false;
}

bool plugin_tag_is_valid(const std::string& latest) {
    std::uint64_t latest_parts[3]{};
    return parse_semver_triple(
        latest, latest_parts[0], latest_parts[1], latest_parts[2]);
}

struct PluginUpdateWorkerContext {
    // 声明顺序保证回调捕获先于模块引用销毁，pin 覆盖整个后台调用和收尾。
    hud::detail::PortModulePin module_pin;
    std::function<SettingsOptions::PluginUpdateResponse(
        const std::atomic<bool>& stop_requested)> fetch;
    std::shared_ptr<SettingsControl> control;
};

}  // namespace

DWORD WINAPI plugin_update_worker_entry(void* parameter) noexcept {
    HMODULE module_to_release = nullptr;
    {
        std::unique_ptr<PluginUpdateWorkerContext> context(
            static_cast<PluginUpdateWorkerContext*>(parameter));
        if (context != nullptr && context->control != nullptr) {
            SettingsControl& control = *context->control;
            bool notify = false;
            try {
                SettingsOptions::PluginUpdateResponse response;
                try {
                    response = context->fetch(control.plugin_update_stop_requested);
                } catch (...) {
                    response = {};
                }
                const std::string current_version = control.options.plugin_version;
                SettingsDiagnostics::PluginUpdateSnapshot next;
                {
                    std::lock_guard lock(control.mutex);
                    next = control.diagnostics.plugin_update;
                }
                if (!response.transport_ok) {
                    next.state = SettingsDiagnostics::PluginUpdateState::offline;
                } else if (!response.latest_tag.empty() &&
                           response.latest_tag.size() <= 64 &&
                           plugin_tag_is_newer(
                               version_tag_of(current_version),
                               response.latest_tag)) {
                    next.state =
                        SettingsDiagnostics::PluginUpdateState::update_available;
                    next.latest_tag = response.latest_tag;
                    next.download_url = is_web_url(response.releases_url)
                        ? response.releases_url
                        : std::wstring{};
                } else if (plugin_tag_is_valid(response.latest_tag)) {
                    next.state = SettingsDiagnostics::PluginUpdateState::up_to_date;
                } else {
                    next.state =
                        SettingsDiagnostics::PluginUpdateState::invalid_response;
                }
                {
                    std::lock_guard lock(control.mutex);
                    control.plugin_update_running = false;
                    if (control.resource_stopped || control.shutting_down ||
                        control.plugin_update_stop_requested.load(
                            std::memory_order_acquire)) {
                        control.plugin_update_pending = false;
                    } else {
                        next.request_count += 1;
                        control.diagnostics.plugin_update = next;
                        control.plugin_update_pending = true;
                        notify = true;
                    }
                }
            } catch (...) {
                std::lock_guard lock(control.mutex);
                control.plugin_update_running = false;
                if (control.resource_stopped || control.shutting_down ||
                    control.plugin_update_stop_requested.load(
                        std::memory_order_acquire)) {
                    control.plugin_update_pending = false;
                } else {
                    control.diagnostics.plugin_update.state =
                        SettingsDiagnostics::PluginUpdateState::offline;
                    control.diagnostics.plugin_update.latest_tag.clear();
                    control.diagnostics.plugin_update.download_url.clear();
                    control.plugin_update_pending = true;
                    notify = true;
                }
            }
            if (notify) {
                post_plugin_update(control);
            }
        }
        if (context != nullptr) {
            module_to_release = context->module_pin.handle;
            context->module_pin.handle = nullptr;
        }
    }
    if (module_to_release != nullptr) {
        // 这是 GetModuleHandleExW 取得的拥有引用；全部回调、捕获和共享控制
        // 已在本作用域外销毁，当前线程只通过不返回的 API 释放最后模块引用。
        FreeLibraryAndExitThread(module_to_release, 0);
    }
    return 0;
}

void post_plugin_update(SettingsControl& control) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window != nullptr) {
        (void)PostMessageW(window, kMessagePluginUpdate, 0, 0);
    }
}

void stop_plugin_update_worker(SettingsControl& control) noexcept {
    {
        std::lock_guard lock(control.mutex);
        control.plugin_update_stop_requested.store(true, std::memory_order_release);
        control.plugin_update_pending = false;
    }
}

bool wait_plugin_update_worker(
    SettingsControl& control,
    std::uint32_t timeout_ms) noexcept {
    HANDLE thread = nullptr;
    {
        std::lock_guard lock(control.mutex);
        thread = control.plugin_update_thread;
    }
    if (thread == nullptr) {
        return true;
    }
    if (WaitForSingleObject(thread, timeout_ms) != WAIT_OBJECT_0) {
        return false;
    }
    {
        std::lock_guard lock(control.mutex);
        if (control.plugin_update_thread == thread) {
            control.plugin_update_thread = nullptr;
            CloseHandle(thread);
        }
    }
    return true;
}

bool try_check_plugin_update(SettingsControl& control) noexcept {
    std::lock_guard lifecycle_lock(control.lifecycle_mutex);
    for (;;) {
        HANDLE finishing_thread = nullptr;
        bool duplicate = false;
        {
            std::lock_guard lock(control.mutex);
            if (control.shutting_down || control.resource_stopped) {
                return false;
            }
            if (!control.options.fetch_plugin_release ||
                control.options.plugin_version.empty()) {
                return false;
            }
            if (control.plugin_update_thread != nullptr) {
                if (WaitForSingleObject(control.plugin_update_thread, 0) ==
                    WAIT_OBJECT_0) {
                    CloseHandle(control.plugin_update_thread);
                    control.plugin_update_thread = nullptr;
                } else if (!control.plugin_update_running) {
                    finishing_thread = control.plugin_update_thread;
                }
            }
            if (finishing_thread == nullptr && control.plugin_update_running) {
                control.diagnostics.plugin_update.duplicate_rejected_count += 1;
                control.plugin_update_pending = true;
                duplicate = true;
            }
        }
        if (duplicate) {
            post_plugin_update(control);
            return false;
        }
        if (finishing_thread == nullptr) {
            break;
        }
        (void)WaitForSingleObject(finishing_thread, INFINITE);
    }

    hud::detail::PortModulePin module_pin;
    if (control.options.hold_module_reference) {
        HMODULE module = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&plugin_update_worker_entry),
                &module) == FALSE ||
            module == nullptr) {
            return false;
        }
        module_pin = hud::detail::PortModulePin(module);
    }

    std::unique_ptr<PluginUpdateWorkerContext> context;
    try {
        context = std::make_unique<PluginUpdateWorkerContext>();
        context->control = control.shared_from_this();
        context->fetch = control.options.fetch_plugin_release;
        context->module_pin = std::move(module_pin);
    } catch (...) {
        bool notify = false;
        {
            std::lock_guard lock(control.mutex);
            if (!control.shutting_down && !control.resource_stopped) {
                control.diagnostics.plugin_update.state =
                    SettingsDiagnostics::PluginUpdateState::offline;
                control.plugin_update_pending = true;
                notify = true;
            }
        }
        if (notify) {
            post_plugin_update(control);
        }
        return false;
    }

    bool notify = false;
    PluginUpdateWorkerContext* raw_context = nullptr;
    HANDLE thread = nullptr;
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down || control.resource_stopped ||
            control.plugin_update_running ||
            control.plugin_update_thread != nullptr) {
            return false;
        }
        control.plugin_update_running = true;
        control.plugin_update_stop_requested.store(false, std::memory_order_release);
        control.diagnostics.plugin_update.state =
            SettingsDiagnostics::PluginUpdateState::checking;
        control.plugin_update_pending = true;
        // 在 mutex 内启动 worker：只有 stop/ shutting_down 能中止提交，
        // 使 stop_requested 与 request_stop 之间不会产生丢失的停止信号。
        raw_context = context.release();
        thread = CreateThread(
            nullptr, 0, &plugin_update_worker_entry, raw_context, 0, nullptr);
        if (thread != nullptr) {
            control.plugin_update_thread = thread;
        } else {
            context.reset(raw_context);
            control.plugin_update_running = false;
            control.diagnostics.plugin_update.state =
                SettingsDiagnostics::PluginUpdateState::offline;
            control.plugin_update_pending = true;
            notify = true;
        }
    }
    if (thread == nullptr) {
        if (notify) {
            post_plugin_update(control);
        }
        return false;
    }
    return true;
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
    if (page == SettingsPage::hotkeys) {
        const HWND window = control.window.load(std::memory_order_acquire);
        if (window == nullptr) {
            return false;
        }
        {
            std::lock_guard lock(control.mutex);
            if (control.shutting_down) {
                return false;
            }
        }
        if (PostMessageW(window, kMessageHotkeyReset, 0, 0) == FALSE) {
            return false;
        }
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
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
            state.ui_language = redetect_ui_language(control);
            state.ui_language_manual = false;
        } else if (page == SettingsPage::captions) {
            // 字幕页只重置本页显示字段：全局与四路语言属于语言页，不在此清空。
            state.lyrics_mode = defaults.lyrics_mode;
            state.lyrics_mode_explicit = defaults.lyrics_mode_explicit;
            state.bottom_caption_mode = defaults.bottom_caption_mode;
            state.bilingual_order = defaults.bilingual_order;
            state.missing_translation_policy = defaults.missing_translation_policy;
            state.police_caption_mode = defaults.police_caption_mode;
            control.preview_channel = PreviewChannel::lyrics;
        } else if (page == SettingsPage::languages) {
            // 语言页只重置语言相关字段：全局字幕语言与四路通道覆盖。
            state.subtitle_language_manual = defaults.subtitle_language_manual;
            state.subtitle_language = defaults.subtitle_language;
            state.channel_languages = defaults.channel_languages;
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
        const HWND window = control.window.load(std::memory_order_acquire);
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        control.preview_channel = PreviewChannel::lyrics;
        control.diagnostics.reset_count += 1;
        SettingsState defaults = default_settings();
        defaults.ui_language = redetect_ui_language(control);
        defaults.ui_language_manual = false;
        defaults.subtitle_language_manual = false;
        defaults.subtitle_language.clear();
        defaults.channel_languages = {};
        if (window != nullptr) {
            defaults.hotkeys = control.state_snapshot.hotkeys;
        }
        apply_state_locked(control, defaults, true);
        if (window == nullptr) {
            succeeded = true;
        } else if (PostMessageW(window, kMessageHotkeyReset, 0, 0) != FALSE) {
            succeeded = true;
        } else {
            control.diagnostics.last_error = "hotkey reset dispatch failed";
            publish_locked(control);
        }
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

const wchar_t* unavailable_message() noexcept {
    return L"资源服务尚未接入，请在资源管理后续接线完成后使用。";
}

bool is_web_url(std::wstring_view url) noexcept {
    constexpr std::wstring_view kHttpPrefix = L"http://";
    constexpr std::wstring_view kHttpsPrefix = L"https://";
    if (url.size() <= kHttpsPrefix.size()) {
        return false;
    }
    const bool http = url.substr(0, kHttpPrefix.size()) == kHttpPrefix;
    const bool https = url.substr(0, kHttpsPrefix.size()) == kHttpsPrefix;
    if (!http && !https) {
        return false;
    }
    // 只允许 http/https，避免把 file:// 或可执行路径交给系统打开。
    for (const wchar_t character : url) {
        if (character < 0x20 || character == 0x7F) {
            return false;
        }
    }
    return true;
}

bool open_system_url(const std::wstring& url) noexcept {
    if (!is_web_url(url)) {
        return false;
    }
    const HINSTANCE result = ShellExecuteW(
        nullptr,
        L"open",
        url.c_str(),
        nullptr,
        nullptr,
        SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

}  // namespace detail

using namespace leonidaradio::hud;

detail::SettingsControl::~SettingsControl() {
    resource_observer_lease = {};
    if (plugin_update_thread != nullptr) {
        CloseHandle(plugin_update_thread);
        plugin_update_thread = nullptr;
    }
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
    // UI 或资源线程仍持有控制块时，由最后退出的线程释放。
    control_.reset();
}

bool SettingsController::start(
    const SettingsOptions& options,
    std::unique_ptr<SettingsController>& out) noexcept {
    out.reset();
    if (options.config_path.empty() || options.font_path.empty()) {
        return false;
    }
    std::shared_ptr<detail::SettingsControl> control;
    try {
        control = std::make_shared<detail::SettingsControl>();
        control->options = options;
        // 系统 URL 打开边界缺省时安装 ShellExecuteW 实现；测试可注入替身。
        if (!control->options.open_url) {
            control->options.open_url = &detail::open_system_url;
        }
        control->detected_ui_language = control->options.preferred_ui_languages
            ? detail::detect_ui_language(control->options.preferred_ui_languages())
            : detail::detect_system_ui_language();
        control->diagnostics.load_status =
            load_settings_file(options.config_path, control->state_snapshot);
        control->state_snapshot = sanitize(control->state_snapshot);
        if (control->diagnostics.load_status != LoadStatus::loaded) {
            control->state_snapshot.ui_language = control->detected_ui_language;
            control->state_snapshot.ui_language_manual = false;
        } else if (!control->state_snapshot.ui_language_manual) {
            control->state_snapshot.ui_language = control->detected_ui_language;
        }
        if (control->diagnostics.load_status == LoadStatus::defaults &&
            (control->state_snapshot.ui_language != UiLanguage::simplify_chinese ||
             control->state_snapshot.ui_language_manual)) {
            SettingsState persisted = control->state_snapshot;
            (void)save_settings_file(options.config_path, persisted);
        }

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
        if (options.resource_port.submit && options.resource_port.snapshot) {
            if (options.resource_port.observe) {
                const std::weak_ptr<detail::SettingsControl> weak_control =
                    control;
                try {
                    control->resource_observer_lease =
                        control->options.resource_port.observe(
                        [weak_control]() noexcept {
                            const std::shared_ptr<detail::SettingsControl>
                                active = weak_control.lock();
                            if (active == nullptr) {
                                return;
                            }
                            bool notify = false;
                            {
                                std::lock_guard lock(active->mutex);
                                if (!active->resource_stopped &&
                                    !active->shutting_down) {
                                    active->resource_refresh_pending = true;
                                    active->resource_wake_generation += 1;
                                    notify = true;
                                }
                            }
                            if (notify) {
                                active->resource_changed.notify_all();
                            }
                        });
                } catch (...) {
                    // 注入端口可以拒绝观察者；显式资源请求仍按既有路径工作。
                }
            }
            std::uint64_t wake_baseline = 0;
            {
                std::lock_guard lock(control->mutex);
                wake_baseline = control->resource_wake_generation;
                control->resource_refresh_pending = false;
            }
            try {
                control->resource_snapshot_value =
                    control->options.resource_port.snapshot();
            } catch (...) {
                control->resource_snapshot_value = {};
                control->resource_snapshot_value.availability =
                    ResourceServiceAvailability::failed;
                control->resource_snapshot_value.status_message =
                    L"资源快照读取失败。";
            }
            control->resource_snapshot_value.task.running = false;
            {
                std::lock_guard lock(control->mutex);
                if (control->resource_wake_generation != wake_baseline) {
                    control->resource_refresh_pending = true;
                }
            }
            auto worker_context =
                std::make_unique<detail::ResourceWorkerContext>();
            worker_context->control = control;
            worker_context->resource_port =
                control->options.resource_port;
            control->resource_worker_active = true;
            HANDLE worker_thread = CreateThread(
                nullptr,
                0,
                &detail::resource_worker_entry,
                worker_context.get(),
                0,
                nullptr);
            if (worker_thread == nullptr) {
                control->resource_worker_active = false;
                detail::stop_resource_worker(*control);
                return false;
            }
            worker_context.release();
            CloseHandle(worker_thread);
        } else {
            control->resource_snapshot_value.status_message =
                detail::unavailable_message();
        }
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
        if (control->diagnostics.load_status != LoadStatus::loaded) {
            {
                std::lock_guard lock(control->mutex);
                detail::refresh_preview(*control);
                control->diagnostics.status_text =
                    control->state_snapshot.ui_language == UiLanguage::english
                        ? L"Changes applied live"
                        : L"更改已实时生效";
                detail::publish_locked(*control);
            }
        }

        control->ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (control->ready_event == nullptr) {
            (void)detail::shutdown_ui_thread(*control, 5000);
            detail::stop_resource_worker(*control);
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        auto* thread_start = new (std::nothrow) detail::SettingsUiThreadStart;
        if (thread_start == nullptr) {
            (void)detail::shutdown_ui_thread(*control, 5000);
            detail::stop_resource_worker(*control);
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
                (void)detail::shutdown_ui_thread(*control, 5000);
                detail::stop_resource_worker(*control);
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
            (void)detail::shutdown_ui_thread(*control, 5000);
            detail::stop_resource_worker(*control);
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
            detail::stop_resource_worker(*control);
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
            detail::stop_resource_worker(*control);
            std::lock_guard lock(control->mutex);
            detail::stop_owned_overlay(control->hud);
            return false;
        }
        return true;
    } catch (...) {
        if (control != nullptr) {
            detail::stop_resource_worker(*control);
        }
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

UiLanguage SettingsController::detected_ui_language() const noexcept {
    return control_ == nullptr ? UiLanguage::simplify_chinese
                               : control_->detected_ui_language;
}

bool SettingsController::request_resource(
    const ResourceRequest& request) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_request_resource(*control_, request);
}

ResourceSnapshot SettingsController::resource_snapshot() const noexcept {
    if (control_ == nullptr) {
        return {};
    }
    std::lock_guard lock(control_->mutex);
    return control_->diagnostics.resources;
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

RuntimeDiagnosticsSnapshot SettingsController::runtime_diagnostics() const noexcept {
    if (control_ == nullptr) {
        return empty_runtime_diagnostics();
    }
    std::lock_guard lock(control_->mutex);
    return control_->diagnostics.runtime_diagnostics;
}

void SettingsController::publish_runtime_diagnostics(
    RuntimeDiagnosticsSnapshot snapshot) noexcept {
    if (control_ == nullptr) {
        return;
    }
    try {
        bool redraw = false;
        {
            std::lock_guard lock(control_->mutex);
            control_->diagnostics.runtime_diagnostics = std::move(snapshot);
            redraw = control_->open &&
                control_->page == SettingsPage::diagnostics;
        }
        if (redraw) {
            const HWND window =
                control_->window.load(std::memory_order_acquire);
            if (window != nullptr) {
                InvalidateRect(window, nullptr, FALSE);
            }
        }
    } catch (...) {
    }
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
        [language](SettingsState& state) {
            state.ui_language = language;
            state.ui_language_manual = true;
        },
        SettingsPage::appearance,
        std::nullopt,
        true);
}

namespace {

// 新选择只允许当前 ready 资源快照里已装可选的语言：
// 失联占位（selectable=false）与未安装语言一律拒绝。
bool locale_selectable(
    const ResourceSnapshot& snapshot,
    const std::string& locale) noexcept {
    if (snapshot.availability != ResourceServiceAvailability::ready) {
        return false;
    }
    for (const auto& pack : snapshot.packs) {
        if (pack.selectable && pack.locale == locale) {
            return true;
        }
    }
    return false;
}

// 读取控制器当前持有的资源快照：写入与读取都在同一把锁下。
bool current_locale_selectable(
    const detail::SettingsControl& control,
    const std::string& locale) {
    std::lock_guard lock(control.mutex);
    return locale_selectable(control.resource_snapshot_value, locale);
}

}  // namespace

bool SettingsController::set_global_subtitle_language(
    const std::string& locale) noexcept {
    if (control_ == nullptr || locale.empty() || locale.size() > 64) {
        return false;
    }
    for (const char character : locale) {
        const bool allowed =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_';
        if (!allowed) {
            return false;
        }
    }
    if (!current_locale_selectable(*control_, locale)) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [locale](SettingsState& state) {
            state.subtitle_language_manual = true;
            state.subtitle_language = locale;
        },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::set_global_subtitle_language_auto() noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [](SettingsState& state) {
            state.subtitle_language_manual = false;
            state.subtitle_language.clear();
        },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::set_channel_language(
    CaptionChannel channel,
    const std::string& locale) noexcept {
    if (control_ == nullptr ||
        channel < CaptionChannel::radio ||
        channel > CaptionChannel::police ||
        locale.empty() || locale.size() > 64) {
        return false;
    }
    for (const char character : locale) {
        const bool allowed =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_';
        if (!allowed) {
            return false;
        }
    }
    if (!current_locale_selectable(*control_, locale)) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [channel, locale](SettingsState& state) {
            state.channel_languages[static_cast<std::size_t>(channel)] = locale;
        },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::clear_channel_language(CaptionChannel channel) noexcept {
    if (control_ == nullptr ||
        channel < CaptionChannel::radio ||
        channel > CaptionChannel::police) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [channel](SettingsState& state) {
            state.channel_languages[static_cast<std::size_t>(channel)].clear();
        },
        SettingsPage::captions,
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
        [mode](SettingsState& state) {
            state.lyrics_mode = mode;
            state.lyrics_mode_explicit = true;
        },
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

bool SettingsController::set_missing_translation_policy(
    MissingTranslationPolicy policy) noexcept {
    if (control_ == nullptr ||
        policy < MissingTranslationPolicy::fallback_original ||
        policy > MissingTranslationPolicy::hide) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [policy](SettingsState& state) { state.missing_translation_policy = policy; },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::set_police_caption_mode(CaptionMode mode) noexcept {
    if (control_ == nullptr ||
        mode < CaptionMode::bilingual ||
        mode > CaptionMode::translation) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [mode](SettingsState& state) { state.police_caption_mode = mode; },
        SettingsPage::captions,
        std::nullopt,
        true);
}

bool SettingsController::set_startup_update_check(bool enabled) noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_apply_mutation(
        *control_,
        [enabled](SettingsState& state) { state.startup_update_check = enabled; },
        SettingsPage::resources,
        std::nullopt,
        true);
}

bool SettingsController::set_hotkey(
    HotkeyAction action,
    const HotkeyBinding& binding) noexcept {
    if (control_ == nullptr || !detail::is_hotkey_action(action)) {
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
        detail::kMessageHotkeySet,
        MAKEWPARAM(static_cast<WORD>(action), 0),
        MAKELPARAM(binding.modifiers, binding.virtual_key)) != FALSE;
}

bool SettingsController::clear_hotkey(HotkeyAction action) noexcept {
    return set_hotkey(action, HotkeyBinding{});
}

bool SettingsController::reset_hotkeys() noexcept {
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
    return PostMessageW(window, detail::kMessageHotkeyReset, 0, 0) != FALSE;
}

bool SettingsController::begin_hotkey_capture(HotkeyAction action) noexcept {
    if (control_ == nullptr || !detail::is_hotkey_action(action)) {
        return false;
    }
    HWND window = nullptr;
    {
        std::lock_guard lock(control_->mutex);
        if (control_->shutting_down || !control_->options.register_hotkey) {
            return false;
        }
        window = control_->window.load(std::memory_order_acquire);
    }
    if (window == nullptr) {
        return false;
    }
    return PostMessageW(
        window,
        detail::kMessageHotkeyCapture,
        MAKEWPARAM(static_cast<WORD>(action), 0),
        0) != FALSE;
}

bool SettingsController::cancel_hotkey_capture() noexcept {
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
        detail::kMessageHotkeyCapture,
        MAKEWPARAM(0, 1),
        0) != FALSE;
}

bool SettingsController::check_plugin_update() noexcept {
    if (control_ == nullptr) {
        return false;
    }
    return detail::try_check_plugin_update(*control_);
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
    ResourceObserverLease released_observer;
    {
        std::lock_guard lock(control_->mutex);
        released_observer = std::move(control_->resource_observer_lease);
        control_->shutting_down = true;
        control_->resource_stopped = true;
        detail::post_stop_message_locked(*control_);
    }
    control_->resource_changed.notify_all();
    detail::stop_plugin_update_worker(*control_);
    released_observer = {};
}

bool SettingsController::wait_until_exited(
    std::uint32_t timeout_ms) noexcept {
    if (control_ == nullptr) {
        return true;
    }
    std::lock_guard lifecycle_lock(control_->lifecycle_mutex);
    const ULONGLONG exit_started = GetTickCount64();
    if (!detail::wait_ui_thread(*control_, timeout_ms)) {
        return false;
    }
    ResourceObserverLease released_observer;
    std::unique_ptr<HudOverlay> owned_overlay;
    {
        std::lock_guard lock(control_->mutex);
        released_observer = std::move(control_->resource_observer_lease);
        control_->shutting_down = true;
        control_->resource_stopped = true;
        detail::post_stop_message_locked(*control_);
        if (!detail::has_external_hud(*control_)) {
            // 在锁内摘除所有权：诊断读取与自有 HUD 的停止/释放不会再指向同一对象。
            owned_overlay = std::move(control_->hud);
        }
    }
    control_->resource_changed.notify_all();
    detail::stop_plugin_update_worker(*control_);
    released_observer = {};
    const bool overlay_exited = detail::stop_owned_overlay(owned_overlay);
    const ULONGLONG elapsed = GetTickCount64() - exit_started;
    const std::uint32_t remaining_ms =
        elapsed >= timeout_ms
            ? 0
            : timeout_ms - static_cast<std::uint32_t>(elapsed);
    const bool plugin_exited =
        detail::wait_plugin_update_worker(*control_, remaining_ms);
    return overlay_exited && plugin_exited;
}

}  // namespace leonidaradio::settings
