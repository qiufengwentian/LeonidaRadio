#pragma once

#include "leonidaradio/resources/language_pack_catalog.hpp"

#include <filesystem>
#include <string>

namespace leonidaradio::resources {

enum class OfflinePackImportError {
    none,
    invalid_input,
    archive_failed,
    invalid_manifest,
    metadata_mismatch,
    catalog_rejected,
    identity_unavailable,
    snapshot_exists,
    install_failed,
    cleanup_failed,
};

struct OfflinePackImportRequest {
    std::filesystem::path archive_path;
    std::filesystem::path managed_resources_root;
    std::map<std::string, ExpectedIdentity> expected_by_resource;
};

struct OfflinePackImportResult {
    OfflinePackImportError error = OfflinePackImportError::none;
    std::string detail;
    std::string archive_sha256;
    std::filesystem::path snapshot_path;
    LanguagePackEntry pack;
    bool already_installed = false;
};

// 将一个官方 pack.<locale>.zip 校验并原子安装为 managed_resources_root 下的
// 不可变快照。只写入调用者管理根；不修改 ZIP 源、不选择或激活包，也不修改
// 任何外部目录。重复导入同一内容返回已验证快照，失败保留调用者既有状态。
// expected_by_resource 必须由调用方提供独立的资源身份期望，不从候选库回填。
[[nodiscard]] OfflinePackImportResult import_offline_pack(
    const OfflinePackImportRequest& request);

}  // namespace leonidaradio::resources
