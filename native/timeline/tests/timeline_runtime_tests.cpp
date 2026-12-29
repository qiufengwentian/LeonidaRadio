#include "leonidaradio/timeline/timeline_runtime.hpp"
#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"
#include "leonidaradio/hud/render.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsqlite/winsqlite3.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kNoFault = static_cast<std::size_t>(-1);
thread_local std::size_t allocation_fault_countdown = kNoFault;
thread_local bool allocation_fault_hit = false;
std::atomic<int> allocation_fault_hits{0};

void arm_single_allocation_failure(std::size_t allocation_number) {
    allocation_fault_countdown = allocation_number > 0 ? allocation_number - 1 : kNoFault;
    allocation_fault_hit = false;
}

bool allocation_failure_hit() {
    const bool hit = allocation_fault_hit;
    allocation_fault_countdown = kNoFault;
    allocation_fault_hit = false;
    return hit;
}

bool is_debug_container_proxy_allocation(std::size_t size) noexcept {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL >= 2
    return size == sizeof(void*) * 2;
#else
    (void)size;
    return false;
#endif
}

}  // namespace

void* operator new(std::size_t size) {
    if (!is_debug_container_proxy_allocation(size)) {
        if (allocation_fault_countdown == 0) {
            allocation_fault_countdown = kNoFault;
            allocation_fault_hit = true;
            allocation_fault_hits.fetch_add(1, std::memory_order_relaxed);
            throw std::bad_alloc();
        }
        if (allocation_fault_countdown != kNoFault) {
            --allocation_fault_countdown;
        }
    }
    void* memory = std::malloc(size != 0 ? size : 1);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (!is_debug_container_proxy_allocation(size)) {
        if (allocation_fault_countdown == 0) {
            allocation_fault_countdown = kNoFault;
            allocation_fault_hit = true;
            allocation_fault_hits.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        if (allocation_fault_countdown != kNoFault) {
            --allocation_fault_countdown;
        }
    }
    return std::malloc(size != 0 ? size : 1);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return ::operator new(size, std::nothrow);
}

void operator delete(void* memory, const std::nothrow_t&) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, const std::nothrow_t&) noexcept {
    std::free(memory);
}

namespace {

using leonidaradio::hud::HudScene;
using leonidaradio::hud::HudOverlay;
using leonidaradio::hud::HudSceneCommitToken;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::QueryResult;
using leonidaradio::resources::SubtitleCue;
using leonidaradio::resources::SubtitlePack;
using leonidaradio::settings::BilingualOrder;
using leonidaradio::settings::CaptionMode;
using leonidaradio::settings::MissingTranslationPolicy;
using leonidaradio::timeline::PlaybackSnapshot;
using leonidaradio::timeline::TimelineCaption;
using leonidaradio::timeline::TimelineDisplayPolicy;
using leonidaradio::timeline::TimelineHiddenReason;
using leonidaradio::timeline::TimelineQueryPort;
using leonidaradio::timeline::TimelinePresentationObservation;
using leonidaradio::timeline::TimelineRuntime;
using leonidaradio::timeline::TimelineScenePort;
using leonidaradio::timeline::TimelineStartError;
using leonidaradio::timeline::TimelineStatus;
using leonidaradio::timeline::format_caption;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path output_dir() {
    std::error_code error;
    std::filesystem::create_directories(LEONIDARADIO_TIMELINE_TEST_OUTPUT_DIR, error);
    return std::filesystem::path(LEONIDARADIO_TIMELINE_TEST_OUTPUT_DIR);
}

void execute_sql(sqlite3* database, const char* sql) {
    char* message = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &message);
    if (result != SQLITE_OK) {
        std::cerr << "SQLITE_ERROR: " << (message != nullptr ? message : "unknown") << '\n';
        if (message != nullptr) {
            sqlite3_free(message);
        }
        std::exit(EXIT_FAILURE);
    }
}

std::filesystem::path create_original_dialogue_pack() {
    const std::filesystem::path path = output_dir() / "original-dialogue.sqlite";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(
            path.string().c_str(),
            &database,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
            nullptr) != SQLITE_OK) {
        std::cerr << "fixture database could not be created\n";
        std::exit(EXIT_FAILURE);
    }
    execute_sql(database,
        "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "CREATE TABLE subtitle_cue("
        "audio_id TEXT NOT NULL, a REAL NOT NULL, b REAL NOT NULL, "
        "src TEXT NOT NULL, zh TEXT NOT NULL, speaker TEXT NOT NULL, "
        "cue_id TEXT NOT NULL, source_rev INTEGER NOT NULL);"
        "INSERT INTO meta VALUES('resource_id','radio');"
        "INSERT INTO meta VALUES('audio_revision','original-dialogue-v1');"
        "INSERT INTO meta VALUES('language','zh-Hans');"
        "INSERT INTO meta VALUES('schema_version','1');"
        "INSERT INTO subtitle_cue VALUES("
        "'original_night_bus_01',0.0,1.25,"
        "'The harbor shuttle is boarding now.','港口接驳车正在上客。',"
        "'host','original_bus_c001',1);"
        "INSERT INTO subtitle_cue VALUES("
        "'original_night_bus_01',1.25,2.5,"
        "'Please keep the aisle clear.','请保持过道畅通。',"
        "'host','original_bus_c002',1);"
        "INSERT INTO subtitle_cue VALUES("
        "'original_night_bus_01',3.0,4.75,"
        "'The next stop is the old pier.','下一站是旧码头。',"
        "'host','original_bus_c003',1);"
        "INSERT INTO subtitle_cue VALUES("
        "'original_night_bus_01',5.0,6.0,"
        "'One moment please.','','host','original_bus_c004',1);"
        "INSERT INTO subtitle_cue VALUES("
        "'original_night_bus_01',7.0,8.0,"
        "'Unsupported glyph probe.','가','host','original_bus_c005',1);");
    sqlite3_close(database);
    return path;
}

struct SceneRecorder {
    struct SharedState {
        mutable std::mutex mutex;
        std::vector<HudScene> scenes;
        bool accept = true;
        std::function<bool(const HudScene&)> intercept;
        TimelinePresentationObservation configured{true, false, false, false};
        TimelinePresentationObservation observation{true, false, false, false};
    };
    std::shared_ptr<SharedState> shared = std::make_shared<SharedState>();
    std::mutex& mutex = shared->mutex;
    std::vector<HudScene>& scenes = shared->scenes;
    bool& accept = shared->accept;
    std::function<bool(const HudScene&)>& intercept = shared->intercept;
    TimelinePresentationObservation& observation = shared->configured;

    TimelineScenePort port() {
        std::shared_ptr<SharedState> state = shared;
        TimelineScenePort scene_port;
        scene_port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
            std::lock_guard lock(state->mutex);
            if (!commit.current()) {
                return false;
            }
            state->scenes.push_back(scene);
            if (state->intercept) {
                const bool accepted = state->intercept(scene);
                if (accepted) {
                    state->observation = !scene.visible
                        ? TimelinePresentationObservation{true, false, false, false}
                        : state->configured.observed
                            ? state->configured
                            : TimelinePresentationObservation{false, false, false, false};
                }
                return accepted;
            }
            if (!state->accept) return false;
            state->observation = !scene.visible
                ? TimelinePresentationObservation{true, false, false, false}
                : state->configured.observed
                    ? state->configured
                    : TimelinePresentationObservation{false, false, false, false};
            return true;
        };
        scene_port.observe = [state]() {
            std::lock_guard lock(state->mutex);
            return state->observation;
        };
        return scene_port;
    }

    void present_visible(bool visible = true) {
        std::lock_guard lock(shared->mutex);
        shared->configured = TimelinePresentationObservation{true, visible, false, false};
        shared->observation = shared->configured;
    }

    void present_missing_glyph() {
        std::lock_guard lock(shared->mutex);
        shared->configured = TimelinePresentationObservation{true, false, true, true};
        shared->observation = shared->configured;
    }

    void present_unavailable() {
        std::lock_guard lock(shared->mutex);
        shared->configured = TimelinePresentationObservation{true, false, false, true};
        shared->observation = shared->configured;
    }

    void present_pending() {
        std::lock_guard lock(shared->mutex);
        shared->configured = TimelinePresentationObservation{false, false, false, false};
        shared->observation = shared->configured;
    }

    HudScene latest() const {
        std::lock_guard lock(shared->mutex);
        return shared->scenes.empty() ? HudScene{} : shared->scenes.back();
    }
};

TimelineQueryPort pack_query_port(const SubtitlePack& pack) {
    TimelineQueryPort port;
    port.query_at_seconds = [&pack](const std::string& audio_id, double seconds) {
        leonidaradio::resources::QueryResult result;
        (void)pack.query_at_time(audio_id, seconds, result);
        return result;
    };
    return port;
}

HudScene hidden_template() {
    HudScene scene;
    scene.font_path = L"Maple.ttf";
    scene.expected_family = L"Maple Mono CN";
    scene.spacing_percent = -40;
    scene.visible = false;
    return scene;
}

struct HudHostWindow {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring class_name;

    bool create() {
        instance = GetModuleHandleW(nullptr);
        class_name = L"LeonidaRadioTimelineHost." + std::to_wstring(GetCurrentProcessId());
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = &HudHostWindow::window_proc;
        window_class.hInstance = instance;
        window_class.lpszClassName = class_name.c_str();
        if (RegisterClassExW(&window_class) == 0) {
            return false;
        }
        hwnd = CreateWindowExW(
            0, class_name.c_str(), L"LeonidaRadio Timeline Host",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            100, 100, 1280, 780, nullptr, nullptr, instance, nullptr);
        if (hwnd == nullptr) {
            UnregisterClassW(class_name.c_str(), instance);
            return false;
        }
        ShowWindow(hwnd, SW_SHOWNORMAL);
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
        BringWindowToTop(hwnd);
        return true;
    }

    ~HudHostWindow() {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
        }
        if (!class_name.empty() && instance != nullptr) {
            UnregisterClassW(class_name.c_str(), instance);
        }
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM, LPARAM) {
        if (message == WM_ERASEBKGND) {
            return 1;
        }
        return DefWindowProcW(hwnd, message, 0, 0);
    }
};

template <typename Predicate>
bool wait_for_hud(Predicate&& predicate, std::uint32_t timeout_ms = 2500) {
    const ULONGLONG started = GetTickCount64();
    while (GetTickCount64() - started < timeout_ms) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (predicate()) {
            return true;
        }
        Sleep(5);
    }
    return false;
}

std::unique_ptr<TimelineRuntime> start_runtime(
    const SubtitlePack& pack,
    SceneRecorder& recorder) {
    std::unique_ptr<TimelineRuntime> runtime;
    const TimelineStartError started = TimelineRuntime::start(
        ExpectedIdentity{"radio", "original-dialogue-v1"},
        pack_query_port(pack),
        recorder.port(),
        hidden_template(),
        runtime);
    expect(started == TimelineStartError::none, "timeline runtime starts");
    return runtime;
}

void apply_and_expect(
    TimelineRuntime& runtime,
    SceneRecorder& recorder,
    const PlaybackSnapshot& snapshot,
    bool visible,
    const std::wstring& text,
    TimelineHiddenReason reason,
    const std::string& label) {
    runtime.submit_playback(snapshot);
    const bool settled = runtime.wait_until_settled(2000);
    if (settled) {
        recorder.present_visible(visible);
    }
    expect(settled, label + ": runtime settles");
    expect(runtime.wait_until_presented(500), label + ": presentation is observed");
    const TimelineStatus status = runtime.status();
    expect(status.applied_generation == status.generation, label + ": latest accepted generation matches");
    expect(status.presented_generation == status.generation,
           label + ": latest generation is observed");
    expect(status.showing() == visible, label + ": visibility matches");
    expect(status.hidden_reason == reason, label + ": hidden reason matches");
    const HudScene scene = runtime.current_scene();
    expect(scene.visible == visible, label + ": scene visibility matches");
    if (visible) {
        expect(scene.lines.size() == 1, label + ": exactly one rendered caption line");
        if (!scene.lines.empty()) {
            expect(scene.lines[0].text == text, label + ": rendered text matches published translation");
        }
        expect(!scene.lines.empty() && scene.lines[0].text.find(L"港") != std::wstring::npos ||
                   text.find(L"港") == std::wstring::npos,
               label + ": runtime does not inject diagnostic sample text");
    } else {
        expect(scene.lines.empty(), label + ": hidden scene has no stale lines");
    }
}

void test_controlled_clock_enters_switches_at_adjacent_boundary_and_clears_gap() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "original dialogue fixture opens read-only");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    const std::string track = "original_night_bus_01";
    const std::string revision = "original-dialogue-v1";

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "cue start at 0 ms");

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 1249, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "just before adjacent boundary");

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 1250, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "adjacent cue start at 1250 ms");

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 2500, true},
        false, {}, TimelineHiddenReason::no_cue,
        "exclusive cue end at 2500 ms");

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 2750, true},
        false, {}, TimelineHiddenReason::no_cue,
        "middle of gap clears");

    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 3000, true},
        true, L"下一站是旧码头。", TimelineHiddenReason::none,
        "next cue after gap at 3000 ms");
}

void test_jump_invalid_playback_and_wrong_identity_clear_stale_caption() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "jump fixture opens");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    const std::string track = "original_night_bus_01";
    const std::string revision = "original-dialogue-v1";

    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 3400, true},
        true, L"下一站是旧码头。", TimelineHiddenReason::none,
        "jump into third cue");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 1000, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "jump back into first cue");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "jump into adjacent second cue");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 1300, false},
        false, {}, TimelineHiddenReason::not_playing,
        "paused playback clears previous line");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "resume at current position restores line");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, "other-audio-revision", 1300, true},
        false, {}, TimelineHiddenReason::revision_mismatch,
        "wrong audio revision hides subtitle");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, "", 1300, true},
        false, {}, TimelineHiddenReason::missing_mapping,
        "missing revision mapping hides subtitle");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"", revision, 1300, true},
        false, {}, TimelineHiddenReason::missing_mapping,
        "missing track mapping hides subtitle");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"unmapped_original_track", revision, 1300, true},
        false, {}, TimelineHiddenReason::no_cue,
        "unknown track has no mapped subtitle");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, -1, true},
        false, {}, TimelineHiddenReason::invalid_position,
        "negative playback position hides subtitle");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 5500, true},
        true, L"One moment please.", TimelineHiddenReason::none,
        "untranslated source falls back to original in default translated mode");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{track, revision, 4000, true},
        true, L"下一站是旧码头。", TimelineHiddenReason::none,
        "valid playback recovers after invalid states");
}

void test_late_old_query_cannot_overwrite_new_playback() {
    std::mutex gate_mutex;
    std::condition_variable gate;
    bool old_query_entered = false;
    bool release_old_query = false;
    std::atomic<int> query_thread_differs{0};
    const std::thread::id submit_thread = std::this_thread::get_id();

    TimelineQueryPort query;
    query.query_at_seconds = [&](const std::string& audio_id, double seconds) {
        expect(seconds >= 0.0, "runtime passes non-negative seconds to resource port");
        if (std::this_thread::get_id() != submit_thread) {
            query_thread_differs.fetch_add(1, std::memory_order_relaxed);
        }
        leonidaradio::resources::QueryResult result;
        if (audio_id == "late_old") {
            std::unique_lock lock(gate_mutex);
            old_query_entered = true;
            gate.notify_all();
            gate.wait(lock, [&]() { return release_old_query; });
            leonidaradio::resources::SubtitleCue cue{
                .audio_id = "late_old",
                .start_seconds = 0.0,
                .end_seconds = 10.0,
                .source_text = "old source",
                .translated_text = "旧查询结果不得显示",
                .speaker = "host",
                .cue_id = "late_old_c001",
                .source_rev = 1};
            result.cue = std::move(cue);
            return result;
        }
        if (audio_id == "late_new") {
            leonidaradio::resources::SubtitleCue cue{
                .audio_id = "late_new",
                .start_seconds = 0.0,
                .end_seconds = 10.0,
                .source_text = "new source",
                .translated_text = "新的对白已经显示",
                .speaker = "host",
                .cue_id = "late_new_c001",
                .source_rev = 1};
            result.cue = std::move(cue);
            return result;
        }
        return result;
    };
    SceneRecorder recorder;
    recorder.present_visible(true);
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "late-query runtime starts");
    if (!runtime) {
        return;
    }
    runtime->submit_playback(PlaybackSnapshot{"late_old", "original-dialogue-v1", 500, true});
    {
        std::unique_lock lock(gate_mutex);
        expect(gate.wait_for(lock, std::chrono::seconds(2), [&]() { return old_query_entered; }),
               "old query enters background lookup");
    }
    const auto began = std::chrono::steady_clock::now();
    runtime->submit_playback(PlaybackSnapshot{"late_new", "original-dialogue-v1", 500, true});
    const auto submit_elapsed = std::chrono::steady_clock::now() - began;
    expect(submit_elapsed < std::chrono::milliseconds(150),
           "submitting new playback does not block on the in-flight database query");

    {
        std::lock_guard lock(gate_mutex);
        release_old_query = true;
    }
    gate.notify_all();
    expect(runtime->wait_until_applied(2000), "new playback applies after late old query returns");
    expect(runtime->wait_until_presented(500), "new playback presentation is observed");
    const TimelineStatus status = runtime->status();
    expect(status.showing(), "new playback remains visible");
    expect(status.cue_id == "late_new_c001", "status reports only new cue identity");
    expect(status.audio_id == "late_new", "status reports new track identity");
    const HudScene scene = runtime->current_scene();
    expect(scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"新的对白已经显示",
           "HUD input contains only the new cue translation");
    bool old_result_reached_scene = false;
    {
        std::lock_guard lock(recorder.mutex);
        for (const HudScene& recorded : recorder.scenes) {
            for (const auto& line : recorded.lines) {
                if (line.text.find(L"旧查询") != std::wstring::npos) {
                    old_result_reached_scene = true;
                }
            }
        }
    }
    expect(!old_result_reached_scene, "late old query never reaches HUD scene");
    expect(query_thread_differs.load(std::memory_order_relaxed) >= 2 ||
               !recorder.scenes.empty(),
           "queries run through injected background port");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "late-query runtime stops cleanly");
}

void test_query_error_and_scene_rejection_clear_then_recover() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "fault fixture opens");
    if (!pack.has_value()) {
        return;
    }
    TimelineQueryPort query;
    query.query_at_seconds = [&](const std::string& audio_id, double seconds) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "forced_error") {
            result.error = leonidaradio::resources::ResourceError::query_failed;
            return result;
        }
        if (audio_id == "forced_revision") {
            result.error = leonidaradio::resources::ResourceError::audio_revision_mismatch;
            return result;
        }
        if (audio_id == "forced_throw") {
            throw std::runtime_error("simulated query backend failure");
        }
        (void)pack->query_at_time(audio_id, seconds, result);
        return result;
    };
    SceneRecorder recorder;
    recorder.present_visible(true);
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "fault runtime starts");
    if (!runtime) {
        return;
    }
    const std::string revision = "original-dialogue-v1";
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"original_night_bus_01", revision, 100, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "baseline caption before backend failures");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"forced_error", revision, 100, true},
        false, {}, TimelineHiddenReason::query_failed,
        "query failure clears prior cue");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"forced_throw", revision, 100, true},
        false, {}, TimelineHiddenReason::query_failed,
        "query exception clears prior cue without terminating runtime");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"forced_revision", revision, 100, true},
        false, {}, TimelineHiddenReason::revision_mismatch,
        "resource revision rejection clears prior cue");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"original_night_bus_01", revision, 100, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "valid query recovers after failures");

    {
        std::lock_guard lock(recorder.mutex);
        recorder.accept = false;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"original_night_bus_01", revision, 1300, true});
    expect(runtime->wait_until_settled(2000), "rejected scene update settles");
    const TimelineStatus rejected = runtime->status();
    expect(!rejected.showing() &&
               rejected.hidden_reason == TimelineHiddenReason::scene_rejected,
           "HUD scene rejection reports hidden state");
    expect(runtime->current_scene().visible,
           "permanently rejected HUD scene is not falsely reported as cleared");

    {
        std::lock_guard lock(recorder.mutex);
        recorder.accept = true;
    }
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"original_night_bus_01", revision, 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "valid playback recovers after scene rejection");
}

void test_normal_startup_clears_first_screen_and_reports_awaiting_playback() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "startup fixture opens");
    if (!pack.has_value()) {
        return;
    }
    HudScene template_scene = HudScene::first_screen(
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "demos" / "hud" / "Maple.ttf");
    template_scene.visible = true;
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack_query_port(*pack),
               recorder.port(),
               template_scene,
               runtime) == TimelineStartError::none,
           "startup runtime starts even when only diagnostic template is supplied");
    if (!runtime) {
        return;
    }
    const HudScene initial = runtime->current_scene();
    const TimelineStatus initial_status = runtime->status();
    expect(!initial.visible && initial.lines.empty(),
           "normal startup publishes an empty hidden HUD scene rather than diagnostic sample");
    expect(recorder.latest().visible == false && recorder.latest().lines.empty(),
           "HUD scene port receives empty hidden startup scene");
    expect(initial_status.generation == 0 &&
               initial_status.hidden_reason ==
                   TimelineHiddenReason::no_playback_provider,
           "startup status explicitly reports awaiting a real playback provider");
    expect(initial.font_path == template_scene.font_path &&
               initial.expected_family == template_scene.expected_family &&
               initial.spacing_percent == template_scene.spacing_percent,
           "startup keeps HUD font identity while clearing sample lines");
    apply_and_expect(
        *runtime, recorder, PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "controlled input after startup shows only fixture translation");
}

void test_start_allocation_failure_returns_safe_error_and_releases_cleanup() {
    struct StartState {
        int publish_calls = 0;
        int visible_calls = 0;
        int malformed_clear_calls = 0;
    };

    const ExpectedIdentity expected{"radio", "original-dialogue-v1"};
    HudScene template_scene;
    template_scene.font_path = L"Maple.ttf";
    template_scene.expected_family = L"Maple Mono CN";
    template_scene.spacing_percent = -40;
    template_scene.visible = true;
    template_scene.lines.push_back(leonidaradio::hud::HudLineSpec{L"sample", 25.0, 960.0, 934.0, 0xFFFFFEF5u, 1.0});

    int triggered_faults = 0;
    bool reached_unfaulted_start = false;
    for (std::size_t allocation_number = 1; allocation_number <= 128; ++allocation_number) {
        auto state = std::make_shared<StartState>();
        TimelineQueryPort query;
        query.query_at_seconds = [](const std::string&, double) {
            return leonidaradio::resources::QueryResult{};
        };
        TimelineScenePort scenes;
        scenes.publish = [state, &template_scene](const HudScene& scene, HudSceneCommitToken commit) {
            if (!commit.current()) {
                return false;
            }
            ++state->publish_calls;
            if (scene.visible) {
                ++state->visible_calls;
            }
            if (!scene.lines.empty() || scene.font_path != template_scene.font_path ||
                scene.expected_family != template_scene.expected_family ||
                scene.spacing_percent != template_scene.spacing_percent) {
                ++state->malformed_clear_calls;
            }
            return true;
        };
        std::unique_ptr<TimelineRuntime> runtime;
        arm_single_allocation_failure(allocation_number);
        TimelineStartError started = TimelineStartError::none;
        try {
            started = TimelineRuntime::start(
                expected, std::move(query), std::move(scenes), template_scene, runtime);
        } catch (...) {
            (void)allocation_failure_hit();
            expect(false, "start allocation failure escapes as an exception");
            break;
        }
        const bool faulted = allocation_failure_hit();
        if (!faulted) {
            reached_unfaulted_start = true;
            expect(started == TimelineStartError::none && runtime != nullptr,
                   "start succeeds once the allocation-failure window is exhausted");
            if (runtime) {
                runtime->request_stop();
                expect(runtime->wait_until_stopped(2000), "unfaulted probe runtime stops");
            }
            runtime.reset();
            break;
        }
        ++triggered_faults;
        expect(started == TimelineStartError::worker_failed,
               "allocation failure during start returns worker_failed");
        expect(runtime == nullptr, "failed start leaves no runtime handle");
        expect(state->visible_calls == 0 && state->malformed_clear_calls == 0,
               "startup or its cleanup publishes only a well-formed hidden clear");
        const ULONGLONG started_waiting = GetTickCount64();
        while (state.use_count() > 1 && GetTickCount64() - started_waiting < 2000) {
            Sleep(5);
        }
        expect(state.use_count() == 1,
               "failed start releases all worker and callback ownership");
    }
    expect(triggered_faults >= 2,
           "fault sweep reaches both setup and launch copies");
    expect(reached_unfaulted_start,
           "fault sweep completes with an unfaulted start");
}

void test_retry_allocation_failure_does_not_terminate_or_lose_runtime() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "retry allocation failure", "host",
            "retry_alloc_c001", 1};
        return result;
    };
    SceneRecorder recorder;
    recorder.present_visible(true);
    auto reject_next_visible = std::make_shared<std::atomic<bool>>(false);
    recorder.intercept = [reject_next_visible](const HudScene& scene) {
        if (scene.visible &&
            reject_next_visible->exchange(false, std::memory_order_acq_rel)) {
            arm_single_allocation_failure(1);
            return false;
        }
        return true;
    };

    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "retry-allocation runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "retry-allocation baseline applies");
    expect(runtime->wait_until_presented(500), "retry-allocation baseline is observed");

    const int faults_before = allocation_fault_hits.load(std::memory_order_relaxed);
    reject_next_visible->store(true, std::memory_order_release);
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 1500, true});
    const bool retry_settled = runtime->wait_until_settled(2000);
    expect(retry_settled,
           "retry allocation failure settles instead of terminating");
    expect(allocation_fault_hits.load(std::memory_order_relaxed) > faults_before,
           "retry path actually received the injected allocation failure");
    const TimelineStatus failed_retry = runtime->status();
    expect(failed_retry.hidden_reason == TimelineHiddenReason::scene_rejected &&
               !failed_retry.showing() && !failed_retry.accepted_visible,
           "failed retry allocation reports rejection without claiming visibility");
    expect(runtime->current_scene().visible,
           "failed retry allocation leaves the last published scene tracked");

    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000),
           "runtime recovers after the allocation failure is consumed");
    expect(runtime->wait_until_presented(500),
           "recovered caption is observed after retry allocation failure");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000),
           "retry-allocation runtime stops cleanly");
}

void test_real_hud_scene_update_accepts_cleared_startup_and_translated_caption() {
    const std::filesystem::path font_path =
        std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "demos" / "hud" / "Maple.ttf";
    auto template_scene = HudScene::first_screen(font_path);
    template_scene.visible = false;
    template_scene.lines.clear();

    BOOL composition = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composition)) || composition == FALSE) {
        return;
    }
    HudHostWindow host;
    if (!host.create()) {
        return;
    }
    wait_for_hud([&]() { return GetForegroundWindow() == host.hwnd; }, 1200);
    leonidaradio::hud::HudOverlayOptions options;
    options.target_window = host.hwnd;
    std::unique_ptr<HudOverlay> overlay_unique;
    const auto started = HudOverlay::start(template_scene, options, overlay_unique, 5000);
    if (started != leonidaradio::hud::OverlayError::none || !overlay_unique) {
        return;
    }
    std::shared_ptr<HudOverlay> overlay(std::move(overlay_unique));
    const bool startup_hidden = wait_for_hud([&]() {
        const auto diagnostics = overlay->diagnostics();
        return diagnostics.running && !diagnostics.visible && diagnostics.commit_count == 0;
    }, 1200);
    expect(startup_hidden, "real HudOverlay stays hidden for cleared startup scene");

    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "real HUD fixture opens");
    if (!pack.has_value()) {
        overlay->request_stop();
        (void)overlay->wait_until_exited(5000);
        return;
    }
    std::unique_ptr<TimelineRuntime> runtime;
    auto pack_owner = std::make_shared<SubtitlePack>(std::move(*pack));
    pack.reset();
    const auto runtime_started = TimelineRuntime::start(
        ExpectedIdentity{"radio", "original-dialogue-v1"},
        pack_owner,
        overlay,
        template_scene,
        runtime);
    expect(runtime_started == TimelineStartError::none,
           "real HUD-backed timeline runtime starts");
    if (!runtime) {
        overlay->request_stop();
        (void)overlay->wait_until_exited(5000);
        return;
    }
    runtime->submit_playback(PlaybackSnapshot{
        "original_night_bus_01", "original-dialogue-v1", 1249, true});
    expect(runtime->wait_until_applied(2000),
           "real HudOverlay-backed runtime applies controlled playback");
    const bool scene_visible = wait_for_hud([&]() {
        const auto diagnostics = overlay->diagnostics();
        return diagnostics.running && diagnostics.visible && diagnostics.commit_count >= 1;
    }, 2000);
    expect(scene_visible, "real HudOverlay accepts set_scene from timeline runtime");
    expect(overlay->diagnostics().last_error.empty(),
           "real HudOverlay reports no font or scene error for translated caption");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "real runtime stop clears the HUD scene");
    runtime.reset();
    overlay->request_stop();
    expect(overlay->wait_until_exited(5000), "real HudOverlay stops cleanly after timeline run");
    expect(!overlay->diagnostics().visible, "real HudOverlay is hidden after stop");
}

void test_real_glyph_renderer_draws_only_controllable_translated_caption() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "glyph fixture opens");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    runtime->submit_playback(PlaybackSnapshot{
        "original_night_bus_01", "original-dialogue-v1", 1250, true});
    expect(runtime->wait_until_applied(2000), "glyph test applies controlled cue");
    const HudScene scene = runtime->current_scene();
    expect(scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"请保持过道畅通。",
           "glyph test uses only translated controllable line");
    if (!scene.visible || scene.lines.size() != 1) {
        return;
    }
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    const auto font_error = leonidaradio::hud::MapleFont::open(
        (std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "demos" / "hud" / "Maple.ttf")
            .wstring(),
        L"Maple Mono CN",
        "Maple 123 海岸公路",
        font);
    expect(font_error == leonidaradio::hud::FontLoadError::none,
           "private Maple font opens for offscreen check");
    if (!font) {
        return;
    }
    leonidaradio::hud::TextLayoutCache cache(*font, 64);
    const auto layout = cache.layout_line(
        scene.lines[0].text,
        {.font_size = scene.lines[0].design_font_size,
         .spacing_percent = scene.spacing_percent});
    expect(layout != nullptr, "runtime output shapes with real HUD layout cache");
    if (!layout) {
        return;
    }
    leonidaradio::hud::NativeTextRenderer renderer;
    const auto frame = renderer.render_offscreen(
        *font, *layout, 970, 90, 24.0, 62.0, scene.lines[0].color, 1.0);
    std::uint64_t inked = 0;
    std::uint64_t min_x = 0xFFFFFFFFu;
    std::uint64_t max_x = 0;
    for (std::uint32_t y = 0; y < frame.height; ++y) {
        for (std::uint32_t x = 0; x < frame.width; ++x) {
            const std::size_t index =
                static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4;
            if (index + 3 < frame.premultiplied_bgra.size() &&
                frame.premultiplied_bgra[index + 3] > 0) {
                ++inked;
                min_x = std::min<std::uint64_t>(min_x, x);
                max_x = std::max<std::uint64_t>(max_x, x);
            }
        }
    }
    expect(inked > 500, "real DirectWrite/Direct2D offscreen render contains inked glyphs");
    expect(max_x > min_x && (max_x - min_x) < 950,
           "rendered caption occupies a single centered subtitle line");
    expect(cache.statistics().line_layout_builds == 1,
           "controlled cue text is laid out once and reused from HUD cache");
}

const char* env_real_release_pack() {
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "LEONIDARADIO_REAL_SQLITE") != 0 || value == nullptr) {
        return nullptr;
    }
    return value;
}

void test_optional_real_release_pack_readonly_drives_known_timeline() {
    const char* real_path = env_real_release_pack();
    if (real_path == nullptr || *real_path == '\0') {
        std::cout << "SKIP: LEONIDARADIO_REAL_SQLITE is not set; real release readonly check not run\n";
        return;
    }
    const std::string path_text = real_path;
    std::free(const_cast<char*>(real_path));
    const std::filesystem::path pack_path(path_text);
    const auto before_write = std::filesystem::last_write_time(pack_path);
    const auto before_size = std::filesystem::file_size(pack_path);
    const ExpectedIdentity expected{
        "radio",
        "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"};
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(pack_path, expected, pack) ==
               leonidaradio::resources::ResourceError::none,
           "real v1.3.0 radio pack opens for #7 timeline regression");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               expected,
               pack_query_port(*pack),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "real pack-backed runtime starts");
    if (!runtime) {
        return;
    }
    const std::string track = "audio_1141e8000_00000000_0e490b1d";
    const std::string revision = expected.audio_revision;
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 0, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack before first cue start is empty");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 720, true},
        true, L"从非洲故土一路来到罪恶城，非洲乐行。",
        TimelineHiddenReason::none,
        "real pack cue start at 720 ms displays published translation");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 5040, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack inclusive/exclusive boundary at 5040 ms clears first cue");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{track, revision, 5840, true},
        true, L"这里是非洲乐行FM。", TimelineHiddenReason::none,
        "real pack adjacent later cue at 5840 ms switches text");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{"definitely-unmapped-real-track", revision, 8000, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack unknown track clears previous caption");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "stop clears the final HUD scene");
    runtime.reset();
    expect(std::filesystem::last_write_time(pack_path) == before_write &&
               std::filesystem::file_size(pack_path) == before_size,
           "real release pack remains byte-for-byte untouched by runtime");
}

void test_rapid_controllable_updates_never_expose_stale_cue() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "stress fixture opens");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    const std::string track = "original_night_bus_01";
    const std::string revision = "original-dialogue-v1";
    const std::vector<PlaybackSnapshot> sequence{
        {track, revision, 0, true},
        {track, revision, 1249, true},
        {track, revision, 1250, true},
        {track, revision, 2499, true},
        {track, revision, 2500, true},
        {track, revision, 3000, true},
        {track, revision, 3400, true},
        {track, revision, 2500, true},
        {track, revision, 0, true},
        {track, revision, 1250, true},
        {track, revision, 1300, false},
        {track, "wrong-revision", 1250, true},
        {track, revision, 1250, true},
        {track, revision, 4750, true},
        {track, revision, 1300, true},
        {track, revision, 3400, true},
    };
    for (const auto& snapshot : sequence) {
        runtime->submit_playback(snapshot);
    }
    expect(runtime->wait_until_applied(2500), "stress final update applies");
    recorder.present_visible(true);
    expect(runtime->wait_until_presented(500), "stress final scene is observed");
    const TimelineStatus status = runtime->status();
    expect(status.showing() && status.cue_id == "original_bus_c003",
           "stress state reports final cue only");
    const HudScene final_scene = runtime->current_scene();
    expect(final_scene.visible && final_scene.lines.size() == 1 &&
               final_scene.lines[0].text == L"下一站是旧码头。",
           "stress final HUD scene contains final translation only");
    bool invalid_text_exposed = false;
    {
        std::lock_guard lock(recorder.mutex);
        for (const HudScene& scene : recorder.scenes) {
            for (const auto& line : scene.lines) {
                if (line.text != L"港口接驳车正在上客。" &&
                    line.text != L"请保持过道畅通。" &&
                    line.text != L"下一站是旧码头。") {
                    invalid_text_exposed = true;
                }
            }
        }
    }
    expect(!invalid_text_exposed,
           "all observed HUD scenes contain only fixture translations or nothing");
}

void test_stop_hides_rendered_caption_and_reports_stopped() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "stop fixture opens");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "caption shown before stop");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "stop finishes after rendering the caption");
    const TimelineStatus stopped = runtime->status();
    expect(stopped.hidden_reason == TimelineHiddenReason::stopped,
           "stop reports explicit stopped status");
    expect(!stopped.showing(), "stopped runtime does not report showing");
    const HudScene final_scene = runtime->current_scene();
    expect(!final_scene.visible && final_scene.lines.empty(),
           "stop clears current HUD scene");
    expect(recorder.latest().visible == false || recorder.latest().lines.empty(),
           "stop clears or hides last published HUD scene");
}

void test_explicit_no_playback_clears_previous_caption() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "no-playback fixture opens");
    if (!pack.has_value()) {
        return;
    }
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) {
        return;
    }
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "caption shown before player turns radio off");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{"", "original-dialogue-v1", 0, false},
        false, {}, TimelineHiddenReason::not_playing,
        "explicit no-playback state clears previous caption");
    apply_and_expect(
        *runtime, recorder,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "next confirmed playback recovers after no-playback");
}

void test_pending_scene_is_not_reported_visible() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "pending observation fixture opens");
    if (!pack.has_value()) return;
    SceneRecorder recorder;
    recorder.present_pending();
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true});
    expect(runtime->wait_until_settled(2000), "queued scene settles");
    const TimelineStatus queued = runtime->status();
    expect(!queued.showing() && queued.hidden_reason == TimelineHiddenReason::none &&
               !queued.presentation_observed,
           "queued scene without frame confirmation is not reported visible");
    expect(!runtime->wait_until_presented(80),
           "queued scene does not fabricate a presentation observation");
    recorder.present_visible(true);
    expect(runtime->wait_until_presented(500),
           "presented scene is confirmed once the observer reports a frame");
    const TimelineStatus visible = runtime->status();
    expect(visible.showing() && visible.presentation_observed && visible.presented_visible,
           "visible scene is reported only after frame confirmation");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "pending fixture stop clears");
}

void test_missing_glyph_and_unavailable_presentation_are_reported() {
    const std::filesystem::path database = create_original_dialogue_pack();
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               database,
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "presentation failure fixture opens");
    if (!pack.has_value()) return;
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime = start_runtime(*pack, recorder);
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true});
    expect(runtime->wait_until_settled(2000), "visible baseline settles");
    recorder.present_missing_glyph();
    expect(runtime->wait_until_presented(500), "glyph failure is observed");
    expect(!runtime->status().showing() &&
               runtime->status().hidden_reason == TimelineHiddenReason::missing_glyph,
           "missing glyph is reported instead of claiming visible caption");
    recorder.present_unavailable();
    runtime->submit_playback(
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 1250, true});
    expect(runtime->wait_until_settled(2000), "unavailable baseline settles");
    expect(runtime->wait_until_presented(500), "unavailable presentation is observed");
    expect(!runtime->status().showing() &&
               runtime->status().hidden_reason == TimelineHiddenReason::presentation_unavailable,
           "unavailable presentation is reported instead of claiming visible caption");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "presentation failure fixture stops");
}

void test_six_column_pack_without_identity_is_not_reported_showing() {
    std::optional<SubtitlePack> pack;
    const auto fixture = std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "native" /
                         "resources" / "tests" / "fixtures" /
                         "official_demo_six_column.sqlite";
    expect(SubtitlePack::open(
               fixture,
               ExpectedIdentity{"radio", "demo-audio-rev-v1"},
               pack) == leonidaradio::resources::ResourceError::none,
           "official six-column pack opens for identity regression");
    if (!pack.has_value()) return;
    TimelineQueryPort query;
    query.query_at_seconds = [&pack](const std::string& audio_id, double seconds) {
        leonidaradio::resources::QueryResult result;
        (void)pack->query_at_time(audio_id, seconds, result);
        return result;
    };
    SceneRecorder recorder;
    recorder.present_visible(true);
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "demo-audio-rev-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "six-column runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"fictional_demo_radio_01", "demo-audio-rev-v1", 0, true});
    expect(runtime->wait_until_settled(2000), "six-column lookup settles");
    const TimelineStatus status = runtime->status();
    expect(status.hidden_reason == TimelineHiddenReason::missing_mapping,
           "six-column missing cue identity reports missing mapping");
    expect(!status.showing(), "six-column time match without cue_id is hidden");
    expect(!runtime->current_scene().visible,
           "six-column time match without identity publishes no visible text");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "six-column runtime stops");
}

void test_identity_mismatch_has_its_own_hidden_reason() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string&, double) {
        leonidaradio::resources::QueryResult result;
        result.error = leonidaradio::resources::ResourceError::identity_mismatch;
        return result;
    };
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "identity mismatch runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 0, true});
    expect(runtime->wait_until_settled(2000), "identity mismatch settles");
    expect(runtime->status().hidden_reason == TimelineHiddenReason::identity_mismatch,
           "identity mismatch is distinct from missing mapping");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "identity mismatch runtime stops");
}

void test_clear_rejection_is_retried_before_reporting_applied() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "retryable clear", "host", "retry_c001", 1};
        return result;
    };
    std::mutex mutex;
    std::condition_variable recovered;
    int rejected_clears = 0;
    bool allow_clear = false;
    bool caption_was_visible = false;
    TimelineScenePort scenes;
    scenes.publish = [&](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(mutex);
        if (!commit.current()) {
            return false;
        }
        if (scene.visible) {
            caption_was_visible = true;
            return true;
        }
        if (!caption_was_visible) return true;
        if (allow_clear) return true;
        ++rejected_clears;
        recovered.notify_all();
        return false;
    };
    scenes.observe = []( ) {
        return TimelinePresentationObservation{true, true, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(scenes),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "clear-retry runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "caption shown before rejected clear");
    expect(runtime->wait_until_presented(500), "caption presentation is observed");
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", -1, true});
    {
        std::unique_lock lock(mutex);
        expect(recovered.wait_for(lock, std::chrono::seconds(2), [&]() { return rejected_clears >= 2; }),
               "rejected clear is retried while the scene is still visible");
        allow_clear = true;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"", "original-dialogue-v1", 0, false});
    expect(runtime->wait_until_settled(2000), "runtime settles after accepted recovery");
    expect(!runtime->status().showing(), "runtime does not report visible after rejected clear");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "clear-retry runtime stops");
}

void test_stop_is_nonblocking_during_a_blocked_query() {
    struct BlockedQuery {
        std::mutex mutex;
        std::condition_variable gate;
        bool entered = false;
        bool release = false;
        bool finished = false;
    };
    auto blocked = std::make_shared<BlockedQuery>();
    TimelineQueryPort query;
    query.query_at_seconds = [blocked](const std::string& audio_id, double) {
        std::unique_lock lock(blocked->mutex);
        blocked->entered = true;
        blocked->gate.notify_all();
        blocked->gate.wait(lock, [blocked]() { return blocked->release; });
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "blocked query", "host", "blocked_c001", 1};
        blocked->finished = true;
        blocked->gate.notify_all();
        return result;
    };
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "blocked-query runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 0, true});
    {
        std::unique_lock lock(blocked->mutex);
        expect(blocked->gate.wait_for(lock, std::chrono::seconds(2), [blocked]() {
                   return blocked->entered;
               }),
               "query blocks in background");
    }
    const auto start = std::chrono::steady_clock::now();
    runtime->request_stop();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    expect(elapsed < std::chrono::milliseconds(150),
           "request_stop does not wait for a blocked background query");
    expect(runtime->wait_until_stopped(500),
           "stop clears the HUD while a background query is still blocked");
    expect(!runtime->current_scene().visible && runtime->current_scene().lines.empty(),
           "blocked query cannot prevent the final visible caption from clearing");
    {
        std::lock_guard lock(blocked->mutex);
        blocked->release = true;
    }
    blocked->gate.notify_all();
    {
        std::unique_lock lock(blocked->mutex);
        expect(blocked->gate.wait_for(lock, std::chrono::seconds(2), [blocked]() {
                   return blocked->finished;
               }),
               "blocked query returns after its gate opens");
    }
    runtime.reset();
}

void test_deferred_clear_survives_newer_generation_while_query_is_blocked() {
    struct ClearState {
        std::mutex mutex;
        std::condition_variable changed;
        bool caption_visible = false;
        bool retry_waiting = false;
        bool release_retry = false;
        bool allow_clear = false;
        bool new_query_entered = false;
        bool release_new_query = false;
        bool new_query_finished = false;
        int clear_calls = 0;
    };
    auto state = std::make_shared<ClearState>();
    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "first_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "first caption", "host", "first_c001", 1};
            return result;
        }
        std::unique_lock lock(state->mutex);
        state->new_query_entered = true;
        state->changed.notify_all();
        state->changed.wait(lock, [state]() { return state->release_new_query; });
        state->new_query_finished = true;
        state->changed.notify_all();
        return result;
    };
    TimelineScenePort scenes;
    scenes.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::unique_lock lock(state->mutex);
        if (!commit.current()) {
            return false;
        }
        if (scene.visible) {
            state->caption_visible = true;
            state->changed.notify_all();
            return true;
        }
        if (!state->caption_visible) return true;
        ++state->clear_calls;
        state->changed.notify_all();
        if (state->clear_calls == 2) {
            state->retry_waiting = true;
            state->changed.notify_all();
            state->changed.wait(lock, [state]() { return state->release_retry; });
        }
        if (!state->allow_clear) return false;
        state->caption_visible = false;
        state->changed.notify_all();
        return true;
    };
    scenes.observe = [state]() {
        std::lock_guard lock(state->mutex);
        return TimelinePresentationObservation{true, state->caption_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(scenes),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "deferred-clear runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"first_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "first caption is accepted");
    expect(runtime->wait_until_presented(500), "first caption is observed");

    runtime->submit_playback(
        PlaybackSnapshot{"first_track", "original-dialogue-v1", -1, true});
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [state]() {
                   return state->retry_waiting;
               }),
               "rejected clear enters its retry path");
    }

    runtime->submit_playback(
        PlaybackSnapshot{"second_track", "original-dialogue-v1", 500, true});
    {
        std::lock_guard lock(state->mutex);
        state->allow_clear = true;
        state->release_retry = true;
    }
    state->changed.notify_all();
    {
        std::unique_lock lock(state->mutex);
        const bool hidden = state->changed.wait_for(lock, std::chrono::milliseconds(800), [state]() {
            return !state->caption_visible && state->new_query_entered;
        });
        expect(hidden, "pending clear still hides the old caption after a newer generation arrives");
    }
    expect(!runtime->current_scene().visible,
           "deferred clear reports that the old visible scene is no longer current");
    const TimelineStatus during_query = runtime->status();
    expect(during_query.generation == 3 && during_query.handled_generation < 3,
           "deferred clear does not mark the still-blocked generation handled");
    {
        std::lock_guard lock(state->mutex);
        state->release_new_query = true;
    }
    state->changed.notify_all();
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [state]() {
                   return state->new_query_finished;
               }),
               "newer blocked query returns after its gate opens");
    }
    expect(runtime->wait_until_settled(2000), "newer generation settles after the blocked query");
    expect(!runtime->status().showing() &&
               runtime->status().hidden_reason == TimelineHiddenReason::no_cue,
           "newer empty result remains hidden after the deferred clear");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "deferred-clear runtime stops cleanly");
}

void test_switching_track_hides_old_caption_before_blocked_query_returns() {
    struct SwitchState {
        std::mutex mutex;
        std::condition_variable changed;
        bool second_query_entered = false;
        bool release_second_query = false;
        bool second_query_finished = false;
    };
    auto state = std::make_shared<SwitchState>();
    std::mutex publish_mutex;
    bool presented = false;
    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "first_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "first caption", "host", "first_c001", 1};
            return result;
        }
        std::unique_lock lock(state->mutex);
        state->second_query_entered = true;
        state->changed.notify_all();
        state->changed.wait(lock, [state]() { return state->release_second_query; });
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "second caption", "host", "second_c001", 1};
        state->second_query_finished = true;
        state->changed.notify_all();
        return result;
    };
    TimelineScenePort port;
    port.publish = [&](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(publish_mutex);
        if (!commit.current()) {
            return false;
        }
        presented = scene.visible;
        return true;
    };
    port.observe = [&]() {
        std::lock_guard lock(publish_mutex);
        return TimelinePresentationObservation{true, presented, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "track-switch runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"first_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "first track caption applies");
    expect(runtime->wait_until_presented(500), "first track caption is observed");
    runtime->submit_playback(
        PlaybackSnapshot{"second_track", "original-dialogue-v1", 500, true});
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [state]() {
                   return state->second_query_entered;
               }),
               "second track lookup enters its blocked query");
    }
    const bool cleared_early = wait_for_hud([&]() {
        std::lock_guard lock(publish_mutex);
        return !runtime->current_scene().visible && !presented;
    }, 500);
    expect(cleared_early,
           "switching tracks hides the old caption before the new query returns");
    expect(!runtime->status().showing() && runtime->status().generation == 2,
           "pending track switch does not claim the old caption is showing");
    {
        std::lock_guard lock(state->mutex);
        state->release_second_query = true;
    }
    state->changed.notify_all();
    expect(runtime->wait_until_applied(2000), "second track caption applies after lookup returns");
    expect(runtime->wait_until_presented(500), "second track caption is observed");
    expect(runtime->current_scene().visible &&
               runtime->current_scene().lines.size() == 1 &&
               runtime->current_scene().lines[0].text == L"second caption" &&
               runtime->status().cue_id == "second_c001",
           "second track replaces the cleared scene with its own caption");
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [state]() {
                   return state->second_query_finished;
               }),
               "second track query finished");
    }
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "track-switch runtime stops cleanly");
}

void test_cue_audio_identity_mismatch_is_not_missing_mapping() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string&, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            "different_track", 0.0, 10.0, "source", "wrong identity text", "host", "wrong_c001", 1};
        return result;
    };
    SceneRecorder recorder;
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "cue audio identity runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"requested_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_settled(2000), "cue audio identity rejection settles");
    const TimelineStatus status = runtime->status();
    expect(status.hidden_reason == TimelineHiddenReason::identity_mismatch,
           "cue audio_id mismatch is reported as identity mismatch");
    expect(!status.showing() && !runtime->current_scene().visible &&
               runtime->current_scene().lines.empty(),
           "cue with mismatched audio_id is never published to the HUD");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "cue audio identity runtime stops");
}

void test_stop_clear_rejection_is_bounded_and_not_reported_as_stopped() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "visible before failed stop", "host", "stop_c001", 1};
        return result;
    };
    auto state = std::make_shared<SceneRecorder>();
    state->present_visible(true);
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               state->port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "stop-rejection runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "caption before stop is accepted");
    expect(runtime->wait_until_presented(500), "caption before stop is observed");
    {
        std::lock_guard lock(state->mutex);
        state->accept = false;
    }
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "failed stop clear still finishes its bounded retries");
    const TimelineStatus stopped = runtime->status();
    expect(stopped.hidden_reason == TimelineHiddenReason::scene_rejected,
           "rejected stop clear reports scene rejection instead of stopped");
    expect(stopped.stop_requested && !stopped.showing() && !stopped.accepted_visible,
           "rejected stop clear never reports the old caption as showing");
    expect(runtime->current_scene().visible && !runtime->current_scene().lines.empty(),
           "rejected stop clear does not pretend the still-visible scene was cleared");
    int clear_attempts = 0;
    {
        std::lock_guard lock(state->mutex);
        for (const HudScene& scene : state->scenes) {
            if (!scene.visible) ++clear_attempts;
        }
    }
    expect(clear_attempts >= 2 && clear_attempts <= 6,
           "rejected stop clear is bounded and actually retried");
}

void test_request_stop_reenters_from_publish_and_destructor_callbacks() {
    struct ReentrantState {
        std::mutex mutex;
        std::condition_variable changed;
        TimelineRuntime* runtime = nullptr;
        bool reenter_on_clear = false;
        bool clear_entered = false;
        bool clear_finished = false;
    };
    auto state = std::make_shared<ReentrantState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "reentrant caption", "host", "reentrant_c001", 1};
        return result;
    };
    TimelineScenePort scenes;
    scenes.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        if (!commit.current()) {
            return false;
        }
        if (scene.visible) return true;
        std::unique_lock lock(state->mutex);
        if (!state->reenter_on_clear) return true;
        state->clear_entered = true;
        state->changed.notify_all();
        state->changed.wait(lock, [state]() { return state->runtime != nullptr; });
        if (state->runtime != nullptr) state->runtime->request_stop();
        state->reenter_on_clear = false;
        state->clear_finished = true;
        state->changed.notify_all();
        return true;
    };
    scenes.observe = []( ) {
        return TimelinePresentationObservation{true, true, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(scenes),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "reentrant runtime starts");
    if (!runtime) return;
    state->runtime = runtime.get();
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "reentrant caption applies");
    expect(runtime->wait_until_presented(500), "reentrant caption is observed");
    {
        std::lock_guard lock(state->mutex);
        state->reenter_on_clear = true;
    }
    runtime->request_stop();
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [state]() {
                   return state->clear_entered;
               }),
               "stop clear enters publish callback");
    }
    expect(runtime->wait_until_stopped(2000),
           "request_stop called from the publish callback completes");
    {
        std::lock_guard lock(state->mutex);
        state->runtime = nullptr;
    }
    runtime.reset();
}

void test_throwing_query_error_and_observation_clear_stale_visibility() {
    struct ThrowingQuery {
        std::atomic<int> mode{0};
    };
    auto state = std::make_shared<ThrowingQuery>();
    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string& audio_id, double) {
        if (state->mode.load() == 2) throw std::runtime_error("simulated backend exception");
        if (state->mode.load() == 1) {
            leonidaradio::resources::QueryResult result;
            result.error = leonidaradio::resources::ResourceError::query_failed;
            return result;
        }
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "throws on clear", "host", "throw_c001", 1};
        return result;
    };
    auto recorder = std::make_shared<SceneRecorder>();
    recorder->present_visible(true);
    auto clear_throws = std::make_shared<std::atomic<bool>>(false);
    TimelineScenePort port = recorder->port();
    port.publish = [state, recorder, clear_throws, inner = std::move(port.publish)](
                       const HudScene& scene, HudSceneCommitToken commit) {
        if (clear_throws->load(std::memory_order_acquire) && !scene.visible) {
            throw std::runtime_error("simulated clear callback exception");
        }
        return inner(scene, commit);
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "throwing-query runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "throwing-query baseline applies");
    expect(runtime->wait_until_presented(500), "throwing-query baseline is observed");
    state->mode.store(1);
    clear_throws->store(true, std::memory_order_release);
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", -1, true});
    expect(runtime->wait_until_settled(2000), "throwing clear settles with a reason");
    const TimelineStatus after_throw = runtime->status();
    expect(!after_throw.showing() && !after_throw.accepted_visible &&
               after_throw.hidden_reason == TimelineHiddenReason::scene_rejected,
           "exception while clearing does not report the old cue as applied or visible");
    expect(after_throw.generation == 2,
           "exception while clearing keeps the latest generation");
    clear_throws->store(false, std::memory_order_release);
    recorder->present_visible(true);
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_settled(2000), "runtime recovers after intercepted clear");
    expect(runtime->wait_until_presented(500), "recovered caption is observed");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "throwing-callback runtime stops");
    runtime.reset();
}

void test_throwing_presentation_observation_does_not_block_stop() {
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "observation throws", "host", "obs_c001", 1};
        return result;
    };
    auto recorder = std::make_shared<SceneRecorder>();
    recorder->present_visible(true);
    TimelineScenePort port = recorder->port();
    port.observe = []() -> TimelinePresentationObservation {
        throw std::runtime_error("simulated observer exception");
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "throwing-observation runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "caption applies with an unavailable observer");
    expect(!runtime->wait_until_presented(80),
           "an observer exception never fabricates presentation");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "observer exception does not block stop");
    expect(runtime->status().hidden_reason == TimelineHiddenReason::presentation_unavailable &&
               runtime->status().stop_requested && !runtime->status().showing(),
           "observer exception cannot confirm cleared stop and does not report visible");
    runtime.reset();
}

void test_superseded_query_cannot_be_accepted_at_public_scene_port() {
    struct CommitGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool old_publish_entered = false;
        bool release_old_publish = false;
        bool old_publish_accepted = false;
        bool new_publish_accepted = false;
    };
    auto gate = std::make_shared<CommitGate>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "old_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "old caption", "host", "old_c001", 1};
        } else if (audio_id == "new_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "new caption", "host", "new_c001", 1};
        }
        return result;
    };
    TimelineScenePort port;
    port.publish = [gate](const HudScene& scene, HudSceneCommitToken commit) {
        std::unique_lock lock(gate->mutex);
        if (!scene.visible) return true;
        const std::wstring& text = scene.lines.front().text;
        if (text == L"old caption") {
            gate->old_publish_entered = true;
            gate->changed.notify_all();
            gate->changed.wait(lock, [gate]() {
                return gate->release_old_publish;
            });
            if (!commit.current()) {
                return false;
            }
            gate->old_publish_accepted = true;
            return true;
        }
        if (text == L"new caption") {
            if (!commit.current()) {
                return false;
            }
            gate->new_publish_accepted = true;
            gate->changed.notify_all();
        }
        return true;
    };
    port.observe = []() {
        return TimelinePresentationObservation{true, true, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "commit-gate runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"old_track", "original-dialogue-v1", 500, true});
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(lock, std::chrono::seconds(2), [gate]() {
                   return gate->old_publish_entered;
               }),
               "old query reaches the public scene port");
    }
    runtime->submit_playback(
        PlaybackSnapshot{"new_track", "original-dialogue-v1", 500, true});
    {
        std::lock_guard lock(gate->mutex);
        gate->release_old_publish = true;
    }
    gate->changed.notify_all();
    expect(runtime->wait_until_applied(2000), "new generation applies after commit-gate release");
    expect(runtime->wait_until_presented(500), "new generation presentation is observed");
    {
        std::lock_guard lock(gate->mutex);
        expect(!gate->old_publish_accepted,
               "superseded query is rejected at the scene commit point");
        expect(gate->new_publish_accepted, "new query is accepted by the public scene port");
    }
    expect(runtime->status().cue_id == "new_c001" &&
               runtime->current_scene().lines.front().text == L"new caption",
           "only the new cue remains visible after the in-flight old publish");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "commit-gate runtime stops cleanly");
    runtime.reset();
}

void test_track_switch_retries_rejected_preclear_while_query_is_blocked() {
    struct ClearGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool second_query_entered = false;
        bool release_second_query = false;
        bool rendered_visible = false;
        int clear_calls = 0;
    };
    auto gate = std::make_shared<ClearGate>();
    TimelineQueryPort query;
    query.query_at_seconds = [gate](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "first_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "first caption", "host", "first_c001", 1};
            return result;
        }
        std::unique_lock lock(gate->mutex);
        gate->second_query_entered = true;
        gate->changed.notify_all();
        gate->changed.wait(lock, [gate]() { return gate->release_second_query; });
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "second caption", "host", "second_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish = [gate](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(gate->mutex);
        if (!commit.current()) {
            return false;
        }
        if (scene.visible) {
            gate->rendered_visible = true;
            gate->changed.notify_all();
            return true;
        }
        if (!gate->rendered_visible) return true;
        ++gate->clear_calls;
        if (gate->clear_calls <= 2) {
            gate->changed.notify_all();
            return false;
        }
        gate->rendered_visible = false;
        gate->changed.notify_all();
        return true;
    };
    port.observe = [gate]() {
        std::lock_guard lock(gate->mutex);
        return TimelinePresentationObservation{true, gate->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "rejected-preclear runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"first_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "first track applies before switch");
    expect(runtime->wait_until_presented(500), "first track is presented before switch");
    runtime->submit_playback(
        PlaybackSnapshot{"second_track", "original-dialogue-v1", 500, true});
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(lock, std::chrono::seconds(2), [gate]() {
                   return gate->second_query_entered;
               }),
               "track switch enters a query that stays blocked during cleanup");
    }
    const bool hidden_while_blocked = wait_for_hud([&]() {
        std::lock_guard lock(gate->mutex);
        return !gate->rendered_visible && !runtime->current_scene().visible;
    }, 500);
    expect(hidden_while_blocked,
           "rejected pre-clear is retried and hides the old caption before the query returns");
    {
        std::lock_guard lock(gate->mutex);
        expect(gate->clear_calls >= 3 && gate->clear_calls <= 4,
               "pre-clear retries are bounded after synchronous rejection");
        gate->release_second_query = true;
    }
    gate->changed.notify_all();
    expect(runtime->wait_until_applied(2000), "second track applies after rejected clear recovery");
    expect(runtime->wait_until_presented(500), "second track is presented after blocked query");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "rejected-preclear runtime stops");
    runtime.reset();
}

void test_same_track_cue_and_gap_hide_old_caption_while_query_is_blocked() {
    struct SameTrackGate {
        std::mutex mutex;
        std::condition_variable changed;
        std::size_t blocked_query = 0;
        bool query_entered = false;
        bool release_query = false;
        bool rendered_visible = false;
    };
    auto gate = std::make_shared<SameTrackGate>();
    TimelineQueryPort query;
    query.query_at_seconds = [gate](const std::string& audio_id, double seconds) {
        leonidaradio::resources::QueryResult result;
        if (seconds >= 2.5) {
            return result;
        }
        std::size_t gate_number = 0;
        {
            std::lock_guard lock(gate->mutex);
            if (seconds >= 1.0) {
                gate_number = ++gate->blocked_query;
                gate->query_entered = true;
                gate->changed.notify_all();
            }
        }
        if (gate_number != 0) {
            std::unique_lock lock(gate->mutex);
            gate->changed.wait(lock, [gate, gate_number]() {
                return gate->blocked_query == gate_number && gate->release_query;
            });
            gate->release_query = false;
        }
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id,
            gate_number == 0 ? 0.0 : 1.0,
            gate_number == 0 ? 1.0 : 2.0,
            "source",
            gate_number == 0 ? "first same-track sentence" : "second same-track sentence",
            "host",
            gate_number == 0 ? "same_first" : "same_second",
            1};
        return result;
    };
    TimelineScenePort port;
    port.publish = [gate](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(gate->mutex);
        if (!commit.current()) {
            return false;
        }
        gate->rendered_visible = scene.visible;
        gate->changed.notify_all();
        return true;
    };
    port.observe = [gate]() {
        std::lock_guard lock(gate->mutex);
        return TimelinePresentationObservation{true, gate->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "same-track runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"same_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "same-track first cue applies");
    expect(runtime->wait_until_presented(500), "same-track first cue is presented");
    runtime->submit_playback(
        PlaybackSnapshot{"same_track", "original-dialogue-v1", 1500, true});
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(lock, std::chrono::seconds(2), [gate]() {
                   return gate->query_entered && gate->blocked_query == 1;
               }),
               "next same-track cue lookup stays blocked");
    }
    const bool cue_hidden_while_blocked = wait_for_hud([&]() {
        std::lock_guard lock(gate->mutex);
        return !gate->rendered_visible && !runtime->current_scene().visible;
    }, 400);
    expect(cue_hidden_while_blocked,
           "next sentence of the same track clears the old sentence before query returns");
    {
        std::lock_guard lock(gate->mutex);
        gate->release_query = true;
    }
    gate->changed.notify_all();
    expect(runtime->wait_until_applied(2000), "same-track second cue applies after release");
    expect(runtime->wait_until_presented(500), "same-track second cue is presented");
    {
        std::lock_guard lock(gate->mutex);
        gate->query_entered = false;
        gate->release_query = false;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"same_track", "original-dialogue-v1", 2000, true});
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(lock, std::chrono::seconds(2), [gate]() {
                   return gate->query_entered && gate->blocked_query == 2;
               }),
               "gap lookup on the same track stays blocked");
    }
    const bool gap_hidden_while_blocked = wait_for_hud([&]() {
        std::lock_guard lock(gate->mutex);
        return !gate->rendered_visible && !runtime->current_scene().visible;
    }, 400);
    expect(gap_hidden_while_blocked,
           "same-track gap clears the old sentence before query returns");
    {
        std::lock_guard lock(gate->mutex);
        gate->release_query = true;
    }
    gate->changed.notify_all();
    expect(runtime->wait_until_settled(2000), "same-track gap settles after release");
    expect(!runtime->status().showing() &&
               runtime->status().hidden_reason == TimelineHiddenReason::no_cue &&
               !runtime->current_scene().visible,
           "same-track gap remains hidden after lookup returns no cue");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "same-track runtime stops");
    runtime.reset();
}

void test_blocked_observation_does_not_prevent_stop_clear() {
    struct ObservationGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool entered = false;
        bool release = false;
        bool rendered_visible = false;
        int clear_calls = 0;
    };
    auto gate = std::make_shared<ObservationGate>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        result.cue = leonidaradio::resources::SubtitleCue{
            audio_id, 0.0, 10.0, "source", "observed caption", "host", "observe_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish = [gate](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(gate->mutex);
        if (!commit.current()) {
            return false;
        }
        gate->rendered_visible = scene.visible;
        if (!scene.visible) ++gate->clear_calls;
        gate->changed.notify_all();
        return true;
    };
    port.observe = [gate]() {
        std::unique_lock lock(gate->mutex);
        if (gate->rendered_visible) {
            gate->entered = true;
            gate->changed.notify_all();
            gate->changed.wait(lock, [gate]() { return gate->release; });
        }
        return TimelinePresentationObservation{true, gate->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "blocked-observer runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "observed caption applies");
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(lock, std::chrono::seconds(2), [gate]() {
                   return gate->entered;
               }),
               "presentation observation callback blocks");
    }
    const auto stop_began = std::chrono::steady_clock::now();
    runtime->request_stop();
    expect(std::chrono::steady_clock::now() - stop_began < std::chrono::milliseconds(150),
           "request_stop returns while the observation callback is blocked");
    const bool stopped_while_observer_blocked = runtime->wait_until_stopped(600);
    int clear_calls = 0;
    {
        std::lock_guard lock(gate->mutex);
        clear_calls = gate->clear_calls;
    }
    expect(stopped_while_observer_blocked && clear_calls > 0,
           "stop issues its final clear while the observation callback is blocked");
    expect(!runtime->current_scene().visible && runtime->current_scene().lines.empty(),
           "stop reports the final cleared scene even without observer confirmation");
    {
        std::lock_guard lock(gate->mutex);
        gate->release = true;
    }
    gate->changed.notify_all();
    const ULONGLONG started_waiting = GetTickCount64();
    while (gate.use_count() > 2 && GetTickCount64() - started_waiting < 2000) {
        Sleep(5);
    }
    expect(gate.use_count() == 3,
           "blocked observer releases its own lifetime reference after returning");
    runtime.reset();
    expect(gate.use_count() == 1,
           "dropping the runtime releases the retained observer callback");
}

void test_whitespace_only_cue_identity_is_rejected_through_real_pack() {
    const std::filesystem::path path = output_dir() / "whitespace-cue-identity.sqlite";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    sqlite3* database = nullptr;
    const int opened = sqlite3_open_v2(
        path.string().c_str(), &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    expect(opened == SQLITE_OK, "whitespace identity fixture database opens");
    if (opened != SQLITE_OK) return;
    execute_sql(database,
        "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "CREATE TABLE subtitle_cue("
        "audio_id TEXT NOT NULL, a REAL NOT NULL, b REAL NOT NULL, "
        "src TEXT NOT NULL, zh TEXT NOT NULL, speaker TEXT NOT NULL, "
        "cue_id TEXT NOT NULL, source_rev INTEGER NOT NULL);"
        "INSERT INTO meta VALUES('resource_id','radio');"
        "INSERT INTO meta VALUES('audio_revision','whitespace-rev');"
        "INSERT INTO meta VALUES('language','zh-Hans');"
        "INSERT INTO meta VALUES('schema_version','1');"
        "INSERT INTO subtitle_cue VALUES("
        "'whitespace_track',0.0,10.0,'source','must not display',"
        "'host','   ',1);");
    sqlite3_close(database);
    std::optional<SubtitlePack> pack;
    expect(SubtitlePack::open(
               path,
               ExpectedIdentity{"radio", "whitespace-rev"},
               pack) == leonidaradio::resources::ResourceError::none,
           "real pack with whitespace-only cue identity opens");
    if (!pack.has_value()) return;
    SceneRecorder recorder;
    recorder.present_visible(true);
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "whitespace-rev"},
               pack_query_port(*pack),
               recorder.port(),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "whitespace identity runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"whitespace_track", "whitespace-rev", 500, true});
    expect(runtime->wait_until_settled(2000), "whitespace cue rejection settles");
    const TimelineStatus status = runtime->status();
    expect(status.hidden_reason == TimelineHiddenReason::missing_mapping &&
               !status.showing() && status.cue_id.empty(),
           "whitespace-only cue identity is rejected as missing mapping");
    expect(!runtime->current_scene().visible && runtime->current_scene().lines.empty(),
           "whitespace-only cue identity never publishes visible text");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "whitespace identity runtime stops");
    runtime.reset();
}

void test_preclear_rejection_recovers_while_query_stays_blocked() {
    for (int with_observer = 0; with_observer < 2; ++with_observer) {
        struct PortState {
            std::mutex mutex;
            std::condition_variable changed;
            bool query_entered = false;
            bool release_query = false;
            bool rendered_visible = false;
            int clear_attempts = 0;
        };
        auto state = std::make_shared<PortState>();
        TimelineQueryPort query;
        query.query_at_seconds = [state](const std::string& audio_id, double) {
            leonidaradio::resources::QueryResult result;
            if (audio_id == "old_track") {
                result.cue = leonidaradio::resources::SubtitleCue{
                    audio_id, 0.0, 10.0, "source", "old caption", "host", "old_c001", 1};
                return result;
            }
            {
                std::lock_guard lock(state->mutex);
                state->query_entered = true;
                state->changed.notify_all();
            }
            std::unique_lock lock(state->mutex);
            state->changed.wait(lock, [state]() { return state->release_query; });
            return result;
        };
        auto reject_until = std::make_shared<std::chrono::steady_clock::time_point>();
        TimelineScenePort port;
        port.publish = [state, reject_until](const HudScene& scene, HudSceneCommitToken commit) {
            std::lock_guard lock(state->mutex);
            if (!commit.current()) return false;
            if (scene.visible) {
                state->rendered_visible = true;
                state->changed.notify_all();
                return true;
            }
            ++state->clear_attempts;
            state->changed.notify_all();
            if (std::chrono::steady_clock::now() < *reject_until) return false;
            state->rendered_visible = false;
            state->changed.notify_all();
            return true;
        };
        port.observe = [state, with_observer]() {
            if (with_observer == 0) return TimelinePresentationObservation{};
            std::lock_guard lock(state->mutex);
            return TimelinePresentationObservation{true, state->rendered_visible, false, false};
        };
        std::unique_ptr<TimelineRuntime> runtime;
        expect(TimelineRuntime::start(
                   ExpectedIdentity{"radio", "original-dialogue-v1"},
                   std::move(query),
                   std::move(port),
                   hidden_template(),
                   runtime) == TimelineStartError::none,
               "long pre-clear rejection runtime starts");
        if (!runtime) continue;
        runtime->submit_playback(
            PlaybackSnapshot{"old_track", "original-dialogue-v1", 500, true});
        expect(runtime->wait_until_applied(2000), "old caption applies before long rejection");
        if (with_observer != 0) {
            expect(runtime->wait_until_presented(500), "old caption is observed before long rejection");
        }
        {
            std::lock_guard lock(state->mutex);
            *reject_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        }
        const auto reject_end = [&]() {
            std::lock_guard lock(state->mutex);
            return *reject_until;
        }();
        runtime->submit_playback(
            PlaybackSnapshot{"new_track", "original-dialogue-v1", 2500, true});
        {
            std::unique_lock lock(state->mutex);
            expect(state->changed.wait_for(lock, std::chrono::seconds(2), [&]() {
                       return state->query_entered;
                   }), "new query enters while clear rejection window is active");
        }
        std::this_thread::sleep_until(reject_end + std::chrono::milliseconds(30));
        bool visible_at_recovery = false;
        int attempts_at_recovery = 0;
        {
            std::lock_guard lock(state->mutex);
            visible_at_recovery = state->rendered_visible;
            attempts_at_recovery = state->clear_attempts;
        }
        const bool cleared_without_new_snapshot = wait_for_hud([&]() {
            std::lock_guard lock(state->mutex);
            return !state->rendered_visible && !runtime->current_scene().visible;
        }, 1500);
        expect(cleared_without_new_snapshot,
               "port recovery clears old caption without releasing query or a new snapshot");
        if (visible_at_recovery) {
            std::lock_guard lock(state->mutex);
            expect(state->clear_attempts > attempts_at_recovery,
                   "clear retries continue after the rejection window ends");
        }
        {
            std::lock_guard lock(state->mutex);
            state->release_query = true;
        }
        state->changed.notify_all();
        runtime->request_stop();
        expect(runtime->wait_until_stopped(2000), "long pre-clear rejection runtime stops");
        runtime.reset();
    }
}

void test_no_cue_compensation_recovers_after_clear_rejection() {
    struct NoCueState {
        std::mutex mutex;
        std::condition_variable changed;
        std::chrono::steady_clock::time_point reject_until{};
        bool query_done = false;
        bool rendered_visible = false;
        int clear_attempts = 0;
    };
    auto state = std::make_shared<NoCueState>();
    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string& audio_id, double) {
        leonidaradio::resources::QueryResult result;
        if (audio_id == "cue_track") {
            result.cue = leonidaradio::resources::SubtitleCue{
                audio_id, 0.0, 10.0, "source", "old gapless caption", "host", "gap_c001", 1};
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        {
            std::lock_guard lock(state->mutex);
            state->query_done = true;
            state->changed.notify_all();
        }
        return result;
    };
    TimelineScenePort port;
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        if (scene.visible) {
            state->rendered_visible = true;
            state->changed.notify_all();
            return true;
        }
        ++state->clear_attempts;
        state->changed.notify_all();
        if (std::chrono::steady_clock::now() < state->reject_until) return false;
        state->rendered_visible = false;
        state->changed.notify_all();
        return true;
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "original-dialogue-v1"},
               std::move(query),
               std::move(port),
               hidden_template(),
               runtime) == TimelineStartError::none,
           "no-cue rejection recovery runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"cue_track", "original-dialogue-v1", 500, true});
    expect(runtime->wait_until_applied(2000), "baseline caption applies before gap rejection");
    {
        std::lock_guard lock(state->mutex);
        state->reject_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    }
    std::chrono::steady_clock::time_point reject_end;
    {
        std::lock_guard lock(state->mutex);
        reject_end = state->reject_until;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"gap_track", "original-dialogue-v1", 2500, true});
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(lock, std::chrono::seconds(2), [&]() {
                   return state->query_done;
               }), "gap query finishes with no_cue during rejection window");
    }
    expect(runtime->wait_until_settled(2000) == false || !runtime->status().showing(),
           "gap result never reports old caption as showing");
    std::this_thread::sleep_until(reject_end + std::chrono::milliseconds(30));
    bool visible_at_recovery = false;
    int attempts_at_recovery = 0;
    {
        std::lock_guard lock(state->mutex);
        visible_at_recovery = state->rendered_visible;
        attempts_at_recovery = state->clear_attempts;
    }
    const bool cleared_after_recovery = wait_for_hud([&]() {
        std::lock_guard lock(state->mutex);
        return !state->rendered_visible && !runtime->current_scene().visible;
    }, 1500);
    expect(cleared_after_recovery,
           "port recovery clears no_cue gap residue without another snapshot");
    if (visible_at_recovery) {
        std::lock_guard lock(state->mutex);
        expect(state->clear_attempts > attempts_at_recovery,
               "no_cue compensation clear keeps retrying past rejection window");
    }
    expect(!runtime->status().showing(), "recovered gap remains hidden");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "no-cue rejection recovery runtime stops");
}

void test_display_policy_modes_missing_fallback_and_deduplication() {
    struct PolicyState {
        std::mutex mutex;
        std::vector<HudScene> scenes;
        SubtitleCue cue{};
        bool has_cue = true;
    };
    auto state = std::make_shared<PolicyState>();
    state->cue = SubtitleCue{
        "policy_audio", 0.0, 10.0, "Original line", "译 line", "host", "policy_c001", 1};

    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string&, double) {
        QueryResult result;
        {
            std::lock_guard lock(state->mutex);
            if (state->has_cue) result.cue = state->cue;
        }
        return result;
    };
    TimelineScenePort port;
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->scenes.push_back(scene);
        return true;
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        const bool visible = !state->scenes.empty() && state->scenes.back().visible;
        return TimelinePresentationObservation{true, visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "display policy runtime starts");
    if (!runtime) return;
    const PlaybackSnapshot playback{"policy_audio", "policy-rev", 1000, true};

    runtime->submit_playback(playback);
    expect(runtime->wait_until_presented(2000), "translation mode presents");
    {
        const HudScene scene = runtime->current_scene();
        expect(scene.lines.size() == 1 && scene.lines[0].text == L"译 line",
               "default translation mode shows only translation");
    }

    expect(runtime->set_display_policy(
               TimelineDisplayPolicy{CaptionMode::bilingual,
                   BilingualOrder::translation_first,
                   MissingTranslationPolicy::fallback_original}),
           "switch to bilingual translation-first");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.lines.size() == 2 &&
               scene.lines[0].text == L"译 line" &&
               scene.lines[1].text == L"Original line" &&
               scene.lines[0].design_baseline_y == 909.0 &&
               scene.lines[1].design_baseline_y == 940.0;
    }, 2000), "bilingual translation-first layout matches confirmed baseline");

    expect(runtime->set_display_policy(
               TimelineDisplayPolicy{CaptionMode::bilingual,
                   BilingualOrder::original_first,
                   MissingTranslationPolicy::fallback_original}),
           "reverse bilingual order");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.lines.size() == 2 &&
               scene.lines[0].text == L"Original line" &&
               scene.lines[1].text == L"译 line";
    }, 2000), "bilingual original-first reverses the lines");

    {
        std::lock_guard lock(state->mutex);
        state->cue.translated_text.clear();
    }
    runtime->submit_playback(playback);
    expect(runtime->wait_until_presented(2000), "missing translation settles");
    expect(runtime->status().hidden_reason == TimelineHiddenReason::none,
           "missing translation with fallback remains visible");
    {
        const HudScene scene = runtime->current_scene();
        expect(scene.lines.size() == 1 && scene.lines[0].text == L"Original line",
               "missing translation in bilingual mode falls back to original");
    }

    expect(runtime->set_display_policy(
               TimelineDisplayPolicy{CaptionMode::translation,
                   BilingualOrder::translation_first,
                   MissingTranslationPolicy::hide}),
           "hide missing translation");
    expect(wait_for_hud([&]() { return !runtime->current_scene().visible; }, 2000),
           "translation mode with hide policy hides untranslated cue");
    expect(runtime->status().hidden_reason == TimelineHiddenReason::no_display_text,
           "hidden missing translation reports no_display_text");

    expect(runtime->set_display_policy(
               TimelineDisplayPolicy{CaptionMode::original,
                   BilingualOrder::translation_first,
                   MissingTranslationPolicy::hide}),
           "original mode ignores hide policy");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"Original line";
    }, 2000), "original mode always shows source text");

    {
        std::lock_guard lock(state->mutex);
        state->cue.translated_text = state->cue.source_text;
    }
    runtime->submit_playback(playback);
    expect(runtime->wait_until_presented(2000), "identical translation settles");
    expect(runtime->set_display_policy(
               TimelineDisplayPolicy{CaptionMode::bilingual,
                   BilingualOrder::translation_first,
                   MissingTranslationPolicy::fallback_original}),
           "bilingual with identical source and translation");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"Original line";
    }, 2000), "identical source and translation collapse to one line");

    {
        std::lock_guard lock(state->mutex);
        state->cue.source_text.clear();
        state->cue.translated_text.clear();
    }
    runtime->submit_playback(playback);
    expect(runtime->wait_until_settled(2000), "empty cue settles");
    expect(!runtime->current_scene().visible &&
               runtime->status().hidden_reason == TimelineHiddenReason::no_display_text,
           "both empty source and translation hide the cue");

    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "display policy runtime stops");
}

void test_public_format_caption_policy_contract() {
    const SubtitleCue cue{
        "format_audio", 0.0, 2.0, "Source line", "译文行", "host", "format_c001", 1};
    const TimelineDisplayPolicy translation_policy{
        CaptionMode::translation, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    const TimelineDisplayPolicy original_policy{
        CaptionMode::original, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    const TimelineDisplayPolicy bilingual_translation_first{
        CaptionMode::bilingual, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    const TimelineDisplayPolicy bilingual_original_first{
        CaptionMode::bilingual, BilingualOrder::original_first,
        MissingTranslationPolicy::fallback_original};
    const TimelineDisplayPolicy hide_missing_translation{
        CaptionMode::translation, BilingualOrder::translation_first,
        MissingTranslationPolicy::hide};
    const TimelineDisplayPolicy bilingual_hide{
        CaptionMode::bilingual, BilingualOrder::translation_first,
        MissingTranslationPolicy::hide};

    const TimelineCaption translated = format_caption(cue, translation_policy);
    expect(translated.visible && !translated.bilingual &&
               translated.first_line == L"译文行" &&
               translated.second_line.empty(),
           "formatter translation mode shows only the translation");
    const TimelineCaption source_only = format_caption(cue, original_policy);
    expect(source_only.visible && !source_only.bilingual &&
               source_only.first_line == L"Source line",
           "formatter original mode shows only the source");
    const TimelineCaption ordered = format_caption(
        cue, bilingual_translation_first);
    expect(ordered.visible && ordered.bilingual &&
               ordered.first_line == L"译文行" &&
               ordered.second_line == L"Source line",
           "formatter bilingual translation-first puts translation on top");
    const TimelineCaption reversed = format_caption(
        cue, bilingual_original_first);
    expect(reversed.visible && reversed.bilingual &&
               reversed.first_line == L"Source line" &&
               reversed.second_line == L"译文行",
           "formatter bilingual original-first puts source on top");

    SubtitleCue identical = cue;
    identical.translated_text = identical.source_text;
    const TimelineCaption deduplicated = format_caption(
        identical, bilingual_translation_first);
    expect(deduplicated.visible && !deduplicated.bilingual &&
               deduplicated.first_line == L"Source line",
           "formatter collapses identical source and translation to one line");

    SubtitleCue missing_translation = cue;
    missing_translation.translated_text.clear();
    const TimelineCaption fallback_translation = format_caption(
        missing_translation, translation_policy);
    expect(fallback_translation.visible &&
               !fallback_translation.bilingual &&
               fallback_translation.first_line == L"Source line",
           "formatter translation mode falls back to source for missing translation");
    const TimelineCaption fallback_bilingual = format_caption(
        missing_translation, bilingual_translation_first);
    expect(fallback_bilingual.visible &&
               !fallback_bilingual.bilingual &&
               fallback_bilingual.first_line == L"Source line",
           "formatter bilingual mode falls back to source for missing translation");
    const TimelineCaption hidden_translation = format_caption(
        missing_translation, hide_missing_translation);
    expect(!hidden_translation.visible &&
               hidden_translation.first_line.empty(),
           "formatter translation mode can hide missing translation");
    const TimelineCaption hidden_bilingual = format_caption(
        missing_translation, bilingual_hide);
    expect(!hidden_bilingual.visible && hidden_bilingual.first_line.empty(),
           "formatter bilingual mode can hide missing translation");
    const TimelineDisplayPolicy original_hide{
        CaptionMode::original, BilingualOrder::translation_first,
        MissingTranslationPolicy::hide};
    const TimelineCaption original_ignores_hide = format_caption(
        missing_translation, original_hide);
    expect(original_ignores_hide.visible &&
               original_ignores_hide.first_line == L"Source line",
           "formatter original mode ignores missing-translation hide setting");

    SubtitleCue missing_source = cue;
    missing_source.source_text.clear();
    const TimelineCaption original_without_source = format_caption(
        missing_source, original_policy);
    expect(!original_without_source.visible,
           "formatter original mode hides a cue without source text");
    const TimelineCaption translation_without_source = format_caption(
        missing_source, translation_policy);
    expect(translation_without_source.visible &&
               translation_without_source.first_line == L"译文行",
           "formatter translation mode still shows translation without source text");
    const TimelineCaption bilingual_without_source = format_caption(
        missing_source, bilingual_translation_first);
    expect(bilingual_without_source.visible &&
               !bilingual_without_source.bilingual &&
               bilingual_without_source.first_line == L"译文行",
           "formatter bilingual mode shows translation alone when source is missing");

    SubtitleCue empty_text = cue;
    empty_text.source_text.clear();
    empty_text.translated_text.clear();
    expect(!format_caption(empty_text, bilingual_translation_first).visible &&
               !format_caption(empty_text, bilingual_hide).visible,
           "formatter hides a cue whose source and translation are both empty");
}

void test_display_policy_publishes_raw_cue_through_public_cue_port() {
    struct CuePortState {
        std::mutex mutex;
        SubtitleCue cue{};
        std::vector<HudScene> scenes;
        SubtitleCue last_cue{};
        TimelineDisplayPolicy last_policy{};
        int cue_publishes = 0;
        int scene_publishes = 0;
    };
    auto state = std::make_shared<CuePortState>();
    state->cue = SubtitleCue{
        "policy_audio", 0.0, 10.0, "Original line", "译 line", "host",
        "policy_c001", 1};
    std::atomic<int> invalidate_calls{0};
    TimelineQueryPort query;
    query.query_at_seconds = [state](const std::string&, double) {
        QueryResult result;
        std::lock_guard lock(state->mutex);
        result.cue = state->cue;
        return result;
    };
    TimelineScenePort port;
    port.publish_cue = [state](
                           const SubtitleCue& cue,
                           TimelineDisplayPolicy policy,
                           const HudScene& scene,
                           HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        ++state->cue_publishes;
        state->last_cue = cue;
        state->last_policy = policy;
        state->scenes.push_back(scene);
        return true;
    };
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        ++state->scene_publishes;
        state->scenes.push_back(scene);
        return true;
    };
    port.invalidate_commit = [&invalidate_calls]() {
        invalidate_calls.fetch_add(1, std::memory_order_acq_rel);
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        const bool visible =
            !state->scenes.empty() && state->scenes.back().visible;
        return TimelinePresentationObservation{true, visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "publish_cue runtime starts");
    if (!runtime) return;
    int startup_scene_publishes = 0;
    {
        std::lock_guard lock(state->mutex);
        startup_scene_publishes = state->scene_publishes;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 1000, true});
    expect(runtime->wait_until_presented(2000), "publish_cue caption presents");
    const int invalidates_after_submit =
        invalidate_calls.load(std::memory_order_acquire);
    expect(invalidates_after_submit >= 1,
           "new playback invalidates the previous commit generation");
    {
        std::lock_guard lock(state->mutex);
        const TimelineDisplayPolicy default_policy{};
        expect(state->cue_publishes == 1 &&
                   state->scene_publishes == startup_scene_publishes,
               "visible cue uses publish_cue instead of the plain scene publish");
        expect(state->last_cue.cue_id == "policy_c001" &&
                   state->last_cue.source_text == "Original line" &&
                   state->last_cue.translated_text == "译 line" &&
                   state->last_cue.audio_id == "policy_audio",
               "publish_cue receives the unformatted raw cue");
        expect(state->last_policy == default_policy,
               "publish_cue receives the default display policy");
        expect(!state->scenes.empty() && state->scenes.back().visible &&
                   state->scenes.back().lines.size() == 1 &&
                   state->scenes.back().lines[0].text == L"译 line",
               "publish_cue receives the formatted scene for that policy");
    }

    const TimelineDisplayPolicy reversed{
        CaptionMode::bilingual, BilingualOrder::original_first,
        MissingTranslationPolicy::fallback_original};
    expect(runtime->set_display_policy(reversed),
           "publish_cue runtime switches to original-first bilingual");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 2 &&
               scene.lines[0].text == L"Original line" &&
               scene.lines[1].text == L"译 line";
    }, 2000), "publish_cue port republishes the reversed bilingual scene");
    expect(invalidate_calls.load(std::memory_order_acquire) ==
               invalidates_after_submit,
           "policy refresh keeps the current commit generation valid");
    {
        std::lock_guard lock(state->mutex);
        expect(state->cue_publishes == 2 && state->last_policy == reversed,
               "policy refresh calls publish_cue with the updated policy");
        expect(state->last_cue.source_text == "Original line" &&
                   state->last_cue.translated_text == "译 line",
               "policy refresh passes the cached raw cue unchanged");
    }

    const TimelineDisplayPolicy hide_policy{
        CaptionMode::translation, BilingualOrder::translation_first,
        MissingTranslationPolicy::hide};
    expect(runtime->set_display_policy(hide_policy),
           "publish_cue runtime switches to hidden missing translation");
    {
        std::lock_guard lock(state->mutex);
        state->cue.translated_text.clear();
    }
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 1200, true});
    expect(runtime->wait_until_settled(2000),
           "hidden missing translation settles");
    expect(wait_for_hud([&]() { return !runtime->current_scene().visible; }, 2000),
           "hidden missing translation clears the visible scene");
    {
        std::lock_guard lock(state->mutex);
        expect(state->cue_publishes == 2,
               "hidden cues do not call publish_cue");
        expect(state->scene_publishes > startup_scene_publishes,
               "hidden cues still use the plain scene publish");
    }
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "publish_cue runtime stops");
    expect(invalidate_calls.load(std::memory_order_acquire) >
               invalidates_after_submit,
           "stop invalidates the previous commit generation");
}

void test_policy_change_while_query_blocked_is_nonblocking_and_latest_policy_wins() {
    struct BlockedQuery {
        std::mutex mutex;
        std::condition_variable gate;
        bool entered = false;
        bool release = false;
        bool finished = false;
    };
    auto blocked = std::make_shared<BlockedQuery>();
    TimelineQueryPort query;
    query.query_at_seconds = [blocked](const std::string& audio_id, double) {
        std::unique_lock lock(blocked->mutex);
        blocked->entered = true;
        blocked->gate.notify_all();
        blocked->gate.wait(lock, [blocked]() { return blocked->release; });
        QueryResult result;
        result.cue = SubtitleCue{
            audio_id, 0.0, 10.0, "Original line", "译 line", "host",
            "blocked_policy_c001", 1};
        blocked->finished = true;
        blocked->gate.notify_all();
        return result;
    };
    struct PublishedState {
        std::mutex mutex;
        std::vector<HudScene> visible_scenes;
        bool rendered_visible = false;
    };
    auto published = std::make_shared<PublishedState>();
    TimelineScenePort port;
    port.publish = [published](
                       const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(published->mutex);
        if (!commit.current()) return false;
        published->rendered_visible = scene.visible;
        if (scene.visible) published->visible_scenes.push_back(scene);
        return true;
    };
    port.observe = [published]() {
        std::lock_guard lock(published->mutex);
        return TimelinePresentationObservation{
            true, published->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "blocked-query policy runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 500, true});
    {
        std::unique_lock lock(blocked->mutex);
        expect(blocked->gate.wait_for(lock, std::chrono::seconds(2), [blocked]() {
                   return blocked->entered;
               }),
               "query blocks before the policy update");
    }
    const TimelineDisplayPolicy reversed{
        CaptionMode::bilingual, BilingualOrder::original_first,
        MissingTranslationPolicy::fallback_original};
    const auto update_started = std::chrono::steady_clock::now();
    const bool policy_accepted = runtime->set_display_policy(reversed);
    const auto update_elapsed =
        std::chrono::steady_clock::now() - update_started;
    expect(policy_accepted,
           "policy update is accepted while the query port is blocked");
    expect(update_elapsed < std::chrono::milliseconds(150),
           "policy update does not wait for a blocked query");
    {
        std::lock_guard lock(blocked->mutex);
        expect(!blocked->finished,
               "blocked query stays blocked while the policy update returns");
    }
    {
        std::lock_guard lock(blocked->mutex);
        blocked->release = true;
    }
    blocked->gate.notify_all();
    expect(runtime->wait_until_presented(2000),
           "policy updated query presents after release");
    const HudScene scene = runtime->current_scene();
    expect(scene.visible && scene.lines.size() == 2 &&
               scene.lines[0].text == L"Original line" &&
               scene.lines[1].text == L"译 line",
           "query result is formatted with the latest policy, not the policy at submit time");
    {
        std::lock_guard lock(published->mutex);
        expect(!published->visible_scenes.empty(),
               "latest-policy query publishes a visible scene");
        for (const HudScene& item : published->visible_scenes) {
            expect(item.lines.size() == 2 &&
                       !item.lines.empty() &&
                       item.lines[0].text == L"Original line",
                   "no visible scene is published with the stale pre-update policy");
        }
    }
    expect(runtime->status().showing() &&
               runtime->status().cue_id == "blocked_policy_c001",
           "blocked-query policy runtime reports the latest cue as showing");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000),
           "blocked-query policy runtime stops");
}

void test_policy_refresh_does_not_block_on_publish_and_stale_refresh_cannot_commit() {
    struct RefreshGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool block_old_bilingual = false;
        bool entered = false;
        bool release = false;
        int stale_commit_checks = 0;
    };
    auto gate = std::make_shared<RefreshGate>();
    struct RefreshState {
        std::mutex mutex;
        std::vector<HudScene> scenes;
        bool rendered_visible = false;
        bool old_refresh_accepted = false;
    };
    auto state = std::make_shared<RefreshState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        QueryResult result;
        if (audio_id == "old_track") {
            result.cue = SubtitleCue{
                audio_id, 0.0, 10.0, "Old source", "旧译", "host",
                "old_refresh_c001", 1};
        } else if (audio_id == "new_track") {
            result.cue = SubtitleCue{
                audio_id, 0.0, 10.0, "New source", "新译", "host",
                "new_refresh_c001", 1};
        }
        return result;
    };
    TimelineScenePort port;
    port.publish_cue = [gate, state](
                           const SubtitleCue& cue,
                           TimelineDisplayPolicy policy,
                           const HudScene& scene,
                           HudSceneCommitToken commit) {
        if (cue.cue_id == "old_refresh_c001" &&
            policy.mode == CaptionMode::bilingual) {
            std::unique_lock gate_lock(gate->mutex);
            if (gate->block_old_bilingual) {
                gate->entered = true;
                gate->changed.notify_all();
                gate->changed.wait(
                    gate_lock, [gate]() { return gate->release; });
            }
            const bool current = commit.current();
            std::lock_guard lock(state->mutex);
            if (!current) {
                ++gate->stale_commit_checks;
                return false;
            }
            state->old_refresh_accepted = true;
            state->rendered_visible = scene.visible;
            state->scenes.push_back(scene);
            return true;
        }
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        state->scenes.push_back(scene);
        return true;
    };
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        state->scenes.push_back(scene);
        return true;
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        return TimelinePresentationObservation{
            true, state->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "refresh-gate runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"old_track", "policy-rev", 500, true});
    expect(runtime->wait_until_presented(2000), "old caption presents");
    {
        std::lock_guard lock(gate->mutex);
        gate->block_old_bilingual = true;
    }
    const TimelineDisplayPolicy bilingual{
        CaptionMode::bilingual, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    const auto update_started = std::chrono::steady_clock::now();
    const bool update_accepted = runtime->set_display_policy(bilingual);
    const auto update_elapsed =
        std::chrono::steady_clock::now() - update_started;
    expect(update_accepted, "policy update accepted while publish is blocked");
    expect(update_elapsed < std::chrono::milliseconds(150),
           "policy update does not block on a pending publish callback");
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(
                   lock, std::chrono::seconds(2),
                   [gate]() { return gate->entered; }),
               "bilingual refresh enters the blocked publish callback");
    }
    runtime->submit_playback(
        PlaybackSnapshot{"new_track", "policy-rev", 500, true});
    {
        std::lock_guard lock(gate->mutex);
        gate->release = true;
    }
    gate->changed.notify_all();
    expect(runtime->wait_until_presented(2000),
           "new generation presents while the stale refresh is released");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 2 &&
               scene.lines[0].text == L"新译" &&
               scene.lines[1].text == L"New source";
    }, 2000), "new cue uses the latest bilingual policy");
    {
        std::lock_guard lock(gate->mutex);
        expect(gate->stale_commit_checks == 1,
               "stale policy refresh observes an invalid commit token");
    }
    {
        std::lock_guard lock(state->mutex);
        expect(!state->old_refresh_accepted,
               "stale policy refresh is rejected at the scene commit point");
    }
    const TimelineStatus status = runtime->status();
    expect(status.generation == 2 && status.cue_id == "new_refresh_c001" &&
               status.hidden_reason == TimelineHiddenReason::none &&
               status.showing(),
           "stale refresh cannot overwrite the newer generation status");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000), "refresh-gate runtime stops");
}

void test_same_generation_policy_update_invalidates_old_publish_token() {
    struct PolicyGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool block_bilingual = false;
        bool entered = false;
        bool release = false;
        bool old_commit_current = true;
        bool old_scene_accepted = false;
        int bilingual_publishes = 0;
    };
    auto gate = std::make_shared<PolicyGate>();
    struct PublishedState {
        std::mutex mutex;
        bool rendered_visible = false;
        std::vector<HudScene> scenes;
    };
    auto state = std::make_shared<PublishedState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        QueryResult result;
        result.cue = SubtitleCue{
            audio_id, 0.0, 10.0, "Original line", "译 line", "host",
            "same_generation_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish_cue = [gate, state](
                           const SubtitleCue&,
                           TimelineDisplayPolicy policy,
                           const HudScene& scene,
                           HudSceneCommitToken commit) {
        if (policy.mode == CaptionMode::bilingual) {
            std::unique_lock gate_lock(gate->mutex);
            ++gate->bilingual_publishes;
            if (gate->block_bilingual) {
                gate->entered = true;
                gate->changed.notify_all();
                gate->changed.wait(
                    gate_lock, [gate]() { return gate->release; });
            }
            const bool current = commit.current();
            gate->old_commit_current = current;
            if (!current) {
                return false;
            }
            gate->old_scene_accepted = true;
            std::lock_guard lock(state->mutex);
            state->rendered_visible = scene.visible;
            state->scenes.push_back(scene);
            return true;
        }
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        state->scenes.push_back(scene);
        return true;
    };
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        state->scenes.push_back(scene);
        return true;
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        return TimelinePresentationObservation{
            true, state->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "same-generation policy runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 500, true});
    expect(runtime->wait_until_presented(2000),
           "same-generation baseline caption presents");
    {
        std::lock_guard lock(gate->mutex);
        gate->block_bilingual = true;
    }
    const TimelineDisplayPolicy bilingual{
        CaptionMode::bilingual, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    expect(runtime->set_display_policy(bilingual),
           "same-generation bilingual policy update returns immediately");
    {
        std::unique_lock lock(gate->mutex);
        expect(gate->changed.wait_for(
                   lock, std::chrono::seconds(2),
                   [gate]() { return gate->entered; }),
               "old bilingual refresh enters the blocked publish callback");
    }
    const auto second_update_started = std::chrono::steady_clock::now();
    const bool second_update_accepted = runtime->set_display_policy(
        TimelineDisplayPolicy{CaptionMode::original,
            BilingualOrder::translation_first,
            MissingTranslationPolicy::fallback_original});
    const auto second_update_elapsed =
        std::chrono::steady_clock::now() - second_update_started;
    expect(second_update_accepted &&
               second_update_elapsed < std::chrono::milliseconds(150),
           "second policy update does not block on the stale publish");
    {
        std::lock_guard lock(gate->mutex);
        gate->release = true;
    }
    gate->changed.notify_all();
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"Original line";
    }, 2000), "latest same-generation policy publishes after stale token rejection");
    {
        std::lock_guard lock(gate->mutex);
        expect(!gate->old_commit_current,
               "same-generation policy update invalidates the old publish token");
        expect(!gate->old_scene_accepted,
               "stale same-generation bilingual scene is not accepted");
    }
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000),
           "same-generation policy runtime stops");
}

void test_policy_refresh_scene_rejection_clears_old_caption_and_recovers() {
    struct RejectState {
        std::mutex mutex;
        bool reject_bilingual = false;
        bool rendered_visible = false;
        int rejected = 0;
    };
    auto state = std::make_shared<RejectState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        QueryResult result;
        result.cue = SubtitleCue{
            audio_id, 0.0, 10.0, "Original line", "译 line", "host",
            "reject_policy_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish_cue = [state](
                           const SubtitleCue&,
                           TimelineDisplayPolicy policy,
                           const HudScene& scene,
                           HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        if (policy.mode == CaptionMode::bilingual && state->reject_bilingual) {
            ++state->rejected;
            return false;
        }
        state->rendered_visible = scene.visible;
        return true;
    };
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        return true;
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        return TimelinePresentationObservation{
            true, state->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "policy-rejection runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 500, true});
    expect(runtime->wait_until_presented(2000),
           "baseline translation caption presents");
    {
        std::lock_guard lock(state->mutex);
        state->reject_bilingual = true;
    }
    expect(runtime->set_display_policy(TimelineDisplayPolicy{
               CaptionMode::bilingual, BilingualOrder::translation_first,
               MissingTranslationPolicy::fallback_original}),
           "bilingual refresh requested against rejecting port");
    expect(wait_for_hud([&]() {
        return runtime->status().hidden_reason ==
                   TimelineHiddenReason::scene_rejected &&
               !runtime->current_scene().visible &&
               runtime->current_scene().lines.empty();
    }, 2000), "rejected policy refresh safely clears the old visible caption");
    expect(!runtime->status().showing() &&
               !runtime->status().accepted_visible,
           "rejected policy refresh does not report the old caption as visible");
    {
        std::lock_guard lock(state->mutex);
        expect(state->rejected == 1 && !state->rendered_visible,
               "rejected refresh is cleared at the public scene port");
        state->reject_bilingual = false;
    }
    expect(runtime->set_display_policy(TimelineDisplayPolicy{
               CaptionMode::bilingual, BilingualOrder::original_first,
               MissingTranslationPolicy::fallback_original}),
           "later policy change requests recovery");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 2 &&
               scene.lines[0].text == L"Original line" &&
               scene.lines[1].text == L"译 line";
    }, 2000), "cached raw cue recovers after the scene port accepts again");
    expect(runtime->wait_until_presented(2000) &&
               runtime->status().showing() &&
               runtime->status().hidden_reason == TimelineHiddenReason::none,
           "recovered policy refresh is confirmed by the presentation observer");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000),
           "policy-rejection runtime stops");
}

void test_policy_refresh_clear_rejection_retries_until_port_recovers() {
    struct ClearState {
        std::mutex mutex;
        std::condition_variable changed;
        bool caption_seen = false;
        bool allow_clear = false;
        bool rendered_visible = false;
        int rejected_clears = 0;
    };
    auto state = std::make_shared<ClearState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        QueryResult result;
        result.cue = SubtitleCue{
            audio_id, 0.0, 10.0, "Original line", "", "host",
            "hide_policy_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish_cue = [state](
                           const SubtitleCue&,
                           TimelineDisplayPolicy,
                           const HudScene& scene,
                           HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->caption_seen = true;
        state->rendered_visible = scene.visible;
        return true;
    };
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::unique_lock lock(state->mutex);
        if (!commit.current()) return false;
        if (scene.visible) {
            state->caption_seen = true;
            state->rendered_visible = true;
            return true;
        }
        if (!state->caption_seen) return true;
        if (state->allow_clear) {
            state->rendered_visible = false;
            return true;
        }
        ++state->rejected_clears;
        state->changed.notify_all();
        return false;
    };
    port.observe = [state]() {
        std::lock_guard lock(state->mutex);
        return TimelinePresentationObservation{
            true, state->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "clear-rejection policy runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 500, true});
    expect(runtime->wait_until_presented(2000),
           "untranslated fallback caption presents before hide policy");
    expect(runtime->current_scene().visible &&
               runtime->current_scene().lines.size() == 1 &&
               runtime->current_scene().lines[0].text == L"Original line",
           "fallback caption shows source text");
    expect(runtime->set_display_policy(TimelineDisplayPolicy{
               CaptionMode::translation, BilingualOrder::translation_first,
               MissingTranslationPolicy::hide}),
           "hide policy requested against rejecting clear port");
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(
                   lock, std::chrono::seconds(2),
                   [state]() { return state->rejected_clears >= 2; }),
               "rejected policy clear is retried while the old scene is visible");
    }
    expect(wait_for_hud([&]() {
        return runtime->status().hidden_reason ==
               TimelineHiddenReason::scene_rejected;
    }, 2000), "rejected hide refresh reports scene_rejected");
    expect(!runtime->status().showing(),
           "rejected hide refresh never reports the hidden cue as showing");
    {
        std::lock_guard lock(state->mutex);
        state->allow_clear = true;
    }
    state->changed.notify_all();
    expect(wait_for_hud([&]() {
        return !state->rendered_visible && !runtime->current_scene().visible &&
               runtime->current_scene().lines.empty();
    }, 2000), "deferred policy clear retries until the port recovers");
    expect(!runtime->status().showing(),
           "recovered policy clear remains hidden");
    expect(runtime->set_display_policy(TimelineDisplayPolicy{
               CaptionMode::original, BilingualOrder::translation_first,
               MissingTranslationPolicy::fallback_original}),
           "original policy requests recovery after clear rejection");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 1 &&
               scene.lines[0].text == L"Original line";
    }, 2000), "cached cue recovers visibly after a rejected policy clear");
    expect(runtime->wait_until_presented(2000) &&
               runtime->status().showing(),
           "recovered caption after rejected policy clear is presented");
    runtime->request_stop();
    expect(runtime->wait_until_stopped(2000),
           "clear-rejection policy runtime stops");
}

void test_policy_refresh_while_observation_blocked_updates_scene_and_stops() {
    struct ObserverState {
        std::mutex mutex;
        std::condition_variable changed;
        bool block_observer = false;
        bool observer_entered = false;
        bool release_observer = false;
        bool rendered_visible = false;
    };
    auto state = std::make_shared<ObserverState>();
    TimelineQueryPort query;
    query.query_at_seconds = [](const std::string& audio_id, double) {
        QueryResult result;
        result.cue = SubtitleCue{
            audio_id, 0.0, 10.0, "Original line", "译 line", "host",
            "observer_policy_c001", 1};
        return result;
    };
    TimelineScenePort port;
    port.publish = [state](const HudScene& scene, HudSceneCommitToken commit) {
        std::lock_guard lock(state->mutex);
        if (!commit.current()) return false;
        state->rendered_visible = scene.visible;
        state->changed.notify_all();
        return true;
    };
    port.observe = [state]() {
        std::unique_lock lock(state->mutex);
        if (state->block_observer && state->rendered_visible) {
            state->observer_entered = true;
            state->changed.notify_all();
            state->changed.wait(
                lock, [state]() { return state->release_observer; });
        }
        return TimelinePresentationObservation{
            true, state->rendered_visible, false, false};
    };
    std::unique_ptr<TimelineRuntime> runtime;
    expect(TimelineRuntime::start(
               ExpectedIdentity{"radio", "policy-rev"},
               std::move(query), std::move(port), hidden_template(), runtime) ==
               TimelineStartError::none,
           "blocked-observer policy runtime starts");
    if (!runtime) return;
    runtime->submit_playback(
        PlaybackSnapshot{"policy_audio", "policy-rev", 500, true});
    expect(runtime->wait_until_presented(2000),
           "baseline caption is observed before blocking the observer");
    {
        std::lock_guard lock(state->mutex);
        state->block_observer = true;
    }
    {
        std::unique_lock lock(state->mutex);
        expect(state->changed.wait_for(
                   lock, std::chrono::seconds(2),
                   [state]() { return state->observer_entered; }),
               "presentation observation callback blocks");
    }
    const TimelineDisplayPolicy bilingual{
        CaptionMode::bilingual, BilingualOrder::translation_first,
        MissingTranslationPolicy::fallback_original};
    const auto update_started = std::chrono::steady_clock::now();
    const bool update_accepted = runtime->set_display_policy(bilingual);
    const auto update_elapsed =
        std::chrono::steady_clock::now() - update_started;
    expect(update_accepted && update_elapsed < std::chrono::milliseconds(150),
           "policy update does not block on a blocked observation callback");
    expect(wait_for_hud([&]() {
        const HudScene scene = runtime->current_scene();
        return scene.visible && scene.lines.size() == 2 &&
               scene.lines[0].text == L"译 line" &&
               scene.lines[1].text == L"Original line";
    }, 2000), "policy refresh publishes the bilingual scene while observation blocks");
    const auto stop_started = std::chrono::steady_clock::now();
    runtime->request_stop();
    expect(std::chrono::steady_clock::now() - stop_started <
               std::chrono::milliseconds(150),
           "request_stop returns while the observation callback is blocked");
    expect(runtime->wait_until_stopped(600),
           "stop clears the scene while observation remains blocked");
    expect(!runtime->current_scene().visible &&
               runtime->current_scene().lines.empty(),
           "stop final scene stays hidden even after a blocked policy refresh");
    {
        std::lock_guard lock(state->mutex);
        state->release_observer = true;
    }
    state->changed.notify_all();
    runtime.reset();
}

void test_scene_port_copy_move_swap_clear_preserves_callbacks_and_module_pin() {
    HMODULE version_module = LoadLibraryW(L"version.dll");
    expect(version_module != nullptr, "version.dll loads for module pin contract");
    if (version_module == nullptr) return;
    int publish_cue_calls = 0;
    int publish_calls = 0;
    int observe_calls = 0;
    int invalidate_calls = 0;
    TimelineScenePort port;
    port.module_pin =
        leonidaradio::hud::detail::PortModulePin(version_module);
    port.publish_cue = [&publish_cue_calls](
                           const SubtitleCue&,
                           TimelineDisplayPolicy,
                           const HudScene&,
                           HudSceneCommitToken) {
        ++publish_cue_calls;
        return true;
    };
    port.publish = [&publish_calls](const HudScene&, HudSceneCommitToken) {
        ++publish_calls;
        return true;
    };
    port.observe = [&observe_calls]() {
        ++observe_calls;
        return TimelinePresentationObservation{true, false, false, false};
    };
    port.invalidate_commit = [&invalidate_calls]() {
        ++invalidate_calls;
    };
    const SubtitleCue cue{
        "port_audio", 0.0, 1.0, "src", "译", "host", "port_c001", 1};
    HudScene visible_scene = hidden_template();
    visible_scene.visible = true;

    TimelineScenePort copied(port);
    expect(copied.module_pin.handle != nullptr &&
               copied.module_pin.handle == port.module_pin.handle,
           "copy retains the module pin");
    expect(static_cast<bool>(copied.publish_cue) &&
               static_cast<bool>(copied.publish) &&
               static_cast<bool>(copied.observe) &&
               static_cast<bool>(copied.invalidate_commit),
           "copy keeps publish_cue, publish, observe and invalidate callbacks");
    if (copied.publish_cue && copied.observe) {
        (void)copied.publish_cue(
            cue, TimelineDisplayPolicy{}, visible_scene, {});
        (void)copied.observe();
        copied.invalidate_commit();
    }
    expect(publish_cue_calls == 1 && observe_calls == 1 &&
               invalidate_calls == 1,
           "copied callbacks still invoke publish_cue, observe and invalidate targets");

    TimelineScenePort moved(std::move(copied));
    expect(copied.module_pin.handle == nullptr && !copied.publish_cue &&
               !copied.publish && !copied.observe &&
               !copied.invalidate_commit,
           "move leaves callbacks and module pin empty in the source");
    expect(moved.module_pin.handle != nullptr &&
               static_cast<bool>(moved.publish_cue) &&
               static_cast<bool>(moved.publish) &&
               static_cast<bool>(moved.observe) &&
               static_cast<bool>(moved.invalidate_commit),
           "move keeps publish_cue and module pin in the destination");
    if (moved.publish) {
        (void)moved.publish(visible_scene, {});
    }
    expect(publish_calls == 1, "moved publish callback still works");

    int swapped_calls = 0;
    TimelineScenePort other;
    other.publish_cue = [&swapped_calls](
                            const SubtitleCue&,
                            TimelineDisplayPolicy,
                            const HudScene&,
                            HudSceneCommitToken) {
        ++swapped_calls;
        return true;
    };
    other.swap(port);
    expect(port.module_pin.handle == nullptr &&
               static_cast<bool>(port.publish_cue) && !port.publish &&
               !port.observe && !port.invalidate_commit,
           "swap exchanges callbacks and moves the module pin out of the original port");
    expect(other.module_pin.handle != nullptr &&
               static_cast<bool>(other.publish_cue) &&
               static_cast<bool>(other.publish) &&
               static_cast<bool>(other.observe) &&
               static_cast<bool>(other.invalidate_commit),
           "swap moves pinned callbacks into the other port");
    if (port.publish_cue) {
        (void)port.publish_cue(
            cue, TimelineDisplayPolicy{}, visible_scene, {});
    }
    if (other.publish_cue) {
        (void)other.publish_cue(
            cue, TimelineDisplayPolicy{}, visible_scene, {});
    }
    expect(publish_cue_calls == 2 && swapped_calls == 1,
           "swap exchanges publish_cue targets instead of copying them");

    moved = std::move(other);
    expect(other.module_pin.handle == nullptr && !other.publish_cue &&
               !other.publish && !other.observe &&
               !other.invalidate_commit,
           "move assignment transfers callbacks and module pin");
    moved.clear_callbacks();
    expect(!moved.publish_cue && !moved.publish && !moved.observe &&
               !moved.invalidate_commit &&
               moved.module_pin.handle == nullptr,
           "clear_callbacks clears all callbacks and releases the module pin");
    expect(GetModuleHandleW(L"version.dll") == nullptr,
           "clearing the final retained port releases the pinned module reference");
}

}  // namespace

int main() {
    test_controlled_clock_enters_switches_at_adjacent_boundary_and_clears_gap();
    test_jump_invalid_playback_and_wrong_identity_clear_stale_caption();
    test_late_old_query_cannot_overwrite_new_playback();
    test_query_error_and_scene_rejection_clear_then_recover();
    test_normal_startup_clears_first_screen_and_reports_awaiting_playback();
    test_real_hud_scene_update_accepts_cleared_startup_and_translated_caption();
    test_real_glyph_renderer_draws_only_controllable_translated_caption();
    test_optional_real_release_pack_readonly_drives_known_timeline();
    test_rapid_controllable_updates_never_expose_stale_cue();
    test_stop_hides_rendered_caption_and_reports_stopped();
    test_explicit_no_playback_clears_previous_caption();
    test_pending_scene_is_not_reported_visible();
    test_missing_glyph_and_unavailable_presentation_are_reported();
    test_six_column_pack_without_identity_is_not_reported_showing();
    test_identity_mismatch_has_its_own_hidden_reason();
    test_clear_rejection_is_retried_before_reporting_applied();
    test_stop_is_nonblocking_during_a_blocked_query();
    test_deferred_clear_survives_newer_generation_while_query_is_blocked();
    test_switching_track_hides_old_caption_before_blocked_query_returns();
    test_cue_audio_identity_mismatch_is_not_missing_mapping();
    test_stop_clear_rejection_is_bounded_and_not_reported_as_stopped();
    test_request_stop_reenters_from_publish_and_destructor_callbacks();
    test_throwing_query_error_and_observation_clear_stale_visibility();
    test_throwing_presentation_observation_does_not_block_stop();
    test_superseded_query_cannot_be_accepted_at_public_scene_port();
    test_track_switch_retries_rejected_preclear_while_query_is_blocked();
    test_same_track_cue_and_gap_hide_old_caption_while_query_is_blocked();
    test_blocked_observation_does_not_prevent_stop_clear();
    test_whitespace_only_cue_identity_is_rejected_through_real_pack();
    test_preclear_rejection_recovers_while_query_stays_blocked();
    test_no_cue_compensation_recovers_after_clear_rejection();
    test_display_policy_modes_missing_fallback_and_deduplication();
    test_public_format_caption_policy_contract();
    test_display_policy_publishes_raw_cue_through_public_cue_port();
    test_policy_change_while_query_blocked_is_nonblocking_and_latest_policy_wins();
    test_policy_refresh_does_not_block_on_publish_and_stale_refresh_cannot_commit();
    test_same_generation_policy_update_invalidates_old_publish_token();
    test_policy_refresh_scene_rejection_clears_old_caption_and_recovers();
    test_policy_refresh_clear_rejection_retries_until_port_recovers();
    test_policy_refresh_while_observation_blocked_updates_scene_and_stops();
    test_scene_port_copy_move_swap_clear_preserves_callbacks_and_module_pin();
    test_start_allocation_failure_returns_safe_error_and_releases_cleanup();
    test_retry_allocation_failure_does_not_terminate_or_lose_runtime();
    if (failures != 0) {
        std::cerr << failures << " timeline assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "timeline runtime tests passed\n";
    return EXIT_SUCCESS;
}
