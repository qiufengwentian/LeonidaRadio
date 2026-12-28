#include "fake_vicehook_api.h"
#include "import_hook.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using RealGetModuleHandleExW = BOOL(WINAPI*)(DWORD, LPCWSTR, HMODULE*);
std::atomic<RealGetModuleHandleExW> g_real_get_module_handle_ex{nullptr};
std::atomic<LONG> g_get_module_handle_ex_calls{0};
constexpr uint64_t kMaxLifecycleLogBytes = 1024u * 1024u;
constexpr double kMaxUnloadHandlerMs = 50.0;
constexpr DWORD kMutexLeaseMs = 120;
constexpr DWORD kMutexContentionHoldMs = 240;
constexpr size_t kWorkerPathCapacity = 1024u;
constexpr size_t kLongInstallSegmentLength = 150u;
constexpr ULONGLONG kInitAppendBudgetMs = 750;
constexpr ULONGLONG kWorkerAppendBudgetMs = 500;
constexpr ULONGLONG kMinBudgetObservedMs = 180;
constexpr ULONGLONG kMaxBudgetSchedulingSlackMs = 400;
constexpr uint64_t kObservationHeadroomBytes = 4096u;
constexpr uint64_t kShutdownRotationReserveBytes = 32u;
constexpr char kHudRunning[] = "event=hud result=ok state=running";
constexpr char kHudFontMissing[] =
    "event=hud result=failed state=failed reason=font_file_not_found";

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

struct InstallPaths {
    fs::path root;
    fs::path install_dir;
    fs::path plugin;
    fs::path companion;
    fs::path log_file;
};

fs::path current_executable() {
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    CHECK(length > 0 && length < std::size(buffer));
    return fs::path(std::wstring(buffer, length));
}

InstallPaths prepare_install(const std::wstring& scenario, const fs::path& source_plugin) {
    InstallPaths paths;
    paths.root = current_executable().parent_path() / L"test-artifacts" / scenario;
    std::error_code error;
    fs::remove_all(paths.root, error);
    CHECK(!error);
    paths.install_dir = paths.root / L"install";
    fs::create_directories(paths.install_dir, error);
    CHECK(!error);
    paths.plugin = paths.install_dir / L"LeonidaRadio.asi";
    fs::copy_file(source_plugin, paths.plugin, fs::copy_options::overwrite_existing, error);
    CHECK(!error);
    paths.companion = paths.install_dir / L"LeonidaRadio";
    paths.log_file = paths.companion / L"logs" / L"leonidaradio.log";
    return paths;
}

InstallPaths prepare_long_install(
    const std::wstring& scenario,
    const fs::path& source_plugin) {
    InstallPaths paths;
    const fs::path short_root =
        current_executable().parent_path() / L"test-artifacts" / scenario;
    std::error_code error;
    fs::create_directories(short_root, error);
    CHECK(!error);
    const fs::path absolute_root = fs::absolute(short_root).lexically_normal();
    CHECK(absolute_root.wstring().rfind(L"\\\\?\\", 0) != 0);
    fs::path install_dir(L"\\\\?\\" + absolute_root.wstring());
    for (int index = 0; install_dir.wstring().size() <= kWorkerPathCapacity; ++index) {
        const std::wstring name = L"segment-" + std::to_wstring(index) + L"-";
        install_dir /= name + std::wstring(
            kLongInstallSegmentLength - name.size(),
            static_cast<wchar_t>(L'a' + index));
    }
    install_dir /= L"install";
    CHECK(install_dir.wstring().size() > kWorkerPathCapacity);
    fs::remove_all(install_dir, error);
    CHECK(!error);
    fs::create_directories(install_dir, error);
    CHECK(!error);
    paths.install_dir = install_dir;
    paths.plugin = install_dir / L"LeonidaRadio.asi";
    fs::copy_file(
        fs::path(L"\\\\?\\" + fs::absolute(source_plugin).wstring()),
        paths.plugin,
        fs::copy_options::overwrite_existing,
        error);
    CHECK(!error);
    paths.companion = install_dir / L"LeonidaRadio";
    paths.log_file = paths.companion / L"logs" / L"leonidaradio.log";
    return paths;
}

std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.is_open());
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

std::string read_text_retry(const fs::path& path, unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        try {
            return read_text(path);
        } catch (const TestFailure&) {
            if (GetTickCount64() - started >= timeout_ms) {
                throw;
            }
            Sleep(10);
        }
    }
}

uint64_t present_file_size(const fs::path& path) {
    std::error_code error;
    const uint64_t size = fs::file_size(path, error);
    CHECK(!error);
    return size;
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string quoted_command_path(const fs::path& value) {
    const std::wstring wide = value.wstring();
    std::string result = "\"";
    for (wchar_t character : wide) {
        CHECK(character >= 0x20 && character < 0x7F);
        result.push_back(static_cast<char>(character));
    }
    result.push_back('"');
    return result;
}

size_t occurrences(const std::string& text, const std::string& needle) {
    size_t count = 0;
    size_t offset = 0;
    while ((offset = text.find(needle, offset)) != std::string::npos) {
        ++count;
        offset += needle.size();
    }
    return count;
}

std::string host_logs() {
    std::string all;
    for (uint32_t index = 0; index < fake_host_log_count(); ++index) {
        const char* line = fake_host_log_at(index);
        CHECK(line != nullptr);
        all += line;
        all += "\n";
    }
    return all;
}

void scenario_initialize(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"initialize", source_plugin);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    CHECK(fake_script_registrations() == 1);
    CHECK(fake_unload_handler_registrations() == 1);
    CHECK(fake_host_log_count() == 0);
    CHECK(!fs::exists(paths.companion));

    fake_run_ticks(2);

    CHECK(fake_active_scripts() == 1);
    CHECK(fake_script_waits() >= 2);
    CHECK(fake_invalid_script_waits() == 0);
    const std::string forwarded = host_logs();
    CHECK(contains(forwarded, "event=init result=ok"));
    CHECK(contains(forwarded, "hook=0.31.0"));
    CHECK(fs::exists(paths.log_file));
    const std::string own = read_text(paths.log_file);
    CHECK(contains(own, "event=init result=ok"));

    fake_run_ticks(2);
    CHECK(fake_active_scripts() == 1);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 1);
}

void load_and_start(const fs::path& plugin) {
    CHECK(fake_load_plugin_fresh(plugin.c_str()) == 1);
    fake_run_ticks(2);
}

void reload_and_wait() {
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
}

bool try_contains_file(const fs::path& path, const std::string& needle) {
    try {
        const std::string contents = read_text(path);
        return contains(contents, needle);
    } catch (const TestFailure&) {
        return false;
    }
}

BOOL WINAPI fail_get_module_handle_ex_after_lifecycle_worker(
    DWORD flags,
    LPCWSTR name,
    HMODULE* module) noexcept {
    const LONG call =
        g_get_module_handle_ex_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (call >= 2) {
        SetLastError(ERROR_MOD_NOT_FOUND);
        return FALSE;
    }
    const RealGetModuleHandleExW real =
        g_real_get_module_handle_ex.load(std::memory_order_acquire);
    return real != nullptr ? real(flags, name, module) : FALSE;
}

bool wait_for_file(const fs::path& path, const std::string& needle, unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        if (try_contains_file(path, needle)) {
            return true;
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return false;
        }
        Sleep(10);
    }
}

bool wait_for_file_occurrences(
    const fs::path& path,
    const std::string& needle,
    size_t expected,
    unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        try {
            if (occurrences(read_text(path), needle) >= expected) {
                return true;
            }
        } catch (const TestFailure&) {
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return false;
        }
        Sleep(10);
    }
}

bool wait_for_host_occurrences(
    const std::string& needle,
    size_t expected,
    unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        if (occurrences(host_logs(), needle) >= expected) {
            return true;
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return false;
        }
        Sleep(10);
    }
}

void require_desktop_environment() {
    BOOL enabled = FALSE;
    const HRESULT composition = DwmIsCompositionEnabled(&enabled);
    if (FAILED(composition) || enabled == FALSE) {
        std::ostringstream message;
        message << "DWM composition unavailable (DwmIsCompositionEnabled=0x"
                << std::hex << static_cast<unsigned long>(composition)
                << ", enabled=" << (enabled != FALSE ? 1 : 0) << ")";
        throw EnvironmentPending(message.str());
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

void install_maple_font(const InstallPaths& paths) {
    wchar_t source_root[32768];
    const DWORD length = GetEnvironmentVariableW(
        L"LEONIDARADIO_SOURCE_DIR", source_root, static_cast<DWORD>(std::size(source_root)));
    CHECK(length > 0 && length < std::size(source_root));
    const fs::path source =
        fs::path(std::wstring(source_root, length)) / L"demos" / L"hud" / L"Maple.ttf";
    const fs::path destination = paths.companion / L"fonts" / L"Maple.ttf";
    std::error_code error;
    fs::create_directories(destination.parent_path(), error);
    CHECK(!error);
    fs::copy_file(
        source, destination, fs::copy_options::overwrite_existing, error);
    CHECK(!error);
    CHECK(fs::exists(destination));
    CHECK(present_file_size(source) == present_file_size(destination));
}

void scenario_hud_lifecycle(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"hud-lifecycle", source_plugin);
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=ok"));
    CHECK(wait_for_file(paths.log_file, kHudFontMissing, 8000));
    CHECK(wait_for_host_occurrences(kHudFontMissing, 1, 1200));
    CHECK(occurrences(host_logs(), "event=hud") == 1);
    CHECK(fake_unload_handler_registrations() == 1);

    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(fake_wait_for_unloads(8000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    const std::string own = read_text_retry(paths.log_file, 1200);
    CHECK(contains(own, kHudFontMissing));
    CHECK(!contains(own, kHudRunning));
    CHECK(contains(own, "event=shutdown result=ok reason=reload"));

    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(wait_for_file_occurrences(paths.log_file, kHudFontMissing, 2, 8000));
    CHECK(wait_for_host_occurrences(kHudFontMissing, 2, 1200));
    const std::string restarted = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(restarted, "event=init result=ok") == 2);
    CHECK(occurrences(restarted, kHudFontMissing) == 2);
    CHECK(!contains(restarted, kHudRunning));
}

void scenario_hud_lifecycle_installed(const fs::path& source_plugin) {
    require_desktop_environment();
    const InstallPaths paths = prepare_install(L"hud-lifecycle-installed", source_plugin);
    install_maple_font(paths);
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=ok"));
    CHECK(wait_for_file(paths.log_file, "event=hud", 8000));
    const std::string started = read_text_retry(paths.log_file, 1200);
    if (!contains(started, kHudRunning) ||
        !contains(started, "font_family=\"Maple Mono CN\"") ||
        !contains(started, "window_created=1") ||
        !contains(started, "graphics_ready=1") ||
        !contains(started, "backend=\"directcomposition-bgra-premultiplied\"")) {
        throw TestFailure(
            "HUD owner did not start with the installed Maple font:\n" + started);
    }
    CHECK(wait_for_host_occurrences(kHudRunning, 1, 1200));
    CHECK(occurrences(host_logs(), "event=hud") == 1);
    CHECK(fake_unload_handler_registrations() == 1);
    CHECK(!contains(read_text_retry(paths.log_file, 1200), "event=hud result=failed"));

    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(fake_wait_for_unloads(8000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    const std::string reloaded = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(reloaded, kHudRunning) == 1);
    CHECK(contains(reloaded, "event=shutdown result=ok reason=reload"));

    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(wait_for_file_occurrences(paths.log_file, kHudRunning, 2, 8000));
    CHECK(wait_for_host_occurrences(kHudRunning, 2, 1200));
    const std::string restarted = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(restarted, "event=init result=ok") == 2);
    CHECK(occurrences(restarted, kHudRunning) == 2);
    CHECK(!contains(restarted, "event=hud result=failed"));
}

void scenario_hud_owner_sync_failure(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_install(L"hud-owner-sync-failure", source_plugin);
    g_get_module_handle_ex_calls.store(0, std::memory_order_release);
    g_real_get_module_handle_ex.store(
        reinterpret_cast<RealGetModuleHandleExW>(
            GetProcAddress(GetModuleHandleW(L"KERNEL32.dll"), "GetModuleHandleExW")),
        std::memory_order_release);
    CHECK(g_real_get_module_handle_ex.load(std::memory_order_acquire) != nullptr);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    HMODULE plugin = GetModuleHandleW(paths.plugin.c_str());
    CHECK(plugin != nullptr);

    leonidaradio::test::ScopedImportHook hook;
    CHECK(hook.install(
        plugin,
        nullptr,
        "GetModuleHandleExW",
        reinterpret_cast<void*>(&fail_get_module_handle_ex_after_lifecycle_worker)));
    fake_run_ticks(5);
    CHECK(fake_active_scripts() == 1);

    constexpr char kOwnerUnavailable[] =
        "event=hud result=failed reason=owner_unavailable";
    const std::string forwarded = host_logs();
    const std::string own = read_text(paths.log_file);
    CHECK(g_get_module_handle_ex_calls.load(std::memory_order_acquire) == 2);
    CHECK(occurrences(forwarded, kOwnerUnavailable) == 1);
    CHECK(occurrences(own, kOwnerUnavailable) == 1);
    hook.restore();
}

void scenario_shared_presentation_fail_closed(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"shared-presentation-fail-closed", source_plugin);
    install_maple_font(paths);
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    if (!try_contains_file(paths.log_file, kHudRunning)) {
        require_desktop_environment();
    }
    CHECK(wait_for_file(paths.log_file, kHudRunning, 8000));
    struct TickUntil {
        std::string needle;
        size_t expected;
        unsigned int max_ticks;
    };
    const auto tick_until = [&](const TickUntil& goal) {
        for (unsigned int tick = 0; tick < goal.max_ticks; ++tick) {
            fake_run_ticks(1);
            Sleep(25);
            try {
                if (occurrences(read_text(paths.log_file), goal.needle) >= goal.expected) {
                    return;
                }
            } catch (const TestFailure&) {
            }
        }
        throw TestFailure("tick_until timed out waiting for " + goal.needle);
    };
    tick_until({"event=settings result=ok state=running", 1, 160});
    CHECK(wait_for_file(paths.log_file, "event=settings result=ok state=running", 8000));
    CHECK(wait_for_file(
        paths.log_file,
        "event=resources result=unavailable reason=no_selected_pack",
        8000));
    const std::string started = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(started, kHudRunning) == 1);
    CHECK(occurrences(started, "event=settings result=ok state=running") == 1);
    CHECK(occurrences(started, "event=resources result=unavailable reason=no_selected_pack") == 1);
    CHECK(!contains(started, "event=settings result=failed"));
    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(fake_wait_for_unloads(8000) == 1);
    CHECK(contains(read_text_retry(paths.log_file, 1200), "event=shutdown result=ok reason=reload"));
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(wait_for_file(paths.log_file, kHudRunning, 8000));
    tick_until({"event=settings result=ok state=running", 2, 160});
    CHECK(wait_for_file_occurrences(
        paths.log_file, "event=settings result=ok state=running", 2, 8000));
    const std::string restarted = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(restarted, kHudRunning) == 2);
    CHECK(occurrences(restarted, "event=settings result=ok state=running") == 2);
    CHECK(!contains(restarted, "event=settings result=failed"));
}

void seed_log(const fs::path& path, uint64_t size) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    CHECK(!error);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    CHECK(output.is_open());
    output << std::string(static_cast<size_t>(size), 'x');
    CHECK(output.good());
}

void append_fill(const fs::path& path, uint64_t bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::app);
    CHECK(output.is_open());
    output << std::string(static_cast<size_t>(bytes), 'y');
    CHECK(output.good());
}

std::wstring instance_mutex_name_for_directory(const fs::path& logs_directory) {
    uint64_t hash = 14695981039346656037ull;
    for (const wchar_t character : logs_directory.wstring()) {
        const wchar_t folded = character >= L'A' && character <= L'Z'
            ? static_cast<wchar_t>(character + (L'a' - L'A'))
            : character;
        hash ^= static_cast<uint64_t>(folded);
        hash *= 1099511628211ull;
    }
    wchar_t name[64]{};
    const int length = std::swprintf(
        name,
        std::size(name),
        L"Local\\LeonidaRadio.LifecycleLog.%016llx",
        static_cast<unsigned long long>(hash));
    CHECK(length > 0);
    return std::wstring(name, static_cast<size_t>(length));
}

// Models another instance that already owns the lifecycle log for this
// directory. The lock is a real Windows mutex, not a test-only hook.
class InstanceMutexHold final {
public:
    InstanceMutexHold(const fs::path& logs_directory, DWORD hold_ms) {
        hold_ms_ = hold_ms;
        const std::wstring name = instance_mutex_name_for_directory(logs_directory);
        mutex_ = CreateMutexW(nullptr, FALSE, name.c_str());
        CHECK(mutex_ != nullptr);
        acquired_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        release_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(acquired_ != nullptr);
        CHECK(release_ != nullptr);
        thread_ = CreateThread(
            nullptr,
            0,
            &InstanceMutexHold::thread_main,
            this,
            0,
            nullptr);
        CHECK(thread_ != nullptr);
        const DWORD ready = WaitForSingleObject(acquired_, 5000);
        if (ready != WAIT_OBJECT_0) {
            finish();
            CHECK(false);
        }
    }

    ~InstanceMutexHold() noexcept {
        finish();
    }

    InstanceMutexHold(const InstanceMutexHold&) = delete;
    InstanceMutexHold& operator=(const InstanceMutexHold&) = delete;

    void release() noexcept {
        finish();
    }

private:
    static DWORD WINAPI thread_main(void* raw) noexcept {
        auto* self = static_cast<InstanceMutexHold*>(raw);
        const DWORD owned = WaitForSingleObject(self->mutex_, INFINITE);
        if (owned != WAIT_OBJECT_0 && owned != WAIT_ABANDONED) {
            return 1;
        }
        SetEvent(self->acquired_);
        WaitForSingleObject(self->release_, self->hold_ms_);
        ReleaseMutex(self->mutex_);
        return 0;
    }

    void finish() noexcept {
        if (release_ != nullptr) {
            SetEvent(release_);
        }
        if (thread_ != nullptr) {
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
            thread_ = nullptr;
        }
        if (mutex_ != nullptr) {
            CloseHandle(mutex_);
            mutex_ = nullptr;
        }
        if (acquired_ != nullptr) {
            CloseHandle(acquired_);
            acquired_ = nullptr;
        }
        if (release_ != nullptr) {
            CloseHandle(release_);
            release_ = nullptr;
        }
    }

    DWORD hold_ms_ = 0;
    HANDLE mutex_ = nullptr;
    HANDLE acquired_ = nullptr;
    HANDLE release_ = nullptr;
    HANDLE thread_ = nullptr;
};

struct BlockingHostLog {
    HANDLE entered = nullptr;
    HANDLE release = nullptr;
    HANDLE finished = nullptr;
    std::atomic<uint32_t> shutdown_calls{0};
    std::atomic<uint32_t> failures{0};
};

void block_shutdown_host_call(void* raw) noexcept {
    auto& block = *static_cast<BlockingHostLog*>(raw);
    try {
        const uint32_t count = fake_host_log_count();
        const char* current = count > 0 ? fake_host_log_at(count - 1) : nullptr;
        if (current == nullptr || !contains(current, "event=shutdown")) {
            return;
        }
        ++block.shutdown_calls;
        SetEvent(block.entered);
        WaitForSingleObject(block.release, 30000);
        SetEvent(block.finished);
    } catch (...) {
        ++block.failures;
    }
}

void scenario_worker_start_failure(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_long_install(L"worker-start-failure", source_plugin);
    CHECK(fake_load_plugin_fresh(paths.plugin.c_str()) == 1);
    fake_run_ticks(2);
    CHECK(fake_active_scripts() == 1);
    CHECK(fake_invalid_script_waits() == 0);
    CHECK(contains(
        host_logs(),
        "event=init result=failed reason=worker_unavailable hook=0.31.0"));
    CHECK(occurrences(host_logs(), "event=init result=failed") == 1);
    CHECK(!contains(host_logs(), "event=init result=ok"));
    CHECK(fs::exists(paths.log_file));
    const std::string own = read_text(paths.log_file);
    CHECK(contains(
        own,
        "event=init result=failed reason=worker_unavailable hook=0.31.0"));
    CHECK(!contains(own, "event=init result=ok"));
    CHECK(occurrences(own, "event=init result=failed") == 1);

    // Failure is final for this loaded copy and does not keep retrying on tick.
    fake_run_ticks(2);
    CHECK(occurrences(host_logs(), "event=init result=failed") == 1);

    // Reload cleans up the failed load and the same failure is reported again.
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(
        host_logs(),
        "event=init result=failed reason=worker_unavailable hook=0.31.0"));
    CHECK(occurrences(host_logs(), "event=init result=failed") == 2);
    CHECK(!contains(host_logs(), "event=init result=ok"));
    const std::string second = read_text(paths.log_file);
    CHECK(occurrences(second, "event=init result=failed") == 2);
    CHECK(!contains(second, "event=init result=ok"));
}

void scenario_reload_with_blocked_host_log(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_install(L"reload-with-blocked-host-log", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));

    BlockingHostLog block;
    block.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    block.release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    block.finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(block.entered != nullptr && block.release != nullptr &&
        block.finished != nullptr);
    fake_set_host_log_observer(&block_shutdown_host_call, &block);
    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    const bool unloaded = fake_wait_for_unloads(900) == 1;
    const uint32_t blocked_calls = block.shutdown_calls.load();
    const bool entered = WaitForSingleObject(block.entered, 0) == WAIT_OBJECT_0;
    fake_set_host_log_observer(nullptr, nullptr);
    SetEvent(block.release);
    if (entered) {
        WaitForSingleObject(block.finished, 5000);
    }
    CloseHandle(block.entered);
    CloseHandle(block.release);
    CloseHandle(block.finished);

    // The blocked host logger must not pin the old module: within a short
    // bound the old copy is unmapped and the reload's own log result is on
    // disk independently of ViceHook's unbounded logLine call.
    CHECK(!entered);
    CHECK(blocked_calls == 0);
    CHECK(block.failures.load() == 0);
    CHECK(unloaded);
    CHECK(wait_for_file(paths.log_file, "event=shutdown result=ok reason=reload", 1200));
    const std::string after_reload = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(after_reload, "event=init result=ok") == 1);
    CHECK(occurrences(after_reload, "event=shutdown result=ok reason=reload") == 1);
}

fs::path rotated_log_path(const InstallPaths& paths) {
    return paths.log_file.parent_path() / L"leonidaradio.old.log";
}

void scenario_bounded_reload_log(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"bounded-reload-log", source_plugin);
    // Leave enough room for the initial lifecycle record and the production
    // environment/channel observation batch that follows the first wait tick.
    seed_log(paths.log_file, kMaxLifecycleLogBytes - kObservationHeadroomBytes);
    const fs::path rotated = rotated_log_path(paths);
    CHECK(!fs::exists(rotated));

    load_and_start(paths.plugin);
    CHECK(present_file_size(paths.log_file) <= kMaxLifecycleLogBytes);
    CHECK(!fs::exists(rotated));
    const std::string before_reload = read_text(paths.log_file);
    CHECK(contains(before_reload, "event=init result=ok"));
    CHECK(!contains(before_reload, "event=shutdown"));

    // Simulate observations filling the bounded log before the unload notice.
    // Its record exceeds the remaining room, so the worker must rotate without
    // crossing the per-file bound, and its notice must reach the new file.
    const uint64_t occupied = present_file_size(paths.log_file);
    CHECK(occupied < kMaxLifecycleLogBytes - kShutdownRotationReserveBytes);
    append_fill(
        paths.log_file,
        kMaxLifecycleLogBytes - kShutdownRotationReserveBytes - occupied);
    CHECK(present_file_size(paths.log_file) ==
        kMaxLifecycleLogBytes - kShutdownRotationReserveBytes);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(fs::exists(rotated));
    CHECK(present_file_size(rotated) <= kMaxLifecycleLogBytes);
    CHECK(present_file_size(paths.log_file) <= kMaxLifecycleLogBytes);
    const std::string rotated_contents = read_text(rotated);
    const std::string after_reload = read_text(paths.log_file);
    CHECK(contains(rotated_contents, "event=init result=ok"));
    CHECK(!contains(rotated_contents, "event=shutdown"));
    CHECK(contains(after_reload, "event=shutdown result=ok reason=reload"));
    CHECK(!contains(after_reload, "event=init result=ok"));

    load_and_start(paths.plugin);
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(present_file_size(rotated) <= kMaxLifecycleLogBytes);
    CHECK(present_file_size(paths.log_file) <= kMaxLifecycleLogBytes);
    const std::string second_cycle = read_text(paths.log_file);
    CHECK(occurrences(second_cycle, "event=init result=ok") == 1);
    CHECK(occurrences(second_cycle, "event=shutdown result=ok reason=reload") == 2);
}

void scenario_reload_resource_cleanup(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"reload-resource-cleanup", source_plugin);

    // Windows initializes process-wide tracing, COM and window resources
    // lazily on the first real overlay attempt. Wait for that attempt to
    // report its own failure before sampling the cleanup baseline.
    load_and_start(paths.plugin);
    CHECK(wait_for_host_occurrences(kHudFontMissing, 1, 1200));
    reload_and_wait();

    // Keep the second warmup cycle for per-load loader and CRT allocations.
    load_and_start(paths.plugin);
    reload_and_wait();
    DWORD baseline = 0;
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &baseline) != 0);

    constexpr uint32_t kCycles = 8;
    for (uint32_t cycle = 0; cycle < kCycles; ++cycle) {
        load_and_start(paths.plugin);
        reload_and_wait();
    }
    DWORD after = 0;
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &after) != 0);
    constexpr uint32_t kTotalCycles = 2 + kCycles;
    CHECK(occurrences(host_logs(), "event=init result=ok") == kTotalCycles);
    CHECK(occurrences(read_text(paths.log_file), "event=shutdown result=ok reason=reload") == kTotalCycles);
    CHECK(after <= baseline + 2);
}

void scenario_log_contention(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"log-contention", source_plugin);
    load_and_start(paths.plugin);
    const std::string initial = read_text(paths.log_file);

    // A byte-range lock is enforced even though the plugin may already have an
    // open handle, so it produces real contention for both old and new code.
    HANDLE file = CreateFileW(
        paths.log_file.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    OVERLAPPED overlap{};
    CHECK(LockFileEx(
        file,
        LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
        0,
        MAXDWORD,
        MAXDWORD,
        &overlap));

    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    Sleep(200);
    CHECK(present_file_size(paths.log_file) == initial.size());
    CHECK(UnlockFileEx(file, 0, MAXDWORD, MAXDWORD, &overlap));
    CloseHandle(file);

    // The handler has returned, but the worker must retry transient contention
    // and persist the shutdown record instead of losing it.
    CHECK(wait_for_file(paths.log_file, "event=shutdown result=ok reason=reload", 1200));
    CHECK(fake_wait_for_unloads(3000) == 1);
    const std::string after_transient = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(after_transient, "event=init result=ok") == 1);
    CHECK(occurrences(after_transient, "event=shutdown result=ok reason=reload") == 1);

    // Persistent contention must still let the worker give up, release the
    // final module reference and unload the old copy within a bounded time.
    load_and_start(paths.plugin);
    const std::string before_persistent = read_text(paths.log_file);
    file = CreateFileW(
        paths.log_file.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    OVERLAPPED persistent_overlap{};
    CHECK(LockFileEx(
        file,
        LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
        0,
        MAXDWORD,
        MAXDWORD,
        &persistent_overlap));
    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(present_file_size(paths.log_file) == before_persistent.size());
    CHECK(UnlockFileEx(file, 0, MAXDWORD, MAXDWORD, &persistent_overlap));
    CloseHandle(file);

    load_and_start(paths.plugin);
    reload_and_wait();
    const std::string resumed = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(resumed, "event=init result=ok") == 3);
    CHECK(occurrences(resumed, "event=shutdown result=ok reason=reload") == 2);
}

void scenario_instance_mutex_init_retry(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_install(L"instance-mutex-init-retry", source_plugin);
    CHECK(fake_load_plugin_fresh(paths.plugin.c_str()) == 1);
    InstanceMutexHold holder(paths.log_file.parent_path(), kMutexContentionHoldMs);
    const ULONGLONG started = GetTickCount64();
    fake_run_ticks(2);
    const ULONGLONG elapsed = GetTickCount64() - started;

    CHECK(elapsed >= static_cast<ULONGLONG>(kMutexLeaseMs) + 40);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
    CHECK(!contains(host_logs(), "event=init result=failed"));
    CHECK(fake_active_scripts() == 1);
    CHECK(fake_invalid_script_waits() == 0);
    const std::string initialized = read_text(paths.log_file);
    CHECK(occurrences(initialized, "event=init result=ok") == 1);
    holder.release();

    reload_and_wait();
    CHECK(wait_for_file(paths.log_file, "event=shutdown result=ok reason=reload", 1200));
    const std::string completed = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(completed, "event=init result=ok") == 1);
    CHECK(occurrences(completed, "event=shutdown result=ok reason=reload") == 1);
}

void scenario_instance_mutex_reload_retry(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_install(L"instance-mutex-reload-retry", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
    CHECK(contains(read_text(paths.log_file), "event=init result=ok"));

    InstanceMutexHold holder(paths.log_file.parent_path(), INFINITE);
    const ULONGLONG started = GetTickCount64();
    fake_reload_all();
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    Sleep(kMutexContentionHoldMs);
    // The mutex was held for longer than one lease but released inside the
    // worker's budget. Only a worker waiting on that real lock still has its
    // module reference at this point.
    CHECK(GetTickCount64() - started > kMutexLeaseMs);
    CHECK(fake_wait_for_unloads(1) == 0);
    holder.release();

    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(wait_for_file(paths.log_file, "event=shutdown result=ok reason=reload", 1200));
    const std::string completed = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(completed, "event=init result=ok") == 1);
    CHECK(occurrences(completed, "event=shutdown result=ok reason=reload") == 1);
}

void scenario_instance_mutex_budget_exhausted(const fs::path& source_plugin) {
    const InstallPaths paths =
        prepare_install(L"instance-mutex-budget-exhausted", source_plugin);

    // Initialization must consume its 750 ms budget rather than fail after one
    // 120 ms lease, then report the failure and leave the script responsive.
    {
        InstanceMutexHold holder(paths.log_file.parent_path(), INFINITE);
        CHECK(fake_load_plugin_fresh(paths.plugin.c_str()) == 1);
        const ULONGLONG started = GetTickCount64();
        fake_run_ticks(2);
        const ULONGLONG elapsed = GetTickCount64() - started;
        CHECK(elapsed >= kInitAppendBudgetMs - kMinBudgetObservedMs);
        CHECK(elapsed <= kInitAppendBudgetMs + kMaxBudgetSchedulingSlackMs);
        CHECK(contains(
            host_logs(),
            "event=init result=failed reason=log_write_failed hook=0.31.0"));
        CHECK(!contains(host_logs(), "event=init result=ok"));
        CHECK(fake_active_scripts() == 1);
        CHECK(fake_script_waits() >= 2);
        CHECK(fake_invalid_script_waits() == 0);
        CHECK(fs::exists(paths.log_file));
        CHECK(present_file_size(paths.log_file) == 0);
        holder.release();
    }
    reload_and_wait();
    CHECK(!contains(host_logs(), "event=shutdown"));
    CHECK(!contains(read_text(paths.log_file), "event=shutdown"));

    // A running instance writes its initialization record after the holder is
    // gone. Reload then keeps the lock for the worker's entire 500 ms budget.
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
    const std::string before_reload = read_text(paths.log_file);
    CHECK(contains(before_reload, "event=init result=ok"));
    const DWORD unload_handler_started = GetTickCount();
    {
        InstanceMutexHold holder(paths.log_file.parent_path(), INFINITE);
        const ULONGLONG started = GetTickCount64();
        fake_reload_all();
        CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
        CHECK(fake_wait_for_unloads(3000) == 1);
        const ULONGLONG elapsed = GetTickCount64() - started;
        CHECK(elapsed >= kWorkerAppendBudgetMs - kMinBudgetObservedMs);
        CHECK(elapsed <= kWorkerAppendBudgetMs + kMaxBudgetSchedulingSlackMs);
        CHECK(present_file_size(paths.log_file) == before_reload.size());
        CHECK(!contains(read_text(paths.log_file), "event=shutdown"));
        CHECK(GetTickCount() - unload_handler_started < 3000);
        holder.release();
    }
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
    reload_and_wait();
    CHECK(wait_for_file(paths.log_file, "event=shutdown result=ok reason=reload", 1200));
    const std::string recovered = read_text_retry(paths.log_file, 1200);
    CHECK(occurrences(recovered, "event=init result=ok") == 2);
    CHECK(occurrences(recovered, "event=shutdown result=ok reason=reload") == 1);
}

void scenario_duplicate_start(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"duplicate-start", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok"));
    const uint32_t first_registrations = fake_script_registrations();
    CHECK(first_registrations == 1);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    CHECK(fake_script_unregistrations() >= 1);

    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 2);
    CHECK(fake_active_scripts() == 1);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 2);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 3);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 3);

    const std::string own = read_text(paths.log_file);
    CHECK(occurrences(own, "event=init result=ok") == 3);
    CHECK(occurrences(own, "event=shutdown result=ok reason=reload") == 2);
}

void scenario_duplicate_load(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"duplicate-load", source_plugin);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    fake_run_ticks(4);
    CHECK(fake_active_scripts() == 1);
    CHECK(fake_invalid_script_waits() == 0);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 1);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_active_scripts() == 0);
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(occurrences(read_text(paths.log_file), "event=init result=ok") == 2);
}

void scenario_unload_before_first_tick(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"unload-before-first-tick", source_plugin);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_active_scripts() == 0);
    CHECK(fake_unload_handler_calls() == 1);
    CHECK(fake_invalid_script_waits() == 0);
    CHECK(!fs::exists(paths.companion));
    load_and_start(paths.plugin);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(read_text(paths.log_file), "event=init result=ok"));
}

void scenario_initialization_failure(const fs::path& source_plugin) {
    InstallPaths paths = prepare_install(L"initialization-failure", source_plugin);
    std::ofstream blocker(paths.companion, std::ios::binary);
    blocker << "block companion directory";
    blocker.close();
    CHECK(fs::is_regular_file(paths.companion));

    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    fake_run_ticks(3);
    CHECK(fake_active_scripts() == 1);
    CHECK(fake_script_waits() >= 3);
    CHECK(fake_invalid_script_waits() == 0);
    CHECK(contains(host_logs(), "event=init result=failed reason=log_unavailable"));
    CHECK(occurrences(host_logs(), "event=init result=failed") == 1);
    CHECK(!fs::exists(paths.log_file));

    fake_run_ticks(2);
    CHECK(occurrences(host_logs(), "event=init result=failed") == 1);
    CHECK(fake_active_scripts() == 1);

    std::error_code error;
    fs::remove(paths.companion, error);
    CHECK(!error);
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    CHECK(!contains(host_logs(), "event=shutdown"));

    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 2);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
    const std::string own = read_text(paths.log_file);
    CHECK(contains(own, "event=init result=ok hook=0.31.0 compatible=yes"));
    CHECK(!contains(own, "event=init result=failed"));
}

void scenario_future_hook_version(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"future-hook", source_plugin);
    fake_set_hook_version(0x010203u);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=1.2.3 compatible=yes"));
    CHECK(contains(read_text(paths.log_file), "hook=1.2.3 compatible=yes"));
}

void scenario_released_hook_version(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"released-hook", source_plugin);
    fake_set_hook_version(0x002000u);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.32.0 compatible=yes"));
    CHECK(contains(read_text(paths.log_file), "hook=0.32.0 compatible=yes"));

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(contains(read_text(paths.log_file), "event=shutdown result=ok reason=reload"));
    load_and_start(paths.plugin);
    CHECK(occurrences(host_logs(), "event=init result=ok hook=0.32.0 compatible=yes") == 2);
}

void scenario_unsupported_hook_version(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"old-hook", source_plugin);
    fake_set_hook_version(0x001E00u);
    CHECK(fake_load_plugin(paths.plugin.c_str()) == 1);
    fake_run_ticks(2);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=failed reason=unsupported_vicehook hook=0.30.0"));
    CHECK(contains(read_text(paths.log_file), "event=init result=failed reason=unsupported_vicehook hook=0.30.0"));

    fake_set_hook_version(0x001F00u);
    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
}

std::wstring quote_argument(const std::wstring& value) {
    std::wstring quoted = L"\"";
    for (wchar_t character : value) {
        if (character == L'"') {
            quoted += L'\\';
        }
        quoted += character;
    }
    quoted += L'"';
    return quoted;
}

void scenario_child_process_exit(const fs::path& plugin, const fs::path& exit_record) {
    fake_attach_exit_record(exit_record.c_str());
    CHECK(fake_load_plugin(plugin.c_str()) == 1);
    fake_run_ticks(1);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=ok"));
    ExitProcess(0);
}

void scenario_child_process_exit_during_reload(
    const fs::path& plugin,
    const fs::path& exit_record) {
    fake_attach_exit_record(exit_record.c_str());
    CHECK(fake_load_plugin(plugin.c_str()) == 1);
    fake_run_ticks(1);
    CHECK(fake_active_scripts() == 1);
    CHECK(contains(host_logs(), "event=init result=ok"));

    fake_reload_all();
    // The unload handler has returned while the worker may still be writing
    // the shutdown notice when the process exits.
    ExitProcess(0);
}

void scenario_process_exit(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"process-exit", source_plugin);
    const fs::path exit_record = paths.root / L"host-exit-record.txt";
    std::wstring command = quote_argument(current_executable().wstring()) +
        L" child-exit " + quote_argument(paths.plugin.wstring()) +
        L" " + quote_argument(exit_record.wstring());
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(
        nullptr,
        mutable_command.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        nullptr,
        &startup,
        &process) != 0);
    const DWORD wait_result = WaitForSingleObject(process.hProcess, 15000);
    DWORD exit_code = 1;
    if (wait_result == WAIT_OBJECT_0) {
        GetExitCodeProcess(process.hProcess, &exit_code);
    } else {
        // The handle belongs to the child created above. Reap it on failure.
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CHECK(wait_result == WAIT_OBJECT_0);
    CHECK(exit_code == 0);

    const std::string evidence = read_text(exit_record);
    CHECK(contains(evidence, "scriptUnregister module="));
    CHECK(contains(evidence, "unload_handler_calls=0"));
    CHECK(contains(evidence, "active_scripts=0"));

    const std::string own = read_text(paths.log_file);
    CHECK(contains(own, "event=init result=ok hook=0.31.0 compatible=yes"));
    CHECK(!contains(own, "event=shutdown"));
}

void scenario_process_exit_during_reload(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"process-exit-during-reload", source_plugin);
    const fs::path exit_record = paths.root / L"host-reload-exit-record.txt";
    std::wstring command = quote_argument(current_executable().wstring()) +
        L" child-exit-during-reload " + quote_argument(paths.plugin.wstring()) +
        L" " + quote_argument(exit_record.wstring());
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(
        nullptr,
        mutable_command.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        nullptr,
        &startup,
        &process) != 0);
    const DWORD wait_result = WaitForSingleObject(process.hProcess, 15000);
    DWORD exit_code = 1;
    if (wait_result == WAIT_OBJECT_0) {
        GetExitCodeProcess(process.hProcess, &exit_code);
    } else {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CHECK(wait_result == WAIT_OBJECT_0);
    CHECK(exit_code == 0);
    CHECK(contains(read_text(paths.log_file), "event=init result=ok"));
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc < 2) {
        std::cerr << "usage: leonidaradio_lifecycle_tests <scenario> <plugin.asi>\n";
        return 2;
    }
    const std::wstring scenario = argv[1];
    try {
        if (scenario == L"child-exit") {
            CHECK(argc >= 4);
            scenario_child_process_exit(argv[2], argv[3]);
        } else if (scenario == L"child-exit-during-reload") {
            CHECK(argc >= 4);
            scenario_child_process_exit_during_reload(argv[2], argv[3]);
        } else if (argc >= 3) {
            const fs::path plugin = argv[2];
            if (scenario == L"initialize") {
                scenario_initialize(plugin);
            } else if (scenario == L"hud-lifecycle") {
                scenario_hud_lifecycle(plugin);
            } else if (scenario == L"hud-owner-sync-failure") {
                scenario_hud_owner_sync_failure(plugin);
            } else if (scenario == L"shared-presentation-fail-closed") {
                scenario_shared_presentation_fail_closed(plugin);
            } else if (scenario == L"hud-lifecycle-installed") {
                scenario_hud_lifecycle_installed(plugin);
            } else if (scenario == L"duplicate-start") {
                scenario_duplicate_start(plugin);
            } else if (scenario == L"duplicate-load") {
                scenario_duplicate_load(plugin);
            } else if (scenario == L"unload-before-first-tick") {
                scenario_unload_before_first_tick(plugin);
            } else if (scenario == L"initialization-failure") {
                scenario_initialization_failure(plugin);
            } else if (scenario == L"worker-start-failure") {
                scenario_worker_start_failure(plugin);
            } else if (scenario == L"reload-with-blocked-host-log") {
                scenario_reload_with_blocked_host_log(plugin);
            } else if (scenario == L"bounded-reload-log") {
                scenario_bounded_reload_log(plugin);
            } else if (scenario == L"log-contention") {
                scenario_log_contention(plugin);
            } else if (scenario == L"instance-mutex-init-retry") {
                scenario_instance_mutex_init_retry(plugin);
            } else if (scenario == L"instance-mutex-reload-retry") {
                scenario_instance_mutex_reload_retry(plugin);
            } else if (scenario == L"instance-mutex-budget-exhausted") {
                scenario_instance_mutex_budget_exhausted(plugin);
            } else if (scenario == L"reload-resource-cleanup") {
                scenario_reload_resource_cleanup(plugin);
            } else if (scenario == L"future-hook-version") {
                scenario_future_hook_version(plugin);
            } else if (scenario == L"released-hook-version") {
                scenario_released_hook_version(plugin);
            } else if (scenario == L"unsupported-hook-version") {
                scenario_unsupported_hook_version(plugin);
            } else if (scenario == L"process-exit") {
                scenario_process_exit(plugin);
            } else if (scenario == L"process-exit-during-reload") {
                scenario_process_exit_during_reload(plugin);
            } else {
                std::cerr << "unknown scenario\n";
                return 2;
            }
        } else {
            return 2;
        }
        fake_reload_all();
        CHECK(fake_wait_for_unloads(3000) == 1);
        CHECK(fake_active_scripts() == 0);
        CHECK(fake_invalid_script_waits() == 0);
        std::cout << "PASS: scenario\n";
        return 0;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: scenario: " << error.what() << "\n";
        return 1;
    }
}
