#pragma once

#include "leonidaradio/settings/settings.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace leonidaradio::settings::detail {

struct ResourceUiText {
    std::array<std::wstring_view, 4> actions;
    std::array<std::wstring_view, 4> update_actions;
    std::array<std::wstring_view, 4> guidance_actions;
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
    std::wstring_view guidance_title;
    std::wstring_view guidance_body;
    std::wstring_view guidance_deferred_title;
    std::wstring_view guidance_deferred_body;
    std::wstring_view download_url_label;
    std::wstring_view download_opened;
    std::wstring_view download_failed;
    std::wstring_view plugin_download_opened;
    std::wstring_view plugin_download_failed;
    std::wstring_view download_progress;
    std::wstring_view download_stage_index;
    std::wstring_view download_stage_install;
    std::wstring_view download_retry;
    // 发行地址不是网页时拒绝进入在线流程的可见反馈。
    std::wstring_view download_refused;
    // 在线发行：获取可下载完整包、下载所选完整包与列表行文案。
    std::wstring_view download_fetch_action;
    std::wstring_view download_pack_action;
    std::wstring_view release_row_available;
    std::wstring_view release_row_fetch_title;
    std::wstring_view release_row_fetch_meta;
    std::wstring_view startup_update_check_label;
};

struct ResourceStatusTranslation {
    std::wstring_view producer;
    std::wstring_view simplified;
    std::wstring_view traditional;
    std::wstring_view english;
};

struct InvalidPathAffix {
    std::wstring_view simplified_prefix;
    std::wstring_view traditional_prefix;
    std::wstring_view english_prefix;
};

constexpr std::array<ResourceStatusTranslation, 64> kResourceStatusTranslations{{
    {L"已刷新语言包列表", L"已刷新语言包列表", L"已重新整理語言包清單",
        L"Language pack list refreshed"},
    {L"已关联并选择语言包", L"已关联并选择语言包", L"已關聯並選擇語言包",
        L"Language pack associated and selected"},
    {L"已导入并切换语言包", L"已导入并切换语言包", L"已匯入並切換語言包",
        L"Language pack imported and selected"},
    {L"已复用已验证快照并切换选择", L"已复用已验证快照并切换选择",
        L"已重用已驗證快照並切換選擇", L"Verified snapshot reused and selected"},
    {L"已切换语言包", L"已切换语言包", L"已切換語言包", L"Language pack selected"},
    {L"已解除外部目录关联（外部文件保持只读未改）",
        L"已解除外部目录关联（外部文件保持只读未改）",
        L"已解除外部目錄關聯（外部檔案保持唯讀未改）",
        L"External directory unlinked (external files left read-only)"},
    {L"initial refresh", L"初始刷新", L"初始重新整理", L"initial refresh"},
    {L"resource service is stopped", L"资源服务已停止", L"資源服務已停止",
        L"resource service is stopped"},
    {L"resource service is stopped; 未应用本次操作，已保留当前选择。",
        L"资源服务已停止；未应用本次操作，已保留当前选择。",
        L"資源服務已停止；未套用本次操作，已保留目前選擇。",
        L"resource service is stopped; the operation was not applied and the current selection was kept."},
    {L"资源服务发生未预期异常，已保留当前选择。", L"资源服务发生未预期异常，已保留当前选择。",
        L"資源服務發生未預期例外，已保留目前選擇。",
        L"The resource service encountered an unexpected error. The current selection was kept."},
    {L"资源服务管理器不可用，已保留当前选择。", L"资源服务管理器不可用，已保留当前选择。",
        L"資源服務管理員不可用，已保留目前選擇。",
        L"The resource service manager is unavailable. The current selection was kept."},
    {L"资源管理器初始化失败；未修改既有伴随状态，当前服务不可用。",
        L"资源管理器初始化失败；未修改既有伴随状态，当前服务不可用。",
        L"資源管理員初始化失敗；未修改既有伴隨狀態，目前服務不可用。",
        L"The resource manager failed to initialize; the companion state was left untouched and the service is unavailable."},
    {L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。",
        L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。",
        L"獨立 ExpectedIdentity 缺失，無法驗證已安裝語言包；請提供獨立身分來源。",
        L"Independent ExpectedIdentity is missing; installed language packs cannot be verified. Provide an independent identity source."},
    {L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。",
        L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。",
        L"獨立 ExpectedIdentity 缺失，無法驗證語言包；不從待驗證資料庫自填。",
        L"Independent ExpectedIdentity is missing; language packs cannot be verified and are not filled from the unverified database."},
    {L"companion_directory 不能为空；必须提供绝对伴随目录。",
        L"companion_directory 不能为空；必须提供绝对伴随目录。",
        L"companion_directory 不得為空；必須提供絕對伴隨目錄。",
        L"companion_directory cannot be empty; an absolute companion directory is required."},
    {L"companion_directory 必须是完整绝对目录路径，不能依赖 CWD。",
        L"companion_directory 必须是完整绝对目录路径，不能依赖 CWD。",
        L"companion_directory 必須是完整絕對目錄路徑，不能依賴 CWD。",
        L"companion_directory must be a complete absolute directory path and cannot depend on CWD."},
    {L"companion_directory 指向现有非目录文件，无法作为伴随目录。",
        L"companion_directory 指向现有非目录文件，无法作为伴随目录。",
        L"companion_directory 指向現有非目錄檔案，無法作為伴隨目錄。",
        L"companion_directory points to an existing non-directory file and cannot be used as a companion directory."},
    {L"manager state is invalid", L"资源管理器状态无效", L"資源管理員狀態無效",
        L"manager state is invalid"},
    {L"directory rejected: pack.json, SQLite identity or independent ExpectedIdentity failed",
        L"目录被拒绝：pack.json、SQLite 身份或独立 ExpectedIdentity 验证失败",
        L"目錄被拒絕：pack.json、SQLite 身分或獨立 ExpectedIdentity 驗證失敗",
        L"directory rejected: pack.json, SQLite identity or independent ExpectedIdentity failed"},
    {L"language pack is not associated", L"语言包未关联", L"語言包未關聯",
        L"language pack is not associated"},
    {L"language pack is incomplete or has rejected resources",
        L"语言包不完整或存在被拒绝资源", L"語言包不完整或存在被拒絕資源",
        L"language pack is incomplete or has rejected resources"},
    {L"subtitle query failed", L"字幕查询失败", L"字幕查詢失敗", L"subtitle query failed"},
    {L"companion state persistence failed", L"伴随状态保存失败", L"伴隨狀態儲存失敗",
        L"companion state persistence failed"},
    {L"unknown manager error", L"未知的资源管理器错误", L"未知的資源管理員錯誤",
        L"unknown manager error"},
    {L"invalid ZIP or managed resource root", L"无效的 ZIP 或受管理资源根",
        L"無效的 ZIP 或受管理資源根",
        L"invalid ZIP or managed resource root"},
    {L"official ZIP extraction failed", L"官方 ZIP 解压失败", L"官方 ZIP 解壓縮失敗",
        L"official ZIP extraction failed"},
    {L"pack.json is missing or invalid", L"pack.json 缺失或无效", L"pack.json 缺失或無效",
        L"pack.json is missing or invalid"},
    {L"SQLite metadata disagrees with manifest", L"SQLite 元数据与清单不一致",
        L"SQLite 中繼資料與清單不一致",
        L"SQLite metadata disagrees with manifest"},
    {L"language pack catalog rejected the snapshot",
        L"语言包目录清单拒绝了该快照", L"語言包目錄清單拒絕了該快照",
        L"language pack catalog rejected the snapshot"},
    {L"independent ExpectedIdentity is missing or mismatch",
        L"独立 ExpectedIdentity 缺失或不匹配", L"獨立 ExpectedIdentity 缺失或不匹配",
        L"independent ExpectedIdentity is missing or mismatch"},
    {L"existing snapshot failed verification", L"现有快照验证失败", L"現有快照驗證失敗",
        L"existing snapshot failed verification"},
    {L"managed snapshot installation failed", L"受管理快照安装失败", L"受管理快照安裝失敗",
        L"managed snapshot installation failed"},
    {L"staging cleanup failed", L"暂存清理失败", L"暫存清理失敗",
        L"staging cleanup failed"},
    {L"requested language pack path is not associated",
        L"请求的语言包路径未关联", L"請求的語言包路徑未關聯",
        L"requested language pack path is not associated"},
    {L"language pack path is required; locale alone is ambiguous",
        L"必须提供语言包路径；仅凭 locale 无法唯一确定",
        L"必須提供語言包路徑；僅憑 locale 無法唯一確定",
        L"language pack path is required; locale alone is ambiguous"},
    {L"目录路径为空；请选择语言包目录。", L"目录路径为空；请选择语言包目录。",
        L"目錄路徑為空；請選擇語言包目錄。",
        L"The directory path is empty; choose a language pack directory."},
    {L"ZIP 路径为空；请选择离线语言包。", L"ZIP 路径为空；请选择离线语言包。",
        L"ZIP 路徑為空；請選擇離線語言包。",
        L"The ZIP path is empty; choose an offline language pack."},
    {L"无法创建受管理资源根，已保留当前选择。", L"无法创建受管理资源根，已保留当前选择。",
        L"無法建立受管理資源根，已保留目前選擇。",
        L"Could not create the managed resource root. The current selection was kept."},
    {L"语言包不完整或存在被拒绝资源，不能选择。", L"语言包不完整或存在被拒绝资源，不能选择。",
        L"語言包不完整或存在被拒絕資源，不能選擇。",
        L"The language pack is incomplete or contains rejected resources and cannot be selected."},
    {L"该包位于伴随目录内，仅支持解除外部目录关联。", L"该包位于伴随目录内，仅支持解除外部目录关联。",
        L"該包位於伴隨目錄內，僅支援解除外部目錄關聯。",
        L"This pack is inside the companion directory; only external directory unlinking is supported."},
    {L"已下载并启用语言包", L"已下载并启用语言包", L"已下載並啟用語言包",
        L"Language pack downloaded and enabled"},
    {L"未确定首选语言，无法选择下载包。", L"未确定首选语言，无法选择下载包。",
       L"未確定偏好語言，無法選擇下載目標。",
       L"The preferred language is unknown, so no download target can be selected."},
    {L"发行索引读取失败。", L"发行索引读取失败。", L"發行索引讀取失敗。",
        L"The release index could not be read."},
    {L"发行索引解析失败。", L"发行索引解析失败。", L"發行索引解析失敗。",
        L"The release index could not be parsed."},
    {L"发行源未提供该语言包。", L"发行源未提供该语言包。", L"發行源未提供該語言包。",
        L"The release source does not offer this language pack."},
    {L"下载请求无效。", L"下载请求无效。", L"下載請求無效。",
        L"The download request is invalid."},
    {L"网络请求失败。", L"网络请求失败。", L"網路請求失敗。",
        L"The network request failed."},
    {L"发行源返回错误状态。", L"发行源返回错误状态。", L"發行源回傳錯誤狀態。",
        L"The release source returned an error status."},
    {L"下载文件写入失败。", L"下载文件写入失败。", L"下載檔案寫入失敗。",
        L"The download file could not be written."},
    {L"语言包校验失败。", L"语言包校验失败。", L"語言包驗證失敗。",
        L"The language pack failed verification."},
    {L"语言包大小校验失败。", L"语言包大小校验失败。", L"語言包大小驗證失敗。",
        L"The language pack size failed verification."},
    {L"字幕版本不兼容。", L"字幕版本不兼容。", L"字幕版本不相容。",
        L"The subtitle revision is incompatible."},
    {L"语言包安装失败。", L"语言包安装失败。", L"語言包安裝失敗。",
        L"The language pack could not be installed."},
    {L"下载已取消。", L"下载已取消。", L"下載已取消。",
        L"The download was cancelled."},
    {L"已有下载任务进行中。", L"已有下载任务进行中。", L"已有下載工作進行中。",
        L"A download is already running."},
    {L"下载过程中发生未预期异常。", L"下载过程中发生未预期异常。",
       L"下載過程中發生未預期例外。",
       L"The download ended with an unexpected error."},
    {L"下载任务创建失败。", L"下载任务创建失败。", L"下載工作建立失敗。",
        L"The download task could not be created."},
    {L"发行源身份校验失败。", L"发行源身份校验失败。", L"發行來源身分驗證失敗。",
        L"The release source failed the identity check."},
    {L"发行包身份校验失败。", L"发行包身份校验失败。", L"發行套件身分驗證失敗。",
        L"The release pack failed the identity check."},
    {L"语言包启用失败。", L"语言包启用失败。", L"語言包啟用失敗。",
        L"The language pack could not be enabled."},
    {L"发行索引尚未获取。", L"发行索引尚未获取。", L"發行索引尚未取得。",
        L"The release index has not been fetched yet."},
    {L"下载缓存目录不可用。", L"下载缓存目录不可用。", L"下載快取目錄不可用。",
        L"The download cache directory is not usable."},
    {L"资源服务管理器不可用，已保留当前选择。", L"资源服务管理器不可用，已保留当前选择。",
        L"資源服務管理器不可用，已保留目前選擇。",
        L"The resource service manager is unavailable; the current selection is kept."},
    {L"未知资源请求类型", L"未知资源请求类型", L"未知資源請求類型",
        L"unknown resource request kind"},
}};

constexpr std::size_t kInvalidPathPrefixCount = 3;

[[nodiscard]] constexpr std::wstring_view resource_status_translation(
    UiLanguage language,
    std::wstring_view message) noexcept {
    for (const auto& entry : kResourceStatusTranslations) {
        if (entry.producer == message) {
            return language == UiLanguage::english
                ? entry.english
                : (language == UiLanguage::traditional_chinese
                    ? entry.traditional
                    : entry.simplified);
        }
    }
    return {};
}

[[nodiscard]] std::wstring localized_service_message(
    UiLanguage language,
    std::wstring_view message);

[[nodiscard]] constexpr ResourceUiText resource_ui_text(
    UiLanguage language) noexcept {
    constexpr ResourceUiText simplified{
        .actions = {L"选择目录", L"导入 ZIP", L"选择包", L"解除外部关联"},
        .update_actions = {L"检查更新", L"更新所选包", L"重装导入", L"移除受管包"},
        .guidance_actions = {L"下载官方资源", L"选择目录", L"导入 ZIP", L"稍后设置"},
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
        .guidance_title = L"未找到可用的语言包",
        .guidance_body =
            L"下载官方 v1.4.2 资源包，或选择已有目录、导入离线 ZIP。",
        .guidance_deferred_title = L"本次会话已跳过资源设置",
        .guidance_deferred_body =
            L"重启后若仍缺少资源会再次引导；游戏可照常启动。",
        .download_url_label = L"下载地址",
        .download_opened = L"已打开下载页面。",
        .download_failed = L"无法打开下载页面，请手动访问下方地址。",
        .plugin_download_opened = L"已打开插件发行页。",
        .plugin_download_failed = L"无法打开插件发行页，请点击重试。",
        .download_progress = L"正在下载语言包…",
        .download_stage_index = L"正在获取发行索引…",
        .download_stage_install = L"正在校验并安装…",
        .download_retry = L"重试下载",
        .download_refused = L"官方发行地址无效，未开始下载。",
        .download_fetch_action = L"获取可下载完整包",
        .download_pack_action = L"下载所选完整包",
        .release_row_available = L"可下载",
        .release_row_fetch_title = L"在线发行索引",
        .release_row_fetch_meta = L"获取官方发行索引与可下载完整包",
        .startup_update_check_label = L"启动时检查插件与语言包更新",
    };
    constexpr ResourceUiText traditional{
        .actions = {L"選擇目錄", L"匯入 ZIP", L"選擇包", L"解除外部關聯"},
        .update_actions = {L"檢查更新", L"更新所選包", L"重裝匯入", L"移除受管包"},
        .guidance_actions = {L"下載官方資源", L"選擇目錄", L"匯入 ZIP", L"稍後設定"},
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
        .guidance_title = L"找不到可用的語言包",
        .guidance_body =
            L"下載官方 v1.4.2 資源包，或選擇既有目錄、匯入離線 ZIP。",
        .guidance_deferred_title = L"本次工作階段已略過資源設定",
        .guidance_deferred_body =
            L"重新啟動後若仍缺少資源會再次引導；遊戲可照常啟動。",
        .download_url_label = L"下載網址",
        .download_opened = L"已開啟下載頁面。",
        .download_failed = L"無法開啟下載頁面，請手動造訪下方網址。",
        .plugin_download_opened = L"已開啟外掛發行頁。",
        .plugin_download_failed = L"無法開啟外掛發行頁，請點擊重試。",
        .download_progress = L"正在下載語言包…",
        .download_stage_index = L"正在取得發行索引…",
        .download_stage_install = L"正在驗證並安裝…",
        .download_retry = L"重試下載",
        .download_refused = L"官方發行位址無效，未開始下載。",
        .download_fetch_action = L"取得可下載完整包",
        .download_pack_action = L"下載所選完整包",
        .release_row_available = L"可下載",
        .release_row_fetch_title = L"線上發行索引",
        .release_row_fetch_meta = L"取得官方發行索引與可下載完整包",
        .startup_update_check_label = L"啟動時檢查外掛與語言包更新",
    };
    constexpr ResourceUiText english{
        .actions = {L"Select folder", L"Import ZIP", L"Select pack", L"Unlink external"},
        .update_actions = {L"Check updates", L"Update pack", L"Reinstall ZIP", L"Remove managed"},
        .guidance_actions = {
            L"Download official pack",
            L"Select folder",
            L"Import ZIP",
            L"Set up later"},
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
        .guidance_title = L"No usable language pack found",
        .guidance_body =
            L"Download the official v1.4.2 pack, or choose an existing folder or import an offline ZIP.",
        .guidance_deferred_title = L"Resource setup skipped for this session",
        .guidance_deferred_body =
            L"After a restart the guidance returns if resources are still missing; the game can start as usual.",
        .download_url_label = L"Download page",
        .download_opened = L"Opened the download page.",
        .download_failed =
            L"Could not open the download page. Open the address below manually.",
        .plugin_download_opened = L"Opened the plugin release page.",
        .plugin_download_failed = L"Could not open the plugin release page. Click to retry.",
        .download_progress = L"Downloading language pack...",
        .download_stage_index = L"Fetching the release index...",
        .download_stage_install = L"Verifying and installing...",
        .download_retry = L"Retry download",
        .download_refused =
            L"The official release address is invalid; no download was started.",
        .download_fetch_action = L"Get downloadable packs",
        .download_pack_action = L"Download selected pack",
        .release_row_available = L"Available",
        .release_row_fetch_title = L"Online release index",
        .release_row_fetch_meta =
            L"Fetch the official release index and downloadable packs",
        .startup_update_check_label = L"Check for plugin and language pack updates at startup",
    };
    if (language == UiLanguage::english) {
        return english;
    }
    if (language == UiLanguage::traditional_chinese) {
        return traditional;
    }
    return simplified;
}

// 引导卡片是否可见：先排除仍然有效的已选语言包；否则只服务明确报告
// 缺库/失败时引导。失效占位可以留在 packs 中，不能再用 packs.empty 代替语义。
[[nodiscard]] constexpr bool resource_guidance_card_visible(
    const ResourceSnapshot& resources) noexcept {
    bool has_usable_selection = false;
    if (resources.selected_locale.has_value() &&
        !resources.selected_locale->empty()) {
        for (const ResourcePackSnapshot& pack : resources.packs) {
            if (pack.selected && !pack.locale.empty() &&
                !pack.path.empty() &&
                pack.locale == *resources.selected_locale) {
                has_usable_selection = true;
                break;
            }
        }
    }
    if (has_usable_selection) {
        return false;
    }
    if (resources.availability == ResourceServiceAvailability::failed) {
        return true;
    }
    if (resources.availability != ResourceServiceAvailability::ready ||
        !resources.discovery_completed) {
        return false;
    }
    return resources.discovery.stage == ResourceDiscoveryStage::missing ||
        resources.discovery.stage == ResourceDiscoveryStage::failed;
}

// 四项引导动作是否处于激活状态：本会话尚未选择“稍后设置”。
[[nodiscard]] constexpr bool resource_guidance_active(
    const ResourceSnapshot& resources,
    bool deferred) noexcept {
    return !deferred && resource_guidance_card_visible(resources);
}

// 在线发行选择区：缺库引导下已经取回发行目录且存在可下载完整包时，
// 列表区域交给发行包行，不再由引导卡片独占。失效占位行按 #14 保持
// 抑制，既不参与选择，也不与引导内容叠绘。
[[nodiscard]] constexpr bool resource_release_chooser_visible(
    const ResourceSnapshot& resources) noexcept {
    return resource_guidance_card_visible(resources) &&
        !resources.release_packs.empty();
}

[[nodiscard]] std::wstring resource_status_line(
    UiLanguage language,
    const ResourceSnapshot& resources);

// 下载状态行：阶段文案加已收字节百分比。阶段与百分比与界面语言无关，
// 失败原因使用可翻译的固定文案。
[[nodiscard]] std::wstring download_progress_line(
    UiLanguage language,
    const ResourceDownloadSnapshot& download);

}  // namespace leonidaradio::settings::detail
