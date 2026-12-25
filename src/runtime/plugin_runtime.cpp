#include "runtime/plugin_runtime.hpp"

#include "main.h"
#include "platform/environment_capabilities.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace leonidaradio::runtime {

namespace {

constexpr uint32_t kMinimumSupportedHookVersion = 0x001F00u;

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

    HookVersionFn hook_version = nullptr;
    LogLineFn log_line = nullptr;
    HMODULE module = nullptr;
};

HostApi g_host;
std::atomic<State> g_state{State::fresh};
std::ofstream* g_log = nullptr;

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
    return host;
}

std::string format_hook_version(uint32_t version) {
    char text[32];
    const int length = std::snprintf(
        text,
        sizeof(text),
        "%u.%u.%u",
        (version >> 16) & 0xFFu,
        (version >> 8) & 0xFFu,
        version & 0xFFu);
    return length > 0 ? std::string(text, static_cast<size_t>(length)) : std::string("unknown");
}

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t raw = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_s(&utc, &raw);
    char text[32];
    const size_t length = std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(text, length);
}

void forward_to_host(const HostApi& host, const std::string& line) noexcept {
    if (host.log_line == nullptr) {
        return;
    }
    const std::string forwarded = "LeonidaRadio: " + line;
    host.log_line(forwarded.c_str());
}

bool write_log_line(std::ofstream& log, const std::string& line) noexcept {
    try {
        log << timestamp() << ' ' << line << '\n';
        log.flush();
        return log.good();
    } catch (...) {
        return false;
    }
}

void write_capability_diagnostics(const HostApi& host) noexcept {
    try {
        const platform::CapabilityReport report =
            platform::probe_environment_capabilities(host.module, LEONIDARADIO_PLUGIN_VERSION);
        const std::vector<std::string> lines = platform::format_capability_log_lines(report);
        for (const std::string& line : lines) {
            if (g_log != nullptr) {
                write_log_line(*g_log, line);
            }
            forward_to_host(host, line);
        }
    } catch (...) {
        const std::string failure =
            "event=capability kind=diagnostic result=failed reason=unexpected_exception";
        if (g_log != nullptr) {
            write_log_line(*g_log, failure);
        }
        forward_to_host(host, failure);
    }
}

std::filesystem::path module_path(HMODULE module) {
    if (module == nullptr) {
        return {};
    }
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) {
        return {};
    }
    return std::filesystem::path(std::wstring(buffer, length));
}

std::unique_ptr<std::ofstream> open_log_file(HMODULE module, std::filesystem::path& log_path) {
    const std::filesystem::path plugin = module_path(module);
    if (plugin.empty()) {
        return nullptr;
    }
    const std::filesystem::path logs_dir = plugin.parent_path() / L"LeonidaRadio" / L"logs";
    std::error_code error;
    std::filesystem::create_directories(logs_dir, error);
    if (error || !std::filesystem::is_directory(logs_dir, error) || error) {
        return nullptr;
    }
    log_path = logs_dir / L"leonidaradio.log";
    auto log = std::make_unique<std::ofstream>();
    log->open(log_path, std::ios::out | std::ios::app | std::ios::binary);
    if (!log->is_open() || !log->good()) {
        return nullptr;
    }
    return log;
}

void report_failed_initialization(
    const HostApi& host,
    const std::string& reason,
    const std::string& hook_text) noexcept {
    const std::string line =
        "event=init result=failed reason=" + reason + " hook=" + hook_text;
    forward_to_host(host, line);
}

void initialize_once(HMODULE module) noexcept {
    State expected = State::fresh;
    if (!g_state.compare_exchange_strong(expected, State::initializing)) {
        return;
    }

    g_host = resolve_host();
    std::string hook_text = "unknown";
    bool supported_version = true;
    if (g_host.hook_version != nullptr) {
        const uint32_t version = g_host.hook_version();
        hook_text = format_hook_version(version);
        supported_version = version >= kMinimumSupportedHookVersion;
    }

    try {
        std::filesystem::path log_path;
        std::unique_ptr<std::ofstream> opened = open_log_file(module, log_path);

        if (!supported_version) {
            if (opened != nullptr) {
                const std::string failed =
                    "event=init result=failed reason=unsupported_vicehook hook=" + hook_text;
                write_log_line(*opened, failed);
                opened->close();
            }
            report_failed_initialization(g_host, "unsupported_vicehook", hook_text);
            g_state.store(State::failed);
            return;
        }
        if (opened == nullptr) {
            report_failed_initialization(g_host, "log_unavailable", hook_text);
            g_state.store(State::failed);
            return;
        }

        const std::string initialized =
            "event=init result=ok hook=" + hook_text + " compatible=yes";
        if (!write_log_line(*opened, initialized)) {
            opened->close();
            report_failed_initialization(g_host, "log_write_failed", hook_text);
            g_state.store(State::failed);
            return;
        }
        g_log = opened.release();
        g_state.store(State::running);
        forward_to_host(g_host, initialized);
        write_capability_diagnostics(g_host);
    } catch (...) {
        if (g_log != nullptr) {
            g_log->close();
            delete g_log;
            g_log = nullptr;
        }
        report_failed_initialization(g_host, "unexpected_exception", hook_text);
        g_state.store(State::failed);
    }
}

}  // namespace

void run_script(HMODULE module) noexcept {
    initialize_once(module);
    for (;;) {
        scriptWait(0);
    }
}

void shutdown() noexcept {
    const State state = g_state.exchange(State::stopped);
    if (state == State::running) {
        const std::string line = "event=shutdown result=ok reason=reload";
        if (g_log != nullptr) {
            write_log_line(*g_log, line);
            g_log->close();
            delete g_log;
            g_log = nullptr;
        }
        forward_to_host(g_host, line);
        return;
    }
    if (state != State::stopped) {
        forward_to_host(g_host, "event=shutdown result=skipped reason=not_running");
    }
}

}  // namespace leonidaradio::runtime
