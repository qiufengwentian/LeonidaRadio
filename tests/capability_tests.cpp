#include "fake_capability_host_api.h"
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;

class TestFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::ostringstream message; \
            message << __FILE__ << ":" << __LINE__ << ": check failed: " #condition; \
            throw TestFailure(message.str()); \
        } \
    } while (false)

fs::path executable_dir() {
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    CHECK(length > 0 && length < std::size(buffer));
    return fs::path(std::wstring(buffer, length)).parent_path();
}

struct InstallPaths {
    fs::path root;
    fs::path plugin;
    fs::path log_file;
};

InstallPaths prepare_install(const std::wstring& scenario, const fs::path& source_plugin) {
    InstallPaths paths;
    paths.root = executable_dir() / L"capability-artifacts" / scenario;
    std::error_code error;
    fs::remove_all(paths.root, error);
    CHECK(!error);
    const fs::path install_dir = paths.root / L"install";
    fs::create_directories(install_dir, error);
    CHECK(!error);
    paths.plugin = install_dir / L"LeonidaRadio.asi";
    fs::copy_file(source_plugin, paths.plugin, fs::copy_options::overwrite_existing, error);
    CHECK(!error);
    paths.log_file = install_dir / L"LeonidaRadio" / L"logs" / L"leonidaradio.log";
    return paths;
}

std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.is_open());
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

size_t occurrences(const std::string& text, const std::string& needle) {
    size_t count = 0;
    size_t offset = 0;
    while ((offset = text.find(needle, offset)) != std::string::npos) {
        ++count;
        offset += needle.size();
    }
    return count;
}

std::string host_logs() {
    std::string all;
    for (uint32_t index = 0; index < cap_fake_host_log_count(); ++index) {
        const char* line = cap_fake_host_log_at(index);
        CHECK(line != nullptr);
        all += line;
        all += "\n";
    }
    return all;
}

void load_and_start(const fs::path& plugin, unsigned int ticks = 2) {
    CHECK(cap_fake_load_plugin(plugin.c_str()) == 1);
    cap_fake_run_ticks(ticks);
}

void require_reload_unloaded(const char* phase) {
    if (cap_fake_reload() != 1) {
        throw TestFailure(std::string(phase) +
            ": timed out waiting for the capability host to unload the previous plugin instance");
    }
}

constexpr uint32_t kRefreshDelayMs = 300;
constexpr unsigned int kRapidTicks = 100;

void require_in_both_logs(const InstallPaths& paths, const std::string& fragment) {
    CHECK(contains(host_logs(), fragment));
    CHECK(contains(read_text(paths.log_file), fragment));
}

void scenario_modern_known(const fs::path& source_plugin) {
    cap_fake_reset();
    const InstallPaths paths = prepare_install(L"modern-known", source_plugin);
    CHECK(cap_fake_load_plugin(paths.plugin.c_str()) == 1);
    cap_fake_run_ticks(1);
    CHECK(contains(host_logs(), "event=init result=ok"));
    CHECK(!contains(host_logs(), "event=capability"));
    CHECK(!contains(read_text(paths.log_file), "event=capability"));

    // The first capability observation happens after the first scriptWait
    // returns, when ViceHook has entered a game script tick.
    cap_fake_run_ticks(1);

    require_in_both_logs(
        paths,
        "event=capability kind=environment hook=0.32.0 hook_build=\"0.32.0 release test\" "
        "hook_supported=yes game_stamp=1794606036 game_build=\"Xbox Series 1.0.2.1\" "
        "game_build_status=supported layer=\"larp (larp.exe; game image larp-image-test.dll)\" "
        "layer_status=larp plugin=\"0.1.0\"");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=gameState status=available reason=available "
        "scope=state_gate_candidate_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=phoneCall status=available reason=available "
        "scope=phone_call_only_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=screen_projection,occlusion_query,nearby_entities "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");

    cap_fake_run_ticks(3);
    CHECK(occurrences(host_logs(), "event=capability kind=environment") == 1);
    CHECK(occurrences(read_text(paths.log_file), "event=capability kind=environment") == 1);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    for (const char* feature : {"radioStationNow", "gameState", "worldToScreen", "raycast", "worldGetNear", "phoneCall"}) {
        const std::string needle = std::string("event=capability kind=host feature=") + feature + " status=available";
        CHECK(occurrences(host_logs(), needle) == 1);
        CHECK(occurrences(read_text(paths.log_file), needle) == 1);
    }
    CHECK(occurrences(host_logs(), "event=capability kind=channel") == 4);
    CHECK(cap_fake_feature_query_count() == 12);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_legacy_031(const fs::path& source_plugin) {
    cap_fake_reset();
    CHECK(cap_fake_get_hook_feature_exported());
    for (const char* feature : {"gameState", "phoneCall", "worldToScreen", "raycast", "worldGetNear"}) {
        CHECK(!cap_fake_is_exported(feature));
    }
    const InstallPaths paths = prepare_install(L"legacy-031", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=environment hook=0.31.0 hook_build=\"0.31.0 release test\" "
        "hook_supported=yes game_stamp=1794606036 game_build=\"Xbox Series 1.0.2.1\" "
        "game_build_status=supported layer=\"larp (larp.exe; game image larp-image-test.dll)\" "
        "layer_status=larp plugin=\"0.1.0\"");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=gameState status=unavailable reason=export_missing "
        "scope=state_gate_candidate_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=phoneCall status=unavailable reason=export_missing "
        "scope=phone_call_only_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    CHECK(cap_fake_feature_query_count() == 1);
    cap_fake_run_ticks(kRapidTicks);
    CHECK(cap_fake_feature_query_count() == 1);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(cap_fake_feature_query_count() == 2);
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=available") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 1);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_missing_feature(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 0);
    cap_fake_set_feature("phoneCall", 0);
    const InstallPaths paths = prepare_install(L"missing-feature", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=phoneCall status=unknown "
        "reason=host_search_pending scope=phone_call_only_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=gameState status=available reason=available "
        "scope=state_gate_candidate_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");
}

void scenario_pedestrian_geometry_missing(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("worldToScreen", 0);
    cap_fake_set_feature("raycast", 0);
    cap_fake_set_feature("worldGetNear", 0);
    const InstallPaths paths = prepare_install(L"pedestrian-geometry-missing", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");
}

void scenario_partial_pedestrian_geometry(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("worldToScreen", 1);
    cap_fake_set_feature("raycast", 0);
    cap_fake_set_feature("worldGetNear", 0);
    const InstallPaths paths = prepare_install(L"partial-pedestrian-geometry", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=screen_projection "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
}

void scenario_host_text_truncation(const fs::path& source_plugin) {
    cap_fake_reset();
    std::string long_layer = "larp (";
    long_layer.append(400, 'a');
    long_layer += "; game image larp-image-long.dll)";
    cap_fake_set_layer_name(long_layer.c_str());
    const InstallPaths paths = prepare_install(L"host-text-truncation", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(paths, long_layer);
    require_in_both_logs(paths, "layer_status=larp");
}

void scenario_unknown_build(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_game_version(0xDEADBEEFu);
    cap_fake_set_game_build_name("");
    const InstallPaths paths = prepare_install(L"unknown-build", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "game_stamp=3735928559 game_build=\"\" game_build_status=unknown");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=unknown_build present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=unknown_build present=screen_projection,occlusion_query,nearby_entities "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
}

void scenario_unverified_build(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_game_version(0x12345678u);
    cap_fake_set_game_build_name("Xbox Series 1.0.2.9");
    const InstallPaths paths = prepare_install(L"unverified-build", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "game_stamp=305419896 game_build=\"Xbox Series 1.0.2.9\" game_build_status=unverified");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=unverified_build present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");
}

void scenario_future_compatible(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_hook_version(0x010203u);
    cap_fake_set_hook_build("1.2.3 release future");
    const InstallPaths paths = prepare_install(L"future-compatible", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "hook=1.2.3 hook_build=\"1.2.3 release future\" hook_supported=yes");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
}

void scenario_feature_query_unknown(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 7);
    cap_fake_set_feature("gameState", 0);
    const InstallPaths paths = prepare_install(L"feature-query-unknown", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=unexpected_feature_result value=7 scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=gameState status=unknown "
        "reason=host_search_pending scope=state_gate_candidate_pending_validation");
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=worldToScreen status=available reason=available "
        "scope=screen_projection_candidate_width_candidates");
}

void scenario_delayed_feature_appears(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature_ready(false);
    const InstallPaths paths = prepare_install(L"delayed-feature-appears", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    CHECK(!contains(host_logs(), "feature=radioStationNow status=unavailable"));
    for (const char* feature : {"gameState", "phoneCall", "worldToScreen", "raycast", "worldGetNear"}) {
        CHECK(contains(host_logs(), std::string("feature=") + feature + " status=unknown reason=host_search_pending"));
    }
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");

    cap_fake_set_feature_ready(true);
    cap_fake_run_ticks(kRapidTicks);
    CHECK(cap_fake_feature_query_count() == 6);
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 1);
    CHECK(!contains(host_logs(), "feature=radioStationNow status=available"));

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 2);
    CHECK(occurrences(read_text(paths.log_file), "feature=radioStationNow") == 2);
    CHECK(cap_fake_feature_query_count() == 12);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 2);
    CHECK(occurrences(read_text(paths.log_file), "feature=radioStationNow") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=songs") == 1);
    CHECK(occurrences(host_logs(), "kind=environment") == 1);
    CHECK(cap_fake_feature_query_count() == 18);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_capability_loss_and_recovery(const fs::path& source_plugin) {
    cap_fake_reset();
    const InstallPaths paths = prepare_install(L"capability-loss-and-recovery", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 1);

    cap_fake_set_feature("radioStationNow", 0);
    cap_fake_run_ticks(kRapidTicks);
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=available") == 1);
    CHECK(!contains(host_logs(), "feature=radioStationNow status=unavailable"));

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unavailable "
        "reason=host_reports_unavailable scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 2);
    CHECK(occurrences(read_text(paths.log_file), "feature=radioStationNow") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 2);
    CHECK(cap_fake_feature_query_count() == 12);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=pedestrians") == 1);
    CHECK(cap_fake_feature_query_count() == 18);

    cap_fake_set_feature("radioStationNow", 1);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=available") == 2);
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 3);
    CHECK(occurrences(host_logs(), "kind=environment") == 1);
    CHECK(cap_fake_feature_query_count() == 24);
    CHECK(occurrences(read_text(paths.log_file), "feature=radioStationNow") == 3);

    // A capability loss must immediately clear the old station report and
    // rotate the provider generation; recovery must publish a fresh report.
    cap_fake_set_feature("radioStationNow", 0);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    require_in_both_logs(paths, "event=radio_provider state=unavailable generation=2 station=0");
    require_in_both_logs(
        paths,
        "station=0 powered=no retuning=no audible=unverified identity=absent position=absent");
    require_in_both_logs(paths, "recording_kind=absent recording_scheme=absent");
    require_in_both_logs(paths, "raw_position=absent raw_unit=absent raw_clock_source=absent");
    require_in_both_logs(paths, "mapping=none");
    CHECK(occurrences(host_logs(), "event=radio_provider ") == 4);
    CHECK(occurrences(read_text(paths.log_file), "event=radio_provider ") == 4);
    CHECK(!contains(host_logs(), "event=radio_provider state=playing"));

    cap_fake_set_feature("radioStationNow", 1);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    require_in_both_logs(paths, "event=radio_provider state=invalid_state generation=2 station=4660");
    require_in_both_logs(
        paths,
        "station=4660 powered=no retuning=no audible=unverified identity=absent position=absent");
    require_in_both_logs(paths, "mapping=unverified missing=verified_audible_evidence");
    CHECK(occurrences(host_logs(), "event=radio_provider ") == 5);
    CHECK(occurrences(read_text(paths.log_file), "event=radio_provider ") == 5);
}

void scenario_pending_to_available(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 0);
    const InstallPaths paths = prepare_install(L"pending-to-available", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=unknown") == 1);
    CHECK(!contains(host_logs(), "feature=radioStationNow status=unavailable"));

    cap_fake_set_feature("radioStationNow", 1);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=unknown") == 1);
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 2);
    CHECK(occurrences(host_logs(), "kind=channel channel=police_radio") == 1);
    CHECK(occurrences(read_text(paths.log_file), "kind=channel channel=car_radio") == 2);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_pending_not_converted_by_other_feature(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 0);
    const InstallPaths paths = prepare_install(L"pending-not-converted-by-other-feature", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=unknown") == 1);
    CHECK(!contains(host_logs(), "feature=radioStationNow status=unavailable"));
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=pedestrians") == 1);
    CHECK(occurrences(host_logs(), "kind=channel") == 4);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_pending_capability_never_appears(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 0);
    const InstallPaths paths = prepare_install(L"pending-capability-never-appears", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    CHECK(cap_fake_feature_query_count() == 6);

    cap_fake_run_ticks(kRapidTicks);
    CHECK(cap_fake_feature_query_count() == 6);

    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);
    CHECK(cap_fake_feature_query_count() == 12);
    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    CHECK(occurrences(host_logs(), "feature=radioStationNow") == 1);
    CHECK(!contains(host_logs(), "feature=radioStationNow status=unavailable"));
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_independent_capability_isolation(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_feature("radioStationNow", 0);
    const InstallPaths paths = prepare_install(L"independent-capability-isolation", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=unknown "
        "reason=host_search_pending scope=station_selection_only");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=screen_projection,occlusion_query,nearby_entities "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=phoneCall status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=worldToScreen status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=raycast status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=worldGetNear status=available") == 1);
    CHECK(!contains(host_logs(), "playback=available"));

    // A single unresolved station-selection capability must not suppress the
    // five independent host capabilities or make any route look playable.
    cap_fake_set_feature("radioStationNow", 1);
    cap_fake_advance_time(kRefreshDelayMs);
    cap_fake_run_ticks(1);

    require_in_both_logs(
        paths,
        "event=capability kind=host feature=radioStationNow status=available reason=available "
        "scope=station_selection_only");
    CHECK(occurrences(host_logs(), "feature=radioStationNow status=unknown") == 1);
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=phoneCall status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=worldToScreen status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=raycast status=available") == 1);
    CHECK(occurrences(host_logs(), "feature=worldGetNear status=available") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=songs") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=pedestrians") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=police_radio") == 1);
    CHECK(occurrences(host_logs(), "kind=channel channel=car_radio") == 2);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_unsupported_layer(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_layer_name("victory (victory.exe; game image gta6-test.dll)");
    const InstallPaths paths = prepare_install(L"unsupported-layer", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(paths, "layer_status=unsupported");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=unsupported_layer present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=out_of_scope");
    require_in_both_logs(
        paths,
        "event=capability kind=environment");
}

void scenario_unknown_layer(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_layer_name("");
    const InstallPaths paths = prepare_install(L"unknown-layer", source_plugin);
    load_and_start(paths.plugin);

    require_in_both_logs(paths, "layer=\"\" layer_status=unknown");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=layer_unknown present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=unknown");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=layer_unknown present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=unknown");
    CHECK(occurrences(host_logs(), "feature=gameState status=available") == 1);
    CHECK(!contains(host_logs(), "playback=available"));
}

void scenario_old_hook(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_hook_version(0x001E00u);
    const InstallPaths paths = prepare_install(L"old-hook", source_plugin);
    load_and_start(paths.plugin);

    CHECK(contains(host_logs(), "event=init result=failed reason=unsupported_vicehook hook=0.30.0"));
    CHECK(!contains(read_text(paths.log_file), "event=capability"));
}

void scenario_reload_diagnostic_once(const fs::path& source_plugin) {
    cap_fake_reset();
    const InstallPaths paths = prepare_install(L"reload-diagnostic-once", source_plugin);
    load_and_start(paths.plugin);
    CHECK(occurrences(host_logs(), "event=capability kind=environment") == 1);

    require_reload_unloaded("reload-diagnostic-once");
    load_and_start(paths.plugin);
    CHECK(occurrences(host_logs(), "event=capability kind=environment") == 2);
    CHECK(occurrences(read_text(paths.log_file), "event=capability kind=environment") == 2);
}

void scenario_reload_wait_reports_timeout(const fs::path& source_plugin) {
    cap_fake_reset();
    const InstallPaths paths = prepare_install(L"reload-wait-reports-timeout", source_plugin);
    load_and_start(paths.plugin);
    CHECK(contains(host_logs(), "event=init result=ok"));

    // Hold one extra loader reference so the retired module stays mapped
    // even after the host and worker release theirs.
    const HMODULE held = LoadLibraryW(paths.plugin.c_str());
    CHECK(held != nullptr);
    bool timed_out = false;
    const ULONGLONG started = GetTickCount64();
    try {
        require_reload_unloaded("reload-wait-reports-timeout");
    } catch (const TestFailure& error) {
        timed_out = contains(error.what(),
            "reload-wait-reports-timeout: timed out waiting for the capability host");
    }
    CHECK(GetTickCount64() - started >= 3000);
    CHECK(timed_out);
    CHECK(GetModuleHandleW(paths.plugin.c_str()) != nullptr);
    CHECK(FreeLibrary(held) != FALSE);
    CHECK(cap_fake_wait_for_unloads(3000) == 1);
}

void scenario_host_io_failure_isolated(const fs::path& source_plugin) {
    cap_fake_reset();
    InstallPaths paths = prepare_install(L"host-io-failure-isolated", source_plugin);

    cap_fake_set_game_build_name(
        "Xbox Series 1.0.2.1\" layer=fake reason=host_reported\n\t\\tail");
    load_and_start(paths.plugin);

    require_in_both_logs(
        paths,
        "game_build=\"Xbox Series 1.0.2.1\\\" layer=fake reason=host_reported\\n\\t\\\\tail\" "
        "game_build_status=unverified");
    CHECK(occurrences(host_logs(), "event=capability kind=environment") == 1);
}

void scenario_stability_isolated(const fs::path& source_plugin) {
    cap_fake_reset();
    const InstallPaths paths = prepare_install(L"stability-isolated", source_plugin);
    load_and_start(paths.plugin, 4);

    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=car_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=station_selection "
        "missing=audible_playback,recording_identity,playback_position validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=songs playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=active_song_source,song_identity,recording_revision,playback_position "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=pedestrians playback=unavailable "
        "reason=complete_playback_signals_missing present=screen_projection,occlusion_query,nearby_entities "
        "missing=audible_speech_instance,recording_identity,playback_position,speaker_binding "
        "validation=pending_in_game");
    require_in_both_logs(
        paths,
        "event=capability kind=channel channel=police_radio playback=unavailable "
        "reason=complete_playback_signals_missing present=none "
        "missing=police_report_interface,audible_playback,recording_identity,playback_position "
        "validation=pending_in_game");
    CHECK(occurrences(host_logs(), "event=init result=ok") == 1);
    CHECK(occurrences(host_logs(), "event=capability kind=channel") == 4);
}

void scenario_radio_provider_selection_and_switch(const fs::path& source_plugin) {
    cap_fake_reset();
    cap_fake_set_radio_station(0x1234u);
    const InstallPaths paths = prepare_install(L"radio-provider-selection-and-switch", source_plugin);
    load_and_start(paths.plugin, 2);

    require_in_both_logs(paths, "event=radio_provider state=invalid_state generation=0 station=4660 powered=no");
    require_in_both_logs(paths, "sample_sequence=1 sample_host_monotonic_ms=");
    require_in_both_logs(paths, "sample_host_time_role=ordering_only recording_kind=absent");
    require_in_both_logs(paths, "recording_kind=absent recording_scheme=absent");
    require_in_both_logs(paths, "raw_unit=absent raw_clock_source=absent");
    require_in_both_logs(paths, "mapping=unverified missing=verified_audible_evidence");
    require_in_both_logs(
        paths,
        "missing=verified_audible_evidence,verified_recording_identity,trusted_progress,"
        "verified_recording_to_audio_id_mapping "
        "reasons=not_audible,invalid_position,invalid_recording");
    CHECK(!contains(host_logs(), "state=playing"));
    CHECK(!contains(host_logs(), "audio_id="));

    cap_fake_set_radio_station(0x5678u);
    cap_fake_run_ticks(1);
    CHECK(!contains(host_logs(), "station=22136"));
    cap_fake_advance_time(300);
    cap_fake_run_ticks(1);
    require_in_both_logs(
        paths,
        "event=radio_provider state=invalid_state generation=0 station=22136 powered=no");
    require_in_both_logs(paths, "sample_sequence=2 sample_host_monotonic_ms=");
    require_in_both_logs(
        paths,
        "mapping=unverified missing=verified_audible_evidence,verified_recording_identity,"
        "trusted_progress,verified_recording_to_audio_id_mapping");
    cap_fake_run_ticks(20);
    CHECK(occurrences(host_logs(), "event=radio_provider ") == 2);
    CHECK(occurrences(read_text(paths.log_file), "event=radio_provider ") == 2);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc < 3) {
        std::cerr << "usage: leonidaradio_capability_tests <scenario> <plugin.asi>\n";
        return 2;
    }
    try {
        const std::wstring scenario = argv[1];
        const fs::path plugin = argv[2];
        if (scenario == L"modern-known") {
            scenario_modern_known(plugin);
        } else if (scenario == L"legacy-031") {
            scenario_legacy_031(plugin);
        } else if (scenario == L"missing-feature") {
            scenario_missing_feature(plugin);
        } else if (scenario == L"pedestrian-geometry-missing") {
            scenario_pedestrian_geometry_missing(plugin);
        } else if (scenario == L"partial-pedestrian-geometry") {
            scenario_partial_pedestrian_geometry(plugin);
        } else if (scenario == L"host-text-truncation") {
            scenario_host_text_truncation(plugin);
        } else if (scenario == L"unknown-build") {
            scenario_unknown_build(plugin);
        } else if (scenario == L"unverified-build") {
            scenario_unverified_build(plugin);
        } else if (scenario == L"future-compatible") {
            scenario_future_compatible(plugin);
        } else if (scenario == L"feature-query-unknown") {
            scenario_feature_query_unknown(plugin);
        } else if (scenario == L"delayed-feature-appears") {
            scenario_delayed_feature_appears(plugin);
        } else if (scenario == L"capability-loss-and-recovery") {
            scenario_capability_loss_and_recovery(plugin);
        } else if (scenario == L"pending-to-available") {
            scenario_pending_to_available(plugin);
        } else if (scenario == L"pending-not-converted-by-other-feature") {
            scenario_pending_not_converted_by_other_feature(plugin);
        } else if (scenario == L"pending-capability-never-appears") {
            scenario_pending_capability_never_appears(plugin);
        } else if (scenario == L"independent-capability-isolation") {
            scenario_independent_capability_isolation(plugin);
        } else if (scenario == L"unsupported-layer") {
            scenario_unsupported_layer(plugin);
        } else if (scenario == L"unknown-layer") {
            scenario_unknown_layer(plugin);
        } else if (scenario == L"old-hook") {
            scenario_old_hook(plugin);
        } else if (scenario == L"reload-diagnostic-once") {
            scenario_reload_diagnostic_once(plugin);
        } else if (scenario == L"reload-wait-reports-timeout") {
            scenario_reload_wait_reports_timeout(plugin);
        } else if (scenario == L"host-io-failure-isolated") {
            scenario_host_io_failure_isolated(plugin);
        } else if (scenario == L"stability-isolated") {
            scenario_stability_isolated(plugin);
        } else if (scenario == L"radio-provider-selection-and-switch") {
            scenario_radio_provider_selection_and_switch(plugin);
        } else {
            std::cerr << "unknown scenario\n";
            return 2;
        }
        require_reload_unloaded("cleanup");
        std::cout << "PASS: scenario\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: scenario: " << error.what() << "\n";
        return 1;
    }
}
