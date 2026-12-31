#include "runtime/plugin_runtime.hpp"

#include "runtime/hud_owner.hpp"
#include "runtime/hud_presentation_coordinator.hpp"
#include "runtime/runtime_diagnostics_sampler.hpp"
#include "leonidaradio/radio/radio_playback.hpp"
#include "runtime/lifecycle_log.hpp"

#include "main.h"
#include "platform/environment_capabilities.hpp"
#include "platform/hook_version.hpp"
#include "platform/monotonic_clock.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::runtime {

namespace {

constexpr uint64_t kCapabilityRefreshIntervalMs = 250;
constexpr uint64_t kDiagnosticsRefreshIntervalMs = 500;
constexpr uint64_t kRadioRefreshIntervalMs = 250;
constexpr size_t kMaximumCapabilityFailures = 3;
constexpr DWORD kWorkerAppendRetryMs = 500;
constexpr size_t kPathCapacity = 1024;

enum class State {
    fresh,
    initializing,
    running,
    failed,
    stopped,
};

struct HostApi {
    using HookVersionFn = uint32_t (*)();
    using LogLineFn = void (*)(const char*);
    using RadioStationFn = uint32_t (*)();

    HookVersionFn hook_version = nullptr;
    LogLineFn log_line = nullptr;
    RadioStationFn radio_station_now = nullptr;
    HMODULE module = nullptr;
};

struct WorkerState {
    HANDLE signal = nullptr;
    HANDLE instance_mutex = nullptr;
    wchar_t current_path[kPathCapacity]{};
    wchar_t rotated_path[kPathCapacity]{};
    std::atomic<bool> reload_requested{false};
    std::atomic<bool> running_when_signaled{false};
};

// Exactly one lifecycle worker owns an extra module reference. A reload
// callback only publishes a flag and signals a pre-created event. The worker
// writes the final non-blocking notice, then releases that final reference
// with FreeLibraryAndExitThread so it never returns into an unloaded module.
std::atomic<bool> g_instance_claimed{false};
std::atomic<WorkerState*> g_worker{nullptr};
std::unique_ptr<LifecycleLog> g_log;
HostApi g_host;
std::atomic<State> g_state{State::fresh};
std::unique_ptr<platform::EnvironmentCapabilityMonitor> g_capabilities;
std::unique_ptr<HudOwner> g_hud;
bool g_hud_started = false;
std::unique_ptr<HudPresentationCoordinator> g_coordinator;
bool g_coordinator_started = false;
RuntimeDiagnosticsSampler g_diagnostics_sampler;
std::unique_ptr<radio::RadioProvider> g_radio_provider;
uint64_t g_next_radio_retry = 0;
uint64_t g_radio_sample_sequence = 0;
uint32_t g_radio_last_station = 0;
bool g_radio_had_sample = false;
bool g_radio_was_available = false;
uint64_t g_next_capability_retry = 0;
uint64_t g_next_diagnostics_refresh = 0;
bool g_capability_failure_reported = false;
size_t g_capability_failures = 0;

HostApi resolve_host() noexcept {
    HostApi host;
    HMODULE vicehook = GetModuleHandleW(L"ViceHook.dll");
    if (vicehook == nullptr) {
        return host;
    }
    host.module = vicehook;
    host.hook_version = reinterpret_cast<HostApi::HookVersionFn>(
        GetProcAddress(vicehook, "getHookVersion"));
    host.log_line = reinterpret_cast<HostApi::LogLineFn>(
        GetProcAddress(vicehook, "logLine"));
    host.radio_station_now = reinterpret_cast<HostApi::RadioStationFn>(
        GetProcAddress(vicehook, "radioStationNow"));
    return host;
}

void forward_to_host(const HostApi& host, std::string_view line) noexcept {
    if (host.log_line == nullptr) {
        return;
    }
    try {
        const std::string forwarded = "LeonidaRadio: " + std::string(line);
        host.log_line(forwarded.c_str());
    } catch (...) {
    }
}

void emit_capability_lines(const HostApi& host, const std::vector<std::string>& lines) noexcept {
    for (const std::string& line : lines) {
        if (g_log != nullptr) {
            g_log->append(line);
        }
        forward_to_host(host, line);
    }
}

void report_capability_failure(const HostApi& host) noexcept {
    try {
        const std::string failure =
            "event=capability kind=diagnostic result=failed reason=unexpected_exception";
        emit_capability_lines(host, {failure});
    } catch (...) {
    }
}

bool radio_station_available(const platform::EnvironmentCapabilityMonitor& monitor) noexcept {
    for (const platform::HostFeatureReport& feature : monitor.report().host_features) {
        if (feature.feature == "radioStationNow") {
            return feature.status == platform::FeatureStatus::available;
        }
    }
    return false;
}

bool radio_station_effectively_available(const HostApi& host,
                                         const platform::EnvironmentCapabilityMonitor& monitor) noexcept {
    return host.radio_station_now != nullptr && radio_station_available(monitor);
}

void invalidate_radio_on_capability_loss(const HostApi& host, bool available) noexcept {
    if (available) {
        g_radio_was_available = true;
        return;
    }
    if (!g_radio_was_available) {
        return;
    }
    g_radio_was_available = false;
    try {
        if (g_radio_provider) {
            g_radio_provider->invalidate();
            const std::string line = g_radio_provider->diagnostics();
            if (g_log != nullptr) {
                g_log->append(line);
            }
            forward_to_host(host, line);
        }
    } catch (...) {
    }
    g_radio_had_sample = false;
    g_radio_last_station = 0;
    g_next_radio_retry = 0;
}

void refresh_radio_on_tick(const HostApi& host) noexcept {
    if (g_state.load(std::memory_order_acquire) != State::running || !g_capabilities) {
        return;
    }
    const bool available = radio_station_effectively_available(host, *g_capabilities);
    invalidate_radio_on_capability_loss(host, available);
    if (!available) {
        return;
    }
    try {
        const uint64_t now = platform::monotonic_milliseconds();
        if (g_radio_provider && now < g_next_radio_retry) {
            return;
        }
        g_next_radio_retry = now + kRadioRefreshIntervalMs;
        if (!g_radio_provider) {
            g_radio_provider = std::make_unique<radio::RadioProvider>(
                g_capabilities->report().environment.game_build.value_or(""), 1);
        }
        radio::RawPlaybackObservation raw;
        raw.sample_sequence = ++g_radio_sample_sequence;
        raw.host_monotonic_ms = now;
        raw.selection.station_hash = host.radio_station_now();
        raw.selection.radio_powered = false;
        raw.selection.retuning = false;
        // The public SDK export only identifies the selected station. It is
        // not evidence of audible playback, recording identity, or progress.
        const radio::ProviderReport report = g_radio_provider->observe(raw);
        if (g_radio_had_sample && report.selection.station_hash == g_radio_last_station &&
            report.generation == g_radio_provider->report().generation &&
            report.state == radio::ReportState::invalid_state) {
            return;
        }
        g_radio_last_station = report.selection.station_hash;
        g_radio_had_sample = true;
        const std::string line = g_radio_provider->diagnostics();
        if (g_log != nullptr) {
            g_log->append(line);
        }
        forward_to_host(host, line);
    } catch (...) {
        if (g_radio_provider) {
            g_radio_provider->invalidate();
        }
        g_radio_provider.reset();
        g_radio_was_available = false;
        g_radio_had_sample = false;
        g_radio_last_station = 0;
    }
}

void refresh_capabilities_on_tick(const HostApi& host) noexcept {
    if (g_state.load(std::memory_order_acquire) != State::running) {
        return;
    }
    try {
        const uint64_t now = platform::monotonic_milliseconds();
        if (now < g_next_capability_retry) {
            return;
        }
        // Set the next deadline before invoking host code, so an unexpected
        // feature result cannot cause another round on the next tick.
        g_next_capability_retry = now + kCapabilityRefreshIntervalMs;
        std::vector<std::string> lines;
        if (!g_capabilities) {
            auto monitor = std::make_unique<platform::EnvironmentCapabilityMonitor>(
                host.module, LEONIDARADIO_PLUGIN_VERSION);
            lines = platform::format_capability_log_lines(monitor->report());
            g_capabilities = std::move(monitor);
        } else {
            lines = g_capabilities->poll();
        }
        g_capability_failures = 0;
        g_capability_failure_reported = false;
        if (!lines.empty()) {
            emit_capability_lines(host, lines);
        }
    } catch (...) {
        ++g_capability_failures;
        if (g_capabilities && g_capability_failures < kMaximumCapabilityFailures) {
            return;
        }
        g_capabilities.reset();
        g_capability_failures = 0;
        invalidate_radio_on_capability_loss(host, false);
        if (!g_capability_failure_reported) {
            g_capability_failure_reported = true;
            report_capability_failure(host);
        }
    }
}

void hud_log_sink(void* context, const char* line) noexcept {
    if (line == nullptr) {
        return;
    }
    try {
        if (g_log != nullptr) {
            g_log->append(line);
        }
        if (context != nullptr) {
            forward_to_host(*static_cast<const HostApi*>(context), line);
        }
    } catch (...) {
    }
}

void log_owner_unavailable() noexcept {
    constexpr char kOwnerUnavailable[] = "event=hud result=failed reason=owner_unavailable";
    if (g_log != nullptr) {
        g_log->append(kOwnerUnavailable);
    }
    forward_to_host(g_host, kOwnerUnavailable);
}

void start_production_hud(HMODULE module) noexcept {
    try {
        g_hud = std::make_unique<HudOwner>();
    } catch (...) {
        g_hud.reset();
        log_owner_unavailable();
        return;
    }
    if (!g_hud->start(module, &hud_log_sink, &g_host)) {
        g_hud.reset();
        log_owner_unavailable();
    }
}

void start_production_hud_once(HMODULE module) noexcept {
    if (g_state.load(std::memory_order_acquire) != State::running ||
        g_hud_started) {
        return;
    }
    g_hud_started = true;
    start_production_hud(module);
}

void start_shared_presentation_once(HMODULE module) noexcept {
    if (g_state.load(std::memory_order_acquire) != State::running ||
        g_coordinator_started) {
        return;
    }
    if (g_hud == nullptr) {
        return;
    }
    const std::shared_ptr<hud::HudOverlay> overlay = g_hud->overlay();
    if (overlay == nullptr) {
        return;
    }
    g_coordinator_started = true;
    try {
        auto coordinator = std::make_unique<HudPresentationCoordinator>();
        if (!coordinator->start_with_production_resources(
                module, overlay, &hud_log_sink, &g_host)) {
            hud_log_sink(
                &g_host,
                "event=settings result=failed reason=coordinator_start_failed");
            return;
        }
        g_coordinator = std::move(coordinator);
    } catch (...) {
        hud_log_sink(
            &g_host,
            "event=settings result=failed reason=coordinator_start_failed");
    }
}

void refresh_runtime_diagnostics_on_tick() noexcept {
    if (g_state.load(std::memory_order_acquire) != State::running ||
        g_coordinator == nullptr) {
        return;
    }
    try {
        const uint64_t now = platform::monotonic_milliseconds();
        if (now < g_next_diagnostics_refresh) {
            return;
        }
        g_next_diagnostics_refresh = now + kDiagnosticsRefreshIntervalMs;
        std::shared_ptr<settings::SettingsController> controller =
            g_coordinator->settings_controller().lock();
        if (controller == nullptr) {
            return;
        }

        RuntimeDiagnosticsInputs inputs;
        if (g_capabilities) {
            inputs.capabilities = &g_capabilities->report();
        }
        std::optional<hud::HudOverlayDiagnostics> hud;
        if (g_hud) {
            hud = g_hud->diagnostics().overlay;
            inputs.hud = &*hud;
        }
        const QueryDiagnostics queries =
            g_coordinator->query_diagnostics();
        inputs.queries = &queries;
        const settings::ResourceSnapshot resources =
            g_coordinator->resource_snapshot();
        inputs.resources = &resources;

        controller->publish_runtime_diagnostics(
            g_diagnostics_sampler.sample(now, inputs));
    } catch (...) {
    }
}

void report_failed_initialization(
    const HostApi& host,
    std::string_view reason,
    std::string_view hook_text) noexcept {
    try {
        const std::string line =
            "event=init result=failed reason=" + std::string(reason) +
            " hook=" + std::string(hook_text);
        forward_to_host(host, line);
    } catch (...) {
    }
}

bool copy_path(wchar_t (&target)[kPathCapacity], const std::wstring& source) noexcept {
    if (source.empty() || source.size() >= std::size(target)) {
        return false;
    }
    for (size_t index = 0; index <= source.size(); ++index) {
        target[index] = source[index];
    }
    return true;
}

DWORD WINAPI lifecycle_worker(void* raw) noexcept {
    WorkerState* state = static_cast<WorkerState*>(raw);
    try {
    for (;;) {
        const DWORD wait = WaitForSingleObject(state->signal, INFINITE);
        if (wait != WAIT_OBJECT_0) {
            break;
        }
        const bool reload = state->reload_requested.exchange(false, std::memory_order_acq_rel);
        if (!reload) {
            continue;
        }
        const bool write_shutdown = state->running_when_signaled.load(std::memory_order_acquire);
        if (write_shutdown) {
            constexpr char kShutdown[] = "event=shutdown result=ok reason=reload";
            append_timestamped_entry(
                state->instance_mutex,
                state->current_path,
                state->rotated_path,
                kShutdown,
                std::size(kShutdown) - 1,
                kWorkerAppendRetryMs);
        }
        break;
    }
    } catch (...) {
    }

    if (state->instance_mutex != nullptr) {
        CloseHandle(state->instance_mutex);
        state->instance_mutex = nullptr;
    }
    if (state->signal != nullptr) {
        CloseHandle(state->signal);
        state->signal = nullptr;
    }
    g_worker.store(nullptr, std::memory_order_release);
    delete state;

    HMODULE module = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&lifecycle_worker),
            &module)) {
        FreeLibraryAndExitThread(module, 0);
    }
    return 0;
}

void release_worker_on_start_failure(WorkerState* state) noexcept {
    if (state == nullptr) {
        return;
    }
    if (state->instance_mutex != nullptr) {
        CloseHandle(state->instance_mutex);
        state->instance_mutex = nullptr;
    }
    if (state->signal != nullptr) {
        CloseHandle(state->signal);
        state->signal = nullptr;
    }
    delete state;
}

bool start_worker(WorkerState*& out_worker) noexcept {
    auto* state = new (std::nothrow) WorkerState();
    if (state == nullptr) {
        return false;
    }
    state->signal = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const bool has_log_paths = g_log != nullptr;
    if (state->signal == nullptr ||
        (has_log_paths &&
            (!copy_path(state->current_path, g_log->current_path()) ||
                !copy_path(state->rotated_path, g_log->rotated_path()) ||
                (state->instance_mutex = g_log->duplicate_instance_mutex()) == nullptr))) {
        release_worker_on_start_failure(state);
        return false;
    }
    g_worker.store(state, std::memory_order_release);
    const HANDLE thread = CreateThread(
        nullptr,
        0,
        lifecycle_worker,
        state,
        CREATE_SUSPENDED,
        nullptr);
    if (thread == nullptr) {
        g_worker.store(nullptr, std::memory_order_release);
        release_worker_on_start_failure(state);
        return false;
    }
    // Give the worker its own module hold without changing the load count the
    // simulated or real ViceHook later releases for this load.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&lifecycle_worker),
            &self)) {
        TerminateThread(thread, 1);
        CloseHandle(thread);
        g_worker.store(nullptr, std::memory_order_release);
        release_worker_on_start_failure(state);
        return false;
    }
    ResumeThread(thread);
    CloseHandle(thread);
    out_worker = state;
    return true;
}

void start_failure_worker(std::string_view reason, std::string_view hook_text) noexcept {
    report_failed_initialization(g_host, reason, hook_text);
    g_state.store(State::failed);
}

void signal_reload(WorkerState& state, bool running) noexcept {
    state.running_when_signaled.store(running, std::memory_order_release);
    state.reload_requested.store(true, std::memory_order_release);
    SetEvent(state.signal);
}

void initialize_once(HMODULE module) noexcept {
    State expected = State::fresh;
    if (!g_state.compare_exchange_strong(expected, State::initializing)) {
        return;
    }
    if (g_instance_claimed.exchange(true, std::memory_order_acq_rel)) {
        g_state.store(State::failed);
        return;
    }

    g_host = resolve_host();
    std::string hook_text = "unknown";
    bool supported_version = true;
    if (g_host.hook_version != nullptr) {
        const uint32_t version = g_host.hook_version();
        hook_text = platform::format_hook_version(version);
        supported_version = platform::is_supported_hook_version(version);
    }

    std::unique_ptr<LifecycleLog> log;
    try {
        log = std::make_unique<LifecycleLog>();
    } catch (...) {
        start_failure_worker("unexpected_exception", hook_text);
        return;
    }
    if (!log->prepare(module) || !log->ensure_ready()) {
        start_failure_worker("log_unavailable", hook_text);
        return;
    }
    if (!supported_version) {
        log->append(
            "event=init result=failed reason=unsupported_vicehook hook=" + hook_text);
        start_failure_worker("unsupported_vicehook", hook_text);
        return;
    }

    const std::string initialized =
        "event=init result=ok hook=" + hook_text + " compatible=yes";
    g_log = std::move(log);
    WorkerState* worker = nullptr;
    if (!start_worker(worker)) {
        g_log->append(
            "event=init result=failed reason=worker_unavailable hook=" + hook_text);
        g_log.reset();
        start_failure_worker("worker_unavailable", hook_text);
        return;
    }
    if (!g_log->append(initialized)) {
        g_log.reset();
        signal_reload(*worker, false);
        start_failure_worker("log_write_failed", hook_text);
        return;
    }
    g_state.store(State::running);
    forward_to_host(g_host, initialized);
}

}  // namespace

void run_script(HMODULE module) noexcept {
    initialize_once(module);
    for (;;) {
        scriptWait(0);
        refresh_capabilities_on_tick(g_host);
        start_production_hud_once(module);
        start_shared_presentation_once(module);
        refresh_radio_on_tick(g_host);
        refresh_runtime_diagnostics_on_tick();
    }
}

void shutdown() noexcept {
    if (g_coordinator) {
        g_coordinator->request_stop();
        g_coordinator.reset();
    }
    if (g_hud) {
        g_hud->request_stop();
        g_hud.reset();
    }
    if (g_radio_provider) {
        g_radio_provider->invalidate();
    }
    g_radio_provider.reset();
    g_radio_had_sample = false;
    g_radio_last_station = 0;
    g_next_radio_retry = 0;
    g_radio_sample_sequence = 0;
    g_radio_was_available = false;
    g_diagnostics_sampler = RuntimeDiagnosticsSampler{};
    g_next_diagnostics_refresh = 0;
    g_capabilities.reset();
    g_capability_failure_reported = false;
    g_capability_failures = 0;
    g_next_capability_retry = 0;
    const State state = g_state.exchange(State::stopped);
    const bool running = state == State::running;
    WorkerState* worker = g_worker.load(std::memory_order_acquire);
    if (worker != nullptr) {
        signal_reload(*worker, running);
    }
}

}  // namespace leonidaradio::runtime
