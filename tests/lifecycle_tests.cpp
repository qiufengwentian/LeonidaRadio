#include "fake_vicehook_api.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
constexpr uint64_t kMaxLifecycleLogBytes = 1024u * 1024u;
constexpr double kMaxUnloadHandlerMs = 50.0;
constexpr DWORD kSlowHostLogMs = 120;

class TestFailure : public std::runtime_error {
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

bool wait_for_host_log(const std::string& needle, uint32_t count, unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        if (occurrences(host_logs(), needle) >= count) {
            return true;
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return false;
        }
        Sleep(10);
    }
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

struct ShutdownObservation {
    uint32_t host_shutdown_lines = 0;
    uint32_t failures = 0;
};

void observe_shutdown_host_call(void* raw) noexcept {
    auto& observation = *static_cast<ShutdownObservation*>(raw);
    try {
        const uint32_t count = fake_host_log_count();
        const char* current = fake_host_log_at(count - 1);
        if (current == nullptr || !contains(current, "event=shutdown")) {
            return;
        }
        ++observation.host_shutdown_lines;
        // Model a contended host logger. The SDK unload handler must not wait
        // for it. Detach may return while the worker finishes asynchronously.
        Sleep(kSlowHostLogMs);
    } catch (...) {
        ++observation.failures;
    }
}

fs::path rotated_log_path(const InstallPaths& paths) {
    return paths.log_file.parent_path() / L"leonidaradio.old.log";
}

void scenario_bounded_reload_log(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"bounded-reload-log", source_plugin);
    seed_log(paths.log_file, kMaxLifecycleLogBytes - 120u);
    const fs::path rotated = rotated_log_path(paths);
    CHECK(!fs::exists(rotated));

    ShutdownObservation observation;
    fake_set_host_log_observer(&observe_shutdown_host_call, &observation);

    load_and_start(paths.plugin);
    CHECK(present_file_size(paths.log_file) <= kMaxLifecycleLogBytes);
    CHECK(!fs::exists(rotated));
    const std::string before_reload = read_text(paths.log_file);
    CHECK(contains(before_reload, "event=init result=ok"));
    CHECK(!contains(before_reload, "event=shutdown"));

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(observation.failures == 0);
    CHECK(observation.host_shutdown_lines == 1);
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
    CHECK(observation.failures == 0);
    CHECK(observation.host_shutdown_lines == 2);
    CHECK(fake_max_unload_handler_ms() < kMaxUnloadHandlerMs);
    CHECK(present_file_size(rotated) <= kMaxLifecycleLogBytes);
    CHECK(present_file_size(paths.log_file) <= kMaxLifecycleLogBytes);
    const std::string second_cycle = read_text(paths.log_file);
    CHECK(occurrences(second_cycle, "event=init result=ok") == 1);
    CHECK(occurrences(second_cycle, "event=shutdown result=ok reason=reload") == 2);
    fake_set_host_log_observer(nullptr, nullptr);
}

void scenario_reload_resource_cleanup(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"reload-resource-cleanup", source_plugin);

    // Warm up loader and CRT allocations before taking the handle baseline.
    for (int cycle = 0; cycle < 2; ++cycle) {
        load_and_start(paths.plugin);
        reload_and_wait();
    }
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
    CHECK(occurrences(host_logs(), "event=shutdown result=ok reason=reload") == kTotalCycles);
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
    CHECK(wait_for_host_log("event=shutdown result=ok reason=reload", 1, 1000));
    Sleep(120);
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
    CHECK(wait_for_host_log("event=shutdown result=ok reason=reload", 2, 1000));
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

void scenario_duplicate_start(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"duplicate-start", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok"));
    const uint32_t first_registrations = fake_script_registrations();
    CHECK(first_registrations == 1);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    CHECK(fake_unload_handler_calls() == 1);
    CHECK(contains(host_logs(), "event=shutdown result=ok reason=reload"));
    CHECK(fake_script_unregistrations() >= 1);

    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 2);
    CHECK(fake_active_scripts() == 1);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 2);
    CHECK(occurrences(host_logs(), "event=shutdown result=ok reason=reload") == 1);

    fake_reload_all();
    CHECK(fake_wait_for_unloads(3000) == 1);
    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 3);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 3);
    CHECK(occurrences(host_logs(), "event=shutdown result=ok reason=reload") == 2);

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
    CHECK(occurrences(host_logs(), "event=shutdown result=ok reason=reload") == 1);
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
    CHECK(contains(host_logs(), "event=shutdown result=skipped reason=not_running"));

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
    CHECK(contains(host_logs(), "event=shutdown result=ok reason=reload"));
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

    ShutdownObservation observation;
    fake_set_host_log_observer(&observe_shutdown_host_call, &observation);
    fake_reload_all();
    // The unload handler has returned, but the worker is still writing the
    // shutdown notice through the slow host logger when the process exits.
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
            } else if (scenario == L"duplicate-start") {
                scenario_duplicate_start(plugin);
            } else if (scenario == L"duplicate-load") {
                scenario_duplicate_load(plugin);
            } else if (scenario == L"unload-before-first-tick") {
                scenario_unload_before_first_tick(plugin);
            } else if (scenario == L"initialization-failure") {
                scenario_initialization_failure(plugin);
            } else if (scenario == L"bounded-reload-log") {
                scenario_bounded_reload_log(plugin);
            } else if (scenario == L"log-contention") {
                scenario_log_contention(plugin);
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
    } catch (const std::exception& error) {
        std::cerr << "FAIL: scenario: " << error.what() << "\n";
        return 1;
    }
}
