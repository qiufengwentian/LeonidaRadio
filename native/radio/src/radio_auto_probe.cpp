#include "leonidaradio/radio/radio_auto_probe.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>

namespace leonidaradio::radio {

namespace {

constexpr std::size_t kFirstGetterCandidateIndex = 5;

std::atomic<RadioAutoProbe*> g_active_probe{nullptr};
std::atomic<std::size_t> g_watcher_borrows{0};

std::string hex64(std::uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::string hex32(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%X", value);
    return buffer;
}

const char* reason_name(std::uint32_t reason_code) {
    switch (reason_code) {
        case 1:
            return "ready_timeout";
        case 2:
            return "active_time_limit";
        case 3:
            return "total_time_limit";
        case 4:
            return "file_limit";
        case 5:
            return "stopped";
        case 6:
            return "native_watch_missing";
        default:
            return "periodic";
    }
}

bool known_ready(std::uint32_t state, std::uint32_t known) noexcept {
    if ((known & kAutoProbeKnownBlocking) == 0) {
        return false;
    }
    return (state & known & kAutoProbeKnownBlocking) == 0;
}

void on_watch_shared(std::uint64_t id, const std::uint64_t* args, int argc,
                     const std::uint64_t* ret) {
    g_watcher_borrows.fetch_add(1, std::memory_order_acq_rel);
    RadioAutoProbe* probe = g_active_probe.load(std::memory_order_acquire);
    if (probe != nullptr) {
        for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
            if (kAutoProbeCandidates[index].id == id) {
                const int retc =
                    kAutoProbeCandidates[index].known_return_cells > 0 && ret != nullptr ? 1 : 0;
                probe->on_watch(index, id, args, argc, ret, retc);
                break;
            }
        }
    }
    g_watcher_borrows.fetch_sub(1, std::memory_order_release);
}

}  // namespace

std::string format_auto_probe_ready(const AutoProbeConfig& config) {
    return "event=radio_auto_probe_ready sdk=v0.37.0 opt_in=installed_as_asi"
           " ready_timeout_ms=" + std::to_string(config.ready_timeout_ms) +
           " active_duration_ms=" + std::to_string(config.active_duration_ms) +
           " total_duration_ms=" + std::to_string(config.total_duration_ms) +
           " session_max_lines=" + std::to_string(config.session_max_lines) +
           " session_max_bytes=" + std::to_string(config.session_max_bytes) +
           " passive_native_watch=yes active_native_calls=no"
           " candidate_raw_only=yes trusted_playback_identity=no";
}

std::string format_auto_probe_watch(std::size_t index,
                                    const AutoProbeCandidate& candidate,
                                    bool registered) {
    return "event=radio_auto_probe_watch index=" + std::to_string(index) +
           " name=" + candidate.name +
           " native_id=" + hex64(candidate.id) +
           " known_return_cells=" + std::to_string(candidate.known_return_cells) +
           " max_arg_cells=" + std::to_string(candidate.max_arg_cells) +
           " registered=" + (registered ? "yes" : "no");
}

std::string format_auto_probe_summary(const AutoProbeCounters& counters,
                                      std::uint64_t host_monotonic_ms,
                                      std::uint32_t reason_code,
                                      std::uint32_t status_state,
                                      std::uint32_t status_known) {
    std::string text = "event=radio_auto_probe_summary reason=" +
                       std::string(reason_name(reason_code)) +
                       " ms=" + std::to_string(host_monotonic_ms) +
                       " st=" + hex32(status_state) +
                       " kn=" + hex32(status_known) +
                       " obs=" +
                       std::to_string(counters.observations.load(std::memory_order_relaxed)) +
                       " rec=" +
                       std::to_string(counters.recorded.load(std::memory_order_relaxed)) +
                       " d=" +
                       std::to_string(counters.dropped.load(std::memory_order_relaxed)) +
                       " b=" +
                       std::to_string(counters.file_bytes.load(std::memory_order_relaxed)) +
                       " logok=" +
                       std::to_string(counters.mod_log_accepted.load(std::memory_order_relaxed)) +
                       " logref=" +
                       std::to_string(counters.mod_log_refused.load(std::memory_order_relaxed)) +
                       " h=";
    for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
        if (index != 0) {
            text += ",";
        }
        text += std::to_string(counters.hits[index].load(std::memory_order_relaxed));
    }
    return text;
}

std::string format_auto_probe_event(const AutoProbeWatchEvent& event,
                                    std::uint64_t seq,
                                    std::uint32_t station_hash,
                                    std::uint32_t game_state,
                                    std::uint32_t game_state_known) {
    const char* name = "";
    for (const auto& candidate : kAutoProbeCandidates) {
        if (candidate.id == event.id) {
            name = candidate.name;
            break;
        }
    }
    std::string text = "event=radio_auto_probe_watch seq=" + std::to_string(seq) +
                       " host_monotonic_ms=" + std::to_string(event.host_monotonic_ms) +
                       " name=" + name +
                       " native_id=" + hex64(event.id) +
                       " station=" + std::to_string(station_hash) +
                       " game_state=" + hex32(game_state) +
                       " game_state_known=" + hex32(game_state_known);
    const int arg_count = std::min(event.argc, static_cast<int>(kAutoProbeMaxArgCells));
    for (int index = 0; index < arg_count; ++index) {
        text += " arg" + std::to_string(index) + "=" +
                std::to_string(event.args[static_cast<std::size_t>(index)]);
    }
    text += " argc=" + std::to_string(event.argc);
    if (event.retc > 0) {
        text += " ret=" + std::to_string(event.ret[0]) +
                " retc=" + std::to_string(event.retc);
    } else {
        text += " retc=0";
    }
    text += " candidate_raw_only=yes pointer_deref=no trusted_playback_identity=no";
    return text;
}

RadioAutoProbe::RadioAutoProbe(AutoProbeHost host, AutoProbeConfig config,
                               AutoProbeCounters& counters)
    : host_(host), config_(config), counters_(counters) {}

RadioAutoProbe::~RadioAutoProbe() {
    RadioAutoProbe* expected = this;
    if (g_active_probe.compare_exchange_strong(expected, nullptr,
                                               std::memory_order_acq_rel)) {
        while (g_watcher_borrows.load(std::memory_order_acquire) != 0) {
            std::this_thread::yield();
        }
    }
}

bool RadioAutoProbe::watch_native(std::uint64_t id, AutoProbeWatcherFn watcher) {
    if (host_.native_watch == nullptr || watcher == nullptr) {
        return false;
    }
    g_active_probe.store(this, std::memory_order_release);
    return host_.native_watch(id, watcher) != 0;
}

std::size_t RadioAutoProbe::event_byte_limit() const noexcept {
    constexpr std::size_t kSummaryReserveBytes = kAutoProbeMaxLogLineBytes + 1;
    if (config_.session_max_bytes <= kSummaryReserveBytes) {
        return 0;
    }
    return config_.session_max_bytes - kSummaryReserveBytes;
}

std::size_t RadioAutoProbe::event_line_limit() const noexcept {
    return config_.session_max_lines > 1 ? config_.session_max_lines - 1 : 0;
}

bool RadioAutoProbe::emit(const std::string& line, bool reserve_for_summary) {
    if (line.empty() || line.size() > kAutoProbeMaxLogLineBytes ||
        host_.emit_line == nullptr) {
        return false;
    }
    const std::size_t byte_limit =
        reserve_for_summary ? config_.session_max_bytes : event_byte_limit();
    const std::size_t line_limit =
        reserve_for_summary ? config_.session_max_lines : event_line_limit();
    const std::size_t current = counters_.file_bytes.load(std::memory_order_relaxed);
    const std::size_t lines = counters_.lines.load(std::memory_order_relaxed);
    const std::size_t needed = line.size() + 1;
    if (lines >= line_limit || current + needed > byte_limit) {
        if (!reserve_for_summary) {
            event_budget_exhausted_ = true;
        }
        return false;
    }
    const bool accepted = host_.emit_line(line.data(), line.size(), host_.context);
    if (accepted) {
        counters_.mod_log_accepted.fetch_add(1, std::memory_order_relaxed);
    } else {
        counters_.mod_log_refused.fetch_add(1, std::memory_order_relaxed);
    }
    counters_.lines.fetch_add(1, std::memory_order_relaxed);
    counters_.file_bytes.fetch_add(needed, std::memory_order_relaxed);
    return true;
}

bool RadioAutoProbe::is_duplicate_getter(const AutoProbeWatchEvent& event) {
    std::size_t candidate_index = kAutoProbeCandidates.size();
    for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
        if (kAutoProbeCandidates[index].id == event.id) {
            candidate_index = index;
            break;
        }
    }
    if (candidate_index < kFirstGetterCandidateIndex ||
        candidate_index >= kAutoProbeCandidates.size() ||
        event.retc <= 0) {
        return false;
    }

    for (auto& entry : getter_cache_) {
        if (!entry.valid || entry.id != event.id || entry.argc != event.argc ||
            entry.args != event.args) {
            continue;
        }
        const bool duplicate = entry.ret == event.ret[0];
        entry.ret = event.ret[0];
        return duplicate;
    }

    GetterCacheEntry& entry = getter_cache_[getter_cache_next_];
    getter_cache_next_ = (getter_cache_next_ + 1) % kGetterCacheCapacity;
    entry.valid = true;
    entry.id = event.id;
    entry.ret = event.ret[0];
    entry.args = event.args;
    entry.argc = event.argc;
    return false;
}

void RadioAutoProbe::on_watch(std::size_t index, std::uint64_t id,
                              const std::uint64_t* args, int argc,
                              const std::uint64_t* ret, int retc) {
    if (!active_.load(std::memory_order_acquire) ||
        index >= kAutoProbeCandidates.size() ||
        kAutoProbeCandidates[index].id != id) {
        return;
    }
    counters_.observations.fetch_add(1, std::memory_order_relaxed);
    counters_.hits[index].fetch_add(1, std::memory_order_relaxed);
    if (queue_lock_.test_and_set(std::memory_order_acquire)) {
        counters_.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (queue_size_ == kAutoProbeQueueCapacity) {
        queue_lock_.clear(std::memory_order_release);
        counters_.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    AutoProbeWatchEvent event;
    event.id = id;
    event.host_monotonic_ms = host_.monotonic_ms != nullptr
                                  ? host_.monotonic_ms(host_.context)
                                  : 0;
    event.argc = argc < 0 ? 0 : argc;
    event.retc = retc < 0 ? 0 : retc;
    const int arg_count = std::min(event.argc, static_cast<int>(kAutoProbeMaxArgCells));
    if (args != nullptr) {
        for (int arg_index = 0; arg_index < arg_count; ++arg_index) {
            event.args[static_cast<std::size_t>(arg_index)] =
                args[static_cast<std::size_t>(arg_index)];
        }
    }
    if (kAutoProbeCandidates[index].known_return_cells > 0 && ret != nullptr &&
        event.retc > 0) {
        event.ret[0] = ret[0];
        event.retc = 1;
    } else {
        event.retc = 0;
    }
    queue_[queue_tail_] = event;
    queue_tail_ = (queue_tail_ + 1) % kAutoProbeQueueCapacity;
    ++queue_size_;
    queue_lock_.clear(std::memory_order_release);
}

bool RadioAutoProbe::flush_events(std::uint64_t) {
    std::array<AutoProbeWatchEvent, kAutoProbeMaxEventsPerTick> batch{};
    std::size_t batch_size = 0;
    if (queue_lock_.test_and_set(std::memory_order_acquire)) {
        return false;
    }
    while (batch_size < kAutoProbeMaxEventsPerTick && queue_size_ > 0) {
        batch[batch_size++] = queue_[queue_head_];
        queue_head_ = (queue_head_ + 1) % kAutoProbeQueueCapacity;
        --queue_size_;
    }
    queue_lock_.clear(std::memory_order_release);
    if (batch_size == 0) {
        return false;
    }
    const std::uint32_t station = host_.station_hash != nullptr
                                      ? host_.station_hash(host_.context)
                                      : 0;
    for (std::size_t index = 0; index < batch_size; ++index) {
        if (is_duplicate_getter(batch[index])) {
            counters_.dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const std::uint64_t seq =
            counters_.recorded.load(std::memory_order_relaxed) + 1;
        if (emit(format_auto_probe_event(batch[index], seq, station, last_state_, last_known_),
                 false)) {
            counters_.recorded.fetch_add(1, std::memory_order_relaxed);
        } else {
            counters_.dropped.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return true;
}

void RadioAutoProbe::discard_pending() {
    if (queue_lock_.test_and_set(std::memory_order_acquire)) {
        return;
    }
    const std::size_t pending = queue_size_;
    queue_head_ = 0;
    queue_tail_ = 0;
    queue_size_ = 0;
    queue_lock_.clear(std::memory_order_release);
    if (pending != 0) {
        counters_.dropped.fetch_add(pending, std::memory_order_relaxed);
    }
}

void RadioAutoProbe::finish(std::uint32_t reason_code, std::uint64_t now) {
    if (phase_ == Phase::kStopped) {
        return;
    }
    const bool was_active = active_.exchange(false, std::memory_order_acq_rel);
    phase_ = Phase::kStopped;
    finish_reason_code_ = reason_code;
    if (was_active) {
        for (int batch = 0; batch < 4; ++batch) {
            if (!flush_events(now)) {
                break;
            }
        }
        discard_pending();
        emit(format_auto_probe_summary(counters_, now, reason_code,
                                       last_state_, last_known_),
             true);
    }
}

void RadioAutoProbe::tick() {
    if (phase_ == Phase::kStopped || host_.monotonic_ms == nullptr) {
        return;
    }
    const std::uint64_t now = host_.monotonic_ms(host_.context);
    last_state_ = host_.game_state != nullptr ? host_.game_state(&last_known_, host_.context) : 0;
    if (event_budget_exhausted_ ||
        counters_.file_bytes.load(std::memory_order_relaxed) >= event_byte_limit() ||
        counters_.lines.load(std::memory_order_relaxed) >= event_line_limit()) {
        finish(4, now);
        return;
    }
    if (phase_ == Phase::kWaitingForReady) {
        if (ready_started_ms_ == 0) {
            ready_started_ms_ = now;
        }
        const bool ready = known_ready(last_state_, last_known_);
        const bool timed_out =
            config_.ready_timeout_ms != 0 &&
            now >= ready_started_ms_ &&
            now - ready_started_ms_ >= config_.ready_timeout_ms;
        if (!ready && !timed_out) {
            return;
        }
        phase_ = Phase::kActive;
        active_started_ms_ = now;
        total_started_ms_ = now;
        last_status_ms_ = now;
        active_.store(true, std::memory_order_release);
        emit(format_auto_probe_ready(config_), false);
        if (!ready) {
            emit("event=radio_auto_probe_degraded degraded=ready_timeout"
                 " game_state=" + hex32(last_state_) +
                 " game_state_known=" + hex32(last_known_),
                 false);
            emit(format_auto_probe_summary(counters_, now, 1,
                                           last_state_, last_known_),
                 false);
        }
        if (host_.native_watch == nullptr) {
            emit("event=radio_auto_probe_degraded degraded=native_watch_missing"
                 " passive_native_watch=no",
                 false);
            finish(6, now);
            return;
        }
        for (std::size_t index = 0; index < kAutoProbeCandidates.size(); ++index) {
            const auto& candidate = kAutoProbeCandidates[index];
            const bool exists = host_.native_exists == nullptr ||
                                host_.native_exists(candidate.id, host_.context);
            const bool registered = exists && watch_native(candidate.id, &on_watch_shared);
            emit(format_auto_probe_watch(index, candidate, registered), false);
            if (!registered) {
                emit("event=radio_auto_probe_degraded degraded=watch_registration_failed"
                     " name=" + std::string(candidate.name) +
                     " native_id=" + hex64(candidate.id),
                     false);
            }
        }
        return;
    }

    flush_events(now);
    if (event_budget_exhausted_) {
        finish(4, now);
        return;
    }
    if (config_.active_duration_ms != 0 && now >= active_started_ms_ &&
        now - active_started_ms_ >= config_.active_duration_ms) {
        finish(2, now);
        return;
    }
    if (config_.total_duration_ms != 0 && now >= total_started_ms_ &&
        now - total_started_ms_ >= config_.total_duration_ms) {
        finish(3, now);
        return;
    }
    if (config_.status_interval_ms != 0 && now >= last_status_ms_ &&
        now - last_status_ms_ >= config_.status_interval_ms) {
        last_status_ms_ = now;
        emit(format_auto_probe_summary(counters_, now, 0,
                                       last_state_, last_known_),
             false);
    }
    if (counters_.file_bytes.load(std::memory_order_relaxed) >= event_byte_limit() ||
        counters_.lines.load(std::memory_order_relaxed) >= event_line_limit()) {
        finish(4, now);
    }
}

void RadioAutoProbe::stop() {
    if (phase_ == Phase::kStopped) {
        return;
    }
    const std::uint64_t now = host_.monotonic_ms != nullptr
                                  ? host_.monotonic_ms(host_.context)
                                  : 0;
    finish(5, now);
}

}  // namespace leonidaradio::radio
