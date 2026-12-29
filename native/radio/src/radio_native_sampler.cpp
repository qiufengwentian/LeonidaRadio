#include "leonidaradio/radio/radio_native_sampler.hpp"

#include <cstdio>

namespace leonidaradio::radio {

namespace {

std::string hex32(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%X", value);
    return buffer;
}

bool sampler_press_edge(std::uint32_t key, std::uint32_t expected_key, std::uint16_t repeats,
                        bool was_down_before, bool is_up_now, bool modifiers_held) noexcept {
    static_cast<void>(repeats);
    return key == expected_key && !was_down_before && !is_up_now && modifiers_held;
}

}  // namespace

bool sampler_trigger_pressed(std::uint32_t key, std::uint16_t repeats, bool was_down_before,
                             bool is_up_now, bool modifiers_held) noexcept {
    return sampler_press_edge(key, static_cast<std::uint32_t>('9'), repeats, was_down_before,
                              is_up_now, modifiers_held);
}

bool sampler_stop_pressed(std::uint32_t key, std::uint16_t repeats, bool was_down_before,
                          bool is_up_now, bool modifiers_held) noexcept {
    return sampler_press_edge(key, static_cast<std::uint32_t>('8'), repeats, was_down_before,
                              is_up_now, modifiers_held);
}

bool sampler_log_line_fits(std::size_t byte_count) noexcept {
    return byte_count > 0 && byte_count <= kMaxSamplerLogLineBytes;
}

std::string format_sampler_line(const SamplerSample& sample) {
    return std::string("event=radio_native_sampler sample_sequence=") +
           std::to_string(sample.sample_sequence) +
           " host_monotonic_ms=" + std::to_string(sample.host_monotonic_ms) +
           " station=" + std::to_string(sample.station_hash) +
           " game_state=" + hex32(sample.game_state) +
           " game_state_known=" + hex32(sample.game_state_known) +
           " native_id=0x3BEBAF84185F2DC2 native_exists=" +
           (sample.get_music_playtime_exists ? "1" : "0") +
           " get_music_playtime_raw=" + std::to_string(sample.get_music_playtime_raw) +
           " get_music_playtime_called=" + (sample.get_music_playtime_called ? "yes" : "no") +
           " candidate_raw_only=yes trusted_radio_position=no"
           " audio_id=unmapped recording_identity=absent audible=unverified";
}

RadioNativeSampler::RadioNativeSampler(SamplerHost host, SamplerConfig config)
    : host_(host), config_(config) {
    enabled_ = config_.duration_ms > 0 && config_.max_samples > 0 &&
               host_.native_exists != nullptr &&
               host_.get_music_playtime != nullptr && host_.station_hash != nullptr &&
               host_.game_state != nullptr && host_.monotonic_ms != nullptr &&
               host_.trigger_edge != nullptr && host_.stop_edge != nullptr;
}

std::string RadioNativeSampler::stop_reason() const {
    return stop_reason_;
}

std::string RadioNativeSampler::sample() {
    if (!enabled_) {
        return {};
    }
    const std::uint64_t now = host_.monotonic_ms(host_.context);
    if (!running_) {
        if (trigger_count_ >= config_.max_triggers || !host_.trigger_edge(host_.context)) {
            return {};
        }
        ++trigger_count_;
        running_ = true;
        stop_logged_for_run_ = false;
        stop_reason_.clear();
        native_exists_checked_ = false;
        native_exists_ = false;
        run_sample_count_ = 0;
        has_sampled_ = false;
        run_started_ms_ = now;
        last_sample_ms_ = 0;
        return "event=radio_native_sampler_trigger trigger=" + std::to_string(trigger_count_) +
               " host_monotonic_ms=" + std::to_string(now) +
               " duration_ms=" + std::to_string(config_.duration_ms) +
               " max_samples=" + std::to_string(config_.max_samples) +
               " interval_ms=" + std::to_string(config_.sample_interval_ms) +
               " reason=triggered";
    }
    if (host_.stop_edge(host_.context)) {
        return stop();
    }
    if (config_.duration_ms != 0 && now >= run_started_ms_ &&
        now - run_started_ms_ >= config_.duration_ms) {
        running_ = false;
        stop_reason_ = "duration_limit";
        return "event=radio_native_sampler_stop reason=duration_limit" +
               std::string(" sample_sequence=") + std::to_string(sample_count_) +
               " host_monotonic_ms=" + std::to_string(now);
    }
    if (has_sampled_ && config_.sample_interval_ms != 0 &&
        now >= last_sample_ms_ && now - last_sample_ms_ < config_.sample_interval_ms) {
        return {};
    }
    if (!native_exists_checked_) {
        native_exists_checked_ = true;
        native_exists_ = host_.native_exists(kGetMusicPlaytimeNativeId, host_.context) != 0;
        if (!native_exists_) {
            running_ = false;
            stop_reason_ = "native_missing";
            SamplerSample line;
            line.sample_sequence = ++sample_count_;
            ++run_sample_count_;
            line.host_monotonic_ms = now;
            line.station_hash = host_.station_hash(host_.context);
            line.get_music_playtime_exists = false;
            std::string text = format_sampler_line(line);
            text += " reason=native_missing";
            has_sampled_ = true;
            last_sample_ms_ = now;
            stop_logged_for_run_ = true;
            return text;
        }
    }
    if (run_sample_count_ >= config_.max_samples) {
        running_ = false;
        stop_reason_ = "sample_limit";
        return {};
    }
    SamplerSample current;
    current.sample_sequence = ++sample_count_;
    ++run_sample_count_;
    current.host_monotonic_ms = now;
    current.station_hash = host_.station_hash(host_.context);
    current.game_state = host_.game_state(&current.game_state_known, host_.context);
    current.get_music_playtime_exists = true;
    current.get_music_playtime_called = true;
    current.get_music_playtime_raw = host_.get_music_playtime(host_.context);
    has_sampled_ = true;
    last_sample_ms_ = now;
    std::string text = format_sampler_line(current);
    if (run_sample_count_ >= config_.max_samples) {
        running_ = false;
        stop_reason_ = "sample_limit";
        text += " reason=sample_limit";
        stop_logged_for_run_ = true;
    }
    return text;
}

std::string RadioNativeSampler::stop() {
    if (!running_ || stop_logged_for_run_) {
        return {};
    }
    running_ = false;
    stop_logged_for_run_ = true;
    stop_reason_ = "stopped";
    return "event=radio_native_sampler_stop reason=stopped" +
           std::string(" sample_sequence=") + std::to_string(sample_count_) +
           " host_monotonic_ms=" + std::to_string(host_.monotonic_ms(host_.context));
}

}  // namespace leonidaradio::radio
