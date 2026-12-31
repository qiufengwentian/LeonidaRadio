#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::LanguagePackManager;
using leonidaradio::resources::ManagerError;
using leonidaradio::resources::ManagerSnapshot;
using leonidaradio::resources::QueryResult;
using leonidaradio::resources::ResourceError;
using leonidaradio::resources::extended_path;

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
    std::ifstream input(extended_path(path), std::ios::binary);
    if (!input) {
        std::cerr << "FAIL: cannot read fixture file " << path.string() << '\n';
        ++failures;
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

bool create_fixture_directory(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::create_directories(extended_path(directory), error);
    if (error) {
        std::cerr << "FAIL: cannot create fixture directory "
                  << directory.string() << ": " << error.message() << '\n';
        ++failures;
        return false;
    }
    return true;
}

bool remove_fixture_tree(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::remove_all(extended_path(directory), error);
    if (error) {
        std::cerr << "FAIL: cannot remove fixture directory "
                  << directory.string() << ": " << error.message() << '\n';
        ++failures;
        return false;
    }
    return true;
}

bool fixture_exists(const std::filesystem::path& path) {
    std::error_code error;
    const bool exists = std::filesystem::exists(extended_path(path), error);
    if (error) {
        std::cerr << "FAIL: cannot inspect fixture path "
                  << path.string() << ": " << error.message() << '\n';
        ++failures;
        return false;
    }
    return exists;
}

std::filesystem::path canonical_fixture_path(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path canonical =
        std::filesystem::canonical(extended_path(path), error);
    if (error) {
        std::cerr << "FAIL: cannot resolve fixture path "
                  << path.string() << ": " << error.message() << '\n';
        ++failures;
        return path;
    }
    return leonidaradio::resources::plain_path(canonical);
}

bool fixture_is_directory(const std::filesystem::path& path) {
    std::error_code error;
    const bool directory = std::filesystem::is_directory(extended_path(path), error);
    if (error) {
        std::cerr << "FAIL: cannot inspect fixture directory "
                  << path.string() << ": " << error.message() << '\n';
        ++failures;
        return false;
    }
    return directory;
}

void remove_fixture_file(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::remove(extended_path(path), error);
    if (error) {
        std::cerr << "FAIL: cannot remove fixture file "
                  << path.string() << ": " << error.message() << '\n';
        ++failures;
    }
}

void write_file(const std::filesystem::path& path, const std::string& text) {
    if (!create_fixture_directory(path.parent_path())) {
        return;
    }
    std::ofstream output(extended_path(path), std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(static_cast<bool>(output), "fixture is written: " + path.string());
}

bool copy_fixture_file(const std::filesystem::path& from,
                       const std::filesystem::path& to) {
    std::error_code error;
    std::filesystem::copy_file(
        extended_path(from), extended_path(to),
        std::filesystem::copy_options::overwrite_existing, error);
    if (error) {
        std::cerr << "FAIL: cannot copy fixture file " << from.string()
                  << " -> " << to.string() << ": " << error.message() << '\n';
        ++failures;
        return false;
    }
    return true;
}

bool set_fixture_readonly(const std::filesystem::path& path, bool readonly) {
#ifdef _WIN32
    const std::wstring wide = extended_path(path).wstring();
    DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        std::cerr << "FAIL: cannot read fixture attributes for " << path.string() << '\n';
        ++failures;
        return false;
    }
    attributes = readonly ? (attributes | FILE_ATTRIBUTE_READONLY)
                          : (attributes & ~FILE_ATTRIBUTE_READONLY);
    if (SetFileAttributesW(wide.c_str(), attributes) == 0) {
        std::cerr << "FAIL: cannot update fixture attributes for " << path.string() << '\n';
        ++failures;
        return false;
    }
    return true;
#else
    (void)path;
    (void)readonly;
    return true;
#endif
}

std::filesystem::path prepare_external_directory(const std::filesystem::path& directory) {
    if (!remove_fixture_tree(directory) ||
        !create_fixture_directory(directory)) {
        return directory;
    }
    const std::filesystem::path fixture_root =
        source_root() / "native" / "resources" / "tests" / "fixtures";
    if (!copy_fixture_file(
            fixture_root / "official_demo_native_identity.sqlite",
            directory / "radio.sqlite") ||
        !copy_fixture_file(
            fixture_root / "official_demo_music_identity.sqlite",
            directory / "music.sqlite")) {
        return directory;
    }
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    return directory;
}

std::map<std::string, ExpectedIdentity> valid_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

// 受管快照的生产布局固定为 <snapshots>/<sha256>/<locale>，这一层已经很深。
// 夹具文件系统操作统一使用扩展长度路径，不依赖构建根长度。
constexpr std::string_view kFixtureSha256 =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

class ScopedCurrentPath {
public:
    explicit ScopedCurrentPath(const std::filesystem::path& directory)
        : original_(std::filesystem::current_path()) {
        std::filesystem::current_path(directory);
    }

    ScopedCurrentPath(const ScopedCurrentPath&) = delete;
    ScopedCurrentPath& operator=(const ScopedCurrentPath&) = delete;

    ~ScopedCurrentPath() {
        std::error_code error;
        std::filesystem::current_path(original_, error);
    }

private:
    std::filesystem::path original_;
};

void test_associate_select_and_real_query() {
    const std::filesystem::path companion = test_output() / "slice-companion";
    const std::filesystem::path external = test_output() / "slice-external";
    remove_fixture_tree(companion);
    prepare_external_directory(external);
    const std::string radio_before = read_file(external / "radio.sqlite");
    const std::string manifest_before = read_file(external / "pack.json");

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(external) == ManagerError::none,
           "valid external language directory is associated");
    expect(manager.select_pack(external) == ManagerError::none,
           "complete verified language pack is selected");

    QueryResult by_time;
    expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, by_time) ==
               ManagerError::none,
           "selected pack serves time query through real SubtitlePack");
    expect(by_time.error == ResourceError::none && by_time.ok() &&
               by_time.cue->cue_id == "demo_radio_01_c001" &&
               by_time.cue->translated_text == "Estás escuchando el turno nocturno.",
           "time query returns the published translation of the selected pack");

    QueryResult by_cue;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                                   by_cue) == ManagerError::none,
           "selected pack serves cue_id query through real SubtitlePack");
    expect(by_cue.error == ResourceError::none && by_cue.ok() &&
               by_cue.cue->source_text == "You're listening to the night shift." &&
               by_cue.cue->translated_text == by_time.cue->translated_text,
           "cue_id and time queries agree on the selected pack");

    const ManagerSnapshot current = manager.snapshot();
    expect(current.packs.size() == 1 && current.packs.front().locale == "es-419" &&
               current.packs.front().subtitle_revision == "1.4.2" &&
               current.packs.front().external && current.packs.front().selectable,
           "associated pack is listed with version, path and external flag");
    expect(current.selected_path.has_value() && *current.selected_path == external,
           "snapshot reports the selected external directory");
    expect(read_file(external / "radio.sqlite") == radio_before &&
               read_file(external / "pack.json") == manifest_before,
           "external directory remains byte-for-byte read-only");

    const std::filesystem::path managed = companion / "resources" / "managed-pack";
    prepare_external_directory(managed);
    expect(manager.associate_directory(managed) == ManagerError::none,
           "pack stored under the companion directory is associated");
    const ManagerSnapshot with_managed = manager.snapshot();
    const auto managed_pack = std::find_if(
        with_managed.packs.begin(), with_managed.packs.end(),
        [&](const auto& pack) { return pack.path == managed; });
    expect(managed_pack != with_managed.packs.end() &&
               !managed_pack->external && managed_pack->selectable,
           "companion-managed pack is distinguished from an external library");
}

void test_explicit_locale_and_path_queries_are_readonly_and_fail_closed() {
    const std::filesystem::path companion =
        test_output() / "explicit-query-same-locale-companion";
    const std::filesystem::path es_pack = test_output() / "explicit-query-es";
    const std::filesystem::path fr_pack = test_output() / "explicit-query-fr";
    const std::filesystem::path jp_pack = test_output() / "explicit-query-jp";
    remove_fixture_tree(companion);
    prepare_external_directory(es_pack);
    prepare_external_directory(fr_pack);
    prepare_external_directory(jp_pack);
    const std::filesystem::path es_duplicate = test_output() / "explicit-query-es-duplicate";
    prepare_external_directory(es_duplicate);
    write_file(fr_pack / "pack.json",
               "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Fran" "\xC3\xA7" "ais\","
               "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
               "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    write_file(jp_pack / "pack.json",
               "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Japanese\","
               "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
               "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    remove_fixture_file(fr_pack / "music.sqlite");

    const std::string es_radio_before = read_file(es_pack / "radio.sqlite");
    const std::string es_manifest_before = read_file(es_pack / "pack.json");
    const std::string fr_radio_before = read_file(fr_pack / "radio.sqlite");
    const std::string jp_radio_before = read_file(jp_pack / "radio.sqlite");

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(es_pack) == ManagerError::none &&
               manager.associate_directory(fr_pack) == ManagerError::none &&
               manager.associate_directory(jp_pack) == ManagerError::none &&
               manager.associate_directory(es_duplicate) == ManagerError::none &&
               manager.select_pack(es_pack) == ManagerError::none,
           "same-locale packs are associated and es-419 remains selected");
    const std::string state_before = read_file(companion / "language_pack_state.json");

    QueryResult by_time;
    expect(manager.query_at_time_by_locale("es-419", "radio", "fictional_demo_radio_01",
                                           1.0, by_time) == ManagerError::none &&
               by_time.ok() &&
               by_time.cue->translated_text == "Estás escuchando el turno nocturno.",
           "explicit locale time query reads the requested pack");
    QueryResult by_cue;
    expect(manager.query_by_cue_id_by_locale("es-419", "radio", "fictional_demo_radio_01",
                                             "demo_radio_01_c001", by_cue) ==
                   ManagerError::none &&
               by_cue.ok() &&
               by_cue.cue->translated_text == "Estás escuchando el turno nocturno.",
           "explicit locale cue_id query reads the requested pack");
    QueryResult by_path_time;
    expect(manager.query_at_time_by_path(fr_pack, "radio", "fictional_demo_radio_01",
                                         1.0, by_path_time) == ManagerError::none &&
               by_path_time.ok() &&
               by_path_time.cue->translated_text == by_time.cue->translated_text,
           "explicit path time query reads the requested pack");
    QueryResult by_path_cue;
    expect(manager.query_by_cue_id_by_path(jp_pack, "radio", "fictional_demo_radio_01",
                                           "demo_radio_01_c001", by_path_cue) ==
                   ManagerError::none &&
               by_path_cue.ok() &&
               by_path_cue.cue->translated_text == by_cue.cue->translated_text,
           "explicit path cue_id query reads the requested pack");

    QueryResult missing_resource;
    expect(manager.query_at_time_by_path(fr_pack, "music", "fictional_demo_music_01",
                                           1.0, missing_resource) ==
                   ManagerError::pack_incomplete &&
               !missing_resource.cue.has_value() && !missing_resource.ok(),
           "partial explicit pack reports missing resource closed");
    QueryResult missing_locale;
    expect(manager.query_by_cue_id_by_locale("zh-Hans", "radio", "fictional_demo_radio_01",
                                             "demo_radio_01_c001", missing_locale) ==
                   ManagerError::pack_not_found &&
               !missing_locale.cue.has_value() && !missing_locale.ok(),
           "missing locale fails closed");
    QueryResult unassociated_path;
    expect(manager.query_at_time_by_path(test_output() / "never-associated", "radio",
                                         "fictional_demo_radio_01", 1.0,
                                         unassociated_path) == ManagerError::pack_not_found &&
               !unassociated_path.cue.has_value(),
           "unassociated explicit path fails closed");

    const ManagerSnapshot after = manager.snapshot();
    const std::string es_duplicate_path =
        canonical_fixture_path(es_duplicate).generic_string();
    const std::string es_pack_path = canonical_fixture_path(es_pack).generic_string();
    expect(after.packs.size() == 4 && after.selected_path.has_value() &&
               *after.selected_path == es_pack,
           "explicit queries preserve selected path");
    expect(es_pack_path < es_duplicate_path,
           "selected es-419 pack is the lexicographically first duplicate");
    QueryResult duplicate_locale;
    expect(manager.query_at_time_by_locale("es-419", "radio",
                                           "fictional_demo_radio_01", 1.0,
                                           duplicate_locale) == ManagerError::none &&
               duplicate_locale.ok(),
           "same-locale associated packs resolve deterministically to the selected pack");
    expect(read_file(companion / "language_pack_state.json") == state_before,
           "explicit queries do not rewrite companion state");
    expect(read_file(es_pack / "radio.sqlite") == es_radio_before &&
               read_file(es_pack / "pack.json") == es_manifest_before &&
               read_file(fr_pack / "radio.sqlite") == fr_radio_before &&
               read_file(jp_pack / "radio.sqlite") == jp_radio_before,
           "external language files stay read-only");
    LanguagePackManager reopened(companion, valid_expected());
    expect(reopened.snapshot().selected_path.has_value() &&
               *reopened.snapshot().selected_path == es_pack,
           "persistent selection survives explicit queries unchanged");
}

void test_restart_restores_same_selection_and_idempotent_association() {
    const std::filesystem::path companion = test_output() / "restart-companion";
    const std::filesystem::path external = test_output() / "restart-external";
    remove_fixture_tree(companion);
    prepare_external_directory(external);

    {
        LanguagePackManager manager(companion, valid_expected());
        expect(manager.associate_directory(external) == ManagerError::none,
               "first association succeeds");
        expect(manager.associate_directory(external) == ManagerError::none,
               "repeated association is idempotent");
        expect(manager.select_pack(external) == ManagerError::none,
               "selection succeeds before restart");
    }

    const std::string state_before = read_file(companion / "language_pack_state.json");
    {
        LanguagePackManager restored(companion, valid_expected());
        const ManagerSnapshot view = restored.snapshot();
        expect(view.packs.size() == 1 && view.packs.front().path == external,
               "restart restores the single associated language pack");
        expect(view.selected_path.has_value() && *view.selected_path == external,
               "restart restores the same selected pack from companion state");
        QueryResult by_time;
        expect(restored.query_at_time("radio", "fictional_demo_radio_01", 1.0, by_time) ==
                   ManagerError::none &&
                   by_time.ok() &&
                   by_time.cue->translated_text == "Estás escuchando el turno nocturno.",
               "restored selection still serves real pack queries");
    }
    expect(read_file(companion / "language_pack_state.json") == state_before,
           "read-only restart does not rewrite companion state");
}

void test_corrupt_pack_and_persistence_failure_keep_old_selection() {
    const std::filesystem::path companion = test_output() / "rollback-companion";
    const std::filesystem::path first = test_output() / "rollback-first";
    const std::filesystem::path second = test_output() / "rollback-second";
    remove_fixture_tree(companion);
    prepare_external_directory(first);
    prepare_external_directory(second);

    {
        LanguagePackManager manager(companion, valid_expected());
        expect(manager.associate_directory(first) == ManagerError::none &&
                   manager.select_pack(first) == ManagerError::none,
               "first pack is associated and selected");
        expect(manager.associate_directory(second) == ManagerError::none,
               "second pack is associated");
        const std::string state_before = read_file(companion / "language_pack_state.json");

        write_file(second / "radio.sqlite", "not a sqlite database");
        expect(manager.select_pack(second) == ManagerError::pack_incomplete,
               "corrupt pack cannot be selected");
        expect(manager.snapshot().selected_path.has_value() &&
                   *manager.snapshot().selected_path == first,
               "corrupt selection keeps the previous selection");
        expect(read_file(companion / "language_pack_state.json") == state_before,
               "corrupt selection does not rewrite state");
        QueryResult after_corrupt;
        expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, after_corrupt) ==
                   ManagerError::none &&
                   after_corrupt.ok() &&
                   after_corrupt.cue->translated_text == "Estás escuchando el turno nocturno.",
               "queries still read the previously selected pack");
    }

    prepare_external_directory(second);
    const std::filesystem::path state_path = companion / "language_pack_state.json";
    const std::string committed_state = read_file(state_path);
    LanguagePackManager persisted_failure_manager(companion, valid_expected());
    expect(persisted_failure_manager.snapshot().selected_path.has_value() &&
               *persisted_failure_manager.snapshot().selected_path == first,
           "committed state restores the original selection before a blocked commit");
    const std::filesystem::path blocked_temp =
        companion / ".language_pack_state.json.tmp";
    create_fixture_directory(blocked_temp);
    expect(persisted_failure_manager.select_pack(second) == ManagerError::persistence_failed,
           "state commit failure is reported when the temp target is blocked");
    expect(persisted_failure_manager.snapshot().selected_path.has_value() &&
               *persisted_failure_manager.snapshot().selected_path == first,
           "persistence failure keeps the previous selection in memory");
    expect(read_file(state_path) == committed_state,
           "persistence failure leaves the committed state byte-for-byte unchanged");
    expect(fixture_is_directory(blocked_temp),
           "a blocked temp target directory is not removed by the commit");
    remove_fixture_tree(blocked_temp);
}

void test_state_target_directory_blocks_commit() {
    const std::filesystem::path companion = test_output() / "state-target-companion";
    const std::filesystem::path external = test_output() / "state-target-external";
    remove_fixture_tree(companion);
    prepare_external_directory(external);
    const std::filesystem::path state_path = companion / "language_pack_state.json";
    create_fixture_directory(state_path);

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(external) == ManagerError::persistence_failed,
           "a directory at the real state target blocks association");
    expect(manager.snapshot().packs.empty(),
           "failed initial state commit does not expose an unpersisted pack");
    expect(fixture_is_directory(state_path),
           "the real state target directory remains intact");
    expect(!fixture_exists(companion / ".language_pack_state.json.tmp"),
           "failed commit leaves no temporary file behind");
}

void test_unassociate_external_directory_only_writes_companion_state() {
    const std::filesystem::path companion = test_output() / "unassociate-companion";
    const std::filesystem::path external = test_output() / "unassociate-external";
    remove_fixture_tree(companion);
    prepare_external_directory(external);
    const std::string radio_before = read_file(external / "radio.sqlite");
    const std::string manifest_before = read_file(external / "pack.json");

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(external) == ManagerError::none &&
               manager.select_pack(external) == ManagerError::none,
           "external pack is associated and selected");
    expect(manager.unassociate_directory(external) == ManagerError::none,
           "external pack is unassociated");
    const ManagerSnapshot view = manager.snapshot();
    expect(view.packs.empty() && !view.selected_path.has_value(),
           "unassociation removes the external pack and clears selection");
    QueryResult result;
    expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, result) ==
               ManagerError::pack_not_found,
           "unassociated pack is no longer queried");
    expect(read_file(external / "radio.sqlite") == radio_before &&
               read_file(external / "pack.json") == manifest_before,
           "unassociation leaves external files byte-for-byte unchanged");
}

void test_remove_managed_pack_clears_persistent_association_and_files() {
    const std::filesystem::path companion = test_output() / "rm";
    const std::filesystem::path external = test_output() / "rx";
    remove_fixture_tree(companion);
    remove_fixture_tree(external);
    if (!create_fixture_directory(companion)) {
        return;
    }
    prepare_external_directory(external);
    const std::string radio_before = read_file(external / "radio.sqlite");
    const std::string manifest_before = read_file(external / "pack.json");

    const std::filesystem::path snapshot_hash =
        companion / "resources" / "languages" / "snapshots" /
        std::string(kFixtureSha256);
    const std::filesystem::path managed = snapshot_hash / "es-419";
    if (!create_fixture_directory(managed)) {
        return;
    }
    for (const auto& name : {"radio.sqlite", "music.sqlite", "pack.json"}) {
        if (!copy_fixture_file(external / name, managed / name)) {
            return;
        }
    }

    LanguagePackManager manager(companion, valid_expected());
    const ManagerError associated = manager.associate_directory(managed);
    const ManagerError selected = manager.select_pack(managed);
    expect(associated == ManagerError::none,
           "managed snapshot is associated and selected through persistent state");
    expect(selected == ManagerError::none,
           "managed snapshot is selected through persistent state");
    if (associated != ManagerError::none || selected != ManagerError::none) {
        std::cerr << "associate=" << static_cast<int>(associated)
                  << " select=" << static_cast<int>(selected) << '\n';
        return;
    }
    const ManagerError external_removal = manager.remove_managed_pack(external);
    expect(external_removal == ManagerError::pack_not_found ||
               external_removal == ManagerError::association_rejected,
           "remove_managed_pack refuses an unassociated external directory");
    const ManagerError managed_removal = manager.remove_managed_pack(managed);
    expect(managed_removal == ManagerError::none,
           "managed snapshot is removed");
    if (managed_removal != ManagerError::none) {
        std::cerr << "managed_removal error=" << static_cast<int>(managed_removal)
                  << '\n';
    }
    expect(!fixture_exists(managed) && !fixture_exists(snapshot_hash),
           "managed snapshot files are removed");
    expect(read_file(external / "radio.sqlite") == radio_before &&
               read_file(external / "pack.json") == manifest_before,
           "external library remains byte-for-byte unchanged");
    LanguagePackManager restarted(companion, valid_expected());
    expect(restarted.snapshot().packs.empty() &&
               !restarted.snapshot().selected_path.has_value(),
           "restart sees no association or selection after managed removal");
    QueryResult result;
    expect(restarted.query_by_cue_id(
               "radio", "fictional_demo_radio_01", "demo_radio_01_c001", result) ==
               ManagerError::pack_not_found,
           "removed managed pack is no longer queryable after restart");
}

void test_remove_managed_pack_deletion_failure_preserves_selected_pack() {
#ifndef _WIN32
    return;
#else
    const std::filesystem::path companion = test_output() / "rmr";
    const std::filesystem::path external = test_output() / "rxr";
    remove_fixture_tree(companion);
    remove_fixture_tree(external);
    if (!create_fixture_directory(companion)) {
        return;
    }
    prepare_external_directory(external);

    const std::filesystem::path snapshot_hash =
        companion / "resources" / "languages" / "snapshots" /
        std::string(kFixtureSha256);
    const std::filesystem::path managed = snapshot_hash / "es-419";
    if (!create_fixture_directory(managed)) {
        return;
    }
    for (const auto& name : {"radio.sqlite", "music.sqlite", "pack.json"}) {
        if (!copy_fixture_file(external / name, managed / name)) {
            return;
        }
    }
    const std::string radio_before = read_file(managed / "radio.sqlite");
    const std::string music_before = read_file(managed / "music.sqlite");
    const std::string manifest_before = read_file(managed / "pack.json");

    LanguagePackManager manager(companion, valid_expected());
    const ManagerError associated = manager.associate_directory(managed);
    const ManagerError selected = manager.select_pack(managed);
    expect(associated == ManagerError::none && selected == ManagerError::none,
           "managed pack is associated and selected before a deletion failure");
    if (associated != ManagerError::none || selected != ManagerError::none) {
        return;
    }
    const std::string state_before = read_file(companion / "language_pack_state.json");
    if (!set_fixture_readonly(managed / "pack.json", true)) {
        return;
    }

    const ManagerError removal = manager.remove_managed_pack(managed);
    expect(removal != ManagerError::none,
           "managed removal reports failure when a regular file cannot be deleted");
    const ManagerSnapshot current = manager.snapshot();
    expect(current.packs.size() == 1 &&
               current.selected_path.has_value() &&
               *current.selected_path == managed,
           "failed managed removal keeps the current association and selection");
    expect(read_file(managed / "radio.sqlite") == radio_before &&
               read_file(managed / "music.sqlite") == music_before &&
               read_file(managed / "pack.json") == manifest_before,
           "failed managed removal preserves every managed file byte-for-byte");
    expect(read_file(companion / "language_pack_state.json") == state_before,
           "failed managed removal preserves the persisted state");
    QueryResult current_query;
    expect(manager.query_by_cue_id(
               "radio", "fictional_demo_radio_01", "demo_radio_01_c001", current_query) ==
                   ManagerError::none &&
               current_query.ok() &&
               current_query.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
           "failed managed removal keeps the existing cue queryable");

    LanguagePackManager restarted(companion, valid_expected());
    const ManagerSnapshot restored = restarted.snapshot();
    expect(restored.packs.size() == 1 &&
               restored.selected_path.has_value() &&
               *restored.selected_path == managed,
           "restart after failed managed removal keeps association and selection");
    QueryResult restarted_query;
    expect(restarted.query_by_cue_id(
               "radio", "fictional_demo_radio_01", "demo_radio_01_c001", restarted_query) ==
                   ManagerError::none &&
               restarted_query.ok() &&
               restarted_query.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
           "restart after failed managed removal keeps the old cue queryable");

    set_fixture_readonly(managed / "pack.json", false);
#endif
}

void test_remove_managed_pack_state_failure_restores_isolation() {
    const std::filesystem::path companion = test_output() / "rms";
    const std::filesystem::path external = test_output() / "rxs";
    remove_fixture_tree(companion);
    remove_fixture_tree(external);
    if (!create_fixture_directory(companion)) {
        return;
    }
    prepare_external_directory(external);
    const std::filesystem::path snapshot_hash =
        companion / "resources" / "languages" / "snapshots" /
        std::string(kFixtureSha256);
    const std::filesystem::path managed = snapshot_hash / "es-419";
    if (!create_fixture_directory(managed)) {
        return;
    }
    for (const auto& name : {"radio.sqlite", "music.sqlite", "pack.json"}) {
        if (!copy_fixture_file(external / name, managed / name)) {
            return;
        }
    }
    LanguagePackManager manager(companion, valid_expected());
    const ManagerError associated = manager.associate_directory(managed);
    const ManagerError selected = manager.select_pack(managed);
    expect(associated == ManagerError::none && selected == ManagerError::none,
           "managed pack is associated and selected before a state commit failure");
    if (associated != ManagerError::none || selected != ManagerError::none) {
        return;
    }
    const std::string state_before = read_file(companion / "language_pack_state.json");
    const std::string radio_before = read_file(managed / "radio.sqlite");
    const std::filesystem::path blocked_temp =
        companion / ".language_pack_state.json.tmp";
    if (!create_fixture_directory(blocked_temp)) {
        return;
    }

    const ManagerError removal = manager.remove_managed_pack(managed);
    expect(removal == ManagerError::persistence_failed,
           "managed removal reports the state commit failure");
    expect(fixture_exists(managed) &&
               read_file(managed / "radio.sqlite") == radio_before &&
               read_file(managed / "pack.json").size() > 0,
           "state commit failure restores the isolated managed directory");
    expect(!fixture_exists(companion / ".language-pack-removed"),
           "state commit failure removes the empty removal staging root");
    expect(read_file(companion / "language_pack_state.json") == state_before,
           "state commit failure preserves the persisted association and selection");
    const ManagerSnapshot current = manager.snapshot();
    expect(current.packs.size() == 1 && current.selected_path.has_value() &&
               *current.selected_path == managed,
           "state commit failure preserves the in-memory association and selection");
    LanguagePackManager restarted(companion, valid_expected());
    QueryResult query;
    expect(restarted.query_by_cue_id(
               "radio", "fictional_demo_radio_01", "demo_radio_01_c001", query) ==
                   ManagerError::none &&
               query.ok(),
           "state commit failure keeps the old cue queryable after restart");
    remove_fixture_tree(blocked_temp);
}

void test_remove_one_managed_locale_keeps_coexisting_snapshots() {
    const auto same_path_for_test = [](const std::filesystem::path& left,
                                        const std::filesystem::path& right) {
        std::error_code error;
        const auto canonical_left =
            std::filesystem::weakly_canonical(extended_path(left), error);
        if (error) return left == right;
        const auto canonical_right =
            std::filesystem::weakly_canonical(extended_path(right), error);
        return !error && canonical_left == canonical_right;
    };
    const std::filesystem::path companion = test_output() / "rm1";
    const std::filesystem::path external = test_output() / "rx1";
    remove_fixture_tree(companion);
    remove_fixture_tree(external);
    if (!create_fixture_directory(companion)) {
        return;
    }
    prepare_external_directory(external);

    const std::filesystem::path snapshots =
        companion / "resources" / "languages" / "snapshots";
    const std::filesystem::path shared_sha =
        snapshots / std::string(kFixtureSha256);
    const std::filesystem::path other_sha =
        snapshots / "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    const std::filesystem::path target = shared_sha / "es-419";
    const std::filesystem::path sibling_locale = shared_sha / "zh-Hans";
    const std::filesystem::path other_pack = other_sha / "zh-Hans";
    for (const auto& directory : {target, sibling_locale, other_pack}) {
        if (!create_fixture_directory(directory)) {
            return;
        }
        for (const auto& name : {"radio.sqlite", "music.sqlite", "pack.json"}) {
            if (!copy_fixture_file(external / name, directory / name)) {
                return;
            }
        }
    }

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(target) == ManagerError::none &&
               manager.associate_directory(sibling_locale) == ManagerError::none &&
               manager.associate_directory(other_pack) == ManagerError::none &&
               manager.select_pack(target) == ManagerError::none,
           "coexisting managed locales and revision snapshots are associated");
    expect(manager.remove_managed_pack(target) == ManagerError::none,
           "removing one managed locale does not fail on shared parent directories");
    expect(!fixture_exists(target) &&
               fixture_exists(sibling_locale) &&
               fixture_exists(other_pack),
           "only the requested managed locale directory is removed");
    LanguagePackManager restarted(companion, valid_expected());
    const ManagerSnapshot view = restarted.snapshot();
    expect(view.packs.size() == 2 &&
               !view.selected_path.has_value() &&
               std::none_of(view.packs.begin(), view.packs.end(),
                   [&](const leonidaradio::resources::ManagedPack& pack) {
                       return same_path_for_test(pack.path, target);
                   }),
           "restart keeps coexisting snapshots and drops the removed association");
}

void test_partial_pack_selects_existing_resources_and_missing_resource_is_unavailable() {
    const std::filesystem::path companion = test_output() / "partial-companion";
    const std::filesystem::path partial = test_output() / "partial-external";
    remove_fixture_tree(companion);
    prepare_external_directory(partial);
    remove_fixture_file(partial / "music.sqlite");
    const std::string radio_before = read_file(partial / "radio.sqlite");

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(partial) == ManagerError::none,
           "legal partial language pack is associated");
    expect(manager.select_pack(partial) == ManagerError::none,
           "legal partial language pack is selected");
    const ManagerSnapshot view = manager.snapshot();
    expect(view.packs.size() == 1 && view.packs.front().selectable &&
               view.packs.front().resources.size() == 1 &&
               view.packs.front().resources.front().resource_id == "radio" &&
               view.packs.front().total_cues == 5 &&
               view.packs.front().translated_cues == 4 &&
               view.packs.front().untranslated_cues == 1,
           "partial pack lists only actual resources and their coverage");
    expect(view.selected_path.has_value() && *view.selected_path == partial,
           "partial pack selection is persisted in snapshot");

    QueryResult radio_cue;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                                   radio_cue) == ManagerError::none &&
               radio_cue.ok() &&
               radio_cue.cue->translated_text == "Estás escuchando el turno nocturno.",
           "present resource in partial pack is queryable by cue_id");
    QueryResult radio_time;
    expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, radio_time) ==
               ManagerError::none &&
               radio_time.ok() &&
               radio_time.cue->translated_text == radio_cue.cue->translated_text,
           "present resource in partial pack is queryable by time");
    QueryResult missing_music;
    expect(manager.query_at_time("music", "fictional_demo_music_01", 1.0, missing_music) ==
               ManagerError::pack_incomplete && !missing_music.cue.has_value(),
           "missing resource is explicitly unavailable");
    expect(read_file(partial / "radio.sqlite") == radio_before,
           "partial external pack remains read-only");
}

void test_utf8_paths_round_trip_through_companion_state() {
    const std::filesystem::path base = test_output() / L"中文路径";
    const std::filesystem::path companion = base / L"伴随目录";
    const std::filesystem::path external = base / L"外部语言包";
    remove_fixture_tree(base);
    prepare_external_directory(external);

    {
        LanguagePackManager manager(companion, valid_expected());
        expect(manager.associate_directory(external) == ManagerError::none,
               "UTF-8 external path is associated");
        expect(manager.select_pack(external) == ManagerError::none,
               "UTF-8 external path is selected");
    }

    const std::filesystem::path state_path = companion / "language_pack_state.json";
    const std::string state = read_file(state_path);
    expect(state.find("中文路径") != std::string::npos,
           "companion state serializes non-ASCII paths as UTF-8");

    LanguagePackManager restored(companion, valid_expected());
    const ManagerSnapshot view = restored.snapshot();
    expect(view.packs.size() == 1 && view.packs.front().path == external &&
               view.selected_path.has_value() && *view.selected_path == external,
           "restart restores a selected pack from a UTF-8 state file");
    QueryResult result;
    expect(restored.query_by_cue_id(
               "radio", "fictional_demo_radio_01", "demo_radio_01_c001", result) ==
               ManagerError::none &&
               result.ok() &&
               result.cue->translated_text == "Estás escuchando el turno nocturno.",
           "restored UTF-8 path serves real subtitle queries");
}

void test_relative_paths_survive_cwd_changes_and_restart() {
    const std::filesystem::path base = test_output() / "relative-path-cwd";
    const std::filesystem::path work = base / "work";
    const std::filesystem::path elsewhere = base / "elsewhere" / "nested";
    const std::filesystem::path pack = work / "pack";
    const std::filesystem::path second = base / "second-pack";
    const std::filesystem::path companion = base / "companion";
    remove_fixture_tree(base);
    prepare_external_directory(pack);
    prepare_external_directory(second);
    create_fixture_directory(elsewhere);
    const std::filesystem::path original_cwd = std::filesystem::current_path();

    {
        ScopedCurrentPath cwd(work);
        LanguagePackManager manager("../companion", valid_expected());
        expect(manager.associate_directory("pack") == ManagerError::none,
               "relative external directory is associated");
        const std::string state_before =
            read_file(companion / "language_pack_state.json");
        expect(manager.associate_directory("pack") == ManagerError::none &&
                   manager.snapshot().packs.size() == 1 &&
                   read_file(companion / "language_pack_state.json") == state_before,
               "repeated public association is idempotent without rewriting state");
        expect(manager.select_pack("pack") == ManagerError::none,
               "relative associated pack can be selected");

        std::filesystem::current_path(elsewhere);
        expect(manager.associate_directory(second) == ManagerError::none &&
                   manager.snapshot().packs.size() == 2,
               "relative companion keeps its construction-time identity after CWD change");
    }
    expect(std::filesystem::current_path() == original_cwd,
           "relative path regression restores the process working directory");

    const std::filesystem::path canonical_pack = canonical_fixture_path(pack);
    const std::filesystem::path canonical_second = canonical_fixture_path(second);
    LanguagePackManager restored(companion, valid_expected());
    const ManagerSnapshot view = restored.snapshot();
    const bool has_pack = std::any_of(
        view.packs.begin(), view.packs.end(),
        [&](const auto& entry) { return entry.path == canonical_pack; });
    const bool has_second = std::any_of(
        view.packs.begin(), view.packs.end(),
        [&](const auto& entry) { return entry.path == canonical_second; });
    expect(view.packs.size() == 2 && has_pack && has_second,
           "restart after CWD change restores both previously relative associations");
    expect(view.selected_path.has_value() && *view.selected_path == canonical_pack,
           "restart after CWD change preserves the selected pack");

    QueryResult result;
    expect(restored.query_at_time(
               "radio", "fictional_demo_radio_01", 1.0, result) ==
               ManagerError::none &&
               result.ok() &&
               result.cue->translated_text == "Estás escuchando el turno nocturno.",
           "pack associated by a relative path remains queryable after restart");
}

#ifdef _WIN32
void test_concurrent_case_alias_companion_commit_domain() {
    const std::filesystem::path root = test_output() / "case-alias-companion";
    const std::filesystem::path first = root / "first-pack";
    const std::filesystem::path second = root / "second-pack";
    remove_fixture_tree(root);
    prepare_external_directory(first);
    prepare_external_directory(second);

    constexpr std::size_t kAssociationRounds = 40;
    std::size_t association_failures = 0;
    for (std::size_t round = 0; round < kAssociationRounds; ++round) {
        const std::string suffix = std::to_string(round);
        const std::filesystem::path upper = root / ("CaseCompanion" + suffix);
        const std::filesystem::path lower = root / ("casecompanion" + suffix);
        LanguagePackManager upper_manager(upper, valid_expected());
        LanguagePackManager lower_manager(lower, valid_expected());
        ManagerError upper_error = ManagerError::none;
        ManagerError lower_error = ManagerError::none;
        std::atomic<int> ready{0};
        std::atomic<bool> start{false};
        std::thread upper_thread([&] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            upper_error = upper_manager.associate_directory(first);
        });
        std::thread lower_thread([&] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            lower_error = lower_manager.associate_directory(second);
        });
        while (ready.load(std::memory_order_acquire) != 2) {
            std::this_thread::yield();
        }
        start.store(true, std::memory_order_release);
        upper_thread.join();
        lower_thread.join();

        LanguagePackManager restored(upper, valid_expected());
        const std::size_t restored_packs = restored.snapshot().packs.size();
        if (upper_error != ManagerError::none ||
            lower_error != ManagerError::none || restored_packs != 2) {
            ++association_failures;
            if (association_failures <= 5) {
                std::cerr << "CASE ALIAS round=" << round
                          << " upper_error=" << static_cast<int>(upper_error)
                          << " lower_error=" << static_cast<int>(lower_error)
                          << " restored_packs=" << restored_packs << '\n';
            }
        }
    }
    expect(association_failures == 0,
           "case-alias companion paths share one commit lock before directory creation");

    if (association_failures == 0) {
        const std::string suffix = std::to_string(kAssociationRounds - 1);
        const std::filesystem::path upper = root / ("CaseCompanion" + suffix);
        const std::filesystem::path lower = root / ("casecompanion" + suffix);
        LanguagePackManager upper_manager(upper, valid_expected());
        LanguagePackManager lower_manager(lower, valid_expected());
        std::size_t selection_failures = 0;
        for (std::size_t round = 0; round < 40; ++round) {
            ManagerError upper_error = ManagerError::none;
            ManagerError lower_error = ManagerError::none;
            std::atomic<int> ready{0};
            std::atomic<bool> start{false};
            const std::filesystem::path& upper_target =
                round % 2 == 0 ? first : second;
            const std::filesystem::path& lower_target =
                round % 2 == 0 ? second : first;
            std::thread upper_thread([&] {
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                upper_error = upper_manager.select_pack(upper_target);
            });
            std::thread lower_thread([&] {
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                lower_error = lower_manager.select_pack(lower_target);
            });
            while (ready.load(std::memory_order_acquire) != 2) {
                std::this_thread::yield();
            }
            start.store(true, std::memory_order_release);
            upper_thread.join();
            lower_thread.join();
            if (upper_error != ManagerError::none ||
                lower_error != ManagerError::none) {
                ++selection_failures;
            }
        }
        LanguagePackManager restored(upper, valid_expected());
        const ManagerSnapshot view = restored.snapshot();
        expect(selection_failures == 0,
               "case-alias companion paths share one commit lock after directory creation");
        expect(view.packs.size() == 2 && view.selected_path.has_value() &&
                   (*view.selected_path == canonical_fixture_path(first) ||
                    *view.selected_path == canonical_fixture_path(second)),
               "case-alias concurrent commits retain both packs and one valid selection");
    }
}
#endif

void test_multiple_instances_merge_state_and_concurrent_selection() {
    const std::filesystem::path companion = test_output() / "multi-instance-companion";
    const std::filesystem::path first = test_output() / "multi-instance-first";
    const std::filesystem::path second = test_output() / "multi-instance-second";
    remove_fixture_tree(companion);
    prepare_external_directory(first);
    prepare_external_directory(second);

    LanguagePackManager first_instance(companion, valid_expected());
    LanguagePackManager second_instance(companion, valid_expected());
    expect(first_instance.associate_directory(first) == ManagerError::none,
           "first manager persists its association");
    expect(second_instance.associate_directory(second) == ManagerError::none,
           "second manager persists its association without clobbering the first");

    {
        LanguagePackManager restored(companion, valid_expected());
        const ManagerSnapshot view = restored.snapshot();
        const bool has_first = std::any_of(
            view.packs.begin(), view.packs.end(),
            [&](const auto& pack) { return pack.path == first; });
        const bool has_second = std::any_of(
            view.packs.begin(), view.packs.end(),
            [&](const auto& pack) { return pack.path == second; });
        expect(view.packs.size() == 2 && has_first && has_second,
               "associations from separate manager instances are both retained");
    }

    constexpr std::size_t kWorkerCount = 8;
    constexpr std::size_t kRounds = 16;
    std::vector<std::unique_ptr<LanguagePackManager>> managers;
    managers.reserve(kWorkerCount);
    for (std::size_t index = 0; index < kWorkerCount; ++index) {
        managers.push_back(
            std::make_unique<LanguagePackManager>(companion, valid_expected()));
    }
    std::vector<ManagerError> errors(kWorkerCount * kRounds, ManagerError::invalid_state);
    std::atomic<std::size_t> ready{0};
    std::atomic<bool> start{false};
    std::vector<std::thread> workers;
    workers.reserve(kWorkerCount);
    for (std::size_t worker = 0; worker < kWorkerCount; ++worker) {
        workers.emplace_back([&, worker] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (std::size_t round = 0; round < kRounds; ++round) {
                const std::filesystem::path& target =
                    (worker + round) % 2 == 0 ? second : first;
                errors[worker * kRounds + round] =
                    managers[worker]->select_pack(target);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kWorkerCount) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) {
        worker.join();
    }
    expect(std::all_of(errors.begin(), errors.end(),
                       [](ManagerError error) { return error == ManagerError::none; }),
           "concurrent selections from separate instances all commit successfully");

    LanguagePackManager restored(companion, valid_expected());
    const ManagerSnapshot view = restored.snapshot();
    expect(view.packs.size() == 2 && view.selected_path.has_value() &&
               (*view.selected_path == first || *view.selected_path == second),
           "restart sees both packs and one valid converged selection");
    QueryResult result;
    expect(restored.query_at_time(
               "radio", "fictional_demo_radio_01", 1.0, result) ==
               ManagerError::none &&
               result.ok() &&
               result.cue->translated_text == "Estás escuchando el turno nocturno.",
           "converged multi-instance state still serves real queries");
}

void test_concurrent_retry_and_crash_temp_state_never_become_selection() {
    const std::filesystem::path companion = test_output() / "concurrency-companion";
    const std::filesystem::path first = test_output() / "concurrency-first";
    const std::filesystem::path second = test_output() / "concurrency-second";
    remove_fixture_tree(companion);
    prepare_external_directory(first);
    prepare_external_directory(second);

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(first) == ManagerError::none &&
               manager.select_pack(first) == ManagerError::none &&
               manager.associate_directory(second) == ManagerError::none,
           "both packs are associated before retries");

    std::vector<ManagerError> errors(8);
    std::vector<std::thread> workers;
    for (std::size_t index = 0; index < errors.size(); ++index) {
        workers.emplace_back([&manager, &errors, index, first, second] {
            errors[index] = manager.select_pack(index % 2 == 0 ? second : first);
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    expect(std::all_of(errors.begin(), errors.end(),
                       [](ManagerError error) { return error == ManagerError::none; }),
           "concurrent selection retries succeed within one service");
    const ManagerSnapshot converged = manager.snapshot();
    expect(converged.selected_path.has_value() &&
               (*converged.selected_path == first || *converged.selected_path == second),
           "concurrent retries converge on one valid associated pack");
    QueryResult consistent;
    expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, consistent) ==
               ManagerError::none && consistent.ok() &&
               consistent.cue->translated_text == "Estás escuchando el turno nocturno.",
           "queries stay consistent after concurrent retries");

    const std::filesystem::path temp_state =
        companion / ".language_pack_state.json.tmp";
    write_file(temp_state,
               "{\"schema_version\":1,\"associated_paths\":[],\"selected_path\":null}\n");
    const std::string committed_state = read_file(companion / "language_pack_state.json");
    {
        LanguagePackManager restored(companion, valid_expected());
        expect(restored.snapshot().selected_path.has_value() &&
                   *restored.snapshot().selected_path == *converged.selected_path,
               "crash leftover temp state never becomes the valid selection");
    }
    expect(read_file(temp_state) ==
               "{\"schema_version\":1,\"associated_paths\":[],\"selected_path\":null}\n",
           "restart leaves crash temp state unrelated to committed state");
    expect(read_file(companion / "language_pack_state.json") == committed_state,
           "committed state survives crash temp state");

    LanguagePackManager retry(companion, valid_expected());
    expect(retry.select_pack(second) == ManagerError::none,
           "the next commit clears a crash-left regular temp file");
    expect(!fixture_exists(temp_state),
           "successful atomic commit consumes the fixed temp target");
    expect(retry.snapshot().selected_path.has_value() &&
               *retry.snapshot().selected_path == second,
           "recovered commit persists the requested selection");
}

// 个人覆盖文件按 resource_id + locale 联合选择：同一目录同一 locale 下其它
// 资源的文件、条目损坏的文件与非法 JSON 文件都不得遮挡本资源的有效文件。
void test_local_overrides_select_file_by_resource_and_locale() {
    const std::filesystem::path companion = test_output() / "local-overrides-companion";
    const std::filesystem::path pack = test_output() / "local-overrides-pack";
    remove_fixture_tree(companion);
    remove_fixture_tree(pack);
    prepare_external_directory(pack);

    const std::filesystem::path overrides = companion / "overrides";
    // 语言名文件绑定的是另一个资源：只按 locale 查表会命中这份文件。
    write_file(overrides / "es-419.json",
        "{\"schema_version\":1,\"resource_id\":\"music\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_music_01\","
        "\"cue_id\":\"demo_music_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Personal music override.\"}]}");
    // 同 locale 的另一个资源文件，条目内容与语言名文件一致。
    write_file(overrides / "00-music.json",
        "{\"schema_version\":1,\"resource_id\":\"music\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_music_01\","
        "\"cue_id\":\"demo_music_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Personal music override.\"}]}");
    // 同一资源但条目缺必填字段：不得遮挡后续有效文件。
    write_file(overrides / "broken-radio.json",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1}]}");
    // 非法 JSON：不得遮挡后续有效文件。
    write_file(overrides / "broken.json", "{\"schema_version\":1,\"resource_id\":");
    write_file(overrides / "99-radio.json",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Personal radio override.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":5,"
        "\"translated_text\":\"Stale revision override.\"}]}");

    const std::string radio_file_before = read_file(overrides / "99-radio.json");
    const std::string music_file_before = read_file(overrides / "00-music.json");
    const std::string locale_file_before = read_file(overrides / "es-419.json");
    const std::string broken_file_before = read_file(overrides / "broken.json");
    const std::string broken_radio_before = read_file(overrides / "broken-radio.json");
    const std::string pack_sqlite_before = read_file(pack / "radio.sqlite");
    const std::string pack_manifest_before = read_file(pack / "pack.json");

    LanguagePackManager manager(companion, valid_expected());
    expect(manager.associate_directory(pack) == ManagerError::none,
           "language pack with personal overrides is associated");
    expect(manager.select_pack(pack) == ManagerError::none,
           "language pack with personal overrides is selected");

    QueryResult radio;
    expect(manager.query_at_time("radio", "fictional_demo_radio_01", 1.0, radio) ==
               ManagerError::none,
           "selected radio time query succeeds");
    expect(radio.ok() && radio.cue->translated_text == "Personal radio override.",
           "selected radio query uses the radio personal override file");
    expect(radio.ok() &&
               radio.cue->source_text == "You're listening to the night shift." &&
               radio.cue->source_rev == 1 && radio.cue->cue_id == "demo_radio_01_c001",
           "radio personal override keeps official source, identity and revision");

    QueryResult radio_by_cue;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                   "demo_radio_01_c001", radio_by_cue) ==
               ManagerError::none &&
               radio_by_cue.ok() &&
               radio_by_cue.cue->translated_text == "Personal radio override.",
           "selected radio cue_id query uses the radio personal override file");

    QueryResult radio_by_locale;
    expect(manager.query_at_time_by_locale("es-419", "radio",
                                           "fictional_demo_radio_01", 1.0,
                                           radio_by_locale) == ManagerError::none &&
               radio_by_locale.ok() &&
               radio_by_locale.cue->translated_text == "Personal radio override.",
           "explicit locale query uses the radio personal override file");

    QueryResult radio_by_path;
    expect(manager.query_by_cue_id_by_path(pack, "radio", "fictional_demo_radio_01",
                                           "demo_radio_01_c001", radio_by_path) ==
               ManagerError::none &&
               radio_by_path.ok() &&
               radio_by_path.cue->translated_text == "Personal radio override.",
           "explicit path query uses the radio personal override file");

    QueryResult music;
    expect(manager.query_at_time("music", "fictional_demo_music_01", 1.0, music) ==
               ManagerError::none && music.ok() &&
               music.cue->translated_text == "Personal music override.",
           "music query uses the music personal override file");

    QueryResult official_fallback;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                   "demo_radio_01_c002", official_fallback) ==
               ManagerError::none && official_fallback.ok() &&
               official_fallback.cue->translated_text ==
                   "Llámanos cuando vuelvan a abrir el puente.",
           "official translation is kept when no personal override applies");

    expect(read_file(overrides / "99-radio.json") == radio_file_before &&
               read_file(overrides / "00-music.json") == music_file_before &&
               read_file(overrides / "es-419.json") == locale_file_before &&
               read_file(overrides / "broken.json") == broken_file_before &&
               read_file(overrides / "broken-radio.json") == broken_radio_before,
           "personal override files stay byte-for-byte unchanged");
    expect(read_file(pack / "radio.sqlite") == pack_sqlite_before &&
               read_file(pack / "pack.json") == pack_manifest_before,
           "external language pack stays byte-for-byte read-only");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "all";
    if (scenario == "remove-managed") {
        test_remove_managed_pack_clears_persistent_association_and_files();
        if (failures != 0) {
            std::cerr << failures << " language pack manager assertion(s) failed\n";
            return EXIT_FAILURE;
        }
        std::cout << "remove-managed scenario passed\n";
        return EXIT_SUCCESS;
    } else if (scenario != "all") {
        std::cerr << "unknown scenario " << scenario << '\n';
        return EXIT_FAILURE;
    }
    test_associate_select_and_real_query();
    test_explicit_locale_and_path_queries_are_readonly_and_fail_closed();
    test_restart_restores_same_selection_and_idempotent_association();
    test_corrupt_pack_and_persistence_failure_keep_old_selection();
    test_state_target_directory_blocks_commit();
    test_unassociate_external_directory_only_writes_companion_state();
    test_remove_managed_pack_clears_persistent_association_and_files();
    test_remove_managed_pack_deletion_failure_preserves_selected_pack();
    test_remove_managed_pack_state_failure_restores_isolation();
    test_remove_one_managed_locale_keeps_coexisting_snapshots();
    test_partial_pack_selects_existing_resources_and_missing_resource_is_unavailable();
    test_utf8_paths_round_trip_through_companion_state();
    test_relative_paths_survive_cwd_changes_and_restart();
#ifdef _WIN32
    test_concurrent_case_alias_companion_commit_domain();
#endif
    test_multiple_instances_merge_state_and_concurrent_selection();
    test_concurrent_retry_and_crash_temp_state_never_become_selection();
    test_local_overrides_select_file_by_resource_and_locale();
    if (failures != 0) {
        std::cerr << failures << " language pack manager assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all language pack manager tests passed\n";
    return EXIT_SUCCESS;
}
