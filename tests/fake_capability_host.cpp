#include <windows.h>

#include "fake_capability_host_api.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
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

struct RetiredModule {
    std::wstring path;
};

std::vector<ScriptEntry> g_scripts;
std::vector<UnloadEntry> g_unload_handlers;
std::vector<std::string> g_host_logs;
std::vector<LoadedPlugin> g_loaded_plugins;
std::vector<RetiredModule> g_retired_modules;
std::unordered_map<std::string, int> g_features;
uint32_t g_feature_queries = 0;
bool g_feature_search_ready = true;
void* g_runner_fiber = nullptr;
ScriptEntry* g_current_script = nullptr;
uint32_t g_hook_version = 0x002000u;
uint32_t g_radio_station = 0x1234u;
uint32_t g_game_version = 1794606036u;
std::string g_hook_build = "0.32.0 release test";
std::string g_game_build = "Xbox Series 1.0.2.1";
std::string g_layer = "larp (larp.exe; game image larp-image-test.dll)";

void initialize_defaults() {
#ifdef CAPABILITY_HOST_LEGACY
    g_hook_version = 0x001F00u;
    g_hook_build = "0.31.0 release test";
#else
    g_hook_version = 0x002000u;
    g_hook_build = "0.32.0 release test";
#endif
    g_game_version = 1794606036u;
    g_radio_station = 0x1234u;
    g_game_build = "Xbox Series 1.0.2.1";
    g_layer = "larp (larp.exe; game image larp-image-test.dll)";
    g_features.clear();
    g_features.emplace("radioStationNow", 1);
#ifndef CAPABILITY_HOST_LEGACY
    g_features.emplace("gameState", 1);
    g_features.emplace("worldToScreen", 1);
    g_features.emplace("raycast", 1);
    g_features.emplace("worldGetNear", 1);
    g_features.emplace("phoneCall", 1);
#endif
    g_feature_queries = 0;
    g_feature_search_ready = true;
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

void write_text(const std::string& text, char* out, int cap) {
    if (out == nullptr || cap <= 0) {
        return;
    }
    const size_t max_bytes = static_cast<size_t>(cap - 1);
    const size_t copied = text.size() < max_bytes ? text.size() : max_bytes;
    for (size_t index = 0; index < copied; ++index) {
        out[index] = text[index];
    }
    out[copied] = '\0';
}

}  // namespace

extern "C" {

__declspec(dllexport) void scriptRegister(HMODULE module, void (*main_function)()) {
    if (main_function != nullptr) {
        g_scripts.push_back(ScriptEntry{module, main_function});
    }
}

__declspec(dllexport) void scriptUnregister(HMODULE module) {
    for (ScriptEntry& script : g_scripts) {
        if (script.module == module) {
            script.finished = true;
        }
    }
}

__declspec(dllexport) void scriptWait(DWORD) {
    if (g_current_script != nullptr && GetCurrentFiber() == g_current_script->fiber) {
        SwitchToFiber(g_runner_fiber);
    }
}

__declspec(dllexport) void unloadHandlerRegister(HMODULE module, void (*handler)()) {
    if (handler != nullptr) {
        g_unload_handlers.push_back(UnloadEntry{module, handler});
    }
}

__declspec(dllexport) void logLine(const char* utf8) {
    g_host_logs.emplace_back(utf8 != nullptr ? utf8 : "");
}

__declspec(dllexport) uint32_t getHookVersion() {
    return g_hook_version;
}

__declspec(dllexport) uint32_t getGameVersion() {
    return g_game_version;
}

__declspec(dllexport) int getGameBuildName(char* out, int cap) {
    if (out == nullptr || cap <= 0) {
        return static_cast<int>(g_game_build.size());
    }
    const int length = static_cast<int>(g_game_build.size());
    write_text(g_game_build, out, cap);
    return length;
}

__declspec(dllexport) int getHookBuild(char* out, int cap) {
    if (out == nullptr || cap <= 0) {
        return static_cast<int>(g_hook_build.size());
    }
    const int length = static_cast<int>(g_hook_build.size());
    write_text(g_hook_build, out, cap);
    return length;
}

__declspec(dllexport) int getLayerName(char* out, int cap) {
    if (out == nullptr || cap <= 0) {
        return static_cast<int>(g_layer.size());
    }
    const int length = static_cast<int>(g_layer.size());
    write_text(g_layer, out, cap);
    return length;
}

__declspec(dllexport) int getHookFeature(const char* name) {
    ++g_feature_queries;
    if (name == nullptr || *name == '\0') {
        return -1;
    }
    // Official 0.31 and 0.32 check whether the named export exists before
    // consulting their game-search state. getHookFeature itself has existed
    // since 0.12 and is present in both hosts.
    if (GetProcAddress(GetModuleHandleW(L"ViceHook.dll"), name) == nullptr) {
        return -1;
    }
    // Official 0.32 returns 0 for features that need the game until the
    // background search for engine patterns and natives has finished.
    if (!g_feature_search_ready) {
        return 0;
    }
    const auto found = g_features.find(name);
    return found == g_features.end() ? 0 : found->second;
}

__declspec(dllexport) uint32_t radioStationNow() {
    return g_radio_station;
}

#ifndef CAPABILITY_HOST_LEGACY
__declspec(dllexport) uint32_t gameState(uint32_t* known) {
    if (known != nullptr) {
        *known = 0;
    }
    return 0;
}

__declspec(dllexport) int phoneCall(void*) {
    return 0;
}

__declspec(dllexport) int worldToScreen(const void*, float*, float*) {
    return 0;
}

__declspec(dllexport) int raycast(const void*, const void*, int, const void*, int, void*) {
    return 0;
}

__declspec(dllexport) int worldGetNear(int, const void*, float, void*, int) {
    return 0;
}
#endif

__declspec(dllexport) void cap_fake_reset() {
    g_host_logs.clear();
    g_retired_modules.clear();
    initialize_defaults();
}

__declspec(dllexport) int cap_fake_load_plugin(const wchar_t* path) {
    if (path == nullptr) {
        return 0;
    }
    HMODULE module = LoadLibraryW(path);
    if (module == nullptr) {
        return 0;
    }
    g_loaded_plugins.push_back(LoadedPlugin{module, path});
    return 1;
}

__declspec(dllexport) void cap_fake_advance_time(uint64_t milliseconds) {
    const ULONGLONG started = GetTickCount64();
    while (GetTickCount64() - started < milliseconds) {
        Sleep(1);
    }
}

__declspec(dllexport) void cap_fake_run_ticks(unsigned int count) {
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

__declspec(dllexport) int cap_fake_reload() {
    // The caller checks the result. A nonzero value means the simulated host
    // released every retired image reference within the bounded wait.
    g_retired_modules.clear();
    // ViceHook gives plugins their unload callback before it removes script
    // fibers and drops the loader's own module reference.
    const std::vector<UnloadEntry> handlers = std::move(g_unload_handlers);
    g_unload_handlers.clear();
    for (const UnloadEntry& entry : handlers) {
        entry.handler();
    }
    for (ScriptEntry& script : g_scripts) {
        if (script.fiber != nullptr) {
            DeleteFiber(script.fiber);
            script.fiber = nullptr;
        }
    }
    const std::vector<LoadedPlugin> loaded = std::move(g_loaded_plugins);
    g_loaded_plugins.clear();
    for (const LoadedPlugin& plugin : loaded) {
        FreeLibrary(plugin.module);
        g_retired_modules.push_back(RetiredModule{plugin.path});
    }
    g_scripts.clear();
    return cap_fake_wait_for_unloads(3000);
}

__declspec(dllexport) int cap_fake_wait_for_unloads(unsigned int timeout_ms) {
    // A reloaded copy can initialize only after the old worker has released
    // its module hold. The existing path stays mapped until then, so callers
    // can distinguish a completed unload from a bounded wait timeout.
    const ULONGLONG started = GetTickCount64();
    for (;;) {
        bool any_mapped = false;
        for (const RetiredModule& retired : g_retired_modules) {
            if (GetModuleHandleW(retired.path.c_str()) != nullptr) {
                any_mapped = true;
                break;
            }
        }
        if (!any_mapped) {
            g_retired_modules.clear();
            return 1;
        }
        if (GetTickCount64() - started >= timeout_ms) {
            return 0;
        }
        Sleep(1);
    }
}

__declspec(dllexport) void cap_fake_set_hook_version(uint32_t version) {
    g_hook_version = version;
}

__declspec(dllexport) void cap_fake_set_game_version(uint32_t version) {
    g_game_version = version;
}

__declspec(dllexport) void cap_fake_set_game_build_name(const char* name) {
    g_game_build = name != nullptr ? name : "";
}

__declspec(dllexport) void cap_fake_set_hook_build(const char* name) {
    g_hook_build = name != nullptr ? name : "";
}

__declspec(dllexport) void cap_fake_set_layer_name(const char* name) {
    g_layer = name != nullptr ? name : "";
}

__declspec(dllexport) void cap_fake_set_feature(const char* name, int value) {
    if (name != nullptr) {
        const std::string key(name);
        g_features[key] = value;
    }
}

__declspec(dllexport) void cap_fake_set_radio_station(uint32_t station) {
    g_radio_station = station;
}

__declspec(dllexport) void cap_fake_set_feature_ready(bool ready) {
    g_feature_search_ready = ready;
}

__declspec(dllexport) uint32_t cap_fake_feature_query_count() {
    return g_feature_queries;
}

__declspec(dllexport) bool cap_fake_is_exported(const char* name) {
    return name != nullptr &&
        GetProcAddress(GetModuleHandleW(L"ViceHook.dll"), name) != nullptr;
}

__declspec(dllexport) bool cap_fake_get_hook_feature_exported() {
    return cap_fake_is_exported("getHookFeature");
}

__declspec(dllexport) uint32_t cap_fake_host_log_count() {
    return static_cast<uint32_t>(g_host_logs.size());
}

__declspec(dllexport) const char* cap_fake_host_log_at(uint32_t index) {
    if (index >= g_host_logs.size()) {
        return nullptr;
    }
    return g_host_logs[index].c_str();
}

}
