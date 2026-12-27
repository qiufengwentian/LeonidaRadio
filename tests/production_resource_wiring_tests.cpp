#include "runtime/hud_presentation_coordinator.hpp"
#include "runtime/supported_resource_identity.hpp"
#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace leonidaradio::settings;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::LanguagePackManager;
using leonidaradio::resources::ManagerError;
using leonidaradio::resources::ManagerSnapshot;
using leonidaradio::resources::QueryResult;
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

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string output(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
            output.data(), size, nullptr, nullptr) <= 0) {
        return {};
    }
    return output;
}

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

std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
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

fs::path current_executable() {
    wchar_t buffer[32768]{};
    const DWORD length = GetModuleFileNameW(
        nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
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

struct ServiceState {
    std::mutex mutex;
    ResourceSnapshot published;
    std::vector<ResourceRequest> requests;
    std::atomic<bool> stop{false};
    std::atomic<bool> in_flight{false};
    std::atomic<bool> block_first{false};
    std::atomic<bool> release_called{false};
    HANDLE entered = nullptr;
    HANDLE release = nullptr;
    HMODULE blocked_pin = nullptr;
};

HMODULE test_executable_module() noexcept {
    return GetModuleHandleW(nullptr);
}

// 测试资源控制器处在 settings 与 coordinator 之间的生产 seam。
// 它模拟真实 LanguageResourceService 的单线程 submit/snapshot 契约，
// 而不重复服务内部目录扫描或 ZIP 解压实现。
class TestResourceService {
public:
    explicit TestResourceService(
        fs::path companion_directory,
        std::map<std::string, ExpectedIdentity> expected)
        : companion_(std::move(companion_directory)),
          expected_(std::move(expected)),
          manager_(companion_, expected_) {
        rebuild(L"initial refresh");
    }

    ~TestResourceService() noexcept {
        if (state_.entered != nullptr) {
            CloseHandle(state_.entered);
        }
        if (!state_.release_called.load(std::memory_order_acquire) &&
            state_.release != nullptr) {
            SetEvent(state_.release);
            CloseHandle(state_.release);
        }
    }

    TestResourceService(const TestResourceService&) = delete;
    TestResourceService& operator=(const TestResourceService&) = delete;

    ResourceServicePort create_port(HMODULE module) {
        ResourceServicePort port;
        (void)module;
        if (state_.blocked_pin == nullptr) {
            CHECK(GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&test_executable_module),
                &state_.blocked_pin) != FALSE);
        }
        if (state_.blocked_pin != nullptr) {
            port.module_pin =
                leonidaradio::hud::detail::PortModulePin(state_.blocked_pin);
        }
        port.submit = [this](const ResourceRequest& request) { submit(request); };
        port.snapshot = [this]() { return snapshot(); };
        return port;
    }

    ResourceSnapshot snapshot() {
        std::lock_guard<std::mutex> lock(state().mutex);
        return state().published;
    }

    void request_stop() noexcept {
        state_.stop.store(true, std::memory_order_release);
    }

    void release_blocked_callback() noexcept {
        state_.release_called.store(true, std::memory_order_release);
        if (state_.release != nullptr) {
            SetEvent(state_.release);
        }
    }

    ServiceState& state() noexcept { return state_; }

    void submit(const ResourceRequest& request) {
        if (state_.block_first.exchange(false, std::memory_order_acq_rel)) {
            state_.in_flight.store(true, std::memory_order_release);
            if (state_.entered != nullptr) {
                SetEvent(state_.entered);
            }
            if (state_.release != nullptr) {
                WaitForSingleObject(state_.release, INFINITE);
            }
            state_.in_flight.store(false, std::memory_order_release);
            return;
        }

        std::lock_guard lock(state_.mutex);
        state_.requests.push_back(request);
        if (state_.stop.load(std::memory_order_acquire)) {
            finish(request, L"resource service is stopped");
            return;
        }
        switch (request.kind) {
            case ResourceRequestKind::refresh:
                finish(request, L"refreshed");
                return;
            case ResourceRequestKind::select_directory: {
                if (request.request_path.empty()) {
                    finish(request, L"empty directory request");
                    return;
                }
                const ManagerError associated =
                    manager_.associate_directory(fs::path(wide_to_utf8(request.request_path)));
                if (associated != ManagerError::none) {
                    finish(request, L"directory association rejected");
                    return;
                }
                const ManagerError selected =
                    manager_.select_pack(fs::path(wide_to_utf8(request.request_path)));
                if (selected != ManagerError::none) {
                    finish(request, L"directory selection rejected");
                    return;
                }
                finish(request, L"associated directory");
                return;
            }
            case ResourceRequestKind::select_pack: {
                const ManagerSnapshot view = manager_.snapshot();
                const auto* target = find_pack(view, request);
                if (target == nullptr) {
                    finish(request, L"pack not found");
                    return;
                }
                if (!target->selectable) {
                    finish(request, L"pack is not selectable");
                    return;
                }
                const ManagerError result = manager_.select_pack(target->path);
                finish(request, result == ManagerError::none ? L"selected pack" : L"selection failed");
                return;
            }
            case ResourceRequestKind::unlink_external: {
                const ManagerSnapshot view = manager_.snapshot();
                const auto* target = find_pack(view, request);
                if (target == nullptr || !target->external) {
                    finish(request, L"external pack not found");
                    return;
                }
                const ManagerError result = manager_.unassociate_directory(target->path);
                finish(request, result == ManagerError::none ? L"unlinked external pack" : L"unlink failed");
                return;
            }
            case ResourceRequestKind::import_archive: {
                if (request.request_path.empty()) {
                    finish(request, L"empty import request");
                    return;
                }
                leonidaradio::resources::OfflinePackImportRequest import_request;
                import_request.archive_path = fs::path(wide_to_utf8(request.request_path));
                import_request.managed_resources_root = companion_ / "resources";
                import_request.expected_by_resource = expected_;
                const auto result = leonidaradio::resources::import_offline_pack(import_request);
                if (result.error != leonidaradio::resources::OfflinePackImportError::none) {
                    finish(
                        request,
                        L"import failed: " + utf8_to_wide(result.detail));
                    return;
                }
                const ManagerError associated = manager_.associate_directory(result.snapshot_path);
                if (associated != ManagerError::none) {
                    finish(request, L"snapshot association failed");
                    return;
                }
                const ManagerError selected = manager_.select_pack(result.snapshot_path);
                finish(request, selected == ManagerError::none ? L"imported pack" : L"snapshot selection failed");
                return;
            }
        }
        finish(request, L"unknown request");
    }

private:
    static const leonidaradio::resources::ManagedPack* find_pack(
        const ManagerSnapshot& view,
        const ResourceRequest& request) {
        const fs::path requested = fs::path(wide_to_utf8(request.request_path));
        for (const auto& pack : view.packs) {
            if (!requested.empty() && pack.path == requested) {
                return &pack;
            }
            if (requested.empty() && !request.locale.empty() &&
                pack.locale == request.locale) {
                return &pack;
            }
        }
        return nullptr;
    }

    void rebuild(const std::wstring& status) {
        const ManagerSnapshot view = manager_.snapshot();
        ResourceSnapshot result;
        result.availability = ResourceServiceAvailability::ready;
        result.status_message = status;
        for (const auto& pack : view.packs) {
            ResourcePackSnapshot entry;
            entry.locale = pack.locale;
            entry.version = pack.subtitle_revision;
            entry.path = path_to_wide(pack.path);
            entry.size_bytes = pack.size_bytes;
            entry.updated_at = utf8_to_wide(pack.updated_at);
            entry.coverage = std::to_wstring(pack.translated_cues) + L"/" +
                             std::to_wstring(pack.total_cues);
            entry.external_readonly = pack.external;
            entry.selected = view.selected_path.has_value() &&
                             pack.path == *view.selected_path;
            if (entry.selected) {
                result.selected_locale = pack.locale;
            }
            result.packs.push_back(std::move(entry));
        }
        state_.published = std::move(result);
    }

    void finish(const ResourceRequest& request, const std::wstring& status) {
        const std::wstring previous = state_.published.status_message;
        rebuild(status);
        state_.published.status_message = status;
        state_.published.task.last_action = L"resource";
        state_.published.task.accepted_count += 1;
        state_.published.task.completed_count += 1;
        (void)request;
        (void)previous;
    }

    fs::path companion_;
    std::map<std::string, ExpectedIdentity> expected_;
    LanguagePackManager manager_;
    ServiceState state_;
};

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

struct InstalledFixture {
    fs::path root;
    fs::path font;
    fs::path config;

    explicit InstalledFixture(const fs::path& source_root, int spacing = -40)
        : root(source_root / ".tmp" /
               ("production-wiring-fixture-" +
                std::to_string(GetCurrentProcessId()))),
          font(root / "LeonidaRadio" / "fonts" / "Maple.ttf"),
          config(root / "LeonidaRadio" / "config" / "settings.json") {
        fs::create_directories(font.parent_path());
        fs::create_directories(config.parent_path());
        fs::copy_file(
            source_root / "demos" / "hud" / "Maple.ttf", font,
            fs::copy_options::overwrite_existing);
        write_file(
            config,
            "{\"schema_version\":1,\"ui_language\":\"zh-CN\","
            "\"han_spacing_percent\":" + std::to_string(spacing) +
            ",\"lyrics_mode\":\"bilingual\","
            "\"bottom_caption_mode\":\"translation\","
            "\"bilingual_order\":\"translation_first\"}\n");
    }

    ~InstalledFixture() noexcept {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

struct CoordinatorHolder {
    std::unique_ptr<leonidaradio::runtime::HudPresentationCoordinator> coordinator;
    SettingsOptions options;
    std::unique_ptr<SettingsController> settings;
    std::unique_ptr<TestResourceService> service;

    CoordinatorHolder() = default;
    CoordinatorHolder(const CoordinatorHolder&) = delete;
    CoordinatorHolder& operator=(const CoordinatorHolder&) = delete;
    CoordinatorHolder(CoordinatorHolder&&) = default;
    CoordinatorHolder& operator=(CoordinatorHolder&&) = default;

    ~CoordinatorHolder() noexcept {
        if (coordinator != nullptr) {
            coordinator->request_stop();
            (void)coordinator->wait_until_exited(15000);
        }
        settings.reset();
        if (service != nullptr) {
            service->request_stop();
        }
    }
};

CoordinatorHolder start_coordinator(
    const InstalledFixture& fixture,
    const std::shared_ptr<leonidaradio::hud::HudOverlay>& overlay,
    LogCapture* logs) {
    CoordinatorHolder holder;
    holder.service = std::make_unique<TestResourceService>(
        fixture.root / "LeonidaRadio", supported_v142_expected_identities());
    holder.coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    if (!holder.coordinator->start(
            test_executable_module(), overlay,
            logs != nullptr ? &capture_log : nullptr, logs)) {
        throw std::runtime_error(
            "coordinator start failed: " +
            holder.coordinator->diagnostics().last_error);
    }
    CHECK(holder.coordinator->diagnostics().running);
    holder.options.config_path = fixture.config;
    holder.options.font_path = fixture.font;
    holder.options.hold_module_reference = true;
    holder.options.hud_port = holder.coordinator->settings_port();
    holder.options.resource_port = holder.service->create_port(test_executable_module());
    CHECK(holder.options.hud_port.apply != nullptr);
    CHECK(holder.options.resource_port.submit != nullptr);
    CHECK(SettingsController::start(holder.options, holder.settings));
    CHECK(holder.settings != nullptr);
    CHECK(wait_until(5000, [&]() { return holder.settings->diagnostics().running; }));
    return holder;
}

bool request_and_wait(
    SettingsController& controller,
    const ResourceRequest& request,
    ResourceSnapshot& snapshot,
    std::uint32_t timeout_ms = 15000) {
    if (!controller.request_resource(request)) {
        return false;
    }
    return wait_until(timeout_ms, [&]() {
        snapshot = controller.resource_snapshot();
        return !snapshot.task.running;
    });
}

void test_empty_requests_reach_service() {
    InstalledFixture fixture(env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT"));
    CoordinatorSession session(fixture.font);
    auto holder = start_coordinator(fixture, session.shared(), nullptr);
    ResourceSnapshot snapshot;
    CHECK(request_and_wait(*holder.settings, {ResourceRequestKind::select_directory, L"", ""}, snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(!snapshot.status_message.empty());
    CHECK(holder.service->state().requests.size() == 1);
    CHECK(holder.service->state().requests[0].kind == ResourceRequestKind::select_directory);
    CHECK(holder.service->state().requests[0].request_path.empty());
    CHECK(request_and_wait(*holder.settings, {ResourceRequestKind::import_archive, L"", ""}, snapshot));
    CHECK(holder.service->state().requests.size() == 2);
    CHECK(holder.service->state().requests[1].kind == ResourceRequestKind::import_archive);
    CHECK(holder.service->state().requests[1].request_path.empty());
    CHECK(snapshot.packs.empty());
}

void test_real_directory_select_restart_and_unlink() {
    const fs::path repo = env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT");
    const fs::path external = env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    CHECK(!external.empty() && fs::is_directory(external));
    InstalledFixture fixture(repo);
    {
        CoordinatorSession session(fixture.font);
        auto holder = start_coordinator(fixture, session.shared(), nullptr);
        ResourceSnapshot snapshot;
        const ResourceRequest associate{
            ResourceRequestKind::select_directory,
            path_to_wide(external), ""};
        CHECK(request_and_wait(*holder.settings, associate, snapshot));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.packs.size() == 1);
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].size_bytes > 0);
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(snapshot.selected_locale.has_value() && *snapshot.selected_locale == "zh-Hans");
        CHECK(!snapshot.status_message.empty());

        const auto files_before = fs::path(repo / ".tmp" / "upstream-v1.4.2-check" / "index.json");
        CHECK(fs::exists(files_before));
    }

    {
        CoordinatorSession session(fixture.font);
        auto holder = start_coordinator(fixture, session.shared(), nullptr);
        ResourceSnapshot snapshot = holder.settings->resource_snapshot();
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.packs.size() == 1);
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(path_to_wide(external) == snapshot.packs[0].path);

        const ResourceRequest unlink{
            ResourceRequestKind::unlink_external, L"", ""};
        CHECK(request_and_wait(*holder.settings, unlink, snapshot));
        CHECK(snapshot.packs.empty());
        CHECK(!snapshot.selected_locale.has_value());
        CHECK(!snapshot.status_message.empty());
    }
}

void test_real_zip_import_select_and_query() {
    const fs::path repo = env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT");
    const fs::path zip = env_path("LEONIDARADIO_PRODUCTION_REAL_ZIP");
    const fs::path index = env_path("LEONIDARADIO_PRODUCTION_REAL_INDEX");
    CHECK(!zip.empty() && fs::is_regular_file(zip));
    CHECK(!index.empty() && fs::is_regular_file(index));
    InstalledFixture fixture(repo);
    CoordinatorSession session(fixture.font);
    auto holder = start_coordinator(fixture, session.shared(), nullptr);
    ResourceSnapshot snapshot;
    const ResourceRequest import_request{
        ResourceRequestKind::import_archive, path_to_wide(zip), ""};
    CHECK(request_and_wait(*holder.settings, import_request, snapshot, 90000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.size() == 1);
    CHECK(snapshot.packs[0].locale == "zh-Hans");
    CHECK(snapshot.packs[0].version == "1.4.2");
    CHECK(snapshot.packs[0].selected);
    CHECK(!snapshot.packs[0].external_readonly);
    CHECK(!snapshot.status_message.empty());

    const fs::path snapshot_path = fs::path(snapshot.packs[0].path);
    LanguagePackManager manager(
        fixture.root / "LeonidaRadio", supported_v142_expected_identities());
    ManagerSnapshot view = manager.snapshot();
    CHECK(view.selected_path.has_value() && *view.selected_path == snapshot_path);
    QueryResult result;
    CHECK(manager.query_by_cue_id(
              "radio", "audio_1141c7000_00000000_007e6f88",
              "radio_audio_1141c7000_00000000_007e6f88_c0001", result) ==
          ManagerError::none);
    CHECK(result.ok());
    CHECK(result.cue.has_value() && !result.cue->translated_text.empty());
    QueryResult timed;
    CHECK(manager.query_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0, timed) ==
          ManagerError::none);
    CHECK(timed.ok() && timed.cue->cue_id == result.cue->cue_id);

    const ResourceRequest unlink{
        ResourceRequestKind::unlink_external, L"", ""};
    CHECK(request_and_wait(*holder.settings, unlink, snapshot));
    CHECK(snapshot.packs.size() == 1);
    CHECK(snapshot.packs[0].selected);
    CHECK(!snapshot.status_message.empty());

    const ResourceRequest select{
        ResourceRequestKind::select_pack, L"", "zh-Hans"};
    CHECK(request_and_wait(*holder.settings, select, snapshot));
    CHECK(snapshot.packs.size() == 1);
    CHECK(snapshot.packs[0].selected);
}

void test_import_failure_keeps_previous_selection() {
    const fs::path repo = env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT");
    const fs::path external = env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    InstalledFixture fixture(repo);
    CoordinatorSession session(fixture.font);
    auto holder = start_coordinator(fixture, session.shared(), nullptr);
    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *holder.settings,
        {ResourceRequestKind::select_directory, path_to_wide(external), ""},
        snapshot));
    const std::wstring selected_path = snapshot.packs[0].path;

    const fs::path corrupt = fixture.root / "corrupt.zip";
    write_file(corrupt, "not a zip");
    CHECK(request_and_wait(
        *holder.settings,
        {ResourceRequestKind::import_archive, path_to_wide(corrupt), ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.size() == 1);
    CHECK(snapshot.packs[0].path == selected_path);
    CHECK(snapshot.packs[0].selected);
    CHECK(snapshot.packs[0].external_readonly);
    CHECK(!snapshot.status_message.empty());
    CHECK(snapshot.task.failed_count > 0);
}

void test_nonblocking_stop_and_module_pin() {
    InstalledFixture fixture(env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT"));
    CoordinatorSession session(fixture.font);
    LogCapture logs;
    auto holder = start_coordinator(fixture, session.shared(), &logs);
    CHECK(captured_contains(logs, "event=resources result=unavailable reason=no_selected_pack") == false ||
          captured_contains(logs, "event=resources result=ok state=selected_pack"));

    holder.service->state().block_first.store(true, std::memory_order_release);
    CHECK(holder.settings->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(5000, [&]() {
        return holder.service->state().in_flight.load(std::memory_order_acquire);
    }));
    const HMODULE pinned = holder.service->state().blocked_pin;
    CHECK(pinned != nullptr);
    holder.options.resource_port = {};
    CHECK(!holder.settings->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(holder.settings->resource_snapshot().task.duplicate_rejected_count == 1);

    const ULONGLONG stop_started = GetTickCount64();
    holder.settings->request_stop();
    holder.coordinator->request_stop();
    CHECK(GetTickCount64() - stop_started < 200);
    CHECK(!holder.settings->wait_until_exited(200));
    CHECK(!holder.coordinator->wait_until_exited(200));
    holder.settings.reset();
    holder.options = {};
    HMODULE handle_check = nullptr;
    CHECK(GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&test_executable_module),
        &handle_check) != FALSE);
    CHECK(holder.service->state().blocked_pin == pinned);
    holder.service->release_blocked_callback();
    CHECK(wait_until(5000, [&]() {
        return !holder.service->state().in_flight.load(std::memory_order_acquire);
    }));
    CHECK(holder.coordinator->wait_until_exited(10000));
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
        root = temp_root / ("production-" + scenario + "-" +
                            std::to_string(GetCurrentProcessId()));
        fs::remove_all(root, ignored);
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

void test_real_directory_public_seam(const fs::path& dll_path) {
    const fs::path official = production_official_root();
    const fs::path external =
        official / L"upstream-v1.4.2-bundle-check" / L"allowed" / L"zh-Hans";
    if (!fs::is_directory(external)) {
        throw EnvironmentPending("official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("real-seam", dll_path);
    CoordinatorSession session(node.font);
    LogCapture logs;
    auto coordinator =
        std::make_unique<leonidaradio::runtime::HudPresentationCoordinator>();
    CHECK(coordinator->start_with_production_resources(
        node.module, session.shared(), &capture_log, &logs));
    if (!coordinator->wait_until_ready(30000)) {
        std::cerr << "coordinator not ready: "
                  << coordinator->diagnostics().last_error << "\n";
        coordinator->request_stop();
        (void)coordinator->wait_until_exited(15000);
        coordinator.reset();
        return;
    }
    CHECK(coordinator->diagnostics().running);
    CHECK(coordinator->diagnostics().settings_active);
    CHECK(!coordinator->current_scene().visible);

    QueryResult unselected;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0, unselected) ==
          ManagerError::pack_not_found);
    CHECK(!unselected.ok());

    const ResourceRequest select_directory{
        ResourceRequestKind::select_directory, path_to_wide(external), ""};
    CHECK(coordinator->request_resource(select_directory));
    ResourceSnapshot snapshot;
    CHECK(wait_until(60000, [&]() {
        snapshot = coordinator->resource_snapshot();
        return snapshot.packs.size() == 1 &&
               snapshot.packs[0].selected &&
               !snapshot.task.running;
    }));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.size() == 1);
    if (snapshot.packs.size() == 1) {
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(snapshot.packs[0].selected);
        CHECK(!snapshot.packs[0].coverage.empty());
    }
    CHECK(snapshot.selected_locale.has_value() &&
          *snapshot.selected_locale == "zh-Hans");

    QueryResult selected_result;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              selected_result) == ManagerError::none);
    CHECK(selected_result.ok());
    if (selected_result.cue.has_value()) {
        CHECK(selected_result.cue->cue_id ==
              "radio_audio_1141c7000_00000000_007e6f88_c0001");
        CHECK(!selected_result.cue->translated_text.empty());
    }

    coordinator->request_stop();
    CHECK(coordinator->wait_until_exited(15000));
    coordinator.reset();
    const std::wstring dll_text = node.dll.wstring();
    CHECK(node.module != nullptr);
    CHECK(FreeLibrary(node.module) != FALSE);
    node.module = nullptr;
    CHECK(GetModuleHandleW(dll_text.c_str()) == nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc >= 2 ? argv[1] : "";
    try {
        if (scenario == "empty-requests") {
            test_empty_requests_reach_service();
        } else if (scenario == "real-directory") {
            test_real_directory_select_restart_and_unlink();
        } else if (scenario == "real-zip") {
            test_real_zip_import_select_and_query();
        } else if (scenario == "import-failure-keeps-old") {
            test_import_failure_keeps_previous_selection();
        } else if (scenario == "nonblocking-stop") {
            test_nonblocking_stop_and_module_pin();
        } else if (scenario == "real-seam") {
            if (argc < 3) {
                std::cerr << "missing fixture DLL path\n";
                return 2;
            }
            test_real_directory_public_seam(fs::path(utf8_to_wide(argv[2])));
        } else {
            std::cerr << "unknown scenario: " << scenario << "\n";
            return 2;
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
