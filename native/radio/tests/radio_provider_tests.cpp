#include "leonidaradio/radio/radio_playback.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace leonidaradio::radio;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

RawPlaybackObservation healthy(std::uint64_t primary, std::uint64_t duration_ms,
                               double position_s = 12.0) {
    RawPlaybackObservation raw;
    raw.sample_sequence = 1;
    raw.host_monotonic_ms = 100;
    raw.selection = RawSelection{0x1234u, true, false};
    raw.audible = AudibleEvidence{true, "unvalidated_test_fixture"};
    raw.recording = RecordingKey{RecordingKind::full_recording, "test", primary, std::nullopt, duration_ms};
    raw.position = RawClock{ClockSource::game_clock_candidate, 1, RawUnit::seconds, position_s, true};
    return raw;
}

void test_default_provider_is_fail_closed() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    const RawPlaybackObservation raw = healthy(100, 180000, 12.0);
    const ProviderReport report = provider.observe(raw);
    expect(report.state != ReportState::playing && !report.subtitle.playing,
           "unmapped provider must not admit audible playback");
    expect(report.mapping_status == MappingStatus::unverified,
           "unmapped provider explains missing verified mapping");
    expect(report.subtitle.audio_id.empty(), "provider must not invent audio_id");
    expect(report.recording.has_value() && report.recording->primary == 100,
           "raw identity remains available as diagnostic candidate");
    expect(provider.diagnostics().find("state=invalid_state") != std::string::npos &&
               provider.diagnostics().find("identity=candidate") != std::string::npos &&
               provider.diagnostics().find("mapping=unverified") != std::string::npos &&
               provider.diagnostics().find("verified_recording_to_audio_id_mapping") !=
                   std::string::npos,
           "diagnostic records candidate availability without claiming playback");
}

void test_station_only_and_unpowered_are_never_audible() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    RawPlaybackObservation raw = healthy(100, 180000);
    raw.sample_sequence = 1;
    raw.host_monotonic_ms = 100;
    raw.audible = {};
    ProviderReport report = provider.observe(raw);
    expect(report.subtitle.playing == false, "station selection alone is not audible");
    expect((report.reasons & reject_bit(RejectReason::not_audible)) != 0,
           "station-only rejection identifies audible gap");
    raw = healthy(100, 180000);
    raw.sample_sequence = 2;
    raw.host_monotonic_ms = 250;
    raw.selection.radio_powered = false;
    report = provider.observe(raw);
    expect(report.subtitle.playing == false, "unpowered radio cannot play");
    raw = healthy(100, 180000);
    raw.sample_sequence = 3;
    raw.host_monotonic_ms = 500;
    raw.selection.retuning = true;
    report = provider.observe(raw);
    expect(report.subtitle.playing == false, "retuning state is transitional and rejected");
}

void test_invalid_position_and_clock_semantics() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    RawPlaybackObservation raw = healthy(100, 180000);
    raw.sample_sequence = 1;
    raw.position->valid = false;
    ProviderReport report = provider.observe(raw);
    expect(report.state != ReportState::playing, "invalid clock flag is rejected");
    expect((report.reasons & reject_bit(RejectReason::invalid_position)) != 0,
           "invalid clock reason is explicit");
    expect(provider.diagnostics().find("trusted_progress") != std::string::npos,
           "a rejected clock is still reported as missing trusted progress");
    raw = healthy(100, 180000);
    raw.sample_sequence = 2;
    raw.host_monotonic_ms = 250;
    raw.position->value = -1.0;
    expect(provider.observe(raw).state != ReportState::playing, "negative candidate position is rejected");
    raw = healthy(100, 180000);
    raw.sample_sequence = 3;
    raw.host_monotonic_ms = 500;
    raw.position->source = ClockSource::unvalidated;
    expect(provider.observe(raw).state != ReportState::playing, "unvalidated clock source is rejected");
    raw = healthy(100, 180000);
    raw.sample_sequence = 4;
    raw.host_monotonic_ms = 750;
    raw.position->unit = RawUnit::samples;
    expect(provider.observe(raw).state != ReportState::playing, "sample count without sample rate is rejected");
}

void test_recording_mapping_is_unique_and_revision_checked() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    const std::uint64_t primary = 100;
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [primary](const RecordingKey& key) {
            if (key.primary == primary && key.duration_ms == 180000) {
                return MappingResult{MappingStatus::verified_unique,
                                     MappedTrack{"audio_test_100", "rev-1", 180000}};
            }
            return MappingResult{};
        });
    ProviderReport report = provider.observe(healthy(primary, 180000, 12.345));
    expect(report.audible_playing(), "verified mapping admits valid audible recording");
    expect(report.subtitle.audio_id == "audio_test_100" &&
               report.subtitle.position_ms == 12345,
           "provider preserves mapped audio_id and converts validated seconds to ms");
    expect(provider.mapped_identity_admitted(report.generation, "audio_test_100", "rev-1", 12345),
           "current mapped identity is admitted only for its generation");

    RawPlaybackObservation changed = healthy(primary, 120000, 1.0);
    changed.sample_sequence = 2;
    changed.host_monotonic_ms = 250;
    report = provider.observe(changed);
    expect(!report.audible_playing() && report.mapping_status == MappingStatus::unverified,
           "different recording with same mapped track mismatch is rejected");
}

void test_same_duration_different_recordings_get_distinct_identity() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey& key) {
            if (key.primary == 100) {
                return MappingResult{MappingStatus::verified_unique,
                                     MappedTrack{"audio_test_100", "rev-1", 180000}};
            }
            if (key.primary == 200) {
                return MappingResult{MappingStatus::verified_unique,
                                     MappedTrack{"audio_test_200", "rev-1", 180000}};
            }
            return MappingResult{MappingStatus::ambiguous};
        });
    const ProviderReport first = provider.observe(healthy(100, 180000, 1.0));
    RawPlaybackObservation next = healthy(200, 180000, 1.0);
    next.sample_sequence = 2;
    next.host_monotonic_ms = 250;
    const ProviderReport second = provider.observe(next);
    expect(first.subtitle.audio_id == "audio_test_100" &&
               second.subtitle.audio_id == "audio_test_200" &&
               first.subtitle.audio_id != second.subtitle.audio_id,
           "two recordings with identical durations remain distinct");
    expect(second.generation == first.generation + 1,
           "switching recording increments the playback generation");
    expect(!provider.mapped_identity_admitted(first.generation, "audio_test_100", "rev-1", 1000),
           "stale generation is rejected after switching");
}

void test_off_retains_station_but_invalidates_playback() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    const ProviderReport playing = provider.observe(healthy(100, 180000, 5.0));
    expect(playing.audible_playing(), "playback admitted before radio off");
    RawPlaybackObservation off = healthy(100, 180000, 5.2);
    off.sample_sequence = 2;
    off.host_monotonic_ms = 250;
    off.audible = {};
    const ProviderReport stopped = provider.observe(off);
    expect(stopped.generation == playing.generation + 1,
           "turning radio off creates a new invalid generation");
    expect(stopped.selection.station_hash == 0x1234u,
           "station selection survives radio off as diagnostic state");
    expect(!stopped.subtitle.playing && stopped.subtitle.audio_id.empty(),
           "radio off clears playable identity and progress");
    expect(!provider.mapped_identity_admitted(playing.generation, "audio_test_100", "rev-1", 5000),
           "old playing generation cannot overwrite radio-off state");
}

void test_ambiguous_and_revisioned_mappings_fail_closed() {
    RadioProvider ambiguous("Xbox Series 1.0.2.1", 1);
    ambiguous.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) { return MappingResult{MappingStatus::ambiguous}; });
    const ProviderReport result = ambiguous.observe(healthy(100, 180000));
    expect(!result.audible_playing() && result.mapping_status == MappingStatus::ambiguous,
           "ambiguous mapping is reported and not invented");

    RadioProvider wrong = RadioProvider("Xbox Series 1.0.2.1", 2);
    wrong.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    expect(!wrong.install_mapping(), "mapping version mismatch is not accepted");
}

void test_sample_level_sequence_reports_stable_identity_and_progress() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    RawPlaybackObservation first = healthy(100, 180000, 12.250);
    first.sample_sequence = 11;
    first.host_monotonic_ms = 1000;
    const ProviderReport a = provider.observe(first);
    RawPlaybackObservation second = first;
    second.sample_sequence = 12;
    second.host_monotonic_ms = 1250;
    second.position->value = 12.500;
    const ProviderReport b = provider.observe(second);
    expect(a.generation == b.generation && a.subtitle.audio_id == b.subtitle.audio_id &&
               a.subtitle.position_ms == 12250 && b.subtitle.position_ms == 12500 &&
               b.generation > 0,
           "same audible recording keeps generation with monotonic sample data");
}

void test_station_switch_with_same_recording_rotates_generation() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    RawPlaybackObservation first_sample = healthy(100, 180000, 10.0);
    first_sample.sample_sequence = 1;
    first_sample.host_monotonic_ms = 1000;
    const ProviderReport first = provider.observe(first_sample);

    RawPlaybackObservation switched = healthy(100, 180000, 10.25);
    switched.selection.station_hash = 0x5678u;
    switched.sample_sequence = 2;
    switched.host_monotonic_ms = 1250;
    const ProviderReport second = provider.observe(switched);
    expect(first.audible_playing() && second.audible_playing(),
           "same recording on a different station remains a playable new instance");
    expect(second.generation == first.generation + 1,
           "same recording across stations must rotate the playback generation");
    expect(!provider.mapped_identity_admitted(first.generation, "audio_test_100", "rev-1", 10000),
           "query from the previous station generation is rejected");
    expect(provider.mapped_identity_admitted(second.generation, "audio_test_100", "rev-1", 10250),
           "the new station generation admits only its own mapped sample");
}

void test_backward_progress_invalidates_but_late_samples_are_rejected() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    RawPlaybackObservation first_sample = healthy(100, 180000, 10.0);
    first_sample.sample_sequence = 10;
    first_sample.host_monotonic_ms = 1000;
    const ProviderReport first = provider.observe(first_sample);

    RawPlaybackObservation backwards = healthy(100, 180000, 9.5);
    backwards.sample_sequence = 11;
    backwards.host_monotonic_ms = 1250;
    const ProviderReport regressed = provider.observe(backwards);
    expect(!regressed.audible_playing() && regressed.generation > first.generation,
           "backward playback progress invalidates the previous generation");
    expect((regressed.reasons & reject_bit(RejectReason::invalid_position)) != 0,
           "backward progress is reported as invalid position");
    expect(!provider.mapped_identity_admitted(first.generation, "audio_test_100", "rev-1", 10000),
           "previous progress generation cannot be admitted after regression");

    RawPlaybackObservation recovered_sample = healthy(100, 180000, 10.5);
    recovered_sample.sample_sequence = 12;
    recovered_sample.host_monotonic_ms = 1500;
    const ProviderReport recovered = provider.observe(recovered_sample);
    expect(recovered.audible_playing() && recovered.generation > regressed.generation,
           "a fresh increasing sample starts a new playback generation");

    RawPlaybackObservation late = healthy(100, 180000, 10.75);
    late.sample_sequence = 11;
    late.host_monotonic_ms = 1750;
    const ProviderReport late_report = provider.observe(late);
    expect(late_report.audible_playing() && late_report.generation == recovered.generation &&
               late_report.sample_sequence == recovered.sample_sequence &&
               late_report.subtitle.position_ms == recovered.subtitle.position_ms,
           "an out-of-order sample is rejected without replacing the active report");
    expect(provider.mapped_identity_admitted(recovered.generation, "audio_test_100", "rev-1", 10500),
           "the active playback generation remains admissible after a late sample");

    RawPlaybackObservation host_backwards = healthy(100, 180000, 11.0);
    host_backwards.sample_sequence = 20;
    host_backwards.host_monotonic_ms = 1000;
    const ProviderReport host_late = provider.observe(host_backwards);
    expect(host_late.audible_playing() && host_late.generation == recovered.generation &&
               host_late.sample_sequence == recovered.sample_sequence &&
               host_late.sample_host_monotonic_ms == recovered.sample_host_monotonic_ms &&
               host_late.subtitle.position_ms == recovered.subtitle.position_ms,
           "a sample with an earlier host sampling time is rejected without changing playback");

    RawPlaybackObservation newer = healthy(100, 180000, 11.25);
    newer.sample_sequence = 21;
    newer.host_monotonic_ms = 2000;
    const ProviderReport recovered_again = provider.observe(newer);
    expect(recovered_again.audible_playing() &&
               recovered_again.generation == recovered.generation &&
               recovered_again.subtitle.position_ms == 11250 &&
               recovered_again.sample_sequence == 21,
           "a strictly newer sample advances progress in the same generation");

    RawPlaybackObservation duplicate = healthy(100, 180000, 11.5);
    duplicate.sample_sequence = 21;
    duplicate.host_monotonic_ms = 2250;
    const ProviderReport duplicate_report = provider.observe(duplicate);
    expect(duplicate_report.audible_playing() &&
               duplicate_report.generation == recovered_again.generation &&
               duplicate_report.sample_sequence == recovered_again.sample_sequence &&
               duplicate_report.subtitle.position_ms == recovered_again.subtitle.position_ms,
           "a duplicate sample sequence is rejected without changing the active report");
    expect(provider.report().generation == recovered_again.generation &&
               provider.report().sample_sequence == 21 &&
               provider.report().subtitle.position_ms == 11250,
           "rejected duplicate samples do not replace the stored watermarks or progress");

    RawPlaybackObservation continuous = healthy(100, 180000, 11.75);
    continuous.sample_sequence = 22;
    continuous.host_monotonic_ms = 2500;
    const ProviderReport continued = provider.observe(continuous);
    expect(continued.audible_playing() && continued.generation == recovered_again.generation &&
               continued.sample_sequence == 22 && continued.subtitle.position_ms == 11750,
           "the next fresh sample continues from the preserved generation and watermark");
}

void test_switch_back_requires_new_station_and_fresh_progress() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    RawPlaybackObservation first_sample = healthy(100, 180000, 20.0);
    first_sample.sample_sequence = 1;
    first_sample.host_monotonic_ms = 1000;
    const ProviderReport station_a = provider.observe(first_sample);

    RawPlaybackObservation station_b_sample = first_sample;
    station_b_sample.selection.station_hash = 0x5678u;
    station_b_sample.sample_sequence = 2;
    station_b_sample.host_monotonic_ms = 1250;
    station_b_sample.position->value = 20.5;
    const ProviderReport station_b = provider.observe(station_b_sample);
    expect(station_b.audible_playing() && station_b.generation == station_a.generation + 1,
           "a different station always creates a new playback generation");

    RawPlaybackObservation back_to_station_a = first_sample;
    back_to_station_a.sample_sequence = 3;
    back_to_station_a.host_monotonic_ms = 1500;
    back_to_station_a.position->value = 20.75;
    const ProviderReport station_a_again = provider.observe(back_to_station_a);
    expect(station_a_again.audible_playing() &&
               station_a_again.generation == station_b.generation + 1,
           "returning to the first station still creates a fresh generation");
    expect(station_a_again.subtitle.audio_id == station_a.subtitle.audio_id,
           "the same recording identity can be newly admitted on a new station generation");
}

void test_invalidate_clears_report_identity_and_progress() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    provider.install_verified_mapping(
        MappingBatch{"Xbox Series 1.0.2.1", "radio", "rev-1", 1},
        [](const RecordingKey&) {
            return MappingResult{MappingStatus::verified_unique,
                                 MappedTrack{"audio_test_100", "rev-1", 180000}};
        });
    RawPlaybackObservation first_sample = healthy(100, 180000, 5.0);
    first_sample.sample_sequence = 7;
    first_sample.host_monotonic_ms = 1000;
    const ProviderReport playing = provider.observe(first_sample);
    expect(playing.audible_playing(), "playback is active before capability invalidation");

    provider.invalidate();
    const ProviderReport cleared = provider.report();
    expect(cleared.state == ReportState::unavailable &&
               cleared.generation == playing.generation + 1,
           "invalidate advances generation and reports unavailable");
    expect(cleared.selection.station_hash == 0 && !cleared.audible_candidate,
           "invalidate removes the old station and audible candidates");
    expect(!cleared.recording.has_value() && !cleared.raw_position.has_value(),
           "invalidate clears candidate identity and raw progress");
    expect(!cleared.subtitle.playing && cleared.subtitle.audio_id.empty() &&
               cleared.subtitle.audio_revision.empty() && cleared.subtitle.position_ms == 0,
           "invalidate clears subtitle identity and playable progress");
    expect(!provider.mapped_identity_admitted(playing.generation, "audio_test_100", "rev-1", 5000),
           "query from the invalidated generation cannot match any later state");
    const std::string line = provider.diagnostics();
    expect(line.find("state=unavailable") != std::string::npos &&
               line.find("station=0") != std::string::npos &&
               line.find("recording_kind=absent") != std::string::npos &&
               line.find("raw_position=absent") != std::string::npos,
           "invalidate diagnostics cannot expose stale candidate values");
}

void test_diagnostics_expose_raw_candidates_without_claiming_clock() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    RawPlaybackObservation raw = healthy(100, 180000, 4.56725);
    raw.sample_sequence = 37;
    raw.host_monotonic_ms = 171717;
    raw.recording = RecordingKey{
        RecordingKind::edit, "radio-scheme", 4660, std::uint64_t{77}, 180000};
    raw.position = RawClock{
        ClockSource::game_clock_candidate, 3, RawUnit::milliseconds, 4567.25, true};
    const ProviderReport observed = provider.observe(raw);
    expect(observed.recording.has_value() && observed.raw_position.has_value(),
           "diagnostic fixture contains raw recording and position candidates");
    const std::string line = provider.diagnostics();
    expect(line.find("sample_sequence=37") != std::string::npos &&
               line.find("sample_host_monotonic_ms=171717") != std::string::npos &&
               line.find("sample_host_time_role=ordering_only") != std::string::npos,
           "diagnostic keeps sample sequence and host sampling time as ordering data");
    expect(line.find("recording_kind=edit") != std::string::npos &&
               line.find("recording_scheme=\"radio-scheme\"") != std::string::npos &&
               line.find("recording_primary=4660") != std::string::npos &&
               line.find("recording_secondary=77") != std::string::npos &&
               line.find("recording_duration_ms=180000") != std::string::npos,
           "diagnostic retains every candidate recording key component");
    expect(line.find("raw_position=4567.25") != std::string::npos &&
               line.find("raw_unit=milliseconds") != std::string::npos &&
               line.find("raw_clock_source=game_clock_candidate") != std::string::npos &&
               line.find("raw_clock_version=3") != std::string::npos &&
               line.find("raw_clock_valid=yes") != std::string::npos,
           "diagnostic retains raw candidate position, unit and clock metadata");

    RawPlaybackObservation invalid_clock = raw;
    invalid_clock.sample_sequence = 38;
    invalid_clock.host_monotonic_ms = 171967;
    invalid_clock.position->valid = false;
    invalid_clock.position->unit = RawUnit::samples;
    invalid_clock.position->value = 123456.0;
    const ProviderReport rejected = provider.observe(invalid_clock);
    expect(!rejected.audible_playing(), "invalid raw clock remains non-playable");
    const std::string invalid_line = provider.diagnostics();
    expect(invalid_line.find("raw_position=123456") != std::string::npos &&
               invalid_line.find("raw_unit=samples") != std::string::npos &&
               invalid_line.find("raw_clock_valid=no") != std::string::npos &&
               invalid_line.find("trusted_progress") != std::string::npos,
           "rejected raw progress remains visible as a candidate with its unit");
}

void test_diagnostics_escape_scheme_and_preserve_raw_double_precision() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    RawPlaybackObservation raw = healthy(100, 180000, 1.0);
    raw.sample_sequence = 51;
    raw.host_monotonic_ms = 171717;
    raw.recording->scheme = "radio\"quoted\\slash\nline\rreturn\ttab";
    raw.recording->scheme.push_back('\x01');
    raw.recording->scheme += "end";
    raw.recording->scheme.push_back('\x7F');
    const double precise_position = 1.2345678901234567;
    raw.position->value = precise_position;
    raw.position->unit = RawUnit::milliseconds;
    const ProviderReport observed = provider.observe(raw);
    expect(observed.recording.has_value() && observed.raw_position.has_value(),
           "diagnostic fixture keeps the escaped scheme and precise raw position");

    const std::string line = provider.diagnostics();
    expect(line.find("recording_scheme=\"radio\\\"quoted\\\\slash\\nline\\rreturn\\ttab\\x01end\\x7F\"") !=
               std::string::npos,
           "free-text recording scheme uses the established log escaping");
    expect(line.find('\n') == std::string::npos && line.find('\r') == std::string::npos &&
               line.find('\t') == std::string::npos,
           "escaped scheme text cannot inject control characters or log lines");

    const std::string prefix = " raw_position=";
    const size_t field = line.find(prefix);
    expect(field != std::string::npos, "raw position field remains present in diagnostics");
    const size_t value_start = field + prefix.size();
    const size_t value_end = line.find(' ', value_start);
    const std::string token = line.substr(value_start, value_end - value_start);
    char* parsed_end = nullptr;
    const double parsed = std::strtod(token.c_str(), &parsed_end);
    expect(parsed_end == token.c_str() + token.size() && parsed == precise_position,
           "raw double diagnostics round-trip at max_digits10 precision");
    expect(line.find("position=candidate") != std::string::npos &&
               line.find("state=invalid_state") != std::string::npos &&
               line.find("mapping=unverified missing=verified_recording_to_audio_id_mapping") !=
                   std::string::npos &&
               line.find("reasons=mapping_unavailable") != std::string::npos,
           "high-precision raw position remains a diagnostic candidate without inventing progress");
}

}  // namespace

int main() {
    test_default_provider_is_fail_closed();
    test_station_only_and_unpowered_are_never_audible();
    test_invalid_position_and_clock_semantics();
    test_recording_mapping_is_unique_and_revision_checked();
    test_same_duration_different_recordings_get_distinct_identity();
    test_off_retains_station_but_invalidates_playback();
    test_ambiguous_and_revisioned_mappings_fail_closed();
    test_sample_level_sequence_reports_stable_identity_and_progress();
    test_station_switch_with_same_recording_rotates_generation();
    test_backward_progress_invalidates_but_late_samples_are_rejected();
    test_switch_back_requires_new_station_and_fresh_progress();
    test_invalidate_clears_report_identity_and_progress();
    test_diagnostics_expose_raw_candidates_without_claiming_clock();
    test_diagnostics_escape_scheme_and_preserve_raw_double_precision();
    if (failures != 0) {
        std::cerr << failures << " radio provider assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio provider tests passed\n";
    return 0;
}
