#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/settings/detail/runtime_control.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace leonidaradio::settings;

using namespace leonidaradio::hud;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\r\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

constexpr double kFontAscent = 1.02;
constexpr double kChinesePreviewLineHeight = 1.6;
constexpr double kEnglishPreviewLineHeight = 1.7;
constexpr double kPreviewLineGap = 4.0;
constexpr double kPreviewMetaBaselineOffset = 16.0 + 13.95 + 10.0;
constexpr double kAppearancePreviewTop = 43.0 + 325.0;
constexpr double kCaptionsPreviewTop = 43.0 + 364.0;

double expected_first_baseline(double preview_top, double font_size) {
    return preview_top + kPreviewMetaBaselineOffset + font_size * kFontAscent;
}

double expected_second_baseline(
    double preview_top,
    double first_font_size,
    double first_line_height,
    double second_font_size) {
    return expected_first_baseline(preview_top, first_font_size) +
           first_font_size * first_line_height + kPreviewLineGap +
           second_font_size * kFontAscent - first_font_size * kFontAscent;
}

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path font_path() {
    return source_root() / "demos" / "hud" / "Maple.ttf";
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

std::filesystem::path unwritable_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path config = root / (name + L"-blocked");
    std::error_code ignored;
    std::filesystem::remove_all(config, ignored);
    std::filesystem::create_directories(root, ignored);
    std::filesystem::create_directory(config, ignored);
    return config;
}

std::string read_utf8(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void pump_messages(std::uint32_t milliseconds = 0) {
    const ULONGLONG start = GetTickCount64();
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (milliseconds == 0) {
            break;
        }
        Sleep(2);
    } while (GetTickCount64() - start < milliseconds);
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        pump_messages();
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(4);
    }
}

bool status_matches(
    const SettingsController& controller,
    const std::wstring& expected) {
    return controller.diagnostics().status_text == expected;
}

void open_settings_window(SettingsController& controller) {
    CHECK(controller.set_open(true));
    CHECK(wait_until(2500, [&]() {
        return controller.diagnostics().open &&
               !controller.diagnostics().status_text.empty();
    }));
}

void test_rejected_port_reports_saved_only() {
    const std::filesystem::path config = test_config(L"ui-rejected-port");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    bool accept = false;
    options.hud_port.apply =
        [&accept](const SettingsState&, leonidaradio::hud::HudScene&) { return accept; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -25 &&
               state.last_save_status == "saved" &&
               state.hud_apply_status == HudApplyStatus::rejected &&
               status_matches(*controller, L"设置已保存，但 HUD 端口拒绝或异常，更改未应用到画面。");
    }));
    const auto rejected = controller->diagnostics();
    CHECK(read_utf8(config).find("-25") != std::string::npos);
    accept = true;
    CHECK(controller->set_han_spacing(-25));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().hud_apply_status == HudApplyStatus::applied &&
               status_matches(*controller, L"更改已实时生效");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_save_failure_with_rejected_port_reports_both() {
    const std::filesystem::path config = unwritable_config(L"ui-port");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return false; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-30));
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -30 &&
               state.last_save_status == "failed" &&
               state.hud_apply_status == HudApplyStatus::rejected &&
               state.status_text != L"更改已实时生效";
    }));
    CHECK(status_matches(*controller, L"无法保存设置，且更改未应用到画面，请重试。"));
    CHECK(std::filesystem::is_directory(config));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_save_failure_with_applied_port_reports_session_only() {
    const std::filesystem::path config = unwritable_config(L"ui-session");
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    open_settings_window(*controller);
    CHECK(controller->set_han_spacing(-35));
    CHECK(wait_until(1500, [&]() {
        const auto state = controller->diagnostics();
        return state.state.han_spacing_percent == -35 &&
               state.last_save_status == "failed" &&
               state.hud_apply_status == HudApplyStatus::applied &&
               state.status_text == L"无法保存设置，更改仅在本次运行中生效。";
    }));
    CHECK(std::filesystem::is_directory(config));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_preview_first_baseline_uses_first_line_font_size() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-preview-baseline");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(wait_until(1200, [&]() {
        return controller->diagnostics().preview_first_baseline > 0.0;
    }));
    auto state = controller->diagnostics();
    CHECK(state.preview_rect.top == kAppearancePreviewTop);
    const double expected_chinese =
        expected_first_baseline(kAppearancePreviewTop, state.preview_chinese_font_size);
    CHECK(std::abs(state.preview_first_baseline - expected_chinese) < 0.05);
    const double expected_second_chinese =
        expected_second_baseline(
            kAppearancePreviewTop,
            state.preview_chinese_font_size,
            kChinesePreviewLineHeight,
            state.preview_english_font_size);
    CHECK(std::abs(state.preview_second_baseline - expected_second_chinese) < 0.05);
    const double expected_second_english =
        expected_second_baseline(
            kAppearancePreviewTop,
            state.preview_english_font_size,
            kEnglishPreviewLineHeight,
            state.preview_chinese_font_size);

    CHECK(controller->set_bilingual_order(BilingualOrder::original_first));
    CHECK(wait_until(1600, [&]() {
        const auto current = controller->diagnostics();
        return current.state.bilingual_order == BilingualOrder::original_first &&
               current.preview_first_baseline > 0.0 &&
               current.preview_second_baseline > 0.0 &&
               std::abs(current.preview_first_baseline -
                        expected_first_baseline(kAppearancePreviewTop, current.preview_english_font_size)) < 0.05 &&
               std::abs(current.preview_second_baseline - expected_second_english) < 0.05;
    }));
    CHECK(controller->select_page(SettingsPage::captions));
    CHECK(wait_until(2000, [&]() {
        const auto current = controller->diagnostics();
        return current.page == SettingsPage::captions &&
               current.preview_rect.top == kCaptionsPreviewTop &&
               current.preview_meta_rect.top == kCaptionsPreviewTop + 16.0 &&
               current.preview_first_baseline > 0.0 &&
               std::abs(current.preview_first_baseline -
                        expected_first_baseline(kCaptionsPreviewTop, current.preview_english_font_size)) < 0.05 &&
               current.preview_second_baseline > 0.0;
    }));
    const auto captions_state = controller->diagnostics();
    CHECK(captions_state.preview_first_text ==
          L"The coast road is clear. Meet me by the old diner.");
    CHECK(std::abs(captions_state.preview_second_baseline -
                   expected_second_baseline(
                       kCaptionsPreviewTop,
                       captions_state.preview_english_font_size,
                       kEnglishPreviewLineHeight,
                       captions_state.preview_chinese_font_size)) < 0.05);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_owned_hud_start_failure_does_not_report_applied() {
    SettingsOptions options;
    options.config_path = test_config(L"ui-hud-start-failure");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.adapter_name = L"LeonidaRadioNoSuchAdapter";
    options.allow_warp_fallback = false;
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const auto initial = controller->diagnostics();
    CHECK(controller->set_open(true));
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().open &&
               !status_matches(*controller, L"更改已实时生效");
    }));
    CHECK(controller->diagnostics().last_save_status.empty());
    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().state.ui_language == UiLanguage::english &&
               status_matches(*controller, L"No HUD is available to apply the changes.");
    }));
    CHECK(controller->set_ui_language(UiLanguage::simplify_chinese));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().state.ui_language == UiLanguage::simplify_chinese &&
               status_matches(*controller, L"无可用的 HUD，更改未应用到画面。");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

RECT rect_at(const SettingsDiagnostics& diag, int index) {
    return diag.resource_action_rects[static_cast<std::size_t>(index)];
}

void click(HWND window, const RECT& rect) {
    const LONG x = (rect.left + rect.right) / 2;
    const LONG y = (rect.top + rect.bottom) / 2;
    CHECK(PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)) != FALSE);
    CHECK(PostMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y)) != FALSE);
}

void test_resource_page_rects_and_list_requests() {
    std::mutex picker_mutex;
    std::vector<bool> picker_folders;
    HWND picker_window = nullptr;
    bool simulate_picker_focus_loss = true;
    std::vector<std::wstring> picked_paths = {
        L"C:\\custom\\packs",
        L"C:\\offline\\pack.zip",
        L""};
    leonidaradio::settings::detail::configure_ui_test_picker(
        [&](bool folder) -> std::wstring {
            std::wstring path;
            HWND window_to_deactivate = nullptr;
            {
                std::lock_guard lock(picker_mutex);
                picker_folders.push_back(folder);
                if (!picked_paths.empty()) {
                    path = picked_paths.front();
                    picked_paths.erase(picked_paths.begin());
                }
                if (folder && simulate_picker_focus_loss) {
                    simulate_picker_focus_loss = false;
                    window_to_deactivate = picker_window;
                }
            }
            if (window_to_deactivate != nullptr) {
                (void)SendMessageW(
                    window_to_deactivate, WM_ACTIVATE, WA_INACTIVE, 0);
                (void)SendMessageW(
                    window_to_deactivate, WM_KILLFOCUS, 0, 0);
            }
            return path;
        });
    struct PickerGuard {
        ~PickerGuard() {
            leonidaradio::settings::detail::configure_ui_test_picker({});
        }
    } picker_guard;
    SettingsOptions options;
    options.config_path = test_config(L"ui-resource-rects");
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };

    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    bool publish = false;
    std::vector<ResourceRequest> baseline_requests;
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        ResourceSnapshot snapshot;
        snapshot.availability = ResourceServiceAvailability::ready;
        snapshot.status_message = L"资源服务就绪";
        if (publish) {
            snapshot.packs.push_back({
                .locale = "zh-CN",
                .version = "1.3.0",
                .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
                .size_bytes = 1048576,
                .updated_at = L"2026-12-24 10:00",
                .coverage = L"96%",
                .external_readonly = false,
                .selected = true,
            });
            snapshot.packs.push_back({
                .locale = "zh-CN",
                .version = "1.4.2",
                .path = L"D:\\external\\zh-CN-v142",
                .size_bytes = 2097152,
                .updated_at = L"2026-12-28 12:00",
                .coverage = L"88%",
                .external_readonly = true,
                .selected = false,
            });
        }
        return snapshot;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = FindWindowW(L"LeonidaRadioNativeSettings", nullptr);
    CHECK(window != nullptr);
    {
        std::lock_guard lock(picker_mutex);
        picker_window = window;
    }
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));
    CHECK(wait_until(1500, [&]() {
        const auto diag = controller->diagnostics();
        const RECT action0 = rect_at(diag, 0);
        const RECT action1 = rect_at(diag, 1);
        const RECT action2 = rect_at(diag, 2);
        const RECT action3 = rect_at(diag, 3);
        return diag.page == SettingsPage::resources &&
               !IsRectEmpty(&diag.resource_list_rect) &&
               !IsRectEmpty(&action0) &&
               !IsRectEmpty(&action1) &&
               !IsRectEmpty(&action2) &&
               !IsRectEmpty(&action3);
    }));
    {
        const auto diag = controller->diagnostics();
        const LONG right = diag.resource_list_rect.right;
        CHECK(rect_at(diag, 0).right <= right);
        CHECK(rect_at(diag, 1).right <= right);
        CHECK(rect_at(diag, 2).right <= right);
        CHECK(rect_at(diag, 3).right <= right);
    }
    {
        std::lock_guard lock(service_mutex);
        publish = true;
    }
    CHECK(controller->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(2000, [&]() {
        const auto diag = controller->diagnostics();
        return !diag.resources.task.running &&
               diag.resources.packs.size() == 2 &&
               diag.resources.task.accepted_count == 1;
    }));
    const auto ready = controller->diagnostics();
    CHECK(ready.resources.packs[0].locale == "zh-CN");
    CHECK(ready.resources.packs[1].locale == "zh-CN");
    CHECK(ready.resources.packs[0].path != ready.resources.packs[1].path);
    CHECK(ready.resources.packs[1].external_readonly);
    CHECK(!IsRectEmpty(&ready.resource_list_rect));
    {
        std::lock_guard lock(service_mutex);
        baseline_requests = requests;
    }

    auto wait_for_request = [&](std::size_t count, ResourceRequestKind kind,
                                const std::wstring& path, const std::string& locale) {
        return wait_until(2000, [&]() {
            std::lock_guard lock(service_mutex);
            if (requests.size() != baseline_requests.size() + count) {
                return false;
            }
            const auto& request = requests.back();
            return request.kind == kind &&
                   request.request_path == path &&
                   request.locale == locale;
        });
    };

    click(window, rect_at(ready, 0));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 1 && picker_folders[0];
    }));
    CHECK(controller->diagnostics().open);
    CHECK(IsWindowVisible(window) != FALSE);
    CHECK(wait_for_request(1, ResourceRequestKind::select_directory,
                           L"C:\\custom\\packs", ""));
    click(window, rect_at(ready, 1));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 2 && !picker_folders[1];
    }));
    CHECK(wait_for_request(2, ResourceRequestKind::import_archive,
                           L"C:\\offline\\pack.zip", ""));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        publish = false;
    }
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    {
        std::lock_guard lock(service_mutex);
        publish = true;
    }
    CHECK(controller->diagnostics().resources.packs.size() == 2);
    const RECT second_row{
        ready.resource_list_rect.left,
        ready.resource_list_rect.top + 62,
        ready.resource_list_rect.right,
        ready.resource_list_rect.top + 120};
    click(window, second_row);
    pump_messages(20);
    click(window, rect_at(ready, 2));
    CHECK(wait_for_request(3, ResourceRequestKind::select_pack,
                           L"D:\\external\\zh-CN-v142", "zh-CN"));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    click(window, rect_at(ready, 3));
    CHECK(wait_for_request(4, ResourceRequestKind::unlink_external,
                           L"D:\\external\\zh-CN-v142", "zh-CN"));
    CHECK(wait_until(2000, [&]() {
        return !controller->diagnostics().resources.task.running;
    }));
    pump_messages(40);
    const ResourceTaskSnapshot before_cancel =
        controller->diagnostics().resources.task;
    click(window, rect_at(ready, 0));
    CHECK(wait_until(2000, [&]() {
        std::lock_guard lock(picker_mutex);
        return picker_folders.size() == 3 && picker_folders[2];
    }));
    pump_messages(60);
    const ResourceTaskSnapshot after_cancel =
        controller->diagnostics().resources.task;
    CHECK(after_cancel.accepted_count == before_cancel.accepted_count);
    CHECK(after_cancel.completed_count == before_cancel.completed_count);
    CHECK(after_cancel.duplicate_rejected_count ==
          before_cancel.duplicate_rejected_count);
    CHECK(after_cancel.stop_rejected_count == before_cancel.stop_rejected_count);
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == baseline_requests.size() + 4);
    }
    CHECK(!controller->request_resource(
        {ResourceRequestKind::select_directory, L"", ""}));
    CHECK(!controller->request_resource(
        {ResourceRequestKind::import_archive, L"", ""}));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == baseline_requests.size() + 4);
    }
    CHECK(controller->diagnostics().resources.task.accepted_count >= 4);
    CHECK(controller->diagnostics().resources.task.duplicate_rejected_count == 0);
    {
        std::lock_guard lock(picker_mutex);
        CHECK(picker_folders.size() == 3);
        CHECK(picker_folders[0]);
        CHECK(!picker_folders[1]);
        CHECK(picker_folders[2]);
    }
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
    (void)picker_guard;
}

}  // namespace

int main() {
    test_rejected_port_reports_saved_only();
    test_save_failure_with_rejected_port_reports_both();
    test_save_failure_with_applied_port_reports_session_only();
    test_preview_first_baseline_uses_first_line_font_size();
    test_owned_hud_start_failure_does_not_report_applied();
    test_resource_page_rects_and_list_requests();
    if (failures != 0) {
        return 1;
    }
    return 0;
}
