#pragma once

#include <filesystem>
#include <string>
#include <system_error>

#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifdef _WIN32
#include <Windows.h>
#endif

namespace leonidaradio::resources {

// 在 Win32 文件 I/O 边界显式使用扩展长度路径，避免依赖宿主进程的长路径感知
// 设置。已经带有扩展或设备前缀的路径保持原样。
[[nodiscard]] inline std::filesystem::path extended_path(
    const std::filesystem::path& path) {
#ifdef _WIN32
    if (path.empty()) {
        return path;
    }
    std::wstring text = path.wstring();
    if (text.rfind(L"\\\\?\\", 0) == 0 || text.rfind(L"\\\\.\\", 0) == 0) {
        return path;
    }

    std::filesystem::path normalized = path;
    if (text.size() >= 2 && (text[0] == L'\\' || text[0] == L'/') &&
        (text[1] == L'\\' || text[1] == L'/')) {
        normalized = normalized.make_preferred();
        text = normalized.wstring();
        if (text.size() >= 2 && text[0] == L'\\' && text[1] == L'/') {
            text[1] = L'\\';
        }
        normalized = std::filesystem::path(text).lexically_normal();
        text = normalized.wstring();
        while (text.size() > 2 && text.back() == L'\\') {
            text.pop_back();
        }
        return std::filesystem::path(L"\\\\?\\UNC\\" + text.substr(2));
    }

    std::error_code error;
    if (!normalized.is_absolute()) {
        normalized = std::filesystem::absolute(normalized, error);
        if (error) {
            return path;
        }
    }
    normalized = normalized.make_preferred().lexically_normal();
    text = normalized.wstring();
    while (text.size() > 3 && text.back() == L'\\') {
        text.pop_back();
    }
    return std::filesystem::path(L"\\\\?\\" + text);
#else
    return path;
#endif
}

// 去掉扩展长度前缀，得到可展示、比较和写回配置的常规路径。
[[nodiscard]] inline std::filesystem::path plain_path(
    const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring text = path.wstring();
    if (text.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return std::filesystem::path(L"\\\\" + text.substr(8));
    }
    if (text.rfind(L"\\\\?\\", 0) == 0) {
        const std::wstring rest = text.substr(4);
        if (rest.size() >= 2 && rest[1] == L':' &&
            ((rest[0] >= L'A' && rest[0] <= L'Z') ||
             (rest[0] >= L'a' && rest[0] <= L'z')) &&
            (rest.size() == 2 || rest[2] == L'\\' || rest[2] == L'/')) {
            return std::filesystem::path(rest);
        }
    }
#endif
    return path;
}

// SQLite 等接受 UTF-8 文件名的接口使用扩展长度路径的 UTF-8 形式。
[[nodiscard]] inline std::string extended_path_utf8(
    const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring text = extended_path(path).wstring();
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        result.data(), size, nullptr, nullptr);
    return result;
#else
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#endif
}

}  // namespace leonidaradio::resources
