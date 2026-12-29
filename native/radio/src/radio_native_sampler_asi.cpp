#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <string>

#include "leonidaradio/radio/radio_native_sampler.hpp"
#include "main.h"
#include "natives.h"

using leonidaradio::radio::RadioNativeSampler;
using leonidaradio::radio::SamplerConfig;
using leonidaradio::radio::SamplerHost;

namespace {

constexpr DWORD kTriggerKey = '9';
constexpr DWORD kStopKey = '8';
constexpr std::size_t kLogBufferBytes = 384;

HMODULE g_module = nullptr;
bool g_unloaded = false;
bool g_trigger_down = false;
bool g_key_handler_registered = false;
std::atomic<bool> g_trigger_pending{false};
std::atomic<bool> g_stop_pending{false};

bool modifier_held() {
    return keyIsDown(VK_CONTROL) != FALSE && keyIsDown(VK_MENU) != FALSE;
}

bool trigger_combo(DWORD key, WORD repeats, BOOL isUpNow) {
    return key == kTriggerKey && repeats == 0 && isUpNow == FALSE && modifier_held();
}

void keyboard_handler(DWORD key, WORD repeats, BYTE, BOOL, BOOL, BOOL, BOOL isUpNow) {
    const bool down = trigger_combo(key, repeats, isUpNow);
    const bool edge = down && !g_trigger_down;
    g_trigger_down = down;
    if (edge) {
        g_trigger_pending.store(true, std::memory_order_relaxed);
    }
    if (key == kStopKey && repeats == 0 && isUpNow == FALSE && modifier_held()) {
        g_stop_pending.store(true, std::memory_order_relaxed);
    }
}

bool native_exists_adapter(std::uint64_t id, void*) {
    return nativeExists(id) != FALSE;
}

std::int32_t get_music_playtime_adapter(void*) {
    return AUDIO::GET_MUSIC_PLAYTIME();
}

std::uint32_t station_hash_adapter(void*) {
    HMODULE vicehook = GetModuleHandleW(L"ViceHook.dll");
    if (vicehook == nullptr) {
        return 0;
    }
    using RadioStationNowFn = std::uint32_t(*)();
    const auto radio_station_now = reinterpret_cast<RadioStationNowFn>(
        GetProcAddress(vicehook, "radioStationNow"));
    return radio_station_now != nullptr ? radio_station_now() : 0;
}

std::uint32_t game_state_adapter(std::uint32_t* known, void*) {
    return gameState(known);
}

std::uint64_t monotonic_ms_adapter(void*) {
    return static_cast<std::uint64_t>(GetTickCount64());
}

bool trigger_edge_adapter(void*) {
    const bool edge = g_trigger_pending.exchange(false, std::memory_order_relaxed);
    return edge;
}

bool stop_edge_adapter(void*) {
    const bool edge = g_stop_pending.exchange(false, std::memory_order_relaxed);
    return edge;
}

void emit(const std::string& line) {
    if (line.empty() || g_module == nullptr || line.size() >= kLogBufferBytes) {
        return;
    }
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    wchar_t* separator = std::wcsrchr(path, L'\\');
    if (separator == nullptr) {
        return;
    }
    const int written = std::swprintf(separator, MAX_PATH - (separator - path),
                                      L"\\LeonidaRadioNativeSampler.log");
    if (written < 0) {
        return;
    }
    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || file == nullptr) {
        return;
    }
    std::fwrite(line.data(), 1, line.size(), file);
    std::fputc('\n', file);
    std::fclose(file);
}

void samplerMain() {
    SamplerHost host;
    host.native_exists = native_exists_adapter;
    host.get_music_playtime = get_music_playtime_adapter;
    host.station_hash = station_hash_adapter;
    host.game_state = game_state_adapter;
    host.monotonic_ms = monotonic_ms_adapter;
    host.trigger_edge = trigger_edge_adapter;
    host.stop_edge = stop_edge_adapter;
    SamplerConfig config;
    config.duration_ms = 75000;
    config.max_samples = 150;
    config.sample_interval_ms = 500;
    config.max_triggers = 3;
    RadioNativeSampler sampler(host, config);
    emit("event=radio_native_sampler_ready opt_in=installed_as_asi sdk=v0.37.0"
         " trigger_key=Ctrl+Alt+9 stop_key=Ctrl+Alt+8 duration_ms=75000 max_triggers=3"
         " candidate_raw_only=yes trusted_radio_position=no audio_id=unmapped");
    for (;;) {
        if (g_unloaded) {
            break;
        }
        emit(sampler.sample());
        WAIT(0);
    }
    emit(sampler.stop());
}

void unloadHandler() {
    g_unloaded = true;
    if (g_key_handler_registered) {
        keyboardHandlerUnregister(keyboard_handler);
        g_key_handler_registered = false;
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
        scriptRegister(module, samplerMain);
        unloadHandlerRegister(module, unloadHandler);
        keyboardHandlerRegister(keyboard_handler);
        g_key_handler_registered = true;
    } else if (reason == DLL_PROCESS_DETACH) {
        g_unloaded = true;
        if (g_key_handler_registered) {
            keyboardHandlerUnregister(keyboard_handler);
            g_key_handler_registered = false;
        }
        scriptUnregister(module);
    }
    return TRUE;
}
