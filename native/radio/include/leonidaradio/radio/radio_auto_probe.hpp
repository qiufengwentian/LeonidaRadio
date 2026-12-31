#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace leonidaradio::radio {

using AutoProbeWatcherFn = void (*)(std::uint64_t id, const std::uint64_t* args, int argc,
                                    const std::uint64_t* ret);
using AutoProbeNativeBool = std::int32_t;
using NativeWatchExportFn = AutoProbeNativeBool (*)(std::uint64_t id,
                                                    AutoProbeWatcherFn watcher);
using NativeInitFn = void (*)(std::uint64_t id);
using NativePush64Fn = void (*)(std::uint64_t cell);
using NativeCallFn = std::uint64_t* (*)();

inline constexpr std::uint32_t kAutoProbeStateLoading = 1u;
inline constexpr std::uint32_t kAutoProbeStateFadedOut = 2u;
inline constexpr std::uint32_t kAutoProbeStateFading = 4u;
inline constexpr std::uint32_t kAutoProbeStateMap = 8u;
inline constexpr std::uint32_t kAutoProbeStatePauseMenu = 16u;
inline constexpr std::uint32_t kAutoProbeStatePaused = 32u;
inline constexpr std::uint32_t kAutoProbeStateSwitching = 64u;
inline constexpr std::uint32_t kAutoProbeStateCutscene = 128u;
inline constexpr std::uint32_t kAutoProbeStateDead = 256u;
inline constexpr std::uint32_t kAutoProbeStateShopMenu = 512u;
inline constexpr std::uint32_t kAutoProbeStatePhone = 1024u;
inline constexpr std::uint32_t kAutoProbeStateMenu = 2048u;
inline constexpr std::uint32_t kAutoProbeStateNotReady = 0x80000000u;

inline constexpr std::uint32_t kAutoProbeKnownBlocking =
    kAutoProbeStateLoading | kAutoProbeStateFadedOut | kAutoProbeStateFading |
    kAutoProbeStateMap | kAutoProbeStatePauseMenu | kAutoProbeStatePaused |
    kAutoProbeStateSwitching | kAutoProbeStateCutscene | kAutoProbeStateDead |
    kAutoProbeStateShopMenu | kAutoProbeStateNotReady;

inline constexpr std::size_t kAutoProbeMaxArgCells = 4;
inline constexpr std::size_t kAutoProbeMaxLogLineBytes = 512;
inline constexpr std::uint32_t kAutoProbeReadyTimeoutMs = 30000;
inline constexpr std::uint32_t kAutoProbeActiveDurationMs = 600000;
inline constexpr std::uint32_t kAutoProbeTotalDurationMs = 1800000;
inline constexpr std::uint32_t kAutoProbeStatusIntervalMs = 1000;
inline constexpr std::size_t kAutoProbeSessionLines = 3500;
inline constexpr std::size_t kAutoProbeSessionMaxBytes = 700u * 1024u;
inline constexpr std::size_t kAutoProbeQueueCapacity = 128;
inline constexpr std::size_t kAutoProbeMaxEventsPerTick = 32;
inline constexpr std::uint64_t kAutoProbeNativeTrackHash = 0x82C12348BE8EF532ull;
inline constexpr std::uint64_t kAutoProbeNativePlayTime = 0xC5B48E0FBDE625BFull;
inline constexpr std::uint64_t kAutoProbeNativeDuration = 0xBD161DCEA2827A85ull;
inline constexpr std::uint64_t kAutoProbeNativePlayerPedId = 0x6471F11FF69D8A77ull;
inline constexpr std::uint64_t kAutoProbeNativeVehiclePedIsUsing = 0xE5D157829F6B52FEull;
inline constexpr std::size_t kAutoProbeEntityCells = 2;
inline constexpr std::size_t kAutoProbeEntityMaxArgCells = 3;
inline constexpr std::size_t kAutoProbeEntityMaxRetCells = 2;
inline constexpr std::uint64_t kAutoProbeVehicleWatchStaleMs = 5000;

struct AutoProbeCandidate {
    std::uint64_t id = 0;
    const char* name = "";
    int known_return_cells = 0;
    int max_arg_cells = 0;
};

inline constexpr std::array<AutoProbeCandidate, 12> kAutoProbeCandidates{{
    {0xCCF4C8D984F88D22ull, "VI_TURN_OFF_PLAYER_RADIO", 0, 1},
    {0x5F757FE3CEA9DC72ull, "VI_TURN_ON_PLAYER_RADIO", 1, 1},
    {0xE762788D92177600ull, "VI_TURN_OFF_ENTITY_RADIO", 1, 2},
    {0x31B01D2DA84EFE7Bull, "VI_TURN_ON_ENTITY_RADIO", 1, 2},
    {0xBB4785FF35F169D8ull, "VI_CHANGE_ENTITY_RADIO_STATION", 1, 4},
    {0x82C12348BE8EF532ull, "VI_GET_RADIO_STATION_CURRENT_TRACK", 1, 1},
    {0x383462BD52AD0E50ull, "VI_GET_ENTITY_RADIO_STATION", 1, 1},
    {0xB5DEB19A5EAE58C6ull, "IS_RADIO_RETUNING", 1, 0},
    {0x4561E0BA4D1CE9CAull, "VI_GET_ENTITY_RADIO_TRACK_ARTIST", 1, 1},
    {0x2698153DBC2B0B9Aull, "VI_GET_ENTITY_RADIO_TRACK_TITLE", 1, 1},
    {0xB01105C17BA003C5ull, "AUDIO_IS_MUSIC_PLAYING", 1, 0},
    {0x2D6C7D8A73506B74ull, "VI_IS_ENTITY_RADIO_ON", 1, 2},
}};

struct AutoProbeWatchEvent {
    std::uint64_t id = 0;
    std::uint64_t host_monotonic_ms = 0;
    std::array<std::uint64_t, kAutoProbeMaxArgCells> args{};
    int argc = 0;
    std::array<std::uint64_t, kAutoProbeEntityMaxRetCells> ret{};
    int retc = 0;
    bool watcher_fired = false;
};

struct AutoProbeHost {
    bool (*native_exists)(std::uint64_t id, void* context) = nullptr;
    NativeWatchExportFn native_watch = nullptr;
    NativeInitFn native_init = nullptr;
    NativePush64Fn native_push64 = nullptr;
    NativeCallFn native_call = nullptr;
    std::uint32_t (*station_hash)(void* context) = nullptr;
    std::uint32_t (*game_state)(std::uint32_t* known, void* context) = nullptr;
    std::uint64_t (*monotonic_ms)(void* context) = nullptr;
    std::size_t (*log_bytes)(void* context) = nullptr;
    bool (*emit_line)(const char* line, std::size_t length, void* context) = nullptr;
    void* context = nullptr;
};

struct AutoProbeDisplayState {
    std::uint64_t revision = 0;
    bool active = false;
    bool show_caption = false;
    std::uint32_t station_hash = 0;
    std::uint32_t track_hash = 0;
    float play_time = 0.0f;
    float duration = 0.0f;
    bool candidate_time_valid = false;
    double candidate_elapsed_seconds = 0.0;
    std::string title;
    std::string translated_text;
    std::string source_text;
    std::string status;
};

struct AutoProbeConfig {
    std::uint32_t ready_timeout_ms = kAutoProbeReadyTimeoutMs;
    std::uint32_t active_duration_ms = kAutoProbeActiveDurationMs;
    std::uint32_t total_duration_ms = kAutoProbeTotalDurationMs;
    std::uint32_t status_interval_ms = kAutoProbeStatusIntervalMs;
    std::size_t session_max_lines = kAutoProbeSessionLines;
    std::size_t session_max_bytes = kAutoProbeSessionMaxBytes;
    void (*display_state)(const void* state, void* context) = nullptr;
    void* display_context = nullptr;
};

struct AutoProbeCounters {
    std::atomic<std::uint64_t> observations{0};
    std::atomic<std::uint64_t> recorded{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> lines{0};
    std::atomic<std::uint64_t> file_bytes{0};
    std::atomic<std::uint64_t> mod_log_accepted{0};
    std::atomic<std::uint64_t> mod_log_refused{0};
    std::array<std::atomic<std::uint64_t>, kAutoProbeCandidates.size()> hits{};

    AutoProbeCounters() {
        for (auto& hit : hits) {
            hit.store(0, std::memory_order_relaxed);
        }
    }
};

struct AutoProbeEntityCandidate {
    std::uint64_t id = 0;
    const char* name = "";
    int known_arg_cells = 0;
    int known_return_cells = 0;
};

inline constexpr std::array<AutoProbeEntityCandidate, 1> kAutoProbeEntityCandidates{{
    {kAutoProbeNativeVehiclePedIsUsing, "GET_VEHICLE_PED_IS_USING", 3, 2},
}};

struct AutoProbePlayerPedSample {
    bool valid = false;
    std::uint64_t host_monotonic_ms = 0;
    std::array<std::uint64_t, kAutoProbeEntityCells> cells{};
    const char* status = "unknown";
};

struct AutoProbeVehicleWatchSample {
    bool valid = false;
    std::uint64_t host_monotonic_ms = 0;
    std::array<std::uint64_t, kAutoProbeEntityCells> ped{};
    std::array<std::uint64_t, kAutoProbeEntityCells> vehicle{};
    std::uint64_t boolean_arg = 0;
    const char* status = "unknown";
};

struct AutoProbeRadioTargetSample {
    bool valid = false;
    std::uint64_t host_monotonic_ms = 0;
    std::array<std::uint64_t, kAutoProbeEntityCells> entity{};
    const char* status = "unknown";
};

[[nodiscard]] std::string format_auto_probe_ready(const AutoProbeConfig& config);
[[nodiscard]] std::string format_auto_probe_active_query(std::uint64_t host_monotonic_ms,
                                                         std::uint32_t status_state,
                                                         std::uint32_t status_known,
                                                         std::uint32_t station_hash,
                                                         const char* query_status,
                                                         bool track_available,
                                                         std::uint32_t track_hash,
                                                         bool play_time_available,
                                                         std::uint32_t play_time_bits,
                                                         bool duration_available,
                                                         std::uint32_t duration_bits);
[[nodiscard]] std::string format_auto_probe_watch(std::size_t index,
                                                  const AutoProbeCandidate& candidate,
                                                  bool registered);
[[nodiscard]] std::string format_auto_probe_summary(const AutoProbeCounters& counters,
                                                    std::uint64_t host_monotonic_ms,
                                                    std::uint32_t reason_code,
                                                    std::uint32_t status_state,
                                                    std::uint32_t status_known);
[[nodiscard]] std::string format_auto_probe_event(const AutoProbeWatchEvent& event,
                                                  std::uint64_t seq,
                                                  std::uint32_t station_hash,
                                                  std::uint32_t game_state,
                                                  std::uint32_t game_state_known);
[[nodiscard]] std::string format_auto_probe_entity_registration(
    std::size_t index, const AutoProbeEntityCandidate& candidate, bool registered);
[[nodiscard]] std::string format_auto_probe_entity_watch(const AutoProbeWatchEvent& event,
                                                         std::uint64_t seq);
[[nodiscard]] std::string format_auto_probe_entity_compare(
    const AutoProbePlayerPedSample& ped_sample,
    const AutoProbeVehicleWatchSample& vehicle_sample,
    const AutoProbeRadioTargetSample& radio_sample,
    std::uint64_t now);

class RadioAutoProbe {
public:
    RadioAutoProbe(AutoProbeHost host, AutoProbeConfig config, AutoProbeCounters& counters);
    ~RadioAutoProbe();

    [[nodiscard]] bool watch_native(std::uint64_t id, AutoProbeWatcherFn watcher);

    void on_watch(std::size_t index, std::uint64_t id, const std::uint64_t* args, int argc,
                  const std::uint64_t* ret, int retc);
    void tick();
    void stop();

private:
    enum class Phase { kWaitingForReady, kActive, kStopped };

    struct GetterCacheEntry {
        bool valid = false;
        std::uint64_t id = 0;
        std::array<std::uint64_t, kAutoProbeEntityMaxRetCells> ret{};
        int retc = 0;
        std::array<std::uint64_t, kAutoProbeMaxArgCells> args{};
        int argc = 0;
    };

    [[nodiscard]] std::size_t event_byte_limit() const noexcept;
    [[nodiscard]] std::size_t event_line_limit() const noexcept;
    bool emit(const std::string& line, bool reserve_for_summary);
    bool is_duplicate_getter(const AutoProbeWatchEvent& event);
    bool flush_events(std::uint64_t now);
    void consume_entity_samples(const AutoProbeWatchEvent& event, std::uint64_t now);
    void emit_active_query(std::uint64_t now);
    void query_player_ped(std::uint64_t now);
    void emit_entity_compare(std::uint64_t now);
    void publish_display_state();
    void discard_pending();
    void finish(std::uint32_t reason_code, std::uint64_t now);

    AutoProbeHost host_;
    AutoProbeConfig config_;
    AutoProbeCounters& counters_;
    std::atomic<bool> active_{false};
    Phase phase_ = Phase::kWaitingForReady;
    std::uint64_t ready_started_ms_ = 0;
    std::uint64_t active_started_ms_ = 0;
    std::uint64_t total_started_ms_ = 0;
    std::uint64_t last_status_ms_ = 0;
    std::uint32_t last_state_ = 0;
    std::uint32_t last_known_ = 0;
    std::uint32_t finish_reason_code_ = 0;
    bool event_budget_exhausted_ = false;
    std::uint64_t display_revision_ = 0;
    const char* last_active_query_status_ = nullptr;
    bool last_track_available_ = false;
    bool last_play_time_available_ = false;
    bool last_duration_available_ = false;
    std::uint32_t last_track_hash_ = 0;
    float last_play_time_ = 0.0f;
    float last_duration_ = 0.0f;
    std::uint64_t last_radio_on_result_ = 1;
    bool last_radio_on_seen_ = false;
    AutoProbePlayerPedSample player_ped_sample_;
    AutoProbeVehicleWatchSample vehicle_sample_;
    AutoProbeRadioTargetSample radio_sample_;
    std::atomic_flag queue_lock_ = ATOMIC_FLAG_INIT;
    std::array<AutoProbeWatchEvent, kAutoProbeQueueCapacity> queue_{};
    std::size_t queue_head_ = 0;
    std::size_t queue_tail_ = 0;
    std::size_t queue_size_ = 0;
    static constexpr std::size_t kGetterCacheCapacity = kAutoProbeQueueCapacity;
    std::array<GetterCacheEntry, kGetterCacheCapacity> getter_cache_{};
    std::size_t getter_cache_next_ = 0;
};

}  // namespace leonidaradio::radio
