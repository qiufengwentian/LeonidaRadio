#include "language_resource_service.hpp"

#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/pack_download.hpp"
#include "leonidaradio/resources/release_catalog.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

bool is_strict_absolute(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }
#ifdef _WIN32
    // 拒绝 "C:relative" 与 "\relative" 这类在 Windows 上仍受当前盘/CWD
    // 影响的路径；只接受带根名与根目录的完整绝对路径（含 UNC）。
    return path.is_absolute() && path.has_root_name() && path.has_root_directory();
#else
    return path.is_absolute();
#endif
}

std::filesystem::path normalize_absolute_path(const std::filesystem::path& path) {
    if (!is_strict_absolute(path)) {
        return {};
    }
    const std::filesystem::path normalized = path.lexically_normal();
    if (normalized == normalized.root_path()) {
        return {};
    }
    std::error_code error;
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(normalized, error);
    if (error) {
        return normalized;
    }
    return canonical.lexically_normal();
}

bool validate_companion_path(
    const std::filesystem::path& input,
    std::filesystem::path& normalized,
    std::wstring& error) {
    if (input.empty()) {
        error = L"companion_directory 不能为空；必须提供绝对伴随目录。";
        return false;
    }
    normalized = normalize_absolute_path(input);
    if (normalized.empty()) {
        error = L"companion_directory 必须是完整绝对目录路径，不能依赖 CWD。";
        return false;
    }
    std::error_code status_error;
    const std::filesystem::file_status status =
        std::filesystem::status(
            leonidaradio::resources::extended_path(normalized), status_error);
    if (!status_error && std::filesystem::exists(status) &&
        !std::filesystem::is_directory(status)) {
        normalized.clear();
        error = L"companion_directory 指向现有非目录文件，无法作为伴随目录。";
        return false;
    }
    return true;
}

std::wstring widen_path(const std::filesystem::path& path) {
    const std::wstring text =
        leonidaradio::resources::plain_path(path).wstring();
    std::wstring result;
    result.reserve(text.size());
    for (const wchar_t ch : text) {
        result.push_back(ch == L'/' ? L'\\' : ch);
    }
    return result;
}

std::wstring widen_ascii(const std::string& text) {
    return std::wstring(text.begin(), text.end());
}

std::wstring format_coverage(const leonidaradio::resources::ManagedPack& pack) {
    std::wstring text = L"cues ";
    text += std::to_wstring(pack.translated_cues);
    text += L"/";
    text += std::to_wstring(pack.total_cues);
    if (pack.untranslated_cues != 0) {
        text += L" (missing ";
        text += std::to_wstring(pack.untranslated_cues);
        text += L")";
    }
    if (!pack.rejected_resources.empty()) {
        text += L"; rejected ";
        text += std::to_wstring(pack.rejected_resources.size());
    }
    return text;
}

std::wstring action_name(leonidaradio::settings::ResourceRequestKind kind) {
    using leonidaradio::settings::ResourceRequestKind;
    switch (kind) {
        case ResourceRequestKind::refresh: return L"refresh";
        case ResourceRequestKind::select_directory: return L"select_directory";
        case ResourceRequestKind::import_archive: return L"import_archive";
        case ResourceRequestKind::select_pack: return L"select_pack";
        case ResourceRequestKind::unlink_external: return L"unlink_external";
        case ResourceRequestKind::fetch_release_catalog:
            return L"fetch_release_catalog";
        case ResourceRequestKind::download_release: return L"download_release";
        case ResourceRequestKind::check_updates: return L"check_updates";
        case ResourceRequestKind::update_pack: return L"update_pack";
        case ResourceRequestKind::reinstall_pack: return L"reinstall_pack";
        case ResourceRequestKind::remove_pack: return L"remove_pack";
    }
    return L"unknown";
}

std::wstring manager_error_detail(leonidaradio::resources::ManagerError error) {
    using leonidaradio::resources::ManagerError;
    switch (error) {
        case ManagerError::none: return L"";
        case ManagerError::invalid_state: return L"manager state is invalid";
        case ManagerError::association_rejected:
            return L"directory rejected: pack.json, SQLite identity or independent ExpectedIdentity failed";
        case ManagerError::pack_not_found: return L"language pack is not associated";
        case ManagerError::pack_incomplete: return L"language pack is incomplete or has rejected resources";
        case ManagerError::query_failed: return L"subtitle query failed";
        case ManagerError::persistence_failed: return L"companion state persistence failed";
    }
    return L"unknown manager error";
}

std::wstring discover_status_message(
    bool has_usable_library) {
    if (has_usable_library) {
        return L"初次发现完成";
    }
    return L"未发现可用语言包，可选择下载、选择目录、离线导入或稍后设置";
}

std::wstring import_error_detail(leonidaradio::resources::OfflinePackImportError error,
                                 const std::string& detail) {
    using leonidaradio::resources::OfflinePackImportError;
    std::wstring text;
    switch (error) {
        case OfflinePackImportError::none: return L"";
        case OfflinePackImportError::invalid_input: text = L"invalid ZIP or managed resource root"; break;
        case OfflinePackImportError::archive_failed: text = L"official ZIP extraction failed"; break;
        case OfflinePackImportError::invalid_manifest: text = L"pack.json is missing or invalid"; break;
        case OfflinePackImportError::metadata_mismatch: text = L"SQLite metadata disagrees with manifest"; break;
        case OfflinePackImportError::version_mismatch:
            text = L"subtitle revision is incompatible with the required version"; break;
        case OfflinePackImportError::catalog_rejected: text = L"language pack catalog rejected the snapshot"; break;
        case OfflinePackImportError::identity_unavailable:
            text = L"independent ExpectedIdentity is missing or mismatch"; break;
        case OfflinePackImportError::snapshot_exists: text = L"existing snapshot failed verification"; break;
        case OfflinePackImportError::install_failed: text = L"managed snapshot installation failed"; break;
        case OfflinePackImportError::cleanup_failed: text = L"staging cleanup failed"; break;
    }
    if (!detail.empty()) {
        text += L": ";
        text += std::wstring(detail.begin(), detail.end());
    }
    return text;
}

constexpr std::size_t kMaxStatusLength = 512;

constexpr std::wstring_view kOfficialV142ReleaseUrl =
    L"https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.4.2";

// 官方仓库发行索引：与发行页同源，声明发行标签与每个语言的完整包地址、
// 字节数与 SHA-256。下载只信任经来源身份核验的索引声明的校验值。
constexpr std::string_view kOfficialIndexUrl =
    "https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/"
    "releases/latest/download/index.json";

// 官方发行源身份：固定官方仓库；标签与完整包地址前缀由索引声明，仍须
// 与同一官方仓库的 HTTPS 发行路径一致，否则拒绝该索引，不做静默降级。
constexpr std::string_view kOfficialV142Repository =
    "liusihang/GTAVI-LocalizationPlus-Translations";
constexpr std::string_view kOfficialV142BundlePrefix =
    "https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/"
    "releases/download/";

// 进度发布节流：中间进度最多每 100 毫秒汇报一次，传输结束一定再汇报
// 一次。避免大文件传输把唤醒频率放大到每个网络块，同时保证进度可见。
constexpr ULONGLONG kDownloadProgressIntervalMs = 100;

constexpr std::size_t kMaxDiscoveryCandidates = 256;
constexpr std::size_t kMaxDiscoveryVisits = 512;

enum class ServiceLifecycle : std::uint8_t {
    open,
    active,
    committing,
    stopped,
};

std::wstring widen_error_message(const std::error_code& error) {
    const std::string message = error.message();
#ifdef _WIN32
    if (!message.empty()) {
        const int size = MultiByteToWideChar(
            CP_ACP, 0, message.data(), static_cast<int>(message.size()),
            nullptr, 0);
        if (size > 0) {
            std::wstring widened(static_cast<std::size_t>(size), L'\0');
            if (MultiByteToWideChar(
                    CP_ACP, 0, message.data(),
                    static_cast<int>(message.size()), widened.data(), size) >
                0) {
                return widened;
            }
        }
    }
#endif
    return std::wstring(message.begin(), message.end());
}

void record_discovery_error(
    const std::error_code& error,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery) {
    if (!error ||
        error == std::make_error_condition(std::errc::no_such_file_or_directory)) {
        return;
    }
    ++discovery.errors_ignored;
    discovery.last_error = widen_error_message(error);
}

void record_discovery_manager_error(
    leonidaradio::resources::ManagerError error,
    const std::wstring& action,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery) {
    ++discovery.errors_ignored;
    if (!discovery.last_error.empty()) {
        return;
    }
    discovery.last_error = action + L"：" +
                           manager_error_detail(error);
}

bool is_valid_locale_name(const std::string& name) {
    if (name.empty() || name.size() > 32 || name == "." || name == "..") {
        return false;
    }
    for (const char character : name) {
        const bool allowed =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool is_hex64(const std::string& value) {
    if (value.size() != 64) {
        return false;
    }
    for (const char character : value) {
        const bool hex =
            (character >= '0' && character <= '9') ||
            (character >= 'a' && character <= 'f') ||
            (character >= 'A' && character <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

enum class DiscoveryPathKind {
    missing,
    directory,
    other,
    blocked,
};

DiscoveryPathKind inspect_discovery_path(
    const std::filesystem::path& path,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery) {
    const std::filesystem::path extended =
        leonidaradio::resources::extended_path(path);
    std::error_code error;
    const std::filesystem::file_status status =
        std::filesystem::symlink_status(extended, error);
    if (error) {
        if (error ==
            std::make_error_condition(std::errc::no_such_file_or_directory)) {
            return DiscoveryPathKind::missing;
        }
        record_discovery_error(error, discovery);
        return DiscoveryPathKind::blocked;
    }
    if (std::filesystem::is_symlink(status)) {
        ++discovery.links_skipped;
        return DiscoveryPathKind::blocked;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(extended.wstring().c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD last_error = GetLastError();
        if (last_error != ERROR_FILE_NOT_FOUND &&
            last_error != ERROR_PATH_NOT_FOUND) {
            record_discovery_error(
                std::error_code(static_cast<int>(last_error),
                                std::system_category()),
                discovery);
        }
        return DiscoveryPathKind::blocked;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        ++discovery.links_skipped;
        return DiscoveryPathKind::blocked;
    }
#endif
    if (std::filesystem::is_directory(status)) {
        return DiscoveryPathKind::directory;
    }
    return DiscoveryPathKind::other;
}

std::filesystem::path preferred_discovery_path(
    const std::filesystem::path& path) {
    std::filesystem::path normalized = path;
    normalized.make_preferred();
    return normalized;
}

std::vector<std::filesystem::path> bounded_discovery_candidates(
    const std::filesystem::path& companion_directory,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery,
    std::size_t& visits,
    const std::atomic<ServiceLifecycle>& lifecycle) {
    std::vector<std::filesystem::path> candidates;
    const auto budget_exhausted = [&]() noexcept {
        return lifecycle.load(std::memory_order_acquire) ==
                   ServiceLifecycle::stopped ||
               candidates.size() >= kMaxDiscoveryCandidates ||
               visits >= kMaxDiscoveryVisits;
    };
    const auto append_candidate =
        [&](const std::filesystem::path& item) {
            candidates.push_back(preferred_discovery_path(item));
        };

    const std::filesystem::path resources = companion_directory / L"resources";
    if (!budget_exhausted() &&
        inspect_discovery_path(resources, discovery) ==
            DiscoveryPathKind::directory) {
        std::error_code error;
        for (std::filesystem::directory_iterator iterator(
                 leonidaradio::resources::extended_path(resources), error),
             end;
             !error && iterator != end && !budget_exhausted();
             iterator.increment(error)) {
            ++visits;
            const std::filesystem::path item = iterator->path();
            if (budget_exhausted()) {
                continue;
            }
            const std::string name = item.filename().string();
            if (name == "languages") {
                continue;
            }
            if (is_valid_locale_name(name) &&
                inspect_discovery_path(item, discovery) ==
                    DiscoveryPathKind::directory) {
                append_candidate(item);
            }
        }
        if (error) {
            record_discovery_error(error, discovery);
        }
    }

    if (budget_exhausted()) {
        return candidates;
    }
    const std::filesystem::path languages = resources / L"languages";
    if (inspect_discovery_path(languages, discovery) !=
        DiscoveryPathKind::directory) {
        return candidates;
    }
    if (budget_exhausted()) {
        return candidates;
    }
    const std::filesystem::path snapshots =
        languages / L"snapshots";
    if (inspect_discovery_path(snapshots, discovery) !=
        DiscoveryPathKind::directory) {
        return candidates;
    }
    if (budget_exhausted()) {
        return candidates;
    }

    std::error_code error;
    for (std::filesystem::directory_iterator archive_iterator(
             leonidaradio::resources::extended_path(snapshots), error),
         end;
         !error && archive_iterator != end && !budget_exhausted();
         archive_iterator.increment(error)) {
        ++visits;
        const std::filesystem::path archive = archive_iterator->path();
        if (budget_exhausted() ||
            !is_hex64(archive.filename().string()) ||
            inspect_discovery_path(archive, discovery) !=
                DiscoveryPathKind::directory) {
            continue;
        }

        std::error_code locale_error;
        for (std::filesystem::directory_iterator locale_iterator(
                 leonidaradio::resources::extended_path(archive),
                 locale_error),
             locale_end;
             !locale_error && locale_iterator != locale_end &&
             !budget_exhausted();
             locale_iterator.increment(locale_error)) {
            ++visits;
            const std::filesystem::path item = locale_iterator->path();
            if (budget_exhausted()) {
                continue;
            }
            const std::string locale = item.filename().string();
            if (is_valid_locale_name(locale) &&
                inspect_discovery_path(item, discovery) ==
                    DiscoveryPathKind::directory) {
                append_candidate(item);
            }
        }
        if (locale_error) {
            record_discovery_error(locale_error, discovery);
        }
        if (budget_exhausted()) {
            break;
        }
    }
    if (error) {
        record_discovery_error(error, discovery);
    }
    return candidates;
}

std::wstring truncate_status(std::wstring text) {
    if (text.size() > kMaxStatusLength) {
        text.resize(kMaxStatusLength);
    }
    return text;
}

}  // namespace

namespace leonidaradio::runtime {

struct LanguageResourceService::Impl {
    struct Outcome {
        bool success = false;
        std::wstring status;
        std::wstring error;
    };

    struct ObserverState {
        std::function<void()> wake;
    };

    LanguageResourceServiceOptions options;
    std::filesystem::path companion_directory;
    std::filesystem::path managed_resources_root;
    bool identity_available = false;
    std::wstring configuration_error;
    std::mutex operation_mutex;
    mutable std::mutex state_mutex;
    mutable std::mutex observer_mutex;
    std::atomic<ServiceLifecycle> lifecycle{ServiceLifecycle::open};
    std::optional<resources::LanguagePackManager> manager;
    settings::ResourceSnapshot published;
    std::weak_ptr<ObserverState> observer;
    std::thread discovery_worker;
    std::thread startup_check_worker;
    // 在线下载在服务自己的后台线程执行：设置侧只通过观察者唤醒读取
    // 阶段与字节数，不阻塞 UI 线程，也不把唤醒退化成轮询。
    std::thread download_worker;
    std::atomic<bool> download_active{false};
    std::atomic<bool> download_cancelled{false};
    // 已核验的发行索引：只在当前服务实例内复用，不落盘为可信来源。
    std::optional<resources::ReleaseCatalog> release_catalog;

    Impl(LanguageResourceServiceOptions input)
        : options(std::move(input)),
          identity_available(!options.expected_by_resource.empty()) {
        const bool companion_ok = validate_companion_path(
            options.companion_directory, companion_directory, configuration_error);
        if (companion_ok) {
            managed_resources_root = companion_directory / L"resources";
        }
        if (companion_ok && identity_available) {
            try {
                manager.emplace(companion_directory, options.expected_by_resource);
                const resources::ManagerSnapshot ignored = manager->snapshot();
                (void)ignored;
            } catch (...) {
                manager.reset();
                configuration_error =
                    L"资源管理器初始化失败；未修改既有伴随状态，当前服务不可用。";
            }
        }
        // 构造期就装配一次已持久化的包列表与当前选择，后续 request 只做增量刷新。
        published = build_snapshot(initial_status_message());
        published.guidance = guidance_snapshot();
        if (!configuration_error.empty() || !manager.has_value()) {
            published.discovery.stage = settings::ResourceDiscoveryStage::failed;
            published.discovery.last_error = configuration_error;
            published.discovery_completed = true;
        } else {
            try {
                discovery_worker = std::thread([this]() { run_discovery(); });
            } catch (...) {
                published.discovery.stage = settings::ResourceDiscoveryStage::failed;
                published.discovery.last_error = L"后台发现线程创建失败";
                published.discovery_completed = true;
            }
            if (options.startup_update_check) {
                try {
                    startup_check_worker = std::thread([this]() {
                        run_startup_update_check();
                    });
                } catch (...) {
                }
            }
        }
    }

    ~Impl() noexcept {
        request_stop();
        if (discovery_worker.joinable()) {
            discovery_worker.join();
        }
        if (startup_check_worker.joinable()) {
            startup_check_worker.join();
        }
        if (download_worker.joinable()) {
            download_worker.join();
        }
    }

    static settings::ResourceGuidanceSnapshot guidance_snapshot() {
        settings::ResourceGuidanceSnapshot guidance;
        guidance.download_url = std::wstring(kOfficialV142ReleaseUrl);
        guidance.allow_select_directory = true;
        guidance.allow_offline_import = true;
        guidance.allow_later = true;
        return guidance;
    }

    static const settings::ResourcePackSnapshot* selected_pack_snapshot(
        const settings::ResourceSnapshot& snapshot) {
        for (const settings::ResourcePackSnapshot& pack : snapshot.packs) {
            if (pack.selected) {
                return &pack;
            }
        }
        return nullptr;
    }

    static bool same_snapshot_path(const std::wstring& left,
                                   const std::wstring& right) {
        const std::filesystem::path normalized_left =
            normalize_absolute_path(left);
        const std::filesystem::path normalized_right =
            normalize_absolute_path(right);
        return !normalized_left.empty() && normalized_left == normalized_right;
    }

    static void preserve_previous_selection(
        settings::ResourceSnapshot& next,
        const settings::ResourceSnapshot& previous) {
        if (next.selected_locale.has_value()) {
            return;
        }
        const settings::ResourcePackSnapshot* selected =
            selected_pack_snapshot(previous);
        if (selected == nullptr) {
            return;
        }
        const settings::ResourcePackSnapshot preserved = *selected;
        const auto existing = std::find_if(
            next.packs.begin(), next.packs.end(),
            [&](const settings::ResourcePackSnapshot& pack) {
                return same_snapshot_path(pack.path, preserved.path);
            });
        settings::ResourcePackSnapshot placeholder = preserved;
        placeholder.selectable = false;
        if (existing != next.packs.end()) {
            *existing = std::move(placeholder);
        } else {
            next.packs.push_back(std::move(placeholder));
        }
        next.selected_locale = preserved.locale;
    }

    void merge_discovery_into_published(
        settings::ResourceDiscoverySnapshot discovery,
        const std::wstring& status) {
        settings::ResourceSnapshot next = build_snapshot(status);
        {
            std::lock_guard guard(state_mutex);
            preserve_previous_selection(next, published);
            published.availability = next.availability;
            published.packs = std::move(next.packs);
            published.selected_locale = std::move(next.selected_locale);
            published.status_message = next.status_message;
            published.discovery = std::move(discovery);
            published.discovery_completed = true;
            published.guidance = guidance_snapshot();
        }
    }

    void notify_observer() noexcept {
        try {
            std::shared_ptr<ObserverState> registered;
            {
                std::lock_guard guard(observer_mutex);
                registered = observer.lock();
            }
            if (registered != nullptr && registered->wake &&
                !is_stopped()) {
                // observer 锁已释放；局部强引用保证回调存续到本次调用返回。
                registered->wake();
            }
        } catch (...) {
        }
    }

    [[nodiscard]] settings::ResourceObserverLease observe(
        std::function<void()> wake,
        hud::detail::PortModulePin module_pin) noexcept {
        try {
            if (!wake) {
                return {};
            }
            const std::shared_ptr<ObserverState> state =
                std::make_shared<ObserverState>(ObserverState{std::move(wake)});
            {
                std::lock_guard guard(observer_mutex);
                if (is_stopped()) {
                    return {};
                }
                observer = state;
            }

            // 租约持有回调和模块 pin；service 只留弱引用，停止时无需等待回调。
            settings::ResourceObserverLease lease(
                std::move(module_pin), state);

            bool completed = false;
            {
                std::lock_guard guard(state_mutex);
                completed = published.discovery_completed;
            }
            if (completed && !is_stopped()) {
                notify_observer();
            }
            return lease;
        } catch (...) {
            return {};
        }
    }

    struct ReleaseOutcome {
        bool success = false;
        bool check_only = false;
        std::wstring reason;
        std::wstring detail;
        std::wstring status;
    };

    // 发行源：默认官方仓库最新发行；受控源通过服务选项注入同样的四个字段。
    struct SourceView {
        std::string index_url;
        std::string repository;
        std::string release_tag;
        std::string bundle_url_prefix;
        bool official_default = true;
    };

    SourceView release_source() const {
        SourceView source;
        source.index_url = options.release_source.index_url.empty()
            ? std::string(kOfficialIndexUrl)
            : options.release_source.index_url;
        source.repository = options.release_source.repository.empty()
            ? std::string(kOfficialV142Repository)
            : options.release_source.repository;
        source.release_tag = options.release_source.release_tag.empty()
            ? std::string{}
            : options.release_source.release_tag;
        source.bundle_url_prefix =
            options.release_source.bundle_url_prefix.empty()
                ? std::string(kOfficialV142BundlePrefix)
                : options.release_source.bundle_url_prefix;
        source.official_default =
            options.release_source.index_url.empty() &&
            options.release_source.repository.empty() &&
            options.release_source.release_tag.empty() &&
            options.release_source.bundle_url_prefix.empty();
        return source;
    }

    std::filesystem::path downloads_directory() const {
        return companion_directory / L"cache" / L"downloads";
    }

    // 失败原因使用固定文案，界面按语言翻译；HTTP 状态码、SHA-256 等
    // 技术细节放在 detail 中，不参与翻译。
    static std::wstring download_failure_reason(resources::DownloadFailure error) {
        using resources::DownloadFailure;
        switch (error) {
            case DownloadFailure::none: return L"";
            case DownloadFailure::invalid_input: return L"下载请求无效。";
            case DownloadFailure::network_failed: return L"网络请求失败。";
            case DownloadFailure::http_status: return L"发行源返回错误状态。";
            case DownloadFailure::write_failed: return L"下载文件写入失败。";
            case DownloadFailure::hash_mismatch: return L"语言包校验失败。";
            case DownloadFailure::size_mismatch: return L"语言包大小校验失败。";
            case DownloadFailure::version_mismatch: return L"字幕版本不兼容。";
            case DownloadFailure::install_failed: return L"语言包安装失败。";
            case DownloadFailure::cancelled: return L"下载已取消。";
        }
        return L"下载失败。";
    }

    static bool read_whole_file(const std::filesystem::path& path,
                                std::string& out) {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return false;
        }
        std::ostringstream buffer;
        buffer << input.rdbuf();
        out = buffer.str();
        return !out.empty();
    }

    void publish_download_progress(settings::ResourceDownloadStage stage,
                                   std::uint64_t received,
                                   std::uint64_t expected) {
        {
            std::lock_guard guard(state_mutex);
            published.download.stage = stage;
            published.download.received_bytes = received;
            published.download.expected_bytes = expected;
        }
        notify_observer();
    }

    // 来源校验：默认官方源跟随官方仓库的有效发行标签，但索引自报的仓库、
    // 标签与完整包地址仍必须指向该官方仓库的同一 HTTPS 发行；受控测试源
    // 则逐项精确匹配注入的四个字段。
    bool catalog_matches_source(const resources::ReleaseCatalog& catalog,
                                 const SourceView& source,
                                 std::wstring& detail) const {
        if (catalog.repository != source.repository) {
            detail = L"catalog repository " + widen_ascii(catalog.repository);
            return false;
        }
        const bool valid_tag = !catalog.release_tag.empty() &&
            catalog.release_tag[0] == 'v' &&
            std::all_of(catalog.release_tag.begin(), catalog.release_tag.end(),
                [](char ch) {
                    return (ch >= 'a' && ch <= 'z') ||
                        (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') ||
                        ch == '.' || ch == '_' || ch == '-';
                });
        if (!valid_tag) {
            detail = L"catalog release tag " + widen_ascii(catalog.release_tag);
            return false;
        }
        const std::string expected_prefix = source.official_default
            ? std::string(kOfficialV142BundlePrefix) + catalog.release_tag + "/"
            : source.bundle_url_prefix;
        if (!source.official_default &&
            catalog.release_tag != source.release_tag) {
            detail = L"catalog release tag " + widen_ascii(catalog.release_tag);
            return false;
        }
        const bool https_or_local = expected_prefix.rfind("https://", 0) == 0 ||
            expected_prefix.rfind("http://127.0.0.1:", 0) == 0;
        if (!https_or_local) {
            detail = L"bundle url prefix " + widen_ascii(expected_prefix);
            return false;
        }
        for (const resources::ReleasePack& pack : catalog.packs) {
            if (pack.bundle.url.rfind(expected_prefix, 0) != 0) {
                detail = L"bundle url " + widen_ascii(pack.bundle.url);
                return false;
            }
        }
        return true;
    }

    // 用服务内置的独立身份重建期望集合：远程索引自报的身份只用于比对，
    // 安装校验一律使用服务选项里的独立身份。
    bool rebuild_expected_identities(resources::ReleasePack& pack,
                                     std::wstring& detail) const {
        std::map<std::string, resources::ExpectedIdentity> trusted;
        for (const auto& entry : pack.expected_by_resource) {
            const auto known =
                options.expected_by_resource.find(entry.first);
            if (known == options.expected_by_resource.end()) {
                detail = L"unknown resource " + widen_ascii(entry.first);
                return false;
            }
            if (known->second.audio_revision != entry.second.audio_revision) {
                detail = L"identity mismatch " + widen_ascii(entry.first);
                return false;
            }
            trusted.emplace(entry.first, known->second);
        }
        pack.expected_by_resource = std::move(trusted);
        return true;
    }

    // 可下载完整包列表：同一 locale 聚合成一项，身份不符的 locale 不列出。
    std::vector<settings::ResourceReleasePackSnapshot> release_pack_snapshots(
        const resources::ReleaseCatalog& catalog) const {
        std::vector<std::string> locales;
        for (const resources::ReleasePack& pack : catalog.packs) {
            const bool known = std::find(locales.begin(), locales.end(),
                                         pack.locale) != locales.end();
            if (!known) {
                locales.push_back(pack.locale);
            }
        }
        std::vector<settings::ResourceReleasePackSnapshot> result;
        for (const std::string& locale : locales) {
            std::optional<resources::ReleasePack> pack =
                resources::find_release_pack(catalog, locale);
            if (!pack.has_value()) {
                continue;
            }
            std::wstring detail;
            if (!rebuild_expected_identities(*pack, detail)) {
                continue;
            }
            settings::ResourceReleasePackSnapshot entry;
            entry.locale = locale;
            entry.subtitle_revision = pack->subtitle_revision;
            entry.bundle_bytes =
                static_cast<std::uint64_t>(pack->bundle.bytes);
            result.push_back(std::move(entry));
        }
        return result;
    }

    // 取发行索引：真实网络请求 → 解析 → 来源与独立身份校验。
    bool fetch_release_catalog(std::wstring& reason, std::wstring& detail) {
        const SourceView source = release_source();
        const std::filesystem::path directory = downloads_directory();
        std::error_code error;
        std::filesystem::create_directories(
            resources::extended_path(directory), error);
        if (error) {
            reason = L"下载缓存目录不可用。";
            detail = widen_path(directory);
            return false;
        }
        const std::filesystem::path index_path =
            directory / L"release-index.json";
        resources::DownloadCancellation cancellation{&download_cancelled};
        ULONGLONG last_publish = 0;
        const auto on_progress =
            [&](const resources::DownloadProgress& progress) {
                const ULONGLONG now = GetTickCount64();
                const bool complete =
                    progress.expected_bytes != 0 &&
                    progress.received_bytes >= progress.expected_bytes;
                if (!complete &&
                    (now - last_publish) < kDownloadProgressIntervalMs) {
                    return;
                }
                last_publish = now;
                publish_download_progress(
                    settings::ResourceDownloadStage::fetching_index,
                    static_cast<std::uint64_t>(progress.received_bytes),
                    static_cast<std::uint64_t>(progress.expected_bytes));
            };
        const resources::DownloadResult result =
            resources::download_release_catalog(
                source.index_url, index_path, cancellation, on_progress);
        if (result.error != resources::DownloadFailure::none) {
            reason = download_failure_reason(result.error);
            detail = widen_ascii(result.detail);
            return false;
        }
        std::string text;
        if (!read_whole_file(index_path, text)) {
            reason = L"发行索引读取失败。";
            detail = widen_path(index_path);
            return false;
        }
        resources::ReleaseCatalog catalog;
        if (resources::parse_release_catalog(text, catalog) !=
            resources::ReleaseCatalogError::none) {
            reason = L"发行索引解析失败。";
            detail = L"";
            return false;
        }
        std::wstring source_detail;
        if (!catalog_matches_source(catalog, source, source_detail)) {
            reason = L"发行源身份校验失败。";
            detail = source_detail;
            return false;
        }
        const std::vector<settings::ResourceReleasePackSnapshot> packs =
            release_pack_snapshots(catalog);
        {
            std::lock_guard guard(state_mutex);
            release_catalog = std::move(catalog);
            published.release_packs = packs;
        }
        return true;
    }

    // 下载完整包：取已核验的目录项 → 下载 → 校验 → 原子安装 → 关联并启用。
    // 更新/重装切换失败时，按管理器持久事务恢复旧关联与旧选择。
    bool download_release_pack(const std::string& locale,
                               std::wstring& reason,
                               std::wstring& detail) {
        resources::ReleaseCatalog catalog;
        {
            std::lock_guard guard(state_mutex);
            if (!release_catalog.has_value()) {
                reason = L"发行索引尚未获取。";
                return false;
            }
            catalog = *release_catalog;
        }
        std::optional<resources::ReleasePack> pack =
            resources::find_release_pack(catalog, locale);
        if (!pack.has_value()) {
            reason = L"发行源未提供该语言包。";
            detail = widen_ascii(locale);
            return false;
        }
        std::wstring identity_detail;
        if (!rebuild_expected_identities(*pack, identity_detail)) {
            reason = L"发行包身份校验失败。";
            detail = identity_detail;
            return false;
        }
        const std::filesystem::path directory = downloads_directory();
        const std::wstring locale_wide(locale.begin(), locale.end());
        const std::filesystem::path bundle_path =
            directory / (L"pack." + locale_wide + L".zip");
        std::error_code directory_error;
        std::filesystem::create_directories(
            resources::extended_path(directory), directory_error);
        if (directory_error) {
            reason = L"下载缓存目录不可用。";
            detail = widen_path(directory);
            return false;
        }
        // 受管理资源根必须先存在，导入才会把快照装进去。
        std::error_code root_error;
        std::filesystem::create_directories(
            resources::extended_path(managed_resources_root), root_error);
        if (root_error) {
            reason = L"语言包安装失败。";
            detail = widen_path(managed_resources_root);
            return false;
        }
        resources::DownloadCancellation cancellation{&download_cancelled};
        ULONGLONG last_publish = 0;
        const auto on_progress =
            [&](const resources::DownloadProgress& progress) {
                const std::uint64_t received =
                    static_cast<std::uint64_t>(progress.received_bytes);
                const std::uint64_t expected =
                    progress.expected_bytes != 0
                        ? static_cast<std::uint64_t>(progress.expected_bytes)
                        : static_cast<std::uint64_t>(pack->bundle.bytes);
                const bool transfer_complete =
                    received >= static_cast<std::uint64_t>(pack->bundle.bytes);
                const ULONGLONG now = GetTickCount64();
                if (!transfer_complete &&
                    (now - last_publish) < kDownloadProgressIntervalMs) {
                    return;
                }
                last_publish = now;
                publish_download_progress(
                    transfer_complete
                        ? settings::ResourceDownloadStage::installing
                        : settings::ResourceDownloadStage::downloading_pack,
                    received,
                    expected);
            };
        const resources::DownloadResult result =
            resources::download_and_install_pack(
                *pack, bundle_path, managed_resources_root, cancellation,
                on_progress);
        if (result.error != resources::DownloadFailure::none) {
            reason = download_failure_reason(result.error);
            detail = widen_ascii(result.detail);
            return false;
        }
        // 整包已校验并装入受管快照，持久切换尚未开始：可选边界回调在这里
        // 停住提交。回调返回后照旧走既有 CAS 语义，胜出即完成提交。
        if (options.before_release_commit) {
            options.before_release_commit();
        }
        ServiceLifecycle lifecycle_expected = ServiceLifecycle::active;
        if (!lifecycle.compare_exchange_strong(
                lifecycle_expected, ServiceLifecycle::committing,
                std::memory_order_acq_rel)) {
            reason = L"下载已取消。";
            detail.clear();
            return false;
        }
        // 安装成功后关联并启用；两步都成功才改变当前选择。
        // 切换期间由操作锁与管理器持久事务串行化，任一步失败即恢复旧关联
        // 与旧选择，重启后仍可查询原 revision。
        {
            std::lock_guard operation_guard(operation_mutex);
            const resources::ManagerSnapshot before = manager->snapshot();
            const std::vector<std::filesystem::path> previous_associated =
                [&]() {
                    std::vector<std::filesystem::path> paths;
                    for (const auto& pack : before.packs) {
                        if (!pack.path.empty()) {
                            paths.push_back(pack.path);
                        }
                    }
                    return paths;
                }();
            const std::optional<std::filesystem::path> previous_selected =
                before.selected_path;
            const auto restore_previous = [&]() {
                const resources::ManagerSnapshot current = manager->snapshot();
                const auto associated_paths = [&]() {
                    std::vector<std::filesystem::path> paths;
                    for (const auto& pack : current.packs) {
                        if (!pack.path.empty()) {
                            paths.push_back(pack.path);
                        }
                    }
                    return paths;
                }();
                for (const auto& path : previous_associated) {
                    if (std::find(associated_paths.begin(),
                                  associated_paths.end(), path) ==
                        associated_paths.end()) {
                        (void)manager->associate_directory(path);
                    }
                }
                if (previous_selected.has_value()) {
                    (void)manager->select_pack(*previous_selected);
                }
            };
            const resources::ManagerError associated =
                manager->associate_directory(result.installed.snapshot_path);
            if (associated != resources::ManagerError::none) {
                restore_previous();
                reason = L"语言包安装失败。";
                detail = manager_error_detail(associated);
                return false;
            }
            const resources::ManagerError selected =
                manager->select_pack(result.installed.snapshot_path);
            if (selected != resources::ManagerError::none) {
                restore_previous();
                reason = L"语言包启用失败。";
                detail = manager_error_detail(selected);
                return false;
            }
        }
        return true;
    }

    void run_release_job(bool fetch_only, const std::string& locale,
                         bool check_only) {
        ReleaseOutcome outcome;
        outcome.success = true;
        outcome.check_only = check_only;
        try {
            if (check_only) {
                if (!fetch_release_catalog(outcome.reason, outcome.detail)) {
                    outcome.success = false;
                } else {
                    outcome.status = L"已获取官方发行索引与可下载语言包";
                }
            } else if (fetch_only) {
                if (!fetch_release_catalog(outcome.reason, outcome.detail)) {
                    outcome.success = false;
                }
            } else {
                bool cached = false;
                {
                    std::lock_guard guard(state_mutex);
                    cached = release_catalog.has_value();
                }
                if (!cached &&
                    !fetch_release_catalog(outcome.reason, outcome.detail)) {
                    outcome.success = false;
                } else if (!download_release_pack(
                               locale, outcome.reason, outcome.detail)) {
                    outcome.success = false;
                }
            }
        } catch (...) {
            outcome = {false, check_only,
                       L"下载过程中发生未预期异常。", L"", L""};
        }
        finish_release_job(outcome);
    }

    // 结束在线流程：只更新下载状态与包列表，不动既有计数口径
    // （运行/完成/失败计数由设置侧统一维护）。
    void finish_release_job(const ReleaseOutcome& outcome) {
        settings::ResourceSnapshot next;
        if (outcome.success && !outcome.check_only) {
            next = build_snapshot(L"已下载并启用语言包");
        }
        {
            std::lock_guard guard(state_mutex);
            if (outcome.success && !outcome.check_only) {
                published.availability = next.availability;
                published.packs = std::move(next.packs);
                published.selected_locale = std::move(next.selected_locale);
                published.status_message = next.status_message;
            } else if (outcome.success) {
                published.status_message = outcome.status;
            } else {
                published.status_message = outcome.reason;
            }
            // 终态与包列表在同一次加锁里发布：消费方不会看到
            // “下载已结束”却还拿着安装前的旧包列表。
            published.download.running = false;
            published.download.stage = outcome.success && !outcome.check_only
                ? settings::ResourceDownloadStage::succeeded
                : (outcome.success
                       ? settings::ResourceDownloadStage::idle
                       : settings::ResourceDownloadStage::failed);
            published.download.failure_reason =
                outcome.success ? L"" : outcome.reason;
            published.download.failure_detail =
                outcome.success ? L"" : outcome.detail;
            published.download.retry_available =
                !outcome.success && !outcome.check_only;
            published.task.running = false;
            if (outcome.success) {
                published.task.last_error.clear();
            } else {
                published.task.last_error = outcome.reason;
            }
        }
        ServiceLifecycle lifecycle_expected =
            lifecycle.load(std::memory_order_acquire);
        if (lifecycle_expected == ServiceLifecycle::active ||
            lifecycle_expected == ServiceLifecycle::committing) {
            lifecycle.compare_exchange_strong(
                lifecycle_expected, ServiceLifecycle::open,
                std::memory_order_acq_rel);
        }
        download_active.store(false, std::memory_order_release);
        notify_observer();
    }

    void record_release_failure(const std::wstring& reason,
                                const std::wstring& detail) {
        {
            std::lock_guard guard(state_mutex);
            published.download.running = false;
            published.download.stage = settings::ResourceDownloadStage::failed;
            published.download.failure_reason = reason;
            published.download.failure_detail = detail;
            published.download.retry_available = true;
            published.task.running = false;
            published.task.last_error = reason;
            published.status_message = reason;
        }
        notify_observer();
    }

    // 接受在线请求：立即返回，在线流程在服务自己的后台线程执行；
    // 进度与失败原因通过观察者唤醒回到设置侧，不依赖轮询。
    bool start_release_job(const settings::ResourceRequest& request) {
        const bool check_only =
            request.kind == settings::ResourceRequestKind::check_updates;
        const bool fetch_only = check_only ||
            request.kind == settings::ResourceRequestKind::fetch_release_catalog;
        if (!configuration_error.empty() || !identity_available ||
            !manager.has_value()) {
            record_release_failure(L"资源服务管理器不可用，已保留当前选择。", L"");
            return false;
        }
        std::string locale = request.locale;
        if (!fetch_only && locale.empty()) {
            locale = options.preferred_locale;
        }
        if (!fetch_only && locale.empty()) {
            record_release_failure(L"未确定首选语言，无法选择下载包。", L"");
            return false;
        }
        bool expected = false;
        if (!download_active.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel)) {
            std::lock_guard guard(state_mutex);
            published.task.duplicate_rejected_count += 1;
            published.task.last_error = L"已有下载任务进行中。";
            published.status_message = published.task.last_error;
            return false;
        }
        if (download_worker.joinable()) {
            download_worker.join();
        }
        ServiceLifecycle lifecycle_expected = ServiceLifecycle::open;
        if (!lifecycle.compare_exchange_strong(
                lifecycle_expected, ServiceLifecycle::active,
                std::memory_order_acq_rel)) {
            download_active.store(false, std::memory_order_release);
            record_release_failure(
                lifecycle_expected == ServiceLifecycle::stopped
                    ? L"下载已取消。"
                    : L"下载任务状态不可用。",
                L"");
            return false;
        }
        {
            std::lock_guard guard(state_mutex);
            published.download.stage =
                settings::ResourceDownloadStage::fetching_index;
            published.download.running = true;
            published.download.locale = locale;
            published.download.received_bytes = 0;
            published.download.expected_bytes = 0;
            published.download.failure_reason.clear();
            published.download.failure_detail.clear();
            published.download.retry_available = false;
        }
        notify_observer();
        try {
            download_worker = std::thread([this, fetch_only, locale, check_only]() {
                run_release_job(fetch_only, locale, check_only);
            });
        } catch (...) {
            ServiceLifecycle lifecycle_failed = ServiceLifecycle::active;
            lifecycle.compare_exchange_strong(
                lifecycle_failed, ServiceLifecycle::open,
                std::memory_order_acq_rel);
            download_active.store(false, std::memory_order_release);
            record_release_failure(L"下载任务创建失败。", L"");
            return false;
        }
        return true;
    }


    void run_discovery() noexcept {
        try {
            if (is_stopped()) {
                return;
            }
            settings::ResourceDiscoverySnapshot discovery;
            discovery.stage = settings::ResourceDiscoveryStage::scanning;
            std::size_t discovery_visits = 0;
            std::vector<std::filesystem::path> candidates =
                bounded_discovery_candidates(
                    companion_directory, discovery, discovery_visits,
                    lifecycle);
            if (is_stopped()) {
                return;
            }
            std::unique_lock operation_guard(operation_mutex);
            if (is_stopped()) {
                return;
            }
            bool preserve_current_selection = false;
            {
                std::lock_guard state_guard(state_mutex);
                preserve_current_selection =
                    selected_pack_snapshot(published) != nullptr;
            }
            const resources::ManagerSnapshot initial_view = manager->snapshot();
            std::vector<std::filesystem::path> associated;
            for (const auto& pack : initial_view.packs) {
                // 只有失效占位关联需要恢复：已可选的关联已经在管理器状态里，
                // 逐项重新关联只会强制整轮状态重扫，扫描量随关联数平方增长。
                if (!pack.path.empty() && !pack.selectable) {
                    associated.push_back(normalize_absolute_path(pack.path));
                }
            }
            const auto readable_manifest =
                [&](const std::filesystem::path& directory) {
                    if (inspect_discovery_path(directory, discovery) !=
                        DiscoveryPathKind::directory) {
                        return false;
                    }
                    const std::filesystem::path manifest =
                        directory / "pack.json";
                    if (inspect_discovery_path(manifest, discovery) !=
                        DiscoveryPathKind::other) {
                        return false;
                    }
                    std::error_code manifest_error;
                    const bool regular = std::filesystem::is_regular_file(
                        leonidaradio::resources::extended_path(manifest),
                        manifest_error);
                    if (manifest_error) {
                        record_discovery_error(manifest_error, discovery);
                    }
                    return regular && !manifest_error;
                };
            const bool preserve_unavailable_selection =
                preserve_current_selection &&
                (!initial_view.selected_path.has_value() ||
                 !readable_manifest(*initial_view.selected_path));
            // 只有"用户已选但当前不可用"才冻结关联与选择；失效占位关联不得
            // 阻断候选发现，否则旁置的有效包会被跳过并被误判成已完成。
            const bool hold_existing_state =
                preserve_unavailable_selection;
            if (!hold_existing_state) {
                for (const auto& candidate : candidates) {
                    if (discovery.candidates_visited >=
                        kMaxDiscoveryCandidates) {
                        break;
                    }
                    discovery.candidates_visited += 1;
                    if (is_stopped()) {
                        return;
                    }
                    if (!readable_manifest(candidate)) {
                        continue;
                    }
                    const resources::ManagerError error =
                        manager->associate_directory(candidate);
                    if (error != resources::ManagerError::none) {
                        record_discovery_manager_error(
                            error, L"关联语言包失败", discovery);
                    }
                }
                for (const auto& associated_path : associated) {
                    if (is_stopped()) {
                        return;
                    }
                    if (associated_path.empty() ||
                        std::any_of(candidates.begin(), candidates.end(),
                                    [&](const auto& item) {
                                        return normalize_absolute_path(item) ==
                                               associated_path;
                                    })) {
                        continue;
                    }
                    if (discovery.candidates_visited >=
                            kMaxDiscoveryCandidates ||
                        discovery_visits >= kMaxDiscoveryVisits) {
                        break;
                    }
                    discovery.candidates_visited += 1;
                    discovery_visits += 1;
                    if (!readable_manifest(associated_path)) {
                        continue;
                    }
                    const resources::ManagerError error =
                        manager->associate_directory(associated_path);
                    if (error != resources::ManagerError::none) {
                        record_discovery_manager_error(
                            error, L"恢复已有关联失败", discovery);
                    }
                }
            }
            if (is_stopped()) {
                return;
            }
            {
                std::lock_guard state_guard(state_mutex);
                published.discovery = discovery;
            }
            if (is_stopped()) {
                return;
            }
            const resources::ManagerSnapshot view = manager->snapshot();
            const bool manager_has_valid_selection =
                view.selected_path.has_value() &&
                std::any_of(view.packs.begin(), view.packs.end(),
                            [&](const resources::ManagedPack& pack) {
                                return pack.selectable &&
                                       normalize_absolute_path(pack.path) ==
                                           normalize_absolute_path(*view.selected_path);
                            });
            if (!manager_has_valid_selection &&
                !preserve_current_selection &&
                !hold_existing_state) {
                const resources::ManagedPack* preferred = nullptr;
                if (!options.preferred_locale.empty()) {
                    for (const auto& pack : view.packs) {
                        if (pack.selectable && !pack.path.empty() &&
                            pack.locale == options.preferred_locale) {
                            preferred = &pack;
                            break;
                        }
                    }
                }
                if (preferred != nullptr) {
                    const resources::ManagerError error =
                        manager->select_pack(preferred->path);
                    if (error != resources::ManagerError::none) {
                        record_discovery_manager_error(
                            error, L"选择语言包失败", discovery);
                    }
                }
            }
            // 占位关联（目录已消失或不可选）不构成可用语言库：完成态必须由可选资源
            // 或有效选择支撑，否则判 missing 并把缺资源引导留给 UI。
            const bool has_usable_pack =
                std::any_of(view.packs.begin(), view.packs.end(),
                            [](const resources::ManagedPack& pack) {
                                return pack.selectable;
                            });
            const bool has_usable_library =
                has_usable_pack || manager_has_valid_selection;
            discovery.stage = has_usable_library
                ? settings::ResourceDiscoveryStage::completed
                : settings::ResourceDiscoveryStage::missing;
            const std::wstring status =
                discover_status_message(has_usable_library);
            merge_discovery_into_published(std::move(discovery), status);
            operation_guard.unlock();
            notify_observer();
        } catch (...) {
            settings::ResourceDiscoverySnapshot discovery;
            discovery.stage = settings::ResourceDiscoveryStage::failed;
            discovery.last_error = L"后台资源发现异常";
            merge_discovery_into_published(std::move(discovery), L"后台资源发现异常");
            notify_observer();
        }
    }

    std::wstring initial_status_message() const {
        if (!configuration_error.empty()) {
            return configuration_error;
        }
        if (!identity_available) {
            return L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。";
        }
        return L"initial refresh";
    }

    const resources::ManagedPack* find_pack_locked(
        const resources::ManagerSnapshot& view,
        const std::filesystem::path& path,
        const std::string& locale,
        bool allow_locale_fallback,
        std::wstring& error) const {
        const resources::ManagedPack* locale_match = nullptr;
        std::size_t locale_matches = 0;
        for (const auto& pack : view.packs) {
            if (pack.path.empty()) {
                continue;
            }
            if (!path.empty() &&
                normalize_absolute_path(pack.path) == path) {
                return &pack;
            }
            if (!locale.empty() && pack.locale == locale) {
                locale_match = &pack;
                ++locale_matches;
            }
        }
        if (!path.empty()) {
            error = L"requested language pack path is not associated";
            return nullptr;
        }
        if (!allow_locale_fallback || locale.empty()) {
            error = L"language pack path is required; locale alone is ambiguous";
            return nullptr;
        }
        if (locale_matches == 0) {
            error = L"no associated language pack matches locale " +
                    std::wstring(locale.begin(), locale.end());
            return nullptr;
        }
        if (locale_matches > 1) {
            error = L"ambiguous locale " + std::wstring(locale.begin(), locale.end()) +
                    L": multiple associated directories; select by exact path";
            return nullptr;
        }
        return locale_match;
    }

    settings::ResourceSnapshot build_snapshot(
        const std::wstring& status) const {
        if (!manager.has_value()) {
            settings::ResourceSnapshot result;
            result.availability = settings::ResourceServiceAvailability::failed;
            result.status_message =
                configuration_error.empty()
                ? L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。"
                : configuration_error;
            result.preferred_locale = options.preferred_locale;
            return result;
        }
        const resources::ManagerSnapshot view = manager->snapshot();
        settings::ResourceSnapshot result;
        result.availability = identity_available
            ? settings::ResourceServiceAvailability::ready
            : settings::ResourceServiceAvailability::failed;
        result.status_message = identity_available
            ? status
            : L"独立 ExpectedIdentity 缺失，无法验证已安装语言包；请提供独立身份来源。";
        result.preferred_locale = options.preferred_locale;
        for (const auto& pack : view.packs) {
            settings::ResourcePackSnapshot entry;
            entry.locale = pack.locale;
            entry.version = pack.subtitle_revision;
            entry.path = widen_path(pack.path);
            entry.size_bytes = pack.size_bytes;
            entry.updated_at = std::wstring(pack.updated_at.begin(), pack.updated_at.end());
            entry.coverage = format_coverage(pack);
            entry.external_readonly = pack.external;
            entry.selectable = pack.selectable;
            entry.selected = view.selected_path.has_value() &&
                             normalize_absolute_path(pack.path) ==
                                 normalize_absolute_path(*view.selected_path);
            result.packs.push_back(std::move(entry));
            if (entry.selected) {
                result.selected_locale = pack.locale;
            }
        }
        const auto source = release_source();
        result.online_release_available =
            (source.index_url.rfind("https://", 0) == 0 ||
             source.index_url.rfind("http://127.0.0.1:", 0) == 0) &&
            (source.bundle_url_prefix.rfind("https://", 0) == 0 ||
             source.bundle_url_prefix.rfind("http://127.0.0.1:", 0) == 0);
        return result;
    }

    void run_startup_update_check() {
        if (!options.startup_update_check || !manager.has_value() ||
            is_stopped()) {
            return;
        }
        // 启动检查只取已配置的发行索引，不下载整包；受控 loopback 源
        // 与官方 HTTPS 源走同一条路径。
        std::wstring reason;
        std::wstring detail;
        if (!fetch_release_catalog(reason, detail)) {
            return;
        }
        {
            std::lock_guard guard(state_mutex);
            published.release_packs = release_pack_snapshots(*release_catalog);
            published.status_message = L"已根据启动检查获取可下载语言包";
        }
        notify_observer();
    }

    void accept_request(const settings::ResourceRequest& request) {
        std::lock_guard guard(state_mutex);
        published.task.accepted_count += 1;
        published.task.running = true;
        published.task.last_action = action_name(request.kind);
        published.task.last_error.clear();
    }

    void reject_stopped(const settings::ResourceRequest& request) noexcept {
        std::lock_guard guard(state_mutex);
        published.task.stop_rejected_count += 1;
        published.task.last_action = action_name(request.kind);
        published.task.last_error = L"resource service is stopped";
    }

    void finish_success(const settings::ResourceRequest& request,
                        const std::wstring& status) {
        settings::ResourceSnapshot next = build_snapshot(status);
        std::lock_guard guard(state_mutex);
        if (request.kind != settings::ResourceRequestKind::unlink_external &&
            request.kind != settings::ResourceRequestKind::remove_pack) {
            preserve_previous_selection(next, published);
        }
        published.availability = next.availability;
        published.packs = std::move(next.packs);
        published.selected_locale = std::move(next.selected_locale);
        published.status_message = next.status_message;
        published.task.last_action = action_name(request.kind);
        published.task.last_error.clear();
        published.task.completed_count += 1;
        published.task.running = false;
    }

    void finish_failure(const settings::ResourceRequest& request,
                        const std::wstring& error) noexcept {
        std::lock_guard guard(state_mutex);
        // 失败只更新诊断，不替换已验证的包列表与当前选择。
        // 消费方（Settings worker）以 availability != ready 判失败；失败后
        // 保持 failed，由下一次成功刷新或操作按实际配置恢复 ready。
        published.availability = settings::ResourceServiceAvailability::failed;
        published.status_message = truncate_status(error);
        published.task.last_action = action_name(request.kind);
        published.task.last_error = truncate_status(error);
        published.task.completed_count += 1;
        published.task.failed_count += 1;
        published.task.running = false;
    }

    void finish_exception(const settings::ResourceRequest& request) noexcept {
        finish_failure(
            request,
            L"资源服务发生未预期异常，已保留当前选择。");
    }

    void submit(const settings::ResourceRequest& request) noexcept {
        bool accepted = false;
        try {
            if (is_stopped()) {
                reject_stopped(request);
                return;
            }
            if (request.kind ==
                    settings::ResourceRequestKind::fetch_release_catalog ||
                request.kind == settings::ResourceRequestKind::download_release ||
                request.kind == settings::ResourceRequestKind::check_updates ||
                request.kind == settings::ResourceRequestKind::update_pack) {
                // 在线流程在服务自己的后台线程执行，不占用串行操作锁，
                // 也不让长时间的传输阻塞设置侧的其它请求。
                accept_request(request);
                accepted = true;
                start_release_job(request);
                return;
            }
            std::lock_guard operation_guard(operation_mutex);
            if (is_stopped()) {
                reject_stopped(request);
                return;
            }
            if (download_active.load(std::memory_order_acquire)) {
                // 下载进行中不并发改动资源状态；刷新仍然允许。
                if (request.kind != settings::ResourceRequestKind::refresh) {
                    std::lock_guard guard(state_mutex);
                    published.task.duplicate_rejected_count += 1;
                    published.task.last_error = L"已有下载任务进行中。";
                    published.status_message = published.task.last_error;
                    return;
                }
            }
            accept_request(request);
            accepted = true;
            const Outcome outcome = execute(request);
            if (outcome.success) {
                finish_success(request, outcome.status);
            } else {
                finish_failure(request, outcome.error);
            }
        } catch (...) {
            if (accepted) {
                finish_exception(request);
            } else {
                try {
                    accept_request(request);
                    finish_exception(request);
                } catch (...) {
                }
            }
        }
    }

    Outcome stopped_during_operation() const {
        return {false, {}, L"resource service is stopped; 未应用本次操作，已保留当前选择。"};
    }

    Outcome invalid_request_path(const std::wstring& what) const {
        return {false, {}, what + L"必须是完整绝对路径，不能依赖 CWD。"};
    }

    Outcome execute(const settings::ResourceRequest& request) {
        if (!configuration_error.empty()) {
            return {false, {}, configuration_error};
        }
        if (!identity_available) {
            return {false, {},
                    L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。"};
        }
        if (!manager.has_value()) {
            return {false, {}, L"资源服务管理器不可用，已保留当前选择。"};
        }
        if (is_stopped()) {
            return stopped_during_operation();
        }

        using leonidaradio::settings::ResourceRequestKind;
        switch (request.kind) {
            case ResourceRequestKind::refresh: {
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError refreshed = manager->refresh();
                if (refreshed != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(refreshed)};
                }
                return {true, L"已刷新语言包列表", {}};
            }
            case ResourceRequestKind::select_directory: {
                if (request.request_path.empty()) {
                    return {false, {}, L"目录路径为空；请选择语言包目录。"};
                }
                const std::filesystem::path requested =
                    normalize_absolute_path(request.request_path);
                if (requested.empty()) {
                    return invalid_request_path(L"目录路径");
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError error =
                    manager->associate_directory(requested);
                if (error != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(error)};
                }
                const resources::ManagerError selected =
                    manager->select_pack(requested);
                if (selected != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(selected)};
                }
                return {true, L"已关联并选择语言包", {}};
            }
            case ResourceRequestKind::import_archive: {
                if (request.request_path.empty()) {
                    return {false, {}, L"ZIP 路径为空；请选择离线语言包。"};
                }
                const std::filesystem::path archive =
                    normalize_absolute_path(request.request_path);
                if (archive.empty()) {
                    return invalid_request_path(L"ZIP 路径");
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                std::error_code error;
                std::filesystem::create_directories(
                    leonidaradio::resources::extended_path(
                        managed_resources_root),
                    error);
                if (error) {
                    return {false, {},
                            L"无法创建受管理资源根，已保留当前选择。"};
                }
                resources::OfflinePackImportRequest import_request;
                import_request.archive_path = archive;
                import_request.managed_resources_root = managed_resources_root;
                import_request.expected_by_resource = options.expected_by_resource;
                const resources::OfflinePackImportResult result =
                    resources::import_offline_pack(import_request);
                if (result.error != resources::OfflinePackImportError::none) {
                    return {false, {},
                            import_error_detail(result.error, result.detail)};
                }
                if (is_stopped()) {
                    // ZIP 校验与暂存已经完成，但停止后不改变持久化的关联/选择。
                    return stopped_during_operation();
                }
                const resources::ManagerError associated =
                    manager->associate_directory(result.snapshot_path);
                if (associated != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(associated)};
                }
                const resources::ManagerError selected =
                    manager->select_pack(result.snapshot_path);
                if (selected != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(selected)};
                }
                return {
                    true,
                    result.already_installed ? L"已复用已验证快照并切换选择" : L"已导入并切换语言包",
                    {}};
            }
            case ResourceRequestKind::select_pack: {
                std::wstring error;
                std::filesystem::path requested;
                if (!request.request_path.empty()) {
                    requested = normalize_absolute_path(request.request_path);
                    if (requested.empty()) {
                        return invalid_request_path(L"语言包路径");
                    }
                }
                const resources::ManagerSnapshot view = manager->snapshot();
                const resources::ManagedPack* pack =
                    find_pack_locked(view, requested, request.locale, true, error);
                if (pack == nullptr) {
                    return {false, {}, error};
                }
                if (!pack->selectable) {
                    return {false, {},
                            L"语言包不完整或存在被拒绝资源，不能选择。"};
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError result =
                    manager->select_pack(pack->path);
                if (result != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(result)};
                }
                return {true, L"已切换语言包", {}};
            }
            case ResourceRequestKind::unlink_external: {
                std::wstring error;
                std::filesystem::path requested;
                if (!request.request_path.empty()) {
                    requested = normalize_absolute_path(request.request_path);
                    if (requested.empty()) {
                        return invalid_request_path(L"语言包路径");
                    }
                }
                const resources::ManagerSnapshot view = manager->snapshot();
                const resources::ManagedPack* pack =
                    find_pack_locked(view, requested, request.locale, false, error);
                if (pack == nullptr) {
                    return {false, {}, error};
                }
                if (!pack->external) {
                    return {false, {},
                            L"该包位于伴随目录内，仅支持解除外部目录关联。"};
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError result =
                    manager->unassociate_directory(pack->path);
                if (result != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(result)};
                }
                return {true, L"已解除外部目录关联（外部文件保持只读未改）", {}};
            }
            case ResourceRequestKind::reinstall_pack: {
                const std::filesystem::path archive =
                    normalize_absolute_path(request.request_path);
                if (archive.empty()) {
                    return invalid_request_path(L"ZIP 路径");
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                std::error_code error;
                std::filesystem::create_directories(
                    leonidaradio::resources::extended_path(
                        managed_resources_root),
                    error);
                if (error) {
                    return {false, {},
                            L"无法创建受管理资源根，已保留当前选择。"};
                }
                resources::OfflinePackImportRequest import_request;
                import_request.archive_path = archive;
                import_request.managed_resources_root = managed_resources_root;
                import_request.expected_by_resource = options.expected_by_resource;
                const resources::OfflinePackImportResult result =
                    resources::import_offline_pack(import_request);
                if (result.error != resources::OfflinePackImportError::none) {
                    return {false, {},
                            import_error_detail(result.error, result.detail)};
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError associated =
                    manager->associate_directory(result.snapshot_path);
                if (associated != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(associated)};
                }
                const resources::ManagerError selected =
                    manager->select_pack(result.snapshot_path);
                if (selected != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(selected)};
                }
                return {true, L"已重装并切换语言包", {}};
            }
            case ResourceRequestKind::remove_pack: {
                std::wstring error;
                std::filesystem::path requested;
                if (!request.request_path.empty()) {
                    requested = normalize_absolute_path(request.request_path);
                    if (requested.empty()) {
                        return invalid_request_path(L"语言包路径");
                    }
                }
                const resources::ManagerSnapshot view = manager->snapshot();
                const resources::ManagedPack* pack =
                    find_pack_locked(view, requested, request.locale, false, error);
                if (pack == nullptr) {
                    return {false, {}, error};
                }
                if (pack->external) {
                    return {false, {},
                            L"该包位于外部目录，仅支持解除关联。"};
                }
                if (is_stopped()) {
                    return stopped_during_operation();
                }
                const resources::ManagerError result =
                    manager->remove_managed_pack(pack->path);
                if (result != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(result)};
                }
                return {true, L"已移除受管理语言包", {}};
            }
            case ResourceRequestKind::fetch_release_catalog:
            case ResourceRequestKind::download_release:
            case ResourceRequestKind::check_updates:
            case ResourceRequestKind::update_pack:
                // 在线请求由 submit 在服务自己的后台线程上启动，不走同步执行路径。
                return {false, {}, L"在线请求已由后台流程接管。"};
        }
        return {false, {}, L"未知资源请求类型"};
    }

    settings::ResourceSnapshot snapshot() const {
        std::lock_guard guard(state_mutex);
        return published;
    }

    void request_stop() noexcept {
        lifecycle.store(ServiceLifecycle::stopped, std::memory_order_release);
        download_cancelled.store(true, std::memory_order_release);
        {
            std::lock_guard guard(observer_mutex);
            observer.reset();
        }
    }

    [[nodiscard]] bool is_stopped() const noexcept {
        return lifecycle.load(std::memory_order_acquire) ==
               ServiceLifecycle::stopped;
    }
};

LanguageResourceService::LanguageResourceService(LanguageResourceServiceOptions options)
    : impl_(std::make_shared<Impl>(std::move(options))) {}

LanguageResourceService::~LanguageResourceService() noexcept = default;

settings::ResourceServicePort LanguageResourceService::create_port(HMODULE module) {
    settings::ResourceServicePort port;
    if (module == nullptr) {
        return port;
    }
    HMODULE retained = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(module),
            &retained) == FALSE ||
        retained == nullptr) {
        return port;
    }
    port.module_pin = hud::detail::PortModulePin(retained);
    std::shared_ptr<Impl> implementation = impl_;
    port.submit = [implementation](const settings::ResourceRequest& request) noexcept {
        implementation->submit(request);
    };
    port.snapshot = [implementation]() { return implementation->snapshot(); };
    port.observe = [implementation, retained](
                       std::function<void()> wake) noexcept
        -> settings::ResourceObserverLease {
        HMODULE observer_module = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(retained),
                &observer_module) == FALSE ||
            observer_module == nullptr) {
            return {};
        }
        return implementation->observe(
            std::move(wake),
            hud::detail::PortModulePin(observer_module));
    };
    return port;
}

settings::ResourceSnapshot LanguageResourceService::snapshot() const {
    return impl_->snapshot();
}

bool LanguageResourceService::stopped() const noexcept {
    return impl_->is_stopped();
}

resources::ManagerError LanguageResourceService::query_selected_at_time(
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    const std::optional<resources::LanguagePackManager>& manager = impl_->manager;
    if (!manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return manager->query_at_time(resource_id, audio_id, seconds, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError LanguageResourceService::query_selected_by_cue_id(
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    const std::optional<resources::LanguagePackManager>& manager = impl_->manager;
    if (!manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return manager->query_by_cue_id(resource_id, audio_id, cue_id, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError LanguageResourceService::query_at_time_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    if (!impl_->manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return impl_->manager->query_at_time_by_locale(
            locale, resource_id, audio_id, seconds, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError LanguageResourceService::query_by_cue_id_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    if (!impl_->manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return impl_->manager->query_by_cue_id_by_locale(
            locale, resource_id, audio_id, cue_id, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError LanguageResourceService::query_at_time_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    if (!impl_->manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return impl_->manager->query_at_time_by_path(
            path, resource_id, audio_id, seconds, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

resources::ManagerError LanguageResourceService::query_by_cue_id_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    resources::QueryResult& result) const noexcept {
    result = {};
    if (impl_->is_stopped()) {
        return resources::ManagerError::invalid_state;
    }
    if (!impl_->manager.has_value()) {
        return resources::ManagerError::invalid_state;
    }
    try {
        return impl_->manager->query_by_cue_id_by_path(
            path, resource_id, audio_id, cue_id, result);
    } catch (...) {
        result = {};
        return resources::ManagerError::query_failed;
    }
}

void LanguageResourceService::request_stop() noexcept {
    impl_->request_stop();
}

}  // namespace leonidaradio::runtime

