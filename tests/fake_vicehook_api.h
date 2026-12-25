#pragma once

#include <windows.h>

#include <cstdint>

#ifdef LEONIDARADIO_FAKE_VICEHOOK_BUILD
#define FAKE_VICEHOOK_API __declspec(dllexport)
#else
#define FAKE_VICEHOOK_API __declspec(dllimport)
#endif

extern "C" {

FAKE_VICEHOOK_API void fake_attach_exit_record(const wchar_t* path);
FAKE_VICEHOOK_API int fake_load_plugin(const wchar_t* path);
FAKE_VICEHOOK_API int fake_load_plugin_fresh(const wchar_t* path);
FAKE_VICEHOOK_API void fake_run_ticks(unsigned int count);
FAKE_VICEHOOK_API void fake_reload_all();
FAKE_VICEHOOK_API int fake_wait_for_unloads(unsigned int timeout_ms);
FAKE_VICEHOOK_API uint32_t fake_script_registrations();
FAKE_VICEHOOK_API uint32_t fake_script_unregistrations();
FAKE_VICEHOOK_API uint32_t fake_active_scripts();
FAKE_VICEHOOK_API uint32_t fake_unload_handler_registrations();
FAKE_VICEHOOK_API uint32_t fake_unload_handler_calls();
FAKE_VICEHOOK_API uint32_t fake_script_waits();
FAKE_VICEHOOK_API uint32_t fake_invalid_script_waits();
FAKE_VICEHOOK_API uint32_t fake_host_log_count();
FAKE_VICEHOOK_API const char* fake_host_log_at(uint32_t index);
FAKE_VICEHOOK_API void fake_set_host_log_observer(void (*observer)(void*), void* context);
FAKE_VICEHOOK_API void fake_set_hook_version(uint32_t version);
FAKE_VICEHOOK_API double fake_max_unload_handler_ms();

}
