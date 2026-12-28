#include "leonidaradio/resources/offline_pack_import.hpp"

#include "leonidaradio/resources/offline_archive.hpp"
#include "json.hpp"

#include "leonidaradio/resources/windows_path.hpp"

#include <Windows.h>

#include <bcrypt.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace leonidaradio::resources {

namespace {

struct ScopedFileHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;

    ~ScopedFileHandle() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

std::filesystem::path canonical_root(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path result = std::filesystem::weakly_canonical(path, error);
    return error ? std::filesystem::path{} : result;
}

bool is_under_root(const std::filesystem::path& candidate,
                   const std::filesystem::path& root) {
    if (candidate.empty() || root.empty()) {
        return false;
    }
    std::error_code error;
    const std::filesystem::path resolved_candidate =
        std::filesystem::weakly_canonical(candidate, error);
    if (error || resolved_candidate.empty()) {
        return false;
    }
    const std::filesystem::path resolved_root =
        std::filesystem::weakly_canonical(root, error);
    if (error || resolved_root.empty()) {
        return false;
    }
    auto candidate_part = resolved_candidate.begin();
    for (auto root_part = resolved_root.begin();
         root_part != resolved_root.end(); ++root_part, ++candidate_part) {
        if (candidate_part == resolved_candidate.end()) {
            return false;
        }
        const std::wstring left = candidate_part->wstring();
        const std::wstring right = root_part->wstring();
        if (CompareStringOrdinal(
                left.c_str(), static_cast<int>(left.size()),
                right.c_str(), static_cast<int>(right.size()), TRUE) !=
            CSTR_EQUAL) {
            return false;
        }
    }
    return candidate_part != resolved_candidate.end();
}

bool compute_sha256_handle(HANDLE file, std::string& hex_out) {
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        algorithm == nullptr) {
        return false;
    }
    HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0 ||
        hash == nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return false;
    }

    bool ok = true;
    std::uint8_t buffer[65536];
    while (ok) {
        DWORD read_bytes = 0;
        if (!ReadFile(file, buffer, sizeof(buffer), &read_bytes, nullptr)) {
            ok = false;
            break;
        }
        if (read_bytes == 0) {
            break;
        }
        if (BCryptHashData(hash, buffer, read_bytes, 0) != 0) {
            ok = false;
        }
    }

    std::uint8_t digest[32];
    bool finalized = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!finalized) {
        return false;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    hex_out.clear();
    hex_out.reserve(sizeof(digest) * 2);
    for (const std::uint8_t byte : digest) {
        hex_out.push_back(kHex[byte >> 4]);
        hex_out.push_back(kHex[byte & 0x0f]);
    }
    return true;
}

std::string path_to_utf8(const std::filesystem::path& path) {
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
}

bool read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream stream(extended_path(path), std::ios::binary);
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

struct ManifestFields {
    std::string locale;
    std::string native_name;
    std::string pack_tier;
    std::string subtitle_revision;
};

bool parse_manifest(const std::filesystem::path& path, ManifestFields& out) {
    std::string text;
    if (!read_text_file(path, text)) {
        return false;
    }
    JsonValue root;
    if (!JsonParser(text).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    std::int64_t schema_version = 0;
    if (!parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != 1 || !parse_string_field(root, "locale", out.locale) ||
        out.locale.empty() || !parse_string_field(root, "native_name", out.native_name) ||
        out.native_name.empty() || !parse_string_field(root, "pack_tier", out.pack_tier) ||
        out.pack_tier.empty() ||
        !parse_string_field(root, "subtitle_revision", out.subtitle_revision) ||
        out.subtitle_revision.empty()) {
        return false;
    }
    return true;
}

struct DatabaseMetadata {
    std::map<std::string, std::string> values;
};

bool read_database_metadata(const std::filesystem::path& path, DatabaseMetadata& out) {
    out.values.clear();
    const std::string utf8_path = extended_path_utf8(path);
    if (utf8_path.empty()) {
        return false;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(utf8_path.c_str(), &database,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK || database == nullptr) {
        if (database != nullptr) {
            sqlite3_close_v2(database);
        }
        return false;
    }
    sqlite3_stmt* statement = nullptr;
    bool integrity_ok = false;
    if (sqlite3_prepare_v2(database, "PRAGMA quick_check", -1, &statement, nullptr) ==
            SQLITE_OK &&
        statement != nullptr) {
        const int first_step = sqlite3_step(statement);
        if (first_step == SQLITE_ROW &&
            sqlite3_column_type(statement, 0) == SQLITE_TEXT) {
            const unsigned char* result = sqlite3_column_text(statement, 0);
            integrity_ok =
                result != nullptr &&
                std::string_view(reinterpret_cast<const char*>(result),
                                 static_cast<std::size_t>(
                                     sqlite3_column_bytes(statement, 0))) == "ok" &&
                sqlite3_step(statement) == SQLITE_DONE;
        }
    }
    sqlite3_finalize(statement);
    if (!integrity_ok) {
        sqlite3_close_v2(database);
        return false;
    }

    statement = nullptr;
    if (sqlite3_prepare_v2(database, "SELECT key, value FROM meta", -1, &statement,
                           nullptr) != SQLITE_OK || statement == nullptr) {
        sqlite3_close_v2(database);
        return false;
    }
    bool metadata_ok = true;
    int step_result = SQLITE_ROW;
    while (metadata_ok && (step_result = sqlite3_step(statement)) == SQLITE_ROW) {
        if (sqlite3_column_type(statement, 0) != SQLITE_TEXT ||
            sqlite3_column_type(statement, 1) != SQLITE_TEXT) {
            metadata_ok = false;
            break;
        }
        const unsigned char* key = sqlite3_column_text(statement, 0);
        const unsigned char* value = sqlite3_column_text(statement, 1);
        if (key == nullptr || value == nullptr) {
            metadata_ok = false;
            break;
        }
        std::string key_text(reinterpret_cast<const char*>(key),
                             static_cast<std::size_t>(sqlite3_column_bytes(statement, 0)));
        std::string value_text(
            reinterpret_cast<const char*>(value),
            static_cast<std::size_t>(sqlite3_column_bytes(statement, 1)));
        if (!out.values.emplace(std::move(key_text), std::move(value_text)).second) {
            metadata_ok = false;
            break;
        }
    }
    if (metadata_ok && step_result != SQLITE_DONE) {
        metadata_ok = false;
    }
    sqlite3_finalize(statement);
    sqlite3_close_v2(database);
    if (!metadata_ok) {
        out.values.clear();
    }
    return metadata_ok;
}

bool is_positive_integer(std::string_view value) {
    if (value.empty()) {
        return false;
    }
    for (const char character : value) {
        if (character < '0' || character > '9') {
            return false;
        }
    }
    return value != "0";
}

bool is_lowercase_sha256(std::string_view value) {
    if (value.size() != 64) {
        return false;
    }
    for (const char character : value) {
        const bool hex = (character >= '0' && character <= '9') ||
                         (character >= 'a' && character <= 'f');
        if (!hex) {
            return false;
        }
    }
    return true;
}

bool is_allowed_locale(std::string_view locale) {
    if (locale.empty()) {
        return false;
    }
    for (const char character : locale) {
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

bool verify_database_meta(const DatabaseMetadata& metadata,
                          const std::string& resource_id,
                          const ManifestFields& manifest,
                          const ExpectedIdentity& expected,
                          std::string& detail) {
    const auto get = [&metadata](const std::string& key) -> std::string {
        const auto found = metadata.values.find(key);
        return found == metadata.values.end() ? std::string{} : found->second;
    };
    if (get("schema_version") != "1" ||
        get("resource_id") != resource_id || get("language") != manifest.locale ||
        get("subtitle_revision") != manifest.subtitle_revision ||
        get("pack_tier") != manifest.pack_tier) {
        detail = "SQLite meta disagrees with manifest or expected schema for " + resource_id;
        return false;
    }
    const std::string subtitle_db_format = get("subtitle_db_format");
    const std::string resource_revision = get("resource_revision");
    const std::string structure_sha256 = get("structure_sha256");
    if ((!subtitle_db_format.empty() && subtitle_db_format != "1") ||
        (!resource_revision.empty() && !is_positive_integer(resource_revision)) ||
        (!structure_sha256.empty() && !is_lowercase_sha256(structure_sha256))) {
        detail = "invalid optional SQLite metadata for " + resource_id;
        return false;
    }
    if (expected.resource_id != resource_id || expected.audio_revision.empty() ||
        get("audio_revision") != expected.audio_revision) {
        detail = "independent ExpectedIdentity does not match " + resource_id;
        return false;
    }
    return true;
}

bool remove_tree(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::remove_all(extended_path(path), error);
    if (error) {
        return false;
    }
    std::error_code exists_error;
    return !std::filesystem::exists(extended_path(path), exists_error) &&
           !exists_error;
}

std::wstring random_token() {
    std::uint64_t value = 0;
    HANDLE handle = INVALID_HANDLE_VALUE;
    if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_RNG_ALGORITHM, nullptr, 0) != 0 ||
        handle == nullptr) {
        return {};
    }
    const bool ok = BCryptGenRandom(handle, reinterpret_cast<PUCHAR>(&value),
                                    sizeof(value), 0) == 0;
    BCryptCloseAlgorithmProvider(handle, 0);
    if (!ok) {
        return {};
    }
    std::wstring token;
    for (int index = 0; index < 16; ++index) {
        const std::uint8_t nibble = static_cast<std::uint8_t>((value >> (index * 4)) & 0x0fu);
        token.push_back(static_cast<wchar_t>(nibble < 10 ? L'0' + nibble : L'a' + nibble - 10));
    }
    return token;
}

std::filesystem::path make_staging_path(const std::filesystem::path& staging_root) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::wstring token = random_token();
        if (token.empty()) {
            return {};
        }
        const std::filesystem::path candidate =
            staging_root / (L"import-" + token + L".staging");
        std::error_code error;
        if (!std::filesystem::exists(extended_path(candidate), error) && !error) {
            return candidate;
        }
    }
    return {};
}

OfflinePackImportResult fail(OfflinePackImportError error, std::string detail) {
    OfflinePackImportResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

const char* resource_error_label(ResourceError error) {
    switch (error) {
        case ResourceError::none:
            return "none";
        case ResourceError::open_failed:
            return "open_failed";
        case ResourceError::invalid_schema:
            return "invalid_schema";
        case ResourceError::resource_mismatch:
            return "resource_mismatch";
        case ResourceError::audio_revision_mismatch:
            return "audio_revision_mismatch";
        case ResourceError::identity_unavailable:
            return "identity_unavailable";
        case ResourceError::identity_mismatch:
            return "identity_mismatch";
        case ResourceError::query_failed:
            return "query_failed";
        case ResourceError::language_mismatch:
            return "language_mismatch";
    }
    return "unknown";
}

struct PackVerification {
    OfflinePackImportError error = OfflinePackImportError::none;
    std::string detail;
    ManifestFields manifest;
    LanguagePackEntry pack;
};

PackVerification verification_failure(OfflinePackImportError error,
                                      std::string detail) {
    PackVerification result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

struct ResourceFile {
    std::string resource_id;
    std::filesystem::path path;
};

PackVerification verify_language_directory(
    const std::filesystem::path& language_directory,
    const std::string& directory_locale,
    const std::map<std::string, ExpectedIdentity>& expected_by_resource,
    const std::string& expected_subtitle_revision,
    const std::vector<std::string>* expected_zip_resources) {
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(language_directory), error) ||
        error) {
        return verification_failure(OfflinePackImportError::archive_failed,
                                    "language directory is missing or unreadable");
    }
    const std::filesystem::path manifest_path = language_directory / "pack.json";
    if (!std::filesystem::is_regular_file(extended_path(manifest_path), error) ||
        error) {
        return verification_failure(OfflinePackImportError::invalid_manifest,
                                    "pack.json is missing from language directory");
    }
    ManifestFields manifest;
    if (!parse_manifest(manifest_path, manifest) || !is_allowed_locale(manifest.locale)) {
        return verification_failure(OfflinePackImportError::invalid_manifest,
                                    "pack.json is invalid");
    }
    if (manifest.locale != directory_locale) {
        return verification_failure(
            OfflinePackImportError::invalid_manifest,
            "pack.json locale disagrees with language directory " + directory_locale);
    }
    if (!expected_subtitle_revision.empty() &&
        manifest.subtitle_revision != expected_subtitle_revision) {
        return verification_failure(
            OfflinePackImportError::version_mismatch,
            "pack.json subtitle_revision " + manifest.subtitle_revision +
                " disagrees with the independent expected subtitle_revision " +
                expected_subtitle_revision);
    }

    std::vector<ResourceFile> resource_files;
    std::error_code iteration_error;
    for (std::filesystem::directory_iterator iterator(
             extended_path(language_directory), iteration_error),
         end;
         !iteration_error && iterator != end; iterator.increment(iteration_error)) {
        const auto& entry = *iterator;
        std::error_code entry_error;
        const std::string filename = path_to_utf8(entry.path().filename());
        if (filename.empty() || entry.is_symlink(entry_error) || entry_error) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "unexpected link or entry in language directory");
        }
        if (!entry.is_regular_file(entry_error) || entry_error) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "unexpected non-file entry in language directory: " + filename);
        }
        if (filename == "pack.json") {
            continue;
        }
        if (entry.path().extension() != ".sqlite") {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "unexpected file in language directory: " + filename);
        }
        const std::string resource_id = path_to_utf8(entry.path().stem());
        if (resource_id.empty()) {
            return verification_failure(OfflinePackImportError::archive_failed,
                                        "invalid SQLite resource filename: " + filename);
        }
        resource_files.push_back(ResourceFile{resource_id, plain_path(entry.path())});
    }
    if (iteration_error) {
        return verification_failure(OfflinePackImportError::archive_failed,
                                    "cannot inspect language directory");
    }
    std::sort(resource_files.begin(), resource_files.end(),
              [](const ResourceFile& left, const ResourceFile& right) {
                  return left.resource_id < right.resource_id;
              });
    std::set<std::string> actual_resources;
    for (const ResourceFile& resource : resource_files) {
        if (!actual_resources.insert(resource.resource_id).second) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "duplicate SQLite resource in language directory: " + resource.resource_id);
        }
    }
    if (expected_zip_resources != nullptr) {
        std::set<std::string> zip_resources;
        for (const std::string& resource_id : *expected_zip_resources) {
            if (!zip_resources.insert(resource_id).second) {
                return verification_failure(
                    OfflinePackImportError::archive_failed,
                    "duplicate resource in ZIP: " + resource_id);
            }
        }
        if (zip_resources != actual_resources) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "extracted SQLite files disagree with ZIP member list");
        }
    }
    if (resource_files.empty()) {
        return verification_failure(
            OfflinePackImportError::catalog_rejected,
            "language pack contains no SQLite resources");
    }

    for (const ResourceFile& resource : resource_files) {
        const auto expected = expected_by_resource.find(resource.resource_id);
        if (expected == expected_by_resource.end()) {
            return verification_failure(
                OfflinePackImportError::identity_unavailable,
                "no independent ExpectedIdentity for resource " + resource.resource_id);
        }
        if (expected->second.resource_id != resource.resource_id ||
            expected->second.audio_revision.empty()) {
            return verification_failure(
                OfflinePackImportError::identity_unavailable,
                "invalid independent ExpectedIdentity for resource " + resource.resource_id);
        }
        ResourceError open_error = ResourceError::none;
        {
            std::optional<SubtitlePack> pack;
            open_error = SubtitlePack::open(resource.path, expected->second, pack);
            if (open_error == ResourceError::none && !pack.has_value()) {
                open_error = ResourceError::open_failed;
            }
        }
        if (open_error != ResourceError::none) {
            return verification_failure(
                OfflinePackImportError::identity_unavailable,
                "SubtitlePack rejected resource " + resource.resource_id + " (" +
                    resource_error_label(open_error) + ")");
        }
        DatabaseMetadata metadata;
        if (!read_database_metadata(resource.path, metadata)) {
            return verification_failure(
                OfflinePackImportError::metadata_mismatch,
                "SQLite integrity or metadata check failed for " + resource.resource_id);
        }
        std::string detail;
        if (!verify_database_meta(metadata, resource.resource_id, manifest,
                                  expected->second, detail)) {
            return verification_failure(OfflinePackImportError::metadata_mismatch,
                                        detail);
        }
    }

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(language_directory, expected_by_resource, catalog);
    if (status != LanguagePackStatus::listed || !catalog.rejected_paths.empty() ||
        catalog.packs.size() != 1 || !catalog.packs.front().active ||
        !catalog.packs.front().rejected_resources.empty()) {
        std::string detail = "catalog rejected language pack";
        if (!catalog.packs.empty() && !catalog.packs.front().rejected_resources.empty()) {
            detail += ": ";
            for (std::size_t index = 0;
                 index < catalog.packs.front().rejected_resources.size(); ++index) {
                if (index != 0) {
                    detail += ", ";
                }
                detail += catalog.packs.front().rejected_resources[index];
            }
        }
        return verification_failure(OfflinePackImportError::catalog_rejected,
                                    std::move(detail));
    }
    LanguagePackEntry pack = std::move(catalog.packs.front());
    if (pack.locale != manifest.locale ||
        pack.subtitle_revision != manifest.subtitle_revision ||
        pack.resources.size() != resource_files.size()) {
        return verification_failure(
            OfflinePackImportError::catalog_rejected,
            "catalog metadata disagrees with manifest or SQLite resource set");
    }
    pack.active = false;
    PackVerification verified;
    verified.manifest = std::move(manifest);
    verified.pack = std::move(pack);
    return verified;
}

PackVerification verify_pack_root(
    const std::filesystem::path& pack_root,
    const std::string& expected_language,
    const std::map<std::string, ExpectedIdentity>& expected_by_resource,
    const std::string& expected_subtitle_revision,
    const std::vector<std::string>* expected_zip_resources) {
    std::error_code error;
    if (std::filesystem::is_symlink(extended_path(pack_root), error) || error ||
        !std::filesystem::is_directory(extended_path(pack_root), error) || error) {
        return verification_failure(OfflinePackImportError::archive_failed,
                                    "pack root is missing, linked, or not a directory");
    }
    std::optional<std::filesystem::path> language_directory;
    std::error_code iteration_error;
    for (std::filesystem::directory_iterator iterator(extended_path(pack_root),
                                                     iteration_error),
         end;
         !iteration_error && iterator != end; iterator.increment(iteration_error)) {
        const auto& entry = *iterator;
        std::error_code entry_error;
        const std::string name = path_to_utf8(entry.path().filename());
        if (entry.is_symlink(entry_error) || entry_error ||
            !entry.is_directory(entry_error) || entry_error) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "pack root contains unexpected entry: " + name);
        }
        if (language_directory.has_value()) {
            return verification_failure(
                OfflinePackImportError::archive_failed,
                "pack root contains multiple language directories");
        }
        language_directory = plain_path(entry.path());
    }
    if (iteration_error) {
        return verification_failure(OfflinePackImportError::archive_failed,
                                    "cannot inspect pack root");
    }
    if (!language_directory.has_value()) {
        return verification_failure(OfflinePackImportError::archive_failed,
                                    "pack root contains no language directory");
    }
    const std::string directory_locale =
        path_to_utf8(language_directory->filename());
    if (!expected_language.empty() && directory_locale != expected_language) {
        return verification_failure(
            OfflinePackImportError::archive_failed,
            "language directory disagrees with ZIP language");
    }
    return verify_language_directory(*language_directory, directory_locale,
                                     expected_by_resource,
                                     expected_subtitle_revision,
                                     expected_zip_resources);
}

OfflinePackImportResult verify_existing_snapshot(
    const std::filesystem::path& snapshot_path,
    const std::string& archive_sha256,
    const std::map<std::string, ExpectedIdentity>& expected_by_resource,
    const std::string& expected_subtitle_revision) {
    PackVerification verification =
        verify_pack_root(snapshot_path, std::string{}, expected_by_resource,
                         expected_subtitle_revision, nullptr);
    if (verification.error != OfflinePackImportError::none) {
        return fail(OfflinePackImportError::snapshot_exists,
                    "target snapshot exists and must not be overwritten or deleted: " +
                        verification.detail);
    }
    OfflinePackImportResult verified;
    verified.error = OfflinePackImportError::none;
    verified.archive_sha256 = archive_sha256;
    verified.snapshot_path = verification.pack.path;
    verified.pack = std::move(verification.pack);
    verified.pack.active = false;
    verified.already_installed = true;
    return verified;
}

bool rebase_pack_paths(LanguagePackEntry& pack,
                       const std::filesystem::path& old_language_directory,
                       const std::filesystem::path& new_language_directory) {
    for (LanguagePackResource& resource : pack.resources) {
        const std::filesystem::path relative =
            resource.path.lexically_relative(old_language_directory);
        if (relative.empty() || relative.is_absolute() ||
            relative.has_parent_path()) {
            return false;
        }
        resource.path = new_language_directory / relative;
    }
    pack.path = new_language_directory;
    return true;
}

bool files_have_equal_content(const std::filesystem::path& left_path,
                              const std::filesystem::path& right_path) {
    std::error_code error;
    const std::uintmax_t left_size =
        std::filesystem::file_size(extended_path(left_path), error);
    if (error) {
        return false;
    }
    const std::uintmax_t right_size =
        std::filesystem::file_size(extended_path(right_path), error);
    if (error || left_size != right_size) {
        return false;
    }

    ScopedFileHandle left;
    ScopedFileHandle right;
    left.handle = CreateFileW(
        extended_path(left_path).wstring().c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    right.handle = CreateFileW(
        extended_path(right_path).wstring().c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    std::string left_hash;
    std::string right_hash;
    return compute_sha256_handle(left.handle, left_hash) &&
           compute_sha256_handle(right.handle, right_hash) &&
           left_hash == right_hash;
}

struct LanguageFile {
    std::string name;
    std::filesystem::path path;
};

bool list_language_files(const std::filesystem::path& language_directory,
                         std::vector<LanguageFile>& files,
                         std::string& detail) {
    files.clear();
    std::error_code error;
    for (std::filesystem::directory_iterator iterator(
             extended_path(language_directory), error),
         end;
         !error && iterator != end; iterator.increment(error)) {
        const auto& entry = *iterator;
        std::error_code entry_error;
        if (entry.is_symlink(entry_error) || entry_error ||
            !entry.is_regular_file(entry_error) || entry_error) {
            detail = "snapshot contains an unexpected or linked entry";
            return false;
        }
        files.push_back(LanguageFile{path_to_utf8(entry.path().filename()),
                                     plain_path(entry.path())});
    }
    if (error) {
        detail = "cannot inspect snapshot language directory";
        return false;
    }
    std::sort(files.begin(), files.end(),
              [](const LanguageFile& left, const LanguageFile& right) {
                  return left.name < right.name;
              });
    return true;
}

bool snapshot_content_matches(
    const std::filesystem::path& source_language_directory,
    const std::filesystem::path& snapshot_language_directory,
    std::string& detail) {
    std::vector<LanguageFile> source_files;
    std::vector<LanguageFile> snapshot_files;
    if (!list_language_files(source_language_directory, source_files, detail) ||
        !list_language_files(snapshot_language_directory, snapshot_files, detail)) {
        return false;
    }
    if (source_files.size() != snapshot_files.size()) {
        detail = "snapshot content disagrees with source ZIP: file set differs";
        return false;
    }
    for (std::size_t index = 0; index < source_files.size(); ++index) {
        if (source_files[index].name != snapshot_files[index].name) {
            detail = "snapshot content disagrees with source ZIP at " +
                     snapshot_files[index].name;
            return false;
        }
        if (!files_have_equal_content(source_files[index].path,
                                      snapshot_files[index].path)) {
            detail = "snapshot content disagrees with source ZIP at " +
                     source_files[index].name;
            return false;
        }
    }
    return true;
}

}  // namespace

OfflinePackImportResult import_offline_pack(const OfflinePackImportRequest& request) {
    const std::filesystem::path managed_root = canonical_root(request.managed_resources_root);
    const std::filesystem::path archive_path = canonical_root(request.archive_path);
    if (managed_root.empty() || archive_path.empty() ||
        request.expected_by_resource.empty()) {
        return fail(OfflinePackImportError::invalid_input,
                    "managed resources root, ZIP path and independent expected identities are required");
    }

    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(managed_root), error) || error) {
        return fail(OfflinePackImportError::invalid_input,
                    "managed resources root is not a directory");
    }
    if (!std::filesystem::is_regular_file(extended_path(archive_path), error) ||
        error) {
        return fail(OfflinePackImportError::invalid_input, "ZIP path is not a regular file");
    }

    const std::filesystem::path languages_root = managed_root / "languages";
    const std::filesystem::path snapshots_root = languages_root / "snapshots";
    const std::filesystem::path staging_root = languages_root / ".staging";
    if (!is_under_root(languages_root, managed_root) ||
        !is_under_root(snapshots_root, managed_root) ||
        !is_under_root(staging_root, managed_root)) {
        return fail(
            OfflinePackImportError::invalid_input,
            "managed resources path crosses a link or reparse point outside managed root");
    }

    ScopedFileHandle archive_file;
    archive_file.handle = CreateFileW(
        extended_path(archive_path).wstring().c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (archive_file.handle == INVALID_HANDLE_VALUE) {
        return fail(OfflinePackImportError::install_failed,
                    "cannot open ZIP as a stable input");
    }

    OfflinePackImportResult result;
    if (!compute_sha256_handle(archive_file.handle, result.archive_sha256)) {
        return fail(OfflinePackImportError::install_failed, "cannot hash ZIP contents");
    }
    const std::filesystem::path snapshot_path = snapshots_root / result.archive_sha256;
    if (!is_under_root(snapshot_path, managed_root)) {
        return fail(
            OfflinePackImportError::invalid_input,
            "managed snapshot target crosses a link or reparse point outside managed root");
    }

    std::filesystem::create_directories(extended_path(snapshots_root), error);
    if (error) {
        return fail(OfflinePackImportError::install_failed,
                    "cannot create managed snapshot directory");
    }
    std::filesystem::create_directories(extended_path(staging_root), error);
    if (error) {
        return fail(OfflinePackImportError::install_failed,
                    "cannot create managed staging directory");
    }
    if (!is_under_root(snapshots_root, managed_root) ||
        !is_under_root(staging_root, managed_root)) {
        return fail(
            OfflinePackImportError::invalid_input,
            "managed directories cross a link or reparse point outside managed root");
    }

    std::filesystem::path staging_directory;
    OfflineArchiveResult extracted;
    bool extraction_succeeded = false;
    for (int attempt = 0; attempt < 16; ++attempt) {
        staging_directory = make_staging_path(staging_root);
        if (staging_directory.empty() ||
            !is_under_root(staging_directory, staging_root)) {
            return fail(OfflinePackImportError::install_failed,
                        "cannot allocate isolated staging directory");
        }
        extracted = OfflineArchiveResult{};
        const OfflineArchiveError extract_error =
            extract_official_pack(archive_path, staging_directory, extracted);
        if (extract_error == OfflineArchiveError::staging_exists) {
            continue;
        }
        if (extract_error != OfflineArchiveError::none) {
            if (extract_error == OfflineArchiveError::cleanup_failed) {
                return fail(OfflinePackImportError::cleanup_failed,
                            "official ZIP extraction cleanup failed");
            }
            return fail(OfflinePackImportError::archive_failed,
                        "official ZIP extraction failed");
        }
        extraction_succeeded = true;
        break;
    }
    if (!extraction_succeeded) {
        return fail(OfflinePackImportError::install_failed,
                    "cannot allocate unique staging directory");
    }

    const auto cleanup = [&](OfflinePackImportError code, std::string detail) {
        if (!is_under_root(staging_directory, staging_root) ||
            !remove_tree(staging_directory)) {
            return fail(OfflinePackImportError::cleanup_failed,
                        "staging cleanup failed: " + detail);
        }
        return fail(code, std::move(detail));
    };

    if (!is_under_root(extracted.language_directory, staging_directory) ||
        extracted.language == ".." || extracted.language == ".") {
        return cleanup(OfflinePackImportError::archive_failed,
                       "extracted language directory escapes staging");
    }

    PackVerification verification =
        verify_pack_root(staging_directory, extracted.language,
                         request.expected_by_resource,
                         request.expected_subtitle_revision,
                         &extracted.resource_ids);
    if (verification.error != OfflinePackImportError::none) {
        return cleanup(verification.error, verification.detail);
    }

    const std::filesystem::path installed_language_directory =
        snapshot_path / verification.manifest.locale;
    LanguagePackEntry installed_pack = verification.pack;
    if (!rebase_pack_paths(installed_pack, verification.pack.path,
                           installed_language_directory)) {
        return cleanup(OfflinePackImportError::install_failed,
                       "cannot map verified resources to final snapshot");
    }

    const auto finish_with_existing = [&]() {
        OfflinePackImportResult existing = verify_existing_snapshot(
            snapshot_path, result.archive_sha256, request.expected_by_resource,
            request.expected_subtitle_revision);
        if (existing.error == OfflinePackImportError::none) {
            std::string comparison_detail;
            if (!snapshot_content_matches(verification.pack.path,
                                          existing.pack.path,
                                          comparison_detail)) {
                existing = fail(
                    OfflinePackImportError::snapshot_exists,
                    "target snapshot exists and must not be overwritten or deleted: " +
                        comparison_detail);
            }
        }
        if (!is_under_root(staging_directory, staging_root) ||
            !remove_tree(staging_directory)) {
            return fail(OfflinePackImportError::cleanup_failed,
                        "staging cleanup failed after verifying existing snapshot");
        }
        return existing;
    };

    std::error_code snapshot_error;
    const bool snapshot_present =
        std::filesystem::exists(extended_path(snapshot_path), snapshot_error);
    if (snapshot_error) {
        return cleanup(OfflinePackImportError::install_failed,
                       "cannot inspect managed snapshot target");
    }
    if (snapshot_present) {
        return finish_with_existing();
    }

    std::filesystem::rename(extended_path(staging_directory),
                            extended_path(snapshot_path), error);
    if (error) {
        std::error_code target_error;
        const bool target_exists =
            std::filesystem::exists(extended_path(snapshot_path), target_error);
        if (!target_error && target_exists) {
            return finish_with_existing();
        }
        return cleanup(OfflinePackImportError::install_failed,
                       "atomic snapshot rename failed");
    }

    OfflinePackImportResult verified;
    verified.error = OfflinePackImportError::none;
    verified.archive_sha256 = std::move(result.archive_sha256);
    verified.snapshot_path = installed_language_directory;
    verified.pack = std::move(installed_pack);
    verified.pack.active = false;
    verified.already_installed = false;
    return verified;
}

}  // namespace leonidaradio::resources
