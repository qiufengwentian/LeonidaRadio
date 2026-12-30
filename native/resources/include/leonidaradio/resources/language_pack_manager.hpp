#pragma once

#include "leonidaradio/resources/language_pack_catalog.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace leonidaradio::resources {

enum class ManagerError {
    none,
    invalid_state,
    association_rejected,
    pack_not_found,
    pack_incomplete,
    query_failed,
    persistence_failed,
};

struct ManagedPack {
    std::filesystem::path path;
    std::string locale;
    std::string subtitle_revision;
    std::uintmax_t size_bytes = 0;
    std::string updated_at;
    bool external = false;
    bool selectable = false;
    std::vector<LanguagePackResource> resources;
    std::vector<std::string> rejected_resources;
    std::uint64_t total_cues = 0;
    std::uint64_t translated_cues = 0;
    std::uint64_t untranslated_cues = 0;
};

struct ManagerSnapshot {
    std::vector<ManagedPack> packs;
    std::optional<std::filesystem::path> selected_path;
};

// 管理状态只写在调用方传入的 companion_directory；外部语言目录始终只读。
// expected_by_resource 由调用方独立提供，验证每个资源时逐项传入 SubtitlePack::open。
class LanguagePackManager {
public:
    LanguagePackManager(const LanguagePackManager&) = delete;
    LanguagePackManager& operator=(const LanguagePackManager&) = delete;
    LanguagePackManager(LanguagePackManager&&) noexcept;
    LanguagePackManager& operator=(LanguagePackManager&&) noexcept;
    ~LanguagePackManager();

    LanguagePackManager(
        std::filesystem::path companion_directory,
        std::map<std::string, ExpectedIdentity> expected_by_resource);

    [[nodiscard]] ManagerError associate_directory(const std::filesystem::path& directory);
    [[nodiscard]] ManagerError unassociate_directory(const std::filesystem::path& directory);
    [[nodiscard]] ManagerError select_pack(const std::filesystem::path& directory);
    [[nodiscard]] ManagerError remove_managed_pack(const std::filesystem::path& directory);
    [[nodiscard]] ManagerError refresh();
    [[nodiscard]] ManagerError query_at_time(
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const;
    [[nodiscard]] ManagerError query_by_cue_id(
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const;
    [[nodiscard]] ManagerError query_at_time_by_locale(
        const std::string& locale,
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const;
    [[nodiscard]] ManagerError query_by_cue_id_by_locale(
        const std::string& locale,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const;
    [[nodiscard]] ManagerError query_at_time_by_path(
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const;
    [[nodiscard]] ManagerError query_by_cue_id_by_path(
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const;

    [[nodiscard]] ManagerSnapshot snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace leonidaradio::resources
