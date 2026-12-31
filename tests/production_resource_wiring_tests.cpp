#include "runtime/hud_presentation_coordinator.hpp"
#include "runtime/language_resource_service.hpp"
#include "runtime/supported_resource_identity.hpp"
#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/timeline/timeline_runtime.hpp"

#include "support/local_release_server.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "leonidaradio/hud/overlay.hpp"
#include <miniz.h>

namespace {

namespace fs = std::filesystem;
using namespace leonidaradio::settings;
using leonidaradio::resources::ManagerError;
using leonidaradio::resources::QueryResult;
using leonidaradio::runtime::HudPresentationCoordinator;
using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;
using leonidaradio::runtime::ReleaseSourceOptions;
using leonidaradio::runtime::supported_v142_expected_identities;
using leonidaradio::test_support::LocalReleaseServer;
using leonidaradio::test_support::ReleaseBody;

int failures = 0;

class EnvironmentPending : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK failed at %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::wstring path_to_wide(const fs::path& path) {
    return path.wstring();
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
        nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
            output.data(), size) <= 0) {
        return {};
    }
    return output;
}

void write_file(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
}

fs::path env_path(const char* name) {
    const char* value = std::getenv(name);
    return fs::path(value != nullptr ? value : "");
}

void require_desktop_environment() {
    BOOL enabled = FALSE;
    const HRESULT composition = DwmIsCompositionEnabled(&enabled);
    if (FAILED(composition) || enabled == FALSE) {
        throw EnvironmentPending("DWM composition unavailable");
    }
    const HWINSTA station = GetProcessWindowStation();
    USEROBJECTFLAGS flags{};
    DWORD returned = 0;
    if (station == nullptr ||
        GetUserObjectInformationW(
            station, UOI_FLAGS, &flags, sizeof(flags), &returned) == FALSE ||
        (flags.dwFlags & WSF_VISIBLE) == 0) {
        throw EnvironmentPending("interactive window station unavailable");
    }
}

void activate_window(
    HWND window, std::uint32_t wait_ms = 1200) noexcept {
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground != nullptr
        ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_thread != 0 && foreground_thread != current_thread) {
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
    }
    (void)AllowSetForegroundWindow(ASFW_ANY);
    ShowWindow(window, SW_SHOWNORMAL);
    SetWindowPos(
        window, HWND_TOPMOST, 100, 100, 800, 600, SWP_SHOWWINDOW);
    (void)SetForegroundWindow(window);
    BringWindowToTop(window);
    (void)SetFocus(window);
    const ULONGLONG deadline = GetTickCount64() + wait_ms;
    while (GetForegroundWindow() != window &&
           GetTickCount64() < deadline) {
        Sleep(5);
    }
    if (attached) {
        (void)AttachThreadInput(current_thread, foreground_thread, FALSE);
    }
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(5);
    }
}

template <typename Predicate>
bool wait_until_in_foreground(
    std::uint32_t timeout_ms,
    HWND host_window,
    Predicate&& predicate) {
    ULONGLONG last_activation_attempt = 0;
    return wait_until(timeout_ms, [&]() {
        if (host_window != nullptr &&
            GetForegroundWindow() != host_window) {
            const ULONGLONG now = GetTickCount64();
            if (now - last_activation_attempt >= 100) {
                last_activation_attempt = now;
                activate_window(host_window, 0);
            }
        }
        return predicate();
    });
}

struct CoordinatorSession {
    std::wstring class_name;
    HWND window = nullptr;
    leonidaradio::hud::HudScene initial;
    leonidaradio::hud::HudOverlayOptions options;
    std::unique_ptr<leonidaradio::hud::HudOverlay> overlay;

    explicit CoordinatorSession(const fs::path& font_path) {
        require_desktop_environment();
        class_name = L"LeonidaRadioProductionWiringTest." +
                     std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(this));
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = DefWindowProcW;
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.lpszClassName = class_name.c_str();
        CHECK(RegisterClassExW(&window_class) != 0 ||
              GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        window = CreateWindowExW(
            0, class_name.c_str(), L"LeonidaRadio Production Wiring Test",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 800, 600,
            nullptr, nullptr, window_class.hInstance, nullptr);
        CHECK(window != nullptr);
        activate_window(window);
        Sleep(150);
        if (GetForegroundWindow() != window) {
            throw EnvironmentPending("test host could not obtain foreground desktop");
        }
        initial = leonidaradio::hud::HudScene::first_screen(font_path);
        options.target_window = window;
        options.hold_module_reference = false;
        CHECK(leonidaradio::hud::HudOverlay::start(
                  initial, options, overlay, 5000) ==
              leonidaradio::hud::OverlayError::none);
        CHECK(overlay != nullptr);
        CHECK(wait_until_in_foreground(5000, window, [&]() {
            return overlay->diagnostics().running && overlay->diagnostics().visible;
        }));
    }

    std::shared_ptr<leonidaradio::hud::HudOverlay> shared() {
        return std::shared_ptr<leonidaradio::hud::HudOverlay>(std::move(overlay));
    }

    ~CoordinatorSession() noexcept {
        if (overlay != nullptr) {
            overlay->request_stop();
            (void)overlay->wait_until_exited(5000);
        }
        if (window != nullptr) {
            DestroyWindow(window);
            UnregisterClassW(class_name.c_str(), GetModuleHandleW(nullptr));
        }
    }
};

struct LogCapture {
    std::mutex mutex;
    std::vector<std::string> lines;
};

void capture_log(void* context, const char* line) noexcept {
    if (context == nullptr || line == nullptr) {
        return;
    }
    auto* capture = static_cast<LogCapture*>(context);
    std::lock_guard lock(capture->mutex);
    capture->lines.emplace_back(line);
}

bool captured_contains(LogCapture& capture, const std::string& needle) {
    std::lock_guard lock(capture.mutex);
    for (const auto& line : capture.lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct RealProductionNode {
    fs::path root;
    fs::path dll;
    fs::path companion;
    fs::path font;
    fs::path config;
    HMODULE module = nullptr;

    RealProductionNode(const std::string& scenario, const fs::path& dll_source) {
        const char* temp_value = std::getenv("LEONIDARADIO_PRODUCTION_TEMP_ROOT");
        fs::path temp_root = (temp_value != nullptr && *temp_value != '\0')
            ? fs::path(utf8_to_wide(temp_value))
            : fs::temp_directory_path() / L"leonidaradio-production-wiring";
        std::error_code ignored;
        fs::create_directories(temp_root, ignored);
        root = fs::weakly_canonical(
            temp_root, ignored) /
            ("production-" + scenario + "-" +
             std::to_string(GetCurrentProcessId()));
        fs::remove_all(root, ignored);
        fs::create_directories(root, ignored);
        root = fs::weakly_canonical(root, ignored);
        companion = root / L"LeonidaRadio";
        font = companion / L"fonts" / L"Maple.ttf";
        config = companion / L"config" / L"settings.json";
        dll = root / L"LeonidaRadioProductionFixture.dll";
        fs::create_directories(font.parent_path());
        fs::create_directories(config.parent_path());
        fs::copy_file(dll_source, dll, fs::copy_options::overwrite_existing);
        fs::copy_file(
            env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT") /
                L"demos" / L"hud" / L"Maple.ttf",
            font, fs::copy_options::overwrite_existing);
        write_file(
            config,
            "{\"schema_version\":1,\"ui_language\":\"zh-CN\","
            "\"han_spacing_percent\":-40,\"lyrics_mode\":\"bilingual\","
            "\"bottom_caption_mode\":\"translation\","
            "\"bilingual_order\":\"translation_first\"}\n");
        module = LoadLibraryW(dll.c_str());
        if (module == nullptr) {
            throw std::runtime_error(
                "fixture DLL load failed: " + std::to_string(GetLastError()));
        }
    }

    ~RealProductionNode() noexcept {
        if (module != nullptr) {
            FreeLibrary(module);
            module = nullptr;
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    RealProductionNode(const RealProductionNode&) = delete;
    RealProductionNode& operator=(const RealProductionNode&) = delete;
};

fs::path production_official_root() {
    const char* configured = std::getenv("LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT");
    if (configured != nullptr && *configured != '\0') {
        return fs::path(utf8_to_wide(configured));
    }
    const fs::path repo = env_path("LEONIDARADIO_PRODUCTION_REPO_ROOT");
    std::error_code ignored;
    for (const fs::path& candidate :
         {repo / L".tmp", repo / L".." / L".." / L".tmp"}) {
        if (fs::exists(
                candidate / L"upstream-v1.4.2-check" / L"index.json",
                ignored)) {
            return fs::weakly_canonical(candidate, ignored);
        }
    }
    return repo / L".tmp";
}

bool paths_equal(const std::wstring& left, const std::wstring& right) {
    std::error_code left_error;
    std::error_code right_error;
    const fs::path lhs = fs::weakly_canonical(fs::path(left), left_error);
    const fs::path rhs = fs::weakly_canonical(fs::path(right), right_error);
    if (left_error || right_error) {
        return fs::path(left).lexically_normal() ==
               fs::path(right).lexically_normal();
    }
    return lhs == rhs;
}

const ResourcePackSnapshot* find_pack_by_path(
    const ResourceSnapshot& snapshot,
    const fs::path& path) {
    for (const auto& pack : snapshot.packs) {
        if (paths_equal(pack.path, path_to_wide(path))) {
            return &pack;
        }
    }
    return nullptr;
}

const ResourcePackSnapshot* find_selected_pack(
    const ResourceSnapshot& snapshot) {
    for (const auto& pack : snapshot.packs) {
        if (pack.selected) {
            return &pack;
        }
    }
    return nullptr;
}

std::unique_ptr<HudPresentationCoordinator> start_production_coordinator(
    RealProductionNode& node,
    const std::shared_ptr<leonidaradio::hud::HudOverlay>& overlay,
    LogCapture* logs,
    const ReleaseSourceOptions& release_source = {}) {
    auto coordinator = std::make_unique<HudPresentationCoordinator>();
    const bool started = coordinator->start_with_production_resources(
        node.module, overlay,
        logs != nullptr ? &capture_log : nullptr, logs, release_source);
    CHECK(started);
    if (!started) {
        return nullptr;
    }
    if (!coordinator->wait_until_ready(30000)) {
        std::cerr << "production coordinator not ready: "
                  << coordinator->diagnostics().last_error << "\n";
        if (overlay != nullptr) {
            const auto overlay_diag = overlay->diagnostics();
            std::cerr << "overlay running=" << overlay_diag.running
                      << " visible=" << overlay_diag.visible
                      << " last_error=" << overlay_diag.last_error << "\n";
        }
        if (logs != nullptr) {
            std::lock_guard lock(logs->mutex);
            for (const auto& line : logs->lines) {
                std::cerr << "log: " << line << "\n";
            }
        }
        CHECK(false);
        coordinator->request_stop();
        (void)coordinator->wait_until_exited(15000);
        return nullptr;
    }
    CHECK(coordinator->diagnostics().running);
    CHECK(coordinator->diagnostics().settings_active);
    return coordinator;
}

void write_i52_override_entries(const fs::path& file,
                                const std::vector<std::string>& entries) {
    std::string json =
        "{\"schema_version\":1,\"resource_id\":\"radio\",\"overrides\":[";
    for (std::size_t index = 0; index < entries.size(); ++index) {
        if (index > 0) {
            json += ",";
        }
        json += entries[index];
    }
    write_file(file, json + "]}");
}

struct I52TimelineHarness {
    std::unique_ptr<leonidaradio::timeline::TimelineRuntime> runtime;
    leonidaradio::hud::HudScene template_scene;
    HudPresentationCoordinator* coordinator = nullptr;
    HWND host_window = nullptr;

    ~I52TimelineHarness() noexcept {
        stop();
    }

    void stop() noexcept {
        if (runtime != nullptr) {
            runtime->request_stop();
            (void)runtime->wait_until_stopped(5000);
            runtime.reset();
        }
    }

    void start(HudPresentationCoordinator& owner,
               HWND host,
               const fs::path& font,
               const leonidaradio::resources::ExpectedIdentity& expected) {
        coordinator = &owner;
        host_window = host;
        template_scene = leonidaradio::hud::HudScene::first_screen(font);
        template_scene.lines.clear();
        auto query = owner.timeline_query_port();
        auto scenes = owner.timeline_port();
        CHECK(static_cast<bool>(query.query_at_seconds_for_policy));
        CHECK(static_cast<bool>(scenes.publish_cue));
        CHECK(static_cast<bool>(query.bind_display_policy));
        playback_revision = expected.audio_revision;
        CHECK(leonidaradio::timeline::TimelineRuntime::start(
                  expected, std::move(query), std::move(scenes),
                  template_scene, runtime) ==
              leonidaradio::timeline::TimelineStartError::none);
        CHECK(runtime != nullptr);
    }

    void play(const std::string& audio_id, std::int64_t position_ms) {
        if (host_window != nullptr) {
            activate_window(host_window);
        }
        runtime->submit_playback(
            leonidaradio::timeline::PlaybackSnapshot{
                .audio_id = audio_id,
                .audio_revision = playback_revision,
                .position_ms = position_ms,
                .playing = true});
        CHECK(runtime->wait_until_settled(5000));
    }

    bool wait_for_text(const std::wstring& expected, std::uint32_t timeout_ms) {
        return wait_until_in_foreground(timeout_ms, host_window, [&]() {
            const auto status = runtime->status();
            const auto scene = coordinator->current_scene();
            return status.showing() && scene.visible &&
                   scene.lines.size() == 1 &&
                   scene.lines[0].text == expected;
        });
    }

    std::wstring last_text() const {
        const auto scene = coordinator->current_scene();
        if (scene.lines.size() != 1) {
            return {};
        }
        return scene.lines[0].text;
    }

private:
    std::string playback_revision;
};

void write_i52_settings(const fs::path& config, const std::string& global_locale) {
    write_file(config,
        "{\"schema_version\":1,\"ui_language\":\"zh-CN\","
        "\"han_spacing_percent\":-40,\"lyrics_mode\":\"bilingual\","
        "\"bottom_caption_mode\":\"translation\","
        "\"bilingual_order\":\"translation_first\","
        "\"subtitle_language_manual\":true,"
        "\"subtitle_language\":\"" + global_locale + "\","
        "\"missing_translation_policy\":\"fallback_original\"}\n");
}

std::string read_text_file_for_i52(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

std::string hash_file_for_i52(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::string content(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    unsigned long long hash = 14695981039346656037ULL;
    for (const char character : content) {
        hash = (hash ^ static_cast<unsigned char>(character)) * 1099511628211ULL;
    }
    return std::to_string(content.size()) + ":" + std::to_string(hash);
}

bool request_and_wait(
    HudPresentationCoordinator& coordinator,
    const ResourceRequest& request,
    ResourceSnapshot& snapshot,
    std::uint32_t timeout_ms = 15000);

void stop_and_wait(
    HudPresentationCoordinator& coordinator,
    std::uint32_t timeout_ms = 15000);


std::string i52_sha256_file(const fs::path& path) {
    HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_READ,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE handle = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                           nullptr, 0) == 0;
    if (ok) {
        ok = BCryptCreateHash(algorithm, &handle, nullptr, 0, nullptr, 0, 0) == 0;
    }
    std::vector<unsigned char> buffer(65536);
    while (ok) {
        DWORD read_bytes = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                      &read_bytes, nullptr) || read_bytes == 0) {
            break;
        }
        ok = BCryptHashData(handle, buffer.data(), read_bytes, 0) == 0;
    }
    unsigned char digest[32]{};
    if (ok) {
        ok = BCryptFinishHash(handle, digest, sizeof(digest), 0) == 0;
    }
    if (handle != nullptr) {
        BCryptDestroyHash(handle);
    }
    if (algorithm != nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    CloseHandle(file);
    if (!ok) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    for (const unsigned char value : digest) {
        result += kHex[value >> 4];
        result += kHex[value & 0x0f];
    }
    return result;
}

// 受控语言包 ZIP：与官方发行包同样的“语言目录/资源”布局，
// 导入侧才能按既有契约校验 manifest、资源身份与目录清单。
fs::path i52_make_zip(const fs::path& directory, const fs::path& zip_path,
                       const std::string& locale) {
    fs::create_directories(zip_path.parent_path());
    mz_zip_archive archive{};
    if (!mz_zip_writer_init_file(&archive, zip_path.string().c_str(), 0)) {
        return {};
    }
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string name =
            (fs::path(locale) / entry.path().filename()).generic_string();
        if (!mz_zip_writer_add_file(&archive, name.c_str(),
                                    entry.path().string().c_str(), nullptr, 0,
                                    MZ_NO_COMPRESSION)) {
            mz_zip_writer_end(&archive);
            return {};
        }
    }
    if (!mz_zip_writer_finalize_archive(&archive)) {
        mz_zip_writer_end(&archive);
        return {};
    }
    mz_zip_writer_end(&archive);
    return zip_path;
}

std::string i52_release_index(const std::string& repository,
                              const std::string& release_tag,
                              const std::string& bundle_url,
                              const std::string& sha256,
                              std::uint64_t bytes) {
    return "{\"schema_version\":1,\"generated_at\":\"2026-12-31T00:00:00Z\","
           "\"repository\":\"" + repository + "\",\"release_tag\":\"" + release_tag +
           "\",\"packs\":[{\"locale\":\"zh-Hans\",\"native_name\":\"简体中文\","
           "\"resource_id\":\"radio\",\"audio_revision\":"
           "\"e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7\","
           "\"subtitle_revision\":\"1.4.2\",\"tier\":\"approved\","
           "\"bundle_zip\":{\"filename\":\"pack.zh-Hans.zip\",\"url\":\"" +
           bundle_url + "\",\"sha256\":\"" + sha256 + "\",\"bytes\":" +
           std::to_string(bytes) + "},\"sqlite\":null,\"srt_zip\":null,"
           "\"resource_revision\":1}]}";
}

void test_issue52_combined_visible_subtitle(const fs::path& dll_path) {
    const fs::path real_root = production_official_root();
    const fs::path v130_root = real_root / L"upstream-v1.3.0";
    const fs::path zh_hans = real_root / L"upstream-v1.4.2-bundle-check" / L"allowed" / L"zh-Hans";
    const fs::path zh_radio = zh_hans / L"radio.sqlite";
    const fs::path zh_music = zh_hans / L"music.sqlite";
    const fs::path ru_radio = v130_root / L"subtitles.radio.ru.1.sqlite";
    if (!fs::is_regular_file(zh_radio) || !fs::is_regular_file(zh_music) ||
        !fs::is_regular_file(ru_radio)) {
        throw EnvironmentPending("real upstream v1.4.2 and v1.3.0 fixtures unavailable");
    }

    RealProductionNode node("i52-combined", dll_path);
    const fs::path overrides = node.companion / L"overrides" / L"radio.json";
    const fs::path partial_zh = node.root / L"partial-zh-Hans";
    const fs::path ru_pack = node.root / L"partial-ru";
    fs::create_directories(partial_zh);
    fs::create_directories(ru_pack);
    fs::copy_file(zh_hans / L"pack.json", partial_zh / L"pack.json", fs::copy_options::overwrite_existing);
    fs::copy_file(zh_radio, partial_zh / L"radio.sqlite", fs::copy_options::overwrite_existing);
    fs::copy_file(zh_music, partial_zh / L"music.sqlite", fs::copy_options::overwrite_existing);
    fs::copy_file(ru_radio, ru_pack / L"radio.sqlite", fs::copy_options::overwrite_existing);
    write_file(ru_pack / L"pack.json",
        "{\"schema_version\":1,\"locale\":\"ru\",\"native_name\":\"Russian\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-31T00:00:00Z\"}\n");

    const std::string radio_audio = "audio_1141c7000_00000000_007e6f88";
    const std::string radio_cue = "radio_audio_1141c7000_00000000_007e6f88_c0001";
    const std::string second_audio = "audio_1141e8000_00000000_0e490b1d";
    const std::string second_cue = "radio_audio_1141e8000_00000000_0e490b1d_c0001";
    const std::string missing_audio = "audio_114d74000_00000000_1629b2c7";
    const std::string missing_cue = "radio_audio_114d74000_00000000_1629b2c7_c0001";
    const std::string music_audio = "37153765";
    const std::string music_cue = "music_37153765_c0010";

    write_i52_override_entries(overrides, {
        "{\"language\":\"zh-Hans\",\"audio_id\":\"" + radio_audio +
            "\",\"cue_id\":\"" + radio_cue +
            "\",\"source_rev\":1,\"translated_text\":\"I52_PERSONAL_ZH\"}",
        "{\"language\":\"zh-Hans\",\"audio_id\":\"" + radio_audio +
            "\",\"cue_id\":\"" + radio_cue +
            "\",\"source_rev\":2,\"translated_text\":\"I52_STALE_REV2\"}",
    });
    write_i52_settings(node.config, "zh-Hans");
    const std::string overrides_before = read_text_file_for_i52(overrides);
    const std::string zh_radio_before = hash_file_for_i52(zh_radio);

    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::select_directory,
             path_to_wide(partial_zh), ""},
            snapshot, 60000));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.packs.size() == 1 && snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].locale == "zh-Hans");

        auto settings_port = coordinator->settings_port();
        SettingsState settings = default_settings();
        settings.subtitle_language_manual = true;
        settings.subtitle_language = "zh-Hans";
        settings.missing_translation_policy = MissingTranslationPolicy::fallback_original;
        settings.channel_languages[static_cast<std::size_t>(CaptionChannel::lyrics)] = "ru";
        settings.channel_languages[static_cast<std::size_t>(CaptionChannel::pedestrian)] = "zh-Hans";
        settings.channel_languages[static_cast<std::size_t>(CaptionChannel::police)] = "zh-Hans";
        leonidaradio::hud::HudScene applied;
        CHECK(settings_port.apply(settings, applied));
        settings_port.apply = nullptr;
        settings_port.module_pin.release_handle();
        CHECK(coordinator->active_caption_locale(
                  leonidaradio::timeline::TimelineCaptionChannel::bottom_caption) == "zh-Hans");
        CHECK(coordinator->active_caption_locale(
                  leonidaradio::timeline::TimelineCaptionChannel::lyrics) == "ru");
        CHECK(coordinator->active_caption_locale(
                  leonidaradio::timeline::TimelineCaptionChannel::police) == "zh-Hans");

        I52TimelineHarness timeline;
        timeline.start(*coordinator, session.window, node.font,
                       supported_v142_expected_identities().at("radio"));
        timeline.play(radio_audio, 1000);
        CHECK(timeline.wait_for_text(L"I52_PERSONAL_ZH", 5000));

        timeline.play(second_audio, 1000);
        CHECK(timeline.wait_for_text(L"从非洲故土一路来到罪恶城，非洲乐行。", 5000));

        timeline.play(radio_audio, 1000);
        CHECK(timeline.wait_for_text(L"I52_PERSONAL_ZH", 5000));

        timeline.stop();
        timeline.start(*coordinator, session.window, node.font,
                       supported_v142_expected_identities().at("music"));
        timeline.play(music_audio, 41000);
        CHECK(timeline.wait_for_text(L"你不知道，你不知道", 5000));
        timeline.stop();
        stop_and_wait(*coordinator);
    }
    CHECK(read_text_file_for_i52(overrides) == overrides_before);
    CHECK(hash_file_for_i52(zh_radio) == zh_radio_before);
}

bool request_and_wait(
    HudPresentationCoordinator& coordinator,
    const ResourceRequest& request,
    ResourceSnapshot& snapshot,
    std::uint32_t timeout_ms) {
    if (!coordinator.request_resource(request)) {
        return false;
    }
    return wait_until(timeout_ms, [&]() {
        snapshot = coordinator.resource_snapshot();
        return !snapshot.task.running;
    });
}

void stop_and_wait(
    HudPresentationCoordinator& coordinator,
    std::uint32_t timeout_ms) {
    coordinator.request_stop();
    CHECK(coordinator.wait_until_exited(timeout_ms));
}

void test_issue52_retry_offline_restart_visible_subtitle(const fs::path& dll_path) {
    const fs::path real_root = production_official_root();
    const fs::path zh_hans = real_root / L"upstream-v1.4.2-bundle-check" / L"allowed" / L"zh-Hans";
    const fs::path zh_radio = zh_hans / L"radio.sqlite";
    if (!fs::is_regular_file(zh_radio)) {
        throw EnvironmentPending("real upstream v1.4.2 zh-Hans fixtures unavailable");
    }

    LocalReleaseServer server;
    CHECK(server.port() > 0);
    if (server.port() <= 0) {
        return;
    }
    server.set_chunk_delay(std::chrono::milliseconds(0));
    const std::string repository = "i52-offline/controlled-release";
    const std::string release_tag = "v52.0.0";
    const std::string bundle_path = "/" + release_tag + "/pack.zh-Hans.zip";
    const std::string index_path = "/" + release_tag + "/index.json";
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    const std::string bundle_url = base + bundle_path;

    RealProductionNode node("i52-retry-restart", dll_path);
    const fs::path overrides = node.companion / L"overrides" / L"radio.json";
    const fs::path pack_dir = node.root / L"retry-zh-Hans";
    fs::create_directories(pack_dir);
    fs::copy_file(zh_hans / L"pack.json", pack_dir / L"pack.json",
                  fs::copy_options::overwrite_existing);
    fs::copy_file(zh_radio, pack_dir / L"radio.sqlite",
                  fs::copy_options::overwrite_existing);
    const fs::path zip_path = i52_make_zip(
        pack_dir, node.root / L"zips" / L"pack.zh-Hans.zip", "zh-Hans");
    CHECK(!zip_path.empty());
    if (zip_path.empty()) {
        return;
    }
    const std::string zip_sha256 = i52_sha256_file(zip_path);
    CHECK(!zip_sha256.empty());
    const std::string index_json = i52_release_index(
        repository, release_tag, bundle_url, zip_sha256,
        static_cast<std::uint64_t>(fs::file_size(zip_path)));
    server.publish(index_path, ReleaseBody{index_json});
    server.publish(bundle_path, ReleaseBody{read_text_file_for_i52(zip_path)});

    const std::string radio_audio = "audio_1141c7000_00000000_007e6f88";
    const std::string radio_cue = "radio_audio_1141c7000_00000000_007e6f88_c0001";
    const std::string second_audio = "audio_1141e8000_00000000_0e490b1d";
    const std::string second_cue = "radio_audio_1141e8000_00000000_0e490b1d_c0001";
    // 有效修订（source_rev 1）覆盖首条字幕；失效修订（source_rev 2，
    // 官方库该条仍是 1）必须被忽略并回退官方译文。
    write_i52_override_entries(overrides, {
        "{\"language\":\"zh-Hans\",\"audio_id\":\"" + radio_audio +
            "\",\"cue_id\":\"" + radio_cue +
            "\",\"source_rev\":1,\"translated_text\":\"I52_RESTART_PERSONAL_ZH\"}",
        "{\"language\":\"zh-Hans\",\"audio_id\":\"" + second_audio +
            "\",\"cue_id\":\"" + second_cue +
            "\",\"source_rev\":2,\"translated_text\":\"I52_STALE_REV2\"}",
    });
    write_i52_settings(node.config, "zh-Hans");
    const std::string overrides_before = read_text_file_for_i52(overrides);
    const std::string zh_radio_before = hash_file_for_i52(zh_radio);

    ReleaseSourceOptions release_source;
    release_source.index_url = base + index_path;
    release_source.repository = repository;
    release_source.release_tag = release_tag;
    release_source.bundle_url_prefix = base + "/" + release_tag + "/";

    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr,
                                         release_source);
        if (coordinator == nullptr) {
            return;
        }
        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::select_directory,
             path_to_wide(pack_dir), "zh-Hans"},
            snapshot, 60000));
        CHECK(snapshot.selected_locale.has_value() &&
              *snapshot.selected_locale == "zh-Hans");

        auto settings_port = coordinator->settings_port();
        SettingsState settings = default_settings();
        settings.subtitle_language_manual = true;
        settings.subtitle_language = "zh-Hans";
        settings.missing_translation_policy = MissingTranslationPolicy::fallback_original;
        settings.startup_update_check = false;
        leonidaradio::hud::HudScene applied;
        CHECK(settings_port.apply(settings, applied));
        settings_port.apply = nullptr;
        settings_port.module_pin.release_handle();

        // 第一次下载：受控中断。服务看到的是真实的不完整传输。
        server.interrupt_next_request(bundle_path, 64 * 1024);
        const auto failures_before = snapshot.task.failed_count;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::update_pack, L"", "zh-Hans"},
            snapshot, 15000));
        CHECK(snapshot.task.failed_count > failures_before);
        CHECK(snapshot.download.retry_available);
        CHECK(snapshot.download.stage == ResourceDownloadStage::failed);
        // 中断发生在完整包传输途中：完整包确已被请求过。
        CHECK(server.request_count(bundle_path) >= 1);
        const ResourcePackSnapshot* kept = find_selected_pack(snapshot);
        CHECK(kept != nullptr && kept->external_readonly);

        // 同一入口重试：完整包真的取回、校验并装入受管快照。
        const int bundle_requests = server.request_count(bundle_path);
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::update_pack, L"", "zh-Hans"},
            snapshot, 15000));
        CHECK(server.request_count(bundle_path) > bundle_requests);
        CHECK(snapshot.download.stage != ResourceDownloadStage::failed);
        CHECK(snapshot.download.stage == ResourceDownloadStage::succeeded);
        const ResourcePackSnapshot* after_retry = find_selected_pack(snapshot);
        CHECK(after_retry != nullptr && !after_retry->external_readonly);

        stop_and_wait(*coordinator);
    }

    // 离线重启：不再注入发行源，服务重启后只靠已持久化的受管快照。
    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        ResourceSnapshot snapshot = coordinator->resource_snapshot();
        const ResourcePackSnapshot* offline = find_selected_pack(snapshot);
        CHECK(offline != nullptr && !offline->external_readonly);

        auto settings_port = coordinator->settings_port();
        SettingsState settings = default_settings();
        settings.subtitle_language_manual = true;
        settings.subtitle_language = "zh-Hans";
        settings.missing_translation_policy = MissingTranslationPolicy::fallback_original;
        leonidaradio::hud::HudScene applied;
        CHECK(settings_port.apply(settings, applied));
        settings_port.apply = nullptr;
        settings_port.module_pin.release_handle();

        I52TimelineHarness timeline;
        timeline.start(*coordinator, session.window, node.font,
                       supported_v142_expected_identities().at("radio"));
        timeline.play(radio_audio, 1000);
        CHECK(timeline.wait_for_text(L"I52_RESTART_PERSONAL_ZH", 5000));
        timeline.play(second_audio, 1000);
        CHECK(timeline.wait_for_text(L"从非洲故土一路来到罪恶城，非洲乐行。", 5000));
        CHECK(!timeline.last_text().empty());
        CHECK(timeline.last_text() != L"I52_STALE_REV2");
        timeline.stop();
        stop_and_wait(*coordinator);
    }
    CHECK(read_text_file_for_i52(overrides) == overrides_before);
    CHECK(hash_file_for_i52(zh_radio) == zh_radio_before);
}

void test_empty_requests(const fs::path& dll_path) {
    RealProductionNode node("empty-requests", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    CHECK(!coordinator->request_resource(
        {ResourceRequestKind::select_directory, L"", ""}));
    CHECK(!coordinator->request_resource(
        {ResourceRequestKind::import_archive, L"", ""}));
    const ResourceSnapshot snapshot = coordinator->resource_snapshot();
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.empty());
    CHECK(!snapshot.status_message.empty());
    CHECK(snapshot.task.accepted_count == 0);
    CHECK(snapshot.task.failed_count == 0);
    CHECK(snapshot.task.last_error.empty());
    stop_and_wait(*coordinator);
}

void test_real_directory(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("real-directory", dll_path);
    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        const ResourceSnapshot initial = coordinator->resource_snapshot();
        CHECK(initial.availability == ResourceServiceAvailability::ready);
        CHECK(initial.packs.empty());

        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::select_directory,
             path_to_wide(external), ""},
            snapshot,
            60000));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.task.last_error.empty());
        CHECK(snapshot.packs.size() == 1);
        if (snapshot.packs.size() == 1) {
            CHECK(snapshot.packs[0].locale == "zh-Hans");
            CHECK(snapshot.packs[0].version == "1.4.2");
            CHECK(snapshot.packs[0].selected);
            CHECK(snapshot.packs[0].external_readonly);
            CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(external)));
            CHECK(!snapshot.packs[0].coverage.empty());
            CHECK(snapshot.packs[0].size_bytes > 0);
        }
        CHECK(snapshot.selected_locale.has_value() &&
              *snapshot.selected_locale == "zh-Hans");

        QueryResult result;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  result) == ManagerError::none);
        CHECK(result.ok());
        if (result.cue.has_value()) {
            CHECK(result.cue->cue_id ==
                  "radio_audio_1141c7000_00000000_007e6f88_c0001");
            CHECK(!result.cue->translated_text.empty());
        }
        stop_and_wait(*coordinator);
    }

    {
        CoordinatorSession session(node.font);
        auto coordinator =
            start_production_coordinator(node, session.shared(), nullptr);
        if (coordinator == nullptr) {
            return;
        }
        const ResourceSnapshot restored = coordinator->resource_snapshot();
        CHECK(restored.availability == ResourceServiceAvailability::ready);
        CHECK(restored.packs.size() == 1);
        if (restored.packs.size() == 1) {
            CHECK(restored.packs[0].selected);
            CHECK(restored.packs[0].external_readonly);
            CHECK(paths_equal(restored.packs[0].path, path_to_wide(external)));
        }
        CHECK(restored.selected_locale.has_value() &&
              *restored.selected_locale == "zh-Hans");
        QueryResult restored_query;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  restored_query) == ManagerError::none);
        CHECK(restored_query.ok());

        ResourceSnapshot snapshot;
        CHECK(request_and_wait(
            *coordinator,
            {ResourceRequestKind::unlink_external,
             path_to_wide(external), ""},
            snapshot));
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(snapshot.task.last_error.empty());
        CHECK(snapshot.packs.empty());
        CHECK(!snapshot.selected_locale.has_value());
        CHECK(!snapshot.status_message.empty());
        QueryResult after_unlink;
        CHECK(coordinator->query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
                  after_unlink) == ManagerError::pack_not_found);
        CHECK(!after_unlink.ok());
        stop_and_wait(*coordinator);
    }
}

void test_real_zip(const fs::path& dll_path) {
    const fs::path zip = env_path("LEONIDARADIO_PRODUCTION_REAL_ZIP");
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (zip.empty() || !fs::is_regular_file(zip) ||
        external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 ZIP or zh-Hans directory unavailable");
    }
    RealProductionNode node("real-zip", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.size() == 1);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::import_archive,
         path_to_wide(zip), "zh-Hans"},
        snapshot,
        180000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    const ResourcePackSnapshot* managed = find_selected_pack(snapshot);
    CHECK(managed != nullptr);
    if (managed != nullptr) {
        CHECK(managed->locale == "zh-Hans");
        CHECK(managed->version == "1.4.2");
        CHECK(!managed->external_readonly);
        CHECK(!managed->path.empty());
    }
    const ResourcePackSnapshot* external_pack =
        find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr);
    if (external_pack != nullptr) {
        CHECK(external_pack->external_readonly);
        CHECK(!external_pack->selected);
    }
    const std::wstring managed_path =
        managed != nullptr ? managed->path : std::wstring{};
    QueryResult managed_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              managed_query) == ManagerError::none);
    CHECK(managed_query.ok());
    if (managed_query.cue.has_value()) {
        CHECK(managed_query.cue->cue_id ==
              "radio_audio_1141c7000_00000000_007e6f88_c0001");
    }

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_pack,
         path_to_wide(external), "zh-Hans"},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    external_pack = find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr);
    if (external_pack != nullptr) {
        CHECK(external_pack->selected);
    }
    managed = find_pack_by_path(snapshot, fs::path(managed_path));
    CHECK(managed != nullptr);
    if (managed != nullptr) {
        CHECK(!managed->selected);
    }
    QueryResult external_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              external_query) == ManagerError::none);
    CHECK(external_query.ok());

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_pack,
         managed_path, "zh-Hans"},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 2);
    managed = find_pack_by_path(snapshot, fs::path(managed_path));
    CHECK(managed != nullptr && managed->selected);
    external_pack = find_pack_by_path(snapshot, external);
    CHECK(external_pack != nullptr && !external_pack->selected);

    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::unlink_external,
         path_to_wide(external), ""},
        snapshot));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    const ResourcePackSnapshot* remaining = find_selected_pack(snapshot);
    CHECK(remaining != nullptr);
    if (remaining != nullptr) {
        CHECK(!remaining->external_readonly);
        CHECK(paths_equal(remaining->path, managed_path));
    }
    QueryResult remaining_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              remaining_query) == ManagerError::none);
    CHECK(remaining_query.ok());
    stop_and_wait(*coordinator, 60000);
}

void test_partial_coverage(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("partial-coverage", dll_path);
    const fs::path partial = node.root / L"partial-zh-Hans";
    std::error_code copy_error;
    fs::create_directories(partial, copy_error);
    CHECK(!copy_error);
    fs::copy_file(
        external / L"pack.json", partial / L"pack.json",
        fs::copy_options::overwrite_existing, copy_error);
    CHECK(!copy_error);
    copy_error.clear();
    fs::copy_file(
        external / L"radio.sqlite", partial / L"radio.sqlite",
        fs::copy_options::overwrite_existing, copy_error);
    CHECK(!copy_error);

    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }
    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(partial), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    if (snapshot.packs.size() == 1) {
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(!snapshot.packs[0].coverage.empty());
        CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(partial)));
    }

    QueryResult radio_result;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              radio_result) == ManagerError::none);
    CHECK(radio_result.ok());
    QueryResult missing_music;
    CHECK(coordinator->query_selected_at_time(
              "music", "audio_missing", 0.0, missing_music) ==
          ManagerError::pack_incomplete);
    CHECK(!missing_music.ok());
    QueryResult missing_npc;
    CHECK(coordinator->query_selected_at_time(
              "npc", "audio_missing", 0.0, missing_npc) ==
          ManagerError::pack_incomplete);
    CHECK(!missing_npc.ok());
    stop_and_wait(*coordinator);
}

void test_import_failure_keeps_old(const fs::path& dll_path) {
    const fs::path external =
        env_path("LEONIDARADIO_PRODUCTION_REAL_DIRECTORY");
    if (external.empty() || !fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("import-failure-keeps-old", dll_path);
    CoordinatorSession session(node.font);
    auto coordinator =
        start_production_coordinator(node, session.shared(), nullptr);
    if (coordinator == nullptr) {
        return;
    }

    ResourceSnapshot baseline;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        baseline,
        60000));
    CHECK(baseline.availability == ResourceServiceAvailability::ready);
    CHECK(baseline.packs.size() == 1);
    if (baseline.packs.size() != 1) {
        stop_and_wait(*coordinator);
        return;
    }
    const std::wstring selected_path = baseline.packs[0].path;
    CHECK(baseline.packs[0].selected);
    CHECK(baseline.packs[0].external_readonly);
    CHECK(baseline.selected_locale.has_value() &&
          *baseline.selected_locale == "zh-Hans");

    const fs::path corrupt = node.root / L"corrupt.zip";
    write_file(corrupt, "this is not a ZIP archive");
    ResourceSnapshot failed;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::import_archive,
         path_to_wide(corrupt), ""},
        failed,
        30000));
    CHECK(failed.availability == ResourceServiceAvailability::failed);
    CHECK(failed.packs.size() == 1);
    if (failed.packs.size() == 1) {
        CHECK(failed.packs[0].path == selected_path);
        CHECK(failed.packs[0].selected);
        CHECK(failed.packs[0].external_readonly);
        CHECK(failed.packs[0].locale == "zh-Hans");
        CHECK(failed.packs[0].version == "1.4.2");
    }
    CHECK(failed.selected_locale.has_value() &&
          *failed.selected_locale == "zh-Hans");
    CHECK(!failed.status_message.empty());
    CHECK(!failed.task.last_error.empty());
    CHECK(failed.task.last_error == failed.status_message);
    CHECK(failed.task.failed_count >= 1);

    QueryResult retained_query;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              retained_query) == ManagerError::none);
    CHECK(retained_query.ok());

    ResourceSnapshot recovered;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        recovered,
        60000));
    CHECK(recovered.availability == ResourceServiceAvailability::ready);
    CHECK(recovered.task.last_error.empty());
    CHECK(recovered.packs.size() == 1);
    if (recovered.packs.size() == 1) {
        CHECK(recovered.packs[0].path == selected_path);
        CHECK(recovered.packs[0].selected);
        CHECK(recovered.packs[0].external_readonly);
    }
    stop_and_wait(*coordinator);
}

void test_nonblocking_stop_and_unload(const fs::path& dll_path) {
    const fs::path zip = env_path("LEONIDARADIO_PRODUCTION_REAL_ZIP");
    if (zip.empty() || !fs::is_regular_file(zip)) {
        throw EnvironmentPending("official v1.4.2 ZIP unavailable");
    }
    RealProductionNode node("nonblocking-stop", dll_path);
    CoordinatorSession session(node.font);
    LogCapture logs;
    auto coordinator =
        start_production_coordinator(node, session.shared(), &logs);
    if (coordinator == nullptr) {
        return;
    }
    const bool accepted = coordinator->request_resource(
        {ResourceRequestKind::import_archive,
         path_to_wide(zip), "zh-Hans"});
    CHECK(accepted);
    if (!accepted) {
        stop_and_wait(*coordinator);
        return;
    }

    ResourceSnapshot pending;
    CHECK(wait_until(30000, [&]() {
        pending = coordinator->resource_snapshot();
        return pending.task.running &&
               pending.task.accepted_count == 1 &&
               pending.task.completed_count == 0;
    }));
    CHECK(pending.task.running);
    CHECK(pending.task.accepted_count == 1);
    CHECK(pending.task.completed_count == 0);
    // running 表示请求已被接受且尚未完成，不能证明实际 ZIP IO 已开始。
    // 有效早停可能迅速完成导入，因此不强求停止后仍阻塞 200 ms；
    // 在途阻塞期间的确定性停止与模块 pin 由 Coordinator 公开端口测试覆盖。

    const ULONGLONG stop_started = GetTickCount64();
    coordinator->request_stop();
    const ULONGLONG stop_elapsed = GetTickCount64() - stop_started;
    CHECK(stop_elapsed < 200);
    CHECK(coordinator->wait_until_exited(150000));
    CHECK(captured_contains(
        logs, "event=presentation result=ok state=exited"));

    coordinator.reset();
    HMODULE loaded = node.module;
    node.module = nullptr;
    CHECK(loaded != nullptr);
    CHECK(FreeLibrary(loaded) != FALSE);
    CHECK(GetModuleHandleW(node.dll.c_str()) == nullptr);
}

void test_port_fail_closed(const fs::path& dll_path) {
    RealProductionNode node("port-fail-closed", dll_path);
    LanguageResourceServiceOptions options;
    options.companion_directory = node.companion;
    options.expected_by_resource = supported_v142_expected_identities();
    LanguageResourceService service(std::move(options));

    ResourceServicePort null_port = service.create_port(nullptr);
    CHECK(!null_port.submit);
    CHECK(!null_port.snapshot);

    const HMODULE invalid_module =
        reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(1));
    ResourceServicePort invalid_port = service.create_port(invalid_module);
    CHECK(!invalid_port.submit);
    CHECK(!invalid_port.snapshot);

    ResourceServicePort valid_port = service.create_port(node.module);
    CHECK(valid_port.submit != nullptr);
    CHECK(valid_port.snapshot != nullptr);
    CHECK(valid_port.module_pin.handle != nullptr);
    if (valid_port.snapshot) {
        const ResourceSnapshot snapshot = valid_port.snapshot();
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    }
}

void test_real_seam(const fs::path& dll_path) {
    const fs::path official = production_official_root();
    const fs::path external =
        official / L"upstream-v1.4.2-bundle-check" / L"allowed" / L"zh-Hans";
    if (!fs::is_directory(external)) {
        throw EnvironmentPending(
            "official v1.4.2 zh-Hans directory unavailable");
    }
    RealProductionNode node("real-seam", dll_path);
    CoordinatorSession session(node.font);
    LogCapture logs;
    auto coordinator =
        start_production_coordinator(node, session.shared(), &logs);
    if (coordinator == nullptr) {
        return;
    }
    CHECK(!coordinator->current_scene().visible);

    QueryResult unselected;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              unselected) == ManagerError::pack_not_found);
    CHECK(!unselected.ok());

    ResourceSnapshot snapshot;
    CHECK(request_and_wait(
        *coordinator,
        {ResourceRequestKind::select_directory,
         path_to_wide(external), ""},
        snapshot,
        60000));
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.task.last_error.empty());
    CHECK(snapshot.packs.size() == 1);
    if (snapshot.packs.size() == 1) {
        CHECK(snapshot.packs[0].locale == "zh-Hans");
        CHECK(snapshot.packs[0].version == "1.4.2");
        CHECK(snapshot.packs[0].selected);
        CHECK(snapshot.packs[0].external_readonly);
        CHECK(!snapshot.packs[0].coverage.empty());
        CHECK(paths_equal(snapshot.packs[0].path, path_to_wide(external)));
    }
    CHECK(snapshot.selected_locale.has_value() &&
          *snapshot.selected_locale == "zh-Hans");

    QueryResult selected;
    CHECK(coordinator->query_selected_at_time(
              "radio", "audio_1141c7000_00000000_007e6f88", 3.0,
              selected) == ManagerError::none);
    CHECK(selected.ok());
    if (selected.cue.has_value()) {
        CHECK(selected.cue->cue_id ==
              "radio_audio_1141c7000_00000000_007e6f88_c0001");
        CHECK(!selected.cue->translated_text.empty());
    }

    stop_and_wait(*coordinator);
    coordinator.reset();
    HMODULE loaded = node.module;
    node.module = nullptr;
    CHECK(loaded != nullptr);
    CHECK(FreeLibrary(loaded) != FALSE);
    CHECK(GetModuleHandleW(node.dll.c_str()) == nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc >= 2 ? argv[1] : "";
    try {
        const bool known =
            scenario == "empty-requests" ||
            scenario == "real-directory" ||
            scenario == "real-zip" ||
            scenario == "partial-coverage" ||
            scenario == "import-failure-keeps-old" ||
            scenario == "nonblocking-stop" ||
            scenario == "real-seam" ||
            scenario == "port-fail-closed" ||
            scenario == "i52-combined" ||
            scenario == "i52-retry-restart";
        if (!known) {
            std::cerr << "unknown scenario: " << scenario << "\n";
            return 2;
        }
        if (argc < 3) {
            std::cerr << "missing fixture DLL path\n";
            return 2;
        }
        const fs::path dll_path(utf8_to_wide(argv[2]));
        if (scenario == "empty-requests") {
            test_empty_requests(dll_path);
        } else if (scenario == "real-directory") {
            test_real_directory(dll_path);
        } else if (scenario == "real-zip") {
            test_real_zip(dll_path);
        } else if (scenario == "partial-coverage") {
            test_partial_coverage(dll_path);
        } else if (scenario == "import-failure-keeps-old") {
            test_import_failure_keeps_old(dll_path);
        } else if (scenario == "nonblocking-stop") {
            test_nonblocking_stop_and_unload(dll_path);
        } else if (scenario == "real-seam") {
            test_real_seam(dll_path);
        } else if (scenario == "port-fail-closed") {
            test_port_fail_closed(dll_path);
        } else if (scenario == "i52-combined") {
            test_issue52_combined_visible_subtitle(dll_path);
        } else if (scenario == "i52-retry-restart") {
            test_issue52_retry_offline_restart_visible_subtitle(dll_path);
        }
        if (failures == 0) {
            std::cout << "PASS: production-resource-wiring " << scenario << "\n";
            return 0;
        }
        std::cerr << "FAIL: production-resource-wiring " << scenario << ": "
                  << failures << " checks failed\n";
        return 1;
    } catch (const EnvironmentPending& pending) {
        std::cerr << "ENVIRONMENT_PENDING: " << pending.what() << "\n";
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: production-resource-wiring " << scenario << ": "
                  << error.what() << "\n";
        return 1;
    }
}
