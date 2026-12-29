#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <array>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace leonidaradio::settings;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

struct FindTextContext {
    std::wstring_view needle;
    HWND found = nullptr;
};

BOOL CALLBACK find_child_text(HWND window, LPARAM context) {
    auto* state = reinterpret_cast<FindTextContext*>(context);
    wchar_t text[512]{};
    if (GetWindowTextW(window, text, 512) > 0 &&
        std::wstring_view(text).find(state->needle) != std::wstring_view::npos) {
        state->found = window;
        return FALSE;
    }
    return TRUE;
}

HWND find_window_text(HWND parent, std::wstring_view needle) noexcept {
    FindTextContext context{needle, nullptr};
    (void)EnumChildWindows(parent, &find_child_text, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

BOOL CALLBACK find_own_settings_window(HWND window, LPARAM context) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name, 128) == 0 ||
        std::wcscmp(class_name, L"LeonidaRadioNativeSettings") != 0) {
        return TRUE;
    }
    *reinterpret_cast<HWND*>(context) = window;
    return FALSE;
}

HWND own_settings_window() noexcept {
    HWND window = nullptr;
    (void)EnumWindows(&find_own_settings_window, reinterpret_cast<LPARAM>(&window));
    return window;
}

bool visible_settings_window(SettingsController& controller) noexcept {
    if (!controller.diagnostics().open) {
        (void)controller.set_open(true);
        return false;
    }
    const HWND window = own_settings_window();
    return window != nullptr && IsWindowVisible(window) != FALSE;
}

bool painted_ui_matches(
    const SettingsController& controller,
    const std::wstring& title,
    const std::wstring& language_label,
    const std::wstring& status) {
    const std::wstring painted = controller.diagnostics().visible_ui_text;
    return painted.find(title) != std::wstring::npos &&
        painted.find(language_label) != std::wstring::npos &&
        painted.find(status) != std::wstring::npos;
}

bool painted_ui_excludes(
    const SettingsController& controller,
    const std::wstring& other_title,
    const std::wstring& other_language_label,
    const std::wstring& other_status) {
    const std::wstring painted = controller.diagnostics().visible_ui_text;
    return painted.find(other_title) == std::wstring::npos &&
        painted.find(other_language_label) == std::wstring::npos &&
        painted.find(other_status) == std::wstring::npos;
}


std::filesystem::path output_dir() {
    const char* root = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    if (root != nullptr && *root != '\0') {
        const std::filesystem::path explicit_root(root);
        const std::wstring full = explicit_root.wstring();
        if (full.size() < 3 || full[1] != L':' ||
            (full[2] != L'\\' && full[2] != L'/')) {
            std::fprintf(stderr, "LEONIDARADIO_TEST_OUTPUT_DIR must be an absolute path\n");
            std::exit(2);
        }
        if (towupper(full[0]) == L'C') {
            std::fprintf(stderr, "LEONIDARADIO_TEST_OUTPUT_DIR must be outside C:\n");
            std::exit(2);
        }
        return explicit_root;
    }
    const char* source = std::getenv("LEONIDARADIO_SOURCE_DIR");
    if (source == nullptr || *source == '\0') {
        std::fprintf(stderr, "LEONIDARADIO_SOURCE_DIR is required for F:\\Porject\\LeonidaRadio\\.tmp\\i17d\\test-output\n");
        std::exit(2);
    }
    const std::filesystem::path source_root(source);
    std::filesystem::path project_root = std::filesystem::absolute(source_root).lexically_normal();
    while (!project_root.empty()) {
        std::error_code ignored;
        if (std::filesystem::exists(project_root / "CMakeLists.txt", ignored) &&
            std::filesystem::exists(project_root / "AGENTS.md", ignored) &&
            std::filesystem::exists(project_root / "demos" / "hud" / "Maple.ttf", ignored)) {
            break;
        }
        if (project_root.has_parent_path() &&
            project_root.parent_path() != project_root) {
            project_root = project_root.parent_path();
        } else {
            project_root.clear();
            break;
        }
    }
    if (project_root.empty()) {
        std::fprintf(stderr, "Cannot resolve project root from LEONIDARADIO_SOURCE_DIR\n");
        std::exit(2);
    }
    const std::filesystem::path fallback =
        project_root / ".tmp" / "i17d" / "test-output";
    const std::wstring full = fallback.wstring();
    if (full.size() < 3 || full[1] != L':' ||
        (full[2] != L'\\' && full[2] != L'/') ||
        towupper(full[0]) == L'C') {
        std::fprintf(stderr, "Fallback test output must be outside C:\n");
        std::exit(2);
    }
    return fallback;
}

std::filesystem::path font_path() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".") /
        "demos" / "hud" / "Maple.ttf";
}

std::filesystem::path config_path(const std::wstring& name) {
    std::filesystem::create_directories(output_dir());
    const std::filesystem::path path = output_dir() / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary);
    output << text;
}

SettingsOptions make_options(
    const std::filesystem::path& config,
    std::vector<std::wstring> preferred) {
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages =
        [preferred]() { return preferred; };
    return options;
}

SettingsOptions make_dynamic_options(
    const std::filesystem::path& config,
    std::shared_ptr<std::vector<std::wstring>> preferred) {
    SettingsOptions options;
    options.config_path = config;
    options.font_path = font_path();
    options.register_hotkey = false;
    options.preferred_ui_languages = [preferred]() { return *preferred; };
    return options;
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

void test_auto_detect_and_manual_priority() {
    const std::filesystem::path config = config_path(L"i18n-auto-manual");
    SettingsOptions options = make_options(
        config, {L"ja-JP", L"zh-Hant-TW", L"zh-Hans-CN", L"en-US"});
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->detected_ui_language() == UiLanguage::traditional_chinese);
    CHECK(controller->state().ui_language == UiLanguage::traditional_chinese);
    CHECK(controller->diagnostics().status_text == L"更改已实时生效");
    CHECK(controller->diagnostics().load_status == LoadStatus::defaults);
    CHECK(read_file(config).find("\"ui_language\": \"zh-TW\"") != std::string::npos);
    CHECK(read_file(config).find("\"ui_language_mode\": \"auto\"") != std::string::npos);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*controller) &&
            painted_ui_matches(*controller, L"疊加層設定", L"介面語言", L"變更已即時生效") &&
            painted_ui_excludes(*controller, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));

    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(1500, [&]() {
        return controller->diagnostics().status_text == L"Changes applied live" &&
            controller->state().ui_language == UiLanguage::english;
    }));
    CHECK(read_file(config).find("\"ui_language\": \"en\"") != std::string::npos);
    CHECK(read_file(config).find("\"ui_language_mode\": \"manual\"") != std::string::npos);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*controller) &&
            painted_ui_matches(*controller, L"Overlay settings", L"Interface language", L"Changes applied live") &&
            painted_ui_excludes(*controller, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(40);

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    CHECK(restarted->state().ui_language == UiLanguage::english);
    CHECK(restarted->detected_ui_language() == UiLanguage::traditional_chinese);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*restarted) &&
            painted_ui_matches(*restarted, L"Overlay settings", L"Interface language", L"Changes applied live") &&
            painted_ui_excludes(*restarted, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));
    CHECK(restarted->reset_all());
    CHECK(wait_until(1500, [&]() {
        return restarted->state().ui_language == UiLanguage::traditional_chinese;
    }));
    CHECK(read_file(config).find("\"ui_language\": \"zh-TW\"") != std::string::npos);
    CHECK(read_file(config).find("\"ui_language_mode\": \"auto\"") != std::string::npos);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*restarted) &&
            painted_ui_matches(*restarted, L"疊加層設定", L"介面語言", L"變更已即時生效") &&
            painted_ui_excludes(*restarted, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(40);
}

void test_unmatched_and_legacy_config() {
    const std::filesystem::path fallback = config_path(L"i18n-fallback");
    SettingsOptions fallback_options =
        make_options(fallback, {L"ko-KR", L"fr-FR", L"ja-JP"});
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(fallback_options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->detected_ui_language() == UiLanguage::english);
    CHECK(controller->state().ui_language == UiLanguage::english);
    CHECK(controller->diagnostics().status_text == L"Changes applied live");
    CHECK(controller->diagnostics().load_status == LoadStatus::defaults);
    CHECK(read_file(fallback).find("\"ui_language\": \"en\"") != std::string::npos);
    CHECK(read_file(fallback).find("\"ui_language_mode\": \"auto\"") != std::string::npos);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*controller) &&
            painted_ui_matches(*controller, L"Overlay settings", L"Interface language", L"Changes applied live") &&
            painted_ui_excludes(*controller, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(40);

    const std::filesystem::path legacy = config_path(L"i18n-legacy");
    write_file(legacy,
        "{\n  \"schema_version\": 1,\n  \"ui_language\": \"zh-Hant\",\n"
        "  \"han_spacing_percent\": -40,\n  \"lyrics_mode\": \"bilingual\",\n"
        "  \"bottom_caption_mode\": \"translation\",\n"
        "  \"bilingual_order\": \"translation_first\",\n"
        "  \"startup_update_check\": false\n}\n");
    SettingsOptions legacy_options =
        make_options(legacy, {L"zh-Hans-CN", L"en-US"});
    std::unique_ptr<SettingsController> legacy_controller;
    CHECK(SettingsController::start(legacy_options, legacy_controller));
    if (!legacy_controller) {
        return;
    }
    CHECK(legacy_controller->diagnostics().load_status == LoadStatus::loaded);
    CHECK(legacy_controller->state().ui_language == UiLanguage::traditional_chinese);
    CHECK(legacy_controller->detected_ui_language() == UiLanguage::simplify_chinese);
    legacy_controller->request_stop();
    CHECK(legacy_controller->wait_until_exited(3000));
    pump_messages(40);
}

void test_reset_redetects_current_provider_and_ui_click_marks_manual() {
    const std::filesystem::path config = config_path(L"i18n-reset-redetect");
    auto preferred = std::make_shared<std::vector<std::wstring>>(
        std::vector<std::wstring>{L"zh-Hans-CN", L"en-US"});
    SettingsOptions options = make_dynamic_options(config, preferred);
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->state().ui_language == UiLanguage::simplify_chinese);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*controller) &&
            painted_ui_matches(*controller, L"叠加层设置", L"界面语言", L"更改已实时生效");
    }));

    const RECT selector = controller->diagnostics().ui_selector_rect;
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    const LPARAM click = MAKELPARAM(
        (selector.left + selector.right) / 2,
        (selector.top + selector.bottom) / 2);
    CHECK(PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, click) != FALSE);
    CHECK(PostMessageW(window, WM_LBUTTONUP, 0, click) != FALSE);
    CHECK(wait_until(1500, [&]() {
        return controller->state().ui_language == UiLanguage::traditional_chinese;
    }));
    CHECK(read_file(config).find("\"ui_language_mode\": \"manual\"") != std::string::npos);
    CHECK(wait_until(2500, [&]() {
        return painted_ui_matches(*controller, L"疊加層設定", L"介面語言", L"變更已即時生效");
    }));

    *preferred = {L"zh-Hant-HK", L"en-US"};
    CHECK(controller->reset_page(SettingsPage::appearance));
    CHECK(wait_until(1500, [&]() {
        return controller->state().ui_language == UiLanguage::traditional_chinese &&
            controller->detected_ui_language() == UiLanguage::traditional_chinese;
    }));
    CHECK(read_file(config).find("\"ui_language_mode\": \"auto\"") != std::string::npos);

    *preferred = {L"en-US", L"zh-Hant-HK"};
    CHECK(controller->reset_all());
    CHECK(wait_until(1500, [&]() {
        return controller->state().ui_language == UiLanguage::english &&
            controller->detected_ui_language() == UiLanguage::english;
    }));
    CHECK(read_file(config).find("\"ui_language\": \"en\"") != std::string::npos);
    CHECK(read_file(config).find("\"ui_language_mode\": \"auto\"") != std::string::npos);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(40);
}

void test_spacing_only_save_follows_system_change_on_restart() {
    const std::filesystem::path config = config_path(L"i18n-spacing-only");
    auto preferred = std::make_shared<std::vector<std::wstring>>(
        std::vector<std::wstring>{L"zh-Hans-CN", L"en-US"});
    SettingsOptions options = make_dynamic_options(config, preferred);
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(controller->state().ui_language == UiLanguage::simplify_chinese);
    CHECK(controller->set_han_spacing(-20));
    CHECK(wait_until(1500, [&]() {
        return controller->state().han_spacing_percent == -20;
    }));
    CHECK(read_file(config).find("\"ui_language_mode\": \"auto\"") != std::string::npos);
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(40);

    *preferred = {L"zh-Hant-TW", L"en-US"};
    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    CHECK(restarted->state().ui_language == UiLanguage::traditional_chinese);
    CHECK(restarted->state().han_spacing_percent == -20);
    CHECK(wait_until(2500, [&]() {
        return visible_settings_window(*restarted) &&
            painted_ui_matches(*restarted, L"疊加層設定", L"介面語言", L"變更已即時生效");
    }));
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(40);
}

void test_json_key_order_does_not_change_language_intent() {
    const std::string mode_first =
        "{\n  \"schema_version\": 1,\n"
        "  \"ui_language_mode\": \"auto\",\n  \"ui_language\": \"zh-TW\"\n}\n";
    const std::string language_first =
        "{\n  \"schema_version\": 1,\n"
        "  \"ui_language\": \"zh-TW\",\n  \"ui_language_mode\": \"auto\"\n}\n";
    const std::string manual_mode_first =
        "{\n  \"schema_version\": 1,\n"
        "  \"ui_language_mode\": \"manual\",\n  \"ui_language\": \"zh-TW\"\n}\n";
    const std::string manual_language_first =
        "{\n  \"schema_version\": 1,\n"
        "  \"ui_language\": \"zh-TW\",\n  \"ui_language_mode\": \"manual\"\n}\n";

    auto load_text = [](const std::filesystem::path& path, const std::string& text) {
        write_file(path, text);
        SettingsState loaded{};
        return std::pair{load_settings_file(path, loaded), loaded};
    };

    const std::filesystem::path config = config_path(L"i18n-json-order");
    {
        auto [status, loaded] = load_text(config, mode_first);
        CHECK(status == LoadStatus::loaded);
        CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
        CHECK(!loaded.ui_language_manual);
    }
    {
        auto [status, loaded] = load_text(config, language_first);
        CHECK(status == LoadStatus::loaded);
        CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
        CHECK(!loaded.ui_language_manual);
    }
    {
        auto [status, loaded] = load_text(config, manual_mode_first);
        CHECK(status == LoadStatus::loaded);
        CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
        CHECK(loaded.ui_language_manual);
    }
    {
        auto [status, loaded] = load_text(config, manual_language_first);
        CHECK(status == LoadStatus::loaded);
        CHECK(loaded.ui_language == UiLanguage::traditional_chinese);
        CHECK(loaded.ui_language_manual);
    }

    auto preferred = std::make_shared<std::vector<std::wstring>>(
        std::vector<std::wstring>{L"zh-Hant-TW", L"en-US"});
    SettingsOptions options = make_dynamic_options(config, preferred);
    {
        std::unique_ptr<SettingsController> controller;
        CHECK(SettingsController::start(options, controller));
        if (!controller) {
            return;
        }
        CHECK(controller->diagnostics().load_status == LoadStatus::loaded);
        CHECK(controller->state().ui_language == UiLanguage::traditional_chinese);
        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        pump_messages(40);
    }

    std::unique_ptr<SettingsController> restarted;
    CHECK(SettingsController::start(options, restarted));
    if (!restarted) {
        return;
    }
    CHECK(restarted->diagnostics().load_status == LoadStatus::loaded);
    CHECK(restarted->state().ui_language == UiLanguage::traditional_chinese);
    restarted->request_stop();
    CHECK(restarted->wait_until_exited(3000));
    pump_messages(40);

    {
        auto [status, loaded] = load_text(config, language_first);
        CHECK(status == LoadStatus::loaded);
        CHECK(!loaded.ui_language_manual);
    }
    std::unique_ptr<SettingsController> language_first_restart;
    CHECK(SettingsController::start(options, language_first_restart));
    if (!language_first_restart) {
        return;
    }
    CHECK(language_first_restart->diagnostics().load_status == LoadStatus::loaded);
    CHECK(language_first_restart->state().ui_language == UiLanguage::traditional_chinese);
    language_first_restart->request_stop();
    CHECK(language_first_restart->wait_until_exited(3000));
    pump_messages(40);
}

}  // namespace

int main() {
    test_auto_detect_and_manual_priority();
    test_unmatched_and_legacy_config();
    test_reset_redetects_current_provider_and_ui_click_marks_manual();
    test_spacing_only_save_follows_system_change_on_restart();
    test_json_key_order_does_not_change_language_intent();
    if (failures != 0) {
        std::fprintf(stderr, "%d ui language checks failed\n", failures);
        return 1;
    }
    std::fprintf(stderr, "UI language checks passed\n");
    return 0;
}

