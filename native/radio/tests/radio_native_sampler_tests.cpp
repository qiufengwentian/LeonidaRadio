#include "leonidaradio/radio/radio_native_sampler.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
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

struct FakeHost {
    bool has_native = true;
    std::int32_t playtime = 0;
    std::uint32_t station = 0x1234u;
    std::uint32_t state = 0;
    std::uint32_t known = 0;
    std::uint64_t now_ms = 1000;
    bool trigger = false;
    bool stop = false;
    int native_exists_calls = 0;
    int playtime_calls = 0;
};

bool fake_native_exists(std::uint64_t id, void* context) {
    auto* host = static_cast<FakeHost*>(context);
    ++host->native_exists_calls;
    return host->has_native && id == kGetMusicPlaytimeNativeId;
}

std::int32_t fake_playtime(void* context) {
    auto* host = static_cast<FakeHost*>(context);
    ++host->playtime_calls;
    return host->playtime;
}

std::uint32_t fake_station_hash(void* context) {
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

bool fake_trigger(void* context) {
    return static_cast<FakeHost*>(context)->trigger;
}

bool fake_stop(void* context) {
    return static_cast<FakeHost*>(context)->stop;
}

SamplerHost host_api(FakeHost& fake) {
    SamplerHost host;
    host.native_exists = fake_native_exists;
    host.get_music_playtime = fake_playtime;
    host.station_hash = fake_station_hash;
    host.game_state = fake_game_state;
    host.monotonic_ms = fake_now;
    host.trigger_edge = fake_trigger;
    host.stop_edge = fake_stop;
    host.context = &fake;
    return host;
}

SamplerConfig config() {
    SamplerConfig result;
    result.duration_ms = 5000;
    result.max_samples = 3;
    result.sample_interval_ms = 500;
    result.max_triggers = 2;
    return result;
}

void test_no_sampling_before_explicit_trigger() {
    FakeHost fake;
    RadioNativeSampler sampler(host_api(fake), config());
    expect(sampler.enabled() && !sampler.running(),
           "installed sampler is enabled but idle until triggered");
    expect(sampler.sample().empty() && fake.native_exists_calls == 0 &&
               fake.playtime_calls == 0,
           "loading alone never probes or calls a native");
}

void test_missing_native_emits_one_line_and_never_calls_playtime() {
    FakeHost fake;
    fake.has_native = false;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string trigger = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1200;
    const std::string missing = sampler.sample();
    const std::string second = sampler.sample();
    const std::string stop = sampler.stop();
    expect(trigger.find("event=radio_native_sampler_trigger") != std::string::npos &&
               trigger.find("trigger=1") != std::string::npos,
           "trigger line records the explicit run start");
    expect(!sampler.running() && fake.native_exists_calls == 1 && fake.playtime_calls == 0,
           "missing native is checked once and GET_MUSIC_PLAYTIME is never called");
    expect(missing.find("native_exists=0") != std::string::npos &&
               missing.find("native_id=0x3BEBAF84185F2DC2") != std::string::npos &&
               missing.find("reason=native_missing") != std::string::npos,
           "missing native result is recorded with the fixed native id");
    expect(second.empty() && stop.empty() && sampler.stop_reason() == "native_missing" &&
               missing.size() < 384,
           "missing native and stop emit bounded log lines");
}

void test_candidate_raw_clock_never_claims_trusted_radio_position() {
    FakeHost fake;
    fake.playtime = 12345;
    fake.state = 0x20u;
    fake.known = 0x80000020u;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string ignored = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1200;
    const std::string line = sampler.sample();
    expect(ignored.find("event=radio_native_sampler_trigger") != std::string::npos,
           "trigger line precedes sampling");
    expect(fake.playtime_calls == 1, "confirmed zero-argument native is called once");
    expect(line.find("native_exists=1") != std::string::npos &&
               line.find("get_music_playtime_raw=12345") != std::string::npos &&
               line.find("candidate_raw_only=yes") != std::string::npos &&
               line.find("trusted_radio_position=no") != std::string::npos &&
               line.find("audio_id=unmapped") != std::string::npos &&
               line.find("station=4660") != std::string::npos &&
               line.find("game_state=0x20") != std::string::npos &&
               line.find("game_state_known=0x80000020") != std::string::npos,
           "candidate raw clock is logged with station and game state without promotion");
    expect(line.size() < 384 && line.back() != ' ',
           "the formatted line fits the 384-byte buffer without truncation");
    expect(sampler.sample_count() == 1 && sampler.running(),
           "first valid sample keeps the opt-in sampler running");
}

void test_station_switch_is_read_on_every_sample_with_five_hundred_ms_cadence() {
    FakeHost fake;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string trigger = sampler.sample();
    const std::string first = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1250;
    expect(sampler.sample().empty(), "a sample before 500 ms is throttled");
    fake.station = 0x5678u;
    fake.playtime = 4321;
    fake.now_ms = 1500;
    const std::string switched = sampler.sample();
    expect(trigger.find("trigger=1") != std::string::npos,
           "explicit trigger starts the sampled run");
    expect(!first.empty() && first.find("host_monotonic_ms=1000") != std::string::npos,
           "the trigger tick takes the first sample");
    expect(switched.find("station=22136") != std::string::npos &&
               switched.find("get_music_playtime_raw=4321") != std::string::npos,
           "the next sample reads the new station at the same instant as the raw clock");
    expect(switched.find("host_monotonic_ms=1500") != std::string::npos &&
               fake.playtime_calls == 2,
           "500 ms cadence emits exactly the second sample");
}

void test_duration_limit_stops_run_with_one_bounded_line() {
    FakeHost fake;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string trigger = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1500;
    expect(!sampler.sample().empty(), "first sample occurs inside the run window");
    fake.now_ms = 6000;
    const std::string stopped = sampler.sample();
    const std::string second = sampler.sample();
    const std::string explicit_stop = sampler.stop();
    expect(trigger.find("duration_ms=5000") != std::string::npos,
           "trigger line records the run duration");
    expect(stopped.find("event=radio_native_sampler_stop reason=duration_limit") !=
               std::string::npos &&
               stopped.find("sample_sequence=1") != std::string::npos &&
               !sampler.running() && sampler.stop_reason() == "duration_limit",
           "duration limit ends the run with one stop line");
    expect(second.empty() && explicit_stop.empty(),
           "no further samples or duplicate stop lines after the duration limit");
}

void test_sampling_stops_at_limit_with_one_bounded_stop_line() {
    FakeHost fake;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string trigger = sampler.sample();
    const std::string first = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1500;
    const std::string second = sampler.sample();
    fake.now_ms = 2000;
    const std::string third = sampler.sample();
    fake.now_ms = 2500;
    const std::string overflow = sampler.sample();
    const std::string stop = sampler.stop();
    expect(trigger.find("trigger=1") != std::string::npos && !first.empty() && !second.empty(),
           "triggered run emits its trigger and first sample");
    expect(fake.playtime_calls == 3 && sampler.sample_count() == 3 && !sampler.running() &&
               second.find("host_monotonic_ms=1500") != std::string::npos &&
               third.find("host_monotonic_ms=2000") != std::string::npos,
           "sampling stops after the configured maximum");
    expect(overflow.empty() && stop.empty() &&
               third.find("reason=sample_limit") != std::string::npos &&
               sampler.stop_reason() == "sample_limit",
           "sample limit emits one stop line and does not duplicate it on stop");
}

void test_explicit_stop_and_limited_retrigger() {
    FakeHost fake;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string trigger = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1500;
    const std::string first_sample = sampler.sample();
    fake.now_ms = 1600;
    fake.stop = true;
    const std::string stopped = sampler.sample();
    expect(stopped.find("event=radio_native_sampler_stop reason=stopped") !=
               std::string::npos &&
               !sampler.running(),
           "explicit stop emits one bounded stop line");
    fake.stop = false;
    fake.now_ms = 1700;
    expect(sampler.sample().empty(), "stopped run does not keep sampling");
    fake.trigger = true;
    fake.now_ms = 2000;
    const std::string second_trigger = sampler.sample();
    expect(trigger.find("trigger=1") != std::string::npos && !first_sample.empty(),
           "first run samples before explicit stop");
    expect(second_trigger.find("trigger=2") != std::string::npos && sampler.running(),
           "a second explicit trigger starts a bounded new run");
    fake.trigger = false;
    fake.now_ms = 2500;
    expect(!sampler.sample().empty(), "the second run samples after 500 ms");
    fake.stop = true;
    fake.now_ms = 2600;
    expect(sampler.sample().find("reason=stopped") != std::string::npos,
           "second run stop emits a bounded stop line");
    fake.stop = false;
    fake.trigger = true;
    fake.now_ms = 3000;
    expect(sampler.sample().empty() && sampler.trigger_count() == 2,
           "trigger count is capped so logging stays bounded");
}

void test_stop_before_first_trigger_is_bounded() {
    FakeHost fake;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string first = sampler.stop();
    const std::string second = sampler.stop();
    expect(sampler.enabled() && !sampler.running() && fake.playtime_calls == 0,
           "stop before trigger prevents any native call");
    expect(first.empty() && second.empty(), "no stop line without an active run");
}

void test_missing_native_is_rechecked_and_never_called_on_retrigger() {
    FakeHost fake;
    fake.has_native = false;
    fake.trigger = true;
    RadioNativeSampler sampler(host_api(fake), config());
    const std::string first_trigger = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1200;
    const std::string first_missing = sampler.sample();
    fake.now_ms = 2000;
    fake.trigger = true;
    const std::string second_trigger = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 2200;
    const std::string second_missing = sampler.sample();
    expect(first_trigger.find("trigger=1") != std::string::npos &&
               second_trigger.find("trigger=2") != std::string::npos,
           "each explicit trigger starts its own run");
    expect(first_missing.find("reason=native_missing") != std::string::npos &&
               second_missing.find("reason=native_missing") != std::string::npos,
           "a missing native is reported once per triggered run");
    expect(fake.native_exists_calls == 2 && fake.playtime_calls == 0 && !sampler.running(),
           "a missing native is rechecked and playtime is never called on retrigger");
}

void test_each_trigger_gets_its_own_max_sample_budget() {
    FakeHost fake;
    fake.trigger = true;
    SamplerConfig limited = config();
    limited.max_samples = 2;
    RadioNativeSampler sampler(host_api(fake), limited);
    const std::string first_trigger = sampler.sample();
    const std::string first_sample = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 1500;
    const std::string first_limit = sampler.sample();
    fake.now_ms = 2000;
    fake.trigger = true;
    const std::string second_trigger = sampler.sample();
    const std::string second_first_sample = sampler.sample();
    fake.trigger = false;
    fake.now_ms = 2500;
    const std::string second_limit = sampler.sample();
    expect(first_trigger.find("trigger=1") != std::string::npos &&
               second_trigger.find("trigger=2") != std::string::npos,
           "both explicit triggers start their own bounded run");
    expect(!first_sample.empty() && first_limit.find("reason=sample_limit") != std::string::npos,
           "the first run stops at its own sample limit");
    expect(!second_first_sample.empty() &&
               second_limit.find("reason=sample_limit") != std::string::npos,
           "the second run receives a fresh sample budget");
    expect(sampler.sample_count() == 4 && fake.playtime_calls == 4 && !sampler.running(),
           "per-run limits preserve cumulative sequence counts and stop after the second run");
}

void test_keyboard_edges_ignore_repeats_and_use_callback_transitions() {
    expect(sampler_trigger_pressed(static_cast<std::uint32_t>('9'), 1, false, false, true),
           "Ctrl+Alt+9 triggers on the callback press transition even with repeats=1");
    expect(!sampler_trigger_pressed(static_cast<std::uint32_t>('9'), 1, true, false, true),
           "a held Ctrl+Alt+9 repeat does not trigger again");
    expect(!sampler_trigger_pressed(static_cast<std::uint32_t>('9'), 1, false, true, true),
           "releasing Ctrl+Alt+9 does not trigger");
    expect(!sampler_trigger_pressed(static_cast<std::uint32_t>('8'), 1, false, false, true),
           "Ctrl+Alt+8 never triggers sampling");
    expect(!sampler_trigger_pressed(static_cast<std::uint32_t>('9'), 1, false, false, false),
           "key 9 without Ctrl+Alt does not trigger");

    expect(sampler_stop_pressed(static_cast<std::uint32_t>('8'), 1, false, false, true),
           "Ctrl+Alt+8 stops on the callback press transition even with repeats=1");
    expect(!sampler_stop_pressed(static_cast<std::uint32_t>('8'), 1, true, false, true),
           "a held Ctrl+Alt+8 repeat does not stop again");
    expect(!sampler_stop_pressed(static_cast<std::uint32_t>('8'), 1, false, true, true),
           "releasing Ctrl+Alt+8 does not stop");
    expect(!sampler_stop_pressed(static_cast<std::uint32_t>('9'), 1, false, false, true),
           "Ctrl+Alt+9 never stops sampling");
    expect(!sampler_stop_pressed(static_cast<std::uint32_t>('8'), 1, false, false, false),
           "key 8 without Ctrl+Alt does not stop");
}

void test_maximum_legal_sample_line_preserves_fields_and_stop_reason() {
    SamplerSample sample;
    sample.sample_sequence = 150;
    sample.host_monotonic_ms = 1234567890;
    sample.station_hash = std::numeric_limits<std::uint32_t>::max();
    sample.game_state = std::numeric_limits<std::uint32_t>::max();
    sample.game_state_known = std::numeric_limits<std::uint32_t>::max();
    sample.get_music_playtime_exists = true;
    sample.get_music_playtime_raw = std::numeric_limits<std::int32_t>::max();
    sample.get_music_playtime_called = true;
    std::string line = format_sampler_line(sample) + " reason=sample_limit";

    expect(line.size() == 385 && sampler_log_line_fits(line.size()),
           "the maximum legal 385-byte sample line fits the shared log bound");
    expect(line.find("sample_sequence=150") != std::string::npos &&
               line.find("host_monotonic_ms=1234567890") != std::string::npos &&
               line.find("station=4294967295") != std::string::npos &&
               line.find("game_state=0xFFFFFFFF") != std::string::npos &&
               line.find("game_state_known=0xFFFFFFFF") != std::string::npos &&
               line.find("get_music_playtime_raw=2147483647") != std::string::npos &&
               line.find("reason=sample_limit") != std::string::npos,
           "all maximum-value fields and the sample-limit reason remain intact");
    expect(sampler_log_line_fits(kMaxSamplerLogLineBytes) &&
               !sampler_log_line_fits(kMaxSamplerLogLineBytes + 1),
           "the shared log bound is inclusive and rejects oversize lines");
}

}  // namespace

int main() {
    test_no_sampling_before_explicit_trigger();
    test_missing_native_emits_one_line_and_never_calls_playtime();
    test_candidate_raw_clock_never_claims_trusted_radio_position();
    test_station_switch_is_read_on_every_sample_with_five_hundred_ms_cadence();
    test_duration_limit_stops_run_with_one_bounded_line();
    test_sampling_stops_at_limit_with_one_bounded_stop_line();
    test_explicit_stop_and_limited_retrigger();
    test_stop_before_first_trigger_is_bounded();
    test_missing_native_is_rechecked_and_never_called_on_retrigger();
    test_each_trigger_gets_its_own_max_sample_budget();
    test_keyboard_edges_ignore_repeats_and_use_callback_transitions();
    test_maximum_legal_sample_line_preserves_fields_and_stop_reason();
    if (failures != 0) {
        std::cerr << failures << " radio native sampler assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio native sampler tests passed\n";
    return 0;
}
