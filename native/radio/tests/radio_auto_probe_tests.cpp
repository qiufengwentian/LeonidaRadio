#include "leonidaradio/radio/radio_auto_probe.hpp"
#include "radio_auto_probe_caption_preview.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "main.h"
#include "types.h"

using namespace leonidaradio::radio;

static_assert(std::is_same_v<NativeWatcher, AutoProbeWatcherFn>);
static_assert(std::is_same_v<decltype(&nativeWatch), NativeWatchExportFn>);
static_assert(std::is_same_v<BOOL, AutoProbeNativeBool>);
static_assert(sizeof(Entity) == kAutoProbeEntityCells * sizeof(std::uint64_t));

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

struct FakeHost {
    std::uint64_t now_ms = 1000;
    std::uint32_t station = 0x1234u;
    std::uint32_t state = 0;
    std::uint32_t known = 0;
    std::size_t written_bytes = 0;
    std::size_t file_limit = kAutoProbeSessionMaxBytes;
    std::size_t line_limit = kAutoProbeSessionLines;
    bool stop_on_registration = false;
    bool accept_mod_log = true;
    std::vector<std::string> lines;
    std::vector<std::uint64_t> watched_ids;
    std::vector<AutoProbeWatcherFn> callbacks;
    std::vector<std::uint64_t> exists_ids;
    std::vector<std::uint64_t> native_init_ids;
    std::vector<std::uint64_t> native_push_cells;
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> native_results;
    std::uint64_t last_native_init_id = 0;
    std::vector<std::uint64_t> null_native_ids;
    std::size_t native_call_count = 0;
    std::vector<std::uint64_t> missing_native_ids;
    bool native_calls_only_on_tick = true;
    bool in_tick = false;
};

FakeHost* g_registration_host = nullptr;

AutoProbeNativeBool fake_native_watch_export(std::uint64_t id,
                                             AutoProbeWatcherFn callback) {
    FakeHost* host = g_registration_host;
    if (host == nullptr || callback == nullptr) {
        return 0;
    }
    host->watched_ids.push_back(id);
    host->callbacks.push_back(callback);
    return host->stop_on_registration ? 0 : 1;
}

static_assert(std::is_same_v<decltype(&fake_native_watch_export), NativeWatchExportFn>);

bool fake_native_exists(std::uint64_t id, void* context) {
    auto* host = static_cast<FakeHost*>(context);
    if (host != nullptr) {
        host->exists_ids.push_back(id);
        for (std::uint64_t missing : host->missing_native_ids) {
            if (missing == id) {
                return false;
            }
        }
    }
    return true;
}

void fake_native_init(std::uint64_t id) {
    if (g_registration_host != nullptr) {
        g_registration_host->native_init_ids.push_back(id);
        g_registration_host->last_native_init_id = id;
    }
}

void fake_native_push64(std::uint64_t cell) {
    if (g_registration_host != nullptr) {
        g_registration_host->native_push_cells.push_back(cell);
    }
}

std::uint64_t* fake_native_call() {
    auto* host = g_registration_host;
    if (host == nullptr) {
        return nullptr;
    }
    host->native_call_count++;
    if (!host->in_tick) {
        host->native_calls_only_on_tick = false;
    }
    for (std::uint64_t id : host->null_native_ids) {
        if (id == host->last_native_init_id) {
            return nullptr;
        }
    }
    const auto result = host->native_results.find(host->last_native_init_id);
    if (result == host->native_results.end() || result->second.empty()) {
        return nullptr;
    }
    return result->second.data();
}

static_assert(std::is_same_v<decltype(&nativeInit), NativeInitFn>);
static_assert(std::is_same_v<decltype(&nativePush64), NativePush64Fn>);
static_assert(std::is_same_v<decltype(&nativeCall), NativeCallFn>);

std::uint32_t fake_station(void* context) {
    return static_cast<FakeHost*>(context)->station;
}

std::uint32_t fake_game_state(std::uint32_t* known, void* context) {
    auto* host = static_cast<FakeHost*>(context);
    if (known != nullptr) {
        *known = host->known;
    }
    return host->state;
}

std::uint64_t fake_now(void* context) {
    return static_cast<FakeHost*>(context)->now_ms;
}

bool fake_emit(const char* line, std::size_t length, void* context) {
    auto* host = static_cast<FakeHost*>(context);
    const std::size_t needed = length + 1;
    if (!host->accept_mod_log || host->lines.size() >= host->line_limit ||
        host->written_bytes + needed > host->file_limit) {
        return false;
    }
    host->lines.emplace_back(line, length);
    host->written_bytes += needed;
    return true;
}

AutoProbeHost host_api(FakeHost& fake) {
    g_registration_host = &fake;
    AutoProbeHost host;
    host.native_exists = fake_native_exists;
    host.native_watch = &fake_native_watch_export;
    host.native_init = &fake_native_init;
    host.native_push64 = &fake_native_push64;
    host.native_call = &fake_native_call;
    host.station_hash = fake_station;
    host.game_state = fake_game_state;
    host.monotonic_ms = fake_now;
    host.emit_line = fake_emit;
    host.context = &fake;
    return host;
}

void set_native_call_results(FakeHost& fake, std::uint32_t station,
                             std::uint32_t track_hash,
                             std::uint32_t play_time_bits,
                             std::uint32_t duration_bits) {
    fake.native_results[kAutoProbeNativeTrackHash] = {track_hash};
    fake.native_results[kAutoProbeNativePlayTime] = {play_time_bits};
    fake.native_results[kAutoProbeNativeDuration] = {duration_bits};
    fake.native_results[kAutoProbeNativePlayerPedId] = {0, 0};
    fake.null_native_ids.clear();
    fake.station = station;
}

void set_player_ped_result(FakeHost& fake, std::uint64_t high, std::uint64_t low) {
    fake.native_results[kAutoProbeNativePlayerPedId] = {high, low};
}

std::string active_query_line(const FakeHost& fake) {
    for (auto it = fake.lines.rbegin(); it != fake.lines.rend(); ++it) {
        if (it->find("event=radio_auto_probe_active_query") != std::string::npos) {
            return *it;
        }
    }
    return {};
}

std::string active_query_line(const FakeHost& fake, const char* needle) {
    for (auto it = fake.lines.rbegin(); it != fake.lines.rend(); ++it) {
        if (it->find("event=radio_auto_probe_active_query") != std::string::npos &&
            it->find(needle) != std::string::npos) {
            return *it;
        }
    }
    return {};
}

std::string active_query_with_status(const FakeHost& fake, const char* needle) {
    return active_query_line(fake, needle);
}

std::string entity_compare_line(const FakeHost& fake) {
    for (auto it = fake.lines.rbegin(); it != fake.lines.rend(); ++it) {
        if (it->find("event=radio_auto_probe_entity_compare") != std::string::npos) {
            return *it;
        }
    }
    return {};
}

std::string last_summary_line(const FakeHost& fake) {
    for (auto it = fake.lines.rbegin(); it != fake.lines.rend(); ++it) {
        if (it->find("event=radio_auto_probe_summary") != std::string::npos) {
            return *it;
        }
    }
    return {};
}

const AutoProbeCandidate& candidate(std::size_t index) {
    return kAutoProbeCandidates[index];
}

AutoProbeConfig fast_config() {
    AutoProbeConfig config;
    config.ready_timeout_ms = 3000;
    config.active_duration_ms = 10000;
    config.total_duration_ms = 20000;
    config.status_interval_ms = 5000;
    config.session_max_bytes = 4000;
    config.session_max_lines = 40;
    return config;
}

AutoProbeConfig roomy_config() {
    AutoProbeConfig config = fast_config();
    config.session_max_bytes = 128u * 1024u;
    config.session_max_lines = 600;
    return config;
}

void mark_ready(FakeHost& fake) {
    fake.known = kAutoProbeStateNotReady;
    fake.state = 0;
}

void start_active(FakeHost& fake, RadioAutoProbe& probe, std::uint64_t now_ms = 2000) {
    fake.now_ms = now_ms;
    mark_ready(fake);
    probe.tick();
}

struct DisplayCapture {
    int calls = 0;
    AutoProbeCaptionPreviewState last;
};

void capture_display_state(const void* state, void* context) {
    auto* capture = static_cast<DisplayCapture*>(context);
    if (state == nullptr || capture == nullptr) {
        return;
    }
    ++capture->calls;
    capture->last = *static_cast<const AutoProbeCaptionPreviewState*>(state);
}

std::uint32_t float_bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

void apply_bound_entity_chain(FakeHost& fake, RadioAutoProbe& probe, std::uint64_t now_ms,
                              std::uint64_t radio_on_result = 1) {
    constexpr std::uint64_t kPedA = 0xCD1D4C0A6B0982A5ull;
    constexpr std::uint64_t kPedB = 0x200036B35A368ull;
    constexpr std::uint64_t kVehicleA = 0xCD1D4C0A6B0982A5ull;
    constexpr std::uint64_t kVehicleB = 0x2006B6B35A36Bull;
    set_player_ped_result(fake, kPedA, kPedB);
    const std::uint64_t vehicle_args[3] = {kPedA, kPedB, 0};
    const std::uint64_t vehicle_ret[2] = {kVehicleA, kVehicleB};
    const std::uint64_t radio_args[3] = {kVehicleA, kVehicleB, 0};
    const std::uint64_t radio_ret[1] = {radio_on_result};
    fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                vehicle_args, 3, vehicle_ret);
    fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
    fake.now_ms = now_ms;
    fake.in_tick = true;
    probe.tick();
    fake.in_tick = false;
}

bool has_line(const FakeHost& fake, const char* needle) {
    for (const auto& line : fake.lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool has_watch_event(const FakeHost& fake, const char* name, const char* extra = nullptr) {
    for (const auto& line : fake.lines) {
        if (line.find("event=radio_auto_probe_watch seq=") != std::string::npos &&
            line.find(name) != std::string::npos &&
            (extra == nullptr || line.find(extra) != std::string::npos)) {
            return true;
        }
    }
    return false;
}

std::size_t count_lines(const FakeHost& fake, const char* needle) {
    std::size_t count = 0;
    for (const auto& line : fake.lines) {
        if (line.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

std::size_t count_watch_events(const FakeHost& fake) {
    return count_lines(fake, "event=radio_auto_probe_watch seq=");
}

std::size_t count_entity_watch_events(const FakeHost& fake) {
    return count_lines(fake, "event=radio_auto_probe_entity_watch seq=");
}

void test_stable_getter_suppression_keeps_default_session_alive() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);

    std::uint64_t args[1] = {42};
    std::uint64_t ret[1] = {100};
    for (int sample = 0; sample < 75000; ++sample) {
        probe.on_watch(6, candidate(6).id, args, 1, ret, 1);
        probe.tick();
    }
    expect(counters.observations.load() == 75000 &&
               counters.recorded.load() == 1 &&
               counters.dropped.load() == 74999 &&
               count_watch_events(fake) == 1,
           "stable getter observations are compressed to one recorded value");

    ret[0] = 200;
    probe.on_watch(6, candidate(6).id, args, 1, ret, 1);
    probe.tick();

    fake.now_ms = 32000;
    probe.tick();
    expect(has_line(fake, "event=radio_auto_probe_summary reason=periodic"),
           "periodic summary continues with no getter callback");

    ret[0] = 100;
    probe.on_watch(6, candidate(6).id, args, 1, ret, 1);
    probe.tick();
    args[0] = 99;
    probe.on_watch(6, candidate(6).id, args, 1, ret, 1);
    probe.tick();
    expect(count_watch_events(fake) == 4,
           "changed, restored, and different-entity getter values each record");

    fake.now_ms = 602000;
    probe.tick();
    expect(counters.observations.load() == 75003 &&
               counters.recorded.load() == 4 &&
               counters.dropped.load() == 74999,
           "stable getter suppression preserves exact observation accounting");
    expect(has_line(fake, "event=radio_auto_probe_summary reason=active_time_limit") &&
               !has_line(fake, "reason=file_limit"),
           "default active session ends at ten minutes without exhausting detail budget");
}

void test_command_duplicates_keep_every_observation() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    start_active(fake, probe);

    const std::uint64_t args[2] = {42, 99};
    const std::uint64_t ret[1] = {7};
    for (std::size_t index = 0; index < 5; ++index) {
        for (int repeat = 0; repeat < 2; ++repeat) {
            probe.on_watch(index, candidate(index).id, args, 2, ret, 1);
            probe.tick();
        }
    }

    expect(counters.observations.load() == 10 &&
               counters.recorded.load() == 10 &&
               counters.dropped.load() == 0 &&
               count_watch_events(fake) == 10,
           "command duplicates are recorded every time without getter suppression");

    for (std::size_t index = 5; index < kAutoProbeCandidates.size(); ++index) {
        probe.on_watch(index, candidate(index).id, args, 2, ret, 1);
        probe.on_watch(index, candidate(index).id, args, 2, ret, 1);
        probe.tick();
    }
    expect(counters.observations.load() == 24 &&
               counters.recorded.load() == 17 &&
               counters.dropped.load() == 7 &&
               count_watch_events(fake) == 17,
           "every getter candidate suppresses its first stable repeat");
}

void test_real_four_argument_native_watch_adapter() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    start_active(fake, probe);

    expect(fake.watched_ids.size() == kAutoProbeCandidates.size() + 1 &&
               fake.callbacks.size() == kAutoProbeCandidates.size() + 1,
           "the two-argument nativeWatch registration stores every four-argument callback");
    const std::uint64_t args[2] = {42, 99};
    const std::uint64_t ret[2] = {7, 9};
    for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
        expect(fake.watched_ids[index] == candidate(index).id,
               "the real nativeWatch export receives exact candidate ids");
        fake.callbacks[index](candidate(index).id, args, 2, ret);
    }
    fake.now_ms = 2500;
    probe.tick();

    expect(counters.observations.load() == kAutoProbeCandidates.size() &&
               counters.hits[0].load() == 1 && counters.hits[11].load() == 1,
           "four-argument host callbacks reach every candidate without a context cast");
    expect(has_watch_event(fake, "name=VI_TURN_OFF_PLAYER_RADIO", "retc=0") &&
               has_watch_event(fake, "name=VI_IS_ENTITY_RADIO_ON", "ret=7 retc=1") &&
               !has_line(fake, "ret1=9"),
           "the real adapter preserves old one-cell retc while a second return cell is present in memory");
}

void test_auto_start_only_after_ready_and_registers_every_candidate() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    probe.tick();
    expect(fake.watched_ids.empty() && !has_line(fake, "event=radio_auto_probe_ready"),
           "unknown game state does not start sampling");

    fake.now_ms = 1500;
    fake.known = kAutoProbeStateNotReady;
    fake.state = kAutoProbeStateNotReady;
    probe.tick();
    expect(fake.watched_ids.empty(),
           "known NOT_READY active does not start the automatic session");

    fake.now_ms = 2000;
    mark_ready(fake);
    probe.tick();
    expect(fake.watched_ids.size() == kAutoProbeCandidates.size() + 1 &&
               has_line(fake, "event=radio_auto_probe_ready"),
           "known NOT_READY off starts and registers every candidate");

    for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
        expect(fake.watched_ids[index] == candidate(index).id,
               "candidate ids are registered from the exact SDK table");
        const std::string index_field = "index=" + std::to_string(index);
        const std::string name_field = std::string("name=") + candidate(index).name;
        bool found = false;
        for (const auto& line : fake.lines) {
            if (line.find("event=radio_auto_probe_watch") != std::string::npos &&
                line.find(index_field) != std::string::npos &&
                line.find(name_field) != std::string::npos &&
                line.find("registered=yes") != std::string::npos) {
                found = true;
                break;
            }
        }
        expect(found, "each candidate registration has its own explicit log line");
    }
}

void test_ready_timeout_starts_bounded_session_and_logs_status() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    probe.tick();
    fake.now_ms = 4001;
    probe.tick();
    expect(has_line(fake, "reason=ready_timeout") &&
               has_line(fake, "degraded=ready_timeout") &&
               fake.watched_ids.size() == kAutoProbeCandidates.size() + 1,
           "ready timeout starts the session with degraded explicit reason");

    fake.now_ms = 4002;
    probe.on_watch(0, candidate(0).id, nullptr, 0, nullptr, 0);
    fake.now_ms = 9003;
    probe.tick();
    expect(has_line(fake, "event=radio_auto_probe_summary reason=periodic"),
           "periodic summary reports cumulative hits");
    expect(has_line(fake, " h=1,0,"),
           "summary includes zero and nonzero candidate hit counts in table order");
    fake.now_ms = 14002;
    probe.tick();
    expect(has_line(fake, "reason=active_time_limit"),
           "active duration ends the session after ten minutes of active time");
}

void test_known_and_state_bits_are_interpreted_separately() {
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), fast_config(), counters);
        fake.now_ms = 2000;
        fake.known = kAutoProbeStateLoading | kAutoProbeStateNotReady;
        fake.state = kAutoProbeStateLoading;
        probe.tick();
        expect(fake.watched_ids.empty(),
               "known LOADING with state LOADING blocks automatic start");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), fast_config(), counters);
        fake.now_ms = 2000;
        fake.known = 0;
        fake.state = 0;
        probe.tick();
        expect(fake.watched_ids.empty(),
               "known=0 means no observable ready state");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), fast_config(), counters);
        fake.now_ms = 2000;
        fake.known = kAutoProbeStatePaused;
        fake.state = 0;
        probe.tick();
        expect(fake.watched_ids.size() == kAutoProbeCandidates.size() + 1,
               "known blocking bit off is ready to observe");
    }
}

void test_void_candidate_never_reads_ret_and_copies_bounded_scalars() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), fast_config(), counters);
    start_active(fake, probe);

    const std::uint64_t args[6] = {11, 22, 33, 44, 55, 66};
    const std::uint64_t ret[2] = {0xDEADBEEFull, 0xCAFEBABEull};
    probe.on_watch(0, candidate(0).id, args, 6, ret, 2);
    probe.on_watch(4, candidate(4).id, args, 6, ret, 2);
    fake.now_ms = 2500;
    probe.tick();

    expect(has_watch_event(fake, "name=VI_TURN_OFF_PLAYER_RADIO",
                           "arg0=11 arg1=22 arg2=33 arg3=44 argc=6 retc=0"),
           "void candidate copies at most four raw arg cells and zero ret cells");
    expect(has_watch_event(fake, "name=VI_CHANGE_ENTITY_RADIO_STATION",
                           "arg0=11 arg1=22 arg2=33 arg3=44 argc=6 ret=3735928559 retc=1"),
           "known-return candidate copies one raw ret cell and bounded arg cells");
    expect(counters.observations.load() == 2 && counters.hits[0].load() == 1 &&
               counters.hits[4].load() == 1,
           "watch counters track cumulative raw hits per id");
}

void test_concurrent_watches_copy_only_scalars_and_never_exceed_event_budget() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    start_active(fake, probe);
    const AutoProbeWatcherFn watcher = fake.callbacks[1];

    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    for (int thread_index = 0; thread_index < 4; ++thread_index) {
        threads.emplace_back([&, thread_index] {
            while (!start.load(std::memory_order_acquire)) {
            }
            const std::uint64_t args[2] = {static_cast<std::uint64_t>(thread_index), 99};
            const std::uint64_t ret[1] = {77};
            for (int repeat = 0; repeat < 100; ++repeat) {
                watcher(candidate(1).id, args, 2, ret);
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }
    for (int tick = 0; tick < 8; ++tick) {
        probe.tick();
    }

    expect(counters.observations.load() == 400 && counters.hits[1].load() == 400,
           "concurrent callbacks preserve every hit count");
    std::size_t event_lines = 0;
    std::uint64_t last_seq = 0;
    for (const auto& line : fake.lines) {
        if (line.find("event=radio_auto_probe_watch") != std::string::npos &&
            line.find(" seq=") != std::string::npos) {
            ++event_lines;
            const auto pos = line.find("seq=");
            const auto seq = std::stoull(line.substr(pos + 4));
            expect(seq > last_seq, "recorded watch sequences are strictly increasing");
            last_seq = seq;
        }
    }
    expect(event_lines >= 1 && event_lines <= kAutoProbeQueueCapacity &&
               counters.recorded.load() == event_lines &&
               counters.recorded.load() + counters.dropped.load() == 400,
           "bounded queue drains with exact recorded plus dropped accounting");
    for (const auto& line : fake.lines) {
        expect(line.size() <= kAutoProbeMaxLogLineBytes,
               "every emitted line stays within the log line bound");
    }
}

void test_file_limit_reserves_final_summary_and_bounds_total_log_bytes() {
    AutoProbeConfig config = fast_config();
    config.session_max_bytes = 4096;
    config.session_max_lines = 30;
    FakeHost fake;
    fake.file_limit = config.session_max_bytes;
    fake.line_limit = config.session_max_lines;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), config, counters);
    start_active(fake, probe);

    const std::uint64_t args[1] = {123};
    const std::uint64_t ret[1] = {1};
    for (int repeat = 0; repeat < 100; ++repeat) {
        fake.now_ms += 10;
        probe.on_watch(1, candidate(1).id, args, 1, ret, 1);
        probe.tick();
    }
    expect(fake.written_bytes <= config.session_max_bytes,
           "total bytes in the single session never exceed the configured limit");
    expect(fake.lines.size() <= config.session_max_lines,
           "total lines in the single session never exceed the configured line limit");
    expect(has_line(fake, "reason=file_limit"),
           "the reserved final summary records file_limit explicitly");
    probe.stop();
    expect(!has_line(fake, "reason=stopped"),
           "stop after the file limit is idempotent and does not duplicate a summary");
}

void test_explicit_stop_drains_queue_and_writes_summary() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    start_active(fake, probe);
    const std::uint64_t args[1] = {9};
    const std::uint64_t ret[1] = {1};
    fake.callbacks[1](candidate(1).id, args, 1, ret);
    probe.stop();

    expect(has_watch_event(fake, "name=VI_TURN_ON_PLAYER_RADIO") &&
               has_line(fake, "event=radio_auto_probe_summary reason=stopped"),
           "explicit stop drains queued events before writing its summary");
    expect(count_lines(fake, "reason=stopped") == 1,
           "explicit stop writes exactly one terminal summary");
    probe.stop();
    expect(count_lines(fake, "reason=stopped") == 1,
           "repeated stop is idempotent");
}

void test_summary_exposes_modlog_snapshots_and_preserves_attempt_budget() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), roomy_config(), counters);
    start_active(fake, probe);
    expect(counters.mod_log_accepted.load() == kAutoProbeCandidates.size() + 2 &&
               counters.mod_log_refused.load() == 0,
           "accepted modLog attempts are exposed with the summary snapshot semantics");

    fake.accept_mod_log = false;
    const std::uint64_t lines_before = counters.lines.load();
    const std::uint64_t bytes_before = counters.file_bytes.load();
    const std::uint64_t recorded_before = counters.recorded.load();
    const std::uint64_t args[1] = {9};
    const std::uint64_t ret[1] = {1};
    fake.now_ms = 2050;
    probe.on_watch(1, candidate(1).id, args, 1, ret, 1);
    probe.tick();
    expect(counters.lines.load() == lines_before + 1 &&
               counters.file_bytes.load() > bytes_before &&
               counters.recorded.load() == recorded_before + 1 &&
               counters.mod_log_refused.load() == 1,
           "host modLog refusal does not change the conservative attempt budget");

    fake.accept_mod_log = true;
    fake.now_ms = 7001;
    probe.tick();
    expect(has_line(fake, "reason=periodic") &&
               has_line(fake, "logok=15 logref=1") &&
               counters.mod_log_accepted.load() == 17,
           "periodic summary snapshots prior modLog results and excludes its own line");

    probe.stop();
    expect(has_line(fake, "reason=stopped") &&
               has_line(fake, "logok=17 logref=1") &&
               counters.mod_log_accepted.load() == 18,
           "terminal summary snapshots prior modLog results and excludes its own line");
}

void test_default_one_second_status_interval_survives_full_ten_minute_stable_stream() {
    FakeHost boundary_fake;
    AutoProbeCounters boundary_counters;
    RadioAutoProbe boundary_probe(host_api(boundary_fake), AutoProbeConfig{}, boundary_counters);
    start_active(boundary_fake, boundary_probe);
    boundary_fake.now_ms = 2999;
    boundary_probe.tick();
    expect(count_lines(boundary_fake, "event=radio_auto_probe_summary reason=periodic") == 0,
           "no periodic summary at 999ms with no watch events");
    boundary_fake.now_ms = 3000;
    boundary_probe.tick();
    expect(count_lines(boundary_fake, "event=radio_auto_probe_summary reason=periodic") == 1,
           "periodic summary at 1000ms with no watch events");

    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);

    const std::uint64_t args[1] = {42};
    const std::uint64_t ret[1] = {100};
    for (std::uint64_t now = 2001; now <= 602000; ++now) {
        fake.now_ms = now;
        probe.on_watch(6, candidate(6).id, args, 1, ret, 1);
        probe.tick();
    }

    const std::size_t periodic_summaries =
        count_lines(fake, "event=radio_auto_probe_summary reason=periodic");
    expect(periodic_summaries == 599,
           "one periodic summary per second until the active time limit");
    expect(counters.observations.load() == 600000 &&
               counters.recorded.load() == 1 &&
               counters.dropped.load() == 599999,
           "stable getter stream is compressed exactly once per second");
    expect(has_line(fake, "event=radio_auto_probe_summary reason=active_time_limit") &&
               !has_line(fake, "reason=file_limit"),
           "the ten-minute stable stream ends on active_time_limit before file_limit");
    expect(fake.lines.size() <= kAutoProbeSessionLines &&
               fake.written_bytes <= kAutoProbeSessionMaxBytes,
           "the ten-minute stable stream stays within the session line and byte budgets");
    std::size_t max_line_bytes = 0;
    for (const auto& line : fake.lines) {
        expect(line.size() <= kAutoProbeMaxLogLineBytes,
               "every emitted line stays within the single-line 512-byte bound");
        max_line_bytes = std::max(max_line_bytes, line.size());
    }
    std::cout << "ten_minute_simulation periodic=" << periodic_summaries
              << " total_summaries=" << count_lines(fake, "event=radio_auto_probe_summary")
              << " total_lines=" << fake.lines.size()
              << " total_bytes=" << fake.written_bytes
              << " max_line_bytes=" << max_line_bytes << '\n';
}

void test_missing_api_degrades_and_watch_failure_is_logged() {
    FakeHost fake;
    AutoProbeCounters counters;
    AutoProbeHost host = host_api(fake);
    host.native_watch = nullptr;
    RadioAutoProbe missing_watch(host, roomy_config(), counters);
    start_active(fake, missing_watch);
    expect(has_line(fake, "degraded=native_watch_missing") &&
               has_line(fake, "reason=native_watch_missing"),
           "missing nativeWatch emits an explicit degraded line and terminal summary");

    FakeHost fail_fake;
    fail_fake.stop_on_registration = true;
    AutoProbeCounters fail_counters;
    RadioAutoProbe failed_probe(host_api(fail_fake), roomy_config(), fail_counters);
    start_active(fail_fake, failed_probe);
    expect(count_lines(fail_fake, "registered=no") == kAutoProbeCandidates.size() + 1 &&
               has_line(fail_fake, "degraded=watch_registration_failed"),
           "failed nativeWatch registration is logged per candidate");
}

void test_maximum_legal_lines_fit_the_shared_log_bound() {
    AutoProbeWatchEvent event;
    event.id = candidate(4).id;
    event.host_monotonic_ms = std::numeric_limits<std::uint64_t>::max();
    event.args.fill(std::numeric_limits<std::uint64_t>::max());
    event.argc = static_cast<int>(kAutoProbeMaxArgCells);
    event.ret[0] = std::numeric_limits<std::uint64_t>::max();
    event.retc = 1;
    const std::string event_line =
        format_auto_probe_event(event, std::numeric_limits<std::uint64_t>::max(),
                                std::numeric_limits<std::uint32_t>::max(),
                                std::numeric_limits<std::uint32_t>::max(),
                                std::numeric_limits<std::uint32_t>::max());
    expect(event_line.size() <= kAutoProbeMaxLogLineBytes,
           "the maximum legal event line fits the shared 512-byte bound");

    AutoProbeWatchEvent entity_event;
    entity_event.id = kAutoProbeNativeVehiclePedIsUsing;
    entity_event.host_monotonic_ms = std::numeric_limits<std::uint64_t>::max();
    entity_event.args.fill(std::numeric_limits<std::uint64_t>::max());
    entity_event.argc = static_cast<int>(kAutoProbeEntityMaxArgCells);
    entity_event.ret.fill(std::numeric_limits<std::uint64_t>::max());
    entity_event.retc = static_cast<int>(kAutoProbeEntityMaxRetCells);
    const std::string entity_event_line =
        format_auto_probe_entity_watch(entity_event,
                                       std::numeric_limits<std::uint64_t>::max());
    expect(entity_event_line.size() <= kAutoProbeMaxLogLineBytes &&
               entity_event_line.find("ret0=18446744073709551615"
                                      " ret1=18446744073709551615 retc=2") !=
                   std::string::npos,
           "the maximum legal two-cell entity watch line fits the 512-byte bound");

    const std::uint64_t now = std::numeric_limits<std::uint64_t>::max();
    AutoProbePlayerPedSample ped_sample;
    ped_sample.valid = true;
    ped_sample.host_monotonic_ms = now;
    ped_sample.cells.fill(std::numeric_limits<std::uint64_t>::max());
    ped_sample.status = "ok";
    AutoProbeVehicleWatchSample vehicle_sample;
    vehicle_sample.valid = true;
    vehicle_sample.host_monotonic_ms = now - kAutoProbeVehicleWatchStaleMs;
    vehicle_sample.ped.fill(std::numeric_limits<std::uint64_t>::max());
    vehicle_sample.vehicle.fill(std::numeric_limits<std::uint64_t>::max());
    vehicle_sample.boolean_arg = std::numeric_limits<std::uint64_t>::max();
    vehicle_sample.status = "ok";
    AutoProbeRadioTargetSample radio_sample;
    radio_sample.valid = true;
    radio_sample.host_monotonic_ms = now - kAutoProbeVehicleWatchStaleMs;
    radio_sample.entity.fill(std::numeric_limits<std::uint64_t>::max());
    radio_sample.status = "ok";
    const std::string compare_line =
        format_auto_probe_entity_compare(ped_sample, vehicle_sample, radio_sample, now);
    expect(compare_line.size() <= kAutoProbeMaxLogLineBytes &&
               compare_line.find("vped_eq_ped=yes vret_eq_radio=yes") !=
                   std::string::npos &&
               compare_line.find("candidate_only=yes trusted_entity_binding=no"
                                 " audibility=unverified") != std::string::npos,
           "the maximum legal entity comparison line keeps full cells and required labels within 512 bytes");

    AutoProbeCounters counters;
    counters.mod_log_accepted.store(std::numeric_limits<std::uint64_t>::max(),
                                    std::memory_order_relaxed);
    counters.mod_log_refused.store(std::numeric_limits<std::uint64_t>::max(),
                                   std::memory_order_relaxed);
    for (auto& hit : counters.hits) {
        hit.store(std::numeric_limits<std::uint64_t>::max(), std::memory_order_relaxed);
    }
    const std::string summary =
        format_auto_probe_summary(counters, std::numeric_limits<std::uint64_t>::max(), 2,
                                  std::numeric_limits<std::uint32_t>::max(),
                                  std::numeric_limits<std::uint32_t>::max());
    expect(summary.size() <= kAutoProbeMaxLogLineBytes,
           "the compact summary with all hit counts fits the shared 512-byte bound");
    expect(summary.find(" logok=18446744073709551615 logref=18446744073709551615") !=
               std::string::npos,
           "summary exposes the modLog accepted and refused snapshot");
    std::size_t hit_commas = 0;
    const auto hits_pos = summary.find(" h=");
    if (hits_pos != std::string::npos) {
        for (std::size_t pos = hits_pos; pos < summary.size(); ++pos) {
            if (summary[pos] == ',') {
                ++hit_commas;
            }
        }
    }
    expect(hits_pos != std::string::npos && hit_commas == kAutoProbeCandidates.size() - 1,
           "summary exposes all twelve per-candidate hit counts in table order");
}

void test_active_native_query_uses_public_exact_abi_and_copies_each_return() {
    const std::vector<std::uint64_t> expected_init = {
        kAutoProbeNativeTrackHash, kAutoProbeNativePlayTime, kAutoProbeNativeDuration,
        kAutoProbeNativePlayerPedId};
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    const std::size_t watch_exists_count = fake.exists_ids.size();
    expect(watch_exists_count == kAutoProbeCandidates.size() + 1,
           "passive watch registration still checks all twelve original candidates plus the entity watcher");
    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu,
                            std::bit_cast<std::uint32_t>(12.5f),
                            std::bit_cast<std::uint32_t>(180.0f));
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();
    fake.in_tick = false;

    const std::vector<std::uint64_t> expected_exists(
        fake.exists_ids.begin(), fake.exists_ids.begin() + watch_exists_count);
    const std::vector<std::uint64_t> query_exists(
        fake.exists_ids.begin() + watch_exists_count, fake.exists_ids.end());
    expect(query_exists == expected_init &&
               fake.native_init_ids == expected_init &&
               fake.native_push_cells == std::vector<std::uint64_t>{0x1234u, 0x1234u, 0x1234u} &&
               fake.native_call_count == 4,
           "each exact station-hash native is nativeExists-checked, initialized, pushed, and called once");
    expect(fake.native_calls_only_on_tick,
           "active native calls happen only on the script fiber tick");
    const std::string query = active_query_line(fake, "query_status=ok");
    expect(!query.empty() &&
               query.find("source=active_fiber_query") != std::string::npos &&
               query.find("station=4660") != std::string::npos &&
               query.find("track_hash=0xDEADBEEF") != std::string::npos &&
               query.find("play_time_bits=0x41480000") != std::string::npos &&
               query.find("play_time=12.500000") != std::string::npos &&
               query.find("duration_bits=0x43340000") != std::string::npos &&
               query.find("duration=180.000000") != std::string::npos &&
               query.find("avail=1,1,1") != std::string::npos &&
               query.find("candidate_only=yes trusted_playback_identity=no") != std::string::npos,
           "active query logs exact raw hash, float bits and values, availability, and candidate-only status");
}

void test_entity_probe_registers_vehicle_watch_and_copies_two_cell_player_ped() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);

    expect(fake.watched_ids.size() == kAutoProbeCandidates.size() + 1 &&
               fake.watched_ids.back() == 0xE5D157829F6B52FEull,
           "the opt-in probe also watches GET_VEHICLE_PED_IS_USING");

    constexpr std::uint64_t ped_high = 0xFEDCBA9876543210ull;
    constexpr std::uint64_t ped_low = 0x0123456789ABCDEFull;
    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x41480000u, 0x43340000u);
    set_player_ped_result(fake, ped_high, ped_low);
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();
    fake.in_tick = false;

    expect(fake.native_call_count == 4 &&
               fake.native_init_ids.size() == 4 &&
               fake.native_init_ids.back() == 0x6471F11FF69D8A77ull,
           "one active second also queries PLAYER_PED_ID after the original three calls");
    const std::string compare = entity_compare_line(fake);
    expect(!compare.empty() &&
               compare.find("ped_status=ok") != std::string::npos &&
               compare.find("ped_a=0xFEDCBA9876543210") != std::string::npos &&
               compare.find("ped_b=0x123456789ABCDEF") != std::string::npos &&
               compare.find("candidate_only=yes trusted_entity_binding=no") !=
                   std::string::npos &&
               compare.find("audibility=unverified") != std::string::npos,
           "PLAYER_PED_ID copies both raw 64-bit cells and remains explicitly candidate-only");
}

void test_entity_watch_reuses_getter_cache_and_associates_radio_target() {
    constexpr std::uint64_t ped_a = 0xFEDCBA9876543210ull;
    constexpr std::uint64_t ped_b = 0x0123456789ABCDEFull;
    constexpr std::uint64_t vehicle_a = 0x1122334455667788ull;
    constexpr std::uint64_t vehicle_b = 0x8877665544332211ull;

    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x41480000u, 0x43340000u);
    set_player_ped_result(fake, ped_a, ped_b);

    const std::uint64_t vehicle_args[3] = {ped_a, ped_b, 1};
    const std::uint64_t vehicle_ret[2] = {vehicle_a, vehicle_b};
    const std::uint64_t radio_args[3] = {vehicle_a, vehicle_b, 0};
    const std::uint64_t radio_ret[1] = {1};
    fake.now_ms = 2500;
    fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                vehicle_args, 3, vehicle_ret);
    fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();

    const std::string compare = entity_compare_line(fake);
    expect(compare.find("ped_status=ok") != std::string::npos &&
               compare.find("ped_a=0xFEDCBA9876543210") != std::string::npos &&
               compare.find("ped_b=0x123456789ABCDEF") != std::string::npos &&
               compare.find("vehicle_status=ok") != std::string::npos &&
               compare.find("vehicle_age_ms=500") != std::string::npos &&
               compare.find("vped_a=0xFEDCBA9876543210") != std::string::npos &&
               compare.find("vped_b=0x123456789ABCDEF") != std::string::npos &&
               compare.find("vbool=1") != std::string::npos &&
               compare.find("vret_a=0x1122334455667788") != std::string::npos &&
               compare.find("vret_b=0x8877665544332211") != std::string::npos &&
               compare.find("radio_status=ok") != std::string::npos &&
               compare.find("radio_age_ms=500") != std::string::npos &&
               compare.find("radio_a=0x1122334455667788") != std::string::npos &&
               compare.find("radio_b=0x8877665544332211") != std::string::npos &&
               compare.find("vped_eq_ped=yes") != std::string::npos &&
               compare.find("vret_eq_radio=yes") != std::string::npos &&
               compare.find("candidate_only=yes trusted_entity_binding=no") !=
                   std::string::npos &&
               compare.find("audibility=unverified") != std::string::npos,
           "fresh complete entity observations form only the two explicit candidate associations");
    expect(has_line(fake, "event=radio_auto_probe_entity_watch seq=") &&
               has_line(fake, "arg0=18364758544493064720 arg1=81985529216486895"
                              " arg2=1 argc=3"
                              " ret0=1234605616436508552 ret1=9833440827789222417"
                              " retc=2"),
           "the passive entity watcher preserves all three arg cells and both return cells");

    fake.in_tick = false;
    fake.now_ms = 7000;
    fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                vehicle_args, 3, vehicle_ret);
    fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
    fake.in_tick = true;
    fake.now_ms = 7000;
    probe.tick();
    fake.now_ms = 8000;
    probe.tick();
    const std::string refreshed = entity_compare_line(fake);
    expect(refreshed.find("vehicle_status=ok") != std::string::npos &&
               refreshed.find("vehicle_age_ms=1000") != std::string::npos &&
               refreshed.find("radio_status=ok") != std::string::npos &&
               refreshed.find("radio_age_ms=1000") != std::string::npos &&
               refreshed.find("vped_eq_ped=yes") != std::string::npos &&
               refreshed.find("vret_eq_radio=yes") != std::string::npos &&
               count_entity_watch_events(fake) == 1,
           "stable duplicate entity events refresh recency even though their detail line is deduplicated");

    FakeHost cache_fake;
    AutoProbeCounters cache_counters;
    RadioAutoProbe cache_probe(host_api(cache_fake), AutoProbeConfig{}, cache_counters);
    start_active(cache_fake, cache_probe);
    set_native_call_results(cache_fake, 0x1234u, 0xDEADBEEFu, 0x41480000u, 0x43340000u);
    set_player_ped_result(cache_fake, ped_a, ped_b);
    cache_fake.now_ms = 3000;
    cache_fake.in_tick = true;
    const std::uint64_t vehicle_ret_b[2] = {vehicle_a, vehicle_b + 1};
    cache_probe.on_watch(kAutoProbeCandidates.size(), kAutoProbeNativeVehiclePedIsUsing,
                         vehicle_args, 3, vehicle_ret, 2);
    cache_probe.on_watch(kAutoProbeCandidates.size(), kAutoProbeNativeVehiclePedIsUsing,
                         vehicle_args, 3, vehicle_ret, 2);
    cache_probe.on_watch(kAutoProbeCandidates.size(), kAutoProbeNativeVehiclePedIsUsing,
                         vehicle_args, 3, vehicle_ret_b, 2);
    cache_probe.on_watch(kAutoProbeCandidates.size(), kAutoProbeNativeVehiclePedIsUsing,
                         vehicle_args, 3, vehicle_ret, 2);
    cache_probe.tick();
    expect(count_entity_watch_events(cache_fake) == 3 &&
               cache_counters.recorded.load() == 3 &&
               cache_counters.dropped.load() == 1 &&
               has_line(cache_fake, "ret0=1234605616436508552 ret1=9833440827789222418"),
           "two-cell dedup records a changed high or low return cell and preserves A-B-A");
}

void test_player_ped_query_reports_explicit_gating_null_and_zero_status() {
    {
        FakeHost fake;
        AutoProbeCounters counters;
        AutoProbeHost host = host_api(fake);
        host.native_init = nullptr;
        host.native_push64 = nullptr;
        host.native_call = nullptr;
        RadioAutoProbe probe(host, AutoProbeConfig{}, counters);
        start_active(fake, probe);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 0 &&
                   entity_compare_line(fake).find("ped_status=native_api_missing") !=
                       std::string::npos,
               "missing active native API is explicit and never treated as a zero ped");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        AutoProbeHost host = host_api(fake);
        host.native_exists = nullptr;
        RadioAutoProbe probe(host, AutoProbeConfig{}, counters);
        start_active(fake, probe);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 0 &&
                   entity_compare_line(fake).find("ped_status=native_exists_missing") !=
                       std::string::npos,
               "missing nativeExists is explicit and never defaults to zero or present");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, 0xFEDCBA9876543210ull, 0x0123456789ABCDEFull);
        fake.in_tick = true;
        fake.known = kAutoProbeStateNotReady | kAutoProbeStateLoading;
        fake.state = kAutoProbeStateLoading;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 0 &&
                   entity_compare_line(fake).find("ped_status=state_blocked") !=
                       std::string::npos,
               "known blocking state suppresses PLAYER_PED_ID and reports state_blocked");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
        fake.missing_native_ids = {kAutoProbeNativePlayerPedId};
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 3 &&
                   fake.native_init_ids.back() == kAutoProbeNativeDuration &&
                   entity_compare_line(fake).find("ped_status=native_missing") !=
                       std::string::npos &&
                   active_query_line(fake, "avail=1,1,1").find("avail=1,1,1") !=
                       std::string::npos,
               "PLAYER_PED_ID nativeExists=false is distinct while all three old queries continue");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, 0xFEDCBA9876543210ull, 0x0123456789ABCDEFull);
        fake.null_native_ids = {kAutoProbeNativePlayerPedId};
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 4 &&
                   entity_compare_line(fake).find("ped_status=native_call_null") !=
                       std::string::npos &&
                   entity_compare_line(fake).find("ped_a=") == std::string::npos,
               "null nativeCall is explicit and does not fabricate zero ped cells");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, 0, 0);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        fake.in_tick = false;
        expect(fake.native_call_count == 4 &&
                   entity_compare_line(fake).find("ped_status=zero_entity") !=
                       std::string::npos &&
                   entity_compare_line(fake).find("ped_a=") == std::string::npos,
               "an all-zero PLAYER_PED_ID result is invalid rather than an effective zero entity");
    }
}

void test_entity_associations_enforce_exact_values_freshness_and_invalid_clear() {
    constexpr std::uint64_t ped_a = 0xFEDCBA9876543210ull;
    constexpr std::uint64_t ped_b = 0x0123456789ABCDEFull;
    constexpr std::uint64_t other_ped_a = 0x1111222233334444ull;
    constexpr std::uint64_t other_ped_b = 0x5555666677778888ull;
    constexpr std::uint64_t vehicle_a = 0x1122334455667788ull;
    constexpr std::uint64_t vehicle_b = 0x8877665544332211ull;
    constexpr std::uint64_t other_vehicle_a = 0xAAAAAAAA55555555ull;
    constexpr std::uint64_t other_vehicle_b = 0x55555555AAAAAAAAull;

    {
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, ped_a, ped_b);
        const std::uint64_t vehicle_args[3] = {other_ped_a, other_ped_b, 0};
        const std::uint64_t vehicle_ret[2] = {vehicle_a, vehicle_b};
        const std::uint64_t radio_args[3] = {other_vehicle_a, other_vehicle_b, 0};
        const std::uint64_t radio_ret[1] = {0};
        fake.now_ms = 3000;
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    vehicle_args, 3, vehicle_ret);
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
        fake.in_tick = true;
        probe.tick();
        const std::string compare = entity_compare_line(fake);
        expect(compare.find("vehicle_status=ok") != std::string::npos &&
                   compare.find("radio_status=ok") != std::string::npos &&
                   compare.find("vped_eq_ped=no") != std::string::npos &&
                   compare.find("vret_eq_radio=no") != std::string::npos &&
                   compare.find("trusted_entity_binding=no") != std::string::npos,
               "different 128-bit ped or radio entities are reported as no exact association");
    }
    {
        AutoProbeConfig config;
        config.status_interval_ms = 1;
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), config, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, ped_a, ped_b);
        const std::uint64_t vehicle_args[3] = {ped_a, ped_b, 0};
        const std::uint64_t vehicle_ret[2] = {vehicle_a, vehicle_b};
        const std::uint64_t radio_args[3] = {vehicle_a, vehicle_b, 0};
        const std::uint64_t radio_ret[1] = {1};
        fake.now_ms = 3000;
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    vehicle_args, 3, vehicle_ret);
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
        fake.in_tick = true;
        fake.now_ms = 8000;
        probe.tick();
        const std::string at_boundary = entity_compare_line(fake);
        expect(at_boundary.find("vehicle_status=ok") != std::string::npos &&
                   at_boundary.find("vehicle_age_ms=5000") != std::string::npos &&
                   at_boundary.find("radio_status=ok") != std::string::npos &&
                   at_boundary.find("radio_age_ms=5000") != std::string::npos &&
                   at_boundary.find("vped_eq_ped=yes") != std::string::npos &&
                   at_boundary.find("vret_eq_radio=yes") != std::string::npos,
               "entity age equal to the 5000ms host-monotonic threshold remains fresh");

        fake.now_ms = 8001;
        probe.tick();
        const std::string over_boundary = entity_compare_line(fake);
        expect(over_boundary.find("vehicle_status=stale") != std::string::npos &&
                   over_boundary.find("vehicle_age_ms=5001") != std::string::npos &&
                   over_boundary.find("radio_status=stale") != std::string::npos &&
                   over_boundary.find("radio_age_ms=5001") != std::string::npos &&
                   over_boundary.find("vped_eq_ped=unknown") != std::string::npos &&
                   over_boundary.find("vret_eq_radio=unknown") != std::string::npos &&
                   over_boundary.find("vped_a=") == std::string::npos &&
                   over_boundary.find("radio_a=") == std::string::npos,
               "entity age above the threshold is stale and cannot reuse prior binding fields");

        fake.in_tick = false;
        fake.now_ms = 8002;
        const std::uint64_t incomplete_args[2] = {ped_a, ped_b};
        const std::uint64_t incomplete_radio_args[1] = {vehicle_a};
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    incomplete_args, 2, vehicle_ret);
        fake.callbacks[11](candidate(11).id, incomplete_radio_args, 1, radio_ret);
        fake.in_tick = true;
        probe.tick();
        const std::string cleared = entity_compare_line(fake);
        expect(cleared.find("vehicle_status=incomplete") != std::string::npos &&
                   cleared.find("radio_status=incomplete") != std::string::npos &&
                   cleared.find("vped_eq_ped=unknown") != std::string::npos &&
                   cleared.find("vret_eq_radio=unknown") != std::string::npos &&
                   cleared.find("vped_a=") == std::string::npos &&
                   cleared.find("radio_a=") == std::string::npos,
               "incomplete observations clear prior fresh entity state before deduplication");

        fake.in_tick = false;
        fake.now_ms = 8003;
        const std::uint64_t zero_ret[2] = {0, 0};
        const std::uint64_t zero_radio_args[3] = {0, 0, 0};
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    vehicle_args, 3, zero_ret);
        fake.callbacks[11](candidate(11).id, zero_radio_args, 3, radio_ret);
        fake.in_tick = true;
        probe.tick();
        const std::string zero = entity_compare_line(fake);
        expect(zero.find("vehicle_status=zero_entity") != std::string::npos &&
                   zero.find("radio_status=zero_entity") != std::string::npos &&
                   zero.find("vped_eq_ped=unknown") != std::string::npos &&
                   zero.find("vret_eq_radio=unknown") != std::string::npos,
               "all-zero entity observations are invalid and never bind as zero");
    }
    {
        AutoProbeConfig config;
        config.status_interval_ms = 1;
        FakeHost fake;
        AutoProbeCounters counters;
        RadioAutoProbe probe(host_api(fake), config, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        set_player_ped_result(fake, ped_a, ped_b);
        const std::uint64_t vehicle_args[3] = {ped_a, ped_b, 0};
        const std::uint64_t vehicle_ret[2] = {vehicle_a, vehicle_b};
        const std::uint64_t radio_args[3] = {vehicle_a, vehicle_b, 0};
        const std::uint64_t radio_ret[1] = {1};
        fake.now_ms = 1500;
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    vehicle_args, 3, vehicle_ret);
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        const std::string compare = entity_compare_line(fake);
        expect(compare.find("vehicle_status=invalid_monotonic") != std::string::npos &&
                   compare.find("radio_status=invalid_monotonic") != std::string::npos &&
                   compare.find("vped_eq_ped=unknown") != std::string::npos &&
                   compare.find("vret_eq_radio=unknown") != std::string::npos,
               "observations stamped before the active session are rejected as cross-session");
    }
}

void test_active_query_uses_state_known_intersection_on_real_sample() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu,
                            std::bit_cast<std::uint32_t>(12.5f),
                            std::bit_cast<std::uint32_t>(180.0f));
    fake.in_tick = true;
    fake.known = 0x80000BFFu;
    fake.state = 0;
    fake.now_ms = 3000;
    probe.tick();
    expect(fake.native_call_count == 4 &&
               active_query_line(fake, "query_status=ok").find("station=4660") !=
                   std::string::npos,
           "real sample st=0 kn=0x80000BFF with known blocking bits off still queries");

    const std::uint32_t blocking_states[] = {
        kAutoProbeStateLoading, kAutoProbeStatePaused, kAutoProbeStateNotReady};
    for (std::uint32_t blocking : blocking_states) {
        fake.state = blocking;
        fake.now_ms += 1000;
        probe.tick();
        expect(fake.native_call_count == 4 &&
                   active_query_line(fake, "query_status=state_blocked").find("query_status=state_blocked") !=
                       std::string::npos,
               "known blocking state actually set skips active queries");
    }

    fake.state = 0;
    fake.now_ms += 1000;
    probe.tick();
    expect(fake.native_call_count == 8 &&
               active_query_line(fake, "query_status=ok").find("query_status=ok") != std::string::npos,
           "ready state resumes active queries");
    fake.in_tick = false;
    expect(has_line(fake, "event=radio_auto_probe_summary reason=periodic"),
           "one-second heartbeat summary continues");
}

void test_active_query_skips_station_missing_and_native_exists_gating() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu,
                            std::bit_cast<std::uint32_t>(12.5f),
                            std::bit_cast<std::uint32_t>(180.0f));
    fake.in_tick = true;
    fake.station = 0;
    fake.now_ms = 3000;
    probe.tick();
    expect(fake.native_call_count == 1 &&
               fake.native_init_ids == std::vector<std::uint64_t>{kAutoProbeNativePlayerPedId} &&
               active_query_line(fake, "query_status=station_missing").find("query_status=station_missing") != std::string::npos,
           "station 0 skips the original active queries while PLAYER_PED_ID still runs");

    fake.station = 0x1234u;
    fake.missing_native_ids = {kAutoProbeNativeDuration};
    fake.now_ms = 4000;
    probe.tick();
    expect(fake.native_call_count == 4 &&
               active_query_line(fake, "query_status=native_missing").find("avail=1,1,0") != std::string::npos &&
               active_query_line(fake, "query_status=native_missing").find("query_status=native_missing") != std::string::npos,
           "nativeExists=false skips only that native and logs native_missing");

    AutoProbeHost no_exists = host_api(fake);
    no_exists.native_exists = nullptr;
    FakeHost no_exists_fake;
    AutoProbeCounters no_exists_counters;
    g_registration_host = &no_exists_fake;
    no_exists.context = &no_exists_fake;
    RadioAutoProbe no_exists_probe(no_exists, AutoProbeConfig{}, no_exists_counters);
    no_exists_fake.now_ms = 2000;
    mark_ready(no_exists_fake);
    no_exists_probe.tick();
    set_native_call_results(no_exists_fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
    no_exists_fake.in_tick = true;
    no_exists_fake.now_ms = 3000;
    no_exists_probe.tick();
    expect(no_exists_fake.native_call_count == 0 &&
               active_query_line(no_exists_fake, "query_status=native_exists_missing").find("query_status=native_exists_missing") !=
                   std::string::npos,
           "missing nativeExists skips all active calls rather than defaulting to true");
    g_registration_host = &fake;
    fake.in_tick = false;
    no_exists_fake.in_tick = false;
}

void test_native_call_null_and_nonfinite_float_bits_never_fabricate_zero() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    const std::uint32_t nan_bits = 0x7FC00001u;
    const std::uint32_t inf_bits = 0xFF800000u;
    set_native_call_results(fake, 0x1234u, 0, nan_bits, inf_bits);
    fake.null_native_ids = {kAutoProbeNativeTrackHash};
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();
    fake.in_tick = false;

    const std::string query = active_query_line(fake, "query_status=ok");
    expect(fake.native_call_count == 4 &&
               query.find("avail=0,1,1") != std::string::npos &&
               query.find("play_time_bits=0x7FC00001") != std::string::npos &&
               query.find("duration_bits=0xFF800000") != std::string::npos &&
               query.find("play_time=invalid") != std::string::npos &&
               query.find("duration=invalid") != std::string::npos,
           "null nativeCall and non-finite float results preserve bits and mark invalid");
}

void test_station_change_reads_next_hash_and_off_still_retains_station() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    set_native_call_results(fake, 0x1234u, 0xAAAA1111u, 0x3F800000u, 0x3F800000u);
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();
    expect(fake.native_push_cells ==
               std::vector<std::uint64_t>{0x1234u, 0x1234u, 0x1234u} &&
               active_query_line(fake, "track_hash=0xAAAA1111").find("track_hash=0xAAAA1111") != std::string::npos,
           "first query reads the current station hash");

    set_native_call_results(fake, 0x5678u, 0xBBBB2222u, 0x3F800000u, 0x3F800000u);
    fake.known = 0;
    fake.now_ms = 4000;
    probe.tick();
    const std::string second_query = active_query_line(fake, "station=22136");
    expect(fake.native_push_cells ==
               std::vector<std::uint64_t>{0x1234u, 0x1234u, 0x1234u, 0x5678u,
                                          0x5678u, 0x5678u} &&
               second_query.find("track_hash=0xBBBB2222") != std::string::npos,
           "station switch pushes the next actual station hash");

    fake.known = kAutoProbeStateNotReady;
    fake.state = 0;
    fake.now_ms = 5000;
    probe.tick();
    expect(fake.native_call_count == 12 &&
               active_query_line(fake, "station=22136").find("station=22136") != std::string::npos,
           "known NOT_READY after radio-off still retains the selected station without claiming stop");
    fake.in_tick = false;
}

void test_ready_budget_and_stop_respect_active_native_call_gating() {
    constexpr std::uint64_t ped_a = 0xFFFFFFFFFFFFFFFEull;
    constexpr std::uint64_t ped_b = 0x8000000000000001ull;
    constexpr std::uint64_t vehicle_a = 0xC000000000000001ull;
    constexpr std::uint64_t vehicle_b = 0xFEDCBA9876543210ull;
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    const std::string ready = fake.lines.front();
    expect(ready.find("passive_native_watch=yes active_native_calls=yes") != std::string::npos &&
               ready.find("active_query_updates=yes") != std::string::npos,
           "ready line accurately reflects active native calls");

    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
    set_player_ped_result(fake, ped_a, ped_b);
    const std::uint64_t vehicle_args[3] = {ped_a, ped_b, 0};
    const std::uint64_t vehicle_ret[2] = {vehicle_a, vehicle_b};
    const std::uint64_t radio_args[3] = {vehicle_a, vehicle_b, 0};
    const std::uint64_t radio_ret[1] = {1};
    fake.in_tick = true;
    const std::size_t expected_queries = 599;
    for (std::uint64_t second = 0; second < expected_queries; ++second) {
        fake.now_ms = 3000 + second * 1000;
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    vehicle_args, 3, vehicle_ret);
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_ret);
        probe.tick();
    }
    fake.now_ms = 602000;
    probe.tick();
    expect(fake.native_call_count == expected_queries * 4 &&
               count_lines(fake, "event=radio_auto_probe_summary reason=periodic") ==
                   expected_queries &&
               count_lines(fake, "event=radio_auto_probe_active_query") ==
                   expected_queries &&
               count_lines(fake, "event=radio_auto_probe_entity_compare") ==
                   expected_queries &&
               count_lines(fake, "event=radio_auto_probe_watch seq=") == 1 &&
               count_entity_watch_events(fake) == 1,
           "ten-minute stable stream keeps all three old queries, one ped query, and one entity diagnostic per second");
    expect(has_line(fake, "reason=active_time_limit") && !has_line(fake, "reason=file_limit") &&
               fake.lines.size() <= kAutoProbeSessionLines &&
               fake.written_bytes <= kAutoProbeSessionMaxBytes,
           "combined active query, summary, entity diagnostic, and watch stream stays within the shared ledger");
    expect(fake.lines.size() == 1814 &&
               counters.lines.load() == 1814 &&
               counters.recorded.load() == 2 &&
               counters.dropped.load() == 1196 &&
               counters.observations.load() == expected_queries &&
               counters.hits[11].load() == expected_queries &&
               fake.written_bytes == counters.file_bytes.load(),
           "the full ten-minute combination has exact line, attempt, dedup, and byte accounting");
    std::size_t max_line_bytes = 0;
    std::size_t comparison_lines = 0;
    for (const auto& line : fake.lines) {
        expect(line.size() <= kAutoProbeMaxLogLineBytes,
               "every emitted line including entity comparisons fits the 512-byte bound");
        max_line_bytes = std::max(max_line_bytes, line.size());
        if (line.find("event=radio_auto_probe_entity_compare") != std::string::npos) {
            ++comparison_lines;
            expect(line.find("ped_status=ok") != std::string::npos &&
                       line.find("ped_a=0xFFFFFFFFFFFFFFFE") != std::string::npos &&
                       line.find("ped_b=0x8000000000000001") != std::string::npos &&
                       line.find("vehicle_status=ok") != std::string::npos &&
                       line.find("vret_a=0xC000000000000001") != std::string::npos &&
                       line.find("vret_b=0xFEDCBA9876543210") != std::string::npos &&
                       line.find("vped_eq_ped=yes") != std::string::npos &&
                       line.find("vret_eq_radio=yes") != std::string::npos,
                   "every periodic entity diagnostic uses complete available data rather than short degraded lines");
        }
    }
    expect(comparison_lines == expected_queries,
           "all ten-minute entity diagnostics contain the full 64-bit association fields");
    const std::size_t calls_at_finish = fake.native_call_count;
    probe.stop();
    expect(fake.native_call_count == calls_at_finish,
           "stop does not issue further active native queries");
    fake.in_tick = false;
    std::cout << "combined_600s_queries=" << expected_queries
              << " total_lines=" << fake.lines.size()
              << " total_bytes=" << fake.written_bytes
              << " max_line_bytes=" << max_line_bytes << '\n';
}

void test_active_query_missing_exports_and_watch_callback_provenance() {
    {
        FakeHost fake;
        AutoProbeCounters counters;
        AutoProbeHost host = host_api(fake);
        host.native_init = nullptr;
        host.native_push64 = nullptr;
        host.native_call = nullptr;
        RadioAutoProbe probe(host, AutoProbeConfig{}, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        fake.in_tick = true;
        fake.now_ms = 3000;
        probe.tick();
        const std::string query = active_query_line(fake, "query_status=native_api_missing");
        expect(query.find("avail=0,0,0") != std::string::npos &&
                   query.find("query_status=native_api_missing") != std::string::npos &&
                   fake.native_call_count == 0,
               "missing nativeInit/Push64/Call exports degrade to explicit unavailable status");
        fake.in_tick = false;
    }
    g_registration_host = nullptr;

    bool watch_line_present = false;
    std::string watch_summary;
    {
        FakeHost watch_fake;
        AutoProbeCounters watch_counters;
        RadioAutoProbe watch_probe(host_api(watch_fake), roomy_config(), watch_counters);
        start_active(watch_fake, watch_probe);
        watch_fake.in_tick = true;
        watch_fake.now_ms = 3000;
        watch_probe.tick();
        const std::size_t calls_before_watch = watch_fake.native_call_count;
        const std::uint64_t args[1] = {0x1234u};
        const std::uint64_t ret[1] = {0xDEADBEEFu};
        watch_fake.in_tick = false;
        watch_fake.callbacks[5](candidate(5).id, args, 1, ret);
        watch_fake.in_tick = true;
        watch_fake.now_ms = 4000;
        watch_probe.tick();
        expect(watch_fake.native_call_count == calls_before_watch,
               "passive watch callbacks never call active natives");
        watch_fake.now_ms = 7000;
        watch_probe.tick();
        watch_line_present =
            has_watch_event(watch_fake, "name=VI_GET_RADIO_STATION_CURRENT_TRACK", "ret=3735928559");
        watch_summary = last_summary_line(watch_fake);
        watch_fake.in_tick = false;
    }
    g_registration_host = nullptr;

    std::string active_line;
    {
        FakeHost provenance_fake;
        AutoProbeCounters provenance_counters;
        AutoProbeHost provenance_host = host_api(provenance_fake);
        RadioAutoProbe provenance_probe(provenance_host, AutoProbeConfig{}, provenance_counters);
        start_active(provenance_fake, provenance_probe);
        set_native_call_results(provenance_fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
        provenance_fake.in_tick = true;
        provenance_fake.now_ms = 3000;
        provenance_probe.tick();
        active_line = active_query_with_status(provenance_fake, "source=active_fiber_query");
        provenance_fake.in_tick = false;
    }
    g_registration_host = nullptr;

    expect(watch_line_present &&
               active_line.find("source=active_fiber_query") != std::string::npos &&
               !watch_summary.empty(),
           "watch and active probe lines distinguish provenance");
}

void test_display_state_tracks_song_and_clears_on_off_stale_wrong_entity_and_zero_slot() {
    auto describe = [](const DisplayCapture& capture) {
        return "calls=" + std::to_string(capture.calls) +
               " active=" + std::to_string(capture.last.active) +
               " show=" + std::to_string(capture.last.show_caption) +
               " hash=" + std::to_string(capture.last.track_hash) +
               " elapsed=" + std::to_string(capture.last.candidate_elapsed_seconds) +
               " status=" + capture.last.status;
    };
    {
        FakeHost fake;
        AutoProbeCounters counters;
        DisplayCapture capture;
        AutoProbeConfig config = roomy_config();
        config.status_interval_ms = 1000;
        config.display_state = &capture_display_state;
        config.display_context = &capture;
        RadioAutoProbe probe(host_api(fake), config, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 220012015u, 0x697187F7u,
                                float_bits(53.179840f), float_bits(191.488998f));
        apply_bound_entity_chain(fake, probe, 3000);

        expect(capture.last.show_caption && capture.last.active &&
                   capture.last.track_hash == 0x697187F7u &&
                   capture.last.station_hash == 220012015u &&
                   std::abs(capture.last.candidate_elapsed_seconds - 138.309158) < 0.01,
               ("connected entity and active query publish the full 32-bit song hash and candidate elapsed time: " +
                describe(capture)).c_str());

        const std::uint64_t radio_args[3] = {0xCD1D4C0A6B0982A5ull, 0x2006B6B35A36Bull, 0};
        const std::uint64_t radio_off_ret[1] = {0};
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_off_ret);
        fake.now_ms = 4000;
        fake.in_tick = true;
        probe.tick();
        fake.in_tick = false;
        expect(!capture.last.show_caption &&
                   capture.last.status.find("ret=0") != std::string::npos,
               "radio_on ret=0 clears the caption with an explicit reason");

        const std::uint64_t radio_on_ret[1] = {1};
        fake.callbacks[11](candidate(11).id, radio_args, 3, radio_on_ret);
        fake.now_ms = 5000;
        fake.in_tick = true;
        probe.tick();
        fake.in_tick = false;
        expect(capture.last.show_caption, "radio_on ret=1 restores the diagnostic caption");

        fake.now_ms = 10001;
        fake.in_tick = true;
        probe.tick();
        fake.in_tick = false;
        expect(!capture.last.show_caption &&
                   capture.last.status.find("新鲜度") != std::string::npos,
               "expired vehicle and radio entity samples clear the caption");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        DisplayCapture capture;
        AutoProbeConfig config = roomy_config();
        config.status_interval_ms = 1000;
        config.display_state = &capture_display_state;
        config.display_context = &capture;
        RadioAutoProbe probe(host_api(fake), config, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 220012015u, 0x697187F7u,
                                float_bits(53.179840f), float_bits(191.488998f));
        apply_bound_entity_chain(fake, probe, 3000);
        expect(capture.last.show_caption,
               "the wrong-entity baseline displays a candidate caption");

        constexpr std::uint64_t kPedA = 0xCD1D4C0A6B0982A5ull;
        constexpr std::uint64_t kPedB = 0x200036B35A368ull;
        const std::uint64_t wrong_vehicle_args[3] = {kPedA, kPedB, 0};
        const std::uint64_t wrong_vehicle_ret[2] = {0xCD1D4C0A6B0982A5ull, 0xDEADBEEFull};
        fake.callbacks[kAutoProbeCandidates.size()](kAutoProbeNativeVehiclePedIsUsing,
                                                    wrong_vehicle_args, 3, wrong_vehicle_ret);
        fake.now_ms = 4000;
        fake.in_tick = true;
        probe.tick();
        fake.in_tick = false;
        expect(!capture.last.show_caption &&
                   capture.last.status.find("实体") != std::string::npos,
               "mismatched entity cells clear the caption");

        apply_bound_entity_chain(fake, probe, 5000);
        expect(capture.last.show_caption, "restored entity chain allows caption again");
        set_native_call_results(fake, 220012015u, 0, 0, 0);
        fake.now_ms = 6000;
        fake.in_tick = true;
        probe.tick();
        fake.in_tick = false;
        expect(!capture.last.show_caption && capture.last.track_hash == 0 &&
                   capture.last.status.find("hash0") != std::string::npos,
               "hash0 clears the caption without keeping the previous song");
    }
    {
        FakeHost fake;
        AutoProbeCounters counters;
        DisplayCapture capture;
        AutoProbeConfig config = roomy_config();
        config.status_interval_ms = 1000;
        config.display_state = &capture_display_state;
        config.display_context = &capture;
        RadioAutoProbe probe(host_api(fake), config, counters);
        start_active(fake, probe);
        set_native_call_results(fake, 220012015u, 0x697187F7u,
                                float_bits(53.179840f), float_bits(191.488998f));
        apply_bound_entity_chain(fake, probe, 3000);
        probe.stop();
        expect(!capture.last.active && !capture.last.show_caption &&
                   capture.last.status.find("停止") != std::string::npos,
               "stopping the probe clears the caption");
    }
    expect(true, "caption preview display state regression block completed");
}

DWORD current_process_handle_count() {
    DWORD count = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &count) != FALSE ? count : 0;
}

struct CleanupObservation {
    std::atomic<int> calls{0};
    std::atomic<DWORD> thread_id{0};
};

void observe_cleanup(void* raw) {
    auto* observation = static_cast<CleanupObservation*>(raw);
    if (observation == nullptr) {
        return;
    }
    observation->thread_id.store(GetCurrentThreadId(), std::memory_order_release);
    observation->calls.fetch_add(1, std::memory_order_release);
}

bool wait_for_cleanup(const CleanupObservation& observation, std::uint32_t timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (observation.calls.load(std::memory_order_acquire) == 0 &&
           GetTickCount64() < deadline) {
        Sleep(5);
    }
    return observation.calls.load(std::memory_order_acquire) == 1;
}

void test_caption_preview_normal_concurrent_stop_and_destruction_leave_no_handles() {
    const DWORD baseline = current_process_handle_count();
    const DWORD caller_thread = GetCurrentThreadId();
    bool all_destroyed_on_background_thread = true;
    expect(baseline != 0, "the normal caption preview lifecycle handle count is observable");

    for (int iteration = 0; iteration < 16; ++iteration) {
        CleanupObservation observation;
        {
            AutoProbeCaptionPreview preview({}, &observe_cleanup, &observation);
            std::vector<std::thread> stoppers;
            for (int worker = 0; worker < 4; ++worker) {
                stoppers.emplace_back([&preview]() {
                    for (int repeat = 0; repeat < 32; ++repeat) {
                        preview.request_stop();
                    }
                });
            }
            for (std::thread& stopper : stoppers) {
                stopper.join();
            }
            (void)preview.stop_requested();
            (void)preview.state();
            (void)preview.hud_status();
        }
        if (!wait_for_cleanup(observation, 2000) ||
            observation.thread_id.load(std::memory_order_acquire) == caller_thread) {
            all_destroyed_on_background_thread = false;
        }
    }

    const ULONGLONG deadline = GetTickCount64() + 5000;
    DWORD after = current_process_handle_count();
    while (after > baseline && GetTickCount64() < deadline) {
        Sleep(10);
        after = current_process_handle_count();
    }
    expect(after != 0 && after <= baseline,
           "ordinary concurrent request_stop and destructor close the stop-event handle");
    expect(all_destroyed_on_background_thread,
           "ordinary destruction always releases Impl on the cleanup background thread");
}

void test_caption_preview_unload_cleanup_is_background_owned() {
    const DWORD caller_thread = GetCurrentThreadId();

    {
        CleanupObservation observation;
        alignas(AutoProbeCaptionPreview)
            unsigned char storage[sizeof(AutoProbeCaptionPreview)];
        auto* preview = new (storage) AutoProbeCaptionPreview(
            {}, &observe_cleanup, &observation);
        preview->request_unload_cleanup();
        const bool observed = wait_for_cleanup(observation, 2000);
        expect(observed &&
                   observation.thread_id.load(std::memory_order_acquire) != caller_thread,
               "unload handoff destroys Impl on the background thread");
    }

    {
        CleanupObservation observation;
        alignas(AutoProbeCaptionPreview)
            unsigned char storage[sizeof(AutoProbeCaptionPreview)];
        auto* preview = new (storage) AutoProbeCaptionPreview(
            {}, &observe_cleanup, &observation);
        preview->request_stop();

        bool cleanup_published = false;
        const ULONGLONG deadline = GetTickCount64() + 2000;
        while (GetTickCount64() < deadline) {
            if (preview->state().status.find("探针停止") != std::string::npos) {
                cleanup_published = true;
                break;
            }
            Sleep(5);
        }
        expect(cleanup_published,
               "request_stop lets the cleanup worker publish its completed state");
        Sleep(100);

        preview->request_unload_cleanup();
        const bool observed = wait_for_cleanup(observation, 2000);
        expect(observed &&
                   observation.thread_id.load(std::memory_order_acquire) != caller_thread,
               "late unload after completed cleanup still destroys Impl on the background thread");
    }
}

}  // namespace

int main() {
    test_stable_getter_suppression_keeps_default_session_alive();
    test_command_duplicates_keep_every_observation();
    test_auto_start_only_after_ready_and_registers_every_candidate();
    test_ready_timeout_starts_bounded_session_and_logs_status();
    test_known_and_state_bits_are_interpreted_separately();
    test_void_candidate_never_reads_ret_and_copies_bounded_scalars();
    test_real_four_argument_native_watch_adapter();
    test_concurrent_watches_copy_only_scalars_and_never_exceed_event_budget();
    test_file_limit_reserves_final_summary_and_bounds_total_log_bytes();
    test_explicit_stop_drains_queue_and_writes_summary();
    test_summary_exposes_modlog_snapshots_and_preserves_attempt_budget();
    test_default_one_second_status_interval_survives_full_ten_minute_stable_stream();
    test_missing_api_degrades_and_watch_failure_is_logged();
    test_maximum_legal_lines_fit_the_shared_log_bound();
    test_active_native_query_uses_public_exact_abi_and_copies_each_return();
    test_entity_probe_registers_vehicle_watch_and_copies_two_cell_player_ped();
    test_entity_watch_reuses_getter_cache_and_associates_radio_target();
    test_player_ped_query_reports_explicit_gating_null_and_zero_status();
    test_entity_associations_enforce_exact_values_freshness_and_invalid_clear();
    test_active_query_uses_state_known_intersection_on_real_sample();
    test_active_query_skips_station_missing_and_native_exists_gating();
    test_native_call_null_and_nonfinite_float_bits_never_fabricate_zero();
    test_station_change_reads_next_hash_and_off_still_retains_station();
    test_ready_budget_and_stop_respect_active_native_call_gating();
    test_active_query_missing_exports_and_watch_callback_provenance();
    test_display_state_tracks_song_and_clears_on_off_stale_wrong_entity_and_zero_slot();
    test_caption_preview_normal_concurrent_stop_and_destruction_leave_no_handles();
    test_caption_preview_unload_cleanup_is_background_owned();
    if (failures != 0) {
        std::cerr << failures << " radio auto probe assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio auto probe tests passed\n";
    return 0;
}
