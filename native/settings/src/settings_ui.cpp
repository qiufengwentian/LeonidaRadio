#include "leonidaradio/settings/detail/runtime_control.hpp"
#include "leonidaradio/settings/detail/diagnostics_ui_text.hpp"

#include "leonidaradio/settings/detail/resource_ui_text.hpp"

#include "leonidaradio/hud/render.hpp"

#include <windows.h>
#include <windowsx.h>

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite.h>
#include <shobjidl_core.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace leonidaradio::settings::detail {

std::mutex& ui_test_picker_mutex() noexcept {
    static std::mutex instance;
    return instance;
}

std::function<std::wstring(bool folder)>& ui_test_picker_handler() noexcept {
    static std::function<std::wstring(bool folder)> instance;
    return instance;
}

using Microsoft::WRL::ComPtr;
using namespace leonidaradio::hud;

struct UiResources {
    SettingsControl* owner = nullptr;
    std::unique_ptr<TextLayoutCache> ui_layouts;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1HwndRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    std::size_t resource_active_index = 0;
};

void UiResourcesDeleter::operator()(void* pointer) const noexcept {
    delete static_cast<UiResources*>(pointer);
}

UiResources* ui_resources(SettingsControl& control) noexcept {
    return static_cast<UiResources*>(control.ui.get());
}

const UiResources* ui_resources(const SettingsControl& control) noexcept {
    return static_cast<const UiResources*>(control.ui.get());
}

std::wstring resource_status_line(
    UiLanguage language,
    const ResourceSnapshot& resources) {
    const ResourceUiText text = resource_ui_text(language);
    const ResourceUiText core_text = resource_ui_text(UiLanguage::simplify_chinese);
    const auto localize = [&](const std::wstring& message) -> std::wstring {
        if (message == core_text.request_failed) {
            return std::wstring(text.request_failed);
        }
        if (message == core_text.snapshot_failed) {
            return std::wstring(text.snapshot_failed);
        }
        if (message == core_text.unavailable) {
            return std::wstring(text.unavailable);
        }
        const std::wstring_view message_view = message;
        const std::wstring_view translated =
            resource_status_translation(language, message_view);
        if (!translated.empty()) {
            return std::wstring(translated);
        }
        if (language == UiLanguage::english &&
            message.find(L"cues ") != std::wstring::npos &&
            message.find(L"missing ") != std::wstring::npos) {
            return message;
        }
        return localized_service_message(language, message_view);
    };
    if (resources.download.running) {
        return download_progress_line(language, resources.download);
    }
    if (resources.task.running) {
        return std::wstring(text.processing);
    }
    if (!resources.task.last_error.empty()) {
        return localize(resources.task.last_error);
    }
    if (!resources.status_message.empty()) {
        return localize(resources.status_message);
    }
    return std::wstring(text.ready);
}

std::wstring download_progress_line(
    UiLanguage language,
    const ResourceDownloadSnapshot& download) {
    const ResourceUiText text = resource_ui_text(language);
    std::wstring label;
    switch (download.stage) {
        case ResourceDownloadStage::fetching_index:
            label = std::wstring(text.download_stage_index);
            break;
        case ResourceDownloadStage::installing:
            label = std::wstring(text.download_stage_install);
            break;
        default:
            label = std::wstring(text.download_progress);
            break;
    }
    if (download.expected_bytes == 0) {
        return label;
    }
    const std::uint64_t percent =
        (download.received_bytes * 100) / download.expected_bytes;
    return label + L" " + std::to_wstring(percent) + L"%";
}

std::wstring localized_service_message(
    UiLanguage language,
    std::wstring_view message) {
    constexpr std::wstring_view kSimplifiedPathSuffix =
        L"必须是完整绝对路径，不能依赖 CWD。";
    constexpr std::wstring_view kTraditionalPathSuffix =
        L"必須是完整絕對路徑，不能依賴 CWD。";
    constexpr std::wstring_view kEnglishPathSuffix =
        L" must be a complete absolute path and cannot depend on CWD.";
    constexpr std::array<InvalidPathAffix, kInvalidPathPrefixCount> affixes{{
        {L"目录路径", L"目錄路徑", L"The directory path"},
        {L"ZIP 路径", L"ZIP 路徑", L"The ZIP path"},
        {L"语言包路径", L"語言包路徑", L"The language pack path"},
    }};
    for (const auto& affix : affixes) {
        if (!message.ends_with(kSimplifiedPathSuffix)) {
            continue;
        }
        const std::wstring_view prefix =
            message.substr(0, message.size() - kSimplifiedPathSuffix.size());
        if (prefix != affix.simplified_prefix) {
            continue;
        }
        if (language == UiLanguage::english) {
            std::wstring result;
            result.reserve(affix.english_prefix.size() + kEnglishPathSuffix.size());
            result.append(affix.english_prefix);
            result.append(kEnglishPathSuffix);
            return result;
        }
        if (language == UiLanguage::traditional_chinese) {
            std::wstring result;
            result.reserve(affix.traditional_prefix.size() +
                kTraditionalPathSuffix.size());
            result.append(affix.traditional_prefix);
            result.append(kTraditionalPathSuffix);
            return result;
        }
    }
    constexpr std::wstring_view kImportDetailSeparator = L": ";
    for (const auto& entry : kResourceStatusTranslations) {
        if (!message.starts_with(entry.producer)) {
            continue;
        }
        const std::wstring_view tail = message.substr(entry.producer.size());
        if (!tail.starts_with(kImportDetailSeparator)) {
            continue;
        }
        const std::wstring_view localized_prefix =
            resource_status_translation(language, entry.producer);
        if (localized_prefix.empty()) {
            return std::wstring(message);
        }
        const std::wstring_view detail = tail.substr(kImportDetailSeparator.size());
        std::wstring result;
        result.reserve(localized_prefix.size() + kImportDetailSeparator.size() +
            detail.size());
        result.append(localized_prefix);
        result.append(kImportDetailSeparator);
        result.append(detail);
        return result;
    }
    return std::wstring(message);
}

namespace {

constexpr double kPanelX = 64.0;
constexpr double kPanelY = 43.0;
constexpr double kPanelWidth = 748.0;
constexpr double kPanelHeight = 658.0;
constexpr double kContentX = kPanelX + 176.0;
constexpr double kContentWidth = kPanelX + kPanelWidth - 24.0 - kContentX;
constexpr double kResourceRowHeight = 58.0;
constexpr std::size_t kResourceVisibleRows = 5;
// 字幕页几何：五行选项卡所在卡片，以及卡片下方的实时预览块。
// 行距收紧后整块预览必须落在页脚按钮上缘（kPanelHeight - 43）之上，
// 卡片与预览的位置全部由行距和边距推导，不再手写绝对坐标。
constexpr double kCaptionsCardTop = 168.0;
constexpr double kCaptionsRowTop = 182.0;
constexpr double kCaptionsRowHeight = 34.0;
constexpr double kCaptionsRowPitch = 51.0;
constexpr double kCaptionsCardBottomMargin = 16.0;
constexpr double kCaptionsPreviewGap = 10.0;
constexpr double kCaptionsPreviewHeight = 112.0;
constexpr double kCaptionsCardBottom =
    kCaptionsRowTop + 4.0 * kCaptionsRowPitch + kCaptionsRowHeight +
    kCaptionsCardBottomMargin;
constexpr double kCaptionsPreviewTop = kCaptionsCardBottom + kCaptionsPreviewGap;
// 字幕语言页沿用字幕页的卡片、行距与字号：只换内容，不改已确认的视觉节奏。
constexpr double kLanguagesCardTop = kCaptionsCardTop;
constexpr double kLanguagesCardBottom = kCaptionsCardBottom;
constexpr double kLanguagesRowTop = kCaptionsRowTop;
constexpr double kLanguagesRowPitch = kCaptionsRowPitch;
constexpr double kLanguagesRowHeight = kCaptionsRowHeight;
// 语言取值较长，选项卡比字幕页更宽，标签仍留在左侧同一列。
constexpr double kLanguagesRowLeftInset = 210.0;
// 导航顺序与页面枚举解耦：枚举值保持稳定，导航列按显示顺序排布。
constexpr std::array<SettingsPage, 8> kNavPages{{
    SettingsPage::appearance,
    SettingsPage::captions,
    SettingsPage::languages,
    SettingsPage::lyric_settings,
    SettingsPage::tactical,
    SettingsPage::resources,
    SettingsPage::diagnostics,
    SettingsPage::hotkeys,
}};

struct ResourceListWindow {
    std::size_t first_row = 0;
    std::size_t visible = 0;
    std::size_t active_index = 0;
};

ResourceListWindow resource_list_window(
    std::size_t active_index,
    std::size_t total) noexcept {
    if (total == 0) {
        return {};
    }
    const std::size_t clamped = std::min(active_index, total - 1);
    const std::size_t first_row =
        clamped / kResourceVisibleRows * kResourceVisibleRows;
    return ResourceListWindow{
        first_row,
        std::min(kResourceVisibleRows, total - first_row),
        clamped};
}

bool resource_actions_available(const ResourceSnapshot& resources) noexcept {
    return !resources.task.running &&
        (resources.availability == ResourceServiceAvailability::ready ||
            resources.availability == ResourceServiceAvailability::failed);
}

D2D1_COLOR_F to_color(std::uint32_t bgra, double alpha = 1.0) noexcept {
    const double a = static_cast<double>((bgra >> 24) & 0xFFu) / 255.0 * alpha;
    return D2D1::ColorF(
        static_cast<float>((bgra >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((bgra >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(bgra & 0xFFu) / 255.0f,
        static_cast<float>(a));
}

const wchar_t* nav_label(UiLanguage language, SettingsPage page) noexcept {
    if (page == SettingsPage::resources) {
        return resource_ui_text(language).resources_nav.data();
    }
    if (page == SettingsPage::hotkeys) {
        if (language == UiLanguage::english) return L"Hotkeys";
        return language == UiLanguage::traditional_chinese ? L"快速鍵" : L"快捷键";
    }
    static constexpr const wchar_t* simplified[8] = {
        L"外观与字体", L"字幕与行人", L"歌词设置", L"战术板", L"资源管理", L"运行诊断",
        L"字幕语言", L"快捷键"};
    static constexpr const wchar_t* traditional[8] = {
        L"外觀與字體", L"字幕與行人", L"歌詞設定", L"戰術板", L"資源管理", L"執行診斷",
        L"字幕語言", L"快速鍵"};
    static constexpr const wchar_t* english[8] = {
        L"Appearance", L"Captions & NPCs", L"Lyrics", L"Tactical board", L"Resources",
        L"Diagnostics", L"Subtitle languages", L"Hotkeys"};
    if (language == UiLanguage::english) {
        return english[static_cast<std::size_t>(page)];
    }
    if (language == UiLanguage::traditional_chinese) {
        return traditional[static_cast<std::size_t>(page)];
    }
    return simplified[static_cast<std::size_t>(page)];
}

const wchar_t* page_description(UiLanguage language, SettingsPage page) noexcept {
    if (page == SettingsPage::resources) {
        return resource_ui_text(language).resources_description.data();
    }
    if (page == SettingsPage::hotkeys) {
        if (language == UiLanguage::english) {
            return L"Record key combinations, unbind, or restore defaults. Conflicts keep the existing binding.";
        }
        return language == UiLanguage::traditional_chinese
            ? L"錄入組合鍵、解綁或恢復預設；衝突時保留原綁定。"
            : L"录入组合键、解绑或恢复默认；冲突时保留原绑定。";
    }
    static constexpr const wchar_t* simplified[8] = {
        L"调整界面与文字，效果即时同步至画面。",
        L"分别设置歌词、底部字幕和行人对话的呈现方式。",
        L"调整右侧歌词高亮与进度显示，即时同步至画面。",
        L"调整画面中的警频战术板与材质。",
        L"查看已安装语言包，选择目录或导入离线 ZIP。",
        L"实时环境、分路状态、资源与已测量性能。",
        L"设置全局字幕语言与四路通道语言，未覆盖的通道继承全局。",
        L"录入组合键、解绑或恢复默认；冲突时保留原绑定。"};
    static constexpr const wchar_t* traditional[8] = {
        L"調整介面與文字，效果即時同步至畫面。",
        L"分別設定歌詞、底部字幕和行人對話的呈現方式。",
        L"調整右側歌詞高亮與進度顯示，即時同步至畫面。",
        L"調整畫面中的警頻戰術板與材質。",
        L"檢視已安裝語言包，選擇目錄或匯入離線 ZIP。",
        L"即時環境、分路狀態、資源與已量測效能。",
        L"設定全域字幕語言與四路通道語言，未覆蓋的通道繼承全域。",
        L"錄入組合鍵、解綁或恢復預設；衝突時保留原綁定。"};
    static constexpr const wchar_t* english[8] = {
        L"Tune the interface and typography. Changes appear live.",
        L"Choose how lyrics and bottom captions appear.",
        L"Adjust lyric highlights and progress display live.",
        L"Adjust the police dispatch board and its material.",
        L"Inspect installed language packs, choose a directory, or import an offline ZIP.",
        L"Live environment, channel status, resources and measured performance.",
        L"Set the global subtitle language and each channel language. Channels without an override inherit the global one.",
        L"Record key combinations, unbind, or restore defaults. Conflicts keep the existing binding."};
    if (language == UiLanguage::english) {
        return english[static_cast<std::size_t>(page)];
    }
    if (language == UiLanguage::traditional_chinese) {
        return traditional[static_cast<std::size_t>(page)];
    }
    return simplified[static_cast<std::size_t>(page)];
}

const wchar_t* caption_label(UiLanguage language, CaptionMode mode) noexcept {
    if (language == UiLanguage::english) {
        if (mode == CaptionMode::bilingual) return L"Bilingual";
        if (mode == CaptionMode::original) return L"Original";
        return L"Translation";
    }
    if (language == UiLanguage::traditional_chinese) {
        if (mode == CaptionMode::bilingual) return L"雙語";
        if (mode == CaptionMode::original) return L"原文";
        return L"譯文";
    }
    if (mode == CaptionMode::bilingual) return L"双语";
    if (mode == CaptionMode::original) return L"原文";
    return L"译文";
}

const wchar_t* order_label(UiLanguage language, BilingualOrder order) noexcept {
    if (language == UiLanguage::english) {
        return order == BilingualOrder::translation_first
            ? L"Translation on top"
            : L"Original on top";
    }
    if (language == UiLanguage::traditional_chinese) {
        return order == BilingualOrder::translation_first ? L"譯文在上" : L"原文在上";
    }
    return order == BilingualOrder::translation_first ? L"译文在上" : L"原文在上";
}

const wchar_t* missing_policy_label(
    UiLanguage language,
    MissingTranslationPolicy policy) noexcept {
    if (language == UiLanguage::english) {
        return policy == MissingTranslationPolicy::fallback_original
            ? L"Fall back to original"
            : L"Hide";
    }
    if (language == UiLanguage::traditional_chinese) {
        return policy == MissingTranslationPolicy::fallback_original
            ? L"回退原文"
            : L"隱藏";
    }
    return policy == MissingTranslationPolicy::fallback_original
        ? L"回退原文"
        : L"隐藏";
}

const wchar_t* language_label(UiLanguage language) noexcept {
    if (language == UiLanguage::english) return L"English";
    if (language == UiLanguage::traditional_chinese) return L"繁體中文";
    return L"简体中文";
}

UiLanguage next_language(UiLanguage language) noexcept {
    if (language == UiLanguage::simplify_chinese) return UiLanguage::traditional_chinese;
    if (language == UiLanguage::traditional_chinese) return UiLanguage::english;
    return UiLanguage::simplify_chinese;
}

std::wstring to_wide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(needed), L'\0');
    (void)MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), needed);
    return result;
}

const wchar_t* hotkey_action_label(UiLanguage language, HotkeyAction action) noexcept {
    static constexpr const wchar_t* simplified[7] = {
        L"打开/关闭设置窗口", L"临时隐藏 HUD", L"歌词开关", L"战术板开关",
        L"行人字幕开关", L"切换配置档案", L"布局编辑"};
    static constexpr const wchar_t* traditional[7] = {
        L"開啟/關閉設定視窗", L"暫時隱藏 HUD", L"歌詞開關", L"戰術板開關",
        L"行人字幕開關", L"切換設定檔", L"版面編輯"};
    static constexpr const wchar_t* english[7] = {
        L"Toggle settings", L"Temporarily hide HUD", L"Toggle lyrics",
        L"Toggle tactical board", L"Toggle pedestrian captions",
        L"Switch profile", L"Edit layout"};
    const std::size_t index = static_cast<std::size_t>(action);
    if (index >= 7) {
        return L"";
    }
    if (language == UiLanguage::english) return english[index];
    return language == UiLanguage::traditional_chinese
        ? traditional[index]
        : simplified[index];
}

std::wstring hotkey_binding_text(
    const HotkeyBinding& binding,
    UiLanguage language) {
    if (binding == HotkeyBinding{}) {
        if (language == UiLanguage::english) return L"Unbound";
        return language == UiLanguage::traditional_chinese
            ? L"未綁定"
            : L"未绑定";
    }
    std::wstring result;
    if ((binding.modifiers & MOD_CONTROL) != 0) result += L"Ctrl+";
    if ((binding.modifiers & MOD_ALT) != 0) result += L"Alt+";
    if ((binding.modifiers & MOD_SHIFT) != 0) result += L"Shift+";
    if ((binding.modifiers & MOD_WIN) != 0) result += L"Win+";
    const UINT key = binding.virtual_key;
    if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z')) {
        result.push_back(static_cast<wchar_t>(key));
    } else if (key >= VK_F1 && key <= VK_F24) {
        result += L"F" + std::to_wstring(key - VK_F1 + 1);
    } else if (key == VK_SPACE) {
        result += L"Space";
    } else if (key == VK_OEM_MINUS) {
        result.push_back(L'-');
    } else if (key == VK_OEM_PLUS) {
        result.push_back(L'+');
    } else if (key == VK_OEM_COMMA) {
        result.push_back(L',');
    } else if (key == VK_OEM_PERIOD) {
        result.push_back(L'.');
    } else if (key == VK_OEM_1) {
        result.push_back(L';');
    } else if (key == VK_OEM_2) {
        result.push_back(L'/');
    } else if (key == VK_OEM_3) {
        result.push_back(L'`');
    } else if (key == VK_OEM_4) {
        result.push_back(L'[');
    } else if (key == VK_OEM_5) {
        result.push_back(L'\\');
    } else if (key == VK_OEM_6) {
        result.push_back(L']');
    } else if (key == VK_OEM_7) {
        result.push_back(L'\'');
    } else {
        wchar_t name[32]{};
        const int length = GetKeyNameTextW(
            static_cast<LONG>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16),
            name, 32);
        if (length > 0) {
            result.append(name, static_cast<std::size_t>(length));
        } else {
            result += L"VK_" + std::to_wstring(key);
        }
    }
    return result;
}

std::wstring hotkey_unavailable_text(
    UiLanguage language,
    HotkeyAction action) {
    const std::wstring label = hotkey_action_label(language, action);
    if (language == UiLanguage::english) {
        return L"Not available yet: " + label;
    }
    if (language == UiLanguage::traditional_chinese) {
        return L"尚未接入「" + label + L"」";
    }
    return L"尚未接入“" + label + L"”";
}

std::wstring hotkey_feedback_text(
    UiLanguage language,
    HotkeyAction action,
    bool conflict,
    bool captured) {
    const std::wstring label = hotkey_action_label(language, action);
    if (language == UiLanguage::english) {
        if (conflict) {
            return L"Conflict: existing binding kept for " + label;
        }
        return captured ? L"Bound " + label : L"Unbound " + label;
    }
    if (language == UiLanguage::traditional_chinese) {
        if (conflict) {
            return L"按鍵衝突：已保留「" + label + L"」原綁定";
        }
        return captured ? L"已綁定「" + label + L"」" : L"已解綁「" + label + L"」";
    }
    if (conflict) {
        return L"快捷键冲突：已保留“" + label + L"”原绑定";
    }
    return captured ? L"已绑定“" + label + L"”" : L"已解绑“" + label + L"”";
}

std::vector<std::string> installed_subtitle_locales(
    const ResourceSnapshot& resources) {
    std::vector<std::string> locales;
    for (const auto& pack : resources.packs) {
        // 只取当前可作为字幕语言选项的语言包：失联占位不可选。
        if (pack.locale.empty() || !pack.selectable) {
            continue;
        }
        if (std::find(locales.begin(), locales.end(), pack.locale) ==
            locales.end()) {
            locales.push_back(pack.locale);
        }
    }
    std::sort(locales.begin(), locales.end());
    return locales;
}

bool locale_installed(
    const std::vector<std::string>& installed,
    const std::string& locale) {
    return !locale.empty() &&
        std::find(installed.begin(), installed.end(), locale) != installed.end();
}

// 已安装语言里的英语变体（en、en-US、en_GB 等）；没有英语包时返回空。
std::string english_locale(const std::vector<std::string>& installed) {
    for (const auto& locale : installed) {
        if (locale.rfind("en", 0) == 0 &&
            (locale.size() == 2 || locale[2] == '-' || locale[2] == '_')) {
            return locale;
        }
    }
    return {};
}

// 全局字幕语言的实际取值：手动时取保存的 locale；自动时系统首选已装就用
// 系统首选，否则回退已装英语，都没有则为空（表示没有可用字幕语言）。
std::string effective_global_locale(
    const SettingsState& state,
    const std::string& system_preferred,
    const std::vector<std::string>& installed) {
    if (state.subtitle_language_manual) {
        return state.subtitle_language;
    }
    if (locale_installed(installed, system_preferred)) {
        return system_preferred;
    }
    return english_locale(installed);
}

struct LanguagePageText {
    std::wstring global_label;
    std::wstring channel_labels[4];
    std::wstring auto_label;
    std::wstring inherit_label;
    std::wstring none_label;
    std::wstring installed_prefix;
    std::wstring no_pack_label;
    std::wstring cycle_hint;
};

LanguagePageText language_page_text(UiLanguage language) {
    if (language == UiLanguage::english) {
        return LanguagePageText{
            .global_label = L"Global subtitle language",
            .channel_labels = {
                L"Radio captions language",
                L"Lyrics language",
                L"Pedestrian dialogue language",
                L"Police captions language"},
            .auto_label = L"Auto",
            .inherit_label = L"Inherit global",
            .none_label = L"None",
            .installed_prefix = L"Installed subtitle languages:",
            .no_pack_label =
                L"No subtitle language pack is installed. Install one on the Resources page.",
            .cycle_hint =
                L"Click a chip on the right to cycle through auto and installed languages."};
    }
    if (language == UiLanguage::traditional_chinese) {
        return LanguagePageText{
            .global_label = L"全域字幕語言",
            .channel_labels = {
                L"汽車電台語言",
                L"歌詞語言",
                L"行人對白語言",
                L"警頻語言"},
            .auto_label = L"自動",
            .inherit_label = L"繼承全域",
            .none_label = L"無",
            .installed_prefix = L"已安裝字幕語言：",
            .no_pack_label = L"尚未安裝字幕語言包，請先在資源管理頁安裝。",
            .cycle_hint = L"點擊右側選項卡可循環切換：自動與已安裝語言。"};
    }
    return LanguagePageText{
        .global_label = L"全局字幕语言",
        .channel_labels = {
            L"汽车电台语言",
            L"歌词语言",
            L"行人对白语言",
            L"警频语言"},
        .auto_label = L"自动",
        .inherit_label = L"继承全局",
        .none_label = L"无",
        .installed_prefix = L"已安装字幕语言：",
        .no_pack_label = L"尚未安装字幕语言包，请先在资源管理页安装。",
        .cycle_hint = L"点击右侧选项卡可循环切换：自动与已安装语言。"};
}

std::wstring global_language_value(
    const LanguagePageText& text,
    const SettingsState& state,
    const std::string& system_preferred,
    const std::vector<std::string>& installed) {
    if (state.subtitle_language_manual) {
        return state.subtitle_language.empty()
            ? text.none_label
            : to_wide(state.subtitle_language);
    }
    const std::string effective =
        effective_global_locale(state, system_preferred, installed);
    return effective.empty()
        ? text.auto_label
        : text.auto_label + L" (" + to_wide(effective) + L")";
}

std::wstring channel_language_value(
    const LanguagePageText& text,
    const SettingsState& state,
    std::size_t channel_index,
    const std::string& system_preferred,
    const std::vector<std::string>& installed) {
    const std::string& override_locale = state.channel_languages[channel_index];
    if (!override_locale.empty()) {
        return to_wide(override_locale);
    }
    const std::string global =
        effective_global_locale(state, system_preferred, installed);
    return global.empty()
        ? text.inherit_label
        : text.inherit_label + L" (" + to_wide(global) + L")";
}

// 全局语言选项的循环顺序：自动 -> 已安装语言依次 -> 自动。
// 返回空字符串表示回到自动。
std::string next_global_locale(
    const SettingsState& state,
    const std::vector<std::string>& installed) {
    if (installed.empty()) {
        return {};
    }
    if (!state.subtitle_language_manual) {
        return installed.front();
    }
    const auto found =
        std::find(installed.begin(), installed.end(), state.subtitle_language);
    if (found == installed.end()) {
        return installed.front();
    }
    const std::size_t index = static_cast<std::size_t>(found - installed.begin());
    return index + 1 < installed.size() ? installed[index + 1] : std::string{};
}

// 通道语言选项的循环顺序：继承全局 -> 已安装语言依次 -> 继承全局。
// 返回空字符串表示回到继承全局。
std::string next_channel_locale(
    const SettingsState& state,
    std::size_t channel_index,
    const std::vector<std::string>& installed) {
    if (installed.empty()) {
        return {};
    }
    const std::string& current = state.channel_languages[channel_index];
    if (current.empty()) {
        return installed.front();
    }
    const auto found = std::find(installed.begin(), installed.end(), current);
    if (found == installed.end()) {
        return installed.front();
    }
    const std::size_t index = static_cast<std::size_t>(found - installed.begin());
    return index + 1 < installed.size() ? installed[index + 1] : std::string{};
}

std::wstring fit_text(
    TextLayoutCache& cache,
    const std::wstring& text,
    double size,
    double max_width) {
    if (text.empty() || max_width <= 0.0) {
        return text;
    }
    const auto full = cache.layout_line(
        text.c_str(), {.font_size = size, .spacing_percent = 0});
    if (full != nullptr && full->width <= max_width) {
        return text;
    }
    std::size_t low = 0;
    std::size_t high = text.size();
    while (low < high) {
        const std::size_t mid = low + (high - low + 1) / 2;
        const std::wstring candidate = text.substr(0, mid) + L"…";
        const auto line = cache.layout_line(
            candidate.c_str(), {.font_size = size, .spacing_percent = 0});
        if (line != nullptr && line->width <= max_width) {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    while (low > 0 && text[low - 1] >= 0xD800 && text[low - 1] <= 0xDBFF) {
        --low;
    }
    return text.substr(0, low) + L"…";
}

std::wstring decimal2(std::uint64_t scaled) {
    const std::wstring fraction = std::to_wstring(scaled % 100u);
    return std::to_wstring(scaled / 100u) + L"." +
        (fraction.size() == 1 ? L"0" : L"") + fraction;
}

std::wstring format_size(std::uint64_t bytes) {
    constexpr std::uint64_t kKib = 1024u;
    constexpr std::uint64_t kMib = kKib * 1024u;
    constexpr std::uint64_t kGib = kMib * 1024u;
    if (bytes < kKib) {
        return std::to_wstring(bytes) + L" B";
    }
    if (bytes < kMib) {
        return decimal2(bytes * 100u / kKib) + L" KB";
    }
    if (bytes < kGib) {
        return decimal2(bytes * 100u / kMib) + L" MB";
    }
    return decimal2(bytes * 100u / kGib) + L" GB";
}

// 资源列表的行模型：已安装包在前，可下载完整包在后；发行索引尚未获取时
// 追加一行获取入口。
enum class ResourceRowKind {
    installed = 0,
    release_pack = 1,
    fetch_index = 2,
};

struct ResourceRowRef {
    ResourceRowKind kind = ResourceRowKind::installed;
    std::size_t index = 0;
};

std::vector<ResourceRowRef> resource_rows(const ResourceSnapshot& snapshot) {
    std::vector<ResourceRowRef> rows;
    if (resource_release_chooser_visible(snapshot)) {
        // 在线发行选择区：只列可下载完整包。失效占位行按 #14 保持抑制，
        // 既不参与选择，也不与引导内容叠绘。
        rows.reserve(snapshot.release_packs.size());
        for (std::size_t index = 0;
             index < snapshot.release_packs.size();
             ++index) {
            rows.push_back({ResourceRowKind::release_pack, index});
        }
        return rows;
    }
    rows.reserve(snapshot.packs.size() + snapshot.release_packs.size() + 1);
    for (std::size_t index = 0; index < snapshot.packs.size(); ++index) {
        rows.push_back({ResourceRowKind::installed, index});
    }
    for (std::size_t index = 0; index < snapshot.release_packs.size(); ++index) {
        rows.push_back({ResourceRowKind::release_pack, index});
    }
    if (snapshot.online_release_available && snapshot.release_packs.empty()) {
        rows.push_back({ResourceRowKind::fetch_index, 0});
    }
    return rows;
}

// 资源页当前选中的已安装行：受管语言包进入更新语义（检查、更新、重装、
// 移除），外部语言包保持解除关联语义。绘制与点击共用同一判定，标签与
// 动作不会各自漂移。
struct ResourceSelection {
    bool valid = false;
    bool managed = false;
    std::size_t pack_index = 0;
};

ResourceSelection resource_selection(
    const ResourceSnapshot& snapshot,
    std::size_t active_index) noexcept {
    ResourceSelection selection;
    const std::vector<ResourceRowRef> rows = resource_rows(snapshot);
    const ResourceListWindow window =
        resource_list_window(active_index, rows.size());
    if (window.active_index >= rows.size()) {
        return selection;
    }
    const ResourceRowRef& row = rows[window.active_index];
    if (row.kind != ResourceRowKind::installed ||
        row.index >= snapshot.packs.size()) {
        return selection;
    }
    selection.valid = true;
    selection.pack_index = row.index;
    selection.managed = !snapshot.packs[row.index].external_readonly;
    return selection;
}

// 更新语义成立的条件：选中受管语言包，且存在在线发行源。
bool resource_update_mode(const ResourceSelection& selection,
                           const ResourceSnapshot& snapshot) noexcept {
    return selection.valid && selection.managed &&
           snapshot.online_release_available;
}

// 选中行对应的在线动作：获取发行索引，或下载该 locale 的完整包。
enum class ResourceOnlineAction {
    none = 0,
    fetch_catalog = 1,
    download_pack = 2,
};

ResourceOnlineAction online_action_for(
    const std::vector<ResourceRowRef>& rows,
    std::size_t active_index) noexcept {
    if (active_index >= rows.size()) {
        return ResourceOnlineAction::none;
    }
    switch (rows[active_index].kind) {
        case ResourceRowKind::release_pack:
            return ResourceOnlineAction::download_pack;
        case ResourceRowKind::fetch_index:
            return ResourceOnlineAction::fetch_catalog;
        default:
            return ResourceOnlineAction::none;
    }
}

std::string online_action_locale(
    const ResourceSnapshot& snapshot,
    const std::vector<ResourceRowRef>& rows,
    std::size_t active_index) {
    if (active_index >= rows.size() ||
        rows[active_index].kind != ResourceRowKind::release_pack) {
        return {};
    }
    return snapshot.release_packs[rows[active_index].index].locale;
}

// 引导态的在线入口：发行目录尚未取回时先取目录，让玩家能看见并改选
// 完整语言包；已取回时下载当前选中的可下载完整包。同一个 locale 的
// 下载失败后，这里就是重试入口。
struct GuidanceOnlineAction {
    ResourceOnlineAction action = ResourceOnlineAction::none;
    std::string locale;
    bool retry = false;
};

GuidanceOnlineAction guidance_online_action(
    const ResourceSnapshot& snapshot,
    const ResourceOnlineAction row_action,
    const std::string& row_locale) {
    GuidanceOnlineAction result;
    if (snapshot.release_packs.empty()) {
        result.action = ResourceOnlineAction::fetch_catalog;
        return result;
    }
    if (row_action != ResourceOnlineAction::download_pack) {
        return result;
    }
    result.action = ResourceOnlineAction::download_pack;
    result.locale = row_locale;
    result.retry = snapshot.download.retry_available &&
        !snapshot.download.locale.empty() &&
        snapshot.download.locale == row_locale;
    return result;
}

const wchar_t* resource_action_label(
    UiLanguage language,
    std::size_t index,
    bool guidance,
    const ResourceDownloadSnapshot& download,
    ResourceOnlineAction online,
    const std::string& locale,
    const GuidanceOnlineAction& guidance_online) noexcept {
    const ResourceUiText text = resource_ui_text(language);
    if (guidance && index == 0) {
        if (guidance_online.action == ResourceOnlineAction::fetch_catalog) {
            return text.download_fetch_action.data();
        }
        if (guidance_online.action == ResourceOnlineAction::download_pack) {
            // 上一次下载失败：同一个入口变成重试，不再另开一个按钮。
            return guidance_online.retry
                ? text.download_retry.data()
                : text.download_pack_action.data();
        }
        return text.guidance_actions[index].data();
    }
    if (!guidance && index == 2) {
        if (online == ResourceOnlineAction::fetch_catalog) {
            return text.download_fetch_action.data();
        }
        if (online == ResourceOnlineAction::download_pack) {
            if (download.retry_available && !locale.empty() &&
                locale == download.locale) {
                // 同一个 locale 的下载失败后，这里就是重试入口。
                return text.download_retry.data();
            }
            return text.download_pack_action.data();
        }
    }
    return (guidance ? text.guidance_actions[index] : text.actions[index]).data();
}

std::wstring pick_windows_path(HWND window, bool folder, UiLanguage language) {
    const ResourceUiText text = resource_ui_text(language);
    const HRESULT com_result = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool owns_com = com_result == S_OK || com_result == S_FALSE;
    if (!owns_com) {
        return {};
    }
    std::wstring selected;
    {
        ComPtr<IFileDialog> dialog;
        if (SUCCEEDED(CoCreateInstance(
                CLSID_FileOpenDialog,
                nullptr,
                CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(dialog.GetAddressOf())))) {
            DWORD options = 0;
            if (SUCCEEDED(dialog->GetOptions(&options))) {
                options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
                if (folder) {
                    options |= FOS_PICKFOLDERS;
                } else {
                    options |= FOS_FILEMUSTEXIST;
                    COMDLG_FILTERSPEC filters[1] = {
                        {text.zip_filter_label.data(), L"*.zip"}};
                    (void)dialog->SetFileTypes(1, filters);
                    (void)dialog->SetDefaultExtension(L"zip");
                }
                (void)dialog->SetTitle(folder
                    ? text.folder_dialog_title.data()
                    : text.archive_dialog_title.data());
                if (SUCCEEDED(dialog->SetOptions(options)) &&
                    SUCCEEDED(dialog->Show(window))) {
                    ComPtr<IShellItem> item;
                    if (SUCCEEDED(dialog->GetResult(item.GetAddressOf()))) {
                        PWSTR path = nullptr;
                        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
                            path != nullptr) {
                            selected = path;
                            CoTaskMemFree(path);
                        }
                    }
                }
            }
        }
    }
    if (owns_com) {
        CoUninitialize();
    }
    return selected;
}

CaptionMode next_caption(CaptionMode mode) noexcept {
    if (mode == CaptionMode::bilingual) return CaptionMode::original;
    if (mode == CaptionMode::original) return CaptionMode::translation;
    return CaptionMode::bilingual;
}


bool hit(const RECT& rect, LONG x, LONG y) noexcept {
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

bool ensure_device(UiResources& ui, HWND window) noexcept {
    if (ui.target != nullptr) {
        return true;
    }
    RECT client{};
    if (!GetClientRect(window, &client)) {
        return false;
    }
    if (ui.factory == nullptr &&
        FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory),
            reinterpret_cast<void**>(ui.factory.GetAddressOf())))) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties();
    properties.dpiX = 96.0f;
    properties.dpiY = 96.0f;
    D2D1_HWND_RENDER_TARGET_PROPERTIES window_properties =
        D2D1::HwndRenderTargetProperties(
            window,
            D2D1::SizeU(
                static_cast<UINT32>(std::max<LONG>(1, client.right - client.left)),
                static_cast<UINT32>(std::max<LONG>(1, client.bottom - client.top))));
    if (FAILED(ui.factory->CreateHwndRenderTarget(
            properties, window_properties, ui.target.GetAddressOf()))) {
        return false;
    }
    ui.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    ui.target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return SUCCEEDED(ui.target->CreateSolidColorBrush(to_color(0xFFFFFFFFu), ui.brush.GetAddressOf()));
}

constexpr UINT kHotkeyProbeId = 0x4C53;

HotkeyBinding normalize_hotkey_binding(HotkeyBinding binding) noexcept {
    if (binding != HotkeyBinding{}) {
        binding.modifiers |= MOD_NOREPEAT;
    }
    return binding;
}

bool same_hotkey_combination(
    const HotkeyBinding& left,
    const HotkeyBinding& right) noexcept {
    return left != HotkeyBinding{} &&
        right != HotkeyBinding{} &&
        left.virtual_key == right.virtual_key &&
        (left.modifiers & ~MOD_NOREPEAT) ==
            (right.modifiers & ~MOD_NOREPEAT);
}

void publish_hotkey_failure(
    SettingsControl& control,
    const HWND window,
    HotkeyAction action) noexcept {
    {
        std::lock_guard lock(control.mutex);
        control.diagnostics.hotkey_feedback = hotkey_feedback_text(
            control.state_snapshot.ui_language, action, true, false);
        control.diagnostics.hotkey_feedback_error = true;
        publish_locked(control);
    }
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

bool apply_hotkey_bindings(
    SettingsControl& control,
    const std::array<HotkeyBinding, 7>& requested,
    HotkeyAction feedback_action) noexcept {
    std::array<HotkeyBinding, 7> target{};
    for (std::size_t index = 0; index < target.size(); ++index) {
        target[index] = normalize_hotkey_binding(requested[index]);
    }
    SettingsState validation = default_settings();
    validation.hotkeys = target;
    bool duplicate = false;
    for (std::size_t left = 0; left < target.size(); ++left) {
        for (std::size_t right = left + 1; right < target.size(); ++right) {
            if (same_hotkey_combination(target[left], target[right])) {
                duplicate = true;
            }
        }
    }
    const HWND window = control.window.load(std::memory_order_acquire);
    if (!valid(validation) || duplicate) {
        publish_hotkey_failure(control, window, feedback_action);
        return false;
    }

    std::array<HotkeyBinding, 7> previous{};
    bool previously_registered = false;
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        previous = control.state_snapshot.hotkeys;
        previously_registered = control.diagnostics.hotkey_registered;
    }
    bool changed = false;
    for (std::size_t index = 0; index < target.size(); ++index) {
        changed = changed || target[index] != previous[index];
    }
    const bool manage_registration =
        control.options.register_hotkey && window != nullptr;
    const std::size_t toggle_index = static_cast<std::size_t>(
        HotkeyAction::toggle_settings);
    bool re_registered_toggle = false;
    if (manage_registration && !changed &&
        previous[toggle_index] != HotkeyBinding{} &&
        !previously_registered) {
        (void)unregister_hotkey_boundary(
            window, static_cast<int>(hotkey_id_for(HotkeyAction::toggle_settings)));
        if (register_hotkey_boundary(
                window,
                static_cast<int>(hotkey_id_for(HotkeyAction::toggle_settings)),
                target[toggle_index].modifiers,
                target[toggle_index].virtual_key) == FALSE) {
            publish_hotkey_failure(
                control, window, HotkeyAction::toggle_settings);
            return false;
        }
        re_registered_toggle = true;
    }
    if (manage_registration) {
        for (const auto action : kHotkeyActions) {
            const std::size_t index = static_cast<std::size_t>(action);
            if (target[index] == previous[index] ||
                target[index] == HotkeyBinding{}) {
                continue;
            }
            bool released_by_this_transaction = false;
            for (const auto released_action : kHotkeyActions) {
                const std::size_t released_index =
                    static_cast<std::size_t>(released_action);
                if (target[released_index] != previous[released_index] &&
                    same_hotkey_combination(
                        target[index], previous[released_index])) {
                    released_by_this_transaction = true;
                    break;
                }
            }
            if (released_by_this_transaction) {
                continue;
            }
            if (register_hotkey_boundary(
                    window,
                    static_cast<int>(kHotkeyProbeId),
                    target[index].modifiers,
                    target[index].virtual_key) == FALSE) {
                publish_hotkey_failure(control, window, feedback_action);
                return false;
            }
            (void)unregister_hotkey_boundary(
                window, static_cast<int>(kHotkeyProbeId));
        }

        for (const auto action : kHotkeyActions) {
            const std::size_t index = static_cast<std::size_t>(action);
            if (target[index] != previous[index]) {
                (void)unregister_hotkey_boundary(
                    window, static_cast<int>(hotkey_id_for(action)));
            }
        }
        bool registered = true;
        for (const auto action : kHotkeyActions) {
            const std::size_t index = static_cast<std::size_t>(action);
            if (target[index] == previous[index] ||
                target[index] == HotkeyBinding{}) {
                continue;
            }
            if (register_hotkey_boundary(
                    window,
                    static_cast<int>(hotkey_id_for(action)),
                    target[index].modifiers,
                    target[index].virtual_key) == FALSE) {
                registered = false;
                break;
            }
        }
        if (!registered) {
            for (const auto action : kHotkeyActions) {
                const std::size_t index = static_cast<std::size_t>(action);
                if (target[index] != previous[index]) {
                    (void)unregister_hotkey_boundary(
                        window, static_cast<int>(hotkey_id_for(action)));
                }
            }
            bool restored = true;
            for (const auto action : kHotkeyActions) {
                const std::size_t index = static_cast<std::size_t>(action);
                if (target[index] == previous[index] ||
                    previous[index] == HotkeyBinding{}) {
                    continue;
                }
                if (register_hotkey_boundary(
                        window,
                        static_cast<int>(hotkey_id_for(action)),
                        previous[index].modifiers,
                        previous[index].virtual_key) == FALSE) {
                    restored = false;
                }
            }
            {
                std::lock_guard lock(control.mutex);
                control.diagnostics.hotkey_registered =
                    previous[static_cast<std::size_t>(
                        HotkeyAction::toggle_settings)] != HotkeyBinding{} &&
                    restored;
                if (!restored) {
                    control.diagnostics.last_error =
                        "hotkey registration rollback failed";
                }
                control.diagnostics.hotkey_feedback = hotkey_feedback_text(
                    control.state_snapshot.ui_language,
                    feedback_action,
                    true,
                    false);
                control.diagnostics.hotkey_feedback_error = true;
                publish_locked(control);
            }
            InvalidateRect(window, nullptr, FALSE);
            return false;
        }
    }

    {
        std::lock_guard lock(control.mutex);
        SettingsState& state = control.state_snapshot;
        state.hotkeys = target;
        if (changed) {
            control.diagnostics.state_revision += 1;
        }
        if (!manage_registration) {
            control.diagnostics.hotkey_registered = false;
        } else if (target[toggle_index] != previous[toggle_index] ||
                   re_registered_toggle) {
            control.diagnostics.hotkey_registered =
                target[toggle_index] != HotkeyBinding{};
        }
        control.diagnostics.hotkey_feedback = hotkey_feedback_text(
            state.ui_language,
            feedback_action,
            false,
            target[static_cast<std::size_t>(feedback_action)] !=
                HotkeyBinding{});
        control.diagnostics.hotkey_feedback_error = false;
        publish_locked(control);
        if (window != nullptr) {
            (void)save_settings_file(control.options.config_path, state);
        }
    }
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
    return true;
}

bool apply_hotkey_binding(
    SettingsControl& control,
    HotkeyAction action,
    const HotkeyBinding& binding) noexcept {
    if (!is_hotkey_action(action)) {
        return false;
    }
    std::array<HotkeyBinding, 7> requested{};
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return false;
        }
        requested = control.state_snapshot.hotkeys;
    }
    requested[static_cast<std::size_t>(action)] = binding;
    return apply_hotkey_bindings(control, requested, action);
}

bool apply_hotkey_reset(SettingsControl& control) noexcept {
    const SettingsState defaults = default_settings();
    return apply_hotkey_bindings(
        control, defaults.hotkeys, HotkeyAction::toggle_settings);
}

void set_hotkey_capture_state(
    SettingsControl& control,
    HotkeyAction action,
    bool active) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return;
        }
        control.hotkey_capture_active = active;
        if (active) {
            control.hotkey_capture_action = action;
            control.diagnostics.hotkey_feedback.clear();
            control.diagnostics.hotkey_feedback_error = false;
        }
        publish_locked(control);
    }
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

void publish_hotkey_unavailable(
    SettingsControl& control,
    HotkeyAction action) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    {
        std::lock_guard lock(control.mutex);
        if (control.shutting_down) {
            return;
        }
        control.diagnostics.hotkey_feedback = hotkey_unavailable_text(
            control.state_snapshot.ui_language, action);
        control.diagnostics.hotkey_feedback_error = true;
        publish_locked(control);
    }
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

void fill_round(
    ID2D1HwndRenderTarget* target,
    ID2D1SolidColorBrush* brush,
    const RECT& rect,
    std::uint32_t bgra,
    double alpha,
    float radius) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    const D2D1_RECT_F d2d = D2D1::RectF(
        static_cast<float>(rect.left), static_cast<float>(rect.top),
        static_cast<float>(rect.right), static_cast<float>(rect.bottom));
    brush->SetColor(to_color(bgra, alpha));
    target->FillRoundedRectangle(D2D1::RoundedRect(d2d, radius, radius), brush);
}

void stroke_round(
    ID2D1HwndRenderTarget* target,
    ID2D1SolidColorBrush* brush,
    const RECT& rect,
    std::uint32_t bgra,
    float radius) {
    const D2D1_RECT_F d2d = D2D1::RectF(
        static_cast<float>(rect.left), static_cast<float>(rect.top),
        static_cast<float>(rect.right), static_cast<float>(rect.bottom));
    brush->SetColor(to_color(bgra));
    target->DrawRoundedRectangle(D2D1::RoundedRect(d2d, radius, radius), brush, 1.0f);
}

std::shared_ptr<const LineLayout> fixed_line(
    TextLayoutCache& cache,
    const wchar_t* text,
    double size) {
    return cache.layout_line(text, {.font_size = size, .spacing_percent = 0});
}

// HUD 的 NativeTextRenderer 只接受 ID2D1DeviceContext（HUD 覆盖层持有一个）。
// 设置窗自带的是 ID2D1HwndRenderTarget，因此这里直接在该渲染目标上按
// #5 相同的字形游标语义绘制：灰色抗锯齿、每个字形 run 用自身字号与
// 字距，不做额外缩放，保证预览与真实 HUD 使用同一份字形数据。
void draw_glyph_runs_on_target(
    ID2D1RenderTarget* target,
    const LineLayout& layout,
    double origin_x,
    double origin_y,
    std::uint32_t bgra,
    double alpha,
    ID2D1SolidColorBrush* brush) {
    if (target == nullptr || brush == nullptr || layout.native_font_face == nullptr ||
        alpha <= 0.0) {
        return;
    }
    auto* font_face = static_cast<IDWriteFontFace*>(layout.native_font_face);
    brush->SetColor(to_color(bgra, alpha));
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    for (const PositionedGlyphRun& run : layout.runs) {
        if (run.glyph_indices.empty() ||
            run.glyph_indices.size() != run.glyph_advances.size()) {
            continue;
        }
        std::vector<FLOAT> advances;
        advances.reserve(run.glyph_advances.size());
        for (const double advance : run.glyph_advances) {
            advances.push_back(static_cast<FLOAT>(advance));
        }
        std::vector<DWRITE_GLYPH_OFFSET> offsets(run.glyph_indices.size());
        for (std::size_t index = 0; index < offsets.size(); ++index) {
            offsets[index].advanceOffset = index < run.glyph_offsets_x.size()
                ? static_cast<FLOAT>(run.glyph_offsets_x[index])
                : 0.0f;
            offsets[index].ascenderOffset = index < run.glyph_offsets_y.size()
                ? static_cast<FLOAT>(run.glyph_offsets_y[index])
                : 0.0f;
        }
        DWRITE_GLYPH_RUN glyph_run{};
        glyph_run.fontFace = font_face;
        glyph_run.fontEmSize = static_cast<FLOAT>(run.font_size);
        glyph_run.glyphCount = static_cast<UINT32>(run.glyph_indices.size());
        glyph_run.glyphIndices = run.glyph_indices.data();
        glyph_run.glyphAdvances = advances.data();
        glyph_run.glyphOffsets = offsets.data();
        glyph_run.isSideways = FALSE;
        glyph_run.bidiLevel = 0;
        target->DrawGlyphRun(
            D2D1_POINT_2F{
                static_cast<FLOAT>(origin_x + run.x),
                static_cast<FLOAT>(origin_y + run.y)},
            &glyph_run,
            brush,
            DWRITE_MEASURING_MODE_NATURAL);
    }
}

SettingsDiagnostics::InkBBox measure_ui_ink(
    const MapleFont& font,
    const wchar_t* text,
    double size,
    double x,
    double baseline_y) {
    const std::uint32_t first_glyph =
        font.glyph_index(static_cast<std::uint32_t>(text[0]));
    double left = HUGE_VAL;
    double top = HUGE_VAL;
    double right = -HUGE_VAL;
    double bottom = -HUGE_VAL;
    double advance_x = x;
    for (const wchar_t* cursor = text; *cursor != L'\0'; ++cursor) {
        const std::uint16_t glyph = static_cast<std::uint16_t>(
            font.glyph_index(static_cast<std::uint32_t>(*cursor)));
        const GlyphInkBounds ink = font.measure_glyph(glyph);
        if (ink.has_ink) {
            left = std::min(left, advance_x + ink.left * size);
            top = std::min(top, baseline_y + ink.top * size);
            right = std::max(right, advance_x + ink.right * size);
            bottom = std::max(bottom, baseline_y + ink.bottom * size);
        }
        advance_x += ink.advance * size;
    }
    if (first_glyph == 0 || right <= left || bottom <= top) {
        return {};
    }
    return SettingsDiagnostics::InkBBox{left, top, right, bottom};
}

void draw_ui_text(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double x,
    double baseline_y,
    std::uint32_t bgra,
    double alpha = 1.0) {
    if (ui.owner != nullptr) {
        ui.owner->visible_ui_text.append(text).push_back(L'\n');
    }
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(ui.target.Get(), *line, x, baseline_y, bgra, alpha, ui.brush.Get());
    }
}

void draw_ui_centered(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double center,
    double baseline_y,
    std::uint32_t bgra) {
    if (ui.owner != nullptr) {
        ui.owner->visible_ui_text.append(text).push_back(L'\n');
    }
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(
            ui.target.Get(), *line, center - line->width / 2.0, baseline_y, bgra, 1.0, ui.brush.Get());
    }
}

void draw_ui_right(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double right,
    double baseline_y,
    std::uint32_t bgra) {
    if (ui.owner != nullptr) {
        ui.owner->visible_ui_text.append(text).push_back(L'\n');
    }
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(
            ui.target.Get(), *line, right - line->width, baseline_y, bgra, 1.0, ui.brush.Get());
    }
}

void draw_preview_lines(
    UiResources& ui,
    ID2D1HwndRenderTarget* target,
    SettingsControl* control,
    const SettingsDiagnostics& diagnostics,
    const std::shared_ptr<const LineLayout>& chinese,
    const std::shared_ptr<const LineLayout>& english) {
    // CSS 基准：.lr-preview 内边距 16px，meta 行高约 14px + 下边距 10px；
    // 双语两行使用各自实际字号（21px/10px）的行高与 4px 间距。
    // DrawGlyphRun 的 origin_y 是基线；Maple 字体 ascent≈1.02em，因此行框顶部
    // baseline = top + ascent。首行按实际首行字号放置，保持原卡片布局与字号。
    const double content_x = diagnostics.preview_rect.left + 16.0;
    const double meta_baseline = diagnostics.preview_rect.top + 16.0 + 13.95 + 10.0;
    const bool chinese_first =
        diagnostics.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。";
    const double first_size = chinese_first
        ? diagnostics.preview_chinese_font_size
        : diagnostics.preview_english_font_size;
    const double second_size = chinese_first
        ? diagnostics.preview_english_font_size
        : diagnostics.preview_chinese_font_size;
    double baseline = meta_baseline + first_size * 1.02;
    const double first_baseline = baseline;
    auto draw_chinese = [&]() {
        if (chinese != nullptr) {
            draw_glyph_runs_on_target(
                target, *chinese, content_x, baseline, 0xFFF2F3ECu, 1.0, ui.brush.Get());
        }
    };
    auto draw_english = [&]() {
        if (english != nullptr) {
            draw_glyph_runs_on_target(
                target, *english, content_x, baseline, 0xFFA7B9C4u, 1.0, ui.brush.Get());
        }
    };
    if (chinese_first) {
        draw_chinese();
        baseline += first_size * 1.6 + 4.0 +
            second_size * 1.02 - first_size * 1.02;
        draw_english();
    } else {
        draw_english();
        baseline += first_size * 1.7 + 4.0 +
            second_size * 1.02 - first_size * 1.02;
        draw_chinese();
    }
    const double second_baseline = baseline;
    std::lock_guard lock(control->mutex);
    control->diagnostics.preview_first_baseline = first_baseline;
    control->diagnostics.preview_second_baseline = second_baseline;
}

void record_resource_page_ink(
    UiResources& ui,
    const MapleFont& font,
    const wchar_t* title,
    const wchar_t* description,
    const wchar_t* feedback,
    const RECT& plugin_rect) {
    SettingsControl& control = *ui.owner;
    SettingsDiagnostics::InkBBox* title_ink =
        &control.diagnostics.resource_title_ink;
    SettingsDiagnostics::InkBBox* description_ink =
        &control.diagnostics.resource_description_ink;
    SettingsDiagnostics::InkBBox* feedback_ink =
        &control.diagnostics.plugin_update_ink;
    *title_ink = measure_ui_ink(
        font, title, 24.0, kContentX, kPanelY + 110.0);
    *description_ink = measure_ui_ink(
        font, description, 12.5, kContentX, kPanelY + 139.0);
    if (feedback != nullptr) {
        const std::wstring fitted = fit_text(
            *ui.ui_layouts, std::wstring(feedback),
            12.0, static_cast<double>(plugin_rect.right - plugin_rect.left) - 24.0);
        const auto line = fixed_line(
            *ui.ui_layouts, fitted.c_str(), 12.0);
        const double x = line != nullptr
            ? (plugin_rect.left + plugin_rect.right) / 2.0 - line->width / 2.0
            : static_cast<double>(plugin_rect.left) + 12.0;
        *feedback_ink = measure_ui_ink(
            font, fitted.c_str(), 12.0, x,
            static_cast<double>(plugin_rect.top + 22.0));
    } else {
        *feedback_ink = {};
    }
}

namespace {

constexpr std::array<std::string_view, 4> kChannelNames{{
    "car_radio", "songs", "pedestrians", "police_radio"}};

std::wstring diagnostic_reason(
    const DiagnosticsUiText& text,
    std::string_view reason) {
    const std::size_t index = diagnostic_reason_index(reason);
    if (index < text.reasons.size()) {
        return std::wstring(text.reasons[index]);
    }
    return reason.empty() ? std::wstring()
                          : to_wide(std::string(reason));
}

std::wstring diagnostic_line(
    const DiagnosticsUiText& text,
    std::wstring_view label,
    const DiagnosticValue& value) {
    std::wstring line(label);
    line += L"  ";
    if (value.availability == DiagnosticAvailability::available) {
        line += value.text;
        if (!value.reason.empty()) {
            line += L" (" + diagnostic_reason(text, value.reason) + L")";
        }
        return line;
    }
    line += value.availability == DiagnosticAvailability::no_samples
        ? text.no_samples
        : text.unmeasurable;
    if (!value.reason.empty()) {
        line += L": " + diagnostic_reason(text, value.reason);
    }
    return line;
}

std::wstring localized_state(
    const DiagnosticsUiText& text,
    std::string_view state) {
    if (state == "available") {
        return std::wstring(text.available);
    }
    if (state == "unavailable") {
        return std::wstring(text.unavailable);
    }
    if (state == "unknown") {
        return std::wstring(text.unknown);
    }
    if (state == "failed") {
        return std::wstring(text.failed);
    }
    return to_wide(std::string(state));
}

void paint_diagnostics_page(
    UiResources& ui,
    const SettingsDiagnostics& d) {
    const DiagnosticsUiText text = diagnostics_ui_text(d.state.ui_language);
    const RuntimeDiagnosticsSnapshot& runtime = d.runtime_diagnostics;
    const double x = kContentX + 16.0;
    const double width = kContentWidth - 32.0;
    const double column_gap = 14.0;
    const double column_width = (width - column_gap) / 2.0;
    const double line_pitch = 18.0;
    double y = kPanelY + 178.0;
    const auto section = [&](std::wstring_view title) {
        draw_ui_text(ui, *ui.ui_layouts, std::wstring(title).c_str(),
            10.0, x, y, 0xFF8CE5E8u);
        y += 17.0;
    };
    const auto row_at = [&](std::wstring_view label,
                            const DiagnosticValue& value,
                            double left,
                            double baseline,
                            double available_width) -> double {
        std::wstring primary(label);
        primary += L"  ";
        if (value.availability == DiagnosticAvailability::available) {
            primary += value.text;
        } else {
            primary += value.availability ==
                    DiagnosticAvailability::no_samples
                ? text.no_samples
                : text.unmeasurable;
        }
        const double size = 8.2;
        draw_ui_text(ui, *ui.ui_layouts,
            fit_text(*ui.ui_layouts, primary, size, available_width).c_str(),
            size, left, baseline,
            value.availability == DiagnosticAvailability::available
                ? 0xFFE1E8EDu : 0xFF98A8B1u);
        if (value.reason.empty()) {
            return baseline + 14.0;
        }
        const std::wstring detail = diagnostic_reason(text, value.reason);
        draw_ui_text(ui, *ui.ui_layouts,
            fit_text(*ui.ui_layouts, detail, 7.6, available_width).c_str(),
            7.6, left + 10.0, baseline + 12.0, 0xFF82939Du);
        return baseline + 24.0;
    };
    const auto plain = [&](const std::wstring& line) {
        const double size = 9.0;
        draw_ui_text(ui, *ui.ui_layouts,
            fit_text(*ui.ui_layouts, line, size, width).c_str(),
            size, x, y, 0xFF98A8B1u);
        y += 17.0;
    };

    section(text.environment_heading);
    plain(std::wstring(text.plugin_label) + L"  " +
        (runtime.plugin_version.empty()
            ? std::wstring(text.plugin_unavailable)
            : runtime.plugin_version));
    const double hook_y = row_at(text.game_label, runtime.game_version, x, y, width);
    const double layer_y = row_at(text.hook_label, runtime.hook_version, x, hook_y, width);
    const double environment_end = row_at(text.layer_label, runtime.layer, x, layer_y, width);
    y = environment_end + 4.0;

    section(text.performance_heading);
    const double right_x = x + column_width + column_gap;
    double left_y = y;
    double right_y = y;
    left_y = row_at(text.process_cpu_label, runtime.process_cpu,
        x, left_y, column_width);
    right_y = row_at(text.host_private_memory_label, runtime.host_private_bytes,
        right_x, right_y, column_width);
    left_y = row_at(text.game_thread_extra_label, runtime.game_thread_extra_ms,
        x, left_y, column_width);
    right_y = row_at(text.hud_render_label, runtime.hud_render_time,
        right_x, right_y, column_width);
    left_y = row_at(text.gpu_extra_label, runtime.gpu_extra_ms,
        x, left_y, column_width);
    right_y = row_at(text.frame_rate_loss_label, runtime.frame_rate_loss_percent,
        right_x, right_y, column_width);
    left_y = row_at(text.query_latency_label, runtime.query_latency_ms,
        x, left_y, column_width);
    right_y = row_at(text.hit_rate_label, runtime.query_hit_rate,
        right_x, right_y, column_width);
    left_y = row_at(text.font_cache_entries_label, runtime.font_cache_entries,
        x, left_y, column_width);
    right_y = row_at(text.font_cache_bytes_label, runtime.font_cache_bytes,
        right_x, right_y, column_width);
    left_y = row_at(text.sync_error_label, runtime.sync_error_ms,
        x, left_y, column_width);
    right_y = row_at(text.plugin_cpu_label, runtime.plugin_cpu,
        right_x, right_y, column_width);
    y = std::max(left_y, right_y) + 2.0;

    section(text.resources_heading);
    const ResourceSnapshot& resources = runtime.resources;
    std::wstring resource_line =
        resources.availability == ResourceServiceAvailability::ready
            ? std::wstring(text.available)
            : resources.availability == ResourceServiceAvailability::failed
                ? std::wstring(text.failed)
                : std::wstring(text.unavailable);
    resource_line += L"  ·  " + std::to_wstring(resources.packs.size()) +
        (resources.selected_locale.has_value()
            ? L"  ·  " + to_wide(*resources.selected_locale)
            : L"");
    if (!resources.task.last_error.empty()) {
        resource_line += L"  ·  " + resources.task.last_error;
    }
    plain(fit_text(*ui.ui_layouts, resource_line, 10.0, width));
    y += 4.0;

    section(text.channels_heading);
    const double channels_top = y;
    for (std::size_t index = 0; index < 4; ++index) {
        std::wstring channel_line =
            std::wstring(text.channel_names[index]) + L"  ";
        const DiagnosticChannelState* found = nullptr;
        for (const DiagnosticChannelState& channel : runtime.channels) {
            if (channel.channel == kChannelNames[index]) {
                found = &channel;
                break;
            }
        }
        if (found == nullptr || found->state.empty()) {
            channel_line += text.unmeasurable;
        } else {
            channel_line += localized_state(text, found->state);
            if (!found->reason.empty()) {
                channel_line += L": " + diagnostic_reason(text, found->reason);
            }
        }
        const double baseline =
            channels_top + static_cast<double>(index) * line_pitch;
        const double size = 8.8;
        draw_ui_text(ui, *ui.ui_layouts,
            fit_text(*ui.ui_layouts, channel_line, size, width).c_str(),
            size, x, baseline,
            found != nullptr && found->state == "available"
                ? 0xFFE1E8EDu : 0xFF98A8B1u);
    }
}

}  // namespace

void paint_window(HWND window) noexcept {
    auto* control = reinterpret_cast<SettingsControl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (control == nullptr || control->ui == nullptr) return;
    try {
        UiResources& resources = *ui_resources(*control);
        if (!ensure_device(resources, window)) return;
        if (resources.ui_layouts == nullptr) return;
        SettingsDiagnostics snapshot;
        std::shared_ptr<const LineLayout> preview_chinese;
        std::shared_ptr<const LineLayout> preview_english;
        {
            std::lock_guard lock(control->mutex);
            publish_locked(*control);
            snapshot = control->diagnostics;
            control->visible_ui_text.clear();
            preview_chinese = control->preview_chinese;
            preview_english = control->preview_english;
        }
        const SettingsState& state = snapshot.state;
        const UiLanguage language = state.ui_language;
        const SettingsPage active_page = snapshot.page;
        auto* target = resources.target.Get();
        auto* brush = resources.brush.Get();
        auto& ui = resources;
        const auto& d = snapshot;
        const bool saved = d.last_save_status == "saved" ||
            (d.last_save_status == "unchanged" && d.autosave_failures == 0) ||
            (d.last_save_status.empty() && d.autosave_failures == 0);
        const bool no_hud_target = (d.hud_apply_status == HudApplyStatus::not_configured ||
            d.hud_apply_status == HudApplyStatus::applied) &&
            d.hud_start_error != OverlayError::none;
        const bool applied = d.hud_apply_status == HudApplyStatus::applied ||
            (d.hud_apply_status == HudApplyStatus::not_configured && !no_hud_target);
        const std::wstring status_text = language == UiLanguage::english
            ? (!saved && !applied
                ? L"Could not save settings. Changes were not applied to the HUD."
                : !saved
                    ? L"Could not save settings. Changes apply only to this session."
                    : !applied
                        ? (no_hud_target
                            ? L"No HUD is available to apply the changes."
                            : L"Settings saved, but the HUD port rejected the changes.")
                        : L"Changes applied live")
            : language == UiLanguage::traditional_chinese
                ? (!saved && !applied
                    ? L"無法儲存設定，且變更未套用至畫面，請重試。"
                    : !saved
                        ? L"無法儲存設定，變更僅在本次執行中生效。"
                        : !applied
                            ? (no_hud_target
                                ? L"無可用的 HUD，變更未套用至畫面。"
                                : L"設定已儲存，但 HUD 埠拒絕或異常，變更未套用至畫面。")
                            : L"變更已即時生效")
            : (!saved && !applied
                ? L"无法保存设置，且更改未应用到画面，请重试。"
                : !saved
                    ? L"无法保存设置，更改仅在本次运行中生效。"
                    : !applied
                        ? (no_hud_target
                            ? L"无可用的 HUD，更改未应用到画面。"
                            : L"设置已保存，但 HUD 端口拒绝或异常，更改未应用到画面。")
                        : L"更改已实时生效");
        {
            std::lock_guard lock(control->mutex);
            control->diagnostics.status_text = status_text;
        }
        target->BeginDraw();
        target->Clear(to_color(0x00000000u, 0.0));

        fill_round(target, brush, d.panel_rect, 0xFF141B21u, 0.965, 17.0f);
        stroke_round(target, brush, d.panel_rect, 0x33FFFFFFu, 17.0f);
        const RECT header{
            d.panel_rect.left + 1, d.panel_rect.top + 1,
            d.panel_rect.right - 1, d.panel_rect.top + 66};
        fill_round(target, brush, header, 0xFF242B31u, 0.96, 15.0f);
        draw_ui_text(ui, *resources.ui_layouts,
            language == UiLanguage::english
                ? L"Overlay settings"
                : language == UiLanguage::traditional_chinese
                    ? L"疊加層設定"
                    : L"叠加层设置",
            17.0, kPanelX + 78.0, kPanelY + 36.0, 0xFFE8EEF1u);
        draw_ui_text(ui, *resources.ui_layouts,
            language == UiLanguage::english
                ? L"LEONIDA RADIO · PLUGIN SETTINGS"
                : language == UiLanguage::traditional_chinese
                    ? L"LEONIDA RADIO · 外掛設定"
                    : L"LEONIDA RADIO · 插件设置",
            11.0, kPanelX + 78.0, kPanelY + 55.0, 0xFF929FA8u);
        draw_ui_centered(ui, *resources.ui_layouts, L"×", 22.0,
            (d.close_rect.left + d.close_rect.right) / 2.0,
            d.close_rect.top + 24.0, 0xFFDDE7ECu);

        const RECT nav_bg{
            static_cast<LONG>(kPanelX + 1.0), static_cast<LONG>(kPanelY + 67.0),
            static_cast<LONG>(kPanelX + 161.0), d.panel_rect.bottom - 54};
        fill_round(target, brush, nav_bg, 0x20090F15u, 0.65, 0.0f);
        for (std::size_t slot = 0; slot < kNavPages.size(); ++slot) {
            const SettingsPage page = kNavPages[slot];
            const RECT& nav_rect =
                d.nav_rects[static_cast<std::size_t>(page)];
            if (page == active_page) {
                fill_round(target, brush, nav_rect, 0x288CE5E8u, 0.42, 7.0f);
                const RECT marker{
                    nav_rect.left, nav_rect.top + 10,
                    nav_rect.left + 2, nav_rect.bottom - 10};
                fill_round(target, brush, marker, 0xFF8CE5E8u, 1.0, 1.0f);
            }
            draw_ui_text(ui, *resources.ui_layouts, nav_label(language, page), 13.5,
                nav_rect.left + 14.0, nav_rect.top + 25.0,
                page == active_page ? 0xFFC8F5F6u : 0xFFAAB7BFu);
        }
        const RECT content_divider{
            static_cast<LONG>(kPanelX + 161.0), static_cast<LONG>(kPanelY + 67.0),
            static_cast<LONG>(kPanelX + 162.0), d.panel_rect.bottom - 54};
        fill_round(target, brush, content_divider, 0x18FFFFFFu, 1.0, 0.0f);

        draw_ui_text(ui, *resources.ui_layouts, nav_label(language, active_page), 24.0,
            kContentX, kPanelY + 110.0, 0xFFE8EEF1u);
        draw_ui_text(ui, *resources.ui_layouts, page_description(language, active_page), 12.5,
            kContentX, kPanelY + 139.0, 0xFF929FA8u);

        const auto card = [&](double top, double height) {
            const RECT rect{
                static_cast<LONG>(kContentX), static_cast<LONG>(top),
                static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(top + height)};
            fill_round(target, brush, rect, 0x0BFFFFFFu, 0.8, 10.0f);
            stroke_round(target, brush, rect, 0x16FFFFFFu, 10.0f);
        };

        if (active_page == SettingsPage::appearance) {
            fill_round(target, brush, d.spacing_card_rect, 0x0BFFFFFFu, 0.8, 10.0f);
            stroke_round(target, brush, d.spacing_card_rect, 0x16FFFFFFu, 10.0f);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Chinese character spacing"
                    : language == UiLanguage::traditional_chinese
                        ? L"中文字元間距"
                        : L"中文字符间距",
                15.0, kContentX + 16.0, kPanelY + 201.0, 0xFFE1E8EDu);
            const std::wstring percent = std::to_wstring(state.han_spacing_percent) + L"%";
            const RECT chip{
                static_cast<LONG>(kContentX + kContentWidth - 67.0), static_cast<LONG>(kPanelY + 185.0),
                static_cast<LONG>(kContentX + kContentWidth - 16.0), static_cast<LONG>(kPanelY + 214.0)};
            fill_round(target, brush, chip, 0x288CE5E8u, 0.5, 5.0f);
            stroke_round(target, brush, chip, 0x308CE5E8u, 5.0f);
            draw_ui_centered(ui, *resources.ui_layouts, percent.c_str(), 13.0,
                (chip.left + chip.right) / 2.0, chip.top + 20.0, 0xFF8CE5E8u);
            const RECT& track = d.spacing_track_rect;
            fill_round(target, brush, track, 0x50FFFFFFu, 0.5, 2.0f);
            const double fraction = static_cast<double>(state.han_spacing_percent + 50) / 50.0;
            const LONG knob_x = track.left + static_cast<LONG>(
                std::clamp(fraction, 0.0, 1.0) * static_cast<double>(track.right - track.left));
            const RECT knob{knob_x - 7, track.top - 5, knob_x + 7, track.bottom + 5};
            fill_round(target, brush, knob, 0xFF8CE5E8u, 1.0, 7.0f);
            draw_ui_text(ui, *resources.ui_layouts, L"−50%", 9.0,
                track.left, kPanelY + 249.0, 0xFF7E8C97u);
            draw_ui_right(ui, *resources.ui_layouts, L"0%", 9.0,
                track.right, kPanelY + 249.0, 0xFF7E8C97u);
            fill_round(target, brush, d.preset_compact_rect, 0x0FFFFFFFu, 0.35, 5.0f);
            stroke_round(target, brush, d.preset_compact_rect, 0x448CE5E8u, 5.0f);
            fill_round(target, brush, d.preset_standard_rect, 0x0FFFFFFFu, 0.35, 5.0f);
            stroke_round(target, brush, d.preset_standard_rect, 0x30FFFFFFu, 5.0f);
            draw_ui_centered(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Compact −40%"
                    : language == UiLanguage::traditional_chinese
                        ? L"緊湊 −40%"
                        : L"紧凑 −40%",
                11.0, (d.preset_compact_rect.left + d.preset_compact_rect.right) / 2.0,
                d.preset_compact_rect.top + 19.0,
                state.han_spacing_percent == -40 ? 0xFF8CE5E8u : 0xFFB5C3CBu);
            draw_ui_centered(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Standard 0%"
                    : language == UiLanguage::traditional_chinese
                        ? L"標準 0%"
                        : L"标准 0%",
                11.0, (d.preset_standard_rect.left + d.preset_standard_rect.right) / 2.0,
                d.preset_standard_rect.top + 19.0,
                state.han_spacing_percent == 0 ? 0xFF8CE5E8u : 0xFFB5C3CBu);

            // 保留原文字预览卡片：暗色渐变块、圆点+标题、固定双语例句，嵌在间距卡视觉组内。
            fill_round(target, brush, d.preview_rect, 0x2A0C141Bu, 1.0, 9.0f);
            fill_round(target, brush, d.preview_rect, 0x2018252Cu, 1.0, 9.0f);
            stroke_round(target, brush, d.preview_rect, 0x268CE5E8u, 9.0f);
            fill_round(target, brush, d.preview_dot_rect, 0xFF89E3E6u, 1.0, 2.0f);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"LIVE FONT PREVIEW"
                    : language == UiLanguage::traditional_chinese
                        ? L"即時字體預覽"
                        : L"实时字体预览",
                9.0, d.preview_meta_rect.left + 10.0, d.preview_meta_rect.top + 11.0, 0xFF88B7BDu);
            draw_preview_lines(ui, target, control, d, preview_chinese, preview_english);

            fill_round(target, brush, d.language_card_rect, 0x0BFFFFFFu, 0.8, 10.0f);
            stroke_round(target, brush, d.language_card_rect, 0x16FFFFFFu, 10.0f);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Interface language"
                    : language == UiLanguage::traditional_chinese
                        ? L"介面語言"
                        : L"界面语言",
                15.0, kContentX + 16.0, d.ui_selector_rect.top + 24.0, 0xFFE1E8EDu);
            fill_round(target, brush, d.ui_selector_rect, 0xFF161E25u, 1.0, 6.0f);
            stroke_round(target, brush, d.ui_selector_rect, 0x28FFFFFFu, 6.0f);
            draw_ui_centered(ui, *resources.ui_layouts, language_label(language), 13.0,
                (d.ui_selector_rect.left + d.ui_selector_rect.right) / 2.0 - 6.0,
                d.ui_selector_rect.top + 23.0, 0xFFD9E5EBu);
            // 下拉箭头，保持旧卡片控件密度。
            const LONG arrow_x = d.ui_selector_rect.right - 18;
            const LONG arrow_y = d.ui_selector_rect.top + 15;
            for (int step = 0; step < 4; ++step) {
                const RECT line{arrow_x - 4 + step, arrow_y + step,
                    arrow_x - 3 + step, arrow_y + 1 + step};
                fill_round(target, brush, line, 0xFFB5C3CBu, 1.0, 0.5f);
                const RECT mirror{arrow_x + 3 - step, arrow_y + step,
                    arrow_x + 4 - step, arrow_y + 1 + step};
                fill_round(target, brush, mirror, 0xFFB5C3CBu, 1.0, 0.5f);
            }
            const LONG row_divider_y = d.language_card_rect.top + 62;
            fill_round(target, brush, RECT{d.language_card_rect.left + 1, row_divider_y,
                d.language_card_rect.right - 1, row_divider_y + 1}, 0x14FFFFFFu, 1.0, 0.0f);
            const LONG second_row_top = d.ui_selector_rect.bottom + 27;
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Target resolution"
                    : language == UiLanguage::traditional_chinese
                        ? L"目標解析度"
                        : L"目标分辨率",
                15.0, kContentX + 16.0, second_row_top + 24.0, 0xFFE1E8EDu);
            draw_ui_right(ui, *resources.ui_layouts, L"1920 × 1080", 13.0,
                kContentX + kContentWidth - 34.0, second_row_top + 23.0, 0xFFD9E5EBu);
            const LONG arrow_rx = d.ui_selector_rect.right - 18;
            const LONG arrow_ry = second_row_top + 15;
            for (int step = 0; step < 4; ++step) {
                fill_round(target, brush, RECT{arrow_rx - 4 + step, arrow_ry + step,
                    arrow_rx - 3 + step, arrow_ry + 1 + step}, 0xFFB5C3CBu, 1.0, 0.5f);
                fill_round(target, brush, RECT{arrow_rx + 3 - step, arrow_ry + step,
                    arrow_rx + 4 - step, arrow_ry + 1 + step}, 0xFFB5C3CBu, 1.0, 0.5f);
            }
        } else if (active_page == SettingsPage::captions) {
            card(kPanelY + kCaptionsCardTop, kCaptionsCardBottom - kCaptionsCardTop);
            const wchar_t* labels[5] = {};
            if (language == UiLanguage::english) {
                labels[0] = L"Right-side lyrics";
                labels[1] = L"Bottom captions";
                labels[2] = L"Bilingual order";
                labels[3] = L"Missing translation";
                labels[4] = L"Police captions";
            } else if (language == UiLanguage::traditional_chinese) {
                labels[0] = L"右側歌詞";
                labels[1] = L"底部字幕";
                labels[2] = L"雙語顯示順序";
                labels[3] = L"缺譯策略";
                labels[4] = L"警頻字幕";
            } else {
                labels[0] = L"右侧歌词";
                labels[1] = L"底部字幕";
                labels[2] = L"双语显示顺序";
                labels[3] = L"缺译策略";
                labels[4] = L"警频字幕";
            }
            const RECT* selectors[5] = {
                &d.lyrics_selector_rect, &d.bottom_selector_rect,
                &d.order_selector_rect, &d.missing_selector_rect,
                &d.police_selector_rect};
            const wchar_t* values[5] = {
                caption_label(language, state.lyrics_mode),
                caption_label(language, state.bottom_caption_mode),
                order_label(language, state.bilingual_order),
                missing_policy_label(language, state.missing_translation_policy),
                caption_label(language, state.police_caption_mode)};
            for (int index = 0; index < 5; ++index) {
                const LONG row_top = selectors[index]->top;
                draw_ui_text(ui, *resources.ui_layouts, labels[index], 15.0,
                    kContentX + 16.0, row_top + 23.0, 0xFFE1E8EDu);
                fill_round(target, brush, *selectors[index], 0xFF161E25u, 1.0, 6.0f);
                stroke_round(target, brush, *selectors[index], 0x28FFFFFFu, 6.0f);
                draw_ui_centered(ui, *resources.ui_layouts, values[index], 13.0,
                    (selectors[index]->left + selectors[index]->right) / 2.0 - 6.0,
                    row_top + 23.0, 0xFFD9E5EBu);
            }
            // 字幕页同样使用旧预览块样式，置于选项卡下方 10px。
            RECT preview = d.captions_preview_rect;
            fill_round(target, brush, preview, 0x2A0C141Bu, 1.0, 9.0f);
            fill_round(target, brush, preview, 0x2018252Cu, 1.0, 9.0f);
            stroke_round(target, brush, preview, 0x268CE5E8u, 9.0f);
            const RECT dot{preview.left + 17, preview.top + 22, preview.left + 21, preview.top + 26};
            fill_round(target, brush, dot, 0xFF89E3E6u, 1.0, 2.0f);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"LIVE FONT PREVIEW"
                    : language == UiLanguage::traditional_chinese
                        ? L"即時字體預覽"
                        : L"实时字体预览",
                9.0, dot.right + 6.0, preview.top + 27.0, 0xFF88B7BDu);
            {
                std::lock_guard lock(control->mutex);
                control->diagnostics.preview_rect = preview;
                control->diagnostics.preview_meta_rect = RECT{
                    preview.left + 17, preview.top + 16,
                    preview.right - 17, preview.top + 30};
                control->diagnostics.preview_dot_rect = RECT{
                    preview.left + 17, preview.top + 22,
                    preview.left + 21, preview.top + 26};
                control->diagnostics.preview_first_baseline = 0.0;
                control->diagnostics.preview_second_baseline = 0.0;
            }
            SettingsDiagnostics preview_diag = d;
            preview_diag.preview_rect = preview;
            draw_preview_lines(ui, target, control, preview_diag, preview_chinese, preview_english);
        } else if (active_page == SettingsPage::languages) {
            // 字幕语言页：与字幕页同卡片、同行距、同字号，只承载语言控件。
            card(kPanelY + kLanguagesCardTop, kLanguagesCardBottom - kLanguagesCardTop);
            const LanguagePageText text = language_page_text(language);
            const std::vector<std::string> installed_locales =
                installed_subtitle_locales(d.resources);
            const std::string system_preferred = d.resources.preferred_locale;
            const RECT* language_selectors[5] = {
                &d.global_subtitle_selector_rect,
                &d.channel_language_selector_rects[0],
                &d.channel_language_selector_rects[1],
                &d.channel_language_selector_rects[2],
                &d.channel_language_selector_rects[3]};
            std::wstring labels[5] = {text.global_label};
            for (std::size_t index = 0; index < 4; ++index) {
                labels[index + 1] = text.channel_labels[index];
            }
            std::wstring values[5];
            values[0] = global_language_value(
                text, state, system_preferred, installed_locales);
            for (std::size_t index = 0; index < 4; ++index) {
                values[index + 1] = channel_language_value(
                    text, state, index, system_preferred, installed_locales);
            }
            for (int index = 0; index < 5; ++index) {
                const RECT& selector = *language_selectors[index];
                draw_ui_text(ui, *resources.ui_layouts, labels[index].c_str(), 15.0,
                    kContentX + 16.0, selector.top + 23.0, 0xFFE1E8EDu);
                fill_round(target, brush, selector, 0xFF161E25u, 1.0, 6.0f);
                stroke_round(target, brush, selector, 0x28FFFFFFu, 6.0f);
                draw_ui_centered(ui, *resources.ui_layouts, values[index].c_str(), 13.0,
                    (selector.left + selector.right) / 2.0 - 6.0,
                    selector.top + 23.0, 0xFFD9E5EBu);
            }
            // 卡片下方给出操作提示与已安装语言清单：语言取自已安装语言包快照。
            const double hint_top = kPanelY + kLanguagesCardBottom + 24.0;
            draw_ui_text(ui, *resources.ui_layouts,
                fit_text(*resources.ui_layouts, text.cycle_hint, 11.5, kContentWidth).c_str(),
                11.5, kContentX, hint_top, 0xFF8D9BA4u);
            if (installed_locales.empty()) {
                draw_ui_text(ui, *resources.ui_layouts,
                    fit_text(*resources.ui_layouts, text.no_pack_label, 11.5, kContentWidth).c_str(),
                    11.5, kContentX, hint_top + 22.0, 0xFFB5C3CBu);
            } else {
                std::wstring joined;
                for (const auto& locale : installed_locales) {
                    if (!joined.empty()) {
                        joined += L", ";
                    }
                    joined += to_wide(locale);
                }
                const std::wstring line = text.installed_prefix + L" " + joined;
                draw_ui_text(ui, *resources.ui_layouts,
                    fit_text(*resources.ui_layouts, line, 11.5, kContentWidth).c_str(),
                    11.5, kContentX, hint_top + 22.0, 0xFFB5C3CBu);
            }
        } else if (active_page == SettingsPage::resources) {
            const ResourceSnapshot& resource_data = d.resources;
            const ResourceUiText text = resource_ui_text(language);
            const bool guidance_card =
                resource_guidance_card_visible(resource_data);
            const bool guidance_active =
                resource_guidance_active(resource_data, d.resource_guidance_deferred);
            // 发行目录已取回时，列表区域交给发行包行；引导卡片与列表
            // 不同时占位，避免失效卡片与列表叠绘或误命中。
            const bool release_chooser =
                resource_release_chooser_visible(resource_data);
            const bool card_owns_list = guidance_card && !release_chooser;
            const std::vector<ResourceRowRef> rows =
                resource_rows(resource_data);
            const std::size_t total = rows.size();
            const ResourceListWindow list_window =
                resource_list_window(ui.resource_active_index, total);
            const ResourceOnlineAction online_action =
                online_action_for(rows, list_window.active_index);
            const std::string online_locale =
                online_action_locale(resource_data, rows, list_window.active_index);
            const GuidanceOnlineAction guidance_online = guidance_online_action(
                resource_data, online_action, online_locale);
            const ResourceSelection selection =
                resource_selection(resource_data, ui.resource_active_index);
            const bool update_mode =
                resource_update_mode(selection, resource_data);
            // 绘制观测：记录这一帧真正写出的列表内容，供公开诊断核对
            // 引导卡片是否与语言包行叠绘。
            std::size_t rows_drawn = 0;
            bool pagination_drawn = false;
            const std::wstring status =
                resource_status_line(language, resource_data);
            draw_ui_text(ui, *resources.ui_layouts,
                fit_text(*resources.ui_layouts, status, 12.0, kContentWidth).c_str(),
                12.0, kContentX, kPanelY + 165.0,
                resource_data.task.last_error.empty() ? 0xFF93C8C0u : 0xFFFF9B8Eu);
            const auto& plugin_update = d.plugin_update;
            const bool plugin_update_ready =
                static_cast<bool>(control->options.fetch_plugin_release);
            const RECT& plugin_rect = d.plugin_update_rect;
            fill_round(target, brush, plugin_rect,
                plugin_update_ready ? 0x10FFFFFFu : 0x06FFFFFFu, 0.8, 6.0f);
            stroke_round(target, brush, plugin_rect,
                plugin_update_ready ? 0x30FFFFFFu : 0x16FFFFFFu, 6.0f);
            std::wstring plugin_label;
            switch (plugin_update.state) {
                case SettingsDiagnostics::PluginUpdateState::checking:
                    plugin_label = language == UiLanguage::english
                        ? L"Checking plugin updates..."
                        : language == UiLanguage::traditional_chinese
                            ? L"正在檢查外掛更新…"
                            : L"正在检查插件更新…";
                    break;
                case SettingsDiagnostics::PluginUpdateState::up_to_date:
                    plugin_label = language == UiLanguage::english
                        ? L"Plugin is up to date"
                        : language == UiLanguage::traditional_chinese
                            ? L"外掛已是最新版本"
                            : L"插件已是最新版本";
                    break;
                case SettingsDiagnostics::PluginUpdateState::update_available:
                    plugin_label = language == UiLanguage::english
                        ? L"New version: get the ZIP"
                        : language == UiLanguage::traditional_chinese
                            ? L"發現新版本：取得 ZIP 更新"
                            : L"发现新版本：获取 ZIP 更新";
                    break;
                case SettingsDiagnostics::PluginUpdateState::offline:
                    plugin_label = language == UiLanguage::english
                        ? L"Offline: update check unavailable"
                        : language == UiLanguage::traditional_chinese
                            ? L"無法檢查更新（離線或失敗）"
                            : L"无法检查更新（离线或失败）";
                    break;
                case SettingsDiagnostics::PluginUpdateState::invalid_response:
                    plugin_label = language == UiLanguage::english
                        ? L"Invalid release response"
                        : language == UiLanguage::traditional_chinese
                            ? L"發行回應無效"
                            : L"发行响应无效";
                    break;
                case SettingsDiagnostics::PluginUpdateState::idle:
                    plugin_label = language == UiLanguage::english
                        ? L"Check plugin version"
                        : language == UiLanguage::traditional_chinese
                            ? L"檢查外掛版本"
                            : L"检查插件版本";
                    break;
            }
            if (plugin_update.state ==
                    SettingsDiagnostics::PluginUpdateState::update_available &&
                plugin_update.download_url.empty()) {
                plugin_label = language == UiLanguage::english
                    ? L"New version found: get ZIP"
                    : language == UiLanguage::traditional_chinese
                        ? L"發現新版本（無法開啟下載頁）"
                        : L"发现新版本（无法打开下载页）";
            }
            const bool show_feedback = d.plugin_update_download_open_failed ||
                d.plugin_update_download_opened;
            const std::wstring_view feedback =
                d.plugin_update_download_open_failed
                ? text.plugin_download_failed
                : text.plugin_download_opened;
            draw_ui_centered(ui, *resources.ui_layouts,
                fit_text(*resources.ui_layouts,
                    show_feedback ? feedback.data() : plugin_label.c_str(), 12.0,
                    static_cast<double>(plugin_rect.right - plugin_rect.left) - 24.0)
                    .c_str(),
                12.0,
                (plugin_rect.left + plugin_rect.right) / 2.0,
                plugin_rect.top + 22.0,
                show_feedback
                    ? (d.plugin_update_download_open_failed
                        ? 0xFFFF9B8Eu
                        : 0xFF93C8C0u)
                    : (plugin_update.state ==
                            SettingsDiagnostics::PluginUpdateState::update_available
                        ? 0xFF8CE5E8u
                        : 0xFFD9E5EBu));
            for (std::size_t index = 0; index < 4; ++index) {
                const bool available = resource_actions_available(resource_data);
                const bool row_installed =
                    list_window.active_index < total &&
                    rows[list_window.active_index].kind ==
                        ResourceRowKind::installed;
                const bool row_external =
                    row_installed &&
                    resource_data.packs[
                        rows[list_window.active_index].index].external_readonly;
                bool enabled = available &&
                    (index != 2 ||
                        (list_window.active_index < total)) &&
                    (index != 3 ||
                        (update_mode ? row_installed : row_external));
                if (guidance_active) {
                    // 缺失引导：下载官方资源 / 选择目录 / 导入 ZIP / 稍后设置。
                    switch (index) {
                        case 0:
                            enabled = available &&
                                is_web_url(resource_data.guidance.download_url) &&
                                guidance_online.action !=
                                    ResourceOnlineAction::none;
                            break;
                        case 1:
                            enabled = available &&
                                resource_data.guidance.allow_select_directory;
                            break;
                        case 2:
                            enabled = available &&
                                resource_data.guidance.allow_offline_import;
                            break;
                        default:
                            enabled = available &&
                                resource_data.guidance.allow_later;
                            break;
                    }
                }
                const wchar_t* label = resource_action_label(
                    language, index, guidance_active, resource_data.download,
                    online_action, online_locale, guidance_online);
                if (update_mode && !guidance_active) {
                    label = resource_ui_text(language).update_actions[index].data();
                }
                fill_round(target, brush, d.resource_action_rects[index],
                    enabled ? 0x10FFFFFFu : 0x06FFFFFFu, enabled ? 0.8 : 0.5, 6.0f);
                stroke_round(target, brush, d.resource_action_rects[index],
                    enabled ? 0x30FFFFFFu : 0x16FFFFFFu, 6.0f);
                draw_ui_centered(ui, *resources.ui_layouts, label, 12.0,
                    (d.resource_action_rects[index].left +
                        d.resource_action_rects[index].right) / 2.0,
                    d.resource_action_rects[index].top + 20.0,
                    enabled ? 0xFFD9E5EBu : 0xFF6F7C86u);
            }

            const RECT& list = d.resource_list_rect;
            const RECT& startup_check_rect = d.startup_update_check_rect;
            const bool startup_check = d.state.startup_update_check;
            fill_round(target, brush, startup_check_rect,
                startup_check ? 0x188CE5E8u : 0x0BFFFFFFu, 0.8, 6.0f);
            stroke_round(target, brush, startup_check_rect,
                startup_check ? 0x508CE5E8u : 0x16FFFFFFu, 6.0f);
            const RECT checkbox{
                startup_check_rect.left + 12,
                startup_check_rect.top + 6,
                startup_check_rect.left + 22,
                startup_check_rect.top + 16};
            fill_round(target, brush, checkbox,
                startup_check ? 0xFF8CE5E8u : 0x2AFFFFFFu, 1.0, 2.0f);
            draw_ui_text(ui, *resources.ui_layouts,
                text.startup_update_check_label.data(), 12.0,
                static_cast<double>(checkbox.right + 10),
                static_cast<double>(startup_check_rect.top + 5.0),
                startup_check ? 0xFFE8EEF1u : 0xFFAAB7BFu);

            fill_round(target, brush, list, 0x0BFFFFFFu, 0.8, 10.0f);
            stroke_round(target, brush, list, 0x16FFFFFFu, 10.0f);
            if (card_owns_list) {
                const double card_width =
                    static_cast<double>(list.right - list.left) - 28.0;
                const std::wstring title = d.resource_guidance_deferred
                    ? std::wstring(text.guidance_deferred_title)
                    : std::wstring(text.guidance_title);
                draw_ui_text(ui, *resources.ui_layouts, title.c_str(), 13.0,
                    list.left + 14.0, list.top + 30.0, 0xFF8CE5E8u);
                const std::wstring body = d.resource_guidance_deferred
                    ? std::wstring(text.guidance_deferred_body)
                    : std::wstring(text.guidance_body);
                draw_ui_text(ui, *resources.ui_layouts,
                    fit_text(*resources.ui_layouts, body, 11.0, card_width).c_str(),
                    11.0, list.left + 14.0, list.top + 54.0, 0xFFC2CDD4u);
                if (!resource_data.guidance.download_url.empty()) {
                    const std::wstring url_line =
                        std::wstring(text.download_url_label) + L"  " +
                        resource_data.guidance.download_url;
                    draw_ui_text(ui, *resources.ui_layouts,
                        fit_text(*resources.ui_layouts, url_line, 9.5, card_width).c_str(),
                        9.5, list.left + 14.0, list.top + 78.0, 0xFF8D9BA4u);
                }
                if (resource_data.download.running) {
                    const std::wstring progress =
                        detail::download_progress_line(language, resource_data.download);
                    draw_ui_text(ui, *resources.ui_layouts,
                        fit_text(*resources.ui_layouts, progress, 11.0, card_width).c_str(),
                        11.0, list.left + 14.0, list.top + 104.0, 0xFF93C8C0u);
                }
                if (!d.resource_guidance_status.empty()) {
                    draw_ui_text(ui, *resources.ui_layouts,
                        fit_text(*resources.ui_layouts, d.resource_guidance_status, 11.0, card_width).c_str(),
                        11.0, list.left + 14.0, list.top + 126.0,
                        d.resource_guidance_status_error
                            ? 0xFFFF9B8Eu
                            : 0xFF93C8C0u);
                }
            } else if (list_window.visible == 0) {
                draw_ui_text(ui, *resources.ui_layouts,
                    text.empty_list.data(),
                    12.0, list.left + 14.0, list.top + 30.0, 0xFF8D9BA4u);
            }
            // 引导卡片独占列表区域：卡片可见时不能再画语言包行与分页指示，
            // 否则失效占位行会压在引导正文与下载地址上。
            if (!card_owns_list) {
                const double text_width =
                    static_cast<double>(list.right - list.left) - 28.0;
                for (std::size_t row = 0; row < list_window.visible; ++row) {
                    const std::size_t index = list_window.first_row + row;
                    const ResourceRowRef& row_ref = rows[index];
                    const LONG top =
                        list.top + static_cast<LONG>(row * kResourceRowHeight);
                    const RECT row_rect{list.left + 1, top, list.right - 1,
                        top + static_cast<LONG>(kResourceRowHeight)};
                    if (index == list_window.active_index) {
                        fill_round(target, brush, row_rect, 0x208CE5E8u, 0.35, 6.0f);
                    }
                    if (row > 0) {
                        fill_round(target, brush,
                            RECT{row_rect.left + 8, top, row_rect.right - 8, top + 1},
                            0x14FFFFFFu, 1.0, 0.0f);
                    }
                    if (row_ref.kind != ResourceRowKind::installed) {
                        // 可下载完整包与索引入口行：只展示发行信息，不占用
                        // 已安装包的选择、解除关联语义。
                        std::wstring online_title;
                        std::wstring online_meta;
                        std::uint32_t online_color = 0xFF8CE5E8u;
                        if (row_ref.kind == ResourceRowKind::release_pack) {
                            const ResourceReleasePackSnapshot& release =
                                resource_data.release_packs[row_ref.index];
                            online_title = to_wide(release.locale) + L"  ·  " +
                                std::wstring(text.release_row_available);
                            online_meta = to_wide(release.subtitle_revision) +
                                L"  ·  " + format_size(release.bundle_bytes);
                        } else {
                            online_title = std::wstring(text.release_row_fetch_title);
                            online_meta = std::wstring(text.release_row_fetch_meta);
                            online_color = 0xFF93C8C0u;
                        }
                        draw_ui_text(ui, *resources.ui_layouts,
                            fit_text(*resources.ui_layouts, online_title, 12.5, text_width).c_str(),
                            12.5, list.left + 14.0, top + 20.0, online_color);
                        draw_ui_text(ui, *resources.ui_layouts,
                            fit_text(*resources.ui_layouts, online_meta, 10.0, text_width).c_str(),
                            10.0, list.left + 14.0, top + 38.0, 0xFF98A8B1u);
                        ++rows_drawn;
                        continue;
                    }
                    const ResourcePackSnapshot& pack =
                        resource_data.packs[row_ref.index];
                    const std::wstring title = fit_text(*resources.ui_layouts,
                        to_wide(pack.locale) + L"  ·  v" + to_wide(pack.version) +
                            (pack.selected ? L"  [✓]" : L""),
                        12.5, text_width);
                    draw_ui_text(ui, *resources.ui_layouts, title.c_str(), 12.5,
                        list.left + 14.0, top + 20.0,
                        pack.selected ? 0xFF8CE5E8u : 0xFFE1E8EDu);
                    std::wstring meta_text = std::wstring(text.coverage_label) + L" " +
                        pack.coverage + L"  ·  " + format_size(pack.size_bytes) +
                        L"  ·  " + pack.updated_at;
                    if (pack.external_readonly) {
                        meta_text += L"  ·  " + std::wstring(text.external_readonly);
                    }
                    const std::wstring meta = fit_text(*resources.ui_layouts,
                        meta_text,
                        10.0, text_width);
                    draw_ui_text(ui, *resources.ui_layouts, meta.c_str(), 10.0,
                        list.left + 14.0, top + 38.0, 0xFF98A8B1u);
                    const std::wstring path = fit_text(*resources.ui_layouts,
                        pack.path, 9.0, text_width);
                    draw_ui_text(ui, *resources.ui_layouts, path.c_str(), 9.0,
                        list.left + 14.0, top + 52.0, 0xFF7E8C97u);
                    ++rows_drawn;
                }
                if (total > kResourceVisibleRows) {
                    const std::wstring page =
                        std::to_wstring(list_window.first_row + 1) + L"–" +
                        std::to_wstring(list_window.first_row + list_window.visible) +
                        L" / " + std::to_wstring(total);
                    draw_ui_right(ui, *resources.ui_layouts, page.c_str(), 9.0,
                        list.right - 12.0, list.top + 18.0, 0xFF88B7BDu);
                    pagination_drawn = true;
                }
            }
            {
                std::lock_guard lock(control->mutex);
                control->diagnostics.resource_page_paint_count += 1;
                if (card_owns_list) {
                    control->diagnostics.resource_list_guidance_paint_count += 1;
                }
                control->diagnostics.resource_list_rows_drawn = rows_drawn;
                control->diagnostics.resource_list_pagination_drawn =
                    pagination_drawn;
                const wchar_t* visible_feedback = nullptr;
                if (d.plugin_update_download_open_failed) {
                    visible_feedback = text.plugin_download_failed.data();
                } else if (d.plugin_update_download_opened) {
                    visible_feedback = text.plugin_download_opened.data();
                }
                if (control->font != nullptr) {
                    record_resource_page_ink(
                        ui, *control->font,
                        nav_label(language, active_page),
                        page_description(language, active_page),
                        visible_feedback, plugin_rect);
                }
            }
        } else if (active_page == SettingsPage::diagnostics) {
            card(kPanelY + 158.0, 404.0);
            paint_diagnostics_page(ui, d);
        } else if (active_page == SettingsPage::hotkeys) {
            card(kPanelY + 158.0, 420.0);
            const double row_top = kPanelY + 174.0;
            const double row_pitch = 46.0;
            for (const auto action : kHotkeyActions) {
                const std::size_t index = static_cast<std::size_t>(action);
                const double top = row_top + static_cast<double>(index) * row_pitch;
                draw_ui_text(ui, *resources.ui_layouts,
                    hotkey_action_label(language, action), 13.5,
                    kContentX + 16.0, top + 22.0, 0xFFDCE6ECu);
                const RECT& bind_rect = d.hotkey_bind_rects[index];
                const bool capturing = d.hotkey_capture_active &&
                    d.hotkey_capture_action == action;
                fill_round(target, brush, bind_rect,
                    capturing ? 0x288CE5E8u : 0x0FFFFFFFu,
                    capturing ? 0.55 : 0.35, 5.0f);
                stroke_round(target, brush, bind_rect,
                    capturing ? 0x808CE5E8u : 0x30FFFFFFu, 5.0f);
                const std::wstring binding_text = capturing
                    ? (language == UiLanguage::english
                        ? L"Press keys..."
                        : language == UiLanguage::traditional_chinese
                            ? L"請按按鍵..."
                            : L"请按按键...")
                    : hotkey_binding_text(state.hotkeys[index], language);
                const bool unbound =
                    state.hotkeys[index] == HotkeyBinding{};
                draw_ui_centered(ui, *resources.ui_layouts, binding_text.c_str(),
                    12.0, (bind_rect.left + bind_rect.right) / 2.0,
                    bind_rect.top + 20.0,
                    capturing || !unbound
                        ? 0xFF8CE5E8u : 0xFF8B9AA4u);
                const RECT& clear_rect = d.hotkey_clear_rects[index];
                fill_round(target, brush, clear_rect, 0x0FFFFFFFu, 0.35, 5.0f);
                stroke_round(target, brush, clear_rect, 0x30FFFFFFu, 5.0f);
                draw_ui_centered(ui, *resources.ui_layouts,
                    language == UiLanguage::english
                        ? L"Unbind"
                        : language == UiLanguage::traditional_chinese
                            ? L"解綁"
                            : L"解绑", 11.0,
                    (clear_rect.left + clear_rect.right) / 2.0,
                    clear_rect.top + 19.0, 0xFFB5C3CBu);
            }
            fill_round(target, brush, d.hotkey_reset_rect, 0x0FFFFFFFu, 0.35, 5.0f);
            stroke_round(target, brush, d.hotkey_reset_rect, 0x448CE5E8u, 5.0f);
            draw_ui_centered(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Restore default hotkeys"
                    : language == UiLanguage::traditional_chinese
                        ? L"恢復預設快速鍵"
                        : L"恢复默认快捷键", 12.0,
                (d.hotkey_reset_rect.left + d.hotkey_reset_rect.right) / 2.0,
                d.hotkey_reset_rect.top + 20.0, 0xFF8CE5E8u);
        } else {
            card(kPanelY + 158.0, 116.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Wired by this page's own settings ticket. No actions are available yet."
                    : language == UiLanguage::traditional_chinese
                        ? L"此頁由後續設定票接入，目前沒有可執行動作。"
                    : L"此页由后续设置票接入，当前没有可执行动作。",
                14.0, kContentX + 16.0, kPanelY + 214.0, 0xFFB5C3CBu);
        }

        fill_round(target, brush, d.reset_page_rect, 0x0FFFFFFFu, 0.6, 6.0f);
        stroke_round(target, brush, d.reset_page_rect, 0x30FFFFFFu, 6.0f);
        draw_ui_centered(ui, *resources.ui_layouts,
            language == UiLanguage::english
                ? L"Reset page"
                : language == UiLanguage::traditional_chinese
                    ? L"恢復本頁"
                    : L"恢复本页", 13.0,
            (d.reset_page_rect.left + d.reset_page_rect.right) / 2.0,
            d.reset_page_rect.top + 19.0, 0xFFD9E5EBu);
        fill_round(target, brush, d.reset_all_rect, 0x0FFFFFFFu, 0.6, 6.0f);
        stroke_round(target, brush, d.reset_all_rect, 0x30FFFFFFu, 6.0f);
        draw_ui_centered(ui, *resources.ui_layouts,
            language == UiLanguage::english
                ? L"Reset all"
                : language == UiLanguage::traditional_chinese
                    ? L"全部恢復預設"
                    : L"全部恢复默认", 13.0,
            (d.reset_all_rect.left + d.reset_all_rect.right) / 2.0,
            d.reset_all_rect.top + 19.0, 0xFFD9E5EBu);
        draw_ui_text(ui, *resources.ui_layouts,
            status_text.c_str(),
            12.0, kPanelX + 20.0, d.panel_rect.bottom - 21.0, 0xFF98A8B1u);
        if (active_page == SettingsPage::hotkeys &&
            !d.hotkey_feedback.empty()) {
            draw_ui_text(ui, *resources.ui_layouts,
                d.hotkey_feedback.c_str(), 12.0,
                kContentX + 16.0, d.panel_rect.bottom - 21.0,
                d.hotkey_feedback_error ? 0xFFFF9C8Au : 0xFF8CE5E8u);
        }
        if (FAILED(target->EndDraw())) {
            resources.target.Reset();
            resources.brush.Reset();
        }
        {
            std::lock_guard lock(control->mutex);
            control->diagnostics.visible_ui_text = control->visible_ui_text;
        }
        ValidateRect(window, nullptr);
    } catch (...) {
    }
}

// Win32 capture 调用会同步分发 WM_CAPTURECHANGED，必须在释放 mutex 后调用。
void set_capture(SettingsControl& control, bool active) noexcept {
    const HWND window = control.window.load(std::memory_order_acquire);
    if (active) {
        {
            std::lock_guard lock(control.mutex);
            if (control.capture_active) return;
            control.capture_active = true;
            publish_locked(control);
        }
        if (window != nullptr) SetCapture(window);
        return;
    }
    if (window != nullptr && GetCapture() == window) {
        ReleaseCapture();
    }
    std::lock_guard lock(control.mutex);
    control.capture_active = false;
    publish_locked(control);
}

void drag_spacing(SettingsControl& control, LONG x) {
    RECT track{};
    {
        std::lock_guard lock(control.mutex);
        if (!control.drag_track) return;
        track = control.diagnostics.spacing_track_rect;
    }
    const double fraction = std::clamp(
        static_cast<double>(x - track.left) /
            static_cast<double>(track.right - track.left),
        0.0, 1.0);
    const int percent = -50 + static_cast<int>(std::lround(fraction * 50.0));
    apply_mutation(control,
        [percent](SettingsState& state) { state.han_spacing_percent = percent; },
        SettingsPage::appearance, std::nullopt, true);
}

std::wstring pick_resource_path(
    SettingsControl& control,
    bool folder,
    UiLanguage language) {
    bool previous_suppress_focus_loss = false;
    {
        std::lock_guard lock(control.mutex);
        previous_suppress_focus_loss = control.suppress_focus_loss;
        control.suppress_focus_loss = true;
    }
    struct FocusLossRestore {
        SettingsControl& control;
        bool previous;
        ~FocusLossRestore() {
            std::lock_guard lock(control.mutex);
            control.suppress_focus_loss = previous;
        }
    } focus_loss_restore{control, previous_suppress_focus_loss};
    std::function<std::wstring(bool folder)> test_pick_path;
    {
        std::lock_guard lock(ui_test_picker_mutex());
        test_pick_path = ui_test_picker_handler();
    }
    return test_pick_path
        ? test_pick_path(folder)
        : pick_windows_path(
            control.window.load(std::memory_order_acquire),
            folder,
            language);
}

void on_press(SettingsControl& control, LONG x, LONG y) {
    SettingsDiagnostics d;
    {
        std::lock_guard lock(control.mutex);
        d = control.diagnostics;
    }
    for (std::size_t slot = 0; slot < kNavPages.size(); ++slot) {
        const SettingsPage page = kNavPages[slot];
        if (hit(d.nav_rects[static_cast<std::size_t>(page)], x, y)) {
            select_page(control, page);
            return;
        }
    }
    if (hit(d.close_rect, x, y)) {
        request_window_close(&control, true);
        return;
    }
    if (hit(d.reset_all_rect, x, y)) {
        reset_all_state(control);
        return;
    }
    if (hit(d.reset_page_rect, x, y)) {
        reset_page_state(control, d.page);
        return;
    }
    if (d.page == SettingsPage::appearance) {
        if (hit(d.spacing_track_rect, x, y)) {
            {
                std::lock_guard lock(control.mutex);
                control.drag_track = true;
                publish_locked(control);
            }
            set_capture(control, true);
            const double fraction = std::clamp(
                static_cast<double>(x - d.spacing_track_rect.left) /
                    static_cast<double>(d.spacing_track_rect.right - d.spacing_track_rect.left),
                0.0, 1.0);
            const int percent = -50 + static_cast<int>(std::lround(fraction * 50.0));
            apply_mutation(control,
                [percent](SettingsState& state) { state.han_spacing_percent = percent; },
                SettingsPage::appearance, std::nullopt, true);
            return;
        }
        if (hit(d.preset_compact_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) { state.han_spacing_percent = -40; },
                SettingsPage::appearance, std::nullopt, true);
            return;
        }
        if (hit(d.preset_standard_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) { state.han_spacing_percent = 0; },
                SettingsPage::appearance, std::nullopt, true);
            return;
        }
        if (hit(d.ui_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) {
                    state.ui_language = next_language(state.ui_language);
                    state.ui_language_manual = true;
                },
                SettingsPage::appearance, std::nullopt, true);
            return;
        }
    } else if (d.page == SettingsPage::captions) {
        if (hit(d.lyrics_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) {
                    state.lyrics_mode = next_caption(state.lyrics_mode);
                    state.lyrics_mode_explicit = true;
                },
                SettingsPage::captions, PreviewChannel::lyrics, true);
            return;
        }
        if (hit(d.bottom_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) { state.bottom_caption_mode = next_caption(state.bottom_caption_mode); },
                SettingsPage::captions, PreviewChannel::bottom_caption, true);
            return;
        }
        if (hit(d.order_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) {
                    state.bilingual_order = state.bilingual_order == BilingualOrder::translation_first
                        ? BilingualOrder::original_first
                        : BilingualOrder::translation_first;
                },
                SettingsPage::captions, std::nullopt, true);
            return;
        }
        if (hit(d.missing_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) {
                    state.missing_translation_policy =
                        state.missing_translation_policy ==
                                MissingTranslationPolicy::fallback_original
                            ? MissingTranslationPolicy::hide
                            : MissingTranslationPolicy::fallback_original;
                },
                SettingsPage::captions, std::nullopt, true);
            return;
        }
        if (hit(d.police_selector_rect, x, y)) {
            apply_mutation(control,
                [](SettingsState& state) {
                    state.police_caption_mode = next_caption(state.police_caption_mode);
                },
                SettingsPage::captions, std::nullopt, true);
            return;
        }
    } else if (d.page == SettingsPage::languages) {
        // 资源服务未就绪时无法确认语言包是否可用：与公共 setter 一律不新选。
        // 已有的失联偏好仍保留在设置里（读取只做语法校验）。
        if (d.resources.availability != ResourceServiceAvailability::ready) {
            return;
        }
        const std::vector<std::string> installed =
            installed_subtitle_locales(d.resources);
        if (hit(d.global_subtitle_selector_rect, x, y)) {
            // 全局语言循环：自动 -> 已安装语言 -> 回到自动。
            if (!installed.empty()) {
                const std::string next = next_global_locale(d.state, installed);
                const bool manual = !next.empty();
                apply_mutation(control,
                    [next, manual](SettingsState& state) {
                        state.subtitle_language_manual = manual;
                        state.subtitle_language = manual ? next : std::string{};
                    },
                    SettingsPage::languages, std::nullopt, true);
            }
            return;
        }
        for (std::size_t index = 0; index < kCaptionChannels.size(); ++index) {
            if (!hit(d.channel_language_selector_rects[index], x, y)) {
                continue;
            }
            // 通道语言循环：继承全局 -> 已安装语言 -> 回到继承全局。
            if (!installed.empty()) {
                const std::string next =
                    next_channel_locale(d.state, index, installed);
                apply_mutation(control,
                    [index, next](SettingsState& state) {
                        state.channel_languages[index] = next;
                    },
                    SettingsPage::languages, std::nullopt, true);
            }
            return;
        }
    } else if (d.page == SettingsPage::resources) {
        if (hit(d.plugin_update_rect, x, y)) {
            if (d.plugin_update.state ==
                    SettingsDiagnostics::PluginUpdateState::update_available &&
                is_web_url(d.plugin_update.download_url)) {
                const bool opened = control.options.open_url
                    ? control.options.open_url(d.plugin_update.download_url)
                    : false;
                std::lock_guard lock(control.mutex);
                control.plugin_update_download_open_failed = !opened;
                control.plugin_update_download_opened = opened;
                publish_locked(control);
                const HWND window = control.window.load(std::memory_order_acquire);
                if (window != nullptr) InvalidateRect(window, nullptr, FALSE);
                return;
            }
            {
                std::lock_guard lock(control.mutex);
                control.plugin_update_download_open_failed = false;
                control.plugin_update_download_opened = false;
                publish_locked(control);
            }
            (void)try_check_plugin_update(control);
            return;
        }
        if (hit(d.startup_update_check_rect, x, y)) {
            apply_mutation(control,
                [enabled = !d.state.startup_update_check](SettingsState& state) {
                    state.startup_update_check = enabled;
                },
                SettingsPage::resources, std::nullopt, true);
            return;
        }
        const bool guidance_active = resource_guidance_active(
            d.resources,
            d.resource_guidance_deferred);
        for (std::size_t index = 0; index < 4; ++index) {
            if (!hit(d.resource_action_rects[index], x, y)) {
                continue;
            }
            const ResourceSnapshot resources = d.resources;
            if (!resource_actions_available(resources)) {
                return;
            }
            if (guidance_active) {
                if (index == 0) {
                    // 发行地址不是网页时拒绝进入在线流程：既不提交资源
                    // 请求，也不交给系统打开，沿用 #14 既有边界。
                    if (!is_web_url(resources.guidance.download_url)) {
                        {
                            std::lock_guard lock(control.mutex);
                            control.resource_guidance_status =
                                std::wstring(resource_ui_text(d.state.ui_language)
                                                 .download_refused);
                            control.resource_guidance_status_error = true;
                            publish_locked(control);
                        }
                        const HWND refused_window =
                            control.window.load(std::memory_order_acquire);
                        if (refused_window != nullptr) {
                            InvalidateRect(refused_window, nullptr, FALSE);
                        }
                        return;
                    }
                    // 下载官方资源：先取回发行目录，玩家才能看见并改选
                    // 完整语言包；已取回时下载当前选中的完整包。进入真实
                    // 在线服务流程，由资源服务完成下载、校验、安装与启用；
                    // 进度与失败原因通过资源快照回到本页。
                    const std::vector<ResourceRowRef> online_rows =
                        resource_rows(resources);
                    const UiResources* ui_state = ui_resources(control);
                    const ResourceListWindow online_window =
                        resource_list_window(
                            ui_state != nullptr
                                ? ui_state->resource_active_index
                                : 0,
                            online_rows.size());
                    const GuidanceOnlineAction online =
                        guidance_online_action(
                            resources,
                            online_action_for(
                                online_rows, online_window.active_index),
                            online_action_locale(
                                resources, online_rows,
                                online_window.active_index));
                    if (online.action == ResourceOnlineAction::fetch_catalog) {
                        (void)try_request_resource(
                            control,
                            ResourceRequest{
                                ResourceRequestKind::fetch_release_catalog,
                                L"", ""});
                        return;
                    }
                    if (online.action == ResourceOnlineAction::download_pack) {
                        (void)try_request_resource(
                            control,
                            ResourceRequest{ResourceRequestKind::download_release,
                                            L"", online.locale});
                    }
                    return;
                }
                if (index == 1 || index == 2) {
                    const std::wstring path = pick_resource_path(
                        control,
                        index == 1,
                        d.state.ui_language);
                    if (path.empty()) {
                        return;
                    }
                    const ResourceRequestKind kind = index == 1
                        ? ResourceRequestKind::select_directory
                        : ResourceRequestKind::import_archive;
                    (void)try_request_resource(
                        control, ResourceRequest{kind, path, ""});
                    return;
                }
                // 稍后设置：只跳过本会话，重启后仍会再次引导。
                {
                    std::lock_guard lock(control.mutex);
                    control.resource_guidance_deferred = true;
                    control.resource_guidance_status.clear();
                    control.resource_guidance_status_error = false;
                    publish_locked(control);
                }
                const HWND ui_window =
                    control.window.load(std::memory_order_acquire);
                if (ui_window != nullptr) {
                    InvalidateRect(ui_window, nullptr, FALSE);
                }
                return;
            }
            if (index == 0 || index == 1) {
                const ResourceSelection selection =
                    resource_selection(
                        resources, ui_resources(control)->resource_active_index);
                const bool update_mode =
                    resource_update_mode(selection, resources);
                if (update_mode) {
                    // 受管语言包已选中：前两个动作是检查更新与更新所选包。
                    if (index == 0) {
                        (void)try_request_resource(
                            control,
                            ResourceRequest{
                                ResourceRequestKind::check_updates,
                                L"", ""});
                        return;
                    }
                    (void)try_request_resource(
                        control,
                        ResourceRequest{
                            ResourceRequestKind::update_pack,
                            L"",
                            resources.packs[selection.pack_index].locale});
                    return;
                }
                const std::wstring path = pick_resource_path(
                    control,
                    index == 0,
                    d.state.ui_language);
                if (path.empty()) {
                    return;
                }
                const ResourceRequestKind kind = index == 0
                    ? ResourceRequestKind::select_directory
                    : ResourceRequestKind::import_archive;
                (void)try_request_resource(
                    control, ResourceRequest{kind, path, ""});
                return;
            }
            const std::vector<ResourceRowRef> rows = resource_rows(resources);
            const ResourceListWindow list_window = resource_list_window(
                ui_resources(control)->resource_active_index,
                rows.size());
            if (list_window.active_index >= rows.size()) {
                return;
            }
            const ResourceRowRef& row_ref = rows[list_window.active_index];
            if (row_ref.kind == ResourceRowKind::release_pack) {
                // 选中可下载完整包：从同一个入口启动下载。
                if (index != 2) {
                    return;
                }
                (void)try_request_resource(
                    control,
                    ResourceRequest{
                        ResourceRequestKind::download_release,
                        L"",
                        resources.release_packs[row_ref.index].locale});
                return;
            }
            if (row_ref.kind == ResourceRowKind::fetch_index) {
                // 发行索引尚未获取：这一行就是获取入口。
                if (index != 2) {
                    return;
                }
                (void)try_request_resource(
                    control,
                    ResourceRequest{ResourceRequestKind::fetch_release_catalog,
                                    L"", ""});
                return;
            }
            const ResourcePackSnapshot& pack =
                resources.packs[row_ref.index];
            const ResourceSelection selection =
                resource_selection(
                    resources, ui_resources(control)->resource_active_index);
            const bool update_mode =
                resource_update_mode(selection, resources);
            if (update_mode) {
                if (index == 2) {
                    // 重装导入：选择本地 ZIP 后重装受管语言包。
                    const std::wstring path = pick_resource_path(
                        control, false, d.state.ui_language);
                    if (path.empty()) {
                        return;
                    }
                    (void)try_request_resource(
                        control,
                        ResourceRequest{
                            ResourceRequestKind::reinstall_pack,
                            path, ""});
                    return;
                }
                if (index == 3) {
                    // 移除受管包：只动受管快照，外部目录不受影响。
                    (void)try_request_resource(
                        control,
                        ResourceRequest{
                            ResourceRequestKind::remove_pack,
                            pack.path, pack.locale});
                    return;
                }
            }
            if (index == 3 && !pack.external_readonly) {
                return;
            }
            const ResourceRequestKind kind = index == 3
                ? ResourceRequestKind::unlink_external
                : ResourceRequestKind::select_pack;
            (void)try_request_resource(
                control, ResourceRequest{kind, pack.path, pack.locale});
            return;
        }
        const std::vector<ResourceRowRef> list_rows =
            resource_rows(d.resources);
        // 引导卡片覆盖列表区域时，列表不再可选：点击不能改写当前选中的语言包行。
        const bool card_owns_list =
            resource_guidance_card_visible(d.resources) &&
            !resource_release_chooser_visible(d.resources);
        if (!card_owns_list &&
            hit(d.resource_list_rect, x, y) && !list_rows.empty()) {
            const ResourceListWindow list_window = resource_list_window(
                ui_resources(control)->resource_active_index,
                list_rows.size());
            const LONG row_y = y - d.resource_list_rect.top;
            if (row_y >= 0 && list_window.visible > 0) {
                const std::size_t row = static_cast<std::size_t>(row_y) /
                    static_cast<std::size_t>(kResourceRowHeight);
                if (row < list_window.visible) {
                    ui_resources(control)->resource_active_index =
                        list_window.first_row + row;
                }
            }
            const HWND ui_window = control.window.load(std::memory_order_acquire);
            if (ui_window != nullptr) {
                InvalidateRect(ui_window, nullptr, FALSE);
            }
        }
    } else if (d.page == SettingsPage::hotkeys) {
        if (hit(d.hotkey_reset_rect, x, y)) {
            (void)apply_hotkey_reset(control);
            return;
        }
        for (const auto action : kHotkeyActions) {
            const std::size_t index = static_cast<std::size_t>(action);
            if (hit(d.hotkey_clear_rects[index], x, y)) {
                (void)apply_hotkey_binding(
                    control, action, HotkeyBinding{});
                return;
            }
            if (hit(d.hotkey_bind_rects[index], x, y)) {
                if (!control.options.register_hotkey) {
                    return;
                }
                set_hotkey_capture_state(control, action, true);
                return;
            }
        }
    }
}

void scroll_resource_page(SettingsControl& control, int direction) noexcept {
    auto* ui = ui_resources(control);
    if (ui == nullptr || direction == 0) {
        return;
    }
    SettingsDiagnostics diagnostic;
    {
        std::lock_guard lock(control.mutex);
        diagnostic = control.diagnostics;
    }
    const std::size_t row_total =
        resource_rows(diagnostic.resources).size();
    if (diagnostic.page != SettingsPage::resources ||
        row_total <= kResourceVisibleRows ||
        (resource_guidance_card_visible(diagnostic.resources) &&
            !resource_release_chooser_visible(diagnostic.resources))) {
        return;
    }
    const ResourceListWindow list_window = resource_list_window(
        ui->resource_active_index,
        row_total);
    std::size_t next_index = ui->resource_active_index;
    if (direction < 0) {
        if (list_window.first_row + kResourceVisibleRows <
            row_total) {
            next_index = list_window.first_row + kResourceVisibleRows;
        }
    } else if (list_window.first_row >= kResourceVisibleRows) {
        next_index = list_window.first_row - kResourceVisibleRows;
    }
    if (next_index == ui->resource_active_index) {
        return;
    }
    ui->resource_active_index = next_index;
    const HWND window = control.window.load(std::memory_order_acquire);
    if (window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* control = reinterpret_cast<SettingsControl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        control = static_cast<SettingsControl*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(control));
        if (control != nullptr) {
            control->window.store(window, std::memory_order_release);
        }
        return TRUE;
    }
    if (control == nullptr) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        switch (message) {
            case WM_PAINT:
                paint_window(window);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_MOUSEMOVE:
                drag_spacing(*control, GET_X_LPARAM(lparam));
                return 0;
            case WM_LBUTTONDOWN:
                if (IsWindowVisible(window)) {
                    on_press(*control, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
                }
                return 0;
            case WM_MOUSEWHEEL:
                scroll_resource_page(*control, GET_WHEEL_DELTA_WPARAM(wparam));
                return 0;
            case WM_LBUTTONUP:
                set_capture(*control, false);
                {
                    std::lock_guard lock(control->mutex);
                    control->drag_track = false;
                    publish_locked(*control);
                }
                return 0;
            case WM_CAPTURECHANGED:
            {
                std::lock_guard lock(control->mutex);
                control->drag_track = false;
                control->capture_active = false;
                publish_locked(*control);
                return 0;
            }
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                bool open = false;
                SettingsPage page = SettingsPage::appearance;
                bool capturing = false;
                HotkeyAction capture_action = HotkeyAction::toggle_settings;
                {
                    std::lock_guard lock(control->mutex);
                    open = control->open;
                    page = control->page;
                    capturing = control->hotkey_capture_active;
                    capture_action = control->hotkey_capture_action;
                }
                if (!open) return 0;
                if (capturing) {
                    if (wparam == VK_ESCAPE) {
                        set_hotkey_capture_state(
                            *control, capture_action, false);
                        return 0;
                    }
                    const HotkeyBinding binding = capture_hotkey_binding(
                        wparam, lparam);
                    if (binding == HotkeyBinding{}) {
                        return 0;
                    }
                    (void)apply_hotkey_binding(
                        *control, capture_action, binding);
                    set_hotkey_capture_state(
                        *control, capture_action, false);
                    return 0;
                }
                if (message == WM_SYSKEYDOWN) {
                    return DefWindowProcW(window, message, wparam, lparam);
                }
                if (wparam == VK_ESCAPE) {
                    request_window_close(control, true);
                } else if (wparam == VK_TAB) {
                    std::size_t slot = 0;
                    for (std::size_t index = 0; index < kNavPages.size(); ++index) {
                        if (kNavPages[index] == page) {
                            slot = index;
                            break;
                        }
                    }
                    const SettingsPage next =
                        kNavPages[(slot + 1) % kNavPages.size()];
                    select_page(*control, next);
                }
                return 0;
            }
            case WM_ACTIVATE:
                if (LOWORD(wparam) == WA_INACTIVE) {
                    bool suppress = false;
                    {
                        std::lock_guard lock(control->mutex);
                        suppress = control->suppress_focus_loss;
                    }
                    if (suppress) {
                        return 0;
                    }
                    // 关闭进行中：抑制隐藏动作同步重入的失焦/失活消息提前提交关闭状态。
                    {
                        std::lock_guard lock(control->mutex);
                        control->suppress_focus_loss = true;
                    }
                    // ReleaseCapture/ShowWindow 会同步重入 window_proc，必须在控制锁之外调用。
                    if (GetCapture() == window) ReleaseCapture();
                    ShowWindow(window, SW_HIDE);
                    // 窗口真实隐藏后才提交关闭状态并发布，避免公开 open=false 早于 OS 隐藏。
                    {
                        std::lock_guard lock(control->mutex);
                        control->focused = false;
                        control->open = false;
                        control->drag_track = false;
                        control->capture_active = false;
                        control->hotkey_capture_active = false;
                        control->suppress_focus_loss = false;
                        publish_locked(*control);
                    }
                } else if (LOWORD(wparam) == WA_ACTIVE || LOWORD(wparam) == WA_CLICKACTIVE) {
                    GUITHREADINFO info{};
                    info.cbSize = sizeof(info);
                    const DWORD thread = GetWindowThreadProcessId(window, nullptr);
                    const bool local_focus = GetGUIThreadInfo(thread, &info) != FALSE &&
                        info.hwndActive == window && info.hwndFocus == window;
                    std::lock_guard lock(control->mutex);
                    control->focused = local_focus;
                    publish_locked(*control);
                }
                return 0;
            case WM_KILLFOCUS:
            {
                bool suppress = false;
                bool open = false;
                {
                    std::lock_guard lock(control->mutex);
                    suppress = control->suppress_focus_loss;
                    open = control->open;
                }
                if (suppress) {
                    return 0;
                }
                if (open) {
                    request_window_close(control, true);
                }
                return 0;
            }
            case kMessageOpen:
                request_window_open(control);
                return 0;
            case kMessageClose:
                request_window_close(control, true);
                return 0;
            case kMessageStop:
                if (control->options.register_hotkey) {
                    for (const auto action : kHotkeyActions) {
                        (void)unregister_hotkey_boundary(
                            window, hotkey_id_for(action));
                    }
                }
                request_window_close(control, false);
                DestroyWindow(window);
                PostQuitMessage(0);
                return 0;
            case kMessageHotkeySet:
            {
                const HotkeyAction action =
                    static_cast<HotkeyAction>(LOWORD(wparam));
                const HotkeyBinding binding{
                    static_cast<UINT>(LOWORD(lparam)),
                    static_cast<UINT>(HIWORD(lparam))};
                (void)apply_hotkey_binding(*control, action, binding);
                return 0;
            }
            case kMessageHotkeyCapture:
            {
                const HotkeyAction action =
                    static_cast<HotkeyAction>(LOWORD(wparam));
                if (HIWORD(wparam) != 0) {
                    set_hotkey_capture_state(*control, action, false);
                } else if (control->options.register_hotkey &&
                           is_hotkey_action(action)) {
                    set_hotkey_capture_state(*control, action, true);
                }
                return 0;
            }
            case kMessageHotkeyReset:
            {
                (void)apply_hotkey_reset(*control);
                return 0;
            }
            case kMessageHotkeySync:
                if (control->options.register_hotkey) {
                    sync_hotkey_registrations(*control);
                }
                return 0;
            case kMessageResourceUpdate:
            {
                bool pending = false;
                {
                    std::lock_guard lock(control->mutex);
                    pending = control->resource_update_pending;
                    control->resource_update_pending = false;
                }
                if (pending) {
                    if (IsWindowVisible(window)) {
                        InvalidateRect(window, nullptr, FALSE);
                    }
                }
                return 0;
            }
            case kMessagePluginUpdate:
            {
                bool pending = false;
                {
                    std::lock_guard lock(control->mutex);
                    pending = control->plugin_update_pending;
                    control->plugin_update_pending = false;
                }
                if (pending && IsWindowVisible(window)) {
                    InvalidateRect(window, nullptr, FALSE);
                }
                return 0;
            }
            case WM_HOTKEY:
            {
                const UINT id = static_cast<UINT>(wparam);
                if (id == kSettingsHotkeyId ||
                    (id >= kHotkeyIdBase &&
                     id < kHotkeyIdBase + kHotkeyActions.size())) {
                    const bool toggle_settings =
                        id == kSettingsHotkeyId ||
                        id == hotkey_id_for(HotkeyAction::toggle_settings);
                    bool open = false;
                    HotkeyAction action = HotkeyAction::toggle_settings;
                    HotkeyBinding binding{};
                    {
                        std::lock_guard lock(control->mutex);
                        open = control->open;
                        action = id == kSettingsHotkeyId
                            ? HotkeyAction::toggle_settings
                            : static_cast<HotkeyAction>(id - kHotkeyIdBase);
                        binding = control->state_snapshot.hotkeys[
                            static_cast<std::size_t>(action)];
                        const UINT expected_flags =
                            binding.modifiers & ~MOD_NOREPEAT;
                        if (binding == HotkeyBinding{} ||
                            static_cast<UINT>(LOWORD(lparam)) != expected_flags ||
                            static_cast<UINT>(HIWORD(lparam)) !=
                                binding.virtual_key) {
                            return 0;
                        }
                    }
                    if (toggle_settings) {
                        if (open) {
                            request_window_close(control, true);
                        } else {
                            request_window_open(control);
                        }
                    } else {
                        bool dispatched = false;
                        const auto& dispatch = control->options.dispatch_hotkey;
                        if (dispatch) {
                            try {
                                dispatched = dispatch(action);
                            } catch (...) {
                                dispatched = false;
                            }
                        }
                        if (!dispatched) {
                            publish_hotkey_unavailable(*control, action);
                        }
                    }
                }
                return 0;
            }
            case WM_CLOSE:
                request_window_close(control, true);
                return 0;
            case WM_DESTROY:
            {
                control->window.store(nullptr, std::memory_order_release);
                std::lock_guard lock(control->mutex);
                control->open = false;
                control->focused = false;
                control->drag_track = false;
                control->capture_active = false;
                control->hotkey_capture_active = false;
                publish_locked(*control);
                if (GetCapture() == window) {
                    ReleaseCapture();
                }
                return 0;
            }
            default:
                return DefWindowProcW(window, message, wparam, lparam);
        }
    } catch (...) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

}  // namespace

void configure_ui_test_picker(
    std::function<std::wstring(bool folder)> handler) noexcept {
    std::lock_guard lock(ui_test_picker_mutex());
    ui_test_picker_handler() = std::move(handler);
}

void layout_rects(SettingsControl& control) noexcept {
    // 默认尺寸对齐 demos/hud/settings.css 的 1920x1080 基准（按本机面板原点平移）。
    SettingsDiagnostics& d = control.diagnostics;
    d.panel_rect = RECT{
        static_cast<LONG>(kPanelX), static_cast<LONG>(kPanelY),
        static_cast<LONG>(kPanelX + kPanelWidth), static_cast<LONG>(kPanelY + kPanelHeight)};
    for (std::size_t slot = 0; slot < kNavPages.size(); ++slot) {
        const SettingsPage page = kNavPages[slot];
        const LONG top = static_cast<LONG>(kPanelY + 92.0 + slot * 44.0);
        d.nav_rects[static_cast<std::size_t>(page)] = RECT{
            static_cast<LONG>(kPanelX + 10.0), top,
            static_cast<LONG>(kPanelX + 141.0), top + 39};
    }
    d.close_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 58.0), static_cast<LONG>(kPanelY + 18.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 22.0), static_cast<LONG>(kPanelY + 52.0)};
    const LONG bind_left = static_cast<LONG>(kContentX + 320.0);
    const LONG clear_left = static_cast<LONG>(kContentX + kContentWidth - 104.0);
    const LONG clear_right = static_cast<LONG>(kContentX + kContentWidth - 16.0);
    for (std::size_t index = 0; index < kHotkeyActions.size(); ++index) {
        const LONG row_top = static_cast<LONG>(kPanelY + 174.0 + index * 46.0);
        d.hotkey_bind_rects[index] = RECT{
            bind_left, row_top, clear_left - 10, row_top + 32};
        d.hotkey_clear_rects[index] = RECT{
            clear_left, row_top, clear_right, row_top + 32};
    }
    d.hotkey_reset_rect = RECT{
        static_cast<LONG>(kContentX + 16.0), static_cast<LONG>(kPanelY + 502.0),
        static_cast<LONG>(kContentX + 230.0), static_cast<LONG>(kPanelY + 534.0)};

    // 外观页：间距卡(211..358) -> 预览块(368..480) -> 语言/分辨率卡(480..603)。
    d.spacing_card_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + 168.0),
        static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(kPanelY + 315.0)};
    d.spacing_track_rect = RECT{
        static_cast<LONG>(kContentX + 16.0), static_cast<LONG>(kPanelY + 232.0),
        static_cast<LONG>(kContentX + kContentWidth - 16.0), static_cast<LONG>(kPanelY + 236.0)};
    d.preset_compact_rect = RECT{
        static_cast<LONG>(kContentX + 16.0), static_cast<LONG>(kPanelY + 269.0),
        static_cast<LONG>(kContentX + 103.0), static_cast<LONG>(kPanelY + 298.0)};
    d.preset_standard_rect = RECT{
        static_cast<LONG>(kContentX + 111.0), static_cast<LONG>(kPanelY + 269.0),
        static_cast<LONG>(kContentX + 184.0), static_cast<LONG>(kPanelY + 298.0)};
    d.preview_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + 325.0),
        static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(kPanelY + 437.0)};
    d.preview_meta_rect = RECT{
        d.preview_rect.left + 17, d.preview_rect.top + 16,
        d.preview_rect.right - 17, d.preview_rect.top + 30};
    d.preview_dot_rect = RECT{
        d.preview_rect.left + 17, d.preview_rect.top + 22,
        d.preview_rect.left + 21, d.preview_rect.top + 26};
    d.language_card_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + 437.0),
        static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(kPanelY + 560.0)};
    d.captions_card_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + kCaptionsCardTop),
        static_cast<LONG>(kContentX + kContentWidth),
        static_cast<LONG>(kPanelY + kCaptionsCardBottom)};
    d.captions_preview_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + kCaptionsPreviewTop),
        static_cast<LONG>(kContentX + kContentWidth),
        static_cast<LONG>(kPanelY + kCaptionsPreviewTop + kCaptionsPreviewHeight)};
    d.ui_selector_rect = RECT{
        static_cast<LONG>(kContentX + kContentWidth - 150.0), static_cast<LONG>(kPanelY + 451.0),
        static_cast<LONG>(kContentX + kContentWidth - 18.0), static_cast<LONG>(kPanelY + 485.0)};

    // 字幕页：五行选项卡按固定行距排布，下方紧跟实时预览块。
    const auto captions_row_rect = [](double left_inset, std::size_t row) {
        const double top =
            kCaptionsRowTop + static_cast<double>(row) * kCaptionsRowPitch;
        return RECT{
            static_cast<LONG>(kContentX + kContentWidth - left_inset),
            static_cast<LONG>(kPanelY + top),
            static_cast<LONG>(kContentX + kContentWidth - 18.0),
            static_cast<LONG>(kPanelY + top + kCaptionsRowHeight)};
    };
    d.lyrics_selector_rect = captions_row_rect(150.0, 0);
    d.bottom_selector_rect = captions_row_rect(150.0, 1);
    d.order_selector_rect = captions_row_rect(170.0, 2);
    d.missing_selector_rect = captions_row_rect(190.0, 3);
    d.police_selector_rect = captions_row_rect(150.0, 4);

    // 字幕语言页：与字幕页同卡片、同行距的五行语言控件。
    d.languages_card_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + kLanguagesCardTop),
        static_cast<LONG>(kContentX + kContentWidth),
        static_cast<LONG>(kPanelY + kLanguagesCardBottom)};
    const auto language_row_rect = [](double left_inset, std::size_t row) {
        const double top =
            kLanguagesRowTop + static_cast<double>(row) * kLanguagesRowPitch;
        return RECT{
            static_cast<LONG>(kContentX + kContentWidth - left_inset),
            static_cast<LONG>(kPanelY + top),
            static_cast<LONG>(kContentX + kContentWidth - 18.0),
            static_cast<LONG>(kPanelY + top + kLanguagesRowHeight)};
    };
    d.global_subtitle_selector_rect = language_row_rect(kLanguagesRowLeftInset, 0);
    d.channel_language_selector_rects[0] = language_row_rect(kLanguagesRowLeftInset, 1);
    d.channel_language_selector_rects[1] = language_row_rect(kLanguagesRowLeftInset, 2);
    d.channel_language_selector_rects[2] = language_row_rect(kLanguagesRowLeftInset, 3);
    d.channel_language_selector_rects[3] = language_row_rect(kLanguagesRowLeftInset, 4);

    d.resource_list_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + 252.0),
        static_cast<LONG>(kContentX + kContentWidth),
        static_cast<LONG>(kPanelY + 252.0 + 5 * kResourceRowHeight)};
    const LONG action_width = (static_cast<LONG>(kContentWidth) - 10) / 2;
    const LONG action_top = static_cast<LONG>(kPanelY + 182.0);
    d.resource_action_rects[0] = RECT{
        static_cast<LONG>(kContentX), action_top,
        static_cast<LONG>(kContentX + action_width), action_top + 30};
    d.resource_action_rects[1] = RECT{
        static_cast<LONG>(kContentX + action_width + 10), action_top,
        static_cast<LONG>(kContentX + kContentWidth), action_top + 30};
    d.resource_action_rects[2] = RECT{
        static_cast<LONG>(kContentX), action_top + 40,
        static_cast<LONG>(kContentX + action_width), action_top + 70};
    d.resource_action_rects[3] = RECT{
        static_cast<LONG>(kContentX + action_width + 10), action_top + 40,
        static_cast<LONG>(kContentX + kContentWidth), action_top + 70};
    d.plugin_update_rect = RECT{
        static_cast<LONG>(kContentX + 310.0), static_cast<LONG>(kPanelY + 86.0),
        static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(kPanelY + 122.0)};
    d.startup_update_check_rect = RECT{
        static_cast<LONG>(kContentX), static_cast<LONG>(kPanelY + 155.0),
        static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(kPanelY + 177.0)};

    d.reset_page_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 248.0), static_cast<LONG>(kPanelY + kPanelHeight - 43.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 174.0), static_cast<LONG>(kPanelY + kPanelHeight - 14.0)};
    d.reset_all_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 166.0), static_cast<LONG>(kPanelY + kPanelHeight - 43.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 14.0), static_cast<LONG>(kPanelY + kPanelHeight - 14.0)};
    d.preview_meta_visible = true;
    d.preview_chinese_font_size = 21.0;
    d.preview_english_font_size = 10.0;
    d.preview_meta_font_size = 9.0;
}

bool create_settings_window(SettingsControl& control) {
    control.ui.reset(new UiResources{&control});
    auto* resources = static_cast<UiResources*>(control.ui.get());
    if (control.font == nullptr) {
        return false;
    }
    resources->ui_layouts = std::make_unique<TextLayoutCache>(*control.font, 512);
    layout_rects(control);
    HMODULE icon_module = nullptr;
    const bool icon_module_found = GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&settings_ui_thread),
        &icon_module) != FALSE &&
        icon_module != nullptr;
    const HICON module_icon = icon_module_found
        ? static_cast<HICON>(LoadImageW(
            icon_module,
            MAKEINTRESOURCEW(1),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXICON),
            GetSystemMetrics(SM_CYICON),
            LR_SHARED))
        : nullptr;
    const HICON module_small_icon = icon_module_found
        ? static_cast<HICON>(LoadImageW(
            icon_module,
            MAKEINTRESOURCEW(1),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),
            GetSystemMetrics(SM_CYSMICON),
            LR_SHARED))
        : nullptr;
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = kWindowClass;
    window_class.hIcon = module_icon != nullptr
        ? module_icon
        : LoadIconW(nullptr, IDI_APPLICATION);
    window_class.hIconSm = module_small_icon;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (RegisterClassExW(&window_class) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    const int screen_width = GetSystemMetrics(SM_CXSCREEN);
    const int screen_height = GetSystemMetrics(SM_CYSCREEN);
    const int width = std::clamp(screen_width, 820, 1600);
    const int height = std::clamp(screen_height, 720, 1000);
    const HWND window = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kWindowClass,
        L"LeonidaRadio Settings",
        WS_POPUP,
        0, 0, width, height,
        nullptr, nullptr, GetModuleHandleW(nullptr), &control);
    if (window == nullptr) {
        return false;
    }
    control.window.store(window, std::memory_order_release);
    // 透明像素直接由 D2D 画布提供，不能使用整窗 LWA_ALPHA；
    // 以颜色键让清屏透明区不显黑底，同时保留圆角/阴影的真实 alpha。
    SetLayeredWindowAttributes(window, RGB(0, 0, 0), 0, LWA_COLORKEY);
    control.diagnostics.running = true;
    return true;
}

DWORD WINAPI settings_ui_thread(void* parameter) noexcept {
    HMODULE module = nullptr;
    {
        std::unique_ptr<SettingsUiThreadStart> retained(
            static_cast<SettingsUiThreadStart*>(parameter));
        if (retained == nullptr) {
            return 0;
        }
        module = retained->module;
        std::shared_ptr<SettingsControl> owner = retained->control;
        if (owner != nullptr) {
            SettingsControl* control = owner.get();
            bool created = false;
            try {
                created = create_settings_window(*control);
                if (created) {
                    bool check_plugin_update = false;
                    {
                        std::lock_guard lock(control->mutex);
                        publish_locked(*control);
                        check_plugin_update =
                            control->state_snapshot.startup_update_check;
                    }
                    if (check_plugin_update) {
                        (void)try_check_plugin_update(*control);
                    }
                    if (control->ready_event != nullptr) {
                        SetEvent(control->ready_event);
                    }
                    MSG message{};
                    if (control->options.register_hotkey) {
                        (void)PostMessageW(
                            control->window.load(std::memory_order_acquire),
                            kMessageHotkeySync, 0, 0);
                    }
                    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                }
            } catch (...) {
                created = false;
            }
            {
                std::lock_guard lock(control->mutex);
                control->window.store(nullptr, std::memory_order_release);
                control->open = false;
                control->focused = false;
                control->capture_active = false;
                control->drag_track = false;
                control->diagnostics.running = false;
                control->diagnostics.hotkey_registered = false;
                publish_locked(*control);
            }
            if (control->ready_event != nullptr) {
                SetEvent(control->ready_event);
            }
        }
    }
    if (module != nullptr) {
        FreeLibraryAndExitThread(module, 0);
    }
    return 0;
}

void activate_settings_window(HWND window) noexcept {
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = GetWindowThreadProcessId(foreground, nullptr);
    const DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_thread != 0 && foreground_thread != current_thread) {
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(
        window, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(window);
    // Windows 的前台锁会阻止后台进程直接抢焦点；一次合成的 Alt 键切换可解除该锁，
    // 随后由真实 SetForegroundWindow 激活，不是伪造 focused 诊断。
    INPUT keyboard[4]{};
    for (int index = 0; index < 4; ++index) {
        keyboard[index].type = INPUT_KEYBOARD;
        keyboard[index].ki.wVk = VK_MENU;
        keyboard[index].ki.dwFlags = index == 0 ? 0 : KEYEVENTF_KEYUP;
    }
    keyboard[0].ki.dwFlags = 0;
    keyboard[1].ki.dwFlags = 0;
    keyboard[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keyboard[3].ki.dwFlags = KEYEVENTF_KEYUP;
    (void)SendInput(4, keyboard, sizeof(INPUT));
    SetForegroundWindow(window);
    SetFocus(window);
    if (attached) {
        AttachThreadInput(current_thread, foreground_thread, FALSE);
    }
}

void request_window_open(SettingsControl* control) noexcept {
    if (control == nullptr) {
        return;
    }
    const HWND window = control->window.load(std::memory_order_acquire);
    if (window == nullptr) {
        return;
    }
    {
        std::lock_guard lock(control->mutex);
        control->suppress_focus_loss = true;
        control->open = true;
        control->focused = false;
        control->page = SettingsPage::appearance;
        control->hotkey_capture_active = false;
        control->diagnostics.focused_control = "nav.0";
        layout_rects(*control);
        control->preview_channel = PreviewChannel::lyrics;
        refresh_preview(*control);
        publish_locked(*control);
    }
    // 真实取得前台与键盘焦点：弹出窗口不抢激活会让 Tab/Esc 无法工作。
    activate_settings_window(window);
    {
        std::lock_guard lock(control->mutex);
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        const DWORD thread = GetWindowThreadProcessId(window, nullptr);
        control->focused = GetGUIThreadInfo(thread, &info) != FALSE &&
            info.hwndActive == window && info.hwndFocus == window;
        control->suppress_focus_loss = false;
        publish_locked(*control);
    }
    InvalidateRect(window, nullptr, FALSE);
    UpdateWindow(window);
}

void request_window_close(SettingsControl* control, bool hidden) noexcept {
    if (control == nullptr) {
        return;
    }
    const HWND window = control->window.load(std::memory_order_acquire);
    bool suppression_applied = false;
    bool previous_suppress_focus_loss = false;
    if (hidden && window != nullptr) {
        {
            std::lock_guard lock(control->mutex);
            // 关闭进行中：抑制隐藏动作同步重入的失焦/失活消息提前提交关闭状态。
            // 与模态选择框共用同一保护位，因此必须保存前值并在提交时还原，
            // 不能在模态会话未结束时把前值 true 误清为 false。
            previous_suppress_focus_loss = control->suppress_focus_loss;
            control->suppress_focus_loss = true;
        }
        suppression_applied = true;
        // ReleaseCapture/ShowWindow 会同步重入 window_proc，必须在控制锁之外调用。
        if (GetCapture() == window) {
            ReleaseCapture();
        }
        ShowWindow(window, SW_HIDE);
    }
    {
        std::lock_guard lock(control->mutex);
        // 窗口真实隐藏后才提交关闭状态并发布，避免公开 open=false 早于 OS 隐藏。
        control->open = false;
        control->focused = false;
        control->drag_track = false;
        control->capture_active = false;
        control->hotkey_capture_active = false;
        control->page = SettingsPage::appearance;
        if (suppression_applied) {
            control->suppress_focus_loss = previous_suppress_focus_loss;
        }
        publish_locked(*control);
    }
}
}  // namespace leonidaradio::settings::detail
