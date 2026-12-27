#include "leonidaradio/resources/language_pack_catalog.hpp"

#include "json.hpp"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsqlite/winsqlite3.h>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace leonidaradio::resources {

namespace {

bool read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::ostringstream contents;
    contents << stream.rdbuf();
    if (stream.bad()) {
        return false;
    }
    out = contents.str();
    return true;
}

bool parse_pack_manifest(
    const std::filesystem::path& directory,
    std::string& locale,
    std::string& subtitle_revision,
    std::string& updated_at) {
    std::string text;
    if (!read_text_file(directory / "pack.json", text)) {
        return false;
    }
    JsonValue root;
    if (!JsonParser(text).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    std::int64_t schema_version = 0;
    if (!parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != 1 ||
        !parse_string_field(root, "locale", locale) ||
        locale.empty() ||
        !parse_string_field(root, "subtitle_revision", subtitle_revision) ||
        subtitle_revision.empty()) {
        return false;
    }
    parse_string_field(root, "updated_at", updated_at);
    return true;
}

std::string timestamp_of(const std::filesystem::file_time_type& time) {
    const auto system_time =
        std::chrono::clock_cast<std::chrono::system_clock>(time);
    const std::time_t seconds =
        std::chrono::system_clock::to_time_t(system_time);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::ostringstream formatted;
    formatted << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return formatted.str();
}

std::string file_timestamp(const std::filesystem::path& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error) {
        return {};
    }
    return timestamp_of(time);
}

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring wide = path.wstring();
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        result.data(), size, nullptr, nullptr);
    return result;
#else
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#endif
}

struct ResourceCoverage {
    std::uint64_t total_cues = 0;
    std::uint64_t translated_cues = 0;
    std::uint64_t untranslated_cues = 0;
};

std::string read_meta_value(sqlite3* database, const char* key) {
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(database, "SELECT value FROM meta WHERE key = ?",
                           -1, &statement, nullptr) == SQLITE_OK &&
        statement != nullptr) {
        sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const unsigned char* text = sqlite3_column_text(statement, 0);
            if (text != nullptr) {
                value.assign(reinterpret_cast<const char*>(text),
                             static_cast<std::size_t>(
                                 sqlite3_column_bytes(statement, 0)));
            }
        }
    }
    sqlite3_finalize(statement);
    return value;
}

std::optional<std::pair<std::string, std::string>> read_pack_metadata(
    const std::filesystem::path& path) {
    const std::string utf8_path = path_to_utf8(std::filesystem::absolute(path));
    if (utf8_path.empty()) {
        return std::nullopt;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(utf8_path.c_str(), &database,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK || database == nullptr) {
        if (database != nullptr) {
            sqlite3_close_v2(database);
        }
        return std::nullopt;
    }
    const std::string language = read_meta_value(database, "language");
    const std::string revision =
        read_meta_value(database, "subtitle_revision");
    sqlite3_close_v2(database);
    if (language.empty() || revision.empty()) {
        return std::nullopt;
    }
    return std::make_pair(language, revision);
}

std::optional<ResourceCoverage> read_coverage(const std::filesystem::path& path) {
    const std::string utf8_path = path_to_utf8(std::filesystem::absolute(path));
    if (utf8_path.empty()) {
        return std::nullopt;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(utf8_path.c_str(), &database,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK ||
        database == nullptr) {
        if (database != nullptr) {
            sqlite3_close_v2(database);
        }
        return std::nullopt;
    }
    sqlite3_stmt* statement = nullptr;
    const bool prepared =
        sqlite3_prepare_v2(database,
                           "SELECT COUNT(*), "
                           "SUM(CASE WHEN zh IS NOT NULL AND zh <> '' "
                           "THEN 1 ELSE 0 END), "
                           "SUM(CASE WHEN zh IS NULL OR zh = '' "
                           "THEN 1 ELSE 0 END) "
                           "FROM subtitle_cue",
                           -1, &statement, nullptr) == SQLITE_OK &&
        statement != nullptr;
    std::optional<ResourceCoverage> coverage;
    if (prepared && sqlite3_step(statement) == SQLITE_ROW) {
        coverage = ResourceCoverage{
            static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0)),
            static_cast<std::uint64_t>(sqlite3_column_int64(statement, 1)),
            static_cast<std::uint64_t>(sqlite3_column_int64(statement, 2)),
        };
    }
    sqlite3_finalize(statement);
    sqlite3_close_v2(database);
    return coverage;
}

}  // namespace

LanguagePackStatus list_language_pack_directory(
    const std::filesystem::path& directory,
    const std::map<std::string, ExpectedIdentity>& expected_by_resource,
    LanguagePackCatalog& out) {
    std::error_code probe_error;
    if (!std::filesystem::is_directory(directory, probe_error) || probe_error) {
        out.rejected_paths.push_back(directory.generic_string());
        return LanguagePackStatus::rejected;
    }

    LanguagePackEntry entry;
    entry.path = directory;
    entry.expected_by_resource = expected_by_resource;

    std::string locale;
    std::string subtitle_revision;
    std::string manifest_updated_at;
    const bool manifest_ok =
        parse_pack_manifest(directory, locale, subtitle_revision,
                            manifest_updated_at);
    if (manifest_ok) {
        entry.locale = locale;
        entry.subtitle_revision = subtitle_revision;
    }

    std::set<std::string> seen_resources;
    std::filesystem::file_time_type latest_resource_time{};
    bool has_resource_time = false;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        std::error_code item_error;
        if (!item.is_regular_file(item_error) || item_error) {
            continue;
        }
        if (item.path().extension() != ".sqlite") {
            continue;
        }
        const std::string resource_id = item.path().stem().generic_string();
        if (!seen_resources.insert(resource_id).second) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }
        const auto expected = expected_by_resource.find(resource_id);
        if (expected == expected_by_resource.end()) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }
        std::optional<SubtitlePack> pack;
        if (SubtitlePack::open(item.path(), expected->second, pack) !=
            ResourceError::none) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }
        const std::optional<std::pair<std::string, std::string>> metadata =
            read_pack_metadata(item.path());
        if (!metadata.has_value() || metadata->first != entry.locale ||
            metadata->second != entry.subtitle_revision) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }

        LanguagePackResource resource;
        resource.resource_id = expected->second.resource_id;
        resource.audio_revision = expected->second.audio_revision;
        resource.path = item.path();
        std::error_code file_error;
        resource.size_bytes =
            std::filesystem::file_size(item.path(), file_error);
        if (file_error) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }
        const auto resource_time =
            std::filesystem::last_write_time(item.path(), file_error);
        if (!file_error) {
            if (!has_resource_time || resource_time > latest_resource_time) {
                latest_resource_time = resource_time;
                has_resource_time = true;
            }
        }
        entry.size_bytes += resource.size_bytes;
        const std::optional<ResourceCoverage> coverage = read_coverage(item.path());
        if (!coverage.has_value()) {
            entry.rejected_resources.push_back(resource_id);
            continue;
        }
        resource.total_cues = coverage->total_cues;
        resource.translated_cues = coverage->translated_cues;
        resource.untranslated_cues = coverage->untranslated_cues;
        entry.total_cues += coverage->total_cues;
        entry.translated_cues += coverage->translated_cues;
        entry.untranslated_cues += coverage->untranslated_cues;
        entry.resources.push_back(std::move(resource));
    }

    entry.updated_at = !manifest_updated_at.empty()
                           ? manifest_updated_at
                           : (has_resource_time ? timestamp_of(latest_resource_time)
                                                : std::string{});
    if (!manifest_ok) {
        entry.rejected_resources.push_back("pack.json");
    }
    entry.active =
        manifest_ok && entry.rejected_resources.empty() &&
        entry.resources.size() == expected_by_resource.size();
    if (!manifest_ok) {
        out.packs.push_back(std::move(entry));
        out.rejected_paths.push_back(directory.generic_string());
        return LanguagePackStatus::rejected;
    }
    std::string directory_key = directory.generic_string();
    for (const LanguagePackEntry& existing : out.packs) {
        if (existing.path.generic_string() == directory_key) {
            out.rejected_paths.push_back(directory_key);
            return LanguagePackStatus::rejected;
        }
    }
    if (!entry.active) {
        const LanguagePackStatus result =
            entry.rejected_resources.empty() ? LanguagePackStatus::listed
                                             : LanguagePackStatus::rejected;
        out.rejected_paths.push_back(directory.generic_string());
        out.packs.push_back(std::move(entry));
        return result;
    }
    out.packs.push_back(std::move(entry));
    return LanguagePackStatus::listed;
}

}  // namespace leonidaradio::resources
