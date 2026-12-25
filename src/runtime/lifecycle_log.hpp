#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace leonidaradio::runtime {

inline constexpr uint64_t kMaxLifecycleLogBytes = 1024u * 1024u;

class LifecycleLog final {
public:
    LifecycleLog() noexcept;
    ~LifecycleLog() noexcept;
    LifecycleLog(const LifecycleLog&) = delete;
    LifecycleLog& operator=(const LifecycleLog&) = delete;

    bool prepare(HMODULE module) noexcept;
    bool ensure_ready() noexcept;
    bool append(std::string_view entry) noexcept;
    HANDLE duplicate_instance_mutex() const noexcept;
    const std::wstring& current_path() const noexcept { return current_path_; }
    const std::wstring& rotated_path() const noexcept { return rotated_path_; }

private:
    HANDLE instance_mutex_ = nullptr;
    std::wstring logs_directory_;
    std::wstring current_path_;
    std::wstring rotated_path_;
};

// Used by the detached lifecycle worker. The worker holds a duplicated
// instance mutex and needs no C++ runtime state while it finishes unloading.
bool append_timestamped_entry(
    HANDLE instance_mutex,
    const wchar_t* current_path,
    const wchar_t* rotated_path,
    const char* entry,
    size_t entry_size,
    DWORD retry_budget_ms) noexcept;

}  // namespace leonidaradio::runtime
