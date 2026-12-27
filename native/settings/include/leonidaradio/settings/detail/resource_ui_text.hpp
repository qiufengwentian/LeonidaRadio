#pragma once

#include "leonidaradio/settings/settings.hpp"

#include <array>
#include <string>
#include <string_view>

namespace leonidaradio::settings::detail {

struct ResourceUiText {
    std::array<std::wstring_view, 4> actions;
    std::wstring_view resources_nav;
    std::wstring_view resources_description;
    std::wstring_view processing;
    std::wstring_view ready;
    std::wstring_view request_failed;
    std::wstring_view snapshot_failed;
    std::wstring_view unavailable;
    std::wstring_view empty_list;
    std::wstring_view coverage_label;
    std::wstring_view external_readonly;
    std::wstring_view folder_dialog_title;
    std::wstring_view archive_dialog_title;
    std::wstring_view zip_filter_label;
};

[[nodiscard]] constexpr ResourceUiText resource_ui_text(
    UiLanguage language) noexcept {
    constexpr ResourceUiText simplified{
        .actions = {L"选择目录", L"导入 ZIP", L"选择包", L"解除外部关联"},
        .resources_nav = L"资源管理",
        .resources_description = L"查看已安装语言包，选择目录或导入离线 ZIP。",
        .processing = L"正在处理资源请求…",
        .ready = L"资源服务已就绪",
        .request_failed = L"资源服务请求失败，已保留当前选择。",
        .snapshot_failed = L"资源快照读取失败。",
        .unavailable = L"资源服务尚未接入，请在资源管理后续接线完成后使用。",
        .empty_list = L"尚未安装语言包，请选择目录或导入离线 ZIP。",
        .coverage_label = L"覆盖",
        .external_readonly = L"外部只读",
        .folder_dialog_title = L"选择语言包目录",
        .archive_dialog_title = L"导入离线语言包",
        .zip_filter_label = L"ZIP 压缩包 (*.zip)",
    };
    constexpr ResourceUiText traditional{
        .actions = {L"選擇目錄", L"匯入 ZIP", L"選擇包", L"解除外部關聯"},
        .resources_nav = L"資源管理",
        .resources_description = L"檢視已安裝語言包，選擇目錄或匯入離線 ZIP。",
        .processing = L"正在處理資源請求…",
        .ready = L"資源服務已就緒",
        .request_failed = L"資源服務請求失敗，已保留目前選擇。",
        .snapshot_failed = L"資源快照讀取失敗。",
        .unavailable = L"資源服務尚未接入，請在資源管理後續接線完成後使用。",
        .empty_list = L"尚未安裝語言包，請選擇目錄或匯入離線 ZIP。",
        .coverage_label = L"覆蓋",
        .external_readonly = L"外部唯讀",
        .folder_dialog_title = L"選擇語言包目錄",
        .archive_dialog_title = L"匯入離線語言包",
        .zip_filter_label = L"ZIP 壓縮檔 (*.zip)",
    };
    constexpr ResourceUiText english{
        .actions = {L"Select folder", L"Import ZIP", L"Select pack", L"Unlink external"},
        .resources_nav = L"Resources",
        .resources_description =
            L"Inspect installed language packs, choose a directory, or import an offline ZIP.",
        .processing = L"Processing resource request...",
        .ready = L"Resource service ready",
        .request_failed =
            L"Resource request failed. The installed packs and current selection were kept.",
        .snapshot_failed = L"Could not read the resource snapshot.",
        .unavailable =
            L"The resource service is not connected yet. Use it after resource management is wired.",
        .empty_list =
            L"No language packs installed. Choose a directory or import an offline ZIP.",
        .coverage_label = L"Coverage",
        .external_readonly = L"External read-only",
        .folder_dialog_title = L"Select language pack folder",
        .archive_dialog_title = L"Import offline language pack",
        .zip_filter_label = L"ZIP archives (*.zip)",
    };
    if (language == UiLanguage::english) {
        return english;
    }
    if (language == UiLanguage::traditional_chinese) {
        return traditional;
    }
    return simplified;
}

[[nodiscard]] std::wstring resource_status_line(
    UiLanguage language,
    const ResourceSnapshot& resources);

}  // namespace leonidaradio::settings::detail
