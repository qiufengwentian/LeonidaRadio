#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <cstdlib>
#endif

namespace {

using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::QueryResult;
using leonidaradio::resources::ResourceError;
using leonidaradio::resources::SubtitlePack;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path fixture(const char* name) {
    return std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" / name;
}

std::filesystem::path test_output(const char* name) {
    return std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR) / name;
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
    expect(static_cast<bool>(stream), "test fixture file is written");
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream contents;
    contents << stream.rdbuf();
    return contents.str();
}

std::string escaped_personal_text() {
    return std::string("Linea uno\n\"citada\" ") + "\xc3\xa1";
}

const ExpectedIdentity kDemoExpected{
    "radio",
    "demo-audio-rev-v1"};

std::optional<SubtitlePack> open_demo_native() {
    std::optional<SubtitlePack> pack;
    const ResourceError opened =
        SubtitlePack::open(fixture("official_demo_native_identity.sqlite"), kDemoExpected, pack);
    expect(opened == ResourceError::none, "official demo native schema pack opens with matching identity");
    return pack;
}

std::optional<SubtitlePack> open_demo_native_v2() {
    std::optional<SubtitlePack> pack;
    const ResourceError opened = SubtitlePack::open(
        fixture("official_demo_native_identity_v2.sqlite"),
        ExpectedIdentity{"radio", "demo-audio-rev-v2"},
        pack);
    expect(opened == ResourceError::none, "updated official demo native pack opens");
    return pack;
}

std::optional<SubtitlePack> open_demo_six_column() {
    std::optional<SubtitlePack> pack;
    const ResourceError opened =
        SubtitlePack::open(fixture("official_demo_six_column.sqlite"), kDemoExpected, pack);
    expect(opened == ResourceError::none, "official demo six-column pack opens");
    return pack;
}

const char* env_real_path() {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "LEONIDARADIO_REAL_SQLITE") != 0 || value == nullptr) {
        return nullptr;
    }
    return value;
#else
    const char* value = std::getenv("LEONIDARADIO_REAL_SQLITE");
    return value != nullptr && *value != '\0' ? value : nullptr;
#endif
}

const char* env_real_partial_path() {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "LEONIDARADIO_REAL_PARTIAL_SQLITE") != 0 || value == nullptr) {
        return nullptr;
    }
    return value;
#else
    const char* value = std::getenv("LEONIDARADIO_REAL_PARTIAL_SQLITE");
    return value != nullptr && *value != '\0' ? value : nullptr;
#endif
}

const char* env_real_catalog_path() {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "LEONIDARADIO_REAL_CATALOG") != 0 || value == nullptr) {
        return nullptr;
    }
    return value;
#else
    const char* value = std::getenv("LEONIDARADIO_REAL_CATALOG");
    return value != nullptr && *value != '\0' ? value : nullptr;
#endif
}

void test_native_identity_pack_reads_known_cue_by_id() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }

    expect(pack->has_native_identity(), "schema 1 pack with cue_id/source_rev exposes native identity");
    QueryResult by_cue;
    const ResourceError cue_error = pack->query_by_cue_id(
        "fictional_demo_radio_01",
        "demo_radio_01_c001",
        by_cue);
    expect(cue_error == ResourceError::none, "native cue_id query succeeds");
    expect(by_cue.ok(), "native cue_id query returns a cue");
    if (by_cue.cue.has_value()) {
        expect(by_cue.cue->audio_id == "fictional_demo_radio_01",
               "cue_id query returns the requested audio track");
        expect(by_cue.cue->cue_id == "demo_radio_01_c001", "cue_id query returns cue_id");
        expect(by_cue.cue->source_text == "You're listening to the night shift.",
               "cue_id query returns original source text");
        expect(by_cue.cue->translated_text == "Estás escuchando el turno nocturno.",
               "cue_id query returns the published translation");
        expect(by_cue.cue->source_rev.has_value() && *by_cue.cue->source_rev == 1,
               "cue_id query returns source revision");
        expect(std::abs(by_cue.cue->start_seconds - 0.0) < 1e-9,
               "cue start time remains in source seconds");
        expect(std::abs(by_cue.cue->end_seconds - 2.4) < 1e-9,
               "cue end time remains in source seconds");
    }
}

void test_wrong_resource_and_audio_revision_are_rejected() {
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(fixture("official_demo_native_identity.sqlite"),
                              ExpectedIdentity{"music", "demo-audio-rev-v1"}, pack) ==
               ResourceError::resource_mismatch,
           "resource_id mismatch is rejected");
    expect(!pack.has_value(), "rejected resource identity does not expose an open pack");

    expect(SubtitlePack::open(fixture("official_demo_native_identity.sqlite"),
                              ExpectedIdentity{"radio", "demo-audio-rev-v2"}, pack) ==
               ResourceError::audio_revision_mismatch,
           "audio_revision mismatch is rejected");
    expect(!pack.has_value(), "rejected audio revision does not expose an open pack");
}

void test_missing_track_and_wrong_track_are_skipped() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }

    QueryResult missing_track;
    expect(pack->query_at_time("unknown_audio_track", 1.0, missing_track) == ResourceError::none,
           "missing track query is a clean no-match");
    expect(!missing_track.cue.has_value(), "missing track is skipped");

    QueryResult wrong_track_by_id;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_02_c001",
                                 wrong_track_by_id) == ResourceError::none,
           "wrong-track cue identity lookup is a clean no-match");
    expect(!wrong_track_by_id.cue.has_value(), "wrong track is skipped");

    QueryResult other_track_at_same_time;
    expect(pack->query_at_time("fictional_demo_radio_02", 0.5, other_track_at_same_time) ==
               ResourceError::none,
           "track query is scoped to requested audio_id");
    expect(other_track_at_same_time.ok(), "requested track returns its own cue");
    if (other_track_at_same_time.cue.has_value()) {
        expect(other_track_at_same_time.cue->cue_id == "demo_radio_02_c001",
               "same timestamp from another track does not cross tracks");
    }
}

void test_time_query_uses_half_open_boundaries_and_handles_gaps() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }

    QueryResult at_start;
    expect(pack->query_at_time("fictional_demo_radio_01", 0.0, at_start) == ResourceError::none,
           "query at cue start succeeds");
    expect(at_start.ok() && at_start.cue->cue_id == "demo_radio_01_c001",
           "cue start is inclusive");

    QueryResult before_end;
    expect(pack->query_at_time("fictional_demo_radio_01", 2.399, before_end) == ResourceError::none,
           "query just before cue end succeeds");
    expect(before_end.ok() && before_end.cue->cue_id == "demo_radio_01_c001",
           "cue ending boundary excludes end only");

    QueryResult at_second_start;
    expect(pack->query_at_time("fictional_demo_radio_01", 2.6, at_second_start) == ResourceError::none,
           "query at next cue start succeeds");
    expect(at_second_start.ok() && at_second_start.cue->cue_id == "demo_radio_01_c002",
           "next cue is selected at its start");

    QueryResult in_gap;
    expect(pack->query_at_time("fictional_demo_radio_01", 2.5, in_gap) == ResourceError::none,
           "gap query is a clean no-match");
    expect(!in_gap.cue.has_value(), "gap has no cue");

    QueryResult at_end;
    expect(pack->query_at_time("fictional_demo_radio_01", 2.4, at_end) == ResourceError::none,
           "query at cue end is a clean no-match when next cue starts later");
    expect(!at_end.cue.has_value(), "cue end is exclusive");

    QueryResult negative;
    expect(pack->query_at_time("fictional_demo_radio_01", -0.1, negative) == ResourceError::query_failed,
           "negative playback time is rejected");
}

void test_missing_translation_keeps_source_and_revision() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }

    QueryResult untranslated;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c003", untranslated) ==
               ResourceError::none,
           "untranslated cue is readable by cue_id");
    expect(untranslated.ok(), "untranslated cue is not dropped");
    if (untranslated.cue.has_value()) {
        expect(untranslated.cue->source_text == "I'll call once the ferry docks.",
               "untranslated cue keeps source text");
        expect(untranslated.cue->translated_text.empty(),
               "untranslated cue reports empty translation instead of copying source");
        expect(untranslated.cue->source_rev.has_value() && *untranslated.cue->source_rev == 2,
               "untranslated cue still carries source_rev");
        expect(untranslated.cue->speaker == "caller", "speaker is read from the same row");
    }
}

void test_six_column_spec_pack_allows_time_query_but_reports_identity_unavailable() {
    std::optional<SubtitlePack> pack = open_demo_six_column();
    if (!pack.has_value()) {
        return;
    }

    expect(!pack->has_native_identity(),
           "strict six-column pack reports no pack-native identity");
    QueryResult by_time;
    expect(pack->query_at_time("fictional_demo_radio_01", 1.0, by_time) == ResourceError::none,
           "six-column pack still supports time query");
    expect(by_time.ok() && by_time.cue->source_text == "You're listening to the night shift.",
           "six-column time query reads source text and timings");
    expect(!by_time.cue->cue_id.empty() || !by_time.cue->source_rev.has_value(),
           "six-column time query does not invent cue identity");

    QueryResult by_cue;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", by_cue) ==
               ResourceError::identity_unavailable,
           "six-column pack clearly reports missing cue identity capability");
    expect(!by_cue.cue.has_value(), "identity-unavailable lookup returns no cue");
}

void test_six_column_pack_uses_official_catalog_identity_join() {
    std::optional<SubtitlePack> pack = open_demo_six_column();
    if (!pack.has_value()) {
        return;
    }

    const std::filesystem::path catalog =
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" / "catalog" / "radio";
    expect(pack->attach_catalog(catalog, kDemoExpected) == ResourceError::none,
           "official catalog attaches to compatible six-column pack");
    expect(pack->identity_source() == leonidaradio::resources::IdentitySource::catalog_joined,
           "six-column catalog join reports catalog identity source");

    QueryResult by_cue;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", by_cue) ==
               ResourceError::none,
           "catalog-joined cue_id query succeeds");
    expect(by_cue.ok(), "catalog-joined cue_id returns a cue");
    if (by_cue.cue.has_value()) {
        expect(by_cue.cue->source_text == "You're listening to the night shift.",
               "catalog-joined cue keeps database source text");
        expect(by_cue.cue->translated_text == "Estás escuchando el turno nocturno.",
               "catalog-joined cue reads database translation");
        expect(by_cue.cue->cue_id == "demo_radio_01_c001",
               "catalog-joined cue uses catalog cue_id");
        expect(by_cue.cue->source_rev.has_value() && *by_cue.cue->source_rev == 1,
               "catalog-joined cue uses catalog source_rev");
    }

    QueryResult wrong_version_pack;
    std::optional<SubtitlePack> rejected;
    expect(SubtitlePack::open(fixture("official_demo_six_column.sqlite"),
                              ExpectedIdentity{"radio", "different-audio-revision"}, rejected) ==
               ResourceError::audio_revision_mismatch,
           "wrong expected revision is rejected before catalog attach");
    expect(pack->attach_catalog(catalog, ExpectedIdentity{"radio", "different-audio-revision"}) ==
               ResourceError::audio_revision_mismatch,
           "catalog attaches only for matching audio_revision");

    std::optional<SubtitlePack> missing_catalog = open_demo_six_column();
    if (missing_catalog.has_value()) {
        expect(missing_catalog->attach_catalog(
                   std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" /
                       "catalog" / "missing-resource",
                   kDemoExpected) == ResourceError::identity_unavailable,
               "missing official catalog reports identity unavailable");
        expect(missing_catalog->identity_source() ==
                   leonidaradio::resources::IdentitySource::unavailable,
               "failed catalog attach keeps identity unavailable");
    }

    const std::filesystem::path fixture_catalogs =
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" / "catalog";
    std::optional<SubtitlePack> wrong_revision = open_demo_six_column();
    if (wrong_revision.has_value()) {
        expect(wrong_revision->attach_catalog(fixture_catalogs / "wrong-radio", kDemoExpected) ==
                   ResourceError::audio_revision_mismatch,
               "catalog with wrong audio_revision is rejected");
        expect(wrong_revision->identity_source() ==
                   leonidaradio::resources::IdentitySource::unavailable,
               "rejected catalog does not enable catalog identity");
    }
}

void test_native_pack_rejects_catalog_identity_mismatch() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    const std::filesystem::path mismatch_catalog =
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" /
        "catalog" / "mismatch-radio";
    expect(pack->attach_catalog(mismatch_catalog, kDemoExpected) ==
               ResourceError::identity_mismatch,
           "native pack and catalog identity/source mismatch is rejected");
    expect(pack->identity_source() == leonidaradio::resources::IdentitySource::pack_native,
           "rejected catalog leaves pack-native identity usable");
}

void test_valid_local_translation_overrides_official_translation() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    const std::filesystem::path overrides = test_output("valid-override.json");
    const std::string local_text = "Estás escuchando el turno de noche.";
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\","
        "\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"" + local_text + "\"}]}");
    expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "valid personal translation file attaches to the pack");

    QueryResult by_cue;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", by_cue) ==
               ResourceError::none,
           "cue query with a local translation succeeds");
    expect(by_cue.ok() && by_cue.cue->translated_text == local_text,
           "valid personal translation takes priority over official text");
    expect(by_cue.ok() &&
               by_cue.cue->source_text == "You're listening to the night shift." &&
               by_cue.cue->cue_id == "demo_radio_01_c001" && by_cue.cue->source_rev == 1,
           "personal translation preserves official source, identity, and revision");

    QueryResult by_time;
    expect(pack->query_at_time("fictional_demo_radio_01", 1.0, by_time) == ResourceError::none,
           "time query with a local translation succeeds");
    expect(by_time.ok() && by_time.cue->translated_text == local_text,
           "normal time query also prefers the valid local translation");
}

void test_local_translation_matches_language_cue_and_source_revision() {
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    const std::filesystem::path overrides = test_output("mismatched-override.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\","
        "\"overrides\":["
        "{\"language\":\"zh-Hans\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"wrong language\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c999\",\"source_rev\":1,\"translated_text\":\"wrong cue\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":2,\"translated_text\":\"wrong revision\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c003\",\"source_rev\":2,\"translated_text\":\"Llamaré cuando llegue el ferry.\"}"
        "]}");
    expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "a file containing inapplicable entries still loads");
    const std::string original_file = read_text(overrides);

    QueryResult language_mismatch;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001",
                                 language_mismatch) == ResourceError::none,
           "query after ignoring a language mismatch succeeds");
    expect(language_mismatch.ok() &&
               language_mismatch.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
           "a translation for another language is ignored");

    QueryResult cue_missing;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c999",
                                 cue_missing) == ResourceError::none &&
               !cue_missing.cue.has_value(),
           "a personal entry does not invent an official cue");

    QueryResult revision_mismatch;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001",
                                 revision_mismatch) == ResourceError::none,
           "query after ignoring a source revision mismatch succeeds");
    expect(revision_mismatch.ok() &&
               revision_mismatch.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
           "a translation for another source_rev falls back to official text");

    QueryResult no_official_translation;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c003",
                                 no_official_translation) == ResourceError::none,
           "valid override for an officially untranslated cue succeeds");
    expect(no_official_translation.ok() &&
               no_official_translation.cue->translated_text ==
                   "Llamaré cuando llegue el ferry.",
           "valid override can fill an official missing translation");

    std::optional<SubtitlePack> other = open_demo_native();
    if (other.has_value()) {
        expect(other->attach_local_overrides(overrides, "zh-Hans") ==
                   ResourceError::language_mismatch,
               "overrides for another language than the official pack are rejected");
        QueryResult fallback;
        expect(other->query_at_time("fictional_demo_radio_01", 0.0, fallback) ==
                   ResourceError::none,
               "untranslated time query stays usable");
        expect(fallback.ok() && fallback.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
               "rejected language attach leaves official translations usable");
    }
    expect(read_text(overrides) == original_file,
           "loading inapplicable entries does not alter the player's file");
}

void test_local_translation_survives_official_pack_update_and_rollback() {
    const std::filesystem::path overrides = test_output("pack-update-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Mi saludo personal.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c002\",\"source_rev\":1,"
        "\"translated_text\":\"Mi revision antigua del puente.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c003\",\"source_rev\":2,"
        "\"translated_text\":\"Mi traduccion del ferry.\"},"
        "{\"language\":\"zh-Hans\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Otro idioma.\"}"
        "]}");
    const std::string player_file = read_text(overrides);

    std::optional<SubtitlePack> v1 = open_demo_native();
    if (!v1.has_value()) {
        return;
    }
    expect(v1->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "version 1 pack attaches to the player's update-proof file");
    QueryResult old_bridge;
    expect(v1->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c002", old_bridge) ==
               ResourceError::none &&
               old_bridge.ok() &&
               old_bridge.cue->translated_text == "Mi revision antigua del puente.",
           "revision 1 personal text applies to the matching official revision");

    expect(SubtitlePack::open(fixture("official_demo_native_identity_v2.sqlite"),
                              ExpectedIdentity{"radio", "demo-audio-rev-v1"}, v1) ==
               ResourceError::audio_revision_mismatch,
           "a mismatched update candidate is rejected when reopening into the active pack");
    expect(v1.has_value(), "failed update keeps the active pack available");
    if (!v1.has_value()) {
        return;
    }
    QueryResult after_failed_update;
    expect(v1->query_at_time("fictional_demo_radio_01", 3.0, after_failed_update) ==
               ResourceError::none &&
               after_failed_update.ok() &&
               after_failed_update.cue->translated_text == "Mi revision antigua del puente.",
           "failed update keeps the old pack and its personal translation active");
    expect(read_text(overrides) == player_file,
           "failed update does not alter the player's file");

    std::optional<SubtitlePack> v2 = open_demo_native_v2();
    if (!v2.has_value()) {
        return;
    }
    expect(v2->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "updated official pack still loads the same player file");
    QueryResult unchanged_cue;
    expect(v2->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", unchanged_cue) ==
               ResourceError::none &&
               unchanged_cue.ok() &&
               unchanged_cue.cue->translated_text == "Mi saludo personal." &&
               unchanged_cue.cue->source_rev == 1,
           "matching revision survives the official pack update");
    QueryResult stale_cue;
    expect(v2->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c002", stale_cue) ==
               ResourceError::none &&
               stale_cue.ok() &&
               stale_cue.cue->translated_text == "Call us after the bridge reopens." &&
               stale_cue.cue->source_rev == 2,
           "stale personal revision falls back to the updated official translation");
    QueryResult fill_missing;
    expect(v2->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c003", fill_missing) ==
               ResourceError::none &&
               fill_missing.ok() &&
               fill_missing.cue->translated_text == "Mi traduccion del ferry.",
           "still-matching revision fills an officially untranslated cue after update");
    expect(read_text(overrides) == player_file,
           "successful official pack update does not alter the player's file");

    std::optional<SubtitlePack> rolled_back = open_demo_native();
    if (rolled_back.has_value()) {
        expect(rolled_back->attach_local_overrides(overrides, "es-419") == ResourceError::none,
               "rollback to the previous official pack still loads the same file");
        QueryResult restored;
        expect(rolled_back->query_at_time("fictional_demo_radio_01", 3.0, restored) ==
                   ResourceError::none &&
                   restored.ok() &&
                   restored.cue->translated_text == "Mi revision antigua del puente.",
               "rollback restores applicability of the retained revision");
        expect(read_text(overrides) == player_file,
               "rollback does not alter the player's file");
    }
}

void test_local_translations_use_joined_catalog_identity_without_inventing_ids() {
    const std::filesystem::path overrides = test_output("catalog-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Personal desde catalogo.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c000\",\"source_rev\":1,"
        "\"translated_text\":\"Retired cue must not match.\"}]}");

    std::optional<SubtitlePack> without_catalog = open_demo_six_column();
    if (!without_catalog.has_value()) {
        return;
    }
    expect(without_catalog->identity_source() ==
               leonidaradio::resources::IdentitySource::unavailable,
           "six-column pack starts without identities");
    expect(without_catalog->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "personal file loads even when official cue identities are not yet joined");
    QueryResult no_identity;
    expect(without_catalog->query_at_time("fictional_demo_radio_01", 0.0, no_identity) ==
               ResourceError::none,
           "time lookup without identity still succeeds");
    expect(no_identity.ok() && no_identity.cue->cue_id.empty() &&
               no_identity.cue->translated_text ==
                   "Estás escuchando el turno nocturno.",
           "six-column lookup without identity never invents a cue_id or applies a guess");
    const std::filesystem::path catalog =
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" / "catalog" / "radio";
    expect(without_catalog->attach_catalog(catalog, kDemoExpected) == ResourceError::none,
           "official catalog can join after the personal file was loaded");
    QueryResult after_identity;
    expect(without_catalog->query_at_time("fictional_demo_radio_01", 0.0, after_identity) ==
               ResourceError::none &&
               after_identity.ok() &&
               after_identity.cue->translated_text == "Personal desde catalogo.",
           "catalog identity obtained later activates retained personal translations");

    std::optional<SubtitlePack> joined = open_demo_six_column();
    if (!joined.has_value()) {
        return;
    }
    expect(joined->attach_catalog(catalog, kDemoExpected) == ResourceError::none,
           "official catalog joins the six-column pack");
    expect(joined->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "personal file attaches using joined catalog identities");
    QueryResult by_time;
    expect(joined->query_at_time("fictional_demo_radio_01", 0.0, by_time) ==
               ResourceError::none &&
               by_time.ok() &&
               by_time.cue->cue_id == "demo_radio_01_c001" &&
               by_time.cue->source_rev == 1 &&
               by_time.cue->translated_text == "Personal desde catalogo.",
           "catalog-joined time lookup prefers the matching personal translation");
    QueryResult by_id;
    expect(joined->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c002", by_id) ==
               ResourceError::none &&
               by_id.ok() &&
               by_id.cue->translated_text == "Llámanos cuando vuelvan a abrir el puente.",
           "catalog-joined cue without personal text keeps the official translation");
}

void test_invalid_personal_updates_roll_back_and_retain_the_file() {
    const std::filesystem::path overrides = test_output("rollback-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Version valida.\"}]}");
    const std::string valid_file = read_text(overrides);

    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "valid personal file loads before a failed update");

    const std::filesystem::path malformed = test_output("malformed-override.json");
    write_text(malformed, "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[");
    expect(pack->attach_local_overrides(malformed, "es-419") == ResourceError::invalid_schema,
           "malformed personal update is rejected");
    expect(read_text(malformed) == "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[",
           "a rejected malformed update leaves the file byte-for-byte unchanged");

    QueryResult after_malformed;
    expect(pack->query_at_time("fictional_demo_radio_01", 0.0, after_malformed) ==
               ResourceError::none &&
               after_malformed.ok() &&
               after_malformed.cue->translated_text == "Version valida.",
           "failed personal update rolls back to the previously active personal text");

    const std::filesystem::path wrong_language = test_output("wrong-language-update.json");
    write_text(wrong_language,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"zh-Hans\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"新的语言\"}]}");
    const std::string wrong_language_file = read_text(wrong_language);
    expect(pack->attach_local_overrides(wrong_language, "zh-Hans") ==
               ResourceError::language_mismatch,
           "updating with another language is rejected");
    QueryResult after_language;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", after_language) ==
               ResourceError::none &&
               after_language.ok() &&
               after_language.cue->translated_text == "Version valida.",
           "failed language update keeps the previous personal overlay active");
    expect(read_text(wrong_language) == wrong_language_file &&
               read_text(overrides) == valid_file,
           "failed language update leaves both personal files unchanged");

    const std::filesystem::path wrong_resource = test_output("wrong-resource-update.json");
    write_text(wrong_resource,
        "{\"schema_version\":1,\"resource_id\":\"music\",\"overrides\":[]}");
    expect(pack->attach_local_overrides(wrong_resource, "es-419") ==
               ResourceError::resource_mismatch,
           "personal file for another resource is rejected");

    QueryResult after_resource;
    expect(pack->query_at_time("fictional_demo_radio_01", 0.0, after_resource) ==
               ResourceError::none &&
               after_resource.ok() &&
               after_resource.cue->translated_text == "Version valida.",
           "rejected resource update keeps the previous overlay active");

    expect(pack->attach_local_overrides(test_output("missing.json"), "es-419") ==
               ResourceError::open_failed,
           "missing personal file reports open failure");
    QueryResult after_missing;
    expect(pack->query_at_time("fictional_demo_radio_01", 0.0, after_missing) ==
               ResourceError::none &&
               after_missing.ok() &&
               after_missing.cue->translated_text == "Version valida.",
           "missing update keeps the last valid overlay active");
    expect(read_text(overrides) == valid_file,
           "all personal update failures leave the last valid player file unchanged");
}

void test_duplicate_personal_entries_are_rejected_without_changing_the_file() {
    const std::filesystem::path duplicates = test_output("duplicate-overrides.json");
    write_text(duplicates,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Primera.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Segunda.\"}]}");
    const std::string original = read_text(duplicates);
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    expect(pack->attach_local_overrides(duplicates, "es-419") == ResourceError::invalid_schema,
           "duplicate personal entries for the same language and revision are rejected");
    QueryResult result;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", result) ==
               ResourceError::none &&
               result.ok() &&
               result.cue->translated_text == "Estás escuchando el turno nocturno.",
           "a rejected duplicate file does not partially override official text");
    expect(read_text(duplicates) == original,
           "a rejected duplicate file is retained byte-for-byte");
}

void test_personal_entries_with_different_revisions_and_extensions_coexist() {
    const std::filesystem::path overrides = test_output("multi-revision-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"future_field\":{\"ignored\":true},"
        "\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Revision uno.\",\"author_note\":\"mine\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":2,"
        "\"translated_text\":\"Revision dos.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c002\",\"source_rev\":1,"
        "\"translated_text\":\"Linea uno\\n\\\"citada\\\" \\u00e1\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c002\",\"source_rev\":2,"
        "\"translated_text\":\"Revision dos.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c003\",\"source_rev\":999999,"
        "\"translated_text\":\"Futura revision.\"}"
        "]}");
    const std::string original = read_text(overrides);
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "unknown extension fields and multiple revisions are accepted");

    QueryResult first_revision;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001",
                                 first_revision) == ResourceError::none &&
               first_revision.ok() &&
               first_revision.cue->translated_text == "Revision uno.",
           "query selects the personal entry matching the current source_rev");
    QueryResult another_cue;
    expect(pack->query_at_time("fictional_demo_radio_01", 2.6, another_cue) ==
               ResourceError::none &&
               another_cue.ok() &&
               another_cue.cue->translated_text == escaped_personal_text(),
           "escaped JSON personal text is decoded for another cue and time query");
    QueryResult future_revision;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c003",
                                 future_revision) == ResourceError::none &&
               future_revision.ok() &&
               future_revision.cue->translated_text.empty() &&
               future_revision.cue->source_text == "I'll call once the ferry docks.",
           "a personal revision not present in the official pack is retained and skipped");
    expect(read_text(overrides) == original,
           "retained future revision stays present in the unchanged player file");

    std::optional<SubtitlePack> v2 = open_demo_native_v2();
    if (v2.has_value()) {
        expect(v2->attach_local_overrides(overrides, "es-419") == ResourceError::none,
               "same multiple-revision personal file loads after official update");
        QueryResult second_revision;
        expect(v2->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c002",
                                   second_revision) == ResourceError::none &&
                   second_revision.ok() &&
                   second_revision.cue->translated_text == "Revision dos.",
               "old revision stays retained while a newer source_rev becomes active");
    }

    std::optional<SubtitlePack> six_columns = open_demo_six_column();
    if (six_columns.has_value()) {
        const std::filesystem::path catalog =
            std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "tests" / "fixtures" / "catalog" / "radio";
        expect(six_columns->attach_catalog(catalog, kDemoExpected) == ResourceError::none,
               "catalog joins before loading a multi-revision file");
        expect(six_columns->attach_local_overrides(overrides, "es-419") == ResourceError::none,
               "catalog-joined pack loads a multi-revision personal file");
        QueryResult joined_time;
        expect(six_columns->query_at_time("fictional_demo_radio_01", 2.6, joined_time) ==
                   ResourceError::none &&
                   joined_time.ok() &&
                   joined_time.cue->translated_text == escaped_personal_text(),
               "catalog identity also matches the escaped personal text at time query");
    }
}

void test_large_source_revisions_match_without_rounding() {
    const std::filesystem::path catalog_root = test_output("large-revision-catalog");
    const std::filesystem::path radio = catalog_root / "radio";
    std::filesystem::create_directories(radio / "original-demo");
    write_text(radio / "resource.json",
        "{\"resource_id\":\"radio\",\"audio_revision\":\"demo-audio-rev-v1\"}");
    write_text(radio / "original-demo" / "cues.jsonl",
        "{\"cue_id\":\"demo_radio_01_c001\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"start_ms\":0,\"end_ms\":2400,\"source_language\":\"en\",\"speaker\":\"host\","
        "\"source_text\":\"You're listening to the night shift.\",\"source_rev\":9007199254740"
        "993}\n"
        "{\"cue_id\":\"demo_radio_01_c002\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"start_ms\":2600,\"end_ms\":5000,\"source_language\":\"en\",\"speaker\":\"host\","
        "\"source_text\":\"Call us when the bridge reopens.\",\"source_rev\":9007199254740992}\n"
        "{\"cue_id\":\"demo_radio_01_c003\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"start_ms\":5200,\"end_ms\":7900,\"source_language\":\"en\",\"speaker\":\"caller\","
        "\"source_text\":\"I'll call once the ferry docks.\",\"source_rev\":9223372036854775807}\n");
    const std::filesystem::path overrides = test_output("large-revision-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1e0,\"resource_id\":\"radio\",\"extension_ratio\":1.5,"
        "\"extension_large\":9223372036854775808,\"extension_zero\":0.0e+999,"
        "\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":9007199254740992,"
        "\"translated_text\":\"Revision redondeada.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":9007199254740"
        "993.0,"
        "\"translated_text\":\"Revision exacta.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c002\",\"source_rev\":9007199254740992,"
        "\"translated_text\":\"Revision vecina.\"},"
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c003\",\"source_rev\":9223372036854775807,"
        "\"translated_text\":\"Revision maxima.\"}]}");
    std::optional<SubtitlePack> pack = open_demo_six_column();
    if (!pack.has_value()) {
        return;
    }
    expect(pack->attach_catalog(radio, kDemoExpected) == ResourceError::none,
           "catalog with source revisions beyond double precision joins exactly");
    expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::none,
           "integer-valued JSON revisions beyond double precision remain valid and distinct");
    QueryResult exact;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", exact) ==
               ResourceError::none &&
               exact.ok() && exact.cue->source_rev ==
                   INT64_C(9007199254740992) + 1 &&
               exact.cue->translated_text == "Revision exacta.",
           "personal revision 2^53+1 applies only to its exact official revision");
    QueryResult neighbour;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c002", neighbour) ==
               ResourceError::none &&
               neighbour.ok() && neighbour.cue->translated_text == "Revision vecina.",
           "revision 2^53 retains its own personal text");
    QueryResult maximum;
    expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c003", maximum) ==
               ResourceError::none &&
               maximum.ok() && *maximum.cue->source_rev == INT64_MAX &&
               maximum.cue->translated_text == "Revision maxima.",
           "largest int64 revision remains valid and exact");
    for (const std::string& outside : {
             "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
             "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
             "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":9223372036854775808,"
             "\"translated_text\":\"Demasiado grande.\"}]}",
             "{\"schema_version\":9223372036854775808,\"resource_id\":\"radio\",\"overrides\":[]}"}) {
        write_text(overrides, outside);
        expect(pack->attach_local_overrides(overrides, "es-419") == ResourceError::invalid_schema,
               "integer beyond the int64 boundary is rejected");
        QueryResult retained;
        expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001", retained) ==
                   ResourceError::none &&
                   retained.ok() && retained.cue->translated_text == "Revision exacta.",
               "out-of-range integer update retains the previous personal text");
    }
}

void test_invalid_personal_fields_do_not_replace_active_overrides() {
    const std::filesystem::path base = test_output("invalid-override-cases.json");
    write_text(base,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\","
        "\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,"
        "\"translated_text\":\"Activa.\"}]}");
    std::optional<SubtitlePack> pack = open_demo_native();
    if (!pack.has_value()) {
        return;
    }
    expect(pack->attach_local_overrides(base, "es-419") == ResourceError::none,
           "baseline personal translation activates before invalid updates");
    const std::filesystem::path broken = test_output("invalid-override-update.json");
    const std::string invalid_files[] = {
        "[]",
        "{\"schema_version\":2,\"resource_id\":\"radio\",\"overrides\":[]}",
        "{\"schema_version\":+1,\"resource_id\":\"radio\",\"overrides\":[]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":01}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":1.}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":.5}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":1e}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":-}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":NaN}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":Infinity}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[],\"ignored\":0x1}",
        "{\"schema_version\":1,\"overrides\":[]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\"}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":{}}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[1]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":0,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\" \",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"\\t\\r\\n\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"bad id\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\" \",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"\\t\\r\\n\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1.5,\"translated_text\":\"x\"}]}",
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[{\"language\":\"es-419\",\"audio_id\":\"fictional_demo_radio_01\",\"cue_id\":\"demo_radio_01_c001\",\"source_rev\":1,\"translated_text\":1}]}",
        "{\"schema_version\":1,\"schema_version\":2,\"resource_id\":\"radio\",\"overrides\":[]}"
    };
    int index = 0;
    for (const std::string& content : invalid_files) {
        write_text(broken, content);
        const ResourceError error = pack->attach_local_overrides(broken, "es-419");
        if (error != ResourceError::invalid_schema) {
            std::cerr << "INFO: invalid override case " << index << " returned "
                      << static_cast<int>(error) << '\n';
        }
        expect(error == ResourceError::invalid_schema,
               "invalid personal file case " + std::to_string(index) + " is rejected");
        QueryResult still_active;
        expect(pack->query_by_cue_id("fictional_demo_radio_01", "demo_radio_01_c001",
                                     still_active) == ResourceError::none &&
                   still_active.ok() &&
                   still_active.cue->translated_text == "Activa.",
               "invalid personal file case " + std::to_string(index) +
                   " rolls back to the active personal translation");
        expect(read_text(broken) == content,
               "invalid personal file case " + std::to_string(index) + " is not rewritten");
        ++index;
    }
}

void test_optional_real_release_local_translation() {
    if (env_real_path() == nullptr) {
        return;
    }
    const ExpectedIdentity expected{
        "radio",
        "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"};
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(env_real_path(), expected, pack) == ResourceError::none,
           "real release pack opens for personal translation acceptance");
    if (!pack.has_value()) {
        return;
    }
    expect(pack->identity_source() == leonidaradio::resources::IdentitySource::pack_native,
           "real v1.3.0 SQLite has native cue identity rather than requiring a catalog");
    const std::filesystem::path overrides = test_output("real-zh-overrides.json");
    write_text(overrides,
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":["
        "{\"language\":\"zh-Hans\",\"audio_id\":\"audio_1141c7000_00000000_007e6f88\","
        "\"cue_id\":\"radio_audio_1141c7000_00000000_007e6f88_c0001\",\"source_rev\":1,"
        "\"translated_text\":\"LOCAL_ZH_REV_1\"},"
        "{\"language\":\"zh-Hans\",\"audio_id\":\"audio_1141c7000_00000000_007e6f88\","
        "\"cue_id\":\"radio_audio_1141c7000_00000000_007e6f88_c0001\",\"source_rev\":2,"
        "\"translated_text\":\"LOCAL_ZH_REV_2\"}]}");
    const std::string original = read_text(overrides);
    expect(pack->attach_local_overrides(overrides, "zh-Hans") == ResourceError::none,
           "real release pack loads a player's Chinese personal translation");
    QueryResult by_id;
    expect(pack->query_by_cue_id("audio_1141c7000_00000000_007e6f88",
                                 "radio_audio_1141c7000_00000000_007e6f88_c0001", by_id) ==
               ResourceError::none &&
               by_id.ok() &&
               by_id.cue->translated_text == "LOCAL_ZH_REV_1",
           "real release query uses the valid personal Chinese translation");
    QueryResult by_time;
    expect(pack->query_at_time("audio_1141c7000_00000000_007e6f88", 0.6, by_time) ==
               ResourceError::none &&
               by_time.ok() &&
               by_time.cue->translated_text == "LOCAL_ZH_REV_1",
           "real release time query prefers the same personal translation");
    expect(read_text(overrides) == original,
           "real pack queries leave the player's personal file untouched");

    std::optional<SubtitlePack> wrong_language;
    expect(SubtitlePack::open(env_real_path(), expected, wrong_language) == ResourceError::none,
           "real release pack reopens for language mismatch check");
    if (wrong_language.has_value()) {
        expect(wrong_language->attach_local_overrides(overrides, "ru") ==
                   ResourceError::language_mismatch,
               "real Chinese pack rejects personal overrides requested as Russian");
        QueryResult official;
        expect(wrong_language->query_by_cue_id("audio_1141c7000_00000000_007e6f88",
                                               "radio_audio_1141c7000_00000000_007e6f88_c0001",
                                               official) == ResourceError::none &&
                   official.ok() && !official.cue->translated_text.empty() &&
                   official.cue->translated_text != "LOCAL_ZH_REV_1",
               "rejected real-pack attachment leaves official Chinese translation active");
    }
}

void test_optional_real_release_pack() {
    if (env_real_path() == nullptr) {
        return;
    }

    const ExpectedIdentity expected{
        "radio",
        "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"};
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(env_real_path(), expected, pack) == ResourceError::none,
           "optional real release pack opens with matching metadata");
    if (!pack.has_value()) {
        return;
    }

    QueryResult by_cue;
    expect(pack->query_by_cue_id("audio_1141c7000_00000000_007e6f88",
                                 "radio_audio_1141c7000_00000000_007e6f88_c0001", by_cue) ==
               ResourceError::none,
           "real release native cue query succeeds");
    expect(by_cue.ok(), "real release native cue exists");
    if (by_cue.cue.has_value()) {
        expect(by_cue.cue->source_text == "We're dealing with gbedu only on AfroBank FM.",
               "real release source text matches");
        expect(!by_cue.cue->translated_text.empty(), "real release translation is present");
        expect(by_cue.cue->source_rev.has_value() && *by_cue.cue->source_rev == 1,
               "real release source_rev is present");
    }

    if (env_real_catalog_path() != nullptr) {
        const ResourceError catalog_error = pack->attach_catalog(env_real_catalog_path(), expected);
        expect(catalog_error == ResourceError::none,
               "real release pack agrees with pinned official catalog identity");
        if (catalog_error != ResourceError::none) {
            std::cerr << "INFO: catalog error code=" << static_cast<int>(catalog_error) << '\n';
        }
    }

    QueryResult real_time;
    expect(pack->query_at_time("audio_1141e8000_00000000_0e490b1d", 8.0, real_time) ==
               ResourceError::none,
           "real release adjacent boundary query succeeds");
    expect(real_time.ok() && real_time.cue->cue_id ==
               "radio_audio_1141e8000_00000000_0e490b1d_c0003",
           "real release adjacent boundary selects the half-open next cue");
}

void test_optional_real_release_partial_translation_pack() {
    if (env_real_partial_path() == nullptr) {
        return;
    }

    const ExpectedIdentity expected{
        "radio",
        "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"};
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(env_real_partial_path(), expected, pack) == ResourceError::none,
           "optional real community pack opens with matching metadata");
    if (!pack.has_value()) {
        return;
    }

    QueryResult translated;
    expect(pack->query_by_cue_id("audio_1141c7000_00000000_007e6f88",
                                 "radio_audio_1141c7000_00000000_007e6f88_c0001", translated) ==
               ResourceError::none,
           "real community translated cue query succeeds");
    expect(translated.ok() && !translated.cue->translated_text.empty(),
           "real community pack includes a known translated cue");

    QueryResult untranslated;
    expect(pack->query_at_time("audio_114d74000_00000000_1629b2c7", 1.0, untranslated) ==
               ResourceError::none,
           "real community untranslated cue time query succeeds");
    expect(untranslated.ok(), "real community untranslated cue is not dropped");
    if (untranslated.cue.has_value()) {
        expect(untranslated.cue->source_text == "[Singing; language unconfirmed]",
               "real community untranslated cue keeps original text");
        expect(untranslated.cue->translated_text.empty(),
               "real community untranslated cue keeps empty translation");
        expect(untranslated.cue->source_rev.has_value() && *untranslated.cue->source_rev == 1,
               "real community untranslated cue keeps source_rev");
    }
}

}  // namespace

int main() {
    test_native_identity_pack_reads_known_cue_by_id();
    test_wrong_resource_and_audio_revision_are_rejected();
    test_missing_track_and_wrong_track_are_skipped();
    test_time_query_uses_half_open_boundaries_and_handles_gaps();
    test_missing_translation_keeps_source_and_revision();
    test_six_column_spec_pack_allows_time_query_but_reports_identity_unavailable();
    test_six_column_pack_uses_official_catalog_identity_join();
    test_native_pack_rejects_catalog_identity_mismatch();
    test_valid_local_translation_overrides_official_translation();
    test_local_translation_matches_language_cue_and_source_revision();
    test_local_translation_survives_official_pack_update_and_rollback();
    test_local_translations_use_joined_catalog_identity_without_inventing_ids();
    test_invalid_personal_updates_roll_back_and_retain_the_file();
    test_duplicate_personal_entries_are_rejected_without_changing_the_file();
    test_personal_entries_with_different_revisions_and_extensions_coexist();
    test_large_source_revisions_match_without_rounding();
    test_invalid_personal_fields_do_not_replace_active_overrides();
    test_optional_real_release_local_translation();
    test_optional_real_release_pack();
    test_optional_real_release_partial_translation_pack();
    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all resource tests passed\n";
    return EXIT_SUCCESS;
}

