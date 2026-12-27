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
    PortModulePin(const PortModulePin& other) noexcept
        : handle(retain(other.handle)) {}
    PortModulePin& operator=(const PortModulePin& other) noexcept {
        if (this != &other) {
            HMODULE next = retain(other.handle);
            release_handle();
            handle = next;
        }
        return *this;
    }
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

    void release_handle() noexcept {
        if (handle != nullptr) {
            HMODULE old = handle;
            handle = nullptr;
            FreeLibrary(old);
        }
    }

private:
    static HMODULE retain(HMODULE handle) noexcept {
        if (handle == nullptr) {
            return nullptr;
        }
        HMODULE retained = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(handle),
                &retained) == FALSE) {
            return nullptr;
        }
        return retained;
    }
};

}  // namespace leonidaradio::hud::detail