#include "fake_vicehook_api.h"

#include <windows.h>

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>

namespace {

namespace fs = std::filesystem;

int failures = 0;
int checks = 0;

void expect(bool condition, const char* message) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

fs::path repository_root() {
#ifdef LEONIDARADIO_SOURCE_DIR
    return fs::path(LEONIDARADIO_SOURCE_DIR);
#else
    return {};
#endif
}

bool copy_input_file(const fs::path& source, const fs::path& destination) {
    std::error_code error;
    fs::create_directories(destination.parent_path(), error);
    if (error) {
        return false;
    }
    fs::copy_file(source, destination, fs::copy_options::overwrite_existing, error);
    return !error;
}

std::string host_logs() {
    std::string combined;
    const std::uint32_t count = fake_host_log_count();
    for (std::uint32_t index = 0; index < count; ++index) {
        const char* line = fake_host_log_at(index);
        if (line == nullptr) {
            continue;
        }
        combined += line;
        combined.push_back('\n');
    }
    return combined;
}

struct WindowSearch {
    DWORD process_id = 0;
    int count = 0;
};

BOOL CALLBACK find_hud_windows(HWND window, LPARAM raw) {
    auto* search = reinterpret_cast<WindowSearch*>(raw);
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != search->process_id) {
        return TRUE;
    }
    wchar_t title[64]{};
    if (GetWindowTextW(window, title, static_cast<int>(std::size(title))) > 0 &&
        std::wstring(title) == L"LeonidaRadio HUD") {
        ++search->count;
    }
    return TRUE;
}

int hud_window_count() {
    WindowSearch search;
    search.process_id = GetCurrentProcessId();
    EnumWindows(&find_hud_windows, reinterpret_cast<LPARAM>(&search));
    return search.count;
}

DWORD process_handle_count() {
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count) == FALSE) {
        return 0;
    }
    return count;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: lifecycle_tests <caption-preview-asi> <output-dir>\n";
        return 2;
    }

    const fs::path root = repository_root();
    const fs::path official_catalog =
        root / ".tmp" / "upstream-v1.4.2-check" / "official-catalog" /
        "music.resource.json";
    const fs::path official_pack =
        root / ".tmp" / "upstream-v1.4.2-bundle-check" / "allowed" / "zh-Hans" /
        "music.sqlite";
    const fs::path maple_font = root / "demos" / "hud" / "Maple.ttf";
    std::error_code error;
    if (root.empty() || !fs::is_regular_file(official_catalog, error) ||
        !fs::is_regular_file(official_pack, error) ||
        !fs::is_regular_file(maple_font, error)) {
        std::cout << "Radio auto probe caption lifecycle test skipped: "
                     "authorized v1.4.2 inputs are missing.\n";
        return 77;
    }

    const fs::path work = fs::path(argv[2]) / "radio-auto-probe-caption-lifecycle";
    const fs::path staged_asi = work / "LeonidaRadioAutoProbe.asi";
    const fs::path resource_dir = work / "LeonidaRadioAutoProbeCaptionPreview";
    if (!copy_input_file(fs::path(argv[1]), staged_asi) ||
        !copy_input_file(official_catalog, resource_dir / "resource.json") ||
        !copy_input_file(official_pack, resource_dir / "music.sqlite") ||
        !copy_input_file(maple_font, resource_dir / "Maple.ttf")) {
        std::cerr << "FAIL: could not stage caption-preview lifecycle inputs\n";
        return 1;
    }

    constexpr unsigned kLoadCycles = 6;
    constexpr unsigned kWarmupCycles = 2;
    bool all_loads_succeeded = true;
    bool all_huds_started = true;
    bool all_modules_unloaded = true;
    bool all_huds_cleared = true;
    std::uint32_t unload_call_delta = 0;
    DWORD baseline_handles = 0;
    DWORD final_handles = 0;

    for (unsigned cycle = 0; cycle < kLoadCycles; ++cycle) {
        if (fake_load_plugin(staged_asi.c_str()) == 0) {
            all_loads_succeeded = false;
            break;
        }
        if (cycle == 0) {
            expect(fake_script_registrations() == 1 &&
                       fake_unload_handler_registrations() == 1,
                   "DllMain registers the script and unload handler");
        }

        fake_run_ticks(1);
        Sleep(1100);
        fake_run_ticks(1);

        const std::string before_reload_logs = host_logs();
        if (before_reload_logs.find(
                "degraded=hud_unavailable reason=hud_cleanup_unavailable") !=
            std::string::npos) {
            std::cerr << "FAIL: cleanup thread unavailable before HUD startup\n";
            return 1;
        }

        int windows = hud_window_count();
        const ULONGLONG window_deadline = GetTickCount64() + 3000;
        while (windows == 0 && GetTickCount64() < window_deadline) {
            Sleep(10);
            windows = hud_window_count();
        }
        if (cycle == 0 && windows == 0 &&
            before_reload_logs.find("degraded=hud_unavailable reason=hud_start_failed") !=
                std::string::npos) {
            std::cout << "Radio auto probe caption lifecycle test skipped: "
                         "this desktop cannot start the real HUD backend.\n";
            return 77;
        }
        if (windows == 0) {
            all_huds_started = false;
        }

        const std::uint32_t unload_calls_before = fake_unload_handler_calls();
        fake_reload_all();
        unload_call_delta += fake_unload_handler_calls() - unload_calls_before;
        if (fake_wait_for_unloads(5000) == 0) {
            all_modules_unloaded = false;
        }

        const ULONGLONG clear_deadline = GetTickCount64() + 2000;
        while (hud_window_count() != 0 && GetTickCount64() < clear_deadline) {
            Sleep(10);
        }
        if (hud_window_count() != 0) {
            all_huds_cleared = false;
        }
        Sleep(50);
        if (cycle + 1 == kWarmupCycles) {
            baseline_handles = process_handle_count();
        }
        if (cycle + 1 == kLoadCycles) {
            final_handles = process_handle_count();
        }
    }

    expect(all_loads_succeeded,
           "the candidate ASI loads through the fake ViceHook host for every reload");
    expect(fake_script_registrations() == kLoadCycles &&
               fake_unload_handler_registrations() == kLoadCycles,
           "DllMain registers each script and unload handler");
    expect(all_huds_started,
           "the real HUD worker owns an overlay window before every reload");
    expect(unload_call_delta == kLoadCycles,
           "each reload runs the registered unload handler exactly once");
    expect(fake_max_unload_handler_ms() < 100.0,
           "the unload handler only publishes the reload handoff and returns promptly");
    expect(all_modules_unloaded,
           "every old ASI unmaps after its HUD worker and cleanup thread release their references");
    expect(all_huds_cleared,
           "every old HUD worker exits and destroys its overlay window");
    expect(baseline_handles != 0 && final_handles != 0,
           "the process handle count is observable before and after repeated reloads");
    expect(final_handles <= baseline_handles + 1,
           "repeated reloads return the Impl stop-event handle without net growth");

    if (failures != 0) {
        std::fprintf(stderr, "%d caption lifecycle checks failed\n", failures);
        return 1;
    }
    std::printf("Radio auto probe caption lifecycle checks executed: %d\n", checks);
    return 0;
}
