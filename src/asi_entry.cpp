#include <windows.h>

#include "main.h"
#include "runtime/plugin_runtime.hpp"

namespace {

HMODULE g_module = nullptr;

void scriptMain() {
    leonidaradio::runtime::run_script(g_module);
}

void unloadHandler() {
    leonidaradio::runtime::shutdown();
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        scriptRegister(module, scriptMain);
        unloadHandlerRegister(module, unloadHandler);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
        leonidaradio::runtime::finalize(reserved != nullptr);
    }
    return TRUE;
}
