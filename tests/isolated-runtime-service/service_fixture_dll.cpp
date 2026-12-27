#include <windows.h>

extern "C" __declspec(dllexport) void* service_fixture_anchor() noexcept {
    static const int anchor = 1;
    return const_cast<int*>(&anchor);
}

extern "C" __declspec(dllexport) HMODULE service_fixture_module() noexcept {
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(service_fixture_anchor()),
                           &module) == FALSE) {
        return nullptr;
    }
    return module;
}
