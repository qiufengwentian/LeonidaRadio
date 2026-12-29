#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::settings::detail {

namespace {

std::vector<std::wstring_view> split_locale_name(std::wstring_view name) noexcept {
    std::vector<std::wstring_view> tokens;
    std::size_t start = 0;
    while (start < name.size()) {
        std::size_t separator = name.find_first_of(L"-_", start);
        if (separator == std::wstring_view::npos) {
            separator = name.size();
        }
        const std::wstring_view token = name.substr(start, separator - start);
        if (!token.empty()) {
            tokens.emplace_back(token.data(), token.size());
        }
        start = separator + 1;
    }
    return tokens;
}

bool is_ascii_alpha(std::wstring_view token) noexcept {
    return !token.empty() &&
        std::all_of(token.begin(), token.end(), [](wchar_t character) {
            return (character >= L'a' && character <= L'z') ||
                (character >= L'A' && character <= L'Z');
        });
}

std::wstring lowercase_wide(std::wstring_view text) noexcept {
    std::wstring result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::tolower(static_cast<unsigned char>(ch)));
    });
    return result;
}

std::wstring uppercase_wide(std::wstring_view text) noexcept {
    std::wstring result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::toupper(static_cast<unsigned char>(ch)));
    });
    return result;
}

UiLanguage ui_language_from_locale_name(std::wstring_view name) noexcept {
    const std::wstring normalized = lowercase_wide(name);
    if (normalized == L"en" || normalized.starts_with(L"en-") ||
        normalized.starts_with(L"en_")) {
        return UiLanguage::english;
    }
    const std::vector<std::wstring_view> tokens = split_locale_name(name);
    if (tokens.empty()) {
        return {};
    }
    const std::wstring language = lowercase_wide(tokens.front());
    std::wstring script;
    std::wstring region;
    for (std::size_t index = 1; index < tokens.size(); ++index) {
        const std::wstring_view token = tokens[index];
        if (is_ascii_alpha(token) && token.size() == 4 && script.empty()) {
            script = uppercase_wide(token);
            continue;
        }
        if (is_ascii_alpha(token) && token.size() == 2 && region.empty()) {
            region = uppercase_wide(token);
        }
    }
    if (language != L"zh") {
        return UiLanguage::english;
    }
    if (script == L"HANT" || region == L"TW" || region == L"HK" || region == L"MO") {
        return UiLanguage::traditional_chinese;
    }
    return UiLanguage::simplify_chinese;
}

}  // namespace

UiLanguage ui_language_from_preference(
    const std::vector<std::wstring>& preferred_names) noexcept {
    for (const std::wstring& name : preferred_names) {
        const UiLanguage matched = ui_language_from_locale_name(name);
        if (matched != UiLanguage::english) {
            return matched;
        }
        const std::wstring normalized = lowercase_wide(name);
        if (normalized == L"en" || normalized.starts_with(L"en-") ||
            normalized.starts_with(L"en_")) {
            return UiLanguage::english;
        }
    }
    return UiLanguage::english;
}

std::vector<std::wstring> windows_preferred_ui_languages() {
    ULONG language_count = 0;
    ULONG char_count = 0;
    if (GetUserPreferredUILanguages(
            MUI_LANGUAGE_NAME, &language_count, nullptr, &char_count) == FALSE ||
        char_count < 2) {
        return {};
    }
    std::vector<wchar_t> buffer(char_count, L'\0');
    if (GetUserPreferredUILanguages(
            MUI_LANGUAGE_NAME, &language_count, buffer.data(), &char_count) == FALSE) {
        return {};
    }
    std::vector<std::wstring> result;
    std::size_t offset = 0;
    while (offset + 1 < buffer.size()) {
        const wchar_t* start = buffer.data() + offset;
        const std::size_t length = std::wcslen(start);
        if (length == 0) {
            break;
        }
        result.emplace_back(start, length);
        offset += length + 1;
    }
    return result;
}

UiLanguage detect_ui_language(
    const std::vector<std::wstring>& preferred) noexcept {
    return ui_language_from_preference(preferred);
}

UiLanguage detect_system_ui_language() {
    std::vector<std::wstring> preferred = windows_preferred_ui_languages();
    const UiLanguage matched = ui_language_from_preference(preferred);
    if (matched != UiLanguage::english) {
        return matched;
    }
    if (std::any_of(preferred.begin(), preferred.end(),
            [](const std::wstring& name) {
                const std::wstring normalized = lowercase_wide(name);
                return normalized == L"en" ||
                    normalized.starts_with(L"en-") ||
                    normalized.starts_with(L"en_");
            })) {
        return UiLanguage::english;
    }
    const LANGID language_id = GetUserDefaultUILanguage();
    wchar_t locale_name[LOCALE_NAME_MAX_LENGTH]{};
    const int length = LCIDToLocaleName(
        MAKELCID(language_id, SORT_DEFAULT),
        locale_name,
        LOCALE_NAME_MAX_LENGTH,
        0);
    if (length > 1) {
        const UiLanguage default_ui_language = ui_language_from_locale_name(
            std::wstring_view(locale_name, static_cast<std::size_t>(length - 1)));
        if (default_ui_language != UiLanguage::english) {
            return default_ui_language;
        }
    }
    return UiLanguage::english;
}

}  // namespace leonidaradio::settings::detail
