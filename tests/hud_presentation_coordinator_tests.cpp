#include "import_hook.hpp"
#include "runtime/hud_presentation_coordinator.hpp"
#include "leonidaradio/settings/detail/resource_ui_text.hpp"

#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <dwmapi.h>
#include <crtdbg.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using RealDestroyWindow = BOOL(WINAPI*)(HWND);

constexpr ULONGLONG kStopCallbackBudgetMs = 100;
constexpr DWORD kSlowSettingsBlockMs = 10800;
using WakeAllConditionVariableFn = BOOL(WINAPI*)(PVOID);

std::atomic<WakeAllConditionVariableFn> g_real_wake_all{nullptr};
std::atomic<DWORD> g_lease_release_tid{0};
std::atomic<int> g_pin_retain_calls{0};
std::atomic<int> g_pin_retain_fail_at{0};
HANDLE g_lease_in_notify = nullptr;
HANDLE g_lease_resume = nullptr;

BOOL WINAPI hooked_pin_retain_get_module_handle_ex(
    DWORD flags,
    LPCWSTR module_name,
    HMODULE* module) {
    using RealFn = BOOL(WINAPI*)(DWORD, LPCWSTR, HMODULE*);
    static const auto real = reinterpret_cast<RealFn>(GetProcAddress(
        GetModuleHandleW(L"KERNEL32.dll"), "GetModuleHandleExW"));
    const int call = g_pin_retain_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
    const int fail_at = g_pin_retain_fail_at.load(std::memory_order_acquire);
    if (fail_at > 0 && call == fail_at &&
        (flags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT) == 0) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return real(flags, module_name, module);
}

bool timeline_port_is_empty(
    const leonidaradio::timeline::TimelineScenePort& port) {
    return port.module_pin.handle == nullptr &&
           !port.publish &&
           !port.observe &&
           !port.invalidate_commit;
}

bool hud_apply_port_is_empty(
    const leonidaradio::settings::HudApplyPort& port) {
    return port.module_pin.handle == nullptr && !port.apply;
}

BOOL WINAPI hooked_lease_wake_all(PVOID condition) noexcept {
    const WakeAllConditionVariableFn real =
        g_real_wake_all.load(std::memory_order_acquire);
    if (real == nullptr) {
        return FALSE;
    }
    const BOOL result = real(condition);
    const DWORD release_tid = g_lease_release_tid.load(std::memory_order_acquire);
    if (release_tid != 0 && GetCurrentThreadId() == release_tid) {
        SetEvent(g_lease_in_notify);
        WaitForSingleObject(g_lease_resume, INFINITE);
    }
    return result;
}

class TestFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class EnvironmentPending : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::ostringstream message; \
            message << __FILE__ << ":" << __LINE__ << ": check failed: " #condition; \
            throw TestFailure(message.str()); \
        } \
    } while (false)

struct LogCapture {
    std::mutex mutex;
    std::vector<std::string> lines;
};

void capture_log(void* context, const char* line) noexcept {
    if (context == nullptr || line == nullptr) {
        return;
    }
    try {
        auto* capture = static_cast<LogCapture*>(context);
        std::lock_guard lock(capture->mutex);
        capture->lines.emplace_back(line);
    } catch (...) {
    }
}

bool captured_contains(LogCapture& capture, const std::string& needle) {
    std::lock_guard lock(capture.mutex);
    for (const std::string& line : capture.lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::atomic<RealDestroyWindow> g_real_destroy_window{nullptr};
std::atomic<bool> g_block_settings_destroy{false};
HANDLE g_settings_destroy_entered = nullptr;
HANDLE g_settings_destroy_release = nullptr;

BOOL WINAPI delayed_settings_destroy(HWND window) noexcept {
    const RealDestroyWindow real =
        g_real_destroy_window.load(std::memory_order_acquire);
    if (real == nullptr) {
        return FALSE;
    }
    if (g_block_settings_destroy.load(std::memory_order_acquire)) {
        wchar_t class_name[64]{};
        if (GetClassNameW(window, class_name, static_cast<int>(std::size(class_name))) > 0 &&
            std::wcscmp(class_name, L"LeonidaRadioNativeSettings") == 0) {
            g_block_settings_destroy.store(false, std::memory_order_release);
            if (g_settings_destroy_entered != nullptr) {
                SetEvent(g_settings_destroy_entered);
            }
            if (g_settings_destroy_release != nullptr) {
                WaitForSingleObject(g_settings_destroy_release, INFINITE);
            }
        }
    }
    return real(window);
}

fs::path current_executable() {
    wchar_t buffer[32768]{};
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    CHECK(length > 0 && length < std::size(buffer));
    return fs::path(std::wstring(buffer, length));
}

void require_desktop_environment() {
    BOOL enabled = FALSE;
    const HRESULT composition = DwmIsCompositionEnabled(&enabled);
    if (FAILED(composition) || enabled == FALSE) {
        throw EnvironmentPending("DWM composition unavailable");
    }
    const HWINSTA station = GetProcessWindowStation();
    USEROBJECTFLAGS flags{};
    DWORD returned = 0;
    if (station == nullptr ||
        GetUserObjectInformationW(
            station, UOI_FLAGS, &flags, sizeof(flags), &returned) == FALSE ||
        (flags.dwFlags & WSF_VISIBLE) == 0) {
        throw EnvironmentPending("interactive window station unavailable");
    }
}

void activate_window(HWND window) noexcept {
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground != nullptr
        ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_thread != 0 && foreground_thread != current_thread) {
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(
        window,
        HWND_TOPMOST,
        100,
        100,
        800,
        600,
        SWP_SHOWWINDOW);
    BringWindowToTop(window);
    INPUT keyboard[4]{};
    for (int index = 0; index < 4; ++index) {
        keyboard[index].type = INPUT_KEYBOARD;
        keyboard[index].ki.wVk = VK_MENU;
        keyboard[index].ki.dwFlags = index == 0 ? 0 : KEYEVENTF_KEYUP;
    }
    keyboard[0].ki.dwFlags = 0;
    keyboard[1].ki.dwFlags = 0;
    keyboard[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keyboard[3].ki.dwFlags = KEYEVENTF_KEYUP;
    (void)SendInput(4, keyboard, sizeof(INPUT));
    (void)SetForegroundWindow(window);
    (void)SetFocus(window);
    if (attached) {
        (void)AttachThreadInput(current_thread, foreground_thread, FALSE);
    }
}

template <typename Predicate>
bool wait_until(Predicate&& predicate, std::uint32_t timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return predicate();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

class HostWindow final {
public:
    explicit HostWindow(bool background = false) {
        class_name_ = L"LeonidaRadioCoordinatorTestHost." +
            std::to_wstring(GetCurrentProcessId()) + L"." +
            std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = DefWindowProcW;
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.lpszClassName = class_name_.c_str();
        if (RegisterClassExW(&window_class) == 0 &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw TestFailure("host window class registration failed");
        }
        window_ = CreateWindowExW(
            0,
            class_name_.c_str(),
            L"LeonidaRadio Coordinator Test Host",
            WS_OVERLAPPEDWINDOW | (background ? 0 : WS_VISIBLE),
            100,
            100,
            800,
            600,
            nullptr,
            nullptr,
            window_class.hInstance,
            nullptr);
        if (window_ == nullptr) {
            UnregisterClassW(class_name_.c_str(), window_class.hInstance);
            throw TestFailure("host window creation failed");
        }
        if (!background) {
            activate_window(window_);
            Sleep(150);
            if (GetForegroundWindow() != window_) {
                DestroyWindow(window_);
                window_ = nullptr;
                UnregisterClassW(class_name_.c_str(), window_class.hInstance);
                throw EnvironmentPending("test host could not obtain foreground desktop");
            }
        }
    }

    ~HostWindow() noexcept {
        if (window_ != nullptr) {
            DestroyWindow(window_);
        }
        UnregisterClassW(class_name_.c_str(), GetModuleHandleW(nullptr));
    }

    HostWindow(const HostWindow&) = delete;
    HostWindow& operator=(const HostWindow&) = delete;

    [[nodiscard]] HWND hwnd() const noexcept { return window_; }

private:
    std::wstring class_name_;
    HWND window_ = nullptr;
};

class InstalledFixture final {
public:
    explicit InstalledFixture(
        int spacing_percent,
        const char* bottom_caption_mode = "translation") {
        wchar_t source_root[32768]{};
        const DWORD length = GetEnvironmentVariableW(
            L"LEONIDARADIO_SOURCE_DIR",
            source_root,
            static_cast<DWORD>(std::size(source_root)));
        if (length == 0 || length >= std::size(source_root)) {
            throw TestFailure("LEONIDARADIO_SOURCE_DIR is unavailable");
        }
        const fs::path source = fs::path(std::wstring(source_root, length)) /
            L"demos" / L"hud" / L"Maple.ttf";
        const fs::path companion = current_executable().parent_path() / L"LeonidaRadio";
        font_ = companion / L"fonts" / L"Maple.ttf";
        config_ = companion / L"config" / L"settings.json";
        std::error_code error;
        fs::create_directories(font_.parent_path(), error);
        CHECK(!error);
        fs::create_directories(config_.parent_path(), error);
        CHECK(!error);
        fs::copy_file(source, font_, fs::copy_options::overwrite_existing, error);
        CHECK(!error);
        std::ofstream output(config_, std::ios::binary | std::ios::trunc);
        CHECK(output.is_open());
        output << "{\n"
               << "  \"schema_version\": 1,\n"
               << "  \"ui_language\": \"zh-CN\",\n"
               << "  \"han_spacing_percent\": " << spacing_percent << ",\n"
               << "  \"lyrics_mode\": \"bilingual\",\n"
               << "  \"bottom_caption_mode\": \"" << bottom_caption_mode << "\",\n"
               << "  \"bilingual_order\": \"translation_first\"\n"
               << "}\n";
        CHECK(output.good());
    }

    ~InstalledFixture() noexcept {
        std::error_code error;
        fs::remove(config_, error);
        fs::remove(font_, error);
        fs::remove(config_.parent_path(), error);
        fs::remove(font_.parent_path(), error);
    }

    InstalledFixture(const InstalledFixture&) = delete;
    InstalledFixture& operator=(const InstalledFixture&) = delete;

    [[nodiscard]] const fs::path& font_path() const noexcept { return font_; }
    [[nodiscard]] const fs::path& config_path() const noexcept { return config_; }

private:
    fs::path font_;
    fs::path config_;
};

constexpr const char* kOfficialRadioAudioRevision =
    "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7";

bool exec_sqlite(sqlite3* database, const std::string& sql) {
    if (database == nullptr) {
        return false;
    }
    char* error = nullptr;
    const int result = sqlite3_exec(
        database, sql.c_str(), nullptr, nullptr, &error);
    if (error != nullptr) {
        sqlite3_free(error);
    }
    return result == SQLITE_OK;
}

class LocaleCaptionPackFixture final {
public:
    LocaleCaptionPackFixture() {
        wchar_t source_root[32768]{};
        const DWORD length = GetEnvironmentVariableW(
            L"LEONIDARADIO_SOURCE_DIR",
            source_root,
            static_cast<DWORD>(std::size(source_root)));
        CHECK(length > 0 && length < std::size(source_root));
        const fs::path source =
            fs::path(std::wstring(source_root, length)) /
            L"native" / L"resources" / L"tests" / L"fixtures" /
            L"official_demo_native_identity.sqlite";
        root_ = current_executable().parent_path() /
            L"locale-caption-query-packs";
        companion_state_ = current_executable().parent_path() /
            L"LeonidaRadio" / L"language_pack_state.json";
        std::error_code error;
        fs::remove(companion_state_, error);
        error.clear();
        fs::remove_all(root_, error);
        error.clear();
        fs::create_directories(root_, error);
        CHECK(!error);
        zh_hans_ = prepare_pack(
            source, "zh-Hans", "ZH-CURRENT-01", "ZH-NEXT-02");
        russian_ = prepare_pack(
            source, "ru", "RU-CURRENT-01", "RU-NEXT-02");
    }

    ~LocaleCaptionPackFixture() noexcept {
        std::error_code error;
        fs::remove_all(root_, error);
        error.clear();
        fs::remove(companion_state_, error);
    }

    LocaleCaptionPackFixture(const LocaleCaptionPackFixture&) = delete;
    LocaleCaptionPackFixture& operator=(
        const LocaleCaptionPackFixture&) = delete;

    [[nodiscard]] const fs::path& zh_hans() const noexcept {
        return zh_hans_;
    }
    [[nodiscard]] const fs::path& russian() const noexcept {
        return russian_;
    }

private:
    fs::path prepare_pack(
        const fs::path& source_database,
        const char* locale,
        const char* current_translation,
        const char* next_translation) {
        const fs::path directory = root_ / fs::path(locale);
        std::error_code error;
        fs::create_directories(directory, error);
        CHECK(!error);
        const fs::path database_path = directory / L"radio.sqlite";
        fs::copy_file(
            source_database,
            database_path,
            fs::copy_options::overwrite_existing,
            error);
        CHECK(!error);

        sqlite3* database = nullptr;
        CHECK(sqlite3_open_v2(
                  database_path.string().c_str(),
                  &database,
                  SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX,
                  nullptr) == SQLITE_OK);
        CHECK(database != nullptr);
        const std::string sql =
            "BEGIN;"
            "UPDATE meta SET value='radio' WHERE key='resource_id';"
            "UPDATE meta SET value='" +
            std::string(kOfficialRadioAudioRevision) +
            "' WHERE key='audio_revision';"
            "UPDATE meta SET value='1.4.2' WHERE key='subtitle_revision';"
            "UPDATE meta SET value='" +
            locale +
            "' WHERE key='language';"
            "UPDATE meta SET value='approved' WHERE key='pack_tier';"
            "UPDATE subtitle_cue SET zh='" +
            current_translation +
            "' WHERE cue_id='demo_radio_01_c001';"
            "UPDATE subtitle_cue SET zh='" +
            next_translation +
            "' WHERE cue_id='demo_radio_01_c002';"
            "COMMIT;";
        CHECK(exec_sqlite(database, sql));
        sqlite3_close_v2(database);

        const fs::path manifest_path = directory / L"pack.json";
        std::ofstream manifest(
            manifest_path, std::ios::binary | std::ios::trunc);
        CHECK(manifest.is_open());
        manifest << "{\"schema_version\":1,\"locale\":\"" << locale
                 << "\",\"native_name\":\"" << locale
                 << "\",\"pack_tier\":\"approved\","
                 << "\"subtitle_revision\":\"1.4.2\","
                 << "\"updated_at\":\"2026-12-30T00:00:00Z\"}\n";
        CHECK(manifest.good());
        return directory;
    }

    fs::path root_;
    fs::path companion_state_;
    fs::path zh_hans_;
    fs::path russian_;
};

struct OverlayFixture final {
    std::shared_ptr<leonidaradio::hud::HudOverlay> overlay;
};

OverlayFixture start_overlay(
    HostWindow& host,
    const fs::path& font_path,
    bool background = false) {
    const leonidaradio::hud::HudScene initial_scene =
        leonidaradio::hud::HudScene::first_screen(font_path);
    leonidaradio::hud::HudOverlayOptions options;
    options.target_window = host.hwnd();
    options.hold_module_reference = false;
    std::unique_ptr<leonidaradio::hud::HudOverlay> unique;
    const auto error = leonidaradio::hud::HudOverlay::start(
        initial_scene, options, unique, 5000);
    CHECK(error == leonidaradio::hud::OverlayError::none);
    CHECK(unique != nullptr);
    OverlayFixture fixture;
    fixture.overlay = std::shared_ptr<leonidaradio::hud::HudOverlay>(std::move(unique));
    CHECK(wait_until([&]() {
        const auto diagnostics = fixture.overlay->diagnostics();
        return diagnostics.running && (background || diagnostics.visible);
    }, 5000));
    return fixture;
}

class CoordinatorGuard final {
public:
    std::unique_ptr<leonidaradio::runtime::HudPresentationCoordinator> coordinator;

    ~CoordinatorGuard() noexcept {
        if (coordinator != nullptr) {
            coordinator->request_stop();
            (void)coordinator->wait_until_exited(15000);
            coordinator.reset();
        }
    }
};

bool always_current(const void*) noexcept {
    return true;
}

struct BorrowedCommitProbe {
    std::atomic<bool> active{true};
    std::atomic<int> calls_after_return{0};
};

bool borrowed_commit_is_current(const void* raw) noexcept {
    auto* probe = const_cast<BorrowedCommitProbe*>(
        static_cast<const BorrowedCommitProbe*>(raw));
    if (probe == nullptr) {
        return false;
    }
    if (!probe->active.load(std::memory_order_acquire)) {
        probe->calls_after_return.fetch_add(1, std::memory_order_acq_rel);
        return false;
    }
    return true;
}

leonidaradio::hud::HudScene timeline_scene(
    const fs::path& font_path,
    const wchar_t* text) {
    leonidaradio::hud::HudScene scene =
        leonidaradio::hud::HudScene::first_screen(font_path);
    scene.lines.resize(1);
    scene.lines[0].text = text;
    return scene;
}

void test_initial_loaded_settings() {
    require_desktop_environment();
    InstalledFixture fixture(-25);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    const auto before = overlay.overlay->diagnostics();

    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));

    const auto diagnostics = guard.coordinator->diagnostics();
    const auto scene = guard.coordinator->current_scene();
    CHECK(captured_contains(logs, "event=settings result=ok state=running"));
    CHECK(captured_contains(logs, "load_status=loaded"));
    CHECK(diagnostics.spacing_percent == -25);
    CHECK(diagnostics.publish_count > 0);
    CHECK(!scene.font_path.empty());
    CHECK(scene.spacing_percent == -25);
    CHECK(wait_until([&]() {
        const auto current = overlay.overlay->diagnostics();
        return current.scene_revision > before.scene_revision &&
               current.draw_count > before.draw_count &&
               current.visible;
    }, 5000));
}

void test_initial_apply_rejected() {
    require_desktop_environment();
    InstalledFixture fixture(-25);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    overlay.overlay->request_stop();
    CHECK(overlay.overlay->wait_until_exited(5000));

    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(!guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    CHECK(!guard.coordinator->diagnostics().running);
    CHECK(captured_contains(logs, "event=settings result=failed"));
    CHECK(!captured_contains(logs, "event=settings result=ok state=running"));
    CHECK(guard.coordinator->wait_until_exited(5000));
    CHECK(!guard.coordinator->diagnostics().settings_active);
}

void test_stale_scene_observation() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    auto port = guard.coordinator->timeline_port();
    CHECK(port.publish != nullptr);
    CHECK(port.observe != nullptr);
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x1), &always_current};

    bool caught_pending = false;
    for (unsigned int iteration = 1; iteration <= 200; ++iteration) {
        Sleep(25);
        const auto before = overlay.overlay->diagnostics();
        if (!before.running || !before.visible) {
            continue;
        }
        const auto next = timeline_scene(
            fixture.font_path(),
            (L"COORDINATOR STALE PROBE " + std::to_wstring(iteration)).c_str());
        const bool accepted = port.publish(next, commit);
        const auto observation = port.observe();
        const auto after = overlay.overlay->diagnostics();
        if (accepted && after.draw_count == before.draw_count) {
            caught_pending = true;
            CHECK(!(observation.observed && observation.visible));
            break;
        }
    }
    CHECK(caught_pending);
    CHECK(wait_until([&]() {
        const auto observation = port.observe();
        const auto diagnostics = overlay.overlay->diagnostics();
        return observation.observed && observation.visible &&
               diagnostics.visible && diagnostics.running;
    }, 3000));
}

void test_settings_transaction_and_real_controller() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));

    auto settings_port = guard.coordinator->settings_port();
    CHECK(settings_port.apply != nullptr);
    auto timeline_port = guard.coordinator->timeline_port();
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x2), &always_current};

    const auto before_a = overlay.overlay->diagnostics();
    const auto scene_a = timeline_scene(fixture.font_path(), L"TIMELINE ALPHA");
    CHECK(timeline_port.publish(scene_a, commit));
    CHECK(wait_until([&]() {
        const auto current = overlay.overlay->diagnostics();
        return current.scene_revision > before_a.scene_revision &&
               current.draw_count > before_a.draw_count;
    }, 3000));
    CHECK(guard.coordinator->current_scene().spacing_percent == -40);

    leonidaradio::settings::SettingsState invalid =
        leonidaradio::settings::default_settings();
    invalid.han_spacing_percent = -60;
    leonidaradio::hud::HudScene rejected_scene;
    CHECK(!settings_port.apply(invalid, rejected_scene));
    CHECK(guard.coordinator->diagnostics().spacing_percent == -40);
    CHECK(guard.coordinator->current_scene().spacing_percent == -40);
    // A failed value must not be short-circuited as accepted on same-value retry.
    CHECK(!settings_port.apply(invalid, rejected_scene));
    CHECK(guard.coordinator->diagnostics().spacing_percent == -40);
    CHECK(guard.coordinator->current_scene().spacing_percent == -40);

    const auto before_b = overlay.overlay->diagnostics();
    const auto scene_b = timeline_scene(fixture.font_path(), L"TIMELINE BRAVO");
    CHECK(timeline_port.publish(scene_b, commit));
    CHECK(guard.coordinator->current_scene().spacing_percent == -40);
    CHECK(wait_until([&]() {
        const auto current = overlay.overlay->diagnostics();
        return current.scene_revision > before_b.scene_revision &&
               current.draw_count > before_b.draw_count;
    }, 3000));

    const fs::path controller_config =
        current_executable().parent_path() / L"coordinator-controller-settings.json";
    std::error_code error;
    fs::remove(controller_config, error);
    leonidaradio::settings::SettingsOptions options;
    options.config_path = controller_config;
    options.font_path = fixture.font_path();
    options.register_hotkey = false;
    options.hold_module_reference = false;
    options.hud_port = guard.coordinator->settings_port();
    std::unique_ptr<leonidaradio::settings::SettingsController> controller;
    CHECK(leonidaradio::settings::SettingsController::start(options, controller));
    CHECK(controller != nullptr);
    CHECK(controller->set_han_spacing(-30));
    CHECK(wait_until([&]() {
        return guard.coordinator->current_scene().spacing_percent == -30 &&
               controller->diagnostics().hud_apply_status ==
                   leonidaradio::settings::HudApplyStatus::applied &&
               controller->diagnostics().hud_scene.spacing_percent == -30;
    }, 3000));

    overlay.overlay->request_stop();
    CHECK(overlay.overlay->wait_until_exited(5000));
    CHECK(controller->set_han_spacing(-20));
    CHECK(controller->diagnostics().hud_apply_status ==
          leonidaradio::settings::HudApplyStatus::rejected);
    CHECK(guard.coordinator->current_scene().spacing_percent == -30);
    CHECK(controller->set_han_spacing(-20));
    CHECK(controller->diagnostics().hud_apply_status ==
          leonidaradio::settings::HudApplyStatus::rejected);
    CHECK(guard.coordinator->current_scene().spacing_percent == -30);

    controller->request_stop();
    CHECK(controller->wait_until_exited(5000));
    controller.reset();
    fs::remove(controller_config, error);
}

void test_controller_same_value_retry_after_failure() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    overlay.overlay->request_stop();
    CHECK(overlay.overlay->wait_until_exited(5000));

    const fs::path controller_config =
        current_executable().parent_path() / L"coordinator-retry-settings.json";
    std::error_code error;
    fs::remove(controller_config, error);
    leonidaradio::settings::SettingsOptions options;
    options.config_path = controller_config;
    options.font_path = fixture.font_path();
    options.register_hotkey = false;
    options.hold_module_reference = false;
    options.hud_port = guard.coordinator->settings_port();
    std::unique_ptr<leonidaradio::settings::SettingsController> controller;
    CHECK(leonidaradio::settings::SettingsController::start(options, controller));
    CHECK(controller != nullptr);

    CHECK(controller->set_han_spacing(-30));
    CHECK(controller->diagnostics().hud_apply_status ==
          leonidaradio::settings::HudApplyStatus::rejected);
    CHECK(controller->set_han_spacing(-30));
    CHECK(controller->diagnostics().hud_apply_status ==
          leonidaradio::settings::HudApplyStatus::rejected);
    CHECK(guard.coordinator->current_scene().spacing_percent == -40);

    controller->request_stop();
    CHECK(controller->wait_until_exited(5000));
    controller.reset();
    fs::remove(controller_config, error);
}

void test_late_port_release() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));

    auto timeline = guard.coordinator->timeline_port();
    auto settings_port = guard.coordinator->settings_port();
    CHECK(timeline.publish != nullptr);
    CHECK(settings_port.apply != nullptr);

    guard.coordinator->request_stop();
    CHECK(!guard.coordinator->wait_until_exited(300));
    timeline = {};
    CHECK(!guard.coordinator->wait_until_exited(200));
    settings_port = {};
    CHECK(guard.coordinator->wait_until_exited(5000));
}

void test_late_port_module_pin(const std::string& dll_argument) {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    const fs::path dll_path = dll_argument.empty()
        ? current_executable().parent_path() / L"leonidaradio_coordinator_fixture.dll"
        : fs::path(std::wstring(dll_argument.begin(), dll_argument.end()));
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    using CreateSessionFn = void* (*)(HWND, const wchar_t*);
    using DestroySessionFn = void (*)(void*);
    using StartLatePortFn = int (*)(void*, void**, int*);
    using WaitLatePortFn = int (*)(void*, unsigned int, int*);
    using FinishLatePortFn = int (*)(void*, int*);
    const auto create_session = reinterpret_cast<CreateSessionFn>(
        GetProcAddress(module, "coordinator_fixture_create_background_session"));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_session"));
    const auto start_late_port = reinterpret_cast<StartLatePortFn>(
        GetProcAddress(module, "coordinator_fixture_start_late_port"));
    const auto wait_late_port = reinterpret_cast<WaitLatePortFn>(
        GetProcAddress(module, "coordinator_fixture_late_port_wait"));
    const auto finish_late_port = reinterpret_cast<FinishLatePortFn>(
        GetProcAddress(module, "coordinator_fixture_finish_late_port"));
    CHECK(create_session != nullptr);
    CHECK(destroy_session != nullptr);
    CHECK(start_late_port != nullptr);
    CHECK(wait_late_port != nullptr);
    CHECK(finish_late_port != nullptr);

    void* session = create_session(host.hwnd(), fixture.font_path().c_str());
    CHECK(session != nullptr);
    void* holder = nullptr;
    int started = 0;
    CHECK(start_late_port(session, &holder, &started) == 0);
    CHECK(started == 1);
    CHECK(holder != nullptr);
    int exited_while_port_held = 0;
    CHECK(wait_late_port(holder, 300, &exited_while_port_held) == 0);
    CHECK(exited_while_port_held == 0);

    destroy_session(session);
    session = nullptr;
    CHECK(FreeLibrary(module) != FALSE);
    CHECK(GetModuleHandleW(dll_path.c_str()) != nullptr);

    HMODULE keep_alive = LoadLibraryW(dll_path.c_str());
    CHECK(keep_alive != nullptr);
    int exited_after_release = 0;
    CHECK(finish_late_port(holder, &exited_after_release) == 0);
    holder = nullptr;
    CHECK(exited_after_release == 1);
    CHECK(FreeLibrary(keep_alive) != FALSE);
    CHECK(GetModuleHandleW(dll_path.c_str()) == nullptr);
}

void test_port_teardown_unload(const std::string& dll_argument) {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    const fs::path dll_path = dll_argument.empty()
        ? current_executable().parent_path() / L"leonidaradio_coordinator_fixture.dll"
        : fs::path(std::wstring(dll_argument.begin(), dll_argument.end()));
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    using CreateSessionFn = void* (*)(HWND, const wchar_t*);
    using DestroySessionFn = void (*)(void*);
    using StartLatePortFn = int (*)(void*, void**, int*);
    using ExportLatePortFn = int (*)(
        void*, leonidaradio::timeline::TimelineScenePort*);
    using DestroyLateHolderFn = int (*)(void*);
    using WaitLateWorkerFn = int (*)(void*, unsigned int, int*);
    const auto create_session = reinterpret_cast<CreateSessionFn>(
        GetProcAddress(module, "coordinator_fixture_create_background_session"));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_session"));
    const auto start_late_port = reinterpret_cast<StartLatePortFn>(
        GetProcAddress(module, "coordinator_fixture_start_late_port"));
    const auto export_late_port = reinterpret_cast<ExportLatePortFn>(
        GetProcAddress(module, "coordinator_fixture_export_late_port"));
    const auto destroy_late_holder = reinterpret_cast<DestroyLateHolderFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_late_holder"));
    const auto wait_late_worker = reinterpret_cast<WaitLateWorkerFn>(
        GetProcAddress(module, "coordinator_fixture_wait_late_worker"));
    CHECK(create_session != nullptr && destroy_session != nullptr);
    CHECK(start_late_port != nullptr && export_late_port != nullptr &&
          destroy_late_holder != nullptr && wait_late_worker != nullptr);

    void* session = create_session(host.hwnd(), fixture.font_path().c_str());
    CHECK(session != nullptr);
    void* holder = nullptr;
    int started = 0;
    CHECK(start_late_port(session, &holder, &started) == 0);
    CHECK(started == 1);
    CHECK(holder != nullptr);

    destroy_session(session);
    session = nullptr;

    leonidaradio::timeline::TimelineScenePort caller_port;
    CHECK(export_late_port(holder, &caller_port) == 0);
    CHECK(caller_port.publish != nullptr && caller_port.observe != nullptr);

    g_lease_in_notify = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_lease_resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(g_lease_in_notify != nullptr && g_lease_resume != nullptr);
    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        module,
        "KERNEL32.dll",
        "WakeAllConditionVariable",
        reinterpret_cast<void*>(&hooked_lease_wake_all)));
    g_real_wake_all.store(
        reinterpret_cast<WakeAllConditionVariableFn>(hook.original()),
        std::memory_order_release);

    DWORD release_tid = 0;
    HANDLE release_thread = CreateThread(
        nullptr,
        0,
        [](LPVOID raw) -> DWORD {
            auto* port = static_cast<
                leonidaradio::timeline::TimelineScenePort*>(raw);
            *port = {};
            return 0;
        },
        &caller_port,
        CREATE_SUSPENDED,
        &release_tid);
    CHECK(release_thread != nullptr);
    g_lease_release_tid.store(release_tid, std::memory_order_release);
    ResumeThread(release_thread);

    CHECK(WaitForSingleObject(g_lease_in_notify, 5000) == WAIT_OBJECT_0);

    int worker_exited = 0;
    CHECK(wait_late_worker(holder, 5000, &worker_exited) == 0);
    CHECK(worker_exited == 1);
    CHECK(destroy_late_holder(holder) == 0);
    holder = nullptr;

    CHECK(FreeLibrary(module) != FALSE);
    module = nullptr;
    const bool mapped_while_port_thread_in_module =
        GetModuleHandleW(dll_path.c_str()) != nullptr;

    SetEvent(g_lease_resume);
    const DWORD thread_wait = WaitForSingleObject(release_thread, 5000);
    DWORD thread_exit = 999;
    if (thread_wait == WAIT_OBJECT_0) {
        GetExitCodeThread(release_thread, &thread_exit);
    }
    CloseHandle(release_thread);
    hook.restore();
    g_real_wake_all.store(nullptr, std::memory_order_release);
    g_lease_release_tid.store(0, std::memory_order_release);
    CloseHandle(g_lease_in_notify);
    CloseHandle(g_lease_resume);
    g_lease_in_notify = nullptr;
    g_lease_resume = nullptr;
    CHECK(thread_wait == WAIT_OBJECT_0);
    CHECK(thread_exit == 0);
    CHECK(mapped_while_port_thread_in_module);
    const ULONGLONG unload_deadline = GetTickCount64() + 5000;
    bool unloaded = false;
    while (GetTickCount64() < unload_deadline) {
        if (GetModuleHandleW(dll_path.c_str()) == nullptr) {
            unloaded = true;
            break;
        }
        Sleep(10);
    }
    CHECK(unloaded);
}

void test_port_copy_pin_retain_failure(const std::string& dll_argument) {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    const fs::path dll_path = dll_argument.empty()
        ? current_executable().parent_path() / L"leonidaradio_coordinator_fixture.dll"
        : fs::path(std::wstring(dll_argument.begin(), dll_argument.end()));
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    using CreateSessionFn = void* (*)(HWND, const wchar_t*);
    using DestroySessionFn = void (*)(void*);
    using StartDualPortFn = int (*)(void*, void**, int*);
    using ExportTimelinePortFn = int (*)(
        void*, leonidaradio::timeline::TimelineScenePort*);
    using ExportSettingsPortFn = int (*)(
        void*, leonidaradio::settings::HudApplyPort*);
    using WaitDualWorkerFn = int (*)(void*, unsigned int, int*);
    using DestroyDualHolderFn = int (*)(void*);
    const auto create_session = reinterpret_cast<CreateSessionFn>(
        GetProcAddress(module, "coordinator_fixture_create_background_session"));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_session"));
    const auto start_dual_port = reinterpret_cast<StartDualPortFn>(
        GetProcAddress(module, "coordinator_fixture_start_dual_port"));
    const auto export_timeline_port =
        reinterpret_cast<ExportTimelinePortFn>(
            GetProcAddress(
                module,
                "coordinator_fixture_export_dual_timeline_port"));
    const auto export_settings_port = reinterpret_cast<ExportSettingsPortFn>(
        GetProcAddress(
            module,
            "coordinator_fixture_export_dual_settings_port"));
    const auto wait_dual_worker = reinterpret_cast<WaitDualWorkerFn>(
        GetProcAddress(module, "coordinator_fixture_wait_dual_port_worker"));
    const auto destroy_dual_holder =
        reinterpret_cast<DestroyDualHolderFn>(
            GetProcAddress(
                module,
                "coordinator_fixture_destroy_dual_port_holder"));
    CHECK(create_session != nullptr && destroy_session != nullptr);
    CHECK(start_dual_port != nullptr && export_timeline_port != nullptr &&
          export_settings_port != nullptr && wait_dual_worker != nullptr &&
          destroy_dual_holder != nullptr);

    void* session = create_session(host.hwnd(), fixture.font_path().c_str());
    CHECK(session != nullptr);
    void* holder = nullptr;
    int started = 0;
    CHECK(start_dual_port(session, &holder, &started) == 0);
    CHECK(started == 1);
    CHECK(holder != nullptr);
    destroy_session(session);
    session = nullptr;

    leonidaradio::timeline::TimelineScenePort timeline_source;
    leonidaradio::settings::HudApplyPort settings_source;
    CHECK(export_timeline_port(holder, &timeline_source) == 0);
    CHECK(export_settings_port(holder, &settings_source) == 0);
    CHECK(!timeline_port_is_empty(timeline_source));
    CHECK(!hud_apply_port_is_empty(settings_source));
    const HMODULE timeline_source_pin = timeline_source.module_pin.handle;
    const HMODULE settings_source_pin = settings_source.module_pin.handle;
    CHECK(timeline_source_pin != nullptr);
    CHECK(settings_source_pin != nullptr);

    leonidaradio::timeline::TimelineScenePort timeline_target(timeline_source);
    leonidaradio::settings::HudApplyPort settings_target(settings_source);
    CHECK(!timeline_port_is_empty(timeline_target));
    CHECK(!hud_apply_port_is_empty(settings_target));
    const HMODULE timeline_target_pin = timeline_target.module_pin.handle;
    const HMODULE settings_target_pin = settings_target.module_pin.handle;
    CHECK(timeline_target_pin != nullptr);
    CHECK(settings_target_pin != nullptr);

    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        GetModuleHandleW(nullptr),
        nullptr,
        "GetModuleHandleExW",
        reinterpret_cast<void*>(&hooked_pin_retain_get_module_handle_ex)));

    g_pin_retain_calls.store(0, std::memory_order_release);
    g_pin_retain_fail_at.store(1, std::memory_order_release);
    bool timeline_ctor_rejected = false;
    try {
        const leonidaradio::timeline::TimelineScenePort rejected(
            timeline_source);
        (void)rejected;
    } catch (const std::runtime_error&) {
        timeline_ctor_rejected = true;
    }
    CHECK(timeline_ctor_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(timeline_source.module_pin.handle == timeline_source_pin);
    CHECK(!timeline_port_is_empty(timeline_source));

    g_pin_retain_calls.store(0, std::memory_order_release);
    leonidaradio::timeline::TimelineScenePort empty_timeline_target;
    bool timeline_empty_assignment_rejected = false;
    try {
        empty_timeline_target = timeline_source;
    } catch (const std::runtime_error&) {
        timeline_empty_assignment_rejected = true;
    }
    CHECK(timeline_empty_assignment_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(timeline_port_is_empty(empty_timeline_target));

    g_pin_retain_calls.store(0, std::memory_order_release);
    bool timeline_target_assignment_rejected = false;
    try {
        timeline_target = timeline_source;
    } catch (const std::runtime_error&) {
        timeline_target_assignment_rejected = true;
    }
    CHECK(timeline_target_assignment_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(timeline_target.module_pin.handle == timeline_target_pin);
    CHECK(!timeline_port_is_empty(timeline_target));
    CHECK(timeline_source.module_pin.handle == timeline_source_pin);
    CHECK(!timeline_port_is_empty(timeline_source));

    g_pin_retain_calls.store(0, std::memory_order_release);
    bool settings_ctor_rejected = false;
    try {
        const leonidaradio::settings::HudApplyPort rejected(settings_source);
        (void)rejected;
    } catch (const std::runtime_error&) {
        settings_ctor_rejected = true;
    }
    CHECK(settings_ctor_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(settings_source.module_pin.handle == settings_source_pin);
    CHECK(!hud_apply_port_is_empty(settings_source));

    g_pin_retain_calls.store(0, std::memory_order_release);
    leonidaradio::settings::HudApplyPort empty_settings_target;
    bool settings_empty_assignment_rejected = false;
    try {
        empty_settings_target = settings_source;
    } catch (const std::runtime_error&) {
        settings_empty_assignment_rejected = true;
    }
    CHECK(settings_empty_assignment_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(hud_apply_port_is_empty(empty_settings_target));

    g_pin_retain_calls.store(0, std::memory_order_release);
    bool settings_target_assignment_rejected = false;
    try {
        settings_target = settings_source;
    } catch (const std::runtime_error&) {
        settings_target_assignment_rejected = true;
    }
    CHECK(settings_target_assignment_rejected);
    CHECK(g_pin_retain_calls.load(std::memory_order_acquire) == 1);
    CHECK(settings_target.module_pin.handle == settings_target_pin);
    CHECK(!hud_apply_port_is_empty(settings_target));
    CHECK(settings_source.module_pin.handle == settings_source_pin);
    CHECK(!hud_apply_port_is_empty(settings_source));

    g_pin_retain_fail_at.store(0, std::memory_order_release);
    {
        leonidaradio::timeline::TimelineScenePort copied(timeline_source);
        CHECK(!timeline_port_is_empty(copied));
        leonidaradio::timeline::TimelineScenePort assigned;
        assigned = timeline_source;
        CHECK(!timeline_port_is_empty(assigned));
        timeline_target = timeline_source;
        CHECK(!timeline_port_is_empty(timeline_target));
        leonidaradio::timeline::TimelineScenePort moved_constructed(
            std::move(assigned));
        CHECK(timeline_port_is_empty(assigned));
        CHECK(!timeline_port_is_empty(moved_constructed));
        leonidaradio::timeline::TimelineScenePort move_assigned;
        move_assigned = std::move(moved_constructed);
        CHECK(timeline_port_is_empty(moved_constructed));
        CHECK(!timeline_port_is_empty(move_assigned));
        move_assigned = {};
        CHECK(timeline_port_is_empty(move_assigned));
        copied = {};
        CHECK(timeline_port_is_empty(copied));
    }
    CHECK(GetModuleHandleW(dll_path.c_str()) != nullptr);

    {
        leonidaradio::settings::HudApplyPort copied(settings_source);
        CHECK(!hud_apply_port_is_empty(copied));
        leonidaradio::settings::HudApplyPort assigned;
        assigned = settings_source;
        CHECK(!hud_apply_port_is_empty(assigned));
        settings_target = settings_source;
        CHECK(!hud_apply_port_is_empty(settings_target));
        leonidaradio::settings::HudApplyPort moved_constructed(
            std::move(assigned));
        CHECK(hud_apply_port_is_empty(assigned));
        CHECK(!hud_apply_port_is_empty(moved_constructed));
        leonidaradio::settings::HudApplyPort move_assigned;
        move_assigned = std::move(moved_constructed);
        CHECK(hud_apply_port_is_empty(moved_constructed));
        CHECK(!hud_apply_port_is_empty(move_assigned));
        move_assigned = {};
        CHECK(hud_apply_port_is_empty(move_assigned));
        copied = {};
        CHECK(hud_apply_port_is_empty(copied));
    }
    CHECK(GetModuleHandleW(dll_path.c_str()) != nullptr);

    leonidaradio::settings::SettingsOptions controller_options;
    controller_options.config_path = fixture.config_path();
    controller_options.font_path = fixture.font_path();
    controller_options.owner_window = host.hwnd();
    controller_options.register_hotkey = false;
    controller_options.hold_module_reference = false;
    controller_options.hud_port = settings_source;
    CHECK(!hud_apply_port_is_empty(controller_options.hud_port));
    const HMODULE controller_options_pin =
        controller_options.hud_port.module_pin.handle;
    CHECK(controller_options_pin != nullptr);

    g_pin_retain_calls.store(0, std::memory_order_release);
    g_pin_retain_fail_at.store(1, std::memory_order_release);
    std::unique_ptr<leonidaradio::settings::SettingsController> controller;
    const bool settings_started =
        leonidaradio::settings::SettingsController::start(
            controller_options, controller);
    const int settings_start_retain_calls =
        g_pin_retain_calls.load(std::memory_order_acquire);
    g_pin_retain_fail_at.store(0, std::memory_order_release);
    hook.restore();
    if (controller != nullptr) {
        controller->request_stop();
        (void)controller->wait_until_exited(5000);
        controller.reset();
    }
    CHECK(settings_start_retain_calls == 1);
    CHECK(!settings_started);
    CHECK(controller == nullptr);
    CHECK(controller_options.hud_port.module_pin.handle ==
          controller_options_pin);
    CHECK(!hud_apply_port_is_empty(controller_options.hud_port));

    controller_options.hud_port = {};
    timeline_target = {};
    settings_target = {};
    empty_timeline_target = {};
    empty_settings_target = {};
    timeline_source = {};
    settings_source = {};
    int exited = 0;
    CHECK(wait_dual_worker(holder, 5000, &exited) == 0);
    CHECK(exited == 1);
    CHECK(destroy_dual_holder(holder) == 0);
    holder = nullptr;
    CHECK(FreeLibrary(module) != FALSE);
    CHECK(GetModuleHandleW(dll_path.c_str()) == nullptr);
}

void test_port_settings_teardown_unload(const std::string& dll_argument) {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    const fs::path dll_path = dll_argument.empty()
        ? current_executable().parent_path() / L"leonidaradio_coordinator_fixture.dll"
        : fs::path(std::wstring(dll_argument.begin(), dll_argument.end()));
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    using CreateSessionFn = void* (*)(HWND, const wchar_t*);
    using DestroySessionFn = void (*)(void*);
    using StartDualPortFn = int (*)(void*, void**, int*);
    using ExportTimelinePortFn = int (*)(
        void*, leonidaradio::timeline::TimelineScenePort*);
    using ExportSettingsPortFn = int (*)(
        void*, leonidaradio::settings::HudApplyPort*);
    using WaitDualWorkerFn = int (*)(void*, unsigned int, int*);
    using DestroyDualHolderFn = int (*)(void*);
    const auto create_session = reinterpret_cast<CreateSessionFn>(
        GetProcAddress(module, "coordinator_fixture_create_background_session"));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_session"));
    const auto start_dual_port = reinterpret_cast<StartDualPortFn>(
        GetProcAddress(module, "coordinator_fixture_start_dual_port"));
    const auto export_timeline_port =
        reinterpret_cast<ExportTimelinePortFn>(
            GetProcAddress(
                module,
                "coordinator_fixture_export_dual_timeline_port"));
    const auto export_settings_port = reinterpret_cast<ExportSettingsPortFn>(
        GetProcAddress(
            module,
            "coordinator_fixture_export_dual_settings_port"));
    const auto wait_dual_worker = reinterpret_cast<WaitDualWorkerFn>(
        GetProcAddress(module, "coordinator_fixture_wait_dual_port_worker"));
    const auto destroy_dual_holder =
        reinterpret_cast<DestroyDualHolderFn>(
            GetProcAddress(
                module,
                "coordinator_fixture_destroy_dual_port_holder"));
    CHECK(create_session != nullptr && destroy_session != nullptr);
    CHECK(start_dual_port != nullptr && export_timeline_port != nullptr &&
          export_settings_port != nullptr && wait_dual_worker != nullptr &&
          destroy_dual_holder != nullptr);

    void* session = create_session(host.hwnd(), fixture.font_path().c_str());
    CHECK(session != nullptr);
    void* holder = nullptr;
    int started = 0;
    CHECK(start_dual_port(session, &holder, &started) == 0);
    CHECK(started == 1);
    CHECK(holder != nullptr);

    destroy_session(session);
    session = nullptr;

    leonidaradio::timeline::TimelineScenePort companion_port;
    leonidaradio::settings::HudApplyPort caller_port;
    CHECK(export_timeline_port(holder, &companion_port) == 0);
    CHECK(export_settings_port(holder, &caller_port) == 0);
    CHECK(!timeline_port_is_empty(companion_port));
    CHECK(!hud_apply_port_is_empty(caller_port));
    companion_port = {};
    CHECK(timeline_port_is_empty(companion_port));

    g_lease_in_notify = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_lease_resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(g_lease_in_notify != nullptr && g_lease_resume != nullptr);
    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        module,
        "KERNEL32.dll",
        "WakeAllConditionVariable",
        reinterpret_cast<void*>(&hooked_lease_wake_all)));
    g_real_wake_all.store(
        reinterpret_cast<WakeAllConditionVariableFn>(hook.original()),
        std::memory_order_release);

    DWORD release_tid = 0;
    HANDLE release_thread = CreateThread(
        nullptr,
        0,
        [](LPVOID raw) -> DWORD {
            auto* port = static_cast<
                leonidaradio::settings::HudApplyPort*>(raw);
            *port = {};
            return 0;
        },
        &caller_port,
        CREATE_SUSPENDED,
        &release_tid);
    CHECK(release_thread != nullptr);
    g_lease_release_tid.store(release_tid, std::memory_order_release);
    ResumeThread(release_thread);

    CHECK(WaitForSingleObject(g_lease_in_notify, 5000) == WAIT_OBJECT_0);

    int worker_exited = 0;
    CHECK(wait_dual_worker(holder, 5000, &worker_exited) == 0);
    CHECK(worker_exited == 1);
    CHECK(destroy_dual_holder(holder) == 0);
    holder = nullptr;

    CHECK(FreeLibrary(module) != FALSE);
    module = nullptr;
    const bool mapped_while_port_thread_in_module =
        GetModuleHandleW(dll_path.c_str()) != nullptr;

    SetEvent(g_lease_resume);
    const DWORD thread_wait = WaitForSingleObject(release_thread, 5000);
    DWORD thread_exit = 999;
    if (thread_wait == WAIT_OBJECT_0) {
        GetExitCodeThread(release_thread, &thread_exit);
    }
    CloseHandle(release_thread);
    hook.restore();
    g_real_wake_all.store(nullptr, std::memory_order_release);
    g_lease_release_tid.store(0, std::memory_order_release);
    CloseHandle(g_lease_in_notify);
    CloseHandle(g_lease_resume);
    g_lease_in_notify = nullptr;
    g_lease_resume = nullptr;
    CHECK(thread_wait == WAIT_OBJECT_0);
    CHECK(thread_exit == 0);
    CHECK(mapped_while_port_thread_in_module);
    const ULONGLONG unload_deadline = GetTickCount64() + 5000;
    bool unloaded = false;
    while (GetTickCount64() < unload_deadline) {
        if (GetModuleHandleW(dll_path.c_str()) == nullptr) {
            unloaded = true;
            break;
        }
        Sleep(10);
    }
    CHECK(unloaded);
}

void test_slow_settings_stop() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    CHECK(wait_until([&]() {
        return captured_contains(logs, "event=settings result=ok state=running");
    }, 3000));

    g_settings_destroy_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_settings_destroy_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(g_settings_destroy_entered != nullptr && g_settings_destroy_release != nullptr);
    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        GetModuleHandleW(nullptr),
        "USER32.dll",
        "DestroyWindow",
        reinterpret_cast<void*>(&delayed_settings_destroy)));
    g_real_destroy_window.store(
        reinterpret_cast<RealDestroyWindow>(hook.original()),
        std::memory_order_release);
    g_block_settings_destroy.store(true, std::memory_order_release);

    const ULONGLONG stop_started = GetTickCount64();
    guard.coordinator->request_stop();
    CHECK(GetTickCount64() - stop_started < kStopCallbackBudgetMs);
    CHECK(WaitForSingleObject(g_settings_destroy_entered, 3000) == WAIT_OBJECT_0);

    const bool still_running = !guard.coordinator->wait_until_exited(kSlowSettingsBlockMs);
    SetEvent(g_settings_destroy_release);
    const bool exited_after_release = guard.coordinator->wait_until_exited(5000);
    hook.restore();
    g_real_destroy_window.store(nullptr, std::memory_order_release);
    CloseHandle(g_settings_destroy_entered);
    g_settings_destroy_entered = nullptr;
    CloseHandle(g_settings_destroy_release);
    g_settings_destroy_release = nullptr;

    CHECK(still_running);
    CHECK(exited_after_release);
}

void test_timeline_runtime_port() {
    require_desktop_environment();
    InstalledFixture fixture(-25);
    HostWindow host;
    OverlayFixture overlay = start_overlay(host, fixture.font_path());
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    CHECK(guard.coordinator->diagnostics().spacing_percent == -25);

    leonidaradio::timeline::TimelineScenePort scenes =
        guard.coordinator->timeline_port();
    CHECK(scenes.publish != nullptr);
    CHECK(scenes.observe != nullptr);
    leonidaradio::timeline::TimelineQueryPort query;
    query.query_at_seconds = [](
                                 const std::string& audio_id,
                                 double position_seconds) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "coordinator_audio" &&
            position_seconds >= 0.0 && position_seconds < 5.0) {
            result.cue = leonidaradio::resources::SubtitleCue{
                .audio_id = "coordinator_audio",
                .start_seconds = 0.0,
                .end_seconds = 5.0,
                .source_text = "The coast road is clear.",
                .translated_text = "TIMELINE RUNTIME CUE",
                .speaker = "host",
                .cue_id = "coordinator_cue_1",
                .source_rev = 1,
            };
        } else {
            result.error = leonidaradio::resources::ResourceError::query_failed;
        }
        return result;
    };
    const leonidaradio::resources::ExpectedIdentity expected{
        "coordinator_radio",
        "coordinator_rev",
    };
    const leonidaradio::hud::HudScene template_scene =
        timeline_scene(fixture.font_path(), L"TEMPLATE");
    const auto before = overlay.overlay->diagnostics();
    std::unique_ptr<leonidaradio::timeline::TimelineRuntime> runtime;
    CHECK(leonidaradio::timeline::TimelineRuntime::start(
              expected,
              std::move(query),
              std::move(scenes),
              template_scene,
              runtime) == leonidaradio::timeline::TimelineStartError::none);
    CHECK(runtime != nullptr);

    runtime->submit_playback(leonidaradio::timeline::PlaybackSnapshot{
        .audio_id = "coordinator_audio",
        .audio_revision = "coordinator_rev",
        .position_ms = 1000,
        .playing = true,
    });
    CHECK(runtime->wait_until_presented(5000));
    const auto status = runtime->status();
    CHECK(status.showing());
    CHECK(status.presentation_observed);
    CHECK(status.accepted_visible);
    CHECK(status.presented_visible);
    const auto scene = guard.coordinator->current_scene();
    CHECK(scene.spacing_percent == -25);
    CHECK(scene.lines.size() == 1);
    CHECK(scene.lines[0].text == L"TIMELINE RUNTIME CUE");
    CHECK(guard.coordinator->diagnostics().timeline_applied_count > 0);
    CHECK(wait_until([&]() {
        const auto current = overlay.overlay->diagnostics();
        return current.scene_revision > before.scene_revision &&
               current.draw_count > before.draw_count &&
               current.visible;
    }, 3000));

    auto settings_port = guard.coordinator->settings_port();
    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    state.han_spacing_percent = -30;
    leonidaradio::hud::HudScene applied_scene;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(applied_scene.spacing_percent == -30);
    CHECK(applied_scene.lines.size() == 1);
    CHECK(applied_scene.lines[0].text == L"TIMELINE RUNTIME CUE");
    CHECK(guard.coordinator->current_scene().spacing_percent == -30);
    settings_port = {};

    guard.coordinator->request_stop();
    CHECK(!guard.coordinator->wait_until_exited(300));
    runtime->request_stop();
    runtime.reset();
    CHECK(guard.coordinator->wait_until_exited(5000));
}

void test_timeline_cue_settings_lifetime() {
    require_desktop_environment();
    InstalledFixture fixture(-25);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);

    {
        LogCapture logs;
        CoordinatorGuard guard;
        guard.coordinator =
            std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
        CHECK(guard.coordinator->start(
            GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
        auto timeline_port = guard.coordinator->timeline_port();
        auto settings_port = guard.coordinator->settings_port();
        CHECK(static_cast<bool>(timeline_port.publish_cue));
        CHECK(static_cast<bool>(settings_port.apply));

        const leonidaradio::resources::SubtitleCue cue{
            "lifetime_audio",
            0.0,
            5.0,
            "Original line",
            "Translation line",
            "host",
            "lifetime_c001",
            1,
        };
        BorrowedCommitProbe probe;
        {
            const leonidaradio::hud::HudSceneCommitToken borrowed{
                &probe,
                &borrowed_commit_is_current,
            };
            CHECK(timeline_port.publish_cue(
                cue,
                leonidaradio::timeline::TimelineDisplayPolicy{},
                timeline_scene(fixture.font_path(), L"TEMPLATE"),
                borrowed));
        }
        probe.active.store(false, std::memory_order_release);

        leonidaradio::settings::SettingsState state =
            leonidaradio::settings::default_settings();
        state.han_spacing_percent = -30;
        state.bottom_caption_mode =
            leonidaradio::settings::CaptionMode::original;
        leonidaradio::hud::HudScene applied_scene;
        CHECK(settings_port.apply(state, applied_scene));
        CHECK(probe.calls_after_return.load(std::memory_order_acquire) == 0);
        CHECK(applied_scene.visible);
        CHECK(applied_scene.lines.size() == 1);
        CHECK(applied_scene.lines[0].text == L"Original line");

        leonidaradio::settings::SettingsState rejected_state = state;
        rejected_state.han_spacing_percent = -60;
        leonidaradio::hud::HudScene rejected_scene;
        CHECK(!settings_port.apply(rejected_state, rejected_scene));
        CHECK(guard.coordinator->current_scene().spacing_percent == -30);
        CHECK(guard.coordinator->current_scene().lines.size() == 1);
        CHECK(guard.coordinator->current_scene().lines[0].text ==
              L"Original line");
        CHECK(!settings_port.apply(rejected_state, rejected_scene));
        CHECK(guard.coordinator->current_scene().spacing_percent == -30);
        CHECK(probe.calls_after_return.load(std::memory_order_acquire) == 0);

        timeline_port = {};
        settings_port = {};
        guard.coordinator->request_stop();
        CHECK(guard.coordinator->wait_until_exited(5000));
        guard.coordinator.reset();
    }

    {
        LogCapture logs;
        CoordinatorGuard guard;
        guard.coordinator =
            std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
        CHECK(guard.coordinator->start(
            GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
        leonidaradio::timeline::TimelineScenePort scenes =
            guard.coordinator->timeline_port();
        CHECK(static_cast<bool>(scenes.publish_cue));

        struct QueryGate {
            std::mutex mutex;
            std::condition_variable changed;
            bool second_entered = false;
            bool release_second = false;
        };
        auto gate = std::make_shared<QueryGate>();
        leonidaradio::timeline::TimelineQueryPort query;
        query.query_at_seconds = [gate](
                                     const std::string& audio_id,
                                     double position_seconds) {
            leonidaradio::resources::QueryResult result;
            if (audio_id == "lifetime_a" &&
                position_seconds >= 0.0 && position_seconds < 10.0) {
                result.cue = leonidaradio::resources::SubtitleCue{
                    "lifetime_a",
                    0.0,
                    10.0,
                    "Runtime source",
                    "Runtime translation",
                    "host",
                    "lifetime_a_c001",
                    1,
                };
                return result;
            }
            if (audio_id == "lifetime_b") {
                std::unique_lock lock(gate->mutex);
                gate->second_entered = true;
                gate->changed.notify_all();
                gate->changed.wait(
                    lock, [gate]() { return gate->release_second; });
                result.error =
                    leonidaradio::resources::ResourceError::query_failed;
                return result;
            }
            result.error =
                leonidaradio::resources::ResourceError::query_failed;
            return result;
        };

        const leonidaradio::resources::ExpectedIdentity expected{
            "lifetime_radio",
            "lifetime_rev",
        };
        std::unique_ptr<leonidaradio::timeline::TimelineRuntime> runtime;
        CHECK(leonidaradio::timeline::TimelineRuntime::start(
                  expected,
                  std::move(query),
                  std::move(scenes),
                  timeline_scene(fixture.font_path(), L"TEMPLATE"),
                  runtime) == leonidaradio::timeline::TimelineStartError::none);
        CHECK(runtime != nullptr);

        runtime->submit_playback(
            leonidaradio::timeline::PlaybackSnapshot{
                "lifetime_a",
                "lifetime_rev",
                1000,
                true,
            });
        CHECK(runtime->wait_until_applied(5000));
        CHECK(runtime->status().cue_id == "lifetime_a_c001");
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        auto settings_port = guard.coordinator->settings_port();
        leonidaradio::settings::SettingsState state =
            leonidaradio::settings::default_settings();
        state.han_spacing_percent = -30;
        state.bottom_caption_mode =
            leonidaradio::settings::CaptionMode::original;
        leonidaradio::hud::HudScene applied_scene;
        CHECK(settings_port.apply(state, applied_scene));
        CHECK(applied_scene.visible);
        CHECK(applied_scene.lines.size() == 1);
        CHECK(applied_scene.lines[0].text == L"Runtime source");

        runtime->submit_playback(
            leonidaradio::timeline::PlaybackSnapshot{
                "lifetime_b",
                "lifetime_rev",
                1000,
                true,
            });
        {
            std::unique_lock lock(gate->mutex);
            CHECK(gate->changed.wait_for(
                lock,
                std::chrono::seconds(2),
                [gate]() { return gate->second_entered; }));
        }
        CHECK(wait_until([&]() {
            return !guard.coordinator->current_scene().visible;
        }, 3000));

        state.han_spacing_percent = -20;
        CHECK(settings_port.apply(state, applied_scene));
        CHECK(!applied_scene.visible);
        CHECK(applied_scene.lines.empty());
        CHECK(!guard.coordinator->current_scene().visible);

        {
            std::lock_guard lock(gate->mutex);
            gate->release_second = true;
        }
        gate->changed.notify_all();
        CHECK(runtime->wait_until_settled(5000));

        runtime->submit_playback(
            leonidaradio::timeline::PlaybackSnapshot{
                "lifetime_a",
                "lifetime_rev",
                1000,
                true,
            });
        CHECK(runtime->wait_until_applied(5000));
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        runtime->request_stop();
        CHECK(runtime->wait_until_stopped(5000));
        state.han_spacing_percent = -15;
        CHECK(settings_port.apply(state, applied_scene));
        CHECK(!applied_scene.visible);
        CHECK(applied_scene.lines.empty());

        runtime.reset();
        settings_port = {};
        guard.coordinator->request_stop();
        CHECK(guard.coordinator->wait_until_exited(5000));
    }
}

leonidaradio::resources::SubtitleCue policy_test_cue(
    const char* cue_id,
    const char* source,
    const char* translation) {
    return leonidaradio::resources::SubtitleCue{
        "policy_audio",
        0.0,
        5.0,
        source,
        translation,
        "host",
        cue_id,
        1,
    };
}

void test_caption_policy_startup_loaded() {
    require_desktop_environment();
    InstalledFixture fixture(-25, "original");
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    auto timeline_port = guard.coordinator->timeline_port();
    CHECK(static_cast<bool>(timeline_port.publish_cue));
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x5), &always_current};
    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_startup_c001", "Policy source", "Policy translation"),
        leonidaradio::timeline::TimelineDisplayPolicy{},
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    const auto scene = guard.coordinator->current_scene();
    CHECK(scene.visible);
    CHECK(scene.lines.size() == 1);
    CHECK(scene.lines[0].text == L"Policy source");
}

void test_caption_policy_future_cues() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    auto timeline_port = guard.coordinator->timeline_port();
    auto settings_port = guard.coordinator->settings_port();
    CHECK(static_cast<bool>(timeline_port.publish_cue));
    CHECK(static_cast<bool>(settings_port.apply));
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x6), &always_current};

    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_future_c001", "Policy source", "Policy translation"),
        leonidaradio::timeline::TimelineDisplayPolicy{},
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    CHECK(guard.coordinator->current_scene().visible);
    CHECK(guard.coordinator->current_scene().lines.size() == 1);
    CHECK(guard.coordinator->current_scene().lines[0].text ==
          L"Policy translation");

    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    state.bottom_caption_mode =
        leonidaradio::settings::CaptionMode::original;
    leonidaradio::hud::HudScene applied_scene;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(applied_scene.visible && applied_scene.lines.size() == 1);
    CHECK(applied_scene.lines[0].text == L"Policy source");

    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_future_c002", "Next source", "Next translation"),
        leonidaradio::timeline::TimelineDisplayPolicy{},
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    const auto next_scene = guard.coordinator->current_scene();
    CHECK(next_scene.visible);
    CHECK(next_scene.lines.size() == 1);
    CHECK(next_scene.lines[0].text == L"Next source");

    state.bottom_caption_mode =
        leonidaradio::settings::CaptionMode::bilingual;
    state.bilingual_order =
        leonidaradio::settings::BilingualOrder::original_first;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(applied_scene.visible && applied_scene.lines.size() == 2);
    CHECK(applied_scene.lines[0].text == L"Next source");
    CHECK(applied_scene.lines[1].text == L"Next translation");

    state.bottom_caption_mode =
        leonidaradio::settings::CaptionMode::translation;
    state.bilingual_order =
        leonidaradio::settings::BilingualOrder::translation_first;
    state.missing_translation_policy =
        leonidaradio::settings::MissingTranslationPolicy::hide;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_future_c003", "Missing source", ""),
        leonidaradio::timeline::TimelineDisplayPolicy{},
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    CHECK(!guard.coordinator->current_scene().visible);
}

void test_caption_policy_bottom_bilingual() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    auto timeline_port = guard.coordinator->timeline_port();
    auto settings_port = guard.coordinator->settings_port();
    CHECK(static_cast<bool>(timeline_port.publish_cue));
    CHECK(static_cast<bool>(settings_port.apply));
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x7), &always_current};

    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    state.bottom_caption_mode =
        leonidaradio::settings::CaptionMode::bilingual;
    state.lyrics_mode = leonidaradio::settings::CaptionMode::original;
    state.lyrics_mode_explicit = true;
    state.bilingual_order =
        leonidaradio::settings::BilingualOrder::translation_first;
    leonidaradio::hud::HudScene applied_scene;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_bottom_c001", "Bottom source", "Bottom translation"),
        leonidaradio::timeline::TimelineDisplayPolicy{},
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    const auto scene = guard.coordinator->current_scene();
    CHECK(scene.visible && scene.lines.size() == 2);
    CHECK(scene.lines[0].text == L"Bottom translation");
    CHECK(scene.lines[1].text == L"Bottom source");
}

void test_caption_policy_police_channel() {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start(
        GetModuleHandleW(nullptr), overlay.overlay, &capture_log, &logs));
    auto timeline_port = guard.coordinator->timeline_port();
    auto settings_port = guard.coordinator->settings_port();
    CHECK(static_cast<bool>(timeline_port.publish_cue));
    CHECK(static_cast<bool>(settings_port.apply));
    const leonidaradio::hud::HudSceneCommitToken commit{
        reinterpret_cast<const void*>(0x8), &always_current};
    leonidaradio::timeline::TimelineDisplayPolicy police_policy;
    police_policy.channel =
        leonidaradio::timeline::TimelineCaptionChannel::police;

    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_police_c001", "Police source", "Police translation"),
        police_policy,
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    CHECK(guard.coordinator->current_scene().visible);
    CHECK(guard.coordinator->current_scene().lines.size() == 1);
    CHECK(guard.coordinator->current_scene().lines[0].text ==
          L"Police translation");

    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    state.police_caption_mode =
        leonidaradio::settings::CaptionMode::bilingual;
    leonidaradio::hud::HudScene applied_scene;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(applied_scene.visible && applied_scene.lines.size() == 2);
    CHECK(applied_scene.lines[0].text == L"Police translation");
    CHECK(applied_scene.lines[1].text == L"Police source");

    CHECK(timeline_port.publish_cue(
        policy_test_cue("policy_police_c002", "Next police source", "Next police translation"),
        police_policy,
        timeline_scene(fixture.font_path(), L"TEMPLATE"),
        commit));
    const auto police_scene = guard.coordinator->current_scene();
    CHECK(police_scene.visible && police_scene.lines.size() == 2);
    CHECK(police_scene.lines[0].text == L"Next police translation");
    CHECK(police_scene.lines[1].text == L"Next police source");
}

void test_channel_language_resolution() {
    using leonidaradio::runtime::effective_caption_locale;
    using leonidaradio::settings::CaptionChannel;
    using leonidaradio::settings::ResourceSnapshot;
    using leonidaradio::settings::SettingsState;
    using leonidaradio::timeline::TimelineCaptionChannel;

    SettingsState state = leonidaradio::settings::default_settings();
    ResourceSnapshot resources;
    resources.availability = leonidaradio::settings::ResourceServiceAvailability::ready;
    resources.packs.push_back(
        {"zh-Hans", "1.4.2", L"pack-zh", 0, L"", L"", false, false, true});
    resources.packs.push_back(
        {"ru", "1.4.2", L"pack-ru", 0, L"", L"", false, false, true});
    resources.packs.push_back(
        {"en", "1.4.2", L"pack-en", 0, L"", L"", false, false, true});
    resources.selected_locale = "zh-Hans";
    resources.preferred_locale = "ru";

    state.channel_languages[static_cast<std::size_t>(CaptionChannel::radio)] =
        "zh-Hans";
    state.channel_languages[static_cast<std::size_t>(CaptionChannel::lyrics)] =
        "en";
    state.channel_languages[static_cast<std::size_t>(CaptionChannel::pedestrian)] =
        "ru";
    state.channel_languages[static_cast<std::size_t>(CaptionChannel::police)] =
        "ko";
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::bottom_caption, resources, "ru") ==
          "zh-Hans");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::radio, resources, "ru") ==
          "zh-Hans");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::lyrics, resources, "ru") == "en");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::pedestrian, resources, "ru") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::police, resources, "ru") == "ko");

    state.ui_language = leonidaradio::settings::UiLanguage::english;
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::lyrics, resources, "ru") == "en");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::pedestrian, resources, "ru") ==
          "ru");

    state.channel_languages = {};
    state.subtitle_language_manual = true;
    state.subtitle_language = "ru";
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::bottom_caption, resources, "en") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::lyrics, resources, "en") == "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::pedestrian, resources, "en") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::police, resources, "en") == "ru");

    state.channel_languages[static_cast<std::size_t>(CaptionChannel::police)] =
        "zh-Hans";
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::police, resources, "en") ==
          "zh-Hans");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::pedestrian, resources, "en") ==
          "ru");

    state.channel_languages = {};
    state.subtitle_language_manual = false;
    state.subtitle_language.clear();
    resources.preferred_locale = "ru";
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "ru") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::bottom_caption, resources, "ru") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::lyrics, resources, "ru") == "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::pedestrian, resources, "ru") ==
          "ru");
    CHECK(effective_caption_locale(
              state, TimelineCaptionChannel::police, resources, "ru") == "ru");

    resources.selected_locale = "zh-Hans";
    resources.preferred_locale = "ko";
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "ko") ==
          "en");
    resources.packs.clear();
    resources.packs.push_back(
        {"ru", "1.4.2", L"pack-ru", 0, L"", L"", false, false, true});
    resources.packs.push_back(
        {"es-419", "1.4.2", L"pack-es", 0, L"", L"", false, false, false});
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "es-419")
              .empty());
    resources.packs.push_back(
        {"en", "1.4.2", L"pack-en", 0, L"", L"", false, false, false});
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "es-419")
              .empty());
    resources.packs.push_back(
        {"en", "1.4.2", L"pack-en-selectable", 0, L"", L"", false, false, true});
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "es-419") ==
          "en");
    CHECK(leonidaradio::runtime::installed_caption_locales(resources)
              .size() == 2);

    resources.availability =
        leonidaradio::settings::ResourceServiceAvailability::failed;
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "ko") ==
          "");
    resources.availability =
        leonidaradio::settings::ResourceServiceAvailability::ready;
    resources.packs.clear();
    resources.packs.push_back(
        {"zh-Hans", "1.4.2", L"pack-zh", 0, L"", L"", false, false, true});
    CHECK(leonidaradio::runtime::auto_global_caption_locale(resources, "ru")
              .empty());
}

void test_locale_caption_query_switch() {
    require_desktop_environment();
    LocaleCaptionPackFixture packs;
    InstalledFixture fixture(-40);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start_with_production_resources(
        GetModuleHandleW(nullptr),
        overlay.overlay,
        &capture_log,
        &logs));
    CHECK(guard.coordinator->wait_until_ready(30000));

    const auto request_and_wait = [&](const fs::path& directory,
                                      std::size_t expected_packs) {
        CHECK(guard.coordinator->request_resource(
            leonidaradio::settings::ResourceRequest{
                leonidaradio::settings::ResourceRequestKind::select_directory,
                directory.wstring(),
                "",
            }));
        CHECK(wait_until([&]() {
            const auto snapshot =
                guard.coordinator->resource_snapshot();
            return !snapshot.task.running &&
                   snapshot.packs.size() == expected_packs;
        }, 15000));
    };
    request_and_wait(packs.zh_hans(), 1);
    request_and_wait(packs.russian(), 2);

    const auto resources = guard.coordinator->resource_snapshot();
    CHECK(resources.availability ==
          leonidaradio::settings::ResourceServiceAvailability::ready);
    CHECK(resources.selected_locale.has_value() &&
          *resources.selected_locale == "ru");

    using leonidaradio::resources::ManagerError;
    using leonidaradio::settings::CaptionChannel;
    using leonidaradio::timeline::TimelineCaptionChannel;
    using leonidaradio::timeline::TimelineDisplayPolicy;

    leonidaradio::resources::QueryResult zh_direct;
    CHECK(guard.coordinator->query_at_time_by_locale(
              "zh-Hans", "radio", "fictional_demo_radio_01", 1.0,
              zh_direct) == ManagerError::none);
    CHECK(zh_direct.ok() &&
          zh_direct.cue->cue_id == "demo_radio_01_c001" &&
          zh_direct.cue->translated_text == "ZH-CURRENT-01");
    leonidaradio::resources::QueryResult ru_direct;
    CHECK(guard.coordinator->query_at_time_by_locale(
              "ru", "radio", "fictional_demo_radio_01", 1.0,
              ru_direct) == ManagerError::none);
    CHECK(ru_direct.ok() &&
          ru_direct.cue->cue_id == "demo_radio_01_c001" &&
          ru_direct.cue->translated_text == "RU-CURRENT-01");
    leonidaradio::resources::QueryResult missing_cue;
    CHECK(guard.coordinator->query_by_cue_id_by_locale(
              "zh-Hans", "radio", "fictional_demo_radio_01",
              "missing_cue", missing_cue) == ManagerError::none);
    CHECK(!missing_cue.ok());
    const leonidaradio::runtime::QueryDiagnostics query_diagnostics =
        guard.coordinator->query_diagnostics();
    CHECK(query_diagnostics.query_count == 3);
    CHECK(query_diagnostics.hit_count == 2);
    CHECK(query_diagnostics.last_latency_ms >= 0.0);
    CHECK(query_diagnostics.average_latency_ms >= 0.0);
    CHECK(
        query_diagnostics.max_latency_ms >=
        query_diagnostics.average_latency_ms);

    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    state.subtitle_language_manual = true;
    state.subtitle_language = "zh-Hans";
    state.channel_languages[static_cast<std::size_t>(
        CaptionChannel::lyrics)] = "ru";
    state.channel_languages[static_cast<std::size_t>(
        CaptionChannel::pedestrian)] = "zh-Hans";
    state.channel_languages[static_cast<std::size_t>(
        CaptionChannel::police)] = "zh-Hans";
    auto settings_port = guard.coordinator->settings_port();
    leonidaradio::hud::HudScene applied_scene;
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::lyrics) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::pedestrian) == "zh-Hans");

    struct StaleQueryGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool block_next_zh = false;
        bool zh_entered = false;
        bool release_zh = false;
        bool zh_finished = false;
        std::uint64_t ru_completed = 0;
    };
    auto gate = std::make_shared<StaleQueryGate>();

    auto scenes = guard.coordinator->timeline_port();
    auto query = guard.coordinator->timeline_query_port();
    CHECK(static_cast<bool>(scenes.publish));
    CHECK(static_cast<bool>(query.query_at_seconds_for_policy));
    const auto query_route =
        [&](TimelineCaptionChannel channel, const char* locale,
            const char* expected_translation) {
            TimelineDisplayPolicy route_policy;
            route_policy.channel = channel;
            route_policy.locale = locale;
            leonidaradio::resources::QueryResult result =
                query.query_at_seconds_for_policy(
                    "radio", "fictional_demo_radio_01", 1.0,
                    route_policy);
            CHECK(result.ok() &&
                  result.cue->cue_id == "demo_radio_01_c001" &&
                  result.cue->translated_text == expected_translation);
        };
    query_route(
        TimelineCaptionChannel::bottom_caption, "zh-Hans",
        "ZH-CURRENT-01");
    query_route(TimelineCaptionChannel::police, "zh-Hans", "ZH-CURRENT-01");
    query_route(TimelineCaptionChannel::lyrics, "ru", "RU-CURRENT-01");
    query_route(
        TimelineCaptionChannel::pedestrian, "zh-Hans",
        "ZH-CURRENT-01");
    const leonidaradio::runtime::QueryDiagnostics routed_diagnostics =
        guard.coordinator->query_diagnostics();
    CHECK(routed_diagnostics.query_count == 7);
    CHECK(routed_diagnostics.hit_count == 6);
    auto delegate_query = query.query_at_seconds_for_policy;
    query.query_at_seconds_for_policy =
        [gate, delegate_query = std::move(delegate_query)](
            const std::string& resource_id,
            const std::string& audio_id,
            double position_seconds,
            const TimelineDisplayPolicy& policy) mutable {
            bool block_zh = false;
            {
                std::lock_guard lock(gate->mutex);
                if (gate->block_next_zh &&
                    policy.locale == "zh-Hans") {
                    gate->block_next_zh = false;
                    gate->zh_entered = true;
                    block_zh = true;
                    gate->changed.notify_all();
                }
            }
            leonidaradio::resources::QueryResult result = delegate_query(
                resource_id, audio_id, position_seconds, policy);
            if (block_zh) {
                std::unique_lock lock(gate->mutex);
                gate->changed.wait(lock, [gate]() {
                    return gate->release_zh;
                });
                gate->zh_finished = true;
                gate->changed.notify_all();
            }
            if (policy.locale == "ru") {
                std::lock_guard lock(gate->mutex);
                ++gate->ru_completed;
                gate->changed.notify_all();
            }
            return result;
        };
    const leonidaradio::resources::ExpectedIdentity expected{
        "radio",
        kOfficialRadioAudioRevision,
    };
    std::unique_ptr<leonidaradio::timeline::TimelineRuntime> runtime;
    CHECK(leonidaradio::timeline::TimelineRuntime::start(
              expected,
              std::move(query),
              std::move(scenes),
              timeline_scene(fixture.font_path(), L"TEMPLATE"),
              runtime) ==
          leonidaradio::timeline::TimelineStartError::none);
    CHECK(runtime != nullptr);

    TimelineDisplayPolicy policy;
    policy.channel = TimelineCaptionChannel::bottom_caption;
    policy.locale =
        guard.coordinator->active_caption_locale(policy.channel);
    CHECK(policy.locale == "zh-Hans");
    CHECK(runtime->set_display_policy(policy));
    runtime->submit_playback(leonidaradio::timeline::PlaybackSnapshot{
        .audio_id = "fictional_demo_radio_01",
        .audio_revision = kOfficialRadioAudioRevision,
        .position_ms = 1000,
        .playing = true,
    });
    CHECK(runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"ZH-CURRENT-01";
    }, 3000));

    state.subtitle_language = "ru";
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::lyrics) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::pedestrian) == "zh-Hans");
    leonidaradio::resources::QueryResult police_direct;
    CHECK(guard.coordinator->query_at_time_by_locale(
              guard.coordinator->active_caption_locale(
                  TimelineCaptionChannel::police),
              "radio", "fictional_demo_radio_01", 1.0,
              police_direct) == ManagerError::none);
    CHECK(police_direct.ok() &&
          police_direct.cue->translated_text == "ZH-CURRENT-01");

    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-CURRENT-01";
    }, 3000));

    runtime->submit_playback(leonidaradio::timeline::PlaybackSnapshot{
        .audio_id = "fictional_demo_radio_01",
        .audio_revision = kOfficialRadioAudioRevision,
        .position_ms = 3000,
        .playing = true,
    });
    CHECK(runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-NEXT-02";
    }, 3000));

    {
        std::lock_guard lock(gate->mutex);
        gate->block_next_zh = true;
        gate->zh_entered = false;
        gate->release_zh = false;
        gate->zh_finished = false;
    }
    state.subtitle_language = "zh-Hans";
    CHECK(settings_port.apply(state, applied_scene));
    {
        std::unique_lock lock(gate->mutex);
        CHECK(gate->changed.wait_for(
            lock, std::chrono::seconds(3),
            [gate]() { return gate->zh_entered; }));
    }

    const std::uint64_t applied_before_ru =
        guard.coordinator->diagnostics().timeline_applied_count;
    state.subtitle_language = "ru";
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(wait_until([&]() {
        return guard.coordinator->diagnostics().timeline_applied_count >
               applied_before_ru;
    }, 3000));
    const std::uint64_t applied_after_ru =
        guard.coordinator->diagnostics().timeline_applied_count;

    {
        std::lock_guard lock(gate->mutex);
        gate->release_zh = true;
        gate->changed.notify_all();
    }
    {
        std::unique_lock lock(gate->mutex);
        CHECK(gate->changed.wait_for(
            lock, std::chrono::seconds(3),
            [gate]() { return gate->zh_finished; }));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(guard.coordinator->diagnostics().timeline_applied_count ==
          applied_after_ru);
    const auto after_stale = guard.coordinator->current_scene();
    CHECK(after_stale.visible && after_stale.lines.size() == 1 &&
          after_stale.lines.front().text == L"RU-NEXT-02");

    runtime->request_stop();
    (void)runtime->wait_until_stopped(5000);
    runtime.reset();

    state.subtitle_language = "zh-Hans";
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "zh-Hans");

    auto police_scenes = guard.coordinator->timeline_port();
    auto police_query = guard.coordinator->timeline_query_port();
    std::unique_ptr<leonidaradio::timeline::TimelineRuntime>
        police_runtime;
    CHECK(leonidaradio::timeline::TimelineRuntime::start(
              expected,
              std::move(police_query),
              std::move(police_scenes),
              timeline_scene(fixture.font_path(), L"TEMPLATE"),
              police_runtime) ==
          leonidaradio::timeline::TimelineStartError::none);
    CHECK(police_runtime != nullptr);
    TimelineDisplayPolicy police_policy;
    police_policy.channel = TimelineCaptionChannel::police;
    police_policy.locale =
        guard.coordinator->active_caption_locale(police_policy.channel);
    CHECK(police_policy.locale == "zh-Hans");
    CHECK(police_runtime->set_display_policy(police_policy));
    police_runtime->submit_playback(
        leonidaradio::timeline::PlaybackSnapshot{
            .audio_id = "fictional_demo_radio_01",
            .audio_revision = kOfficialRadioAudioRevision,
            .position_ms = 1000,
            .playing = true,
        });
    CHECK(police_runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"ZH-CURRENT-01";
    }, 3000));

    state.channel_languages[static_cast<std::size_t>(
        CaptionChannel::police)] = "ru";
    CHECK(settings_port.apply(state, applied_scene));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::pedestrian) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::lyrics) == "ru");
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-CURRENT-01";
    }, 3000));
    police_runtime->submit_playback(
        leonidaradio::timeline::PlaybackSnapshot{
            .audio_id = "fictional_demo_radio_01",
            .audio_revision = kOfficialRadioAudioRevision,
            .position_ms = 3000,
            .playing = true,
        });
    CHECK(police_runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-NEXT-02";
    }, 3000));

    police_runtime->request_stop();
    (void)police_runtime->wait_until_stopped(5000);
    police_runtime.reset();
    state.channel_languages[static_cast<std::size_t>(
        CaptionChannel::pedestrian)] = "ru";
    CHECK(settings_port.apply(state, applied_scene));
    settings_port = {};
    guard.coordinator->request_stop();
    CHECK(guard.coordinator->wait_until_exited(5000));
}

void test_settings_controller_locale_refresh() {
    require_desktop_environment();
    LocaleCaptionPackFixture packs;
    InstalledFixture fixture(-40);
    HostWindow host(true);
    OverlayFixture overlay = start_overlay(host, fixture.font_path(), true);
    LogCapture logs;
    CoordinatorGuard guard;
    guard.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(guard.coordinator->start_with_production_resources(
        GetModuleHandleW(nullptr),
        overlay.overlay,
        &capture_log,
        &logs));
    CHECK(guard.coordinator->wait_until_ready(30000));

    std::shared_ptr<leonidaradio::settings::SettingsController> controller =
        guard.coordinator->settings_controller().lock();
    CHECK(controller != nullptr);
    if (controller == nullptr) {
        return;
    }
    const auto request_and_wait = [&](const fs::path& directory,
                                      std::size_t expected_packs) {
        CHECK(guard.coordinator->request_resource(
            leonidaradio::settings::ResourceRequest{
                leonidaradio::settings::ResourceRequestKind::select_directory,
                directory.wstring(),
                "",
            }));
        CHECK(wait_until([&]() {
            const auto service =
                guard.coordinator->resource_snapshot();
            const auto settings = controller->resource_snapshot();
            return !service.task.running &&
                   service.packs.size() == expected_packs &&
                   settings.packs.size() == expected_packs;
        }, 15000));
    };
    request_and_wait(packs.zh_hans(), 1);
    request_and_wait(packs.russian(), 2);

    using leonidaradio::settings::CaptionChannel;
    using leonidaradio::timeline::TimelineCaptionChannel;
    using leonidaradio::timeline::TimelineDisplayPolicy;
    CHECK(controller->set_global_subtitle_language("zh-Hans"));
    CHECK(controller->set_channel_language(
        CaptionChannel::police, "zh-Hans"));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "zh-Hans");

    auto scenes = guard.coordinator->timeline_port();
    auto query = guard.coordinator->timeline_query_port();
    const leonidaradio::resources::ExpectedIdentity expected{
        "radio",
        kOfficialRadioAudioRevision,
    };
    std::unique_ptr<leonidaradio::timeline::TimelineRuntime> runtime;
    CHECK(leonidaradio::timeline::TimelineRuntime::start(
              expected,
              std::move(query),
              std::move(scenes),
              timeline_scene(fixture.font_path(), L"TEMPLATE"),
              runtime) ==
          leonidaradio::timeline::TimelineStartError::none);
    CHECK(runtime != nullptr);
    if (runtime == nullptr) {
        return;
    }

    TimelineDisplayPolicy policy;
    policy.channel = TimelineCaptionChannel::bottom_caption;
    policy.locale =
        guard.coordinator->active_caption_locale(policy.channel);
    CHECK(policy.locale == "zh-Hans");
    CHECK(runtime->set_display_policy(policy));
    runtime->submit_playback(leonidaradio::timeline::PlaybackSnapshot{
        .audio_id = "fictional_demo_radio_01",
        .audio_revision = kOfficialRadioAudioRevision,
        .position_ms = 1000,
        .playing = true,
    });
    CHECK(runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"ZH-CURRENT-01";
    }, 3000));

    CHECK(controller->set_global_subtitle_language("ru"));
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::bottom_caption) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::police) == "zh-Hans");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::lyrics) == "ru");
    CHECK(guard.coordinator->active_caption_locale(
              TimelineCaptionChannel::pedestrian) == "ru");
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-CURRENT-01";
    }, 3000));

    runtime->submit_playback(leonidaradio::timeline::PlaybackSnapshot{
        .audio_id = "fictional_demo_radio_01",
        .audio_revision = kOfficialRadioAudioRevision,
        .position_ms = 3000,
        .playing = true,
    });
    CHECK(runtime->wait_until_applied(5000));
    CHECK(wait_until([&]() {
        const auto scene = guard.coordinator->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines.front().text == L"RU-NEXT-02";
    }, 3000));

    runtime->request_stop();
    (void)runtime->wait_until_stopped(5000);
    runtime.reset();
    controller.reset();
    guard.coordinator->request_stop();
    CHECK(guard.coordinator->wait_until_exited(5000));
}

void test_start_failure_cleanup(const std::string& dll_argument) {
    require_desktop_environment();
    InstalledFixture fixture(-40);
    HostWindow host;
    const fs::path dll_path = dll_argument.empty()
        ? current_executable().parent_path() / L"leonidaradio_coordinator_fixture.dll"
        : fs::path(std::wstring(dll_argument.begin(), dll_argument.end()));
    HMODULE module = LoadLibraryW(dll_path.c_str());
    CHECK(module != nullptr);
    using CreateSessionFn = void* (*)(HWND, const wchar_t*);
    using DestroySessionFn = void (*)(void*);
    using ProbeStartFn = int (*)(void*, int, int*, int*);
    const auto create_session = reinterpret_cast<CreateSessionFn>(
        GetProcAddress(module, "coordinator_fixture_create_session"));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(
        GetProcAddress(module, "coordinator_fixture_destroy_session"));
    const auto probe_start = reinterpret_cast<ProbeStartFn>(
        GetProcAddress(module, "coordinator_fixture_probe_start"));
    CHECK(create_session != nullptr);
    CHECK(destroy_session != nullptr);
    CHECK(probe_start != nullptr);

    void* session = create_session(host.hwnd(), fixture.font_path().c_str());
    CHECK(session != nullptr);
    int baseline_started = 0;
    int baseline_exited = 0;
    CHECK(probe_start(session, 0, &baseline_started, &baseline_exited) == 0);
    CHECK(baseline_started == 1);
    CHECK(baseline_exited == 1);

    DWORD handles_before = 0;
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles_before) != FALSE);
    for (int mode = 1; mode <= 4; ++mode) {
        int started = 0;
        int exited = 0;
        CHECK(probe_start(session, mode, &started, &exited) == 0);
        CHECK(started == 0);
        CHECK(exited == 1);
    }
    CHECK(FindWindowW(L"LeonidaRadioNativeSettings", nullptr) == nullptr);
    DWORD handles_after = 0;
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles_after) != FALSE);
    destroy_session(session);
    CHECK(FreeLibrary(module) != FALSE);
    CHECK(GetModuleHandleW(dll_path.c_str()) == nullptr);
    CHECK(handles_after <= handles_before + 2);
}

void test_timeline_query_port_pin_destruction_order() {
    HMODULE version_module = LoadLibraryW(L"version.dll");
    CHECK(version_module != nullptr);
    if (version_module == nullptr) {
        return;
    }

    struct ModuleLifetimeProbe {
        std::atomic<bool>* destroyed_before_unload = nullptr;

        ~ModuleLifetimeProbe() noexcept {
            destroyed_before_unload->store(
                GetModuleHandleW(L"version.dll") != nullptr,
                std::memory_order_release);
        }
    };

    std::atomic<bool> callback_destroyed_with_module_loaded{false};
    {
        leonidaradio::timeline::TimelineQueryPort port;
        port.module_pin =
            leonidaradio::hud::detail::PortModulePin(version_module);
        auto probe = std::make_shared<ModuleLifetimeProbe>();
        probe->destroyed_before_unload =
            &callback_destroyed_with_module_loaded;
        port.query_at_seconds =
            [probe = std::move(probe)](
                const std::string&, double) {
                (void)probe;
                return leonidaradio::resources::QueryResult{};
            };
    }

    CHECK(callback_destroyed_with_module_loaded.load(
        std::memory_order_acquire));
    CHECK(GetModuleHandleW(L"version.dll") == nullptr);
}

}  // namespace

// 生产首选 locale 必须来自实际已存设置或系统 locale，
// 并且只映射到官方语言包真实使用的 locale，不虚构英文包。
void test_preferred_locale_selection() {
    using leonidaradio::runtime::preferred_locale_from_locale_name;
    using leonidaradio::runtime::preferred_locale_from_system;

    CHECK(preferred_locale_from_locale_name(L"zh-CN") == "zh-Hans");
    CHECK(preferred_locale_from_locale_name(L"zh-Hans-CN") == "zh-Hans");
    // 显式 script 必须优先于地区段：这两条是与实现无关的固定字面。
    CHECK(preferred_locale_from_locale_name(L"zh-Hant-CN") == "zh-Hant");
    CHECK(preferred_locale_from_locale_name(L"zh-Hans-TW") == "zh-Hans");
    // 只给 script 的字面同样固定，避免把 script 判定藏进地区分支。
    CHECK(preferred_locale_from_locale_name(L"zh-Hant") == "zh-Hant");
    CHECK(preferred_locale_from_locale_name(L"zh-Hans") == "zh-Hans");
    CHECK(preferred_locale_from_locale_name(L"zh-SG") == "zh-Hans");
    CHECK(preferred_locale_from_locale_name(L"zh-TW") == "zh-Hant");
    CHECK(preferred_locale_from_locale_name(L"zh-Hant-HK") == "zh-Hant");
    CHECK(preferred_locale_from_locale_name(L"zh-Hant-MO") == "zh-Hant");
    CHECK(preferred_locale_from_locale_name(L"ko-KR") == "ko");
    CHECK(preferred_locale_from_locale_name(L"ru-RU") == "ru");
    CHECK(preferred_locale_from_locale_name(L"ja-JP") == "ja");
    CHECK(preferred_locale_from_locale_name(L"es-419") == "es-419");
    CHECK(preferred_locale_from_locale_name(L"en-US") == "en");
    CHECK(preferred_locale_from_locale_name(L"zz-ZZ") == "zz");
    CHECK(preferred_locale_from_locale_name(L"").empty());

    // 系统 locale 取不到时不得编造 locale；具体包选择由公开资源快照决定。
    const std::string system_locale = preferred_locale_from_system();
    CHECK(system_locale.empty() ||
          std::all_of(
              system_locale.begin(), system_locale.end(),
              [](char character) {
                  return (character >= 'a' && character <= 'z') ||
                         (character >= 'A' && character <= 'Z') ||
                         (character >= '0' && character <= '9') ||
                         character == '-';
              }));

    leonidaradio::settings::ResourceSnapshot resources;
    resources.availability =
        leonidaradio::settings::ResourceServiceAvailability::ready;
    resources.selected_locale = "es-419";
    resources.preferred_locale =
        preferred_locale_from_locale_name(L"ja-JP");
    resources.packs.push_back(
        {"ja", "1.4.2", L"pack-ja", 0, L"", L"", false, false, true});
    resources.packs.push_back(
        {"es-419", "1.4.2", L"pack-es", 0, L"", L"", false, false, true});
    resources.packs.push_back(
        {"en", "1.4.2", L"pack-en", 0, L"", L"", false, false, true});

    using leonidaradio::runtime::auto_global_caption_locale;
    using leonidaradio::runtime::effective_caption_locale;
    CHECK(resources.preferred_locale == "ja");
    CHECK(auto_global_caption_locale(
              resources, resources.preferred_locale) == "ja");
    CHECK(auto_global_caption_locale(resources, "ja-JP") == "ja");
    CHECK(auto_global_caption_locale(resources, "es-419") == "es-419");
    resources.preferred_locale =
        preferred_locale_from_locale_name(L"zz-ZZ");
    CHECK(resources.preferred_locale == "zz");
    CHECK(auto_global_caption_locale(
              resources, resources.preferred_locale) == "en");
    leonidaradio::settings::SettingsState state =
        leonidaradio::settings::default_settings();
    CHECK(effective_caption_locale(
              state,
              leonidaradio::timeline::TimelineCaptionChannel::bottom_caption,
              resources, "ja") == "ja");

    resources.packs.erase(
        std::remove_if(
            resources.packs.begin(), resources.packs.end(),
            [](const leonidaradio::settings::ResourcePackSnapshot& pack) {
                return pack.locale == "en";
            }),
        resources.packs.end());
    CHECK(auto_global_caption_locale(
              resources, resources.preferred_locale).empty());
}

// 引导可见性按确认后的 missing/failed 与可用选择判断，不能用 packs.empty
// 代替；失效占位留在快照中时仍应显示四入口，已有有效选择则不误报缺库。
void test_resource_guidance_semantics() {
    using leonidaradio::settings::detail::resource_guidance_active;
    using leonidaradio::settings::detail::resource_guidance_card_visible;
    using leonidaradio::settings::detail::resource_ui_text;
    using leonidaradio::settings::ResourceDiscoveryStage;
    using leonidaradio::settings::ResourcePackSnapshot;
    using leonidaradio::settings::ResourceServiceAvailability;
    using leonidaradio::settings::ResourceSnapshot;
    using leonidaradio::settings::UiLanguage;

    ResourceSnapshot placeholder_missing;
    placeholder_missing.availability = ResourceServiceAvailability::ready;
    placeholder_missing.discovery_completed = true;
    placeholder_missing.discovery.stage = ResourceDiscoveryStage::missing;
    placeholder_missing.guidance.download_url =
        L"https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.4.2";
    placeholder_missing.guidance.allow_select_directory = true;
    placeholder_missing.guidance.allow_offline_import = true;
    placeholder_missing.guidance.allow_later = true;
    placeholder_missing.packs.push_back(ResourcePackSnapshot{
        .locale = "",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\missing-placeholder",
    });
    CHECK(!placeholder_missing.packs.empty());
    CHECK(resource_guidance_card_visible(placeholder_missing));
    CHECK(resource_guidance_active(placeholder_missing, false));
    CHECK(!resource_guidance_active(placeholder_missing, true));
    for (const UiLanguage language :
         {UiLanguage::simplify_chinese,
          UiLanguage::traditional_chinese,
          UiLanguage::english}) {
        const auto text = resource_ui_text(language);
        CHECK(text.guidance_actions.size() == 4);
        for (const auto action : text.guidance_actions) {
            CHECK(!action.empty());
        }
    }

    ResourceSnapshot failed_without_selection = placeholder_missing;
    failed_without_selection.availability =
        ResourceServiceAvailability::failed;
    CHECK(resource_guidance_card_visible(failed_without_selection));

    ResourceSnapshot failed_with_valid_selection = failed_without_selection;
    failed_with_valid_selection.selected_locale = "zh-Hans";
    failed_with_valid_selection.packs.push_back(ResourcePackSnapshot{
        .locale = "zh-Hans",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-Hans",
        .selected = true,
    });
    CHECK(!resource_guidance_card_visible(failed_with_valid_selection));

    ResourceSnapshot completed_with_selection = failed_with_valid_selection;
    completed_with_selection.availability =
        ResourceServiceAvailability::ready;
    completed_with_selection.discovery.stage =
        ResourceDiscoveryStage::completed;
    CHECK(!resource_guidance_card_visible(completed_with_selection));

    ResourceSnapshot pending = placeholder_missing;
    pending.discovery_completed = false;
    pending.discovery.stage = ResourceDiscoveryStage::pending;
    CHECK(!resource_guidance_card_visible(pending));

    ResourceSnapshot unavailable;
    unavailable.availability = ResourceServiceAvailability::unavailable;
    CHECK(!resource_guidance_card_visible(unavailable));
}

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
#endif
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::set_terminate([]() noexcept {
        constexpr char message[] = "FAIL: terminate: unhandled exception\n";
        (void)std::fwrite(message, 1, sizeof(message) - 1, stderr);
        std::_Exit(3);
    });
    const std::string scenario = argc >= 2 ? argv[1] : "initial-loaded-settings";
    const std::string dll_argument = argc >= 3 ? argv[2] : "";
    try {
        if (scenario == "initial-loaded-settings") {
            test_initial_loaded_settings();
        } else if (scenario == "initial-apply-rejected") {
            test_initial_apply_rejected();
        } else if (scenario == "stale-scene-observation") {
            test_stale_scene_observation();
        } else if (scenario == "settings-transaction-retry") {
            test_settings_transaction_and_real_controller();
        } else if (scenario == "controller-retry-after-failure") {
            test_controller_same_value_retry_after_failure();
        } else if (scenario == "late-port-release") {
            test_late_port_release();
        } else if (scenario == "late-port-module-pin") {
            test_late_port_module_pin(dll_argument);
        } else if (scenario == "port-teardown-unload") {
            test_port_teardown_unload(dll_argument);
        } else if (scenario == "port-settings-teardown-unload") {
            test_port_settings_teardown_unload(dll_argument);
        } else if (scenario == "port-copy-pin-retain-failure") {
            test_port_copy_pin_retain_failure(dll_argument);
        } else if (scenario == "slow-settings-stop") {
            test_slow_settings_stop();
        } else if (scenario == "timeline-runtime-port") {
            test_timeline_runtime_port();
        } else if (scenario == "timeline-cue-settings-lifetime") {
            test_timeline_cue_settings_lifetime();
        } else if (scenario == "caption-policy-startup-loaded") {
            test_caption_policy_startup_loaded();
        } else if (scenario == "caption-policy-future-cues") {
            test_caption_policy_future_cues();
        } else if (scenario == "caption-policy-bottom-bilingual") {
            test_caption_policy_bottom_bilingual();
        } else if (scenario == "caption-policy-police-channel") {
            test_caption_policy_police_channel();
        } else if (scenario == "channel-language-resolution") {
            test_channel_language_resolution();
        } else if (scenario == "locale-caption-query-switch") {
            test_locale_caption_query_switch();
        } else if (scenario == "controller-locale-refresh") {
            test_settings_controller_locale_refresh();
        } else if (scenario == "start-failure-cleanup") {
            test_start_failure_cleanup(dll_argument);
        } else if (scenario == "timeline-query-port-pin-order") {
            test_timeline_query_port_pin_destruction_order();
        } else if (scenario == "preferred-locale") {
            test_preferred_locale_selection();
        } else if (scenario == "resource-guidance-semantics") {
            test_resource_guidance_semantics();
        } else {
            std::cerr << "unknown scenario: " << scenario << "\n";
            return 2;
        }
        std::cout << "PASS: coordinator " << scenario << "\n";
        return 0;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: coordinator " << scenario << ": " << error.what() << "\n";
        return 1;
    }
}
