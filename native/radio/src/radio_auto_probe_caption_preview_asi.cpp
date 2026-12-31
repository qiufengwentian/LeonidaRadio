#include <windows.h>

#include <atomic>
#include <cstring>
#include <string>
#include <type_traits>

#include "leonidaradio/radio/radio_auto_probe.hpp"
#include "main.h"
#include "radio_auto_probe_caption_preview.hpp"

using leonidaradio::radio::AutoProbeCaptionPreview;
using leonidaradio::radio::AutoProbeCaptionPreviewResources;
using leonidaradio::radio::AutoProbeCaptionPreviewState;
using leonidaradio::radio::AutoProbeConfig;
using leonidaradio::radio::AutoProbeCounters;
using leonidaradio::radio::AutoProbeHost;
using leonidaradio::radio::AutoProbeNativeBool;
using leonidaradio::radio::AutoProbeWatcherFn;
using leonidaradio::radio::NativeCallFn;
using leonidaradio::radio::NativeInitFn;
using leonidaradio::radio::NativePush64Fn;
using leonidaradio::radio::NativeWatchExportFn;
using leonidaradio::radio::RadioAutoProbe;

static_assert(std::is_same_v<BOOL, AutoProbeNativeBool>);
static_assert(std::is_same_v<NativeWatcher, AutoProbeWatcherFn>);
static_assert(std::is_same_v<decltype(&nativeWatch), NativeWatchExportFn>);
static_assert(std::is_same_v<decltype(&nativeInit), NativeInitFn>);
static_assert(std::is_same_v<decltype(&nativePush64), NativePush64Fn>);
static_assert(std::is_same_v<decltype(&nativeCall), NativeCallFn>);

namespace {

std::atomic<bool> g_unloaded{false};
std::atomic<std::uint64_t> g_mod_log_accepted{0};
std::atomic<std::uint64_t> g_mod_log_refused{0};
AutoProbeCounters g_counters;
AutoProbeCaptionPreview* g_preview = nullptr;
std::string g_reported_hud_status;

using NativeExistsFn = BOOL (*)(std::uint64_t);
using RadioStationNowFn = std::uint32_t (*)();
using GameStateFn = std::uint32_t (*)(std::uint32_t*);
using ModLogFn = BOOL (*)(const char*);

NativeExistsFn g_native_exists = nullptr;
NativeWatchExportFn g_native_watch = nullptr;
NativeInitFn g_native_init = nullptr;
NativePush64Fn g_native_push64 = nullptr;
NativeCallFn g_native_call = nullptr;
RadioStationNowFn g_radio_station_now = nullptr;
GameStateFn g_game_state = nullptr;
ModLogFn g_mod_log = nullptr;
std::atomic<bool> g_mod_log_ready{false};

void resolve_exports() {
    HMODULE vicehook = GetModuleHandleW(L"ViceHook.dll");
    if (vicehook == nullptr) {
        return;
    }
    g_native_exists = reinterpret_cast<NativeExistsFn>(GetProcAddress(vicehook, "nativeExists"));
    g_native_watch =
        reinterpret_cast<NativeWatchExportFn>(GetProcAddress(vicehook, "nativeWatch"));
    g_native_init = reinterpret_cast<NativeInitFn>(GetProcAddress(vicehook, "nativeInit"));
    g_native_push64 = reinterpret_cast<NativePush64Fn>(GetProcAddress(vicehook, "nativePush64"));
    g_native_call = reinterpret_cast<NativeCallFn>(GetProcAddress(vicehook, "nativeCall"));
    g_radio_station_now =
        reinterpret_cast<RadioStationNowFn>(GetProcAddress(vicehook, "radioStationNow"));
    g_game_state = reinterpret_cast<GameStateFn>(GetProcAddress(vicehook, "gameState"));
    g_mod_log = reinterpret_cast<ModLogFn>(GetProcAddress(vicehook, "modLog"));
    g_mod_log_ready.store(g_mod_log != nullptr, std::memory_order_release);
}

bool emit_line(const char* line, std::size_t length, void*) {
    if (!g_mod_log_ready.load(std::memory_order_acquire) ||
        line == nullptr || length == 0 || length >= 1024) {
        return false;
    }
    char buffer[1024];
    std::memcpy(buffer, line, length);
    buffer[length] = '\0';
    const BOOL logged = g_mod_log(buffer);
    if (logged != FALSE) {
        g_mod_log_accepted.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_mod_log_refused.fetch_add(1, std::memory_order_relaxed);
    }
    return logged != FALSE;
}

bool native_exists_adapter(std::uint64_t id, void*) {
    return g_native_exists != nullptr && g_native_exists(id) != FALSE;
}

AutoProbeNativeBool native_watch_adapter(std::uint64_t id, AutoProbeWatcherFn watcher) {
    if (g_native_watch == nullptr || watcher == nullptr) {
        return 0;
    }
    return g_native_watch(id, watcher);
}

std::uint32_t station_hash_adapter(void*) {
    return g_radio_station_now != nullptr ? g_radio_station_now() : 0;
}

std::uint32_t game_state_adapter(std::uint32_t* known, void*) {
    return g_game_state != nullptr ? g_game_state(known) : 0;
}

std::uint64_t monotonic_ms_adapter(void*) {
    return static_cast<std::uint64_t>(GetTickCount64());
}

void emit_missing_optional_export(const char* name, bool present) {
    if (present) {
        return;
    }
    const std::string line =
        "event=radio_auto_probe_degraded degraded=" + std::string(name) +
        "_missing no_public_poll=yes";
    if (emit_line(line.data(), line.size(), nullptr)) {
        g_counters.mod_log_accepted.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_counters.mod_log_refused.fetch_add(1, std::memory_order_relaxed);
    }
}

void caption_preview_display(const void* state, void*) {
    if (g_preview == nullptr || state == nullptr) {
        return;
    }
    g_preview->set_state(*static_cast<const AutoProbeCaptionPreviewState*>(state));
}

void auto_probe_caption_preview_main() {
    resolve_exports();
    const AutoProbeCaptionPreviewResources resources =
        leonidaradio::radio::resolve_auto_probe_caption_preview_resources(
            leonidaradio::radio::current_auto_probe_module_path());
    AutoProbeCaptionPreview preview(resources);
    g_preview = &preview;

    AutoProbeHost host;
    host.native_exists = native_exists_adapter;
    host.station_hash = station_hash_adapter;
    host.game_state = game_state_adapter;
    host.monotonic_ms = monotonic_ms_adapter;
    if (g_mod_log_ready.load(std::memory_order_acquire)) {
        host.emit_line = emit_line;
        host.native_watch = g_native_watch != nullptr ? &native_watch_adapter : nullptr;
        host.native_init = g_native_init;
        host.native_push64 = g_native_push64;
        host.native_call = g_native_call;
        emit_missing_optional_export("radio_station_now", g_radio_station_now != nullptr);
        emit_missing_optional_export("game_state", g_game_state != nullptr);
    }

    AutoProbeConfig config{};
    config.display_state = &caption_preview_display;
    config.display_context = nullptr;
    RadioAutoProbe probe(host, config, g_counters);
    for (;;) {
        if (g_unloaded.load(std::memory_order_acquire) || preview.stop_requested()) {
            break;
        }
        probe.tick();
        // The overlay can die on its own. The probe keeps its one-second
        // active query, summary and log lines, and the reason reaches the
        // ViceHook log because the overlay can no longer show it.
        const std::string hud_status = preview.hud_status();
        if (!hud_status.empty() && hud_status != g_reported_hud_status) {
            g_reported_hud_status = hud_status;
            const std::string line =
                "event=radio_auto_probe_caption_preview degraded=hud_unavailable reason=" +
                hud_status;
            if (emit_line(line.data(), line.size(), nullptr)) {
                g_counters.mod_log_accepted.fetch_add(1, std::memory_order_relaxed);
            } else {
                g_counters.mod_log_refused.fetch_add(1, std::memory_order_relaxed);
            }
        }
        WAIT(0);
    }
    g_unloaded.store(true, std::memory_order_release);
    probe.stop();
    preview.clear_for_shutdown();
    g_preview = nullptr;
}

void unload_handler() {
    g_unloaded.store(true, std::memory_order_release);
    AutoProbeCaptionPreview* preview = g_preview;
    g_preview = nullptr;
    if (preview != nullptr) {
        preview->request_unload_cleanup();
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        scriptRegister(module, auto_probe_caption_preview_main);
        unloadHandlerRegister(module, unload_handler);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_unloaded.store(true, std::memory_order_release);
        scriptUnregister(module);
    }
    return TRUE;
}
