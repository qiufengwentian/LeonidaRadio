#include "leonidaradio/radio/radio_auto_probe.hpp"

#include <atomic>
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
    static_cast<void>(id);
    static_cast<void>(context);
    return true;
}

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
    host.station_hash = fake_station;
    host.game_state = fake_game_state;
    host.monotonic_ms = fake_now;
    host.emit_line = fake_emit;
    host.context = &fake;
    return host;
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
               has_line(fake, "logok=13 logref=1") &&
               counters.mod_log_accepted.load() == 14,
           "periodic summary snapshots prior modLog results and excludes its own line");

    probe.stop();
    expect(has_line(fake, "reason=stopped") &&
               has_line(fake, "logok=14 logref=1") &&
               counters.mod_log_accepted.load() == 15,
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
    if (failures != 0) {
        std::cerr << failures << " radio auto probe assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio auto probe tests passed\n";
    return 0;
}
