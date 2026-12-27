#include "leonidaradio/resources/language_pack_catalog.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <string>

namespace {

using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::LanguagePackCatalog;
using leonidaradio::resources::LanguagePackStatus;
using leonidaradio::resources::list_language_pack_directory;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path source_root() {
    return std::filesystem::canonical(std::filesystem::path(LEONIDARADIO_REPO_ROOT_DIR));
}

std::filesystem::path test_output() {
    return std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR);
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(static_cast<bool>(output), "test fixture is written");
}

std::filesystem::path prepare_external_directory() {
    const std::filesystem::path directory = test_output() / "external-language-pack";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const std::filesystem::path fixture_root =
        source_root() / "native" / "resources" / "tests" / "fixtures";
    std::filesystem::copy_file(
        fixture_root / "official_demo_native_identity.sqlite",
        directory / "radio.sqlite",
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(
        fixture_root / "official_demo_music_identity.sqlite",
        directory / "music.sqlite",
        std::filesystem::copy_options::overwrite_existing);
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    std::filesystem::create_directories(directory / "catalog");
    std::filesystem::copy(
        source_root() / "native" / "resources" / "tests" / "fixtures" / "catalog" / "radio",
        directory / "catalog" / "radio",
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
    return directory;
}

std::map<std::string, ExpectedIdentity> valid_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

void test_lists_valid_external_pack_read_only() {
    const std::filesystem::path directory = prepare_external_directory();
    const std::filesystem::path radio = directory / "radio.sqlite";
    const std::filesystem::path manifest = directory / "pack.json";
    const std::string radio_before = read_file(radio);
    const std::string manifest_before = read_file(manifest);
    const std::uintmax_t radio_bytes = std::filesystem::file_size(radio);
    const std::uintmax_t music_bytes = std::filesystem::file_size(directory / "music.sqlite");

    LanguagePackCatalog catalog;
    const auto expected = valid_expected();
    const LanguagePackStatus status = list_language_pack_directory(directory, expected, catalog);

    expect(status == LanguagePackStatus::listed, "valid external language pack is listed");
    expect(catalog.rejected_paths.empty(), "valid external language pack is not rejected");
    expect(catalog.packs.size() == 1, "directory exposes one language pack aggregated by locale");
    if (catalog.packs.size() != 1) {
        return;
    }
    const auto& pack = catalog.packs.front();
    expect(pack.locale == "es-419", "pack locale comes from independent pack.json");
    expect(pack.subtitle_revision == "1.4.2", "pack version comes from independent pack.json");
    expect(pack.path == directory, "pack path points to the external directory");
    expect(pack.size_bytes == radio_bytes + music_bytes, "pack size sums resource databases");
    expect(pack.updated_at.empty() || pack.updated_at == "2026-12-27T00:00:00Z",
           "pack updated time is reported when available");
    const auto& catalog_radio = pack.expected_by_resource.at("radio");
    const auto& catalog_music = pack.expected_by_resource.at("music");
    expect(pack.expected_by_resource.size() == expected.size() &&
               catalog_radio.resource_id == "radio" &&
               catalog_radio.audio_revision == "demo-audio-rev-v1" &&
               catalog_music.resource_id == "music" &&
               catalog_music.audio_revision == "demo-audio-rev-v1",
           "pack retains independent expected identity per resource");
    expect(pack.resources.size() == 2, "all resources in the language pack are listed");
    expect(pack.rejected_resources.empty(), "no valid resource is rejected");
    expect(pack.active, "complete pack is active");
    expect(pack.total_cues == 10, "pack coverage totals cues across resources");
    expect(pack.translated_cues == 8, "pack coverage totals translated cues across resources");
    expect(pack.untranslated_cues == 2, "pack coverage totals untranslated cues across resources");
    for (const auto& resource : pack.resources) {
        expect(!resource.audio_revision.empty(), "resource audio revision is reported");
        expect(resource.total_cues == 5 && resource.translated_cues == 4 && resource.untranslated_cues == 1,
               "resource coverage reflects actual translated rows");
    }
    expect(read_file(radio) == radio_before, "external database bytes remain unchanged");
    expect(read_file(manifest) == manifest_before, "external pack.json bytes remain unchanged");
}

void test_rejects_corrupt_pack_without_writing_external_files() {
    const std::filesystem::path directory = prepare_external_directory();
    const std::filesystem::path radio = directory / "radio.sqlite";
    const std::string corrupt = "not a sqlite database";
    write_file(radio, corrupt);
    const std::string manifest_before = read_file(directory / "pack.json");

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(directory, valid_expected(), catalog);

    expect(status == LanguagePackStatus::rejected, "corrupt language pack is rejected");
    expect(catalog.packs.size() == 1, "corrupt external pack remains visible for repair");
    if (catalog.packs.size() == 1) {
        expect(!catalog.packs.front().active, "corrupt pack is not active");
        expect(catalog.packs.front().rejected_resources.size() == 1,
               "corrupt resource is reported instead of silently dropped");
    }
    expect(read_file(radio) == corrupt, "corrupt external database bytes remain unchanged");
    expect(read_file(directory / "pack.json") == manifest_before,
           "external pack.json bytes remain unchanged");
}

void test_lists_partial_pack_as_active_with_actual_query() {
    const std::filesystem::path directory = prepare_external_directory();
    std::filesystem::remove(directory / "music.sqlite");

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(directory, valid_expected(), catalog);

    expect(status == LanguagePackStatus::listed, "partial pack is still listed");
    expect(catalog.rejected_paths.empty(), "partial pack is not in rejected_paths");
    expect(catalog.packs.size() == 1, "partial pack appears in the catalog");
    if (catalog.packs.size() == 1) {
        const auto& pack = catalog.packs.front();
        expect(pack.resources.size() == 1 && pack.resources.front().resource_id == "radio",
               "partial pack lists only the present resource");
        expect(pack.rejected_resources.empty(), "missing optional resource is not a rejected file");
        expect(pack.active, "partial pack with valid present resources is active");
        expect(pack.total_cues == 5 && pack.translated_cues == 4 &&
                   pack.untranslated_cues == 1,
               "partial pack coverage reflects actual rows");
        std::optional<leonidaradio::resources::SubtitlePack> subtitle_pack;
        expect(leonidaradio::resources::SubtitlePack::open(
                   pack.resources.front().path,
                   pack.expected_by_resource.at("radio"),
                   subtitle_pack) == leonidaradio::resources::ResourceError::none,
               "partial pack exposes its present resource for actual subtitle queries");
        if (subtitle_pack.has_value()) {
            leonidaradio::resources::QueryResult result;
            expect(subtitle_pack->query_at_time("fictional_demo_radio_01", 1.0, result) ==
                       leonidaradio::resources::ResourceError::none &&
                       result.ok() && !result.cue->translated_text.empty() &&
                       result.cue->source_text == "You're listening to the night shift.",
                   "partial pack returns the actual translated cue");
        }
    }
}

void test_rejects_wrong_identity_and_duplicate_paths() {
    const std::filesystem::path directory = prepare_external_directory();
    LanguagePackCatalog catalog;

    std::map<std::string, ExpectedIdentity> wrong_revision = valid_expected();
    wrong_revision.at("radio").audio_revision = "other-audio-rev";
    LanguagePackStatus status =
        list_language_pack_directory(directory, wrong_revision, catalog);
    expect(status == LanguagePackStatus::rejected, "wrong audio revision is rejected");
    expect(catalog.packs.size() == 1 && !catalog.packs.front().active &&
               catalog.packs.front().rejected_resources.size() == 1,
           "wrong revision reports the rejected resource");

    catalog = LanguagePackCatalog{};
    std::map<std::string, ExpectedIdentity> wrong_resource = valid_expected();
    wrong_resource.at("radio").resource_id = "police";
    status = list_language_pack_directory(directory, wrong_resource, catalog);
    expect(status == LanguagePackStatus::rejected, "wrong expected resource is rejected");
    expect(catalog.packs.size() == 1 && !catalog.packs.front().active &&
               catalog.packs.front().rejected_resources.size() == 1,
           "wrong resource identity is reported");

    catalog = LanguagePackCatalog{};
    status = list_language_pack_directory(directory, valid_expected(), catalog);
    expect(status == LanguagePackStatus::listed, "first directory listing succeeds");
    status = list_language_pack_directory(directory, valid_expected(), catalog);
    expect(status == LanguagePackStatus::rejected, "duplicate directory path is rejected");
    expect(catalog.packs.size() == 1, "duplicate directory does not add a second pack");
}

void test_manifest_metadata_must_match_resource_databases() {
    const std::filesystem::path directory = prepare_external_directory();
    write_file(directory / "pack.json",
               "{\"schema_version\":1,\"locale\":\"fr-FR\",\"native_name\":\"Fran"
               "\xC3\xA7" "ais\",\"pack_tier\":\"approved\","
               "\"subtitle_revision\":\"1.4.2\"}\n");

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(directory, valid_expected(), catalog);

    expect(status == LanguagePackStatus::rejected, "locale mismatch is rejected");
    expect(catalog.packs.size() == 1 && !catalog.packs.front().active,
           "locale mismatch keeps the pack inactive");
}

void test_reuses_legacy_directory_without_pack_json() {
    const std::filesystem::path directory = prepare_external_directory();
    std::filesystem::remove(directory / "pack.json");
    const std::filesystem::path radio = directory / "radio.sqlite";
    const std::string radio_before = read_file(radio);

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(directory, valid_expected(), catalog);

    expect(status == LanguagePackStatus::listed, "legacy directory without pack.json is listed");
    expect(catalog.rejected_paths.empty(), "legacy directory without pack.json is not rejected");
    expect(catalog.packs.size() == 1, "legacy directory appears in the catalog");
    if (catalog.packs.size() == 1) {
        const auto& pack = catalog.packs.front();
        expect(pack.locale == "es-419", "legacy directory aggregates locale from resource meta");
        expect(pack.subtitle_revision == "1.4.2",
               "legacy directory aggregates subtitle_revision from resource meta");
        expect(pack.resources.size() == 2 && pack.rejected_resources.empty(),
               "legacy directory lists all valid resources");
        expect(pack.active, "legacy directory with consistent resources is active");
        expect(pack.total_cues == 10 && pack.translated_cues == 8 &&
                   pack.untranslated_cues == 2,
               "legacy directory reports actual coverage");
    }
    expect(read_file(radio) == radio_before, "legacy database bytes remain unchanged");
}

void test_rejects_corrupt_or_inconsistent_manifest() {
    const std::filesystem::path directory = prepare_external_directory();
    write_file(directory / "pack.json", "{not valid json");

    LanguagePackCatalog catalog;
    const LanguagePackStatus corrupt_status =
        list_language_pack_directory(directory, valid_expected(), catalog);
    expect(corrupt_status == LanguagePackStatus::rejected,
           "corrupt pack.json is rejected as a bad manifest");
    expect(catalog.packs.size() == 1 && !catalog.packs.front().active &&
               catalog.packs.front().rejected_resources.size() == 1 &&
               catalog.packs.front().rejected_resources.front() == "pack.json",
           "corrupt pack.json is reported as rejected resource");
    expect(catalog.rejected_paths.size() == 1,
           "corrupt pack.json rejects the directory path");

    std::filesystem::remove(directory / "pack.json");
    write_file(directory / "radio.sqlite", "not a sqlite database");
    catalog = LanguagePackCatalog{};
    const LanguagePackStatus inconsistent_status =
        list_language_pack_directory(directory, valid_expected(), catalog);
    expect(inconsistent_status == LanguagePackStatus::rejected,
           "inconsistent legacy resources without pack.json remain rejected");
    expect(catalog.packs.size() == 1 && !catalog.packs.front().active &&
               !catalog.packs.front().rejected_resources.empty(),
           "damaged legacy resource is reported as rejected");
}

void test_rejects_empty_directory_and_accepts_legacy_partial_pack() {
    const std::filesystem::path directory = test_output() / "empty-language-pack";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);

    LanguagePackCatalog catalog;
    const LanguagePackStatus status =
        list_language_pack_directory(directory, valid_expected(), catalog);
    expect(status == LanguagePackStatus::rejected, "empty directory is rejected");
    expect(catalog.packs.empty(), "empty directory is not exposed as an activatable pack");
    expect(catalog.rejected_paths.size() == 1, "empty directory path is rejected");

    const std::filesystem::path partial = prepare_external_directory();
    std::filesystem::remove(partial / "pack.json");
    catalog = LanguagePackCatalog{};
    const LanguagePackStatus partial_status =
        list_language_pack_directory(partial, valid_expected(), catalog);
    expect(partial_status == LanguagePackStatus::listed &&
               catalog.packs.size() == 1 && catalog.packs.front().active,
           "legacy directory with partial resource coverage stays active");
}

}  // namespace

int main() {
    test_lists_valid_external_pack_read_only();
    test_rejects_corrupt_pack_without_writing_external_files();
    test_lists_partial_pack_as_active_with_actual_query();
    test_rejects_wrong_identity_and_duplicate_paths();
    test_manifest_metadata_must_match_resource_databases();
    test_reuses_legacy_directory_without_pack_json();
    test_rejects_corrupt_or_inconsistent_manifest();
    test_rejects_empty_directory_and_accepts_legacy_partial_pack();
    if (failures != 0) {
        std::cerr << failures << " language pack catalog assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all language pack catalog tests passed\n";
    return EXIT_SUCCESS;
}
