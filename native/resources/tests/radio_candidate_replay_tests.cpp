#include "leonidaradio/resources/radio_candidate_replay.hpp"

#include <winsqlite/winsqlite3.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using leonidaradio::resources::CandidatePower;
using leonidaradio::resources::CandidateReplayInputs;
using leonidaradio::resources::CandidateReplayResult;
using leonidaradio::resources::CandidateSample;
using leonidaradio::resources::CandidateStatus;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::replay_candidate_log;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path fixture_root() {
    return std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR) / "radio-candidate-replay";
}

std::filesystem::path reset_scene(const char* name) {
    const std::filesystem::path root = std::filesystem::absolute(fixture_root()).lexically_normal();
    const std::filesystem::path scene = (root / name).lexically_normal();
    expect(scene.parent_path() == root && scene != root,
           "fixture scene stays directly inside its test output directory");
    std::error_code error;
    std::filesystem::remove_all(scene, error);
    expect(!error, "previous fixture scene is removed");
    std::filesystem::create_directories(scene, error);
    expect(!error, "fixture scene is created");
    return scene;
}

void execute_sql(sqlite3* database, const char* sql) {
    char* error_message = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error_message);
    if (result != SQLITE_OK) {
        std::cerr << "SQLite fixture error: "
                  << (error_message == nullptr ? "unknown" : error_message) << '\n';
    }
    expect(result == SQLITE_OK, "fixture SQL executes");
    sqlite3_free(error_message);
}

std::filesystem::path create_pack(
    const std::filesystem::path& scene,
    const char* name,
    const char* resource_id,
    const char* audio_revision,
    const char* audio_id,
    double start_seconds,
    double end_seconds,
    const char* cue_id) {
    const std::filesystem::path database_path = scene / (std::string(name) + ".sqlite");
    sqlite3* database = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &database) == SQLITE_OK && database != nullptr,
           "fixture SQLite database opens");
    if (database == nullptr) {
        return database_path;
    }
    execute_sql(database,
        "BEGIN;"
        "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);"
        "INSERT INTO meta VALUES ('resource_id', 'music');"
        "INSERT INTO meta VALUES ('audio_revision', 'replay-fixture-rev');"
        "INSERT INTO meta VALUES ('schema_version', '1');"
        "INSERT INTO meta VALUES ('language', 'zh-Hans');"
        "CREATE TABLE subtitle_cue ("
        "audio_id TEXT, a REAL, b REAL, src TEXT, zh TEXT, speaker TEXT, "
        "cue_id TEXT, source_rev INTEGER);"
        "COMMIT;");
    sqlite3_stmt* statement = nullptr;
    const int prepare = sqlite3_prepare_v2(
        database,
        "UPDATE meta SET value = ? WHERE key = 'resource_id';"
        "DELETE FROM subtitle_cue;",
        -1,
        &statement,
        nullptr);
    expect(prepare == SQLITE_OK, "resource fixture update prepares");
    if (statement != nullptr) {
        sqlite3_finalize(statement);
    }
    const std::string update_resource =
        std::string("BEGIN; UPDATE meta SET value='") + resource_id +
        "' WHERE key='resource_id'; UPDATE meta SET value='" + audio_revision +
        "' WHERE key='audio_revision'; COMMIT;";
    execute_sql(database, update_resource.c_str());

    const int cue_prepare = sqlite3_prepare_v2(
        database,
        "INSERT INTO subtitle_cue VALUES (?, ?, ?, 'SOURCE_ONLY', 'TRANSLATION_ONLY', "
        "'instrumental', ?, 1);",
        -1,
        &statement,
        nullptr);
    expect(cue_prepare == SQLITE_OK, "cue fixture insert prepares");
    if (cue_prepare == SQLITE_OK && statement != nullptr) {
        sqlite3_bind_text(statement, 1, audio_id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(statement, 2, start_seconds);
        sqlite3_bind_double(statement, 3, end_seconds);
        sqlite3_bind_text(statement, 4, cue_id, -1, SQLITE_TRANSIENT);
        expect(sqlite3_step(statement) == SQLITE_DONE, "cue fixture row inserts");
    }
    if (statement != nullptr) {
        sqlite3_finalize(statement);
    }
    expect(sqlite3_close_v2(database) == SQLITE_OK, "fixture SQLite database closes");
    return database_path;
}

std::string ready_line() {
    return "[2026-12-30 23:01:25.427] event=radio_auto_probe_ready candidate_only=yes\n";
}

std::string watch_line(
    int seq,
    const std::string& station,
    const std::string& arg0,
    const std::string& arg1,
    int ret) {
    std::ostringstream line;
    line << "[2026-12-30 23:01:37.249] event=radio_auto_probe_watch seq=" << seq
         << " name=VI_IS_ENTITY_RADIO_ON station=" << station << " argc=3 "
         << "arg0=" << arg0 << " arg1=" << arg1 << " arg2=0 ret=" << ret
         << " retc=1 candidate_raw_only=yes trusted_playback_identity=no\n";
    return line.str();
}

std::string retune_line(int seq, const std::string& station, int ret) {
    std::ostringstream line;
    line << "[2026-12-30 23:01:40.249] event=radio_auto_probe_watch seq=" << seq
         << " name=IS_RADIO_RETUNING station=" << station
         << " argc=0 ret=" << ret << " retc=1\n";
    return line.str();
}

std::string query_line(
    const std::string& station,
    const std::string& track_hash,
    double play_time,
    double duration,
    const std::string& query_status = "ok",
    const std::string& source = "active_fiber_query") {
    std::ostringstream line;
    line << "[2026-12-30 23:01:34.447] event=radio_auto_probe_active_query "
         << "source=" << source << " host_monotonic_ms=125078406 station=" << station
         << " query_status=" << query_status
         << " avail=" << (query_status == "ok" ? "1,1,1" : "0,0,0")
         << " track_hash=" << track_hash << " play_time=" << std::fixed << std::setprecision(6)
         << play_time << " duration=" << duration
         << " candidate_only=yes trusted_playback_identity=no\n";
    return line.str();
}

std::filesystem::path write_log(
    const std::filesystem::path& scene,
    const char* name,
    const std::string& content) {
    const std::filesystem::path path = scene / name;
    std::ofstream log(path, std::ios::binary | std::ios::trunc);
    log << content;
    expect(static_cast<bool>(log), "fixture log writes");
    return path;
}

std::vector<const CandidateSample*> query_samples(const CandidateReplayResult& result) {
    std::vector<const CandidateSample*> samples;
    for (const CandidateSample& sample : result.samples) {
        if (sample.status != CandidateStatus::session_ready &&
            sample.status != CandidateStatus::raw_watch &&
            sample.status != CandidateStatus::invalid_event &&
            sample.status != CandidateStatus::ignored_event) {
            samples.push_back(&sample);
        }
    }
    return samples;
}

std::vector<const CandidateSample*> cue_hit_samples(const CandidateReplayResult& result) {
    std::vector<const CandidateSample*> samples;
    for (const CandidateSample& sample : result.samples) {
        if (sample.status == CandidateStatus::cue_hit) {
            samples.push_back(&sample);
        }
    }
    return samples;
}

void test_music_boundary_at_ten_eleven_and_twenty() {
    const std::filesystem::path scene = reset_scene("music-boundary");
    const std::filesystem::path pack = create_pack(
        scene, "music", "music", "replay-fixture-rev",
        "ebef8e8e", 10.0, 20.0, "music_ebef8e8e_c0003");
    const std::filesystem::path log = write_log(
        scene, "boundary.log",
        ready_line() + watch_line(1, "507960687", "1111111111111111", "2222222222222222", 1) +
        query_line("507960687", "0xEBEF8E8E", 20.0, 30.0) +
        query_line("507960687", "0xEBEF8E8E", 19.0, 30.0) +
        query_line("507960687", "0xEBEF8E8E", 10.0, 30.0));

    CandidateReplayInputs inputs;
    inputs.log_path = log;
    inputs.pack_path = pack;
    inputs.expected = ExpectedIdentity{"music", "replay-fixture-rev"};

    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    expect(errors.empty(), "boundary replay has no setup errors");
    expect(result.summary.cue_hits == 2 && result.summary.no_cue == 1,
           "elapsed 10 and 11 hit; half-open end 20 misses [10,20)");

    const std::vector<const CandidateSample*> samples = query_samples(result);
    expect(samples.size() == 3, "boundary log emits three query samples");
    if (samples.size() != 3) {
        return;
    }
    expect(samples[0]->status == CandidateStatus::cue_hit &&
               samples[0]->elapsed_candidate == "10.000000" &&
               samples[0]->audio_id == "ebef8e8e" &&
               samples[0]->cue_id == "music_ebef8e8e_c0003" &&
               samples[0]->cue_start_seconds == 10.0 &&
               samples[0]->cue_end_seconds == 20.0 &&
               samples[0]->candidate_visible &&
               !samples[0]->trusted_playback_identity,
           "elapsed 10 hits with bare eight-hex audio_id and diagnostic-only visibility");
    expect(samples[1]->status == CandidateStatus::cue_hit &&
               samples[1]->elapsed_candidate == "11.000000" &&
               samples[1]->cue_id == "music_ebef8e8e_c0003",
           "elapsed 11 hits inside [10,20)");
    expect(samples[2]->status == CandidateStatus::no_cue &&
               samples[2]->elapsed_candidate == "20.000000" &&
               samples[2]->cue_id.empty() &&
               !samples[2]->candidate_visible,
           "elapsed 20 misses at exclusive cue end");
}

void test_power_scope_extra_object_and_track_identity() {
    const std::filesystem::path scene = reset_scene("power-scope");
    const std::filesystem::path pack = create_pack(
        scene, "music", "music", "replay-fixture-rev",
        "ebef8e8e", 10.0, 20.0, "music_ebef8e8e_c0003");
    const std::string same_object = watch_line(
        1, "220012015", "1111111111111111", "2222222222222222", 1);
    const std::string off = watch_line(
        2, "220012015", "1111111111111111", "2222222222222222", 0);
    const std::string extra_object = watch_line(
        3, "220012015", "3333333333333333", "4444444444444444", 1);
    const std::filesystem::path log = write_log(
        scene, "power-scope.log",
        ready_line() + same_object +
        query_line("220012015", "0xEBEF8E8E", 20.0, 30.0) +
        query_line("220012015", "0x5323FBA6", 20.0, 30.0) +
        off + query_line("220012015", "0xEBEF8E8E", 19.0, 30.0) +
        extra_object + query_line("220012015", "0xEBEF8E8E", 19.0, 30.0));

    CandidateReplayInputs inputs{log, pack, {"music", "replay-fixture-rev"}};
    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    expect(errors.empty(), "scope replay has no setup errors");
    const std::vector<const CandidateSample*> hits = cue_hit_samples(result);
    expect(hits.size() == 3, "valid times resolve cues independently of candidate visibility");
    if (hits.size() != 3) {
        return;
    }
    expect(hits[0]->candidate_visible && hits[0]->cue_id == "music_ebef8e8e_c0003" &&
               hits[0]->watch_scope_candidate,
           "same station and complete on-watch makes the candidate visible");
    expect(!hits[1]->candidate_visible && hits[1]->power == CandidatePower::off &&
               hits[1]->cue_id == "music_ebef8e8e_c0003",
           "power off suppresses visibility without reusing a cached cue");
    expect(!hits[2]->candidate_visible && hits[2]->cue_id == "music_ebef8e8e_c0003",
           "an extra watch object clears candidate scope even when it returns on");
    expect(result.summary.no_cue == 1 && result.summary.no_cue_tracks == 1,
           "same-duration different track is queried by its exact audio_id");
}

void test_exact_event_source_and_duplicate_fields() {
    const std::filesystem::path scene = reset_scene("parser");
    const std::filesystem::path pack = create_pack(
        scene, "music", "music", "replay-fixture-rev",
        "ebef8e8e", 10.0, 20.0, "music_ebef8e8e_c0003");
    const std::string duplicate_play =
        "[2026-12-30 23:01:35.447] event=radio_auto_probe_active_query "
        "source=active_fiber_query host_monotonic_ms=125079406 station=220012015 "
        "query_status=ok avail=1,1,1 track_hash=0xEBEF8E8E play_time=20.000000 "
        "play_time=10.000000 duration=30.000000 candidate_only=yes "
        "trusted_playback_identity=no\n";
    const std::string duplicate_event =
        "[2026-12-30 23:01:37.447] event=radio_auto_probe_ready "
        "event=radio_auto_probe_active_query source=active_fiber_query "
        "station=220012015 query_status=ok avail=1,1,1 track_hash=0xEBEF8E8E "
        "play_time=20.000000 duration=30.000000 candidate_only=yes "
        "trusted_playback_identity=no\n";
    const std::filesystem::path log = write_log(
        scene, "parser.log",
        ready_line() +
        watch_line(1, "220012015", "1111111111111111", "2222222222222222", 1) +
        "[2026-12-30 23:01:26.427] note=event=radio_auto_probe_ready ignored=yes\n" +
        query_line("220012015", "0xEBEF8E8E", 20.0, 30.0) +
        duplicate_play +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0, "ok", "prefix_active_fiber_query") +
        "[2026-12-30 23:01:36.427] xevent=radio_auto_probe_ready ignored=yes\n" +
        duplicate_event +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0) +
        ready_line() +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0));

    CandidateReplayInputs inputs{log, pack, {"music", "replay-fixture-rev"}};
    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    expect(errors.empty(), "parser replay has no setup errors");
    expect(result.summary.sessions == 2,
           "embedded or duplicate event fields never act as session boundaries");
    expect(result.summary.cue_hits == 3 && result.summary.no_cue == 0,
           "only exact active query events with complete non-duplicate fields query cues");
    const std::vector<const CandidateSample*> hits = cue_hit_samples(result);
    expect(hits.size() == 3,
           "valid queries before and after malformed lines still resolve cues");
    if (hits.size() == 3) {
        expect(hits[0]->candidate_visible && hits[1]->candidate_visible,
               "embedded event, duplicate query field, bad source, and duplicate event preserve scope");
        expect(!hits[2]->candidate_visible && hits[2]->power == CandidatePower::unknown,
               "an exact ready resets observed power before later queries");
    }
}

void test_invalid_time_status_and_fields_never_query_cues() {
    const std::filesystem::path scene = reset_scene("invalid");
    const std::filesystem::path pack = create_pack(
        scene, "music", "music", "replay-fixture-rev",
        "ebef8e8e", 0.0, 30.0, "music_ebef8e8e_c0001");
    const std::string missing_time =
        "[2026-12-30 23:01:35.447] event=radio_auto_probe_active_query "
        "source=active_fiber_query station=220012015 query_status=ok avail=1,1,1 "
        "track_hash=0xEBEF8E8E play_time=unavailable duration=30.000000 "
        "candidate_only=yes trusted_playback_identity=no\n";
    const std::string nan_time =
        "[2026-12-30 23:01:36.447] event=radio_auto_probe_active_query "
        "source=active_fiber_query station=220012015 query_status=ok avail=1,1,1 "
        "track_hash=0xEBEF8E8E play_time=nan duration=30.000000 "
        "candidate_only=yes trusted_playback_identity=no\n";
    const std::string invalid_range =
        "[2026-12-30 23:01:37.447] event=radio_auto_probe_active_query "
        "source=active_fiber_query station=220012015 query_status=ok avail=1,1,1 "
        "track_hash=0xEBEF8E8E play_time=31.000000 duration=30.000000 "
        "candidate_only=yes trusted_playback_identity=no\n";
    const std::string blocked =
        query_line("0", "unavailable", 0.0, 0.0, "station_missing");
    const std::filesystem::path log = write_log(
        scene, "invalid.log",
        ready_line() +
        watch_line(1, "220012015", "1111111111111111", "2222222222222222", 1) +
        missing_time + nan_time + invalid_range + blocked);

    CandidateReplayInputs inputs{log, pack, {"music", "replay-fixture-rev"}};
    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    expect(errors.empty(), "invalid candidate diagnostics are not replay setup errors");
    expect(result.summary.missing_fields == 2 && result.summary.invalid_time == 1 &&
               result.summary.query_blocked == 1,
           "missing, non-finite, illegal range, and non-ok queries are reported distinctly");
    expect(result.summary.cue_hits == 0 && result.summary.no_cue == 0,
           "invalid time candidates never invoke the subtitle cue lookup");
    for (const CandidateSample* sample : query_samples(result)) {
        expect(!sample->query_ok && sample->cue_id.empty() && !sample->candidate_visible,
               "invalid query has no cue identity or visibility");
    }
}

void test_retune_and_incomplete_watch_clear_candidate_scope() {
    const std::filesystem::path scene = reset_scene("retune-scope");
    const std::filesystem::path pack = create_pack(
        scene, "music", "music", "replay-fixture-rev",
        "ebef8e8e", 10.0, 20.0, "music_ebef8e8e_c0003");
    const std::string incomplete_watch =
        "[2026-12-30 23:01:39.249] event=radio_auto_probe_watch seq=4 "
        "name=VI_IS_ENTITY_RADIO_ON station=220012015 argc=3 "
        "arg0=1111111111111111 arg2=0 ret=1 retc=1\n";
    const std::filesystem::path log = write_log(
        scene, "retune-scope.log",
        ready_line() +
        watch_line(1, "220012015", "1111111111111111", "2222222222222222", 1) +
        query_line("220012015", "0xEBEF8E8E", 20.0, 30.0) +
        retune_line(2, "220012015", 1) +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0) +
        watch_line(3, "220012015", "1111111111111111", "2222222222222222", 1) +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0) +
        incomplete_watch +
        query_line("220012015", "0xEBEF8E8E", 19.0, 30.0));

    CandidateReplayInputs inputs{log, pack, {"music", "replay-fixture-rev"}};
    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    expect(errors.empty(), "retune replay has no setup errors");
    const std::vector<const CandidateSample*> hits = cue_hit_samples(result);
    expect(hits.size() == 4, "all valid-time samples still resolve the current cue");
    if (hits.size() != 4) {
        return;
    }
    expect(hits[0]->candidate_visible, "complete on-watch candidate starts visible");
    expect(!hits[1]->candidate_visible && hits[1]->power == CandidatePower::unknown,
           "retuning clears old candidate scope");
    expect(hits[2]->candidate_visible, "a fresh complete on-watch restores candidate scope");
    expect(!hits[3]->candidate_visible && hits[3]->power == CandidatePower::unknown,
           "a power watch missing arg1 clears old candidate scope");
}

void test_explicit_radio_pack_and_identity_checks() {
    const std::filesystem::path scene = reset_scene("radio");
    const std::filesystem::path pack = create_pack(
        scene, "radio", "radio", "radio-replay-rev",
        "ebef8e8e", 10.0, 20.0, "radio_ebef8e8e_c0001");
    const std::filesystem::path log = write_log(
        scene, "radio.log",
        ready_line() +
        watch_line(1, "220012015", "1111111111111111", "2222222222222222", 1) +
        query_line("220012015", "0xEBEF8E8E", 20.0, 30.0));

    CandidateReplayInputs correct{log, pack, {"radio", "radio-replay-rev"}};
    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(correct, errors);
    expect(errors.empty(), "explicit radio pack replay opens");
    expect(result.summary.cue_hits == 1 && cue_hit_samples(result).size() == 1 &&
               cue_hit_samples(result)[0]->resource_id == "radio" &&
               cue_hit_samples(result)[0]->cue_id == "radio_ebef8e8e_c0001",
           "explicit radio classification queries the radio pack");

    CandidateReplayInputs wrong_revision{log, pack, {"radio", "not-the-revision"}};
    errors.clear();
    const CandidateReplayResult rejected = replay_candidate_log(wrong_revision, errors);
    expect(!errors.empty() && rejected.samples.empty(),
           "expected audio_revision is checked by SubtitlePack rather than read as self-proof");

    CandidateReplayInputs wrong_resource{log, pack, {"music", "radio-replay-rev"}};
    errors.clear();
    const CandidateReplayResult resource_rejected = replay_candidate_log(wrong_resource, errors);
    expect(!errors.empty() && resource_rejected.samples.empty(),
           "resource_id classification is explicit and checked by SubtitlePack");
}

}  // namespace

int main() {
    test_music_boundary_at_ten_eleven_and_twenty();
    test_power_scope_extra_object_and_track_identity();
    test_exact_event_source_and_duplicate_fields();
    test_invalid_time_status_and_fields_never_query_cues();
    test_retune_and_incomplete_watch_clear_candidate_scope();
    test_explicit_radio_pack_and_identity_checks();
    if (failures != 0) {
        std::cerr << failures << " assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "radio candidate replay tests passed\n";
    return EXIT_SUCCESS;
}
