#include "leonidaradio/resources/radio_candidate_replay.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using leonidaradio::resources::CandidateReplayInputs;
using leonidaradio::resources::CandidateReplayResult;
using leonidaradio::resources::CandidateStatus;
using leonidaradio::resources::candidate_power_name;
using leonidaradio::resources::candidate_status_name;
using leonidaradio::resources::replay_candidate_log;

void print_help() {
    std::cout
        << "usage: radio_candidate_replay_cli --log PATH --pack PATH "
           "--resource music|radio --audio-revision EXPECTED\n"
        << "\n"
        << "Offline candidate replay of one AutoProbe log against one local "
           "subtitle pack. Results go to stdout; nothing is written.\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
#ifndef LEONIDARADIO_RADIO_CANDIDATE_REPLAY_OPT_IN
    std::cerr << "radio candidate replay CLI is opt-in OFF\n";
    return EXIT_FAILURE;
#endif

    CandidateReplayInputs inputs;
    std::string resource;
    std::string audio_revision;
    bool has_log = false;
    bool has_pack = false;
    bool has_resource = false;
    bool has_revision = false;

    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument == L"--help" || argument == L"-h") {
            print_help();
            return EXIT_SUCCESS;
        }
        auto next_value = [&](std::wstring& value) {
            if (index + 1 >= argc) {
                std::wcerr << L"missing value for " << argument << L'\n';
                return false;
            }
            value = argv[++index];
            return true;
        };
        if (argument == L"--log") {
            std::wstring value;
            if (!next_value(value)) {
                return EXIT_FAILURE;
            }
            inputs.log_path = value;
            has_log = true;
        } else if (argument == L"--pack") {
            std::wstring value;
            if (!next_value(value)) {
                return EXIT_FAILURE;
            }
            inputs.pack_path = value;
            has_pack = true;
        } else if (argument == L"--resource") {
            std::wstring value;
            if (!next_value(value)) {
                return EXIT_FAILURE;
            }
            resource.assign(value.begin(), value.end());
            has_resource = true;
        } else if (argument == L"--audio-revision") {
            std::wstring value;
            if (!next_value(value)) {
                return EXIT_FAILURE;
            }
            audio_revision.assign(value.begin(), value.end());
            has_revision = true;
        } else {
            std::wcerr << L"unknown option: " << argument << L'\n';
            return EXIT_FAILURE;
        }
    }

    if (argc == 1) {
        print_help();
        return EXIT_FAILURE;
    }
    if (!has_log || !has_pack || !has_resource || !has_revision) {
        std::cerr << "all of --log, --pack, --resource and --audio-revision are required\n";
        return EXIT_FAILURE;
    }
    if (resource != "music" && resource != "radio") {
        std::cerr << "--resource must be music or radio\n";
        return EXIT_FAILURE;
    }
    if (audio_revision.empty()) {
        std::cerr << "--audio-revision must not be empty\n";
        return EXIT_FAILURE;
    }
    inputs.expected = {resource, audio_revision};

    std::vector<std::string> errors;
    const CandidateReplayResult result = replay_candidate_log(inputs, errors);
    std::ostream& out = std::cout;
    if (!errors.empty()) {
        for (const std::string& error : errors) {
            out << "error=" << error << '\n';
        }
        std::cerr << "replay failed with " << errors.size() << " error(s)\n";
        return EXIT_FAILURE;
    }

    out << "candidate_only=yes trusted_playback_identity=no audibility=unverified\n";
    out << "log=" << inputs.log_path.string() << '\n';
    out << "pack=" << inputs.pack_path.string() << '\n';
    out << "expected=" << resource << ':' << audio_revision << '\n';
    out << "sessions=" << result.summary.sessions
        << " active_queries=" << result.summary.active_queries
        << " raw_matches=" << result.summary.raw_matches
        << " cue_hits=" << result.summary.cue_hits
        << " no_cue=" << result.summary.no_cue
        << " suppressed=" << result.summary.suppressed
        << " query_blocked=" << result.summary.query_blocked
        << " missing_fields=" << result.summary.missing_fields
        << " invalid_time=" << result.summary.invalid_time
        << " invalid_events=" << result.summary.invalid_events
        << " power_off_watches=" << result.summary.power_off_watches
        << " scope_mismatches=" << result.summary.entity_scope_mismatches
        << " hit_tracks=" << result.summary.hit_tracks
        << " no_cue_tracks=" << result.summary.no_cue_tracks << '\n';
    for (const auto& sample : result.samples) {
        if (sample.status == CandidateStatus::session_ready) {
            continue;
        }
        out << "sample elapsed=" << sample.elapsed_candidate
            << " cue_id=" << (sample.cue_id.empty() ? "none" : sample.cue_id)
            << " a=" << (sample.cue_id.empty() ? "-" : std::to_string(sample.cue_start_seconds))
            << " b=" << (sample.cue_id.empty() ? "-" : std::to_string(sample.cue_end_seconds))
            << " status=" << candidate_status_name(sample.status)
            << " power=" << candidate_power_name(sample.power)
            << " visible=" << (sample.candidate_visible ? "yes" : "no")
            << " raw_match=" << (sample.raw_match ? "yes" : "no")
            << " scope=" << (sample.watch_scope_candidate ? "yes" : "no")
            << " candidate_only=yes trusted_playback_identity=no"
            << " reason=" << sample.reason << '\n';
    }
    std::cout << "replay_ok sessions=" << result.summary.sessions
              << " active_queries=" << result.summary.active_queries
              << " cue_hits=" << result.summary.cue_hits
              << " no_cue=" << result.summary.no_cue
              << " suppressed=" << result.summary.suppressed << '\n';
    return EXIT_SUCCESS;
}
