#include "runtime/hud_presentation_coordinator.hpp"
#include "runtime/language_resource_service.hpp"
#include "runtime/supported_resource_identity.hpp"
#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace leonidaradio::settings;
using leonidaradio::resources::ManagerError;
using leonidaradio::resources::QueryResult;
using leonidaradio::runtime::HudPresentationCoordinator;
using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;
using leonidaradio::runtime::supported_v142_expected_identities;

int failures = 0;

class EnvironmentPending : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK failed at %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::wstring path_to_wide(const fs::path& path) {
    return path.wstring();
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
        nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
            output.data(), size) <= 0) {
        return {};
    }
    return output;
}

void write_file(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
}

fs::path env_path(const char* name) {
    const char* value = std::getenv(name);
    return fs::path(value != nullptr ? value : "");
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
        window, HWND_TOPMOST, 100, 100, 800, 600, SWP_SHOWWINDOW);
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
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(5);
    }
}

struct CoordinatorSession {
    std::wstring class_name;
    HWND window = nullptr;
    leonidaradio::hud::HudScene initial;
    leonidaradio::hud::HudOverlayOptions options;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;

    explicit CoordinatorSession(const fs::path& font_path) {
        require_desktop_environment();
        class_name = L"LeonidaRadioProductionWiringTest." +
                     std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = DefWindowProcW;
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.lpszClassName = class_name.c_str();
        CHECK(RegisterClassExW(&window_class) != 0 ||
              GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        window = CreateWindowExW(
            0, class_name.c_str(), L"LeonidaRadio Production Wiring Test",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 800, 600,
            nullptr, nullptr, window_class.hInstance, nullptr);
        CHECK(window != nullptr);
        activate_window(window);
        Sleep(150);
        if (GetForegroundWindow() != window) {
            throw EnvironmentPending("test host could not obtain foreground desktop");
        }
        initial = leonidaradio::hud::HudScene::first_screen(font_path);
        options.target_window = window;
        options.hold_module_reference = false;
        CHECK(leonidaradio::hud::HudOverlay::start(
                  initial, options, overlay, 5000) ==
              leonidaradio::hud::OverlayError::none);
        CHECK(overlay != nullptr);
        CHECK(wait_until(5000, [&]() {
            return overlay->diagnostics().running && overlay->diagnostics().visible;
        }));
    }

    std::shared_ptr<leonidaradio::hud::HudOverlay> shared() {
        return std::shared_ptr<leonidaradio::hud::HudOverlay>(std::move(overlay));
    }

    ~CoordinatorSession() noexcept {
        if (overlay != nullptr) {
            overlay->request_stop();
            (void)overlay->wait_until_exited(5000);
        }
        if (window != nullptr) {
            DestroyWindow(window);
            UnregisterClassW(class_name.c_str(), GetModuleHandleW(nullptr));
        }
    }
};

struct LogCapture {
    std::mutex mutex;
    std::vector<std::string> lines;
};

void capture_log(void* context, const char* line) noexcept {
    if (context == nullptr || line == nullptr) {
        return;
    }
    auto* capture = static_cast<LogCapture*>(context);
    std::lock_guard lock(capture->mutex);
    capture->lines.emplace_back(line);
}

bool captured_contains(LogCapture& capture, const std::string& needle) {
    std::lock_guard lock(capture.mutex);
    for (const auto& line : capture.lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct RealProductionNode {
    fs::path root;
    fs::path dll;
    fs::path companion;
    fs::path font;
    fs::path config;
    HMODULE module = nullptr;

    RealProductionNode(const std::string& scenario, const fs::path& dll_source) {
        const char* temp_value = std::getenv("LEONIDARADIO_PRODUCTION_TEMP_ROOT");
        fs::path temp_root = (temp_value != nullptr && *temp_value != '\0')
            ? fs::path(utf8_to_wide(temp_value))
            : fs::temp_directory_path() / L"leonidaradio-production-wiring";
        std::error_code ignored;
        fs::create_directories(temp_root, ignored);
        root = fs::weakly_canonical(
            temp_root, ignored) /
            ("production-" + scenario + "-" +
             std::to_string(GetCurrentProcessId()));
        fs::remove_all(root, ignored);
        fs::create_directories(root, ignored);
        root = fs::weakly_canonical(root, ignored);
        companion = root / L"LeonidaRadio";
        font = companion / L"fonts" / L"Maple.ttf";
        config = companion / L"config" / L"settings.json";
        dll = root / L"LeonidaRadioProductionFixture.dll";
        fs::create_directories(font.parent_path());
        fs::create_directories(config.parent_path());
        fs::copy_file(dll_source, dll, fs::copy_options::overwrite_existing);
        fs::copy_file(
            env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT") /
                L"demos" / L"hud" / L"Maple.ttf",
            font, fs::copy_options::overwrite_existing);
        write_file(
            config,
            "{\"schema_version\":1,\"ui_language\":\"zh-CN\","
            "\"han_spacing_percent\":-40,\"lyrics_mode\":\"bilingual\","
            "\"bottom_caption_mode\":\"translation\","
            "\"bilingual_order\":\"translation_first\"}\n");
        module = LoadLibraryW(dll.c_str());
        if (module == nullptr) {
            throw std::runtime_error(
                "fixture DLL load failed: " + std::to_string(GetLastError()));
        }
    }

    ~RealProductionNode() noexcept {
        if (module != nullptr) {
            FreeLibrary(module);
            module = nullptr;
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    RealProductionNode(const RealProductionNode&) = delete;
    RealProductionNode& operator=(const RealProductionNode&) = delete;
};

fs::path production_official_root() {
    const char* configured = std::getenv("LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT");
    if (configured != nullptr && *configured != '\0') {
        return fs::path(utf8_to_wide(configured));
    }
    const fs::path repo = env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT");
    std::error_code ignored;
    for (const fs::path& candidate :
         {repo / L".tmp", repo / L".." / L".." / L".tmp"}) {
        if (fs::exists(
                candidate / L"upstream-v1.4.2-check" / L"index.json",
                ignored)) {
            return fs::weakly_canonical(candidate, ignored);
        }
    }
    return repo / L".tmp";
}

bool paths_equal(const std::wstring& left, const std::wstring& right) {
    std::error_code left_error;
    std::error_code right_error;
    const fs::path lhs = fs::weakly_canonical(fs::path(left), left_error);
    const fs::path rhs = fs::weakly_canonical(fs::path(right), right_error);
    if (left_error || right_error) {
        return fs::path(left).lexically_normal() ==
               fs::path(right).lexically_normal();
    }
    return lhs == rhs;
}

const ResourcePackSnapshot* find_pack_by_path(
    const ResourceSnapshot& snapshot,
    const fs::path& path) {
    for (const auto& pack : snapshot.packs) {
        if (paths_equal(pack.path, path_to_wide(path))) {
            return &pack;
        }
    }
    return nullptr;
}

const ResourcePackSnapshot* find_selected_pack(
    const ResourceSnapshot& snapshot) {
    for (const auto& pack : snapshot.packs) {
        if (pack.selected) {
            return &pack;
        }
    }
    return nullptr;
}

bool staging_has_entries(const fs::path& staging_root) noexcept {
    std::error_code error;
    if (!fs::is_directory(staging_root, error) || error) {
        return false;
    }
    fs::directory_iterator iterator(staging_root, error);
    if (error) {
        return false;
    }
    return iterator != fs::directory_iterator();
}

std::unique_ptr<HudPresentationCoordinator> start_production_coordinator(
    RealProductionNode& node,
    const std::shared_ptr<leonidaradio::hud::HudOverlay>& overlay,
    LogCapture* logs) {
    LogCapture discarded;
    LogCapture& active_logs = logs != nullptr ? *logs : discarded;
    auto coordinator = std::make_unique<HudPresentationCoordinator>();
    const bool started = coordinator->start_with_production_resources(
        node.module, overlay,
        &capture_log, &active_logs);
    CHECK(started);
    if (!started) {
        return nullptr;
    }
    if (!coordinator->wait_until_ready(30000)) {
        std::cerr << "production coordinator not ready: "
                  << coordinator->diagnostics().last_error << "\n";
        if (overlay != nullptr) {
            const auto overlay_diag = overlay->diagnostics();
            std::cerr << "overlay running=" << overlay_diag.running
                      << " visible=" << overlay_diag.visible
                      << " last_error=" << overlay_diag.last_error << "\n";
        }
        {
            std::lock_guard lock(active_logs.mutex);
            for (const auto& line : active_logs.lines) {
                std::cerr << "log: " << line << "\n";
            }
        }
        CHECK(false);
        coordinator->request_stop();
        (void)coordinator->wait_until_exited(15000);
        return nullptr;
    }
    CHECK(coordinator->diagnostics().running);
    CHECK(coordinator->diagnostics().settings_active);
    return coordinator;
}

bool request_and_wait(
    HudPresentationCoordinator& coordinator,
    const ResourceRequest& request,
    ResourceSnapshot& snapshot,
    std::uint32_t timeout_ms = 15000) {
    if (!coordinator.request_resource(request)) {
        return false;
    }
    return wait_until(timeout_ms, [&]() {
        snapshot = coordinator.resource_snapshot();
        return !snapshot.task.running;
    });
}

void stop_and_wait(
    HudPresentationCoordinator& coordinator,
    std::uint32_t timeout_ms = 15000) {
    coordinator.request_stop();
    CHECK(coordinator.wait_until_exited(timeout_ms));
}

void test_empty_requests(const fs::path& dll_path) {
    RealProductionNode node("empty-requests", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory, L"", ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::failed);
    CHECK(snapshot.packs.empty());
    CHECK(!snapshot.status_message.empty());
    CHECK(snapshot.task.failed_count == 1);
    CHECK(!snapshot.task.last_error.empty());
    CHECK(snapshot.task.last_error == snapshot.status_message);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::import_archive, L"", ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::failed);
    CHECK(snapshot.packs.empty());
    CHECK(snapshot.task.failed_count == 2);
    CHECK(!snapshot.status_message.empty());
    CHECK(snapshot.task.last_error == snapshot.status_message);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::refresh, L"", ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    stop_and_wait(*coordinator);
}

void test_real_directory(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("real-directory", dll_path);
    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        const ResourceSnapshot initial = coordinator->resource_snapshot();
        CHECK(initial.availability == ResourceServiceAvailability::ready);
        CHECK(initial.packs.empty());

        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::select_directory,
             path_to_wide(external), ""},
            snapshot,
            60000));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.task.last_error.empty());
        CHECK(snapshot.packs.size() == 1);
        if (snapshot.packs.size() == 1) {
            CHECK(snapshot.packs[0].locale == "zh-Hans");
            CHECK(snapshot.packs[0].version == "1.4.2");
            CHECK(snapshot.packs[0].selected);
            CHECK(snapshot.packs[0].external_readonly);
            CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(external)));
            CHECK(!snapshot.packs[0].coverage.empty());
            CHECK(snapshot.packs[0].size_bytes > 0);
        }
        CHECK(snapshot.selected_locale.has_value() &&
              *snapshot.selected_locale == "zh-Hans");

        QueryResult result;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  result) == ManagerError::none);
        CHECK(result.ok());
        if (result.cue.has_value()) {
            CHECK(result.cue->cue_id ==
                  "radio_audio_1141c7000_00000000_007e6f88_c0001");
            CHECK(!result.cue->translated_text.empty());
        }
        stop_and_wait(*coordinator);
    }

    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        const ResourceSnapshot restored = coordinator->resource_snapshot();
        CHECK(restored.availability == ResourceServiceAvailability::ready);
        CHECK(restored.packs.size() == 1);
        if (restored.packs.size() == 1) {
            CHECK(restored.packs[0].selected);
            CHECK(restored.packs[0].external_readonly);
            CHECK(paths_equal(restored.packs[0].path, path_to_wide(external)));
        }
        CHECK(restored.selected_locale.has_value() &&
              *restored.selected_locale == "zh-Hans");
        QueryResult restored_query;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  restored_query) == ManagerError::none);
        CHECK(restored_query.ok());

        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::unlink_external,
             path_to_wide(external), ""},
            snapshot));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.task.last_error.empty());
        CHECK(snapshot.packs.empty());
        CHECK(!snapshot.selected_locale.has_value());
        CHECK(!snapshot.status_message.empty());
        QueryResult after_unlink;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  after_unlink) == ManagerError::pack_not_found);
        CHECK(!after_unlink.ok());
        stop_and_wait(*coordinator);
    }
}

void test_real_zip(const fs::path& dll_path) {
    const fs::path zip = env_path("LEONIDARADIO_PRODUCTION_REAL_ZIP");
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (zip.empty() || !fs::is_regular_file(zip) ||
        external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 ZIP or zh-Hans directory unavailable");
    }
    RealProductionNode node("real-zip", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.size() == 1);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::import_archive,
         path_to_wide(zip), "zh-Hans"},
        snapshot,
        180000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    const ResourcePackSnapshot* managed = find_selected_pack(snapshot);
    CHECK(managed != nullptr);
    if (managed != nullptr) {
        CHECK(managed->locale == "zh-Hans");
        CHECK(managed->version == "1.4.2");
        CHECK(!managed->external_readonly);
        CHECK(!managed->path.empty());
    }
    const ResourcePackSnapshot* external_pack =
        find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr);
    if (external_pack != nullptr) {
        CHECK(external_pack->external_readonly);
        CHECK(!external_pack->selected);
    }
    const std::wstring managed_path =
        managed != nullptr ? managed->path : std::wstring{};
    QueryResult managed_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              managed_query) == ManagerError::none);
    CHECK(managed_query.ok());
    if (managed_query.cue.has_value()) {
        CHECK(managed_query.cue->cue_id ==
              "radio_audio_1141c7000_00000000_007e6f88_c0001");
    }

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_pack,
         path_to_wide(external), ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    external_pack = find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr);
    if (external_pack != nullptr) {
        CHECK(external_pack->selected);
    }
    managed = find_pack_by_path(snapshot, fs::path(managed_path));
    CHECK(managed != nullptr);
    if (managed != nullptr) {
        CHECK(!managed->selected);
    }
    QueryResult external_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              external_query) == ManagerError::none);
    CHECK(external_query.ok());

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_pack,
         managed_path, ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    managed = find_pack_by_path(snapshot, fs::path(managed_path));
    CHECK(managed != nullptr && managed->selected);
    external_pack = find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr && !external_pack->selected);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::unlink_external,
         path_to_wide(external), ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    const ResourcePackSnapshot* remaining = find_selected_pack(snapshot);
    CHECK(remaining != nullptr);
    if (remaining != nullptr) {
        CHECK(!remaining->external_readonly);
        CHECK(paths_equal(remaining->path, managed_path));
    }
    QueryResult remaining_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              remaining_query) == ManagerError::none);
    CHECK(remaining_query.ok());
    stop_and_wait(*coordinator, 60000);
}

void test_partial_coverage(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("partial-coverage", dll_path);
    const fs::path partial = node.root / L"partial-zh-Hans";
    std::error_code copy_error;
    fs::create_directories(partial, copy_error);
    CHECK(!copy_error);
    fs::copy_file(
        external / L"pack.json", partial / L"pack.json",
        fs::copy_options::overwrite_existing, copy_error);
    CHECK(!copy_error);
    copy_error.clear();
    fs::copy_file(
        external / L"radio.sqlite", partial / L"radio.sqlite",
        fs::copy_options::overwrite_existing, copy_error);
    CHECK(!copy_error);

    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }
    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(partial), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    if (snapshot.packs.size() == 1) {
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(!snapshot.packs[0].coverage.empty());
        CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(partial)));
    }

    QueryResult radio_result;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              radio_result) == ManagerError::none);
    CHECK(radio_result.ok());
    QueryResult missing_music;
    CHECK(coordinator->query_selected_at_time(
              "music", "audio_missing", 0.0, missing_music) ==
          ManagerError::pack_incomplete);
    CHECK(!missing_music.ok());
    QueryResult missing_npc;
    CHECK(coordinator->query_selected_at_time(
              "npc", "audio_missing", 0.0, missing_npc) ==
          ManagerError::pack_incomplete);
    CHECK(!missing_npc.ok());
    stop_and_wait(*coordinator);
}

void test_import_failure_keeps_old(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("import-failure-keeps-old", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    ResourceSnapshot baseline;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        baseline,
        60000));
    CHECK(baseline.availability == ResourceServiceAvailability::ready);
    CHECK(baseline.packs.size() == 1);
    if (baseline.packs.size() != 1) {
        stop_and_wait(*coordinator);
        return;
    }
    const std::wstring selected_path = baseline.packs[0].path;
    CHECK(baseline.packs[0].selected);
    CHECK(baseline.packs[0].external_readonly);
    CHECK(baseline.selected_locale.has_value() &&
          *baseline.selected_locale == "zh-Hans");

    const fs::path corrupt = node.root / L"corrupt.zip";
    write_file(corrupt, "this is not a ZIP archive");
    ResourceSnapshot failed;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::import_archive,
         path_to_wide(corrupt), ""},
        failed,
        30000));
    CHECK(failed.availability == ResourceServiceAvailability::failed);
    CHECK(failed.packs.size() == 1);
    if (failed.packs.size() == 1) {
        CHECK(failed.packs[0].path == selected_path);
        CHECK(failed.packs[0].selected);
        CHECK(failed.packs[0].external_readonly);
        CHECK(failed.packs[0].locale == "zh-Hans");
        CHECK(failed.packs[0].version == "1.4.2");
    }
    CHECK(failed.selected_locale.has_value() &&
          *failed.selected_locale == "zh-Hans");
    CHECK(!failed.status_message.empty());
    CHECK(!failed.task.last_error.empty());
    CHECK(failed.task.last_error == failed.status_message);
    CHECK(failed.task.failed_count >= 1);

    QueryResult retained_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              retained_query) == ManagerError::none);
    CHECK(retained_query.ok());

    ResourceSnapshot recovered;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        recovered,
        60000));
    CHECK(recovered.availability == ResourceServiceAvailability::ready);
    CHECK(recovered.task.last_error.empty());
    CHECK(recovered.packs.size() == 1);
    if (recovered.packs.size() == 1) {
        CHECK(recovered.packs[0].path == selected_path);
        CHECK(recovered.packs[0].selected);
        CHECK(recovered.packs[0].external_readonly);
    }
    stop_and_wait(*coordinator);
}

void test_nonblocking_stop_and_unload(const fs::path& dll_path) {
    const fs::path zip = env_path("LEONIDARADIO_PRODUCTION_REAL_ZIP");
    if (zip.empty() || !fs::is_regular_file(zip)) {
        throw EnvironmentPending("official v1.4.2 ZIP unavailable");
    }
    RealProductionNode node("nonblocking-stop", dll_path);
    CoordinatorSession session(node.font);
    LogCapture logs;
    auto coordinator =
        start_production_coordinator(node, session.shared(), &logs);
    if (coordinator == nullptr) {
        return;
    }
    const bool accepted = coordinator->request_resource(
        {ResourceRequestKind::import_archive,
         path_to_wide(zip), "zh-Hans"});
    CHECK(accepted);
    if (!accepted) {
        stop_and_wait(*coordinator);
        return;
    }

    const fs::path staging_root =
        node.companion / L"resources" / L"languages" / L".staging";
    CHECK(wait_until(30000, [&]() {
        return staging_has_entries(staging_root);
    }));

    const ULONGLONG stop_started = GetTickCount64();
    coordinator->request_stop();
    const ULONGLONG stop_elapsed = GetTickCount64() - stop_started;
    CHECK(stop_elapsed < 200);
    CHECK(!coordinator->wait_until_exited(200));
    CHECK(coordinator->wait_until_exited(150000));
    CHECK(captured_contains(
        logs, "event=presentation result=ok state=exited"));

    coordinator.reset();
    HMODULE loaded = node.module;
    node.module = nullptr;
    CHECK(loaded != nullptr);
    CHECK(FreeLibrary(loaded) != FALSE);
    CHECK(GetModuleHandleW(node.dll.c_str()) == nullptr);
}

void test_port_fail_closed(const fs::path& dll_path) {
    RealProductionNode node("port-fail-closed", dll_path);
    LanguageResourceServiceOptions options;
    options.companion_directory = node.companion;
    options.expected_by_resource = supported_v142_expected_identities();
    LanguageResourceService service(std::move(options));

    ResourceServicePort null_port = service.create_port(nullptr);
    CHECK(!null_port.submit);
    CHECK(!null_port.snapshot);

    const HMODULE invalid_module =
        reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(1));
    ResourceServicePort invalid_port = service.create_port(invalid_module);
    CHECK(!invalid_port.submit);
    CHECK(!invalid_port.snapshot);

    ResourceServicePort valid_port = service.create_port(node.module);
    CHECK(valid_port.submit != nullptr);
    CHECK(valid_port.snapshot != nullptr);
    CHECK(valid_port.module_pin.handle != nullptr);
    if (valid_port.snapshot) {
        const ResourceSnapshot snapshot = valid_port.snapshot();
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    }
}

void test_real_seam(const fs::path& dll_path) {
    const fs::path official = production_official_root();
    const fs::path external =
        official / L"upstream-v1.4.2-bundle-check" / L"allowed" / L"zh-Hans";
    if (!fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("real-seam", dll_path);
    CoordinatorSession session(node.font);
    LogCapture logs;
    auto coordinator =
        start_production_coordinator(node, session.shared(), &logs);
    if (coordinator == nullptr) {
        return;
    }
    CHECK(!coordinator->current_scene().visible);

    QueryResult unselected;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              unselected) == ManagerError::pack_not_found);
    CHECK(!unselected.ok());

    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    if (snapshot.packs.size() == 1) {
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(!snapshot.packs[0].coverage.empty());
        CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(external)));
    }
    CHECK(snapshot.selected_locale.has_value() &&
          *snapshot.selected_locale == "zh-Hans");

    QueryResult selected;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              selected) == ManagerError::none);
    CHECK(selected.ok());
    if (selected.cue.has_value()) {
        CHECK(selected.cue->cue_id ==
              "radio_audio_1141c7000_00000000_007e6f88_c0001");
        CHECK(!selected.cue->translated_text.empty());
    }

    stop_and_wait(*coordinator);
    coordinator.reset();
    HMODULE loaded = node.module;
    node.module = nullptr;
    CHECK(loaded != nullptr);
    CHECK(FreeLibrary(loaded) != FALSE);
    CHECK(GetModuleHandleW(node.dll.c_str()) == nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc >= 2 ? argv[1] : "";
    try {
        const bool known =
            scenario == "empty-requests" ||
            scenario == "real-directory" ||
            scenario == "real-zip" ||
            scenario == "partial-coverage" ||
            scenario == "import-failure-keeps-old" ||
            scenario == "nonblocking-stop" ||
            scenario == "real-seam" ||
            scenario == "port-fail-closed";
        if (!known) {
            std::cerr << "unknown scenario: " << scenario << "\n";
            return 2;
        }
        if (argc < 3) {
            std::cerr << "missing fixture DLL path\n";
            return 2;
        }
        const fs::path dll_path(utf8_to_wide(argv[2]));
        if (scenario == "empty-requests") {
            test_empty_requests(dll_path);
        } else if (scenario == "real-directory") {
            test_real_directory(dll_path);
        } else if (scenario == "real-zip") {
            test_real_zip(dll_path);
        } else if (scenario == "partial-coverage") {
            test_partial_coverage(dll_path);
        } else if (scenario == "import-failure-keeps-old") {
            test_import_failure_keeps_old(dll_path);
        } else if (scenario == "nonblocking-stop") {
            test_nonblocking_stop_and_unload(dll_path);
        } else if (scenario == "real-seam") {
            test_real_seam(dll_path);
        } else if (scenario == "port-fail-closed") {
            test_port_fail_closed(dll_path);
        }
        if (failures == 0) {
            std::cout << "PASS: production-resource-wiring " << scenario << "\n";
            return 0;
        }
        std::cerr << "FAIL: production-resource-wiring " << scenario << ": "
                  << failures << " checks failed\n";
        return 1;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: production-resource-wiring " << scenario << ": "
                  << error.what() << "\n";
        return 1;
    }
}
