#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "leonidaradio/resources/subtitle_pack.hpp"

namespace leonidaradio::resources {

enum class CandidatePower {
    unknown,
    on,
    off
};

enum class CandidateStatus {
    ignored_event,
    session_ready,
    active_query,
    raw_watch,
    suppressed,
    query_blocked,
    missing_fields,
    invalid_candidate,
    invalid_event,
    no_cue,
    cue_hit
};

struct CandidateSample {
    std::string line_time;
    std::string source;
    std::string resource_id;
    std::string station;
    std::string entity_key;
    std::string track_hash;
    std::string play_time;
    std::string duration;
    std::string query_status;
    std::string elapsed_candidate;
    std::string audio_id;
    std::string cue_id;
    double cue_start_seconds = 0.0;
    double cue_end_seconds = 0.0;
    CandidateStatus status = CandidateStatus::ignored_event;
    CandidatePower power = CandidatePower::unknown;
    bool candidate_visible = false;
    bool trusted_playback_identity = false;
    bool raw_match = false;
    bool query_ok = false;
    bool has_required_fields = false;
    bool watch_scope_candidate = false;
    std::string reason;
};

struct CandidateReplaySummary {
    int active_queries = 0;
    int raw_matches = 0;
    int cue_hits = 0;
    int no_cue = 0;
    int suppressed = 0;
    int query_blocked = 0;
    int missing_fields = 0;
    int invalid_time = 0;
    int invalid_events = 0;
    int sessions = 0;
    int power_off_watches = 0;
    int entity_scope_mismatches = 0;
    int no_cue_tracks = 0;
    int hit_tracks = 0;
};

struct CandidateReplayResult {
    CandidateReplaySummary summary;
    std::vector<CandidateSample> samples;
};

struct CandidateReplayInputs {
    std::filesystem::path log_path;
    std::filesystem::path pack_path;
    ExpectedIdentity expected;
};

CandidateReplayResult replay_candidate_log(
    const CandidateReplayInputs& inputs,
    std::vector<std::string>& errors);

std::string_view candidate_status_name(CandidateStatus status);
std::string_view candidate_power_name(CandidatePower power);

}  // namespace leonidaradio::resources
