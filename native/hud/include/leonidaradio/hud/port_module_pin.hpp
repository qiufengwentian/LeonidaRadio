#pragma once

#include <windows.h>

namespace leonidaradio::hud::detail {

// Owns one Windows loader reference to the module that produced a port. The
// enclosing port destroys its std::function members first so DLL-created lambda
// managers and PortLease captures are gone before the reference is released.
struct PortModulePin {
    HMODULE handle = nullptr;

    PortModulePin() noexcept = default;
    explicit PortModulePin(HMODULE retained_handle) noexcept
        : handle(retained_handle) {}
    PortModulePin(const PortModulePin&) = delete;
    PortModulePin& operator=(const PortModulePin&) = delete;
    PortModulePin(PortModulePin&& other) noexcept : handle(other.handle) {
        other.handle = nullptr;
    }
    PortModulePin& operator=(PortModulePin&& other) noexcept {
        if (this != &other) {
            release_handle();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~PortModulePin() noexcept { release_handle(); }

    [[nodiscard]] bool retain_from(const PortModulePin& other) noexcept {
        if (handle != nullptr) {
            return false;
        }
        if (other.handle == nullptr) {
            return true;
        }
        HMODULE retained = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(other.handle),
                &retained) == FALSE ||
            retained == nullptr) {
            return false;
        }
        handle = retained;
        return true;
    }

    void release_handle() noexcept {
        if (handle != nullptr) {
            HMODULE old = handle;
            handle = nullptr;
            FreeLibrary(old);
        }
    }
};

}  // namespace leonidaradio::hud::detail
