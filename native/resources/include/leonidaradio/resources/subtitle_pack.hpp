#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace leonidaradio::resources {

enum class ResourceError {
    none,
    open_failed,
    invalid_schema,
    resource_mismatch,
    audio_revision_mismatch,
    identity_unavailable,
    identity_mismatch,
    query_failed,
    language_mismatch
};

struct ExpectedIdentity {
    std::string resource_id;
    std::string audio_revision;
};

enum class IdentitySource {
    pack_native,
    catalog_joined,
    unavailable
};

struct SubtitleCue {
    std::string audio_id;
    double start_seconds = 0.0;
    double end_seconds = 0.0;
    std::string source_text;
    std::string translated_text;
    std::string speaker;
    std::string cue_id;
    std::optional<std::int64_t> source_rev;
};

struct QueryResult {
    ResourceError error = ResourceError::none;
    std::optional<SubtitleCue> cue;

    [[nodiscard]] bool ok() const noexcept {
        return error == ResourceError::none && cue.has_value();
    }
};

class SubtitlePack {
public:
    ~SubtitlePack();
    SubtitlePack(const SubtitlePack&) = delete;
    SubtitlePack& operator=(const SubtitlePack&) = delete;
    SubtitlePack(SubtitlePack&& other) noexcept;
    SubtitlePack& operator=(SubtitlePack&& other) noexcept;

    static ResourceError open(
        const std::filesystem::path& database_path,
        const ExpectedIdentity& expected,
        std::optional<SubtitlePack>& out);

    [[nodiscard]] ResourceError attach_catalog(
        const std::filesystem::path& catalog_resource_directory,
        const ExpectedIdentity& expected);

    [[nodiscard]] ResourceError attach_local_overrides(
        const std::filesystem::path& overrides_file,
        const std::string& language);

    [[nodiscard]] ResourceError query_at_time(
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const;

    [[nodiscard]] ResourceError query_by_cue_id(
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const;

    [[nodiscard]] bool has_native_identity() const noexcept;
    [[nodiscard]] IdentitySource identity_source() const noexcept;

private:
    explicit SubtitlePack(void* database);

    struct CatalogCueIdentity {
        std::string cue_id;
        std::string audio_id;
        double start_seconds = 0.0;
        double end_seconds = 0.0;
        std::string source_text;
        std::int64_t source_rev = 0;
    };

    using LocalTranslationKey =
        std::tuple<std::string, std::string, std::string, std::int64_t>;

    void apply_local_translation(SubtitleCue& cue) const;

    void* database_ = nullptr;
    std::string resource_id_;
    std::string audio_revision_;
    std::optional<std::string> pack_language_;
    bool has_native_identity_ = false;
    std::string local_language_;
    std::map<std::pair<std::string, std::string>, CatalogCueIdentity> catalog_by_id_;
    std::map<std::pair<std::string, double>, CatalogCueIdentity> catalog_by_time_;
    std::map<LocalTranslationKey, std::string> local_overrides_;
};

}  // namespace leonidaradio::resources
