#include "leonidaradio/resources/radio_candidate_replay.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace leonidaradio::resources {

namespace {

struct ParsedLine {
    std::unordered_map<std::string, std::string> fields;
    std::vector<std::string> duplicates;
};

ParsedLine parse_line(std::string_view line) {
    ParsedLine parsed;
    std::size_t cursor = 0;
    if (!line.empty() && line.front() == '[') {
        const std::size_t closing = line.find(']');
        if (closing != std::string_view::npos) {
            cursor = closing + 1;
        }
    }

    while (cursor < line.size()) {
        while (cursor < line.size() &&
               std::isspace(static_cast<unsigned char>(line[cursor])) != 0) {
            ++cursor;
        }
        if (cursor >= line.size()) {
            break;
        }
        const std::size_t key_start = cursor;
        while (cursor < line.size() &&
               std::isspace(static_cast<unsigned char>(line[cursor])) == 0 &&
               line[cursor] != '=') {
            ++cursor;
        }
        if (cursor >= line.size() || line[cursor] != '=') {
            while (cursor < line.size() &&
                   std::isspace(static_cast<unsigned char>(line[cursor])) == 0) {
                ++cursor;
            }
            continue;
        }
        const std::string_view key = line.substr(key_start, cursor - key_start);
        ++cursor;
        const std::size_t value_start = cursor;
        while (cursor < line.size() &&
               std::isspace(static_cast<unsigned char>(line[cursor])) == 0) {
            ++cursor;
        }
        const std::string_view value = line.substr(value_start, cursor - value_start);
        if (key.empty()) {
            continue;
        }
        const std::string key_text(key);
        const auto existing = parsed.fields.find(key_text);
        if (existing != parsed.fields.end()) {
            if (std::find(parsed.duplicates.begin(), parsed.duplicates.end(), key_text) ==
                parsed.duplicates.end()) {
                parsed.duplicates.push_back(key_text);
            }
        } else {
            parsed.fields.emplace(key_text, std::string(value));
        }
    }
    return parsed;
}

bool has_field(const ParsedLine& parsed, std::string_view key) {
    return parsed.fields.find(std::string(key)) != parsed.fields.end();
}

std::string field(const ParsedLine& parsed, std::string_view key) {
    const auto found = parsed.fields.find(std::string(key));
    return found == parsed.fields.end() ? std::string{} : found->second;
}

bool parse_uint64(std::string_view text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return false;
    }
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), value, base);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_double(std::string_view text, double& value) {
    if (text.empty() || text == "unavailable" || text == "invalid") {
        return false;
    }
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() &&
           std::isfinite(value);
}

std::string fixed_double(double value) {
    std::ostringstream stream;
    stream.setf(std::ios::fixed);
    stream.precision(6);
    stream << value;
    return stream.str();
}

std::string lowercase_hex(std::uint32_t value) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text = "00000000";
    for (int index = 7; index >= 0; --index) {
        text[static_cast<std::size_t>(index)] = kDigits[value & 0xF];
        value >>= 4;
    }
    return text;
}

struct ReplayState {
    std::optional<SubtitlePack> pack;
    CandidatePower power = CandidatePower::unknown;
    bool scope_valid = false;
    bool scope_ambiguous = false;
    std::string station;
    std::string entity_key;
    std::set<std::string> hit_track_ids;
    std::set<std::string> no_cue_track_ids;
};

void clear_candidate_scope(ReplayState& state) {
    state.power = CandidatePower::unknown;
    state.scope_valid = false;
    state.scope_ambiguous = false;
    state.station.clear();
    state.entity_key.clear();
}

void reset_session(ReplayState& state) {
    clear_candidate_scope(state);
}

CandidateSample base_sample(const ParsedLine& parsed, const ReplayState& state) {
    CandidateSample sample;
    sample.line_time = field(parsed, "host_monotonic_ms");
    sample.source = field(parsed, "source");
    sample.station = field(parsed, "station");
    sample.entity_key = state.entity_key;
    sample.track_hash = field(parsed, "track_hash");
    sample.play_time = field(parsed, "play_time");
    sample.duration = field(parsed, "duration");
    sample.query_status = field(parsed, "query_status");
    sample.power = state.power;
    sample.trusted_playback_identity = false;
    return sample;
}

void append_reason(CandidateSample& sample, std::string_view suffix) {
    if (!sample.reason.empty()) {
        sample.reason += ';';
    }
    sample.reason += suffix;
}

void process_duplicate_event(
    const std::string& event,
    const ParsedLine& parsed,
    ReplayState& state,
    CandidateReplayResult& result) {
    ++result.summary.invalid_events;
    if (event == "radio_auto_probe_ready") {
        reset_session(state);
    } else if (event == "radio_auto_probe_watch") {
        clear_candidate_scope(state);
    } else if (event == "radio_auto_probe_active_query") {
        ++result.summary.active_queries;
    }

    CandidateSample sample;
    if (event == "radio_auto_probe_active_query") {
        sample = base_sample(parsed, state);
    } else {
        sample.line_time = field(parsed, "host_monotonic_ms");
        sample.station = field(parsed, "station");
        sample.power = state.power;
    }
    sample.status = CandidateStatus::invalid_event;
    sample.reason = "duplicate_field=" + parsed.duplicates.front();
    sample.trusted_playback_identity = false;
    result.samples.push_back(std::move(sample));
}

void process_ready(
    const ParsedLine& parsed,
    ReplayState& state,
    CandidateReplayResult& result) {
    reset_session(state);
    ++result.summary.sessions;
    CandidateSample sample;
    sample.line_time = field(parsed, "host_monotonic_ms");
    sample.status = CandidateStatus::session_ready;
    sample.power = CandidatePower::unknown;
    sample.reason = "session_reset";
    result.samples.push_back(std::move(sample));
}

bool valid_watch_identity(const ParsedLine& parsed) {
    return has_field(parsed, "seq") && !has_field(parsed, "index");
}

void process_power_watch(
    const ParsedLine& parsed,
    ReplayState& state,
    CandidateReplayResult& result) {
    const std::string station = field(parsed, "station");
    const std::string arg0 = field(parsed, "arg0");
    const std::string arg1 = field(parsed, "arg1");
    std::uint64_t return_value = 0;
    const bool return_parsed = parse_uint64(field(parsed, "ret"), return_value);
    const bool return_known = return_parsed && (return_value == 0 || return_value == 1);
    const bool complete =
        field(parsed, "argc") == "3" &&
        field(parsed, "arg2") == "0" &&
        field(parsed, "retc") == "1" &&
        !arg0.empty() && !arg1.empty() &&
        !station.empty() && station != "0" &&
        return_known;

    if (!complete) {
        clear_candidate_scope(state);
    } else {
        const std::string next_entity_key = arg0 + ":" + arg1;
        if (return_value == 0) {
            ++result.summary.power_off_watches;
        }
        if (state.scope_ambiguous) {
            state.power = CandidatePower::unknown;
        } else if (!state.scope_valid) {
            state.scope_valid = true;
            state.station = station;
            state.entity_key = next_entity_key;
            state.power = return_value == 1 ? CandidatePower::on : CandidatePower::off;
        } else if (state.entity_key != next_entity_key) {
            state.scope_ambiguous = true;
            state.scope_valid = false;
            state.power = CandidatePower::unknown;
            state.station.clear();
            state.entity_key.clear();
        } else {
            state.station = station;
            state.power = return_value == 1 ? CandidatePower::on : CandidatePower::off;
        }
    }

    CandidateSample sample;
    sample.line_time = field(parsed, "host_monotonic_ms");
    sample.station = station;
    sample.entity_key =
        !arg0.empty() && !arg1.empty() ? arg0 + ":" + arg1 : std::string{};
    sample.status = CandidateStatus::raw_watch;
    sample.power = state.power;
    sample.reason = complete ? "candidate_watch_observed" : "incomplete_power_watch";
    result.samples.push_back(std::move(sample));
}

void process_retune_watch(
    const ParsedLine& parsed,
    ReplayState& state,
    CandidateReplayResult& result) {
    std::uint64_t return_value = 0;
    const bool parsed_ret = parse_uint64(field(parsed, "ret"), return_value);
    const bool valid_shape =
        field(parsed, "argc") == "0" && field(parsed, "retc") == "1" && parsed_ret;
    std::string reason = "retuning_observed";
    if (!valid_shape || return_value != 0) {
        clear_candidate_scope(state);
        reason = valid_shape && return_value == 1
            ? "retune_cleared_scope"
            : "invalid_retune_cleared_scope";
    }

    CandidateSample sample;
    sample.line_time = field(parsed, "host_monotonic_ms");
    sample.station = field(parsed, "station");
    sample.status = CandidateStatus::raw_watch;
    sample.power = state.power;
    sample.reason = reason;
    result.samples.push_back(std::move(sample));
}

void process_watch(
    const ParsedLine& parsed,
    ReplayState& state,
    CandidateReplayResult& result) {
    if (!valid_watch_identity(parsed)) {
        return;
    }
    const std::string name = field(parsed, "name");
    if (name == "VI_IS_ENTITY_RADIO_ON") {
        process_power_watch(parsed, state, result);
    } else if (name == "IS_RADIO_RETUNING") {
        process_retune_watch(parsed, state, result);
    } else {
        CandidateSample sample;
        sample.line_time = field(parsed, "host_monotonic_ms");
        sample.station = field(parsed, "station");
        sample.status = CandidateStatus::raw_watch;
        sample.power = state.power;
        sample.reason = "raw_watch_only";
        result.samples.push_back(std::move(sample));
    }
}

void process_active_query(
    const ParsedLine& parsed,
    ReplayState& state,
    const CandidateReplayInputs& inputs,
    CandidateReplayResult& result,
    std::vector<std::string>& errors) {
    ++result.summary.active_queries;
    CandidateSample sample = base_sample(parsed, state);
    sample.resource_id = inputs.expected.resource_id;

    const auto source = parsed.fields.find("source");
    if (source == parsed.fields.end() || source->second != "active_fiber_query") {
        sample.status = CandidateStatus::suppressed;
        sample.reason = "unexpected_query_source";
        ++result.summary.suppressed;
        result.samples.push_back(std::move(sample));
        return;
    }

    if (sample.query_status != "ok") {
        sample.status = CandidateStatus::query_blocked;
        sample.reason = "query_status=" + sample.query_status;
        ++result.summary.query_blocked;
        result.samples.push_back(std::move(sample));
        return;
    }

    std::uint64_t track_bits = 0;
    double play_time = 0.0;
    double duration = 0.0;
    const bool fields_valid =
        field(parsed, "candidate_only") == "yes" &&
        field(parsed, "trusted_playback_identity") == "no" &&
        field(parsed, "avail") == "1,1,1" &&
        parse_uint64(sample.track_hash, track_bits) &&
        parse_double(sample.play_time, play_time) &&
        parse_double(sample.duration, duration);
    if (!fields_valid) {
        sample.status = CandidateStatus::missing_fields;
        sample.reason = "missing_or_invalid_candidate_fields";
        ++result.summary.missing_fields;
        result.samples.push_back(std::move(sample));
        return;
    }
    sample.has_required_fields = true;

    const double elapsed = duration - play_time;
    if (play_time < 0.0 || duration < 0.0 || elapsed < 0.0 || elapsed > duration) {
        sample.status = CandidateStatus::invalid_candidate;
        sample.elapsed_candidate = "invalid";
        sample.reason = "invalid_countdown_or_duration";
        ++result.summary.invalid_time;
        result.samples.push_back(std::move(sample));
        return;
    }
    sample.elapsed_candidate = fixed_double(elapsed);
    sample.audio_id = lowercase_hex(static_cast<std::uint32_t>(track_bits));
    sample.raw_match = true;
    ++result.summary.raw_matches;

    if (!state.pack.has_value()) {
        sample.status = CandidateStatus::invalid_candidate;
        sample.reason = "missing_open_pack";
        errors.push_back(sample.reason);
        result.samples.push_back(std::move(sample));
        return;
    }

    QueryResult query;
    const ResourceError query_error =
        state.pack->query_at_time(sample.audio_id, elapsed, query);
    if (query_error != ResourceError::none) {
        sample.status = CandidateStatus::invalid_candidate;
        sample.reason = "query_error=" + std::to_string(static_cast<int>(query_error));
        errors.push_back(sample.reason);
        result.samples.push_back(std::move(sample));
        return;
    }
    sample.query_ok = true;
    if (query.ok()) {
        sample.status = CandidateStatus::cue_hit;
        sample.cue_id = query.cue->cue_id;
        sample.cue_start_seconds = query.cue->start_seconds;
        sample.cue_end_seconds = query.cue->end_seconds;
        sample.reason = "candidate_cue_hit";
        ++result.summary.cue_hits;
        if (state.hit_track_ids.insert(sample.audio_id).second) {
            ++result.summary.hit_tracks;
        }
    } else {
        sample.status = CandidateStatus::no_cue;
        sample.reason = "no_cue_at_candidate_elapsed";
        ++result.summary.no_cue;
        if (state.no_cue_track_ids.insert(sample.audio_id).second) {
            ++result.summary.no_cue_tracks;
        }
    }

    const bool scope_matches =
        state.scope_valid && !state.scope_ambiguous &&
        !sample.station.empty() && sample.station == state.station;
    sample.watch_scope_candidate = scope_matches;
    sample.power = state.power;
    if (!scope_matches) {
        ++result.summary.suppressed;
        ++result.summary.entity_scope_mismatches;
        append_reason(sample, "candidate_scope_mismatch");
    } else if (state.power != CandidatePower::on) {
        ++result.summary.suppressed;
        append_reason(sample, state.power == CandidatePower::off
            ? "candidate_power_off"
            : "candidate_power_unknown");
    } else if (query.ok()) {
        sample.candidate_visible = true;
    }
    result.samples.push_back(std::move(sample));
}

}  // namespace

std::string_view candidate_status_name(CandidateStatus status) {
    switch (status) {
        case CandidateStatus::ignored_event: return "ignored_event";
        case CandidateStatus::session_ready: return "session_ready";
        case CandidateStatus::active_query: return "active_query";
        case CandidateStatus::raw_watch: return "raw_watch";
        case CandidateStatus::suppressed: return "suppressed";
        case CandidateStatus::query_blocked: return "query_blocked";
        case CandidateStatus::missing_fields: return "missing_fields";
        case CandidateStatus::invalid_candidate: return "invalid_candidate";
        case CandidateStatus::invalid_event: return "invalid_event";
        case CandidateStatus::no_cue: return "no_cue";
        case CandidateStatus::cue_hit: return "cue_hit";
    }
    return "unknown";
}

std::string_view candidate_power_name(CandidatePower power) {
    switch (power) {
        case CandidatePower::unknown: return "unknown";
        case CandidatePower::on: return "on";
        case CandidatePower::off: return "off";
    }
    return "unknown";
}

CandidateReplayResult replay_candidate_log(
    const CandidateReplayInputs& inputs,
    std::vector<std::string>& errors) {
    CandidateReplayResult result;
    ReplayState state;

    if (inputs.expected.resource_id != "music" &&
        inputs.expected.resource_id != "radio") {
        errors.push_back("unsupported_resource_id");
        return result;
    }
    if (inputs.log_path.empty() || inputs.pack_path.empty() ||
        inputs.expected.audio_revision.empty()) {
        errors.push_back("missing_log_pack_or_expected_identity");
        return result;
    }

    const ResourceError open_error =
        SubtitlePack::open(inputs.pack_path, inputs.expected, state.pack);
    if (open_error != ResourceError::none || !state.pack.has_value()) {
        errors.push_back("pack_open_error=" + std::to_string(static_cast<int>(open_error)));
        return result;
    }

    std::ifstream stream(inputs.log_path, std::ios::binary);
    if (!stream) {
        errors.push_back("log_open_failed");
        return result;
    }

    std::string line;
    while (std::getline(stream, line)) {
        const ParsedLine parsed = parse_line(line);
        const auto event_field = parsed.fields.find("event");
        if (event_field == parsed.fields.end() ||
            std::find(parsed.duplicates.begin(), parsed.duplicates.end(), "event") !=
                parsed.duplicates.end()) {
            continue;
        }
        const std::string& event = event_field->second;
        if (event != "radio_auto_probe_ready" &&
            event != "radio_auto_probe_watch" &&
            event != "radio_auto_probe_active_query") {
            continue;
        }
        if (!parsed.duplicates.empty()) {
            process_duplicate_event(event, parsed, state, result);
            continue;
        }
        if (event == "radio_auto_probe_ready") {
            process_ready(parsed, state, result);
        } else if (event == "radio_auto_probe_watch") {
            process_watch(parsed, state, result);
        } else {
            process_active_query(parsed, state, inputs, result, errors);
        }
    }
    return result;
}

}  // namespace leonidaradio::resources
