#include "language_resource_service.hpp"

#include "leonidaradio/resources/offline_pack_import.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

std::filesystem::path normalize_path(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        return path.lexically_normal();
    }
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(absolute, error);
    return error ? absolute.lexically_normal() : canonical.lexically_normal();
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

std::wstring format_bytes(std::uintmax_t bytes) {
    return std::to_wstring(bytes) + L" bytes";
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

std::wstring timestamp_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    wchar_t buffer[32]{};
    std::swprintf(buffer, std::size(buffer), L"%04d-%02d-%02dT%02d:%02d:%02dZ",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour,
                  utc.tm_min, utc.tm_sec);
    return buffer;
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

std::wstring truncate_status(std::wstring text) {
    if (text.size() > kMaxStatusLength) {
        text.resize(kMaxStatusLength);
    }
    return text;
}

}  // namespace

namespace leonidaradio::runtime {

struct LanguageResourceService::Impl {
    LanguageResourceServiceOptions options;
    std::filesystem::path companion_directory;
    std::filesystem::path managed_resources_root;
    bool identity_available = false;
    mutable std::mutex mutex;
    resources::LanguagePackManager manager;
    settings::ResourceSnapshot published;

    Impl(LanguageResourceServiceOptions input)
        : options(std::move(input)),
          companion_directory(normalize_path(options.companion_directory)),
          managed_resources_root(companion_directory / "resources"),
          identity_available(!options.expected_by_resource.empty()),
          manager(companion_directory, options.expected_by_resource) {
        rebuild_snapshot_locked(L"initial refresh");
    }

    std::filesystem::path requested_directory(const settings::ResourceRequest& request) const {
        return normalize_path(request.request_path);
    }

    const resources::ManagedPack* find_pack_locked(
        const resources::ManagerSnapshot& view,
        const settings::ResourceRequest& request,
        bool allow_locale_fallback,
        std::wstring& error) const {
        const std::filesystem::path path = requested_directory(request);
        const std::string locale = request.locale;
        const resources::ManagedPack* locale_match = nullptr;
        std::size_t locale_matches = 0;
        for (const auto& pack : view.packs) {
            if (pack.path.empty()) {
                continue;
            }
            if (!path.empty() && normalize_path(pack.path) == path) {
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

    void rebuild_snapshot_locked(const std::wstring& status) {
        const resources::ManagerSnapshot view = manager.snapshot();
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
                             normalize_path(pack.path) == normalize_path(*view.selected_path);
            result.packs.push_back(std::move(entry));
            if (entry.selected) {
                result.selected_locale = pack.locale;
            }
        }
        published = std::move(result);
    }

    void complete_locked(const settings::ResourceRequest& request,
                         const std::wstring& status,
                         const std::wstring& error) {
        rebuild_snapshot_locked(status);
        published.status_message = error.empty() ? status : truncate_status(error);
        published.task.last_action = action_name(request.kind);
        published.task.last_error = error.empty() ? std::wstring{} : truncate_status(error);
        published.task.accepted_count += 1;
        published.task.completed_count += 1;
        if (!error.empty()) {
            published.task.failed_count += 1;
        }
    }

    void fail_locked(const settings::ResourceRequest& request, const std::wstring& error) {
        const std::wstring selected_before = published.status_message;
        rebuild_snapshot_locked(selected_before);
        published.status_message = truncate_status(error);
        published.task.last_action = action_name(request.kind);
        published.task.last_error = truncate_status(error);
        published.task.accepted_count += 1;
        published.task.completed_count += 1;
        published.task.failed_count += 1;
    }

    void submit(const settings::ResourceRequest& request) noexcept {
        try {
            execute(request);
        } catch (...) {
            std::lock_guard guard(mutex);
            fail_locked(request, L"资源服务发生未预期异常，已保留当前选择。");
        }
    }

    void execute(const settings::ResourceRequest& request) {
        std::lock_guard guard(mutex);
        if (stopped) {
            published.task.stop_rejected_count += 1;
            published.task.last_action = action_name(request.kind);
            published.task.last_error = L"resource service is stopped";
            return;
        }
        if (!identity_available) {
            fail_locked(request, L"独立 ExpectedIdentity 缺失，无法验证语言包；不从待验证数据库自填。");
            return;
        }

        using leonidaradio::settings::ResourceRequestKind;
        const std::wstring action = action_name(request.kind);
        switch (request.kind) {
            case ResourceRequestKind::refresh: {
                complete_locked(request, L"已刷新语言包列表", {});
                return;
            }
            case ResourceRequestKind::select_directory: {
                if (request.request_path.empty()) {
                    fail_locked(request, L"目录路径为空；请选择语言包目录。");
                    return;
                }
                std::filesystem::path requested = normalize_path(request.request_path);
                std::error_code probe_error;
                const std::filesystem::path manifest = requested / "pack.json";
                if (std::filesystem::is_regular_file(manifest, probe_error) && !probe_error) {
                    requested = requested.parent_path();
                }
                const resources::ManagerError error =
                    manager.associate_directory(requested);
                if (error != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(error));
                    return;
                }
                const resources::ManagerError selected = manager.select_pack(requested);
                if (selected != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(selected));
                    return;
                }
                complete_locked(request, L"已关联并选择语言包", {});
                return;
            }
            case ResourceRequestKind::import_archive: {
                if (request.request_path.empty()) {
                    fail_locked(request, L"ZIP 路径为空；请选择离线语言包。");
                    return;
                }
                std::error_code error;
                std::filesystem::create_directories(managed_resources_root, error);
                if (error) {
                    fail_locked(request, L"无法创建受管理资源根，已保留当前选择。");
                    return;
                }
                resources::OfflinePackImportRequest import_request;
                import_request.archive_path = request.request_path;
                import_request.managed_resources_root = managed_resources_root;
                import_request.expected_by_resource = options.expected_by_resource;
                const resources::OfflinePackImportResult result =
                    resources::import_offline_pack(import_request);
                if (result.error != resources::OfflinePackImportError::none) {
                    fail_locked(request, import_error_detail(result.error, result.detail));
                    return;
                }
                const resources::ManagerError associated =
                    manager.associate_directory(result.snapshot_path);
                if (associated != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(associated));
                    return;
                }
                const resources::ManagerError selected =
                    manager.select_pack(result.snapshot_path);
                if (selected != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(selected));
                    return;
                }
                complete_locked(
                    request,
                    result.already_installed ? L"已复用已验证快照并切换选择" : L"已导入并切换语言包",
                    {});
                return;
            }
            case ResourceRequestKind::select_pack: {
                std::wstring error;
                const resources::ManagerSnapshot view = manager.snapshot();
                const resources::ManagedPack* pack =
                    find_pack_locked(view, request, true, error);
                if (pack == nullptr) {
                    fail_locked(request, error);
                    return;
                }
                if (!pack->selectable) {
                    fail_locked(request, L"语言包不完整或存在被拒绝资源，不能选择。");
                    return;
                }
                const resources::ManagerError result = manager.select_pack(pack->path);
                if (result != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(result));
                    return;
                }
                complete_locked(request, L"已切换语言包", {});
                return;
            }
            case ResourceRequestKind::unlink_external: {
                std::wstring error;
                const resources::ManagerSnapshot view = manager.snapshot();
                const resources::ManagedPack* pack =
                    find_pack_locked(view, request, false, error);
                if (pack == nullptr) {
                    fail_locked(request, error);
                    return;
                }
                if (!pack->external) {
                    fail_locked(request, L"该包位于伴随目录内，仅支持解除外部目录关联。");
                    return;
                }
                const resources::ManagerError result =
                    manager.unassociate_directory(pack->path);
                if (result != resources::ManagerError::none) {
                    fail_locked(request, manager_error_detail(result));
                    return;
                }
                complete_locked(request, L"已解除外部目录关联（外部文件保持只读未改）", {});
                return;
            }
        }
        fail_locked(request, L"未知资源请求类型");
    }

    settings::ResourceSnapshot snapshot() const {
        std::lock_guard guard(mutex);
        return published;
    }

    void request_stop() noexcept {
        std::lock_guard guard(mutex);
        stopped = true;
    }

    [[nodiscard]] bool is_stopped() const noexcept {
        std::lock_guard guard(mutex);
        return stopped;
    }
    bool stopped = false;
};

LanguageResourceService::LanguageResourceService(LanguageResourceServiceOptions options)
    : impl_(std::make_shared<Impl>(std::move(options))) {}

LanguageResourceService::~LanguageResourceService() noexcept = default;

settings::ResourceServicePort LanguageResourceService::create_port(HMODULE module) {
    settings::ResourceServicePort port;
    if (module != nullptr) {
        HMODULE retained = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(module),
                &retained) != FALSE &&
            retained != nullptr) {
            port.module_pin = hud::detail::PortModulePin(retained);
        }
    }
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
void LanguageResourceService::request_stop() noexcept {
    impl_->request_stop();
}

}  // namespace leonidaradio::runtime

