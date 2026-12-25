#pragma once

#include <cstdint>

extern "C" {

__declspec(dllexport) void cap_fake_reset();
__declspec(dllexport) int cap_fake_load_plugin(const wchar_t* path);
__declspec(dllexport) void cap_fake_run_ticks(unsigned int count);
__declspec(dllexport) void cap_fake_reload();
__declspec(dllexport) void cap_fake_set_hook_version(uint32_t version);
__declspec(dllexport) void cap_fake_set_game_version(uint32_t version);
__declspec(dllexport) void cap_fake_set_game_build_name(const char* name);
__declspec(dllexport) void cap_fake_set_hook_build(const char* name);
__declspec(dllexport) void cap_fake_set_layer_name(const char* name);
__declspec(dllexport) void cap_fake_set_feature(const char* name, int value);
__declspec(dllexport) uint32_t cap_fake_host_log_count();
__declspec(dllexport) const char* cap_fake_host_log_at(uint32_t index);

}
