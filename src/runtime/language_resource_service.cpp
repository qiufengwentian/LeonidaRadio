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
    const std::wstring text = path.wstring();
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
    const leonidaradio::settings::ResourceSnapshot& snapshot) {
    if (!snapshot.packs.empty()) {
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
    return std::wstring(message.begin(), message.end());
}

void record_discovery_error(
    const std::error_code& error,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery) {
    ++discovery.errors_ignored;
    discovery.last_error = widen_error_message(error);
}

bool is_reparse_or_symlink(const std::filesystem::path& path, std::error_code& error) {
    error.clear();
    const auto status = std::filesystem::symlink_status(
        leonidaradio::resources::extended_path(path), error);
    if (error) {
        return false;
    }
    if (std::filesystem::is_symlink(status)) {
        return true;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(
        leonidaradio::resources::extended_path(path).wstring().c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return false;
#endif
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

std::vector<std::filesystem::path> bounded_discovery_candidates(
    const std::filesystem::path& companion_directory,
    leonidaradio::settings::ResourceDiscoverySnapshot& discovery,
    const std::atomic<bool>& stopped) {
    std::vector<std::filesystem::path> candidates;
    std::error_code error;
    std::size_t visits = 0;
    const auto budget_exhausted = [&]() noexcept {
        return stopped.load(std::memory_order_acquire) ||
               candidates.size() >= kMaxDiscoveryCandidates ||
               visits >= kMaxDiscoveryVisits;
    };
    const std::filesystem::path resources = companion_directory / L"resources";
    if (!is_reparse_or_symlink(resources, error) && !error &&
        std::filesystem::is_directory(
            leonidaradio::resources::extended_path(resources), error) && !error) {
        for (std::filesystem::directory_iterator iterator(
                 leonidaradio::resources::extended_path(resources), error),
             end;
             !error && iterator != end && !stopped.load(std::memory_order_acquire) &&
             visits < kMaxDiscoveryVisits &&
             candidates.size() < kMaxDiscoveryCandidates;
             iterator.increment(error)) {
            if (error) {
                record_discovery_error(error, discovery);
                error.clear();
                break;
            }
            ++visits;
            const std::filesystem::path item = iterator->path();
            if (is_reparse_or_symlink(item, error)) {
                if (!error) {
                    ++discovery.links_skipped;
                } else {
                    record_discovery_error(error, discovery);
                }
                error.clear();
                continue;
            }
            if (error) {
                record_discovery_error(error, discovery);
                error.clear();
                continue;
            }
            const std::string locale = item.filename().string();
            if (is_valid_locale_name(locale)) {
                if (std::filesystem::is_directory(
                        leonidaradio::resources::extended_path(item), error) &&
                    !error) {
                    std::filesystem::path normalized = item;
                    normalized.make_preferred();
                    candidates.push_back(std::move(normalized));
                } else if (error) {
                    record_discovery_error(error, discovery);
                    error.clear();
                }
            }
        }
        if (error) {
            record_discovery_error(error, discovery);
            error.clear();
        }
    } else if (error) {
        record_discovery_error(error, discovery);
        error.clear();
    } else if (is_reparse_or_symlink(resources, error) && !error) {
        ++discovery.links_skipped;
    }

    const std::filesystem::path languages = resources / L"languages";
    const std::filesystem::path snapshots =
        languages / L"snapshots";
    bool languages_ok = false;
    if (std::filesystem::is_directory(
            leonidaradio::resources::extended_path(languages), error) &&
        !error) {
        languages_ok = true;
    } else if (error) {
        record_discovery_error(error, discovery);
        error.clear();
    } else if (is_reparse_or_symlink(languages, error) && !error) {
        ++discovery.links_skipped;
    }
    if (languages_ok && !budget_exhausted() &&
        std::filesystem::is_directory(
            leonidaradio::resources::extended_path(snapshots), error) && !error) {
        if (is_reparse_or_symlink(snapshots, error) && !error) {
            ++discovery.links_skipped;
            return candidates;
        }
        if (error) {
            record_discovery_error(error, discovery);
            error.clear();
            return candidates;
        }
        for (std::filesystem::directory_iterator archive_iterator(
                 leonidaradio::resources::extended_path(snapshots), error),
             end;
             !error && archive_iterator != end &&
             !stopped.load(std::memory_order_acquire) &&
             visits < kMaxDiscoveryVisits &&
             candidates.size() < kMaxDiscoveryCandidates;
             archive_iterator.increment(error)) {
            if (error) {
                record_discovery_error(error, discovery);
                error.clear();
                break;
            }
            ++visits;
            const std::filesystem::path archive = archive_iterator->path();
            if (is_reparse_or_symlink(archive, error)) {
                if (!error) {
                    ++discovery.links_skipped;
                } else {
                    record_discovery_error(error, discovery);
                }
                error.clear();
                continue;
            }
            if (error) {
                record_discovery_error(error, discovery);
                error.clear();
                continue;
            }
            if (!is_hex64(archive.filename().string()) ||
                !std::filesystem::is_directory(
                    leonidaradio::resources::extended_path(archive), error) ||
                error) {
                if (error) {
                    record_discovery_error(error, discovery);
                    error.clear();
                }
                continue;
            }
            for (std::filesystem::directory_iterator locale_iterator(
                     leonidaradio::resources::extended_path(archive), error),
                 locale_end;
                 !error && locale_iterator != locale_end &&
                 !stopped.load(std::memory_order_acquire) &&
                 visits < kMaxDiscoveryVisits &&
                 candidates.size() < kMaxDiscoveryCandidates;
                 locale_iterator.increment(error)) {
                if (error) {
                    record_discovery_error(error, discovery);
                    error.clear();
                    break;
                }
                ++visits;
                const std::filesystem::path item = locale_iterator->path();
                if (is_reparse_or_symlink(item, error)) {
                    if (!error) {
                        ++discovery.links_skipped;
                    } else {
                        record_discovery_error(error, discovery);
                    }
                    error.clear();
                    continue;
                }
                if (error) {
                    record_discovery_error(error, discovery);
                    error.clear();
                    continue;
                }
                const std::string locale = item.filename().string();
                if (is_valid_locale_name(locale) &&
                    std::filesystem::is_directory(
                        leonidaradio::resources::extended_path(item), error) &&
                    !error) {
                    std::filesystem::path normalized = item;
                    normalized.make_preferred();
                    candidates.push_back(std::move(normalized));
                } else if (error) {
                    record_discovery_error(error, discovery);
                    error.clear();
                }
            }
            if (error) {
                record_discovery_error(error, discovery);
                error.clear();
            }
        }
        if (error) {
            record_discovery_error(error, discovery);
            error.clear();
        }
    } else if (languages_ok && error) {
        record_discovery_error(error, discovery);
        error.clear();
    } else if (languages_ok && !budget_exhausted() &&
               is_reparse_or_symlink(snapshots, error) && !error) {
        ++discovery.links_skipped;
    } else if (error) {
        record_discovery_error(error, discovery);
        error.clear();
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

    LanguageResourceServiceOptions options;
    std::filesystem::path companion_directory;
    std::filesystem::path managed_resources_root;
    bool identity_available = false;
    std::wstring configuration_error;
    std::mutex operation_mutex;
    mutable std::mutex state_mutex;
    std::atomic<bool> stopped{false};
    std::optional<resources::LanguagePackManager> manager;
    settings::ResourceSnapshot published;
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

    void merge_discovery_into_published(
        settings::ResourceDiscoverySnapshot discovery,
        const std::wstring& status) {
        settings::ResourceSnapshot next = build_snapshot(status);
        std::lock_guard guard(state_mutex);
        published.availability = next.availability;
        published.packs = std::move(next.packs);
        published.selected_locale = std::move(next.selected_locale);
        published.status_message = next.status_message;
        published.discovery = std::move(discovery);
        published.discovery_completed = true;
        published.guidance = guidance_snapshot();
    }

    void run_discovery() noexcept {
        try {
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            settings::ResourceDiscoverySnapshot discovery;
            discovery.stage = settings::ResourceDiscoveryStage::scanning;
            std::vector<std::filesystem::path> candidates =
                bounded_discovery_candidates(
                    companion_directory, discovery, stopped);
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            std::lock_guard operation_guard(operation_mutex);
            if (stopped.load(std::memory_order_acquire)) {
                return;
            }
            std::vector<std::filesystem::path> associated;
            {
                std::lock_guard state_guard(state_mutex);
                const resources::ManagerSnapshot view = manager->snapshot();
                for (const auto& pack : view.packs) {
                    if (!pack.path.empty()) {
                        associated.push_back(normalize_absolute_path(pack.path));
                    }
                }
            }
            for (const auto& candidate : candidates) {
                discovery.candidates_visited += 1;
                if (stopped.load(std::memory_order_acquire)) {
                    return;
                }
                std::error_code link_error;
                if (is_reparse_or_symlink(candidate, link_error)) {
                    if (!link_error) {
                        ++discovery.links_skipped;
                    }
                    continue;
                }
                (void)manager->associate_directory(candidate);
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
                discovery.candidates_visited += 1;
                std::error_code link_error;
                if (is_reparse_or_symlink(associated_path, link_error)) {
                    if (!link_error) {
                        ++discovery.links_skipped;
                    }
                    continue;
                }
                (void)manager->associate_directory(associated_path);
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
            if (!view.selected_path.has_value() ||
                std::none_of(view.packs.begin(), view.packs.end(),
                             [&](const resources::ManagedPack& pack) {
                                 return pack.selectable &&
                                        normalize_absolute_path(pack.path) ==
                                            normalize_absolute_path(*view.selected_path);
                             })) {
                const resources::ManagedPack* preferred = nullptr;
                for (const auto& pack : view.packs) {
                    if (!pack.selectable || pack.path.empty()) {
                        continue;
                    }
                    if (!options.preferred_locale.empty() &&
                        pack.locale == options.preferred_locale) {
                        preferred = &pack;
                        break;
                    }
                    if (preferred == nullptr ||
                        pack.locale < preferred->locale ||
                        (pack.locale == preferred->locale &&
                         pack.path < preferred->path)) {
                        preferred = &pack;
                    }
                }
                if (preferred != nullptr) {
                    (void)manager->select_pack(preferred->path);
                }
            }
            const settings::ResourceSnapshot selected =
                build_snapshot(discover_status_message(published));
            discovery.stage = selected.packs.empty()
                ? settings::ResourceDiscoveryStage::missing
                : settings::ResourceDiscoveryStage::completed;
            const std::wstring status = discover_status_message(selected);
            merge_discovery_into_published(std::move(discovery), status);
        } catch (...) {
            settings::ResourceDiscoverySnapshot discovery;
            discovery.stage = settings::ResourceDiscoveryStage::failed;
            discovery.last_error = L"后台资源发现异常";
            merge_discovery_into_published(std::move(discovery), L"后台资源发现异常");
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

