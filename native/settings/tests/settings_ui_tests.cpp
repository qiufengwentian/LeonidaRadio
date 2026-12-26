#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace leonidaradio::settings;

using namespace leonidaradio::hud;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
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

}  // namespace

int main() {
    std::fprintf(stderr, "RUN settings-ui\n");
    test_rejected_port_reports_saved_only();
    test_save_failure_with_rejected_port_reports_both();
    test_save_failure_with_applied_port_reports_session_only();
    test_preview_first_baseline_uses_first_line_font_size();
    test_owned_hud_start_failure_does_not_report_applied();
    if (failures != 0) {
        std::fprintf(stderr, "%d settings UI test checks failed\n", failures);
        return 1;
    }
    std::fprintf(stderr, "SETTINGS-UI PASS\n");
    return 0;
}
