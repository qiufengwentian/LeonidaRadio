#include "leonidaradio/radio/radio_playback.hpp"

#include <cstdint>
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
    raw.audible = {};
    ProviderReport report = provider.observe(raw);
    expect(report.subtitle.playing == false, "station selection alone is not audible");
    expect((report.reasons & reject_bit(RejectReason::not_audible)) != 0,
           "station-only rejection identifies audible gap");
    raw = healthy(100, 180000);
    raw.selection.radio_powered = false;
    report = provider.observe(raw);
    expect(report.subtitle.playing == false, "unpowered radio cannot play");
    raw = healthy(100, 180000);
    raw.selection.retuning = true;
    report = provider.observe(raw);
    expect(report.subtitle.playing == false, "retuning state is transitional and rejected");
}

void test_invalid_position_and_clock_semantics() {
    RadioProvider provider("Xbox Series 1.0.2.1", 1);
    RawPlaybackObservation raw = healthy(100, 180000);
    raw.position->valid = false;
    ProviderReport report = provider.observe(raw);
    expect(report.state != ReportState::playing, "invalid clock flag is rejected");
    expect((report.reasons & reject_bit(RejectReason::invalid_position)) != 0,
           "invalid clock reason is explicit");
    expect(provider.diagnostics().find("trusted_progress") != std::string::npos,
           "a rejected clock is still reported as missing trusted progress");
    raw = healthy(100, 180000);
    raw.position->value = -1.0;
    expect(provider.observe(raw).state != ReportState::playing, "negative candidate position is rejected");
    raw = healthy(100, 180000);
    raw.position->source = ClockSource::unvalidated;
    expect(provider.observe(raw).state != ReportState::playing, "unvalidated clock source is rejected");
    raw = healthy(100, 180000);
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

    report = provider.observe(healthy(primary, 120000, 1.0));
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
    const ProviderReport second = provider.observe(healthy(200, 180000, 1.0));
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
    if (failures != 0) {
        std::cerr << failures << " radio provider assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio provider tests passed\n";
    return 0;
}
