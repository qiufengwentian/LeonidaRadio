#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace leonidaradio::radio {

// Version zero is deliberately unsupported: no clock source has been validated
// against audible in-game playback for this build. A future adapter must add
// its own version after matching recorded audio to the timeline.
enum class ClockSource : std::uint16_t {
    unvalidated = 0,
    game_clock_candidate = 1,
};

enum class RawUnit : std::uint8_t {
    seconds,
    milliseconds,
    samples,
};

struct RawClock {
    ClockSource source = ClockSource::unvalidated;
    std::uint16_t source_version = 0;
    RawUnit unit = RawUnit::seconds;
    double value = 0.0;
    bool valid = false;
};

enum class RecordingKind : std::uint8_t {
    unknown,
    full_recording,
    edit,
};

// The raw identifiers are tournament keys. They never become a subtitle
// audio_id until a separate, verified mapping resolves them uniquely.
struct RecordingKey {
    RecordingKind kind = RecordingKind::unknown;
    std::string scheme;
    std::uint64_t primary = 0;
    std::optional<std::uint64_t> secondary;
    std::uint64_t duration_ms = 0;
};

struct RawSelection {
    std::uint32_t station_hash = 0;
    bool radio_powered = false;
    bool retuning = false;
};

struct AudibleEvidence {
    bool observed = false;
    std::string source;
};

struct RawPlaybackObservation {
    std::uint64_t sample_sequence = 0;
    std::uint64_t host_monotonic_ms = 0;
    RawSelection selection;
    AudibleEvidence audible;
    std::optional<RecordingKey> recording;
    std::optional<RawClock> position;
};

enum class RejectReason : std::uint8_t {
    none,
    no_selection,
    not_audible,
    invalid_position,
    invalid_recording,
    unknown_recording_kind,
    invalid_duration,
    invalid_sample_order,
    mapping_unavailable,
};
using RejectReasons = std::uint32_t;

constexpr RejectReasons reject_bit(RejectReason reason) noexcept {
    return reason == RejectReason::none ? 0u : (1u << static_cast<std::uint32_t>(reason));
}

enum class MappingStatus : std::uint8_t {
    none,
    verified_unique,
    ambiguous,
    revision_mismatch,
    unverified,
};

struct MappedTrack {
    std::string audio_id;
    std::string audio_revision;
    std::uint64_t duration_ms = 0;
};

struct MappingResult {
    MappingStatus status = MappingStatus::unverified;
    std::optional<MappedTrack> track;
};

struct MappingBatch {
    std::string game_build;
    std::string resource_id;
    std::string audio_revision;
    std::uint32_t mapping_version = 0;
};

struct SubtitleInput {
    std::uint64_t generation = 0;
    std::string audio_id;
    std::string audio_revision;
    std::int64_t position_ms = 0;
    bool playing = false;
};

enum class ReportState : std::uint8_t {
    unavailable,
    invalid_state,
    playing,
};

struct ProviderReport {
    std::uint64_t generation = 0;
    ReportState state = ReportState::unavailable;
    RejectReasons reasons = 0;
    MappingStatus mapping_status = MappingStatus::none;
    RawSelection selection;
    bool audible_candidate = false;
    std::optional<RecordingKey> recording;
    std::optional<RawClock> raw_position;
    std::uint64_t sample_sequence = 0;
    std::uint64_t sample_host_monotonic_ms = 0;
    SubtitleInput subtitle;

    [[nodiscard]] bool audible_playing() const noexcept {
        return state == ReportState::playing && subtitle.playing &&
               !subtitle.audio_id.empty() && !subtitle.audio_revision.empty() &&
               subtitle.position_ms >= 0;
    }
};

enum class ProbeError : std::uint8_t {
    none,
    not_ready,
    version_gate,
    base_mismatch,
    shape_mismatch,
    read_failed,
    invalid_slot,
    invalid_state,
    mapping_missing,
    mapping_ambiguous,
    mapping_revision,
};

// The real provider consumes observations from any probe. The probe has no
// direct authority to mark playback audible or assign a subtitle audio_id.
class RadioProvider {
public:
    RadioProvider(std::string expected_game_build, std::uint32_t mapping_version);

    // This map is intentionally supplied only with explicit, independently
    // verified evidence. An empty/unverified table leaves radio unavailable.
    void install_verified_mapping(MappingBatch batch, std::function<MappingResult(const RecordingKey&)> lookup) noexcept;

    [[nodiscard]] ProviderReport observe(const RawPlaybackObservation& raw,
                                         const std::optional<MappedTrack>& mapped) noexcept;
    [[nodiscard]] ProviderReport observe(const RawPlaybackObservation& raw) noexcept;
    void invalidate() noexcept;
    [[nodiscard]] ProviderReport report() const noexcept;
    [[nodiscard]] bool mapped_identity_admitted(std::uint64_t generation,
                                                const std::string& audio_id,
                                                const std::string& audio_revision,
                                                std::int64_t position_ms) const noexcept;
    [[nodiscard]] bool install_mapping() const noexcept { return mapping_installed_; }
    [[nodiscard]] std::string diagnostics() const;

private:
    std::string expected_game_build_;
    std::uint32_t mapping_version_ = 0;
    bool mapping_installed_ = false;
    std::string mapping_game_build_;
    std::string mapping_resource_id_;
    std::string mapping_audio_revision_;
    std::uint32_t installed_mapping_version_ = 0;
    std::function<MappingResult(const RecordingKey&)> lookup_;
    std::uint64_t generation_ = 0;
    std::optional<RecordingKey> active_recording_;
    std::uint32_t active_station_hash_ = 0;
    std::int64_t active_position_ms_ = 0;
    bool has_seen_sample_ = false;
    std::uint64_t last_seen_sequence_ = 0;
    std::uint64_t last_seen_host_monotonic_ms_ = 0;
    ProviderReport report_;
};

}  // namespace leonidaradio::radio
