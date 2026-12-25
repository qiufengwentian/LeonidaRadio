#include "leonidaradio/radio/radio_playback.hpp"

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace leonidaradio::radio {

namespace {

constexpr std::uint64_t kMaximumDurationMs = 10'800'000u;

bool same_recording(const RecordingKey& left, const RecordingKey& right) {
    return left.kind == right.kind && left.scheme == right.scheme &&
           left.primary == right.primary && left.secondary == right.secondary &&
           left.duration_ms == right.duration_ms;
}

bool valid_recording(const RecordingKey& key) noexcept {
    if (key.scheme.empty() || key.primary == 0 || key.duration_ms == 0 ||
        key.duration_ms > kMaximumDurationMs) {
        return false;
    }
    return key.kind == RecordingKind::full_recording || key.kind == RecordingKind::edit;
}

std::optional<std::int64_t> position_ms(const RawClock& clock) noexcept {
    if (!clock.valid || clock.source == ClockSource::unvalidated ||
        clock.source_version == 0 || !std::isfinite(clock.value) || clock.value < 0.0) {
        return std::nullopt;
    }
    double milliseconds = 0.0;
    switch (clock.unit) {
        case RawUnit::seconds:
            milliseconds = clock.value * 1000.0;
            break;
        case RawUnit::milliseconds:
            milliseconds = clock.value;
            break;
        case RawUnit::samples:
            // A sample count has no meaning without the validated sample rate.
            return std::nullopt;
    }
    if (!std::isfinite(milliseconds) || milliseconds < 0.0 || milliseconds > 4.0e12) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(milliseconds + 0.5);
}

const char* state_text(ReportState state) noexcept {
    switch (state) {
        case ReportState::unavailable: return "unavailable";
        case ReportState::invalid_state: return "invalid_state";
        case ReportState::playing: return "playing";
    }
    return "unavailable";
}

const char* mapping_text(MappingStatus status) noexcept {
    switch (status) {
        case MappingStatus::none: return "none";
        case MappingStatus::verified_unique: return "verified_unique";
        case MappingStatus::ambiguous: return "ambiguous";
        case MappingStatus::revision_mismatch: return "revision_mismatch";
        case MappingStatus::unverified: return "unverified";
    }
    return "unverified";
}

const char* recording_kind_text(RecordingKind kind) noexcept {
    switch (kind) {
        case RecordingKind::unknown: return "unknown";
        case RecordingKind::full_recording: return "full_recording";
        case RecordingKind::edit: return "edit";
    }
    return "unknown";
}

const char* unit_text(RawUnit unit) noexcept {
    switch (unit) {
        case RawUnit::seconds: return "seconds";
        case RawUnit::milliseconds: return "milliseconds";
        case RawUnit::samples: return "samples";
    }
    return "samples";
}

const char* clock_source_text(ClockSource source) noexcept {
    switch (source) {
        case ClockSource::unvalidated: return "unvalidated";
        case ClockSource::game_clock_candidate: return "game_clock_candidate";
    }
    return "unvalidated";
}

std::string decimal_number(double value) {
    std::ostringstream stream;
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

std::string quoted_text(const std::string& value) {
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back('"');
    for (const unsigned char character : value) {
        switch (character) {
            case '"':
                quoted += "\\\"";
                break;
            case '\\':
                quoted += "\\\\";
                break;
            case '\n':
                quoted += "\\n";
                break;
            case '\r':
                quoted += "\\r";
                break;
            case '\t':
                quoted += "\\t";
                break;
            default:
                if (character < 0x20u || character == 0x7Fu) {
                    char escaped[8];
                    const int length = std::snprintf(
                        escaped, sizeof(escaped), "\\x%02X", static_cast<unsigned int>(character));
                    if (length > 0) {
                        quoted.append(escaped, static_cast<size_t>(length));
                    }
                } else {
                    quoted.push_back(static_cast<char>(character));
                }
                break;
        }
    }
    quoted.push_back('"');
    return quoted;
}

}  // namespace

RadioProvider::RadioProvider(std::string expected_game_build, std::uint32_t mapping_version)
    : expected_game_build_(std::move(expected_game_build)),
      mapping_version_(mapping_version) {
    report_.state = ReportState::unavailable;
    report_.reasons = reject_bit(RejectReason::no_selection);
}

void RadioProvider::install_verified_mapping(
    MappingBatch batch,
    std::function<MappingResult(const RecordingKey&)> lookup) noexcept {
    mapping_installed_ = false;
    mapping_game_build_.clear();
    mapping_resource_id_.clear();
    mapping_audio_revision_.clear();
    installed_mapping_version_ = 0;
    lookup_ = {};
    try {
        if (lookup && !batch.game_build.empty() && batch.game_build == expected_game_build_ &&
            batch.resource_id == "radio" && !batch.audio_revision.empty() &&
            batch.mapping_version != 0 && batch.mapping_version == mapping_version_) {
            mapping_game_build_ = std::move(batch.game_build);
            mapping_resource_id_ = std::move(batch.resource_id);
            mapping_audio_revision_ = std::move(batch.audio_revision);
            installed_mapping_version_ = batch.mapping_version;
            lookup_ = std::move(lookup);
            mapping_installed_ = true;
            return;
        }
    } catch (...) {
        mapping_installed_ = false;
        mapping_game_build_.clear();
        mapping_resource_id_.clear();
        mapping_audio_revision_.clear();
        installed_mapping_version_ = 0;
        lookup_ = {};
    }
}

ProviderReport RadioProvider::observe(const RawPlaybackObservation& raw,
                                      const std::optional<MappedTrack>& mapped) noexcept {
    try {
        ProviderReport next;
        next.selection = raw.selection;
        next.audible_candidate = raw.audible.observed;
        next.recording = raw.recording;
        next.raw_position = raw.position;
        next.sample_sequence = raw.sample_sequence;
        next.sample_host_monotonic_ms = raw.host_monotonic_ms;
        next.mapping_status = mapping_installed_ ? MappingStatus::none : MappingStatus::unverified;

        RejectReasons reasons = 0;
        if (raw.selection.station_hash == 0) {
            reasons |= reject_bit(RejectReason::no_selection);
        }
        if (!raw.selection.radio_powered || raw.selection.retuning ||
            !raw.audible.observed) {
            reasons |= reject_bit(RejectReason::not_audible);
        }
        std::optional<std::int64_t> position;
        if (raw.position.has_value()) {
            position = position_ms(*raw.position);
        }
        if (!raw.position.has_value() || !position.has_value()) {
            reasons |= reject_bit(RejectReason::invalid_position);
        }
        if (!raw.recording.has_value() || !valid_recording(*raw.recording)) {
            reasons |= reject_bit(RejectReason::invalid_recording);
            if (raw.recording.has_value() && raw.recording->kind == RecordingKind::unknown) {
                reasons |= reject_bit(RejectReason::unknown_recording_kind);
            }
            if (raw.recording.has_value() && raw.recording->duration_ms == 0) {
                reasons |= reject_bit(RejectReason::invalid_duration);
            }
        }
        const bool same_recording_and_station = active_recording_.has_value() &&
            raw.recording.has_value() && position.has_value() &&
            same_recording(*active_recording_, *raw.recording) &&
            active_station_hash_ == raw.selection.station_hash;
        const bool position_regressed = same_recording_and_station &&
            *position < active_position_ms_;
        if (position_regressed) {
            reasons |= reject_bit(RejectReason::invalid_position);
        }
        const bool sample_ordered = raw.sample_sequence != 0 && raw.host_monotonic_ms != 0 &&
            (!has_seen_sample_ ||
             (raw.sample_sequence > last_seen_sequence_ &&
              raw.host_monotonic_ms >= last_seen_host_monotonic_ms_));
        const bool late_sample = !sample_ordered;
        if (late_sample) {
            // A stale observation cannot alter the currently admitted sample.
            // Keep the active report, generation, progress and watermarks;
            // only a missing/invalid sample is surfaced as its own rejection.
            if (!active_recording_.has_value()) {
                next.state = ReportState::invalid_state;
                next.reasons = reasons | reject_bit(RejectReason::invalid_sample_order);
                next.subtitle.generation = generation_;
                next.subtitle.playing = false;
                report_ = std::move(next);
            }
            return report_;
        }
        const bool active = reasons == 0;
        if (active && raw.recording.has_value() && position.has_value()) {
            const bool same_instance = same_recording_and_station &&
                *position >= active_position_ms_;
            if (!same_instance) {
                ++generation_;
                active_recording_ = raw.recording;
                active_station_hash_ = raw.selection.station_hash;
            }
            active_position_ms_ = *position;
            has_seen_sample_ = true;
            last_seen_sequence_ = raw.sample_sequence;
            last_seen_host_monotonic_ms_ = raw.host_monotonic_ms;
        } else {
            active_recording_.reset();
            active_station_hash_ = 0;
            active_position_ms_ = 0;
            if (report_.state == ReportState::playing) {
                ++generation_;
            }
            has_seen_sample_ = true;
            last_seen_sequence_ = raw.sample_sequence;
            last_seen_host_monotonic_ms_ = raw.host_monotonic_ms;
        }

        next.generation = generation_;
        if (!active) {
            next.state = ReportState::invalid_state;
            next.reasons = reasons;
            next.subtitle.generation = generation_;
            next.subtitle.playing = false;
            report_ = std::move(next);
            return report_;
        }

        std::optional<MappedTrack> track = mapped;
        next.mapping_status = mapped.has_value() && mapping_installed_
            ? MappingStatus::verified_unique
            : (mapping_installed_ ? MappingStatus::none : MappingStatus::unverified);
        if (!track.has_value() && !mapping_installed_) {
            next.mapping_status = MappingStatus::unverified;
        } else if (!track.has_value()) {
            MappingResult result;
            try {
                result = lookup_ ? lookup_(*raw.recording) : MappingResult{};
            } catch (...) {
                result = {};
            }
            next.mapping_status = result.status;
            track = result.track;
        }
        if (track.has_value() && next.mapping_status == MappingStatus::verified_unique &&
            track->audio_revision != mapping_audio_revision_) {
            next.mapping_status = MappingStatus::revision_mismatch;
        }
        if (track.has_value() && next.mapping_status == MappingStatus::verified_unique &&
            track->duration_ms != raw.recording->duration_ms) {
            next.mapping_status = MappingStatus::unverified;
        }
        const bool track_ok = track.has_value() &&
            next.mapping_status == MappingStatus::verified_unique &&
            !track->audio_id.empty() && !track->audio_revision.empty() &&
            track->duration_ms == raw.recording->duration_ms &&
            *position >= 0 && *position < static_cast<std::int64_t>(track->duration_ms) &&
            track->audio_revision == mapping_audio_revision_ &&
            mapping_installed_;
        if (!track_ok) {
            next.state = ReportState::invalid_state;
            if (track.has_value() && raw.recording.has_value() &&
                *position >= static_cast<std::int64_t>(track->duration_ms)) {
                next.reasons |= reject_bit(RejectReason::invalid_position);
            }
            if (next.mapping_status != MappingStatus::verified_unique) {
                next.reasons |= reject_bit(RejectReason::mapping_unavailable);
            } else {
                next.reasons |= reject_bit(RejectReason::invalid_recording);
            }
            next.subtitle.generation = generation_;
            next.subtitle.playing = false;
            report_ = std::move(next);
            return report_;
        }
        next.state = ReportState::playing;
        next.reasons = 0;
        next.mapping_status = MappingStatus::verified_unique;
        next.subtitle.generation = generation_;
        next.subtitle.audio_id = track->audio_id;
        next.subtitle.audio_revision = track->audio_revision;
        next.subtitle.position_ms = *position;
        next.subtitle.playing = true;
        report_ = std::move(next);
    } catch (...) {
        invalidate();
    }
    return report_;
}

ProviderReport RadioProvider::observe(const RawPlaybackObservation& raw) noexcept {
    std::optional<MappedTrack> none;
    return observe(raw, none);
}

void RadioProvider::invalidate() noexcept {
    ++generation_;
    active_recording_.reset();
    active_station_hash_ = 0;
    active_position_ms_ = 0;
    has_seen_sample_ = false;
    last_seen_sequence_ = 0;
    last_seen_host_monotonic_ms_ = 0;
    const uint64_t invalid_generation = generation_;
    report_ = ProviderReport{};
    report_.generation = invalid_generation;
    report_.state = ReportState::unavailable;
    report_.reasons = reject_bit(RejectReason::no_selection);
    report_.mapping_status = MappingStatus::none;
    report_.subtitle.generation = invalid_generation;
    report_.subtitle.position_ms = 0;
}

ProviderReport RadioProvider::report() const noexcept {
    return report_;
}

bool RadioProvider::mapped_identity_admitted(
    std::uint64_t generation,
    const std::string& audio_id,
    const std::string& audio_revision,
    std::int64_t position_ms_value) const noexcept {
    return report_.generation == generation && report_.subtitle.generation == generation &&
           report_.state == ReportState::playing && report_.subtitle.playing &&
           !audio_id.empty() && audio_id == report_.subtitle.audio_id &&
           !audio_revision.empty() && audio_revision == report_.subtitle.audio_revision &&
           position_ms_value >= 0 && position_ms_value == report_.subtitle.position_ms &&
           mapping_installed_ && mapping_version_ != 0;
}

std::string RadioProvider::diagnostics() const {
    std::string line = "event=radio_provider state=" + std::string(state_text(report_.state));
    line += " generation=" + std::to_string(report_.generation);
    line += " station=" + std::to_string(report_.selection.station_hash);
    line += " powered=" + std::string(report_.selection.radio_powered ? "yes" : "no");
    line += " retuning=" + std::string(report_.selection.retuning ? "yes" : "no");
    line += " audible=" + std::string(report_.audible_candidate ? "candidate" : "unverified");
    line += " identity=" + std::string(report_.recording.has_value() ? "candidate" : "absent");
    line += " position=" + std::string(report_.raw_position.has_value() ? "candidate" : "absent");
    line += " sample_sequence=" + std::to_string(report_.sample_sequence);
    line += " sample_host_monotonic_ms=" + std::to_string(report_.sample_host_monotonic_ms);
    line += " sample_host_time_role=ordering_only";
    if (report_.recording.has_value()) {
        const RecordingKey& key = *report_.recording;
        line += " recording_kind=" + std::string(recording_kind_text(key.kind));
        line += " recording_scheme=" + quoted_text(key.scheme);
        line += " recording_primary=" + std::to_string(key.primary);
        if (key.secondary.has_value()) {
            line += " recording_secondary=" + std::to_string(*key.secondary);
        } else {
            line += " recording_secondary=none";
        }
        line += " recording_duration_ms=" + std::to_string(key.duration_ms);
    } else {
        line += " recording_kind=absent";
        line += " recording_scheme=absent";
        line += " recording_primary=absent";
        line += " recording_secondary=absent";
        line += " recording_duration_ms=absent";
    }
    if (report_.raw_position.has_value()) {
        const RawClock& clock = *report_.raw_position;
        line += " raw_position=" + decimal_number(clock.value);
        line += " raw_unit=" + std::string(unit_text(clock.unit));
        line += " raw_clock_source=" + std::string(clock_source_text(clock.source));
        line += " raw_clock_version=" + std::to_string(clock.source_version);
        line += " raw_clock_valid=" + std::string(clock.valid ? "yes" : "no");
    } else {
        line += " raw_position=absent";
        line += " raw_unit=absent";
        line += " raw_clock_source=absent";
        line += " raw_clock_version=absent";
        line += " raw_clock_valid=absent";
    }
    line += " mapping=" + std::string(mapping_text(report_.mapping_status));
    line += " missing=";
    {
        bool first = true;
        auto add_gap = [&line, &first](const char* gap) {
            if (!first) line += ',';
            line += gap;
            first = false;
        };
        const bool audible_evidence =
            report_.audible_candidate && (report_.reasons & reject_bit(RejectReason::not_audible)) == 0;
        const bool recording_identity =
            report_.recording.has_value() &&
            (report_.reasons & reject_bit(RejectReason::invalid_recording)) == 0;
        const bool trusted_progress =
            report_.raw_position.has_value() &&
            (report_.reasons & reject_bit(RejectReason::invalid_position)) == 0;
        if (!audible_evidence) add_gap("verified_audible_evidence");
        if (!recording_identity) add_gap("verified_recording_identity");
        if (!trusted_progress) add_gap("trusted_progress");
        if (report_.mapping_status != MappingStatus::verified_unique) {
            add_gap("verified_recording_to_audio_id_mapping");
        }
        if (first) line += "none";
    }
    line += " reasons=";
    if (report_.reasons == 0) {
        line += "none";
    } else {
        bool first = true;
        const std::pair<RejectReason, const char*> names[] = {
            {RejectReason::no_selection, "no_selection"},
            {RejectReason::not_audible, "not_audible"},
            {RejectReason::invalid_position, "invalid_position"},
            {RejectReason::invalid_recording, "invalid_recording"},
            {RejectReason::unknown_recording_kind, "unknown_recording_kind"},
            {RejectReason::invalid_duration, "invalid_duration"},
            {RejectReason::invalid_sample_order, "invalid_sample_order"},
            {RejectReason::mapping_unavailable, "mapping_unavailable"},
        };
        for (const auto& [reason, name] : names) {
            if ((report_.reasons & reject_bit(reason)) != 0) {
                if (!first) line += ',';
                line += name;
                first = false;
            }
        }
    }
    return line;
}

}  // namespace leonidaradio::radio
