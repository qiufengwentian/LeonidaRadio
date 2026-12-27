#pragma once

#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace leonidaradio::resources {

struct LanguagePackResource {
    std::string resource_id;
    std::string audio_revision;
    std::filesystem::path path;
    std::uintmax_t size_bytes = 0;
    std::uint64_t total_cues = 0;
    std::uint64_t translated_cues = 0;
    std::uint64_t untranslated_cues = 0;
};

struct LanguagePackEntry {
    std::string locale;
    std::string subtitle_revision;
    std::filesystem::path path;
    std::uintmax_t size_bytes = 0;
    std::string updated_at;
    std::map<std::string, ExpectedIdentity> expected_by_resource;
    std::vector<LanguagePackResource> resources;
    std::vector<std::string> rejected_resources;
    std::uint64_t total_cues = 0;
    std::uint64_t translated_cues = 0;
    std::uint64_t untranslated_cues = 0;
    bool active = false;
};

struct LanguagePackCatalog {
    std::vector<LanguagePackEntry> packs;
    std::vector<std::string> rejected_paths;
};

enum class LanguagePackStatus {
    listed,
    rejected,
};

// 一个语言目录即一个完整语言包，按 locale 聚合多个 resource。
// expected_by_resource 为每个资源提供独立 ExpectedIdentity；不得从数据库 meta 自填。
// 目录只读，缺失或未核对的资源保留在 rejected_resources 并阻止该包被激活。
[[nodiscard]] LanguagePackStatus list_language_pack_directory(
    const std::filesystem::path& directory,
    const std::map<std::string, ExpectedIdentity>& expected_by_resource,
    LanguagePackCatalog& out);

}  // namespace leonidaradio::resources
