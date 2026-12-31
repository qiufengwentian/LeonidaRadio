#ifndef VICEHOOK_BUILDING
#define VICEHOOK_BUILDING
#endif
#include "main.h"

#undef VICEHOOK_BUILDING
#define LEONIDARADIO_FAKE_VICEHOOK_BUILD
#include "fake_vicehook_api.h"

#include <cstdio>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct ScriptEntry {
    HMODULE module = nullptr;
    void (*main)() = nullptr;
    void* fiber = nullptr;
    bool finished = false;
    bool returned = false;
};

struct UnloadEntry {
    HMODULE module = nullptr;
    void (*handler)() = nullptr;
};

struct LoadedPlugin {
    HMODULE module = nullptr;
    std::wstring path;
};

std::vector<ScriptEntry> g_scripts;
std::vector<UnloadEntry> g_unload_handlers;
std::deque<std::string> g_host_logs;
std::vector<LoadedPlugin> g_loaded_plugins;
std::vector<std::wstring> g_retired_modules;
SRWLOCK g_host_log_lock = SRWLOCK_INIT;
uint32_t g_fresh_loads = 0;
void* g_runner_fiber = nullptr;
ScriptEntry* g_current_script = nullptr;
bool g_in_unload_handler = false;
HANDLE g_exit_record = INVALID_HANDLE_VALUE;
uint32_t g_script_registrations = 0;
uint32_t g_script_unregistrations = 0;
uint32_t g_unload_registrations = 0;
uint32_t g_unload_calls = 0;
uint32_t g_script_waits = 0;
uint32_t g_invalid_waits = 0;
uint32_t g_hook_version = 0x001F00u;
void (*g_host_log_observer)(void*) = nullptr;
void* g_host_log_observer_context = nullptr;
double g_max_unload_handler_ms = 0.0;

double unload_clock_ms() {
    LARGE_INTEGER frequency{};
    LARGE_INTEGER now{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * 1000.0 /
        static_cast<double>(frequency.QuadPart);
}

void note_script_unregistration(HMODULE module) {
    for (ScriptEntry& script : g_scripts) {
        if (script.module == module && !script.finished) {
            script.finished = true;
        }
    }
    ++g_script_unregistrations;
    if (g_exit_record != INVALID_HANDLE_VALUE) {
        char line[192];
        const int length = snprintf(
            line,
            sizeof(line),
            "scriptUnregister module=%p unload_handler_calls=%u active_scripts=%u\n",
            static_cast<void*>(module),
            g_unload_calls,
            fake_active_scripts());
        if (length > 0) {
            DWORD written = 0;
            WriteFile(
                g_exit_record,
                line,
                static_cast<DWORD>(length),
                &written,
                nullptr);
        }
    }
}

void WINAPI plugin_fiber_entry(void* parameter) {
    ScriptEntry* script = static_cast<ScriptEntry*>(parameter);
    script->main();
    script->returned = true;
    SwitchToFiber(g_runner_fiber);
}

void ensure_runner_fiber() {
    if (g_runner_fiber != nullptr) {
        return;
    }
    g_runner_fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr);
}

}  // namespace

VH_API void scriptRegister(HMODULE module, void (*main_function)()) {
    ++g_script_registrations;
    if (main_function != nullptr) {
        g_scripts.push_back(ScriptEntry{module, main_function});
    }
}

VH_API void scriptUnregister(HMODULE module) {
    note_script_unregistration(module);
}

VH_API void scriptWait(DWORD) {
    if (g_in_unload_handler || g_current_script == nullptr ||
        GetCurrentFiber() != g_current_script->fiber) {
        ++g_invalid_waits;
        return;
    }
    ++g_script_waits;
    SwitchToFiber(g_runner_fiber);
}

VH_API void unloadHandlerRegister(HMODULE module, void (*handler)()) {
    ++g_unload_registrations;
    if (handler != nullptr) {
        g_unload_handlers.push_back(UnloadEntry{module, handler});
    }
}

VH_API BOOL nativeWatch(uint64_t, NativeWatcher watcher) {
    if (g_current_script == nullptr || watcher == nullptr) {
        return FALSE;
    }
    return TRUE;
}

VH_API uint32_t gameState(uint32_t* known) {
    if (known != nullptr) {
        *known = VH_STATE_LOADING;
    }
    return 0;
}

VH_API void logLine(const char* utf8) {
    AcquireSRWLockExclusive(&g_host_log_lock);
    g_host_logs.emplace_back(utf8 != nullptr ? utf8 : "");
    ReleaseSRWLockExclusive(&g_host_log_lock);
    if (g_host_log_observer != nullptr) {
        g_host_log_observer(g_host_log_observer_context);
    }
}

VH_API BOOL modLog(const char* utf8) {
    logLine(utf8);
    return TRUE;
}

VH_API uint32_t getHookVersion() {
    return g_hook_version;
}

extern "C" {

__declspec(dllexport) void fake_attach_exit_record(const wchar_t* path) {
    if (g_exit_record != INVALID_HANDLE_VALUE) {
        CloseHandle(g_exit_record);
        g_exit_record = INVALID_HANDLE_VALUE;
    }
    if (path != nullptr) {
        g_exit_record = CreateFileW(
            path,
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    }
}

__declspec(dllexport) int fake_load_plugin(const wchar_t* path) {
    HMODULE module = LoadLibraryW(path);
    if (module == nullptr) {
        return 0;
    }
    g_loaded_plugins.push_back(LoadedPlugin{module, path != nullptr ? path : L""});
    return 1;
}

// ViceHook loads reloaded plugins from fresh copies, so a worker that still
// holds a module reference keeps only the old copy mapped. Keep the copy in
// the same directory so GetModuleFileNameW still resolves companion files.
__declspec(dllexport) int fake_load_plugin_fresh(const wchar_t* path) {
    try {
        if (path == nullptr) {
            return 0;
        }
        const std::filesystem::path source(path);
        ++g_fresh_loads;
        const std::filesystem::path copy = source.parent_path() /
            (L"~load-" + std::to_wstring(g_fresh_loads) + L"-" + source.filename().wstring());
        std::error_code error;
        std::filesystem::copy_file(
            source,
            copy,
            std::filesystem::copy_options::overwrite_existing,
            error);
        if (error) {
            return 0;
        }
        HMODULE module = LoadLibraryW(copy.c_str());
        if (module == nullptr) {
            return 0;
        }
        g_loaded_plugins.push_back(LoadedPlugin{module, copy.wstring()});
        return 1;
    } catch (...) {
        return 0;
    }
}

__declspec(dllexport) void fake_run_ticks(unsigned int count) {
    ensure_runner_fiber();
    for (unsigned int tick = 0; tick < count; ++tick) {
        for (size_t index = 0; index < g_scripts.size(); ++index) {
            ScriptEntry& script = g_scripts[index];
            if (script.finished || script.returned) {
                continue;
            }
            if (script.fiber == nullptr) {
                script.fiber = CreateFiber(1u << 20, plugin_fiber_entry, &script);
            }
            g_current_script = &script;
            SwitchToFiber(script.fiber);
            g_current_script = nullptr;
        }
    }
}

__declspec(dllexport) void fake_reload_all() {
    g_in_unload_handler = true;
    for (UnloadEntry& entry : g_unload_handlers) {
        ++g_unload_calls;
        const double started = unload_clock_ms();
        entry.handler();
        const double elapsed = unload_clock_ms() - started;
        if (elapsed > g_max_unload_handler_ms) {
            g_max_unload_handler_ms = elapsed;
        }
    }
    g_in_unload_handler = false;
    g_unload_handlers.clear();

    // ViceHook ends the script fibers after handlers and before DLL_PROCESS_DETACH.
    for (ScriptEntry& script : g_scripts) {
        if (script.fiber != nullptr) {
            DeleteFiber(script.fiber);
            script.fiber = nullptr;
        }
    }
    const std::vector<LoadedPlugin> loaded = g_loaded_plugins;
    g_loaded_plugins.clear();
    for (const LoadedPlugin& plugin : loaded) {
        g_retired_modules.push_back(plugin.path);
        FreeLibrary(plugin.module);
    }
    g_scripts.clear();
}

__declspec(dllexport) int fake_wait_for_unloads(unsigned int timeout_ms) {
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        bool any_loaded = false;
        for (const std::wstring& path : g_retired_modules) {
            if (GetModuleHandleW(path.c_str()) != nullptr) {
                any_loaded = true;
                break;
            }
        }
        if (!any_loaded) {
            g_retired_modules.clear();
            return 1;
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return 0;
        }
        Sleep(5);
    }
}

__declspec(dllexport) uint32_t fake_script_registrations() {
    return g_script_registrations;
}

__declspec(dllexport) uint32_t fake_script_unregistrations() {
    return g_script_unregistrations;
}

__declspec(dllexport) uint32_t fake_active_scripts() {
    uint32_t count = 0;
    for (const ScriptEntry& script : g_scripts) {
        if (!script.finished && !script.returned) {
            ++count;
        }
    }
    return count;
}

__declspec(dllexport) uint32_t fake_unload_handler_registrations() {
    return g_unload_registrations;
}

__declspec(dllexport) uint32_t fake_unload_handler_calls() {
    return g_unload_calls;
}

__declspec(dllexport) uint32_t fake_script_waits() {
    return g_script_waits;
}

__declspec(dllexport) uint32_t fake_invalid_script_waits() {
    return g_invalid_waits;
}

__declspec(dllexport) uint32_t fake_host_log_count() {
    AcquireSRWLockShared(&g_host_log_lock);
    const uint32_t count = static_cast<uint32_t>(g_host_logs.size());
    ReleaseSRWLockShared(&g_host_log_lock);
    return count;
}

__declspec(dllexport) const char* fake_host_log_at(uint32_t index) {
    AcquireSRWLockShared(&g_host_log_lock);
    if (index >= g_host_logs.size()) {
        ReleaseSRWLockShared(&g_host_log_lock);
        return nullptr;
    }
    const char* line = g_host_logs[index].c_str();
    ReleaseSRWLockShared(&g_host_log_lock);
    return line;
}

__declspec(dllexport) void fake_set_host_log_observer(
    void (*observer)(void*),
    void* context) {
    g_host_log_observer = observer;
    g_host_log_observer_context = context;
}

__declspec(dllexport) void fake_set_hook_version(uint32_t version) {
    g_hook_version = version;
}

__declspec(dllexport) double fake_max_unload_handler_ms() {
    return g_max_unload_handler_ms;
}

}
