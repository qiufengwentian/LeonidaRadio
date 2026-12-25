#include "runtime/lifecycle_log.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace leonidaradio::runtime {

namespace {

constexpr size_t kTimestampBytes = 20;  // YYYY-MM-DDTHH:MM:SSZ
constexpr DWORD kDefaultAppendRetryMs = 750;
constexpr DWORD kMutexLeaseMs = 120;
constexpr DWORD kRetrySleepMs = 15;
constexpr DWORD kMaxWorkerEntryBytes = 192;

std::wstring module_directory(HMODULE module) {
    if (module == nullptr) {
        return {};
    }
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) {
        return {};
    }
    return std::filesystem::path(std::wstring(buffer, length)).parent_path().wstring();
}

std::wstring instance_name_for(const std::wstring& log_path) {
    uint64_t hash = 14695981039346656037ull;
    for (const wchar_t character : log_path) {
        const wchar_t folded = character >= L'A' && character <= L'Z'
            ? static_cast<wchar_t>(character + (L'a' - L'A'))
            : character;
        hash ^= static_cast<uint64_t>(folded);
        hash *= 1099511628211ull;
    }
    wchar_t name[64];
    const int length = std::swprintf(
        name,
        std::size(name),
        L"Local\\LeonidaRadio.LifecycleLog.%016llx",
        static_cast<unsigned long long>(hash));
    return length > 0 ? std::wstring(name, static_cast<size_t>(length)) : std::wstring();
}

char* append_two_digits(char* out, WORD value) {
    *out++ = static_cast<char>('0' + value / 10);
    *out++ = static_cast<char>('0' + value % 10);
    return out;
}

void format_timestamp(char* out) {
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    char* cursor = out;
    const WORD year = static_cast<WORD>(utc.wYear);
    *cursor++ = static_cast<char>('0' + year / 1000);
    *cursor++ = static_cast<char>('0' + (year / 100) % 10);
    *cursor++ = static_cast<char>('0' + (year / 10) % 10);
    *cursor++ = static_cast<char>('0' + year % 10);
    *cursor++ = '-';
    cursor = append_two_digits(cursor, utc.wMonth);
    *cursor++ = '-';
    cursor = append_two_digits(cursor, utc.wDay);
    *cursor++ = 'T';
    cursor = append_two_digits(cursor, utc.wHour);
    *cursor++ = ':';
    cursor = append_two_digits(cursor, utc.wMinute);
    *cursor++ = ':';
    cursor = append_two_digits(cursor, utc.wSecond);
    *cursor++ = 'Z';
}

HANDLE open_existing(const wchar_t* path) noexcept {
    return CreateFileW(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
}

HANDLE open_or_create_current(const wchar_t* path) noexcept {
    return CreateFileW(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
}

bool write_all(HANDLE file, const char* bytes, size_t size) noexcept {
    size_t offset = 0;
    while (offset < size) {
        const size_t remaining = size - offset;
        const DWORD chunk = static_cast<DWORD>(
            std::min<size_t>(remaining, static_cast<size_t>(0x7FFFFFFFu)));
        DWORD written = 0;
        if (!WriteFile(file, bytes + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool read_exact(HANDLE file, char* bytes, size_t size) noexcept {
    size_t offset = 0;
    while (offset < size) {
        const size_t remaining = size - offset;
        const DWORD chunk = static_cast<DWORD>(
            std::min<size_t>(remaining, static_cast<size_t>(0x7FFFFFFFu)));
        DWORD read = 0;
        if (!ReadFile(file, bytes + offset, chunk, &read, nullptr) || read == 0) {
            return false;
        }
        offset += read;
    }
    return true;
}

bool trim_oversized_file(HANDLE file, uint64_t size) noexcept {
    char* tail = static_cast<char*>(
        HeapAlloc(GetProcessHeap(), 0, static_cast<SIZE_T>(kMaxLifecycleLogBytes)));
    if (tail == nullptr) {
        return false;
    }
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(size - kMaxLifecycleLogBytes);
    bool success = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != 0 &&
        read_exact(file, tail, static_cast<size_t>(kMaxLifecycleLogBytes));
    offset.QuadPart = 0;
    if (success) {
        success = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != 0 &&
            write_all(file, tail, static_cast<size_t>(kMaxLifecycleLogBytes));
    }
    if (success) {
        offset.QuadPart = static_cast<LONGLONG>(kMaxLifecycleLogBytes);
        success = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != 0 &&
            SetEndOfFile(file) != 0;
    }
    HeapFree(GetProcessHeap(), 0, tail);
    return success;
}

DWORD bound_existing_file(const wchar_t* path) noexcept {
    const HANDLE file = open_existing(path);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) == 0) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        return error;
    }
    DWORD error = ERROR_SUCCESS;
    if (size.QuadPart > static_cast<LONGLONG>(kMaxLifecycleLogBytes) &&
        !trim_oversized_file(file, static_cast<uint64_t>(size.QuadPart))) {
        error = GetLastError();
        if (error == ERROR_SUCCESS) {
            error = ERROR_WRITE_FAULT;
        }
    }
    CloseHandle(file);
    return error;
}

DWORD append_bounded_record_locked(
    const wchar_t* current_path,
    const wchar_t* rotated_path,
    const char* record,
    size_t record_size) noexcept {
    if (record_size == 0 || record_size > kMaxLifecycleLogBytes) {
        return ERROR_INVALID_PARAMETER;
    }
    DWORD error = bound_existing_file(rotated_path);
    if (error != ERROR_SUCCESS) {
        return error;
    }
    HANDLE current = open_or_create_current(current_path);
    if (current == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(current, &size) == 0) {
        error = GetLastError();
        CloseHandle(current);
        return error;
    }
    if (size.QuadPart > static_cast<LONGLONG>(kMaxLifecycleLogBytes)) {
        if (!trim_oversized_file(current, static_cast<uint64_t>(size.QuadPart))) {
            error = GetLastError();
            if (error == ERROR_SUCCESS) {
                error = ERROR_WRITE_FAULT;
            }
            CloseHandle(current);
            return error;
        }
        size.QuadPart = static_cast<LONGLONG>(kMaxLifecycleLogBytes);
    }
    if (size.QuadPart <= static_cast<LONGLONG>(kMaxLifecycleLogBytes - record_size)) {
        bool success = SetFilePointerEx(current, size, nullptr, FILE_BEGIN) != 0 &&
            write_all(current, record, record_size);
        if (!success) {
            error = GetLastError();
            if (error == ERROR_SUCCESS) {
                error = ERROR_WRITE_FAULT;
            }
        }
        CloseHandle(current);
        return error;
    }
    CloseHandle(current);

    if (!MoveFileExW(current_path, rotated_path, MOVEFILE_REPLACE_EXISTING)) {
        return GetLastError();
    }
    current = CreateFileW(
        current_path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (current == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    const bool success = write_all(current, record, record_size);
    if (!success) {
        error = GetLastError();
        if (error == ERROR_SUCCESS) {
            error = ERROR_WRITE_FAULT;
        }
    }
    CloseHandle(current);
    return error;
}

bool retryable(DWORD error) noexcept {
    switch (error) {
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_ACCESS_DENIED:
    case ERROR_BUSY:
    case ERROR_NOT_READY:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return true;
    default:
        return false;
    }
}

bool append_record_with_retry(
    HANDLE instance_mutex,
    const wchar_t* current_path,
    const wchar_t* rotated_path,
    const char* record,
    size_t record_size,
    DWORD retry_budget_ms) noexcept {
    if (current_path == nullptr || rotated_path == nullptr || record == nullptr ||
        record_size == 0 || record_size > kMaxLifecycleLogBytes) {
        return false;
    }
    const ULONGLONG started = GetTickCount64();
    const ULONGLONG deadline = started + retry_budget_ms;
    for (;;) {
        bool lock_held = instance_mutex == nullptr;
        if (!lock_held) {
            const ULONGLONG before_wait = GetTickCount64();
            if (before_wait >= deadline) {
                return false;
            }
            const ULONGLONG remaining_before_wait = deadline - before_wait;
            const DWORD wait = WaitForSingleObject(
                instance_mutex,
                static_cast<DWORD>(
                    std::min<ULONGLONG>(remaining_before_wait, kMutexLeaseMs)));
            lock_held = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
            if (!lock_held && wait != WAIT_TIMEOUT && wait != WAIT_ABANDONED) {
                return false;
            }
        }
        if (lock_held) {
            const DWORD error = append_bounded_record_locked(
                current_path,
                rotated_path,
                record,
                record_size);
            if (instance_mutex != nullptr) {
                ReleaseMutex(instance_mutex);
            }
            if (error == ERROR_SUCCESS) {
                return true;
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                return false;
            }
            // A failed file operation may retry only while budget remains.
            if (!retryable(error)) {
                return false;
            }
            const ULONGLONG remaining = deadline - now;
            Sleep(static_cast<DWORD>(std::min<ULONGLONG>(remaining, kRetrySleepMs)));
            continue;
        }
        // A lease timeout only says the other instance still owns the mutex.
        // Keep the remaining budget; the worker's retry must stay bounded.
        if (GetTickCount64() >= deadline) {
            return false;
        }
    }
}

}  // namespace

LifecycleLog::LifecycleLog() noexcept = default;

LifecycleLog::~LifecycleLog() noexcept {
    if (instance_mutex_ != nullptr) {
        CloseHandle(instance_mutex_);
    }
}

bool LifecycleLog::prepare(HMODULE module) noexcept {
    try {
        const std::wstring plugin_directory = module_directory(module);
        if (plugin_directory.empty()) {
            return false;
        }
        std::filesystem::path directory(plugin_directory);
        directory /= L"LeonidaRadio";
        directory /= L"logs";
        const std::filesystem::path current = directory / L"leonidaradio.log";
        const std::filesystem::path rotated = directory / L"leonidaradio.old.log";
        std::wstring name = instance_name_for(directory.wstring());
        if (name.empty()) {
            return false;
        }
        HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
        if (mutex == nullptr) {
            return false;
        }
        logs_directory_ = directory.wstring();
        current_path_ = current.wstring();
        rotated_path_ = rotated.wstring();
        instance_mutex_ = mutex;
        return true;
    } catch (...) {
        return false;
    }
}

HANDLE LifecycleLog::duplicate_instance_mutex() const noexcept {
    if (instance_mutex_ == nullptr) {
        return nullptr;
    }
    HANDLE duplicate = nullptr;
    if (!DuplicateHandle(
            GetCurrentProcess(),
            instance_mutex_,
            GetCurrentProcess(),
            &duplicate,
            SYNCHRONIZE | MUTEX_MODIFY_STATE,
            FALSE,
            0)) {
        return nullptr;
    }
    return duplicate;
}

bool LifecycleLog::ensure_ready() noexcept {
    try {
        if (logs_directory_.empty()) {
            return false;
        }
        std::error_code error;
        const auto directory = std::filesystem::path(logs_directory_);
        std::filesystem::create_directories(directory, error);
        if (error || !std::filesystem::is_directory(directory, error) || error) {
            return false;
        }
        const HANDLE probe = open_or_create_current(current_path_.c_str());
        if (probe == INVALID_HANDLE_VALUE) {
            return false;
        }
        CloseHandle(probe);
        return true;
    } catch (...) {
        return false;
    }
}

bool LifecycleLog::append(std::string_view entry) noexcept {
    try {
        if (logs_directory_.empty() || entry.size() > kMaxLifecycleLogBytes) {
            return false;
        }
        char stamp[kTimestampBytes];
        format_timestamp(stamp);
        constexpr size_t kSeparators = 2;
        if (entry.size() > kMaxLifecycleLogBytes - kSeparators - kTimestampBytes) {
            return false;
        }
        std::string record;
        record.reserve(kTimestampBytes + 1 + entry.size() + 1);
        record.append(stamp, kTimestampBytes);
        record += ' ';
        record.append(entry.data(), entry.size());
        record += '\n';
        return append_record_with_retry(
            instance_mutex_,
            current_path_.c_str(),
            rotated_path_.c_str(),
            record.data(),
            record.size(),
            kDefaultAppendRetryMs);
    } catch (...) {
        return false;
    }
}

bool append_timestamped_entry(
    HANDLE instance_mutex,
    const wchar_t* current_path,
    const wchar_t* rotated_path,
    const char* entry,
    size_t entry_size,
    DWORD retry_budget_ms) noexcept {
    if (current_path == nullptr || rotated_path == nullptr || entry == nullptr ||
        entry_size > kMaxWorkerEntryBytes) {
        return false;
    }
    constexpr size_t kSeparators = 2;
    char record[kTimestampBytes + 1 + kMaxWorkerEntryBytes + 1];
    format_timestamp(record);
    record[kTimestampBytes] = ' ';
    for (size_t index = 0; index < entry_size; ++index) {
        record[kTimestampBytes + 1 + index] = entry[index];
    }
    record[kTimestampBytes + 1 + entry_size] = '\n';
    return append_record_with_retry(
        instance_mutex,
        current_path,
        rotated_path,
        record,
        kTimestampBytes + kSeparators + entry_size,
        retry_budget_ms);
}

}  // namespace leonidaradio::runtime
