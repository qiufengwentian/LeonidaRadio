#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace leonidaradio::resources {

enum class OfflineArchiveError {
    none,
    staging_exists,
    archive_open_failed,
    entry_read_failed,
    unsupported_entry,
    invalid_entry_name,
    duplicate_entry_name,
    unexpected_locale,
    missing_pack_json,
    incomplete_language_directory,
    output_create_failed,
    output_write_failed,
    cleanup_failed
};

struct OfflineArchiveResult {
    OfflineArchiveError error = OfflineArchiveError::none;
    std::filesystem::path language_directory;
    std::string language;
    std::vector<std::string> resource_ids;
};

OfflineArchiveError extract_official_pack(
    const std::filesystem::path& archive_path,
    const std::filesystem::path& staging_directory,
    OfflineArchiveResult& result);

}  // namespace leonidaradio::resources
