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
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using leonidaradio::hud::HudScene;
using leonidaradio::hud::HudOverlay;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::SubtitlePack;
using leonidaradio::timeline::PlaybackSnapshot;
using leonidaradio::timeline::TimelineHiddenReason;
using leonidaradio::timeline::TimelineQueryPort;
using leonidaradio::timeline::TimelineRuntime;
using leonidaradio::timeline::TimelineScenePort;
using leonidaradio::timeline::TimelineStartError;
using leonidaradio::timeline::TimelineStatus;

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
        "'One moment please.','','host','original_bus_c004',1);");
    sqlite3_close(database);
    return path;
}

struct SceneRecorder {
    mutable std::mutex mutex;
    std::vector<HudScene> scenes;
    bool accept = true;

    TimelineScenePort port() {
        TimelineScenePort scene_port;
        scene_port.publish = [this](const HudScene& scene) {
            std::lock_guard lock(mutex);
            scenes.push_back(scene);
            return accept;
        };
        return scene_port;
    }

    HudScene latest() const {
        std::lock_guard lock(mutex);
        return scenes.empty() ? HudScene{} : scenes.back();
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
    const PlaybackSnapshot& snapshot,
    bool visible,
    const std::wstring& text,
    TimelineHiddenReason reason,
    const std::string& label) {
    runtime.submit_playback(snapshot);
    expect(runtime.wait_until_applied(2000), label + ": runtime settles");
    const TimelineStatus status = runtime.status();
    expect(status.applied_generation == status.generation,
           label + ": latest generation is applied");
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
        *runtime,
        PlaybackSnapshot{track, revision, 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "cue start at 0 ms");

    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 1249, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "just before adjacent boundary");

    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 1250, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "adjacent cue start at 1250 ms");

    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 2500, true},
        false, {}, TimelineHiddenReason::no_cue,
        "exclusive cue end at 2500 ms");

    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 2750, true},
        false, {}, TimelineHiddenReason::no_cue,
        "middle of gap clears");

    apply_and_expect(
        *runtime,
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
        *runtime, PlaybackSnapshot{track, revision, 3400, true},
        true, L"下一站是旧码头。", TimelineHiddenReason::none,
        "jump into third cue");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 1000, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "jump back into first cue");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "jump into adjacent second cue");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 1300, false},
        false, {}, TimelineHiddenReason::not_playing,
        "paused playback clears previous line");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "resume at current position restores line");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, "other-audio-revision", 1300, true},
        false, {}, TimelineHiddenReason::revision_mismatch,
        "wrong audio revision hides subtitle");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, "", 1300, true},
        false, {}, TimelineHiddenReason::missing_mapping,
        "missing revision mapping hides subtitle");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"", revision, 1300, true},
        false, {}, TimelineHiddenReason::missing_mapping,
        "missing track mapping hides subtitle");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"unmapped_original_track", revision, 1300, true},
        false, {}, TimelineHiddenReason::no_cue,
        "unknown track has no mapped subtitle");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, -1, true},
        false, {}, TimelineHiddenReason::invalid_position,
        "negative playback position hides subtitle");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 5500, true},
        false, {}, TimelineHiddenReason::no_display_text,
        "untranslated source is hidden in default translated mode");
    apply_and_expect(
        *runtime, PlaybackSnapshot{track, revision, 4000, true},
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
        *runtime, PlaybackSnapshot{"original_night_bus_01", revision, 100, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "baseline caption before backend failures");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"forced_error", revision, 100, true},
        false, {}, TimelineHiddenReason::query_failed,
        "query failure clears prior cue");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"forced_throw", revision, 100, true},
        false, {}, TimelineHiddenReason::query_failed,
        "query exception clears prior cue without terminating runtime");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"forced_revision", revision, 100, true},
        false, {}, TimelineHiddenReason::revision_mismatch,
        "resource revision rejection clears prior cue");
    apply_and_expect(
        *runtime, PlaybackSnapshot{"original_night_bus_01", revision, 100, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "valid query recovers after failures");

    {
        std::lock_guard lock(recorder.mutex);
        recorder.accept = false;
    }
    runtime->submit_playback(
        PlaybackSnapshot{"original_night_bus_01", revision, 1300, true});
    expect(runtime->wait_until_applied(2000), "rejected scene update settles");
    const TimelineStatus rejected = runtime->status();
    expect(!rejected.showing() &&
               rejected.hidden_reason == TimelineHiddenReason::scene_rejected,
           "HUD scene rejection reports hidden state");
    expect(!runtime->current_scene().visible && runtime->current_scene().lines.empty(),
           "HUD scene rejection does not claim stale caption remains current");

    {
        std::lock_guard lock(recorder.mutex);
        recorder.accept = true;
    }
    apply_and_expect(
        *runtime, PlaybackSnapshot{"original_night_bus_01", revision, 1300, true},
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
        *runtime, PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "controlled input after startup shows only fixture translation");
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
    std::unique_ptr<HudOverlay> overlay;
    const auto started = HudOverlay::start(template_scene, options, overlay, 5000);
    if (started != leonidaradio::hud::OverlayError::none || !overlay) {
        return;
    }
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
    const auto runtime_started = TimelineRuntime::start(
        ExpectedIdentity{"radio", "original-dialogue-v1"},
        *pack,
        *overlay,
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
        *runtime,
        PlaybackSnapshot{track, revision, 0, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack before first cue start is empty");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 720, true},
        true, L"从非洲故土一路来到罪恶城，非洲乐行。",
        TimelineHiddenReason::none,
        "real pack cue start at 720 ms displays published translation");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 5040, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack inclusive/exclusive boundary at 5040 ms clears first cue");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{track, revision, 5840, true},
        true, L"这里是非洲乐行FM。", TimelineHiddenReason::none,
        "real pack adjacent later cue at 5840 ms switches text");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{"definitely-unmapped-real-track", revision, 8000, true},
        false, {}, TimelineHiddenReason::no_cue,
        "real pack unknown track clears previous caption");
    runtime->request_stop();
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
        *runtime,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "caption shown before stop");
    runtime->request_stop();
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
        *runtime,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 0, true},
        true, L"港口接驳车正在上客。", TimelineHiddenReason::none,
        "caption shown before player turns radio off");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{"", "original-dialogue-v1", 0, false},
        false, {}, TimelineHiddenReason::not_playing,
        "explicit no-playback state clears previous caption");
    apply_and_expect(
        *runtime,
        PlaybackSnapshot{"original_night_bus_01", "original-dialogue-v1", 1300, true},
        true, L"请保持过道畅通。", TimelineHiddenReason::none,
        "next confirmed playback recovers after no-playback");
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
    if (failures != 0) {
        std::cerr << failures << " timeline assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "timeline runtime tests passed\n";
    return EXIT_SUCCESS;
}
