#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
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
    test_optional_real_release_pack();
    test_optional_real_release_partial_translation_pack();
    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all resource tests passed\n";
    return EXIT_SUCCESS;
}

