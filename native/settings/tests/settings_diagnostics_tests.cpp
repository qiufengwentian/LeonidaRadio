#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/settings/detail/runtime_control.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace {

using namespace leonidaradio::settings;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\r\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-diagnostics";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

void pump_messages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

BOOL CALLBACK find_own_settings_window(HWND window, LPARAM context) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name, 128) == 0 ||
        std::wcscmp(class_name, leonidaradio::settings::detail::kWindowClass) != 0) {
        return TRUE;
    }
    *reinterpret_cast<HWND*>(context) = window;
    return FALSE;
}

HWND own_settings_window() {
    HWND window = nullptr;
    (void)EnumWindows(&find_own_settings_window, reinterpret_cast<LPARAM>(&window));
    return window;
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

void test_diagnostics_page_reports_available_and_unmeasurable() {
    SettingsOptions options;
    options.config_path = test_config(L"diagnostics-page");
    options.font_path = source_root() / "demos" / "hud" / "Maple.ttf";
    options.register_hotkey = false;

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    CHECK(controller->set_open(true));
    CHECK(wait_until(2500, [&]() {
        pump_messages();
        return controller->diagnostics().open && IsWindowVisible(window) != FALSE;
    }));
    CHECK(controller->select_page(SettingsPage::diagnostics));
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.page == SettingsPage::diagnostics &&
            diag.open &&
            IsWindowVisible(window) != FALSE &&
            diag.visible_ui_text.find(L"运行诊断") != std::wstring::npos;
    }));
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.visible_ui_text.find(L"不可测") != std::wstring::npos ||
               diag.visible_ui_text.find(L"无样本") != std::wstring::npos;
    }));
    const auto diag = controller->diagnostics();
    CHECK(diag.visible_ui_text.find(L"不可测") != std::wstring::npos ||
          diag.visible_ui_text.find(L"无样本") != std::wstring::npos);
    CHECK(diag.visible_ui_text.find(L"后续设置票") == std::wstring::npos);
    CHECK(controller->set_open(false));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
}

RuntimeDiagnosticsSnapshot populated_runtime_diagnostics() {
    RuntimeDiagnosticsSnapshot snapshot = empty_runtime_diagnostics();
    snapshot.plugin_version = L"0.1.0";
    snapshot.game_version = {
        DiagnosticAvailability::available, L"1.0.2.1", {}};
    snapshot.hook_version = {
        DiagnosticAvailability::available, L"v0.37.0", {}};
    snapshot.layer = {
        DiagnosticAvailability::available, L"Larp", {}};
    snapshot.process_cpu = {
        DiagnosticAvailability::available, L"1.3%", "host_process_scope"};
    snapshot.host_private_bytes = {
        DiagnosticAvailability::available,
        L"64.0 MiB (67108864 bytes)",
        "host_process_scope"};
    snapshot.game_thread_extra_ms = {
        DiagnosticAvailability::unmeasurable,
        {},
        "game_thread_extra_not_measurable"};
    snapshot.hud_render_time = {
        DiagnosticAvailability::available,
        L"最近 120 µs · 最大 240 µs · 7 次",
        "hud_render_scope"};
    snapshot.gpu_extra_ms = {
        DiagnosticAvailability::unmeasurable,
        {},
        "gpu_extra_not_measurable"};
    snapshot.frame_rate_loss_percent = {
        DiagnosticAvailability::unmeasurable,
        {},
        "frame_rate_loss_not_measurable"};
    snapshot.query_latency_ms = {
        DiagnosticAvailability::available,
        L"平均 0.250 ms · 最近 0.200 ms · 4 次",
        {}};
    snapshot.query_hit_rate = {
        DiagnosticAvailability::available, L"2/4 (50.0%)", {}};
    snapshot.font_cache_entries = {
        DiagnosticAvailability::available,
        L"12 (布局 8 / 原始 3 / 压缩 1)",
        {}};
    snapshot.font_cache_bytes = {
        DiagnosticAvailability::unmeasurable,
        {},
        "font_cache_bytes_not_measurable"};
    snapshot.sync_error_ms = {
        DiagnosticAvailability::unmeasurable,
        {},
        "trusted_caption_truth_unavailable"};
    snapshot.plugin_cpu = {
        DiagnosticAvailability::unmeasurable,
        {},
        "plugin_cpu_not_measurable"};
    snapshot.resources.availability =
        ResourceServiceAvailability::ready;
    snapshot.resources.packs.push_back(
        ResourcePackSnapshot{
            "zh-Hans", "1.4.2", L"简体中文", 1024, L"pack-zh",
            L"", false, true, true});
    snapshot.resources.packs.push_back(
        ResourcePackSnapshot{
            "en", "1.4.2", L"English", 2048, L"pack-en",
            L"", false, false, true});
    snapshot.resources.selected_locale = "zh-Hans";
    snapshot.channels = {
        DiagnosticChannelState{
            "car_radio", {}, "unavailable",
            "complete_playback_signals_missing"},
        DiagnosticChannelState{"songs", {}, "available", {}},
        DiagnosticChannelState{"pedestrians", {}, "unknown", {}},
        DiagnosticChannelState{"police_radio", {}, "available", {}},
    };
    return snapshot;
}

void test_runtime_diagnostics_snapshot_and_three_language_render() {
    SettingsOptions options;
    options.config_path =
        test_config(L"runtime-diagnostics-three-language");
    options.font_path = source_root() / "demos" / "hud" / "Maple.ttf";
    options.register_hotkey = false;

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        return controller->diagnostics().running;
    }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    CHECK(controller->set_open(true));
    CHECK(wait_until(2500, [&]() {
        pump_messages();
        return controller->diagnostics().open &&
            IsWindowVisible(window) != FALSE;
    }));

    controller->publish_runtime_diagnostics(populated_runtime_diagnostics());
    CHECK(controller->select_page(SettingsPage::diagnostics));
    CHECK(wait_until(2500, [&]() {
        const auto visible = controller->diagnostics().visible_ui_text;
        return visible.find(L"1.0.2.1") != std::wstring::npos &&
            visible.find(L"平均 0.250 ms") != std::wstring::npos &&
            visible.find(L"完整播放信号缺失") != std::wstring::npos;
    }));

    auto snapshot = populated_runtime_diagnostics();
    snapshot.game_version.text = L"1.0.2.2";
    controller->publish_runtime_diagnostics(snapshot);
    CHECK(wait_until(2500, [&]() {
        const auto visible = controller->diagnostics().visible_ui_text;
        return visible.find(L"1.0.2.2") != std::wstring::npos;
    }));

    const auto simplified = controller->diagnostics().visible_ui_text;
    CHECK(simplified.find(L"0.1.0") != std::wstring::npos);
    CHECK(simplified.find(L"1.0.2.2") != std::wstring::npos);
    CHECK(simplified.find(L"v0.37.0") != std::wstring::npos);
    CHECK(simplified.find(L"Larp") != std::wstring::npos);
    CHECK(simplified.find(L"1.3%") != std::wstring::npos);
    CHECK(simplified.find(L"64.0 MiB (67108864 bytes)") !=
          std::wstring::npos);
    CHECK(simplified.find(L"最近 120 µs · 最大 240 µs · 7 次") !=
          std::wstring::npos);
    CHECK(simplified.find(L"平均 0.250 ms") != std::wstring::npos);
    CHECK(simplified.find(L"2/4 (50.0%)") != std::wstring::npos);
    CHECK(simplified.find(L"12 (布局 8 / 原始 3 / 压缩 1)") !=
          std::wstring::npos);
    CHECK(simplified.find(L"宿主进程范围") != std::wstring::npos);
    CHECK(simplified.find(L"仅插件 HUD 绘制") != std::wstring::npos);
    CHECK(simplified.find(L"无法从宿主进程隔离插件 CPU") !=
          std::wstring::npos);
    CHECK(simplified.find(L"缺乏可靠的游戏线程基线") !=
          std::wstring::npos);
    CHECK(simplified.find(L"缺乏可靠的 GPU 额外耗时基线") !=
          std::wstring::npos);
    CHECK(simplified.find(L"缺乏可靠的帧率损失基线") !=
          std::wstring::npos);
    CHECK(simplified.find(L"字体缓存字节占用尚无可靠测量") !=
          std::wstring::npos);
    CHECK(simplified.find(L"缺乏可信的播放位置与字幕时间轴配对") !=
          std::wstring::npos);
    CHECK(simplified.find(L"字幕查询命中率") != std::wstring::npos);
    CHECK(simplified.find(L"可用  ·  2") != std::wstring::npos);
    CHECK(simplified.find(L"zh-Hans") != std::wstring::npos);
    CHECK(simplified.find(L"汽车电台") != std::wstring::npos);
    CHECK(simplified.find(L"不可用: 完整播放信号缺失") !=
          std::wstring::npos);
    CHECK(simplified.find(L"歌词") != std::wstring::npos);
    CHECK(simplified.find(L"可用") != std::wstring::npos);

    CHECK(controller->set_ui_language(UiLanguage::english));
    CHECK(wait_until(2500, [&]() {
        const auto visible = controller->diagnostics().visible_ui_text;
        return visible.find(L"Plugin HUD render time") !=
                std::wstring::npos &&
            visible.find(L"Subtitle query hit rate") !=
                std::wstring::npos &&
            visible.find(L"Host process scope") !=
                std::wstring::npos &&
            visible.find(L"Unavailable: Complete playback signals missing") !=
                std::wstring::npos;
    }));

    CHECK(controller->set_ui_language(UiLanguage::traditional_chinese));
    CHECK(wait_until(2500, [&]() {
        const auto visible = controller->diagnostics().visible_ui_text;
        return visible.find(L"外掛 HUD 繪製耗時") !=
                std::wstring::npos &&
            visible.find(L"字幕查詢命中率") != std::wstring::npos &&
            visible.find(L"宿主處理程序範圍") !=
                std::wstring::npos &&
            visible.find(L"不可用: 完整播放訊號缺失") !=
                std::wstring::npos;
    }));

    CHECK(controller->set_open(false));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
}

}  // namespace

int main() {
    test_diagnostics_page_reports_available_and_unmeasurable();
    test_runtime_diagnostics_snapshot_and_three_language_render();
    return failures == 0 ? 0 : 1;
}
