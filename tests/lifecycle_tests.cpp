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

fs::path executable_dir() {
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    CHECK(length > 0 && length < std::size(buffer));
    return fs::path(std::wstring(buffer, length)).parent_path();
}

InstallPaths prepare_install(const std::wstring& scenario, const fs::path& source_plugin) {
    InstallPaths paths;
    paths.root = executable_dir() / L"test-artifacts" / scenario;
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
    CHECK(fake_load_plugin(plugin.c_str()) == 1);
    fake_run_ticks(2);
}

void scenario_duplicate_start(const fs::path& source_plugin) {
    const InstallPaths paths = prepare_install(L"duplicate-start", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok"));
    const uint32_t first_registrations = fake_script_registrations();
    CHECK(first_registrations == 1);

    fake_reload_all();
    CHECK(fake_unload_handler_calls() == 1);
    CHECK(contains(host_logs(), "event=shutdown result=ok reason=reload"));
    CHECK(fake_script_unregistrations() >= 1);

    load_and_start(paths.plugin);
    CHECK(fake_script_registrations() == 2);
    CHECK(fake_active_scripts() == 1);
    CHECK(occurrences(host_logs(), "event=init result=ok") == 2);
    CHECK(occurrences(host_logs(), "event=shutdown result=ok reason=reload") == 1);

    fake_reload_all();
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
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok hook=0.31.0 compatible=yes"));
}

fs::path current_executable() {
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    CHECK(length > 0 && length < std::size(buffer));
    return fs::path(std::wstring(buffer, length));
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
            } else if (scenario == L"future-hook-version") {
                scenario_future_hook_version(plugin);
            } else if (scenario == L"unsupported-hook-version") {
                scenario_unsupported_hook_version(plugin);
            } else if (scenario == L"process-exit") {
                scenario_process_exit(plugin);
            } else {
                std::cerr << "unknown scenario\n";
                return 2;
            }
        } else {
            return 2;
        }
        fake_reload_all();
        CHECK(fake_active_scripts() == 0);
        CHECK(fake_invalid_script_waits() == 0);
        std::cout << "PASS: scenario\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: scenario: " << error.what() << "\n";
        return 1;
    }
}
