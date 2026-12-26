#include "import_hook.hpp"
#include "runtime/hud_owner.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using RealDestroyWindow = BOOL(WINAPI*)(HWND);
using RealCreateEventW =
    HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);

constexpr ULONGLONG kStopCallbackBudgetMs = 100;
constexpr DWORD kSlowWorkerMs = 8500;
constexpr char kFontName[] = "Maple.ttf";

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

std::atomic<RealDestroyWindow> g_real_destroy_window{nullptr};
std::atomic<bool> g_block_next_destroy{false};
HANDLE g_worker_entered = nullptr;
HANDLE g_worker_release = nullptr;

std::atomic<RealCreateEventW> g_real_create_event{nullptr};
std::atomic<LONG> g_create_event_calls{0};
std::atomic<LONG> g_fail_create_event_at{0};

BOOL WINAPI delayed_destroy_window(HWND window) noexcept {
    const RealDestroyWindow real =
        g_real_destroy_window.load(std::memory_order_acquire);
    if (real == nullptr) {
        return FALSE;
    }
    if (g_block_next_destroy.exchange(false, std::memory_order_acq_rel)) {
        if (g_worker_entered != nullptr) {
            SetEvent(g_worker_entered);
        }
        if (g_worker_release != nullptr) {
            WaitForSingleObject(g_worker_release, INFINITE);
        }
    }
    return real(window);
}

HANDLE WINAPI guarded_create_event(
    LPSECURITY_ATTRIBUTES attributes,
    BOOL manual_reset,
    BOOL initial_state,
    LPCWSTR name) noexcept {
    const RealCreateEventW real = g_real_create_event.load(std::memory_order_acquire);
    if (real == nullptr) {
        return nullptr;
    }
    const LONG call = g_create_event_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
    const LONG fail_at = g_fail_create_event_at.load(std::memory_order_acquire);
    if (fail_at > 0 && call >= fail_at) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return real(attributes, manual_reset, initial_state, name);
}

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

std::vector<std::string> captured_lines(LogCapture& capture) {
    std::lock_guard lock(capture.mutex);
    return capture.lines;
}

size_t captured_occurrences(LogCapture& capture, const std::string& needle) {
    size_t count = 0;
    for (const std::string& line : captured_lines(capture)) {
        if (line.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

fs::path current_executable() {
    wchar_t buffer[32768];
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

fs::path installed_font_path() {
    return current_executable().parent_path() / L"LeonidaRadio" / L"fonts" / kFontName;
}

void install_installed_font_fixture() {
    wchar_t source_root[32768];
    const DWORD length = GetEnvironmentVariableW(
        L"LEONIDARADIO_SOURCE_DIR",
        source_root,
        static_cast<DWORD>(std::size(source_root)));
    CHECK(length > 0 && length < std::size(source_root));
    const fs::path source =
        fs::path(std::wstring(source_root, length)) / L"demos" / L"hud" / kFontName;
    const fs::path destination = installed_font_path();
    std::error_code error;
    fs::create_directories(destination.parent_path(), error);
    CHECK(!error);
    fs::copy_file(
        source, destination, fs::copy_options::overwrite_existing, error);
    CHECK(!error);
    CHECK(fs::exists(destination));
    CHECK(fs::file_size(source) == fs::file_size(destination));
}

void remove_installed_font_fixture() {
    std::error_code error;
    fs::remove(installed_font_path(), error);
    CHECK(!error);
    CHECK(!fs::exists(installed_font_path()));
}

std::string diagnostics_line(const leonidaradio::runtime::HudOwnerDiagnostics& diagnostics) {
    std::ostringstream output;
    output << "state=" << static_cast<int>(diagnostics.state)
           << " start_requested=" << diagnostics.start_requested
           << " overlay_started=" << diagnostics.overlay_started
           << " stop_requested=" << diagnostics.stop_requested
           << " owner_exited=" << diagnostics.owner_exited
           << " start_error=" << static_cast<int>(diagnostics.start_error)
           << " detail=" << diagnostics.error_detail;
    return output.str();
}

void test_early_stop_before_overlay_launch() {
    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    owner->request_stop();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    CHECK(owner->wait_until_exited(3000));
    const auto diagnostics = owner->diagnostics();
    CHECK(diagnostics.start_requested);
    CHECK(diagnostics.stop_requested);
    CHECK(diagnostics.owner_exited);
    CHECK(!diagnostics.overlay_started);
    CHECK(diagnostics.state == leonidaradio::runtime::HudOwnerState::stopped);
    CHECK(captured_occurrences(logs, "event=hud") == 1);
    CHECK(captured_occurrences(logs, "result=cancelled") == 1);
    owner.reset();
}

void test_overlay_event_creation_failure_releases_owner() {
    const RealCreateEventW real_create = reinterpret_cast<RealCreateEventW>(
        GetProcAddress(GetModuleHandleW(L"KERNEL32.dll"), "CreateEventW"));
    CHECK(real_create != nullptr);
    g_real_create_event.store(real_create, std::memory_order_release);
    g_create_event_calls.store(0, std::memory_order_release);
    g_fail_create_event_at.store(3, std::memory_order_release);

    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        GetModuleHandleW(nullptr),
        nullptr,
        "CreateEventW",
        reinterpret_cast<void*>(&guarded_create_event)));
    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    const bool exited = owner->wait_until_exited(4000);
    hook.restore();
    g_fail_create_event_at.store(0, std::memory_order_release);
    g_real_create_event.store(nullptr, std::memory_order_release);
    CHECK(exited);

    const auto diagnostics = owner->diagnostics();
    CHECK(diagnostics.start_requested);
    CHECK(diagnostics.owner_exited);
    CHECK(!diagnostics.overlay_started);
    CHECK(diagnostics.state == leonidaradio::runtime::HudOwnerState::failed);
    CHECK(diagnostics.start_error == leonidaradio::hud::OverlayError::thread_failed);
    CHECK(captured_occurrences(logs, "event=hud") == 1);
    CHECK(captured_occurrences(logs, "reason=thread_failed") == 1);
    CHECK(g_create_event_calls.load(std::memory_order_acquire) >= 3);
    owner.reset();
}

void test_real_font_initialization_failure() {
    remove_installed_font_fixture();
    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    CHECK(owner->wait_until_exited(8000));
    const auto diagnostics = owner->diagnostics();
    CHECK(diagnostics.start_requested);
    CHECK(diagnostics.owner_exited);
    CHECK(!diagnostics.overlay_started);
    CHECK(diagnostics.state == leonidaradio::runtime::HudOwnerState::failed);
    CHECK(diagnostics.start_error == leonidaradio::hud::OverlayError::font_file_not_found);
    CHECK(captured_occurrences(logs, "event=hud") == 1);
    CHECK(captured_occurrences(logs, "reason=font_file_not_found") == 1);
    owner.reset();
}

void test_diagnostics_do_not_deadlock() {
    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    owner->request_stop();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    const auto started = owner->diagnostics();
    CHECK(started.start_requested);
    CHECK(owner->wait_until_exited(3000));
    const auto finished = owner->diagnostics();
    CHECK(finished.owner_exited);
    CHECK(finished.stop_requested);
    owner.reset();
}

void test_slow_worker_keeps_exit_observer_alive() {
    require_desktop_environment();
    install_installed_font_fixture();

    g_worker_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_worker_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(g_worker_entered != nullptr && g_worker_release != nullptr);

    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        GetModuleHandleW(nullptr),
        "USER32.dll",
        "DestroyWindow",
        reinterpret_cast<void*>(&delayed_destroy_window)));
    g_real_destroy_window.store(
        reinterpret_cast<RealDestroyWindow>(hook.original()),
        std::memory_order_release);
    g_block_next_destroy.store(true, std::memory_order_release);

    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    bool ready = false;
    const ULONGLONG ready_deadline = GetTickCount64() + 8000;
    while (GetTickCount64() < ready_deadline) {
        if (owner->wait_until_ready(100)) {
            ready = true;
            break;
        }
        const auto current = owner->diagnostics();
        if (current.start_error != leonidaradio::hud::OverlayError::none ||
            current.owner_exited) {
            break;
        }
    }
    if (!ready) {
        std::ostringstream message;
        message << "HUD owner did not become ready: "
                << diagnostics_line(owner->diagnostics());
        owner->request_stop();
        owner.reset();
        hook.restore();
        throw TestFailure(message.str());
    }
    std::shared_ptr<leonidaradio::hud::HudOverlay> observed = owner->overlay();
    CHECK(observed != nullptr);
    const auto running = owner->diagnostics();
    CHECK(running.overlay_started);
    CHECK(running.overlay.worker_exited == false);
    observed.reset();
    CHECK(captured_occurrences(logs, "event=hud result=ok") == 1);

    const ULONGLONG stop_started = GetTickCount64();
    owner->request_stop();
    CHECK(GetTickCount64() - stop_started < kStopCallbackBudgetMs);
    CHECK(WaitForSingleObject(g_worker_entered, 3000) == WAIT_OBJECT_0);

    const ULONGLONG stalled_started = GetTickCount64();
    const bool reported_exited = owner->wait_until_exited(kSlowWorkerMs);
    const ULONGLONG stalled_elapsed = GetTickCount64() - stalled_started;
    const auto stalled = owner->diagnostics();
    CHECK(stalled_elapsed >= kSlowWorkerMs - 100);
    CHECK(!reported_exited);
    CHECK(!stalled.owner_exited);
    CHECK(WaitForSingleObject(g_worker_release, 0) == WAIT_TIMEOUT);

    SetEvent(g_worker_release);
    CHECK(owner->wait_until_exited(5000));
    const auto finished = owner->diagnostics();
    CHECK(finished.owner_exited);
    CHECK(finished.state == leonidaradio::runtime::HudOwnerState::stopped);
    owner.reset();
    hook.restore();
    CloseHandle(g_worker_entered);
    g_worker_entered = nullptr;
    CloseHandle(g_worker_release);
    g_worker_release = nullptr;
}

void test_late_external_overlay_reference_keeps_owner_pinned() {
    require_desktop_environment();
    install_installed_font_fixture();

    LogCapture logs;
    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    CHECK(owner->start(GetModuleHandleW(nullptr), &capture_log, &logs));
    bool ready = false;
    const ULONGLONG ready_deadline = GetTickCount64() + 8000;
    while (GetTickCount64() < ready_deadline) {
        if (owner->wait_until_ready(100)) {
            ready = true;
            break;
        }
        const auto current = owner->diagnostics();
        if (current.start_error != leonidaradio::hud::OverlayError::none ||
            current.owner_exited) {
            break;
        }
    }
    CHECK(ready);
    std::shared_ptr<leonidaradio::hud::HudOverlay> external = owner->overlay();
    CHECK(external != nullptr);
    CHECK(owner->diagnostics().overlay_started);
    CHECK(captured_occurrences(logs, "event=hud result=ok") == 1);

    owner->request_stop();
    bool worker_finished_while_external_held = false;
    const ULONGLONG worker_deadline = GetTickCount64() + 4000;
    while (GetTickCount64() < worker_deadline) {
        const auto current = owner->diagnostics();
        if (current.state == leonidaradio::runtime::HudOwnerState::stopped &&
            current.overlay.worker_exited) {
            worker_finished_while_external_held = true;
            break;
        }
        Sleep(10);
    }
    CHECK(worker_finished_while_external_held);
    CHECK(!owner->wait_until_exited(300));
    const auto pinned = owner->diagnostics();
    CHECK(!pinned.owner_exited);
    CHECK(pinned.state == leonidaradio::runtime::HudOwnerState::stopped);

    external.reset();
    CHECK(owner->wait_until_exited(5000));
    CHECK(owner->diagnostics().owner_exited);
    owner.reset();
}

}  // namespace

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const std::string scenario = argc >= 2 ? argv[1] : "slow-worker-exit";
    try {
        if (scenario == "early-stop-before-overlay") {
            test_early_stop_before_overlay_launch();
        } else if (scenario == "overlay-event-failure") {
            test_overlay_event_creation_failure_releases_owner();
        } else if (scenario == "font-initialization-failure") {
            test_real_font_initialization_failure();
        } else if (scenario == "diagnostics-do-not-deadlock") {
            test_diagnostics_do_not_deadlock();
        } else if (scenario == "slow-worker-exit") {
            test_slow_worker_keeps_exit_observer_alive();
        } else if (scenario == "late-external-overlay-reference") {
            test_late_external_overlay_reference_keeps_owner_pinned();
        } else {
            std::cerr << "unknown scenario: " << scenario << "\n";
            return 2;
        }
        std::cout << "PASS: hud owner " << scenario << "\n";
        return 0;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: hud owner " << scenario << ": " << error.what() << "\n";
        return 1;
    }
}
