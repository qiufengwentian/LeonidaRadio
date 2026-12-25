#include "import_hook.hpp"
#include "runtime/hud_owner.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using RealDestroyWindow = BOOL(WINAPI*)(HWND);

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

void install_installed_font_fixture() {
    wchar_t source_root[32768];
    const DWORD length = GetEnvironmentVariableW(
        L"LEONIDARADIO_SOURCE_DIR",
        source_root,
        static_cast<DWORD>(std::size(source_root)));
    CHECK(length > 0 && length < std::size(source_root));
    const fs::path source =
        fs::path(std::wstring(source_root, length)) / L"demos" / L"hud" / kFontName;
    const fs::path destination =
        current_executable().parent_path() / L"LeonidaRadio" / L"fonts" / kFontName;
    std::error_code error;
    fs::create_directories(destination.parent_path(), error);
    CHECK(!error);
    fs::copy_file(
        source, destination, fs::copy_options::overwrite_existing, error);
    CHECK(!error);
    CHECK(fs::exists(destination));
    CHECK(fs::file_size(source) == fs::file_size(destination));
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

    auto owner = std::make_unique<leonidaradio::runtime::HudOwner>();
    CHECK(owner->start(GetModuleHandleW(nullptr)));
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

    const ULONGLONG stop_started = GetTickCount64();
    owner->request_stop();
    CHECK(GetTickCount64() - stop_started < kStopCallbackBudgetMs);
    CHECK(WaitForSingleObject(g_worker_entered, 3000) == WAIT_OBJECT_0);

    const ULONGLONG stalled_started = GetTickCount64();
    const bool reported_exited =
        owner->wait_until_exited(kSlowWorkerMs);
    const ULONGLONG stalled_elapsed = GetTickCount64() - stalled_started;
    const auto stalled = owner->diagnostics();
    CHECK(stalled_elapsed >= kSlowWorkerMs - 100);
    CHECK(!reported_exited);
    CHECK(!stalled.owner_exited);
    CHECK(WaitForSingleObject(g_worker_release, 0) == WAIT_TIMEOUT);

    SetEvent(g_worker_release);
    CHECK(owner->wait_until_exited(5000));
    CHECK(owner->diagnostics().owner_exited);
    owner.reset();
    hook.restore();
    CloseHandle(g_worker_entered);
    g_worker_entered = nullptr;
    CloseHandle(g_worker_release);
    g_worker_release = nullptr;
}

}  // namespace

int main() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try {
        test_slow_worker_keeps_exit_observer_alive();
        std::cout << "PASS: hud owner lifecycle\n";
        return 0;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: hud owner lifecycle: " << error.what() << "\n";
        return 1;
    }
}
