#include "language_resource_service.hpp"

#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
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

constexpr std::size_t kMaxDiscoveryCandidates = 256;
constexpr std::size_t kMaxDiscoveryVisits = 512;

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
    const std::atomic<bool>& stopped) {
    std::vector<std::filesystem::path> candidates;
    const auto budget_exhausted = [&]() noexcept {
        return stopped.load(std::memory_order_acquire) ||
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
    std::atomic<bool> stopped{false};
    std::optional<resources::LanguagePackManager> manager;
    settings::ResourceSnapshot published;
    std::weak_ptr<ObserverState> observer;
    std::thread discovery_worker;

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
        }
    }

    ~Impl() noexcept {
        request_stop();
        if (discovery_worker.joinable()) {
            discovery_worker.join();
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
        if (existing != next.packs.end()) {
            *existing = preserved;
        } else {
            next.packs.push_back(preserved);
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
                !stopped.load(std::memory_order_acquire)) {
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
                if (stopped.load(std::memory_order_acquire)) {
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
            if (completed && !stopped.load(std::memory_order_acquire)) {
                notify_observer();
            }
            return lease;
        } catch (...) {
            return {};
        }
    }

    void run_discovery() noexcept {
        try {
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            settings::ResourceDiscoverySnapshot discovery;
            discovery.stage = settings::ResourceDiscoveryStage::scanning;
            std::size_t discovery_visits = 0;
            std::vector<std::filesystem::path> candidates =
                bounded_discovery_candidates(
                    companion_directory, discovery, discovery_visits, stopped);
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            std::unique_lock operation_guard(operation_mutex);
            if (stopped.load(std::memory_order_acquire)) {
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
                    if (stopped.load(std::memory_order_acquire)) {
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
                    if (stopped.load(std::memory_order_acquire)) {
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
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            {
                std::lock_guard state_guard(state_mutex);
                published.discovery = discovery;
            }
            if (stopped.load(std::memory_order_acquire)) {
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
        for (const auto& pack : view.packs) {
            settings::ResourcePackSnapshot entry;
            entry.locale = pack.locale;
            entry.version = pack.subtitle_revision;
            entry.path = widen_path(pack.path);
            entry.size_bytes = pack.size_bytes;
            entry.updated_at = std::wstring(pack.updated_at.begin(), pack.updated_at.end());
            entry.coverage = format_coverage(pack);
            entry.external_readonly = pack.external;
            entry.selected = view.selected_path.has_value() &&
                             normalize_absolute_path(pack.path) ==
                                 normalize_absolute_path(*view.selected_path);
            result.packs.push_back(std::move(entry));
            if (entry.selected) {
                result.selected_locale = pack.locale;
            }
        }
        return result;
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
        if (request.kind != settings::ResourceRequestKind::unlink_external) {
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
            if (stopped.load(std::memory_order_acquire)) {
                reject_stopped(request);
                return;
            }
            std::lock_guard operation_guard(operation_mutex);
            if (stopped.load(std::memory_order_acquire)) {
                reject_stopped(request);
                return;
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
        if (stopped.load(std::memory_order_acquire)) {
            return stopped_during_operation();
        }

        using leonidaradio::settings::ResourceRequestKind;
        switch (request.kind) {
            case ResourceRequestKind::refresh: {
                if (stopped.load(std::memory_order_acquire)) {
                    return stopped_during_operation();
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
                if (stopped.load(std::memory_order_acquire)) {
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
                if (stopped.load(std::memory_order_acquire)) {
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
                if (stopped.load(std::memory_order_acquire)) {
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
                if (stopped.load(std::memory_order_acquire)) {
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
                if (stopped.load(std::memory_order_acquire)) {
                    return stopped_during_operation();
                }
                const resources::ManagerError result =
                    manager->unassociate_directory(pack->path);
                if (result != resources::ManagerError::none) {
                    return {false, {}, manager_error_detail(result)};
                }
                return {true, L"已解除外部目录关联（外部文件保持只读未改）", {}};
            }
        }
        return {false, {}, L"未知资源请求类型"};
    }

    settings::ResourceSnapshot snapshot() const {
        std::lock_guard guard(state_mutex);
        return published;
    }

    void request_stop() noexcept {
        stopped.store(true, std::memory_order_release);
        {
            std::lock_guard guard(observer_mutex);
            observer.reset();
        }
    }

    [[nodiscard]] bool is_stopped() const noexcept {
        return stopped.load(std::memory_order_acquire);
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

void LanguageResourceService::request_stop() noexcept {
    impl_->request_stop();
}

}  // namespace leonidaradio::runtime

