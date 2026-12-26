#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace leonidaradio::test {

inline bool ascii_equal_ignoring_case(const char* left, const char* right) noexcept {
    if (left == nullptr || right == nullptr) {
        return false;
    }
    while (*left != '\0' && *right != '\0') {
        char a = *left;
        char b = *right;
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == '\0' && *right == '\0';
}

class ScopedImportHook final {
public:
    ScopedImportHook() = default;
    ~ScopedImportHook() { restore(); }
    ScopedImportHook(const ScopedImportHook&) = delete;
    ScopedImportHook& operator=(const ScopedImportHook&) = delete;

    bool install(
        HMODULE module,
        const char* imported_dll,
        const char* function_name,
        void* replacement) noexcept {
        restore();
        if (module == nullptr || function_name == nullptr || replacement == nullptr) {
            return false;
        }
        auto* base = reinterpret_cast<std::uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
            return false;
        }
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return false;
        }
        const IMAGE_DATA_DIRECTORY& directory =
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (directory.VirtualAddress == 0 || directory.Size == 0) {
            return false;
        }
        auto* descriptor =
            reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
        for (; descriptor->Name != 0; ++descriptor) {
            const char* dll_name =
                reinterpret_cast<const char*>(base + descriptor->Name);
            if (imported_dll != nullptr &&
                !ascii_equal_ignoring_case(dll_name, imported_dll)) {
                continue;
            }
            const DWORD name_rva = descriptor->OriginalFirstThunk != 0
                ? descriptor->OriginalFirstThunk
                : descriptor->FirstThunk;
            if (name_rva == 0 || descriptor->FirstThunk == 0) {
                continue;
            }
            auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + name_rva);
            auto* cells =
                reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->FirstThunk);
            for (std::size_t index = 0; names[index].u1.AddressOfData != 0; ++index) {
                if (IMAGE_SNAP_BY_ORDINAL64(names[index].u1.Ordinal)) {
                    continue;
                }
                auto* import_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                    base + names[index].u1.AddressOfData);
                if (std::strcmp(
                        reinterpret_cast<const char*>(import_name->Name),
                        function_name) != 0) {
                    continue;
                }
                void** slot = reinterpret_cast<void**>(&cells[index].u1.Function);
                DWORD old_protection = 0;
                if (!VirtualProtect(
                        slot,
                        sizeof(void*),
                        PAGE_READWRITE,
                        &old_protection)) {
                    return false;
                }
                original_ = *slot;
                *slot = replacement;
                DWORD ignored = 0;
                VirtualProtect(slot, sizeof(void*), old_protection, &ignored);
                slot_ = slot;
                return true;
            }
        }
        return false;
    }

    void restore() noexcept {
        if (slot_ == nullptr) {
            return;
        }
        DWORD old_protection = 0;
        if (VirtualProtect(
                slot_,
                sizeof(void*),
                PAGE_READWRITE,
                &old_protection)) {
            *slot_ = original_;
            DWORD ignored = 0;
            VirtualProtect(slot_, sizeof(void*), old_protection, &ignored);
        }
        slot_ = nullptr;
        original_ = nullptr;
    }

    [[nodiscard]] void* original() const noexcept {
        return original_;
    }

private:
    void** slot_ = nullptr;
    void* original_ = nullptr;
};

}  // namespace leonidaradio::test
