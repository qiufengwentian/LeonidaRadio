#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace leonidaradio::settings {

namespace {

constexpr std::string_view kUiSimplify = "zh-CN";
constexpr std::string_view kUiTraditional = "zh-TW";
constexpr std::string_view kUiEnglish = "en";
constexpr std::string_view kLegacyUiSimplify = "zh-Hans";
constexpr std::string_view kLegacyUiTraditional = "zh-Hant";
constexpr std::string_view kModeBilingual = "bilingual";
constexpr std::string_view kModeOriginal = "original";
constexpr std::string_view kModeTranslation = "translation";
constexpr std::string_view kOrderTranslationFirst = "translation_first";
constexpr std::string_view kOrderOriginalFirst = "original_first";
constexpr std::string_view kMissingFallbackOriginal = "fallback_original";
constexpr std::string_view kMissingHide = "hide";
constexpr std::string_view kStartupCheckTrue = "true";
constexpr std::string_view kStartupCheckFalse = "false";
constexpr std::string_view kUiLanguageAuto = "auto";
constexpr std::string_view kUiLanguageManual = "manual";
constexpr std::string_view kSubtitleLanguageMode = "subtitle_language_mode";
constexpr std::string_view kSubtitleLanguage = "subtitle_language";
constexpr std::string_view kChannelLanguages = "channel_languages";
constexpr std::string_view kHotkeys = "hotkeys";
constexpr std::string_view kHotkeyActionKeys[7] = {
    "toggle_settings",
    "toggle_hud_visibility",
    "toggle_lyrics",
    "toggle_tactical_board",
    "toggle_pedestrian_captions",
    "switch_profile",
    "toggle_layout_edit",
};

std::string_view tag(UiLanguage value) noexcept {
    switch (value) {
        case UiLanguage::simplify_chinese:
            return kUiSimplify;
        case UiLanguage::traditional_chinese:
            return kUiTraditional;
        case UiLanguage::english:
            return kUiEnglish;
    }
    return kUiSimplify;
}

std::string_view channel_key(CaptionChannel channel) noexcept {
    switch (channel) {
        case CaptionChannel::radio: return "radio";
        case CaptionChannel::lyrics: return "lyrics";
        case CaptionChannel::pedestrian: return "pedestrian";
        case CaptionChannel::police: return "police";
    }
    return "radio";
}

std::size_t hotkey_index(HotkeyAction action) noexcept {
    return static_cast<std::size_t>(action);
}

std::string_view hotkey_action_key_impl(HotkeyAction action) noexcept {
    const std::size_t index = hotkey_index(action);
    return index < 7
        ? kHotkeyActionKeys[index]
        : kHotkeyActionKeys[0];
}

HotkeyBinding default_hotkey_impl(HotkeyAction action) noexcept {
    return action == HotkeyAction::toggle_settings
        ? HotkeyBinding{MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '0'}
        : HotkeyBinding{};
}

bool valid_hotkey_binding_impl(const HotkeyBinding& binding) noexcept {
    constexpr UINT kAllowedModifiers =
        MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN | MOD_NOREPEAT;
    if (binding.virtual_key == 0) {
        return binding.modifiers == 0u;
    }
    return (binding.modifiers & ~kAllowedModifiers) == 0u &&
        (binding.modifiers & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)) != 0 &&
        binding.virtual_key >= 0x01 && binding.virtual_key <= 0xFE;
}

std::string_view tag(CaptionMode value) noexcept {
    switch (value) {
        case CaptionMode::bilingual:
            return kModeBilingual;
        case CaptionMode::original:
            return kModeOriginal;
        case CaptionMode::translation:
            return kModeTranslation;
    }
    return kModeBilingual;
}

std::string_view tag(BilingualOrder value) noexcept {
    switch (value) {
        case BilingualOrder::translation_first:
            return kOrderTranslationFirst;
        case BilingualOrder::original_first:
            return kOrderOriginalFirst;
    }
    return kOrderTranslationFirst;
}

std::string_view tag(MissingTranslationPolicy value) noexcept {
    switch (value) {
        case MissingTranslationPolicy::fallback_original:
            return kMissingFallbackOriginal;
        case MissingTranslationPolicy::hide:
            return kMissingHide;
    }
    return kMissingFallbackOriginal;
}

bool parse_ui_language(std::string_view value, UiLanguage& out) noexcept {
    if (value == kUiSimplify) {
        out = UiLanguage::simplify_chinese;
    } else if (value == kUiTraditional) {
        out = UiLanguage::traditional_chinese;
    } else if (value == kUiEnglish) {
        out = UiLanguage::english;
    } else if (value == kLegacyUiSimplify) {
        out = UiLanguage::simplify_chinese;
    } else if (value == kLegacyUiTraditional) {
        out = UiLanguage::traditional_chinese;
    } else {
        return false;
    }
    return true;
}

bool parse_caption_mode(std::string_view value, CaptionMode& out) noexcept {
    if (value == kModeBilingual) {
        out = CaptionMode::bilingual;
    } else if (value == kModeOriginal) {
        out = CaptionMode::original;
    } else if (value == kModeTranslation) {
        out = CaptionMode::translation;
    } else {
        return false;
    }
    return true;
}

bool parse_bilingual_order(std::string_view value, BilingualOrder& out) noexcept {
    if (value == kOrderTranslationFirst) {
        out = BilingualOrder::translation_first;
    } else if (value == kOrderOriginalFirst) {
        out = BilingualOrder::original_first;
    } else {
        return false;
    }
    return true;
}

bool parse_missing_translation_policy(
    std::string_view value, MissingTranslationPolicy& out) noexcept {
    if (value == kMissingFallbackOriginal) {
        out = MissingTranslationPolicy::fallback_original;
    } else if (value == kMissingHide) {
        out = MissingTranslationPolicy::hide;
    } else {
        return false;
    }
    return true;
}

bool parse_json_bool(std::string_view input, std::size_t& position, bool& out) noexcept {
    if (input.substr(position, 4) == "true") {
        position += 4;
        out = true;
        return true;
    }
    if (input.substr(position, 5) == "false") {
        position += 5;
        out = false;
        return true;
    }
    return false;
}

std::string serialize(const SettingsState& state) {
    std::string text;
    text.reserve(360);
    text += "{\n";
    text += "  \"schema_version\": " + std::to_string(state.schema_version) + ",\n";
    text += "  \"ui_language\": \"" + std::string(tag(state.ui_language)) + "\",\n";
    text += "  \"ui_language_mode\": \"" +
        std::string(state.ui_language_manual ? kUiLanguageManual : kUiLanguageAuto) + "\",\n";
    text += "  \"subtitle_language_mode\": \"" +
        std::string(state.subtitle_language_manual ? kUiLanguageManual : kUiLanguageAuto) + "\",\n";
    text += "  \"subtitle_language\": \"" + state.subtitle_language + "\",\n";
    text += "  \"channel_languages\": {\n";
    for (const auto channel : kCaptionChannels) {
        text += "    \"" + std::string(channel_key(channel)) + "\": \"" +
            state.channel_languages[static_cast<std::size_t>(channel)] + "\"";
        if (channel != kCaptionChannels.back()) {
            text.push_back(',');
        }
        text.push_back('\n');
    }
    text += "  },\n";
    text += "  \"han_spacing_percent\": " + std::to_string(state.han_spacing_percent) + ",\n";
    text += "  \"lyrics_mode\": \"" + std::string(tag(state.lyrics_mode)) + "\",\n";
    text += "  \"bottom_caption_mode\": \"" + std::string(tag(state.bottom_caption_mode)) + "\",\n";
    text += "  \"bilingual_order\": \"" + std::string(tag(state.bilingual_order)) + "\",\n";
    text += "  \"missing_translation_policy\": \"" +
        std::string(tag(state.missing_translation_policy)) + "\",\n";
    text += "  \"police_caption_mode\": \"" +
        std::string(tag(state.police_caption_mode)) + "\",\n";
    text += "  \"lyrics_mode_explicit\": " +
        std::string(state.lyrics_mode_explicit ? kStartupCheckTrue : kStartupCheckFalse) + ",\n";
    text += "  \"startup_update_check\": " +
        std::string(state.startup_update_check ? kStartupCheckTrue : kStartupCheckFalse) + ",\n";
    text += "  \"hotkeys\": {\n";
    for (const auto action : kHotkeyActions) {
        text += "    \"" + std::string(hotkey_action_key_impl(action)) + "\": ";
        const HotkeyBinding& binding = state.hotkeys[hotkey_index(action)];
        if (binding == HotkeyBinding{}) {
            text += "null";
        } else {
            text += "{\"modifiers\":" + std::to_string(binding.modifiers) +
                ",\"virtual_key\":" + std::to_string(binding.virtual_key) + "}";
        }
        if (action != kHotkeyActions.back()) {
            text.push_back(',');
        }
        text.push_back('\n');
    }
    text += "  }\n";
    text += "}\n";
    return text;
}

class FlatJsonParser {
public:
    explicit FlatJsonParser(std::string_view input) noexcept : input_(input) {}

    bool parse(SettingsState& raw) noexcept {
        has_ui_language_mode_ = false;
        has_legacy_ui_language_ = false;
        has_lyrics_mode_ = false;
        has_lyrics_mode_explicit_ = false;
        has_subtitle_language_mode_ = false;
        has_subtitle_language_ = false;
        has_channel_languages_ = false;
        has_hotkeys_ = false;
        skip_space();
        if (!consume('{')) {
            return false;
        }
        skip_space();
        if (consume('}')) {
            return finish() && resolve_ui_language_intent(raw) &&
                resolve_lyrics_mode_intent(raw);
        }
        for (;;) {
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (!consume(':')) {
                return false;
            }
            skip_space();
            if (peek() == '"') {
                std::string value;
                if (!parse_string(value)) {
                    return false;
                }
                if (!assign_string(key, value, raw)) {
                    return false;
                }
            } else if (key == kChannelLanguages) {
                if (!parse_channel_languages(raw)) {
                    return false;
                }
            } else if (key == kHotkeys) {
                has_hotkeys_ = true;
                if (!parse_hotkeys(raw)) {
                    return false;
                }
            } else if (key == "startup_update_check" || key == "lyrics_mode_explicit") {
                bool value = false;
                if (!parse_json_bool(input_, position_, value) ||
                    !assign_bool(key, value, raw)) {
                    return false;
                }
            } else {
                std::int64_t number = 0;
                if (!parse_integer(number)) {
                    return false;
                }
                if (!assign_integer(key, number, raw)) {
                    return false;
                }
            }
            skip_space();
            if (consume('}')) {
                return finish() && resolve_ui_language_intent(raw) &&
                    resolve_lyrics_mode_intent(raw);
            }
            if (!consume(',')) {
                return false;
            }
            skip_space();
        }
    }

    bool parse_channel_languages(SettingsState& raw) noexcept {
        if (!consume('{')) {
            return false;
        }
        skip_space();
        if (consume('}')) {
            has_channel_languages_ = true;
            return true;
        }
        for (;;) {
            std::string key;
            std::string value;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (!consume(':')) {
                return false;
            }
            skip_space();
            if (!parse_string(value)) {
                return false;
            }
            bool matched = false;
            for (const auto channel : kCaptionChannels) {
                if (key == channel_key(channel)) {
                    raw.channel_languages[static_cast<std::size_t>(channel)] = value;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                return false;
            }
            skip_space();
            if (consume('}')) {
                has_channel_languages_ = true;
                return true;
            }
            if (!consume(',')) {
                return false;
            }
            skip_space();
        }
    }

    bool parse_hotkeys(SettingsState& raw) noexcept {
        if (!consume('{')) {
            return false;
        }
        skip_space();
        if (consume('}')) {
            return true;
        }
        for (;;) {
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (!consume(':')) {
                return false;
            }
            skip_space();
            if (consume('n') && input_.substr(position_, 3) == "ull") {
                position_ += 3;
            } else if (!consume('{')) {
                return false;
            } else {
                bool matched = false;
                for (const auto action : kHotkeyActions) {
                    if (key == hotkey_action_key_impl(action)) {
                        raw.hotkeys[hotkey_index(action)] =
                            parse_hotkey_binding();
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    return false;
                }
            }
            skip_space();
            if (consume('}')) {
                return true;
            }
            if (!consume(',')) {
                return false;
            }
            skip_space();
        }
    }

    HotkeyBinding parse_hotkey_binding() noexcept {
        HotkeyBinding binding{};
        bool has_modifiers = false;
        bool has_virtual_key = false;
        skip_space();
        if (consume('}')) {
            return {};
        }
        for (;;) {
            std::string key;
            if (!parse_string(key)) {
                return {};
            }
            skip_space();
            if (!consume(':')) {
                return {};
            }
            skip_space();
            std::int64_t number = 0;
            if (!parse_integer(number) || number < 0 || number > 0xFFFFFFFFLL) {
                return {};
            }
            if (key == "modifiers") {
                binding.modifiers = static_cast<UINT>(number);
                has_modifiers = true;
            } else if (key == "virtual_key") {
                binding.virtual_key = static_cast<UINT>(number);
                has_virtual_key = true;
            } else {
                return {};
            }
            skip_space();
            if (consume('}')) {
                return has_modifiers && has_virtual_key ? binding : HotkeyBinding{};
            }
            if (!consume(',')) {
                return {};
            }
            skip_space();
        }
    }

private:
    char peek() const noexcept {
        return position_ < input_.size() ? input_[position_] : '\0';
    }

    void skip_space() noexcept {
        while (position_ < input_.size()) {
            const char value = input_[position_];
            if (value != ' ' && value != '\n' && value != '\r' && value != '\t') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char expected) noexcept {
        if (peek() != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    bool parse_string(std::string& out) noexcept {
        if (!consume('"')) {
            return false;
        }
        out.clear();
        while (position_ < input_.size()) {
            const char value = input_[position_++];
            if (value == '"') {
                return true;
            }
            if (static_cast<unsigned char>(value) < 0x20u) {
                return false;
            }
            if (value == '\\') {
                if (position_ >= input_.size()) {
                    return false;
                }
                const char escaped = input_[position_++];
                if (escaped == '"' || escaped == '\\' || escaped == '/') {
                    out.push_back(escaped);
                } else if (escaped == 'n') {
                    out.push_back('\n');
                } else if (escaped == 'r') {
                    out.push_back('\r');
                } else if (escaped == 't') {
                    out.push_back('\t');
                } else {
                    return false;
                }
                continue;
            }
            out.push_back(value);
        }
        return false;
    }

    bool parse_integer(std::int64_t& out) noexcept {
        const std::size_t start = position_;
        if (peek() == '-') {
            ++position_;
        }
        const std::size_t digits_start = position_;
        while (peek() >= '0' && peek() <= '9') {
            ++position_;
        }
        if (digits_start == position_) {
            return false;
        }
        const std::string_view token = input_.substr(start, position_ - start);
        const auto result = std::from_chars(token.data(), token.data() + token.size(), out);
        return result.ec == std::errc{} && result.ptr == token.data() + token.size();
    }

    bool assign_string(
        const std::string& key,
        const std::string& value,
        SettingsState& raw) noexcept {
        if (key == "ui_language") {
            UiLanguage parsed = raw.ui_language;
            if (parse_ui_language(value, parsed)) {
                raw.ui_language = parsed;
                has_legacy_ui_language_ = true;
            }
        } else if (key == "ui_language_mode") {
            raw.ui_language_manual = value == kUiLanguageManual;
            has_ui_language_mode_ = true;
        } else if (key == "lyrics_mode") {
            CaptionMode parsed = raw.lyrics_mode;
            if (parse_caption_mode(value, parsed)) {
                raw.lyrics_mode = parsed;
                has_lyrics_mode_ = true;
            }
        } else if (key == "bottom_caption_mode") {
            CaptionMode parsed = raw.bottom_caption_mode;
            if (parse_caption_mode(value, parsed)) {
                raw.bottom_caption_mode = parsed;
            }
        } else if (key == "bilingual_order") {
            BilingualOrder parsed = raw.bilingual_order;
            if (parse_bilingual_order(value, parsed)) {
                raw.bilingual_order = parsed;
            }
        } else if (key == "missing_translation_policy") {
            MissingTranslationPolicy parsed = raw.missing_translation_policy;
            if (parse_missing_translation_policy(value, parsed)) {
                raw.missing_translation_policy = parsed;
            }
        } else if (key == "police_caption_mode") {
            CaptionMode parsed = raw.police_caption_mode;
            if (parse_caption_mode(value, parsed)) {
                raw.police_caption_mode = parsed;
            }
        } else if (key == "lyrics_mode_explicit") {
            raw.lyrics_mode_explicit = value == kStartupCheckTrue;
            has_lyrics_mode_explicit_ = true;
        } else if (key == kSubtitleLanguageMode) {
            raw.subtitle_language_manual = value == kUiLanguageManual;
            has_subtitle_language_mode_ = true;
        } else if (key == kSubtitleLanguage) {
            raw.subtitle_language = value;
            has_subtitle_language_ = true;
        } else if (key == kHotkeys) {
            return false;
        }
        return true;
    }

    bool assign_bool(
        const std::string& key,
        bool value,
        SettingsState& raw) noexcept {
        if (key == "startup_update_check") {
            raw.startup_update_check = value;
        } else if (key == "lyrics_mode_explicit") {
            raw.lyrics_mode_explicit = value;
            has_lyrics_mode_explicit_ = true;
        }
        return true;
    }

    bool assign_integer(
        const std::string& key,
        std::int64_t value,
        SettingsState& raw) noexcept {
        if (key == "schema_version") {
            if (value < -2147483648LL || value > 2147483647LL) {
                raw.schema_version = 0;
            } else {
                raw.schema_version = static_cast<std::uint32_t>(value);
            }
        } else if (key == "han_spacing_percent") {
            raw.han_spacing_percent = value < -2147483648LL
                ? -50
                : value > 2147483647LL ? 0 : static_cast<int>(value);
        }
        return true;
    }

    bool finish() noexcept {
        skip_space();
        return position_ == input_.size();
    }

    bool resolve_ui_language_intent(SettingsState& raw) const noexcept {
        if (!has_ui_language_mode_ && has_legacy_ui_language_) {
            raw.ui_language_manual = true;
        }
        if (!has_subtitle_language_mode_ && has_subtitle_language_ &&
            !raw.subtitle_language.empty()) {
            raw.subtitle_language_manual = true;
        }
        if (!raw.subtitle_language_manual) {
            raw.subtitle_language.clear();
        }
        if (!has_channel_languages_) {
            raw.channel_languages = {};
        }
        if (!has_hotkeys_) {
            for (const auto action : kHotkeyActions) {
                raw.hotkeys[hotkey_index(action)] = default_hotkey_impl(action);
            }
        }
        return true;
    }

    // 显式标志与键序无关：标志在场时以标志为准；只有歌词模式时沿用既有显式兼容。
    bool resolve_lyrics_mode_intent(SettingsState& raw) const noexcept {
        if (!has_lyrics_mode_explicit_ && has_lyrics_mode_) {
            raw.lyrics_mode_explicit = true;
        }
        return true;
    }

    std::string_view input_;
    std::size_t position_ = 0;
    bool has_ui_language_mode_ = false;
    bool has_legacy_ui_language_ = false;
    bool has_lyrics_mode_ = false;
    bool has_lyrics_mode_explicit_ = false;
    bool has_subtitle_language_mode_ = false;
    bool has_subtitle_language_ = false;
    bool has_channel_languages_ = false;
    bool has_hotkeys_ = false;
};

bool read_file(const std::filesystem::path& path, std::string& text) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !input.bad();
}

bool quarantine_corrupt_file(const std::filesystem::path& path) noexcept {
    std::filesystem::path backup = path;
    backup += L".corrupt";
    return MoveFileExW(path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

bool write_atomic(const std::filesystem::path& path, const std::string& text) noexcept {
    std::error_code error;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return false;
        }
    }
    std::filesystem::path temporary = path;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const HANDLE file = CreateFileW(
        temporary.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool ok = true;
    std::size_t offset = 0;
    while (offset < text.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
            text.size() - offset, 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(file, text.data() + offset, chunk, &written, nullptr) ||
            written == 0) {
            ok = false;
            break;
        }
        offset += written;
    }
    if (ok) {
        ok = FlushFileBuffers(file) != FALSE;
    }
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    if (!MoveFileExW(
            temporary.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace

HotkeyBinding default_hotkey(HotkeyAction action) noexcept {
    return default_hotkey_impl(action);
}

std::string_view hotkey_action_key(HotkeyAction action) noexcept {
    return hotkey_action_key_impl(action);
}

SettingsState default_settings() noexcept {
    SettingsState state;
    state.schema_version = 1;
    state.ui_language = UiLanguage::simplify_chinese;
    state.ui_language_manual = false;
    state.subtitle_language_manual = false;
    state.subtitle_language.clear();
    state.channel_languages = {};
    state.han_spacing_percent = -40;
    state.lyrics_mode = CaptionMode::bilingual;
    state.bottom_caption_mode = CaptionMode::translation;
    state.bilingual_order = BilingualOrder::translation_first;
    state.missing_translation_policy = MissingTranslationPolicy::fallback_original;
    state.police_caption_mode = CaptionMode::translation;
    state.lyrics_mode_explicit = false;
    for (const auto action : kHotkeyActions) {
        state.hotkeys[hotkey_index(action)] = default_hotkey_impl(action);
    }
    return state;
}

bool valid(const SettingsState& state) noexcept {
    return state.schema_version == 1 &&
        state.ui_language >= UiLanguage::simplify_chinese &&
        state.ui_language <= UiLanguage::english &&
        (!state.subtitle_language_manual || !state.subtitle_language.empty()) &&
        state.han_spacing_percent >= -50 &&
        state.han_spacing_percent <= 0 &&
        state.lyrics_mode >= CaptionMode::bilingual &&
        state.lyrics_mode <= CaptionMode::translation &&
        state.bottom_caption_mode >= CaptionMode::bilingual &&
        state.bottom_caption_mode <= CaptionMode::translation &&
        state.bilingual_order >= BilingualOrder::translation_first &&
        state.bilingual_order <= BilingualOrder::original_first &&
        state.missing_translation_policy >= MissingTranslationPolicy::fallback_original &&
        state.missing_translation_policy <= MissingTranslationPolicy::hide &&
        state.police_caption_mode >= CaptionMode::bilingual &&
        state.police_caption_mode <= CaptionMode::translation &&
        std::all_of(kHotkeyActions.begin(), kHotkeyActions.end(),
            [&](HotkeyAction action) {
                return valid_hotkey_binding_impl(state.hotkeys[hotkey_index(action)]);
            });
}

SettingsState sanitize(SettingsState state) noexcept {
    const SettingsState defaults = default_settings();
    state.schema_version = 1;
    state.han_spacing_percent = std::clamp(state.han_spacing_percent, -50, 0);
    if (state.ui_language < UiLanguage::simplify_chinese ||
        state.ui_language > UiLanguage::english) {
        state.ui_language = defaults.ui_language;
    }
    if (!state.subtitle_language_manual || state.subtitle_language.empty()) {
        state.subtitle_language_manual = false;
        state.subtitle_language.clear();
    }
    if (state.lyrics_mode < CaptionMode::bilingual ||
        state.lyrics_mode > CaptionMode::translation) {
        state.lyrics_mode = defaults.lyrics_mode;
    }
    if (state.bottom_caption_mode < CaptionMode::bilingual ||
        state.bottom_caption_mode > CaptionMode::translation) {
        state.bottom_caption_mode = defaults.bottom_caption_mode;
    }
    if (state.bilingual_order < BilingualOrder::translation_first ||
        state.bilingual_order > BilingualOrder::original_first) {
        state.bilingual_order = defaults.bilingual_order;
    }
    if (state.missing_translation_policy < MissingTranslationPolicy::fallback_original ||
        state.missing_translation_policy > MissingTranslationPolicy::hide) {
        state.missing_translation_policy = defaults.missing_translation_policy;
    }
    if (state.police_caption_mode < CaptionMode::bilingual ||
        state.police_caption_mode > CaptionMode::translation) {
        state.police_caption_mode = defaults.police_caption_mode;
    }
    for (const auto action : kHotkeyActions) {
        const std::size_t index = hotkey_index(action);
        if (!valid_hotkey_binding_impl(state.hotkeys[index])) {
            state.hotkeys[index] = defaults.hotkeys[index];
        } else if (state.hotkeys[index] != HotkeyBinding{}) {
            state.hotkeys[index].modifiers |= MOD_NOREPEAT;
        }
    }
    return state;
}

LoadStatus load_settings_file(
    const std::filesystem::path& path,
    SettingsState& out) noexcept {
    out = default_settings();
    std::error_code error;
    const bool exists = std::filesystem::exists(path, error);
    if (error) {
        return LoadStatus::unreadable;
    }
    if (!exists) {
        return LoadStatus::defaults;
    }
    std::string text;
    try {
        if (!read_file(path, text)) {
            return LoadStatus::unreadable;
        }
        SettingsState raw;
        FlatJsonParser parser(text);
        if (!parser.parse(raw)) {
            if (!quarantine_corrupt_file(path)) {
                return LoadStatus::unreadable;
            }
            out = default_settings();
            (void)write_atomic(path, serialize(out));
            return LoadStatus::recovered_corrupt_file;
        }
        out = sanitize(raw);
        return LoadStatus::loaded;
    } catch (...) {
        return LoadStatus::unreadable;
    }
}

SaveStatus save_settings_file(
    const std::filesystem::path& path,
    const SettingsState& state) noexcept {
    try {
        const SettingsState normalized = sanitize(state);
        const std::string text = serialize(normalized);
        std::error_code error;
        if (std::filesystem::exists(path, error) && !error) {
            std::string existing;
            if (read_file(path, existing) && existing == text) {
                return SaveStatus::unchanged;
            }
        }
        return write_atomic(path, text) ? SaveStatus::saved : SaveStatus::failed;
    } catch (...) {
        return SaveStatus::failed;
    }
}

}  // namespace leonidaradio::settings
