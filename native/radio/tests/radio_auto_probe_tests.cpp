#include "leonidaradio/radio/radio_auto_probe.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "main.h"

using namespace leonidaradio::radio;

static_assert(std::is_same_v<NativeWatcher, AutoProbeWatcherFn>);
static_assert(std::is_same_v<decltype(&nativeWatch), NativeWatchExportFn>);
static_assert(std::is_same_v<BOOL, AutoProbeNativeBool>);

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
    std::vector<std::vector<std::uint64_t>> native_call_results;
    std::size_t native_call_count = 0;
    std::size_t native_result_cursor = 0;
    std::size_t native_null_result_index = std::numeric_limits<std::size_t>::max();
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
    if (host->native_call_results.empty()) {
        return nullptr;
    }
    const std::size_t result_index =
        host->native_result_cursor++ % host->native_call_results.size();
    if (result_index == host->native_null_result_index ||
        host->native_call_results[result_index].empty()) {
        return nullptr;
    }
    return host->native_call_results[result_index].data();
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
    fake.native_call_results = {{track_hash}, {play_time_bits}, {duration_bits}};
    fake.native_result_cursor = 0;
    fake.native_null_result_index = std::numeric_limits<std::size_t>::max();
    fake.station = station;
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

    expect(fake.watched_ids.size() == kAutoProbeCandidates.size() &&
               fake.callbacks.size() == kAutoProbeCandidates.size(),
           "the two-argument nativeWatch registration stores every four-argument callback");
    const std::uint64_t args[2] = {42, 99};
    const std::uint64_t ret[1] = {7};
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
               has_watch_event(fake, "name=VI_IS_ENTITY_RADIO_ON", "ret=7 retc=1"),
           "the real adapter logs raw values for void and return-bearing candidates");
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
    expect(fake.watched_ids.size() == kAutoProbeCandidates.size() &&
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
               fake.watched_ids.size() == kAutoProbeCandidates.size(),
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
        expect(fake.watched_ids.size() == kAutoProbeCandidates.size(),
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
    expect(counters.mod_log_accepted.load() == kAutoProbeCandidates.size() + 1 &&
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
               has_line(fake, "logok=14 logref=1") &&
               counters.mod_log_accepted.load() == 15,
           "periodic summary snapshots prior modLog results and excludes its own line");

    probe.stop();
    expect(has_line(fake, "reason=stopped") &&
               has_line(fake, "logok=15 logref=1") &&
               counters.mod_log_accepted.load() == 16,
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
    expect(count_lines(fail_fake, "registered=no") == kAutoProbeCandidates.size() &&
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
        kAutoProbeNativeTrackHash, kAutoProbeNativePlayTime, kAutoProbeNativeDuration};
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    const std::size_t watch_exists_count = fake.exists_ids.size();
    expect(watch_exists_count == kAutoProbeCandidates.size(),
           "passive watch registration still checks all twelve original candidates");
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
               fake.native_call_count == 3,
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
    expect(fake.native_call_count == 3 &&
               active_query_line(fake, "query_status=ok").find("station=4660") !=
                   std::string::npos,
           "real sample st=0 kn=0x80000BFF with known blocking bits off still queries");

    const std::uint32_t blocking_states[] = {
        kAutoProbeStateLoading, kAutoProbeStatePaused, kAutoProbeStateNotReady};
    for (std::uint32_t blocking : blocking_states) {
        fake.state = blocking;
        fake.now_ms += 1000;
        probe.tick();
        expect(fake.native_call_count == 3 &&
                   active_query_line(fake, "query_status=state_blocked").find("query_status=state_blocked") !=
                       std::string::npos,
               "known blocking state actually set skips active queries");
    }

    fake.state = 0;
    fake.now_ms += 1000;
    probe.tick();
    expect(fake.native_call_count == 6 &&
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
    expect(fake.native_call_count == 0 &&
               active_query_line(fake, "query_status=station_missing").find("query_status=station_missing") != std::string::npos,
           "station 0 skips active queries and logs station_missing");

    fake.station = 0x1234u;
    fake.missing_native_ids = {kAutoProbeNativeDuration};
    fake.now_ms = 4000;
    probe.tick();
    expect(fake.native_call_count == 2 &&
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
    fake.native_null_result_index = 0;
    fake.in_tick = true;
    fake.now_ms = 3000;
    probe.tick();
    fake.in_tick = false;

    const std::string query = active_query_line(fake, "query_status=ok");
    expect(fake.native_call_count == 3 &&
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
    expect(fake.native_call_count == 9 &&
               active_query_line(fake, "station=22136").find("station=22136") != std::string::npos,
           "known NOT_READY after radio-off still retains the selected station without claiming stop");
    fake.in_tick = false;
}

void test_ready_budget_and_stop_respect_active_native_call_gating() {
    FakeHost fake;
    AutoProbeCounters counters;
    RadioAutoProbe probe(host_api(fake), AutoProbeConfig{}, counters);
    start_active(fake, probe);
    const std::string ready = fake.lines.front();
    expect(ready.find("passive_native_watch=yes active_native_calls=yes") != std::string::npos &&
               ready.find("active_query_updates=yes") != std::string::npos,
           "ready line accurately reflects active native calls");

    set_native_call_results(fake, 0x1234u, 0xDEADBEEFu, 0x3F800000u, 0x3F800000u);
    fake.in_tick = true;
    const std::size_t expected_queries = 599;
    for (std::uint64_t second = 0; second < expected_queries; ++second) {
        fake.now_ms = 3000 + second * 1000;
        probe.tick();
    }
    fake.now_ms = 602000;
    probe.tick();
    expect(fake.native_call_count == expected_queries * 3 &&
               count_lines(fake, "event=radio_auto_probe_summary reason=periodic") ==
                   expected_queries &&
               count_lines(fake, "event=radio_auto_probe_active_query") ==
                   expected_queries,
           "ten-minute stable stream runs one active query and one summary per second");
    expect(has_line(fake, "reason=active_time_limit") && !has_line(fake, "reason=file_limit") &&
               fake.lines.size() <= kAutoProbeSessionLines &&
               fake.written_bytes <= kAutoProbeSessionMaxBytes,
           "combined query and summary stream stays within the shared 700 KiB / 3500 line ledger");
    std::size_t max_line_bytes = 0;
    for (const auto& line : fake.lines) {
        expect(line.size() <= kAutoProbeMaxLogLineBytes,
               "every emitted line including active queries fits the 512-byte bound");
        max_line_bytes = std::max(max_line_bytes, line.size());
    }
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
    test_active_query_uses_state_known_intersection_on_real_sample();
    test_active_query_skips_station_missing_and_native_exists_gating();
    test_native_call_null_and_nonfinite_float_bits_never_fabricate_zero();
    test_station_change_reads_next_hash_and_off_still_retains_station();
    test_ready_budget_and_stop_respect_active_native_call_gating();
    test_active_query_missing_exports_and_watch_callback_provenance();
    if (failures != 0) {
        std::cerr << failures << " radio auto probe assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio auto probe tests passed\n";
    return 0;
}
