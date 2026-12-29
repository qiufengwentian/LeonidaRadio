#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace leonidaradio::radio {

// 0x3BEBAF84185F2DC2: AUDIO::GET_MUSIC_PLAYTIME() from ViceHook v0.37.0
// sdk/inc/natives.h (corroborated, not checked in game).
inline constexpr std::uint64_t kGetMusicPlaytimeNativeId = 0x3BEBAF84185F2DC2ull;
inline constexpr std::size_t kMaxSamplerLogLineBytes = 512;

[[nodiscard]] bool sampler_trigger_pressed(std::uint32_t key, std::uint16_t repeats,
                                           bool was_down_before, bool is_up_now,
                                           bool modifiers_held) noexcept;
[[nodiscard]] bool sampler_stop_pressed(std::uint32_t key, std::uint16_t repeats,
                                        bool was_down_before, bool is_up_now,
                                        bool modifiers_held) noexcept;
[[nodiscard]] bool sampler_log_line_fits(std::size_t byte_count) noexcept;

struct SamplerHost {
    bool (*native_exists)(std::uint64_t id, void* context) = nullptr;
    std::int32_t (*get_music_playtime)(void* context) = nullptr;
    std::uint32_t (*station_hash)(void* context) = nullptr;
    std::uint32_t (*game_state)(std::uint32_t* known, void* context) = nullptr;
    std::uint64_t (*monotonic_ms)(void* context) = nullptr;
    bool (*trigger_edge)(void* context) = nullptr;
    bool (*stop_edge)(void* context) = nullptr;
    void* context = nullptr;
};

struct SamplerConfig {
    std::uint32_t duration_ms = 30000;
    std::uint32_t max_samples = 60;
    std::uint32_t sample_interval_ms = 500;
    std::uint32_t max_triggers = 3;
};

struct SamplerSample {
    std::uint64_t sample_sequence = 0;
    std::uint64_t host_monotonic_ms = 0;
    std::uint32_t station_hash = 0;
    std::uint32_t game_state = 0;
    std::uint32_t game_state_known = 0;
    bool get_music_playtime_exists = false;
    std::int32_t get_music_playtime_raw = 0;
    bool get_music_playtime_called = false;
};

std::string format_sampler_line(const SamplerSample& sample);

class RadioNativeSampler {
public:
    RadioNativeSampler(SamplerHost host, SamplerConfig config);

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool running() const noexcept { return running_; }
    // Cumulative across triggered runs. Each run has its own max_samples budget.
    [[nodiscard]] std::uint32_t sample_count() const noexcept { return sample_count_; }
    [[nodiscard]] std::uint32_t trigger_count() const noexcept { return trigger_count_; }
    [[nodiscard]] std::string stop_reason() const;

    // Returns an empty string until an explicit trigger edge. Each run is
    // bounded by duration_ms and max_samples; a missing native emits one
    // existence line and stops that run.
    [[nodiscard]] std::string sample();

    // Ends sampling and returns at most one bounded stop line per run.
    [[nodiscard]] std::string stop();

private:
    SamplerHost host_;
    SamplerConfig config_;
    bool enabled_ = false;
    bool running_ = false;
    bool native_exists_checked_ = false;
    bool native_exists_ = false;
    bool stop_logged_for_run_ = false;
    std::uint32_t sample_count_ = 0;
    std::uint32_t run_sample_count_ = 0;
    std::uint32_t trigger_count_ = 0;
    bool has_sampled_ = false;
    std::uint64_t run_started_ms_ = 0;
    std::uint64_t last_sample_ms_ = 0;
    std::string stop_reason_;
};

}  // namespace leonidaradio::radio
