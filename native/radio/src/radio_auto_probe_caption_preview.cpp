#include "radio_auto_probe_caption_preview.hpp"

#include "json.hpp"
#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>

namespace leonidaradio::radio {

std::string audio_id_from_hash(std::uint32_t track_hash) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08x", track_hash);
    return buffer;
}

namespace {

using leonidaradio::hud::HudLineSpec;
using leonidaradio::hud::HudOverlay;
using leonidaradio::hud::HudOverlayOptions;
using leonidaradio::hud::HudScene;
using leonidaradio::hud::HudSceneStyle;
using leonidaradio::hud::MapleFont;
using leonidaradio::hud::FontLoadError;
using leonidaradio::hud::OverlayError;
using leonidaradio::resources::JsonKind;
using leonidaradio::resources::JsonParser;
using leonidaradio::resources::JsonValue;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::QueryResult;
using leonidaradio::resources::ResourceError;
using leonidaradio::resources::SubtitlePack;

std::wstring widen(const std::string& text) {
    std::wstring output;
    for (std::size_t index = 0; index < text.size();) {
        const unsigned char first = static_cast<unsigned char>(text[index++]);
        char32_t code_point = first;
        std::size_t continuation = 0;
        if (first >= 0xF0 && first <= 0xF7) {
            continuation = 3;
            code_point = first & 0x07u;
        } else if (first >= 0xE0 && first <= 0xEF) {
            continuation = 2;
            code_point = first & 0x0Fu;
        } else if (first >= 0xC2 && first <= 0xDF) {
            continuation = 1;
            code_point = first & 0x1Fu;
        } else if (first < 0x80) {
            output.push_back(static_cast<wchar_t>(code_point));
            continue;
        } else {
            return {};
        }
        if (index + continuation > text.size()) {
            return {};
        }
        for (std::size_t step = 0; step < continuation; ++step) {
            const unsigned char next = static_cast<unsigned char>(text[index++]);
            if ((next & 0xC0u) != 0x80u) {
                return {};
            }
            code_point = (code_point << 6) | (next & 0x3Fu);
        }
        if (code_point > 0x10FFFFu || (code_point >= 0xD800u && code_point <= 0xDFFFu)) {
            return {};
        }
        if (code_point <= 0xFFFFu) {
            output.push_back(static_cast<wchar_t>(code_point));
        } else {
            const char32_t offset = code_point - 0x10000u;
            output.push_back(static_cast<wchar_t>(0xD800u + (offset >> 10)));
            output.push_back(static_cast<wchar_t>(0xDC00u + (offset & 0x3FFu)));
        }
    }
    return output;
}

std::wstring clip_text(const std::wstring& text, std::size_t max_chars) {
    if (text.size() <= max_chars) {
        return text;
    }
    std::size_t cut = max_chars;
    while (cut >= 2 && text[cut - 1] >= 0xDC00 && text[cut - 1] <= 0xDFFF &&
           text[cut - 2] >= 0xD800 && text[cut - 2] <= 0xDBFF) {
        --cut;
    }
    return text.substr(0, cut) + L"…";
}

bool font_covers_text(const MapleFont& font, const std::wstring& text) {
    for (std::size_t index = 0; index < text.size();) {
        const wchar_t first = text[index++];
        char32_t code_point = static_cast<char32_t>(first);
        if (first >= 0xD800 && first <= 0xDBFF && index < text.size()) {
            const wchar_t second = text[index];
            if (second >= 0xDC00 && second <= 0xDFFF) {
                ++index;
                code_point = 0x10000u + ((static_cast<char32_t>(first) - 0xD800u) << 10) +
                             (static_cast<char32_t>(second) - 0xDC00u);
            }
        }
        if (code_point != 0 && font.glyph_index(static_cast<std::uint32_t>(code_point)) == 0) {
            return false;
        }
    }
    return true;
}

std::string resource_error_name(ResourceError error) {
    switch (error) {
        case ResourceError::open_failed:
            return "打开失败";
        case ResourceError::invalid_schema:
            return "包结构无效";
        case ResourceError::resource_mismatch:
            return "资源 identity 不符";
        case ResourceError::audio_revision_mismatch:
            return "audio_revision 不符";
        case ResourceError::identity_unavailable:
            return "catalog identity 缺失";
        case ResourceError::identity_mismatch:
            return "catalog identity 不符";
        case ResourceError::query_failed:
            return "cue 查询失败";
        case ResourceError::language_mismatch:
            return "语言不符";
        case ResourceError::none:
            break;
    }
    return "资源未知错误";
}

std::string overlay_error_name(OverlayError error) {
    switch (error) {
        case OverlayError::none:
            return "无错误";
        case OverlayError::invalid_argument:
            return "场景参数无效";
        case OverlayError::thread_failed:
            return "渲染线程启动失败";
        case OverlayError::startup_timeout:
            return "渲染线程启动超时";
        case OverlayError::font_file_not_found:
            return "字体文件缺失";
        case OverlayError::font_unsupported:
            return "字体格式不支持";
        case OverlayError::font_invalid_face:
            return "字体字面无效";
        case OverlayError::font_family_mismatch:
            return "字体家族不符";
        case OverlayError::font_missing_glyph:
            return "字体缺字";
        case OverlayError::directwrite_unavailable:
            return "DirectWrite 不可用";
        case OverlayError::window_class_failed:
            return "窗口类注册失败";
        case OverlayError::window_create_failed:
            return "窗口创建失败";
        case OverlayError::device_unavailable:
            return "图形设备不可用";
        case OverlayError::graphics_unavailable:
            return "图形后端不可用";
        case OverlayError::composition_unavailable:
            return "合成器不可用";
        case OverlayError::render_failed:
            return "渲染失败";
    }
    return "未知错误";
}

HudScene make_scene(const std::wstring& font_path,
                    const AutoProbeCaptionPreviewState& state,
                    const std::wstring& translated,
                    const std::wstring& source) {
    HudScene scene;
    scene.font_path = font_path;
    scene.expected_family = L"Maple Mono CN";
    scene.spacing_percent = -40;
    scene.style = HudSceneStyle::standard;
    scene.visible = true;

    char time_line[128];
    std::snprintf(time_line, sizeof(time_line), "t=%.2fs / %.2fs",
                  state.candidate_time_valid ? state.candidate_elapsed_seconds : 0.0,
                  state.candidate_time_valid ? static_cast<double>(state.duration) : 0.0);
    std::wstring meta;
    if (state.status.rfind("诊断候选", 0) == 0) {
        meta = widen(state.status);
    } else {
        meta = L"诊断候选 · " + widen(state.status);
    }
    if (!state.title.empty()) {
        meta += L" · " + clip_text(widen(state.title), 72);
    }
    if (state.candidate_time_valid) {
        meta += L" · " + widen(time_line);
    }

    scene.lines.push_back({.text = clip_text(meta, 120),
                           .design_font_size = 16.0,
                           .design_center_x = 1880.0,
                           .design_baseline_y = 862.0,
                           .color = 0xFFD8E7FFu,
                           .opacity = 0.88,
                           .design_horizontal_alignment =
                               HudLineSpec::HorizontalAlignment::right});
    if (state.show_caption && !translated.empty()) {
        scene.lines.push_back({.text = translated,
                               .design_font_size = 25.0,
                               .design_center_x = 1880.0,
                               .design_baseline_y = 898.0,
                               .color = 0xFFFFFEF5u,
                               .opacity = 1.0,
                               .design_horizontal_alignment =
                                   HudLineSpec::HorizontalAlignment::right});
    }
    if (state.show_caption && !source.empty()) {
        scene.lines.push_back({.text = source,
                               .design_font_size = 18.0,
                               .design_center_x = 1880.0,
                               .design_baseline_y = 928.0,
                               .color = 0xFFE8E7DFu,
                               .opacity = 0.82,
                               .design_horizontal_alignment =
                                   HudLineSpec::HorizontalAlignment::right});
    }
    return scene;
}

std::string check_required_files(const AutoProbeCaptionPreviewResources& resources) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(resources.pack_path, error)) {
        return "缺包 music.sqlite";
    }
    if (!std::filesystem::is_regular_file(
            resources.catalog_resource_directory / "resource.json", error)) {
        return "缺 catalog resource.json";
    }
    if (!std::filesystem::is_regular_file(resources.font_path, error)) {
        return "缺字体 Maple.ttf";
    }
    return {};
}

}  // namespace

AutoProbeCaptionPreviewResources default_auto_probe_caption_preview_resources(
    const std::filesystem::path& asi_path) {
    AutoProbeCaptionPreviewResources resources;
    const std::filesystem::path directory =
        asi_path.empty() ? std::filesystem::path(L".") : asi_path.parent_path();
    resources.base_directory = directory / "LeonidaRadioAutoProbeCaptionPreview";
    resources.pack_path = resources.base_directory / "music.sqlite";
    resources.catalog_resource_directory = resources.base_directory;
    resources.font_path = resources.base_directory / "Maple.ttf";
    return resources;
}

std::filesystem::path current_auto_probe_module_path() {
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&current_auto_probe_module_path),
                           &module) == FALSE ||
        module == nullptr) {
        return {};
    }
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(buffer);
}

AutoProbeCaptionPreviewResources resolve_auto_probe_caption_preview_resources(
    const std::filesystem::path& asi_path) {
    std::vector<std::filesystem::path> candidates;
    if (!asi_path.empty() && asi_path.has_parent_path()) {
        candidates.push_back(asi_path.parent_path());
    }
    const std::filesystem::path module = current_auto_probe_module_path();
    if (!module.empty() && module.has_parent_path()) {
        candidates.push_back(module.parent_path());
    }
    wchar_t module_path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        const std::filesystem::path exe_path(module_path);
        if (exe_path.has_parent_path()) {
            candidates.push_back(exe_path.parent_path() / "mods");
        }
    }
    std::error_code error;
    const std::filesystem::path current = std::filesystem::current_path(error);
    if (!error) {
        candidates.push_back(current);
        candidates.push_back(current / "mods");
    }
    for (const auto& candidate : candidates) {
        auto resources = default_auto_probe_caption_preview_resources(candidate / "probe.asi");
        if (check_required_files(resources).empty()) {
            return resources;
        }
    }
    return default_auto_probe_caption_preview_resources(
        asi_path.empty() ? std::filesystem::path(L"probe.asi") : asi_path);
}

bool load_auto_probe_caption_preview_catalog(
    const std::filesystem::path& resource_json_path,
    AutoProbeCaptionPreviewCatalogIndex& index) {
    namespace resources = leonidaradio::resources;
    index.clear();
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(resource_json_path, file_error)) {
        return false;
    }
    std::ifstream stream(resource_json_path, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (stream.bad()) {
        return false;
    }
    JsonValue root;
    if (!JsonParser(buffer.str()).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    std::int64_t schema_version = 0;
    std::string resource_id;
    std::string audio_revision;
    if (!resources::parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != 1 ||
        !resources::parse_string_field(root, "resource_id", resource_id) ||
        !resources::parse_string_field(root, "audio_revision", audio_revision)) {
        return false;
    }
    if (resource_id != kAutoProbeCatalogResourceId ||
        audio_revision != kAutoProbeCatalogAudioRevision) {
        return false;
    }
    const auto tracks = root.object.find("tracks");
    if (tracks == root.object.end() || tracks->second.kind != JsonKind::object) {
        return false;
    }
    for (const auto& [track_id, track] : tracks->second.object) {
        if (track.kind != JsonKind::object) {
            continue;
        }
        AutoProbeCaptionPreviewCatalogTrack entry;
        entry.audio_id = track_id;
        std::int64_t duration_ms = 0;
        std::string source_kind;
        if (!resources::parse_string_field(track, "title", entry.title) ||
            !resources::parse_integer_field(track, "duration_ms", duration_ms) ||
            duration_ms <= 0 ||
            !resources::parse_string_field(track, "source_kind", source_kind) ||
            source_kind != "music") {
            continue;
        }
        entry.duration_ms = static_cast<double>(duration_ms);
        index.emplace(track_id, std::move(entry));
    }
    return true;
}

std::optional<AutoProbeCaptionPreviewCatalogTrack> find_auto_probe_caption_preview_track(
    const AutoProbeCaptionPreviewCatalogIndex& index, const std::string& audio_id) {
    const auto found = index.find(audio_id);
    if (found == index.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::optional<AutoProbeCaptionPreviewCatalogTrack> find_auto_probe_caption_preview_track(
    const std::filesystem::path& resource_json_path, const std::string& audio_id) {
    AutoProbeCaptionPreviewCatalogIndex index;
    if (!load_auto_probe_caption_preview_catalog(resource_json_path, index)) {
        return std::nullopt;
    }
    return find_auto_probe_caption_preview_track(index, audio_id);
}

struct AutoProbeCaptionPreview::Impl {
    explicit Impl(
        AutoProbeCaptionPreviewResources initial_resources,
        AutoProbeCaptionPreviewCleanupObserver initial_cleanup_observer,
        void* initial_cleanup_context)
        : cleanup_observer(initial_cleanup_observer),
          cleanup_context(initial_cleanup_context),
          resources(std::move(initial_resources)) {}

    ~Impl() noexcept {
        if (overlay != nullptr) {
            overlay->request_stop();
            while (!overlay->wait_until_exited(1000)) {
            }
            overlay.reset();
        }
        if (stop_event != nullptr) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
        if (owner_handoff_event != nullptr) {
            CloseHandle(owner_handoff_event);
            owner_handoff_event = nullptr;
        }
        if (cleanup_observer != nullptr) {
            cleanup_observer(cleanup_context);
        }
    }

    mutable std::mutex mutex;
    AutoProbeCaptionPreviewState state;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> shutting_down{false};
    std::atomic<bool> cleanup_thread_started{false};
    HANDLE stop_event = nullptr;
    HANDLE owner_handoff_event = nullptr;
    HMODULE cleanup_module = nullptr;
    AutoProbeCaptionPreviewCleanupObserver cleanup_observer = nullptr;
    void* cleanup_context = nullptr;
    std::unique_ptr<HudOverlay> overlay;
    AutoProbeCaptionPreviewResources resources;
    std::optional<SubtitlePack> pack;
    AutoProbeCaptionPreviewCatalogIndex catalog;
    bool catalog_loaded = false;
    std::uint64_t last_revision = 0;
    bool overlay_started = false;
    std::wstring loaded_font_path;
    std::string hud_status;
    std::string overlay_start_failure;

    bool start_cleanup_thread() noexcept {
        stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop_event == nullptr) {
            return false;
        }
        owner_handoff_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (owner_handoff_event == nullptr) {
            CloseHandle(stop_event);
            stop_event = nullptr;
            return false;
        }
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Impl::thread_entry),
                &module) ||
            module == nullptr) {
            CloseHandle(stop_event);
            stop_event = nullptr;
            CloseHandle(owner_handoff_event);
            owner_handoff_event = nullptr;
            return false;
        }
        cleanup_module = module;
        const HANDLE thread =
            CreateThread(nullptr, 0, &Impl::thread_entry, this, 0, nullptr);
        if (thread == nullptr) {
            cleanup_module = nullptr;
            FreeLibrary(module);
            CloseHandle(stop_event);
            stop_event = nullptr;
            CloseHandle(owner_handoff_event);
            owner_handoff_event = nullptr;
            return false;
        }
        CloseHandle(thread);
        cleanup_thread_started.store(true, std::memory_order_release);
        return true;
    }

    void signal_cleanup() noexcept {
        stop_requested.store(true, std::memory_order_release);
        const HANDLE event = stop_event;
        if (event != nullptr) {
            SetEvent(event);
        }
    }

    void signal_owner_handoff() noexcept {
        const HANDLE event = owner_handoff_event;
        if (event != nullptr) {
            SetEvent(event);
        }
    }

    void signal_unload_cleanup() noexcept {
        stop_requested.store(true, std::memory_order_release);
        const HANDLE stop = stop_event;
        const HANDLE handoff = owner_handoff_event;
        if (stop != nullptr) {
            SetEvent(stop);
        }
        if (handoff != nullptr) {
            // This is the final object access. The cleanup thread is the sole
            // owner allowed to delete Impl after observing this handoff.
            SetEvent(handoff);
        }
    }

    void shutdown_once() noexcept {
        shutting_down.store(true, std::memory_order_release);
        std::unique_ptr<HudOverlay> owned_overlay;
        {
            const std::lock_guard lock(mutex);
            try {
                AutoProbeCaptionPreviewState cleared;
                cleared.revision = last_revision + 1;
                cleared.active = false;
                cleared.show_caption = false;
                cleared.status = "诊断候选 · 探针停止";
                state = cleared;
                if (overlay != nullptr && overlay_started &&
                    !loaded_font_path.empty()) {
                    const HudScene clear_scene =
                        make_scene(loaded_font_path, cleared, {}, {});
                    (void)overlay->set_scene(clear_scene);
                }
                owned_overlay = std::move(overlay);
            } catch (...) {
                owned_overlay = std::move(overlay);
            }
            overlay_started = false;
        }
        // Do not hold the render mutex while stopping and destroying the
        // overlay. The worker may call back into objects owned by this Impl.
        if (owned_overlay != nullptr) {
            owned_overlay->request_stop();
            while (!owned_overlay->wait_until_exited(1000)) {
            }
            owned_overlay.reset();
        }
        pack.reset();
    }

    static DWORD WINAPI thread_entry(void* raw) noexcept {
        auto* self = static_cast<Impl*>(raw);
        if (self == nullptr) {
            return 0;
        }
        const HMODULE module = self->cleanup_module;
        const HANDLE event = self->stop_event;
        const HANDLE handoff = self->owner_handoff_event;
        if (event != nullptr) {
            (void)WaitForSingleObject(event, INFINITE);
        }
        self->shutdown_once();
        if (handoff != nullptr) {
            (void)WaitForSingleObject(handoff, INFINITE);
        }
        delete self;
        if (module != nullptr) {
            FreeLibraryAndExitThread(module, 0);
        }
        return 0;
    }

    void fail_with_reason(const char* code, const std::string& reason) {
        hud_status = code;
        state.status = "诊断候选 · " + reason;
        state.show_caption = false;
    }

    void ensure_catalog() {
        if (catalog_loaded) {
            return;
        }
        catalog_loaded = load_auto_probe_caption_preview_catalog(
            resources.catalog_resource_directory / "resource.json", catalog);
    }

    void render(const AutoProbeCaptionPreviewState& current) {
        ensure_catalog();
        const auto resolved_result =
            resolve_auto_probe_caption_preview(current, resources, pack, catalog);
        state = resolved_result.state;

        if (!overlay_started) {
            if (!cleanup_thread_started.load(std::memory_order_acquire)) {
                fail_with_reason("hud_cleanup_unavailable",
                                 "HUD 清理线程不可用");
                return;
            }
            if (!overlay_start_failure.empty()) {
                // The overlay start already failed. Retrying every second would
                // block the script thread on a diagnostic that cannot recover.
                fail_with_reason("hud_start_failed", overlay_start_failure);
                return;
            }
            const std::wstring scene_font = resources.font_path.wstring();
            std::unique_ptr<MapleFont> font_check;
            if (MapleFont::open(
                    scene_font, L"Maple Mono CN",
                    "海岸公路畅通，在旧餐馆旁会合。 Late night radio on the coastal road. 123",
                    font_check) != FontLoadError::none || font_check == nullptr) {
                fail_with_reason("font_unavailable", "字体不可用");
                return;
            }
            const HudScene scene = make_scene(
                scene_font, resolved_result.state,
                resolved_result.translated_text, resolved_result.source_text);
            for (const auto& line : scene.lines) {
                if (!font_covers_text(*font_check, line.text)) {
                    fail_with_reason("font_missing_glyph", "字体缺字");
                    return;
                }
            }
            loaded_font_path = scene_font;
            HudOverlayOptions options;
            options.hold_module_reference = true;
            const OverlayError error = HudOverlay::start(scene, options, overlay, 1500);
            overlay_started = error == OverlayError::none && overlay != nullptr;
            if (!overlay_started) {
                overlay_start_failure = "HUD 启动失败 (" + overlay_error_name(error) + ")";
                fail_with_reason("hud_start_failed", overlay_start_failure);
                overlay.reset();
            }
            return;
        }
        if (overlay != nullptr) {
            if (overlay->diagnostics().worker_exited) {
                fail_with_reason("hud_exited", "HUD 已退出");
                return;
            }
            const HudScene scene = make_scene(
                loaded_font_path, resolved_result.state,
                resolved_result.translated_text, resolved_result.source_text);
            (void)overlay->set_scene(scene);
        }
    }
};

AutoProbeCaptionPreviewResolved resolve_auto_probe_caption_preview(
    const AutoProbeCaptionPreviewState& current,
    const AutoProbeCaptionPreviewResources& resources,
    std::optional<SubtitlePack>& pack,
    const AutoProbeCaptionPreviewCatalogIndex& catalog) {
    AutoProbeCaptionPreviewResolved result;
    result.state = current;
    if (!current.show_caption) {
        return result;
    }
    const std::string audio_id = audio_id_from_hash(current.track_hash);
    const std::string missing = check_required_files(resources);
    if (!missing.empty()) {
        result.state.status = "诊断候选 · " + missing;
        result.state.show_caption = false;
        pack.reset();
        return result;
    }
    if (!pack.has_value()) {
        const ExpectedIdentity expected{kAutoProbeCatalogResourceId,
                                        kAutoProbeCatalogAudioRevision};
        const ResourceError error = SubtitlePack::open(resources.pack_path, expected, pack);
        if (error != ResourceError::none) {
            result.state.status = "诊断候选 · 包错误 (" + resource_error_name(error) + ")";
            result.state.show_caption = false;
            pack.reset();
            return result;
        }
        if (!pack->has_native_identity()) {
            result.state.status = "诊断候选 · 包缺少原生 identity";
            result.state.show_caption = false;
            pack.reset();
            return result;
        }
    }
    const auto track = find_auto_probe_caption_preview_track(catalog, audio_id);
    if (!track.has_value()) {
        result.state.status = "诊断候选 · 无精确 audio_id 映射";
        result.state.show_caption = false;
        return result;
    }
    result.state.title = track->title;
    if (!current.candidate_time_valid) {
        result.state.status = "诊断候选 · 候选时间无效";
        result.state.show_caption = false;
        return result;
    }
    QueryResult query;
    const ResourceError error = pack->query_at_time(
        audio_id, current.candidate_elapsed_seconds, query);
    if (error != ResourceError::none) {
        result.state.status = "诊断候选 · 包错误 (" + resource_error_name(error) + ")";
        result.state.show_caption = false;
        pack.reset();
        return result;
    }
    if (!query.cue.has_value() || query.cue->source_text.empty() ||
        query.cue->translated_text.empty()) {
        result.state.status = "诊断候选 · 无非空 cue";
        result.state.show_caption = false;
        return result;
    }
    result.translated_text = clip_text(widen(query.cue->translated_text), 180);
    result.source_text = clip_text(widen(query.cue->source_text), 180);
    if (result.translated_text.empty() || result.source_text.empty()) {
        result.state.status = "诊断候选 · cue 文本编码无效";
        result.state.show_caption = false;
        return result;
    }
    return result;
}

AutoProbeCaptionPreviewResolved resolve_auto_probe_caption_preview(
    const AutoProbeCaptionPreviewState& current,
    const AutoProbeCaptionPreviewResources& resources,
    std::optional<SubtitlePack>& pack) {
    AutoProbeCaptionPreviewCatalogIndex catalog;
    (void)load_auto_probe_caption_preview_catalog(
        resources.catalog_resource_directory / "resource.json", catalog);
    return resolve_auto_probe_caption_preview(current, resources, pack, catalog);
}

AutoProbeCaptionPreview::AutoProbeCaptionPreview(
    AutoProbeCaptionPreviewResources resources,
    AutoProbeCaptionPreviewCleanupObserver cleanup_observer,
    void* cleanup_context)
    : impl_(new Impl(
          std::move(resources), cleanup_observer, cleanup_context)) {
    if (!impl_->start_cleanup_thread()) {
        delete impl_;
        impl_ = nullptr;
        cleanup_unavailable_ = true;
    }
}

AutoProbeCaptionPreview::~AutoProbeCaptionPreview() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->signal_cleanup();
    Impl* doomed = impl_;
    impl_ = nullptr;
    // The cleanup thread is the sole deleter. The handoff event is the final
    // Impl access and records that the wrapper will never touch it again.
    doomed->signal_owner_handoff();
}

void AutoProbeCaptionPreview::set_state(const AutoProbeCaptionPreviewState& state) {
    if (impl_ == nullptr) {
        return;
    }
    const std::lock_guard lock(impl_->mutex);
    if (impl_->shutting_down.load(std::memory_order_acquire) ||
        state.revision == impl_->last_revision) {
        return;
    }
    impl_->last_revision = state.revision;
    impl_->render(state);
}

void AutoProbeCaptionPreview::clear_for_shutdown() {
    if (impl_ == nullptr) {
        return;
    }
    AutoProbeCaptionPreviewState cleared;
    cleared.revision = impl_->last_revision + 1;
    cleared.active = false;
    cleared.show_caption = false;
    cleared.status = "诊断候选 · 探针停止";
    set_state(cleared);
}

AutoProbeCaptionPreviewState AutoProbeCaptionPreview::state() const {
    if (impl_ == nullptr) {
        return {};
    }
    const std::lock_guard lock(impl_->mutex);
    return impl_->state;
}

bool AutoProbeCaptionPreview::stop_requested() const {
    return impl_ != nullptr && impl_->stop_requested.load(std::memory_order_acquire);
}

void AutoProbeCaptionPreview::request_stop() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->signal_cleanup();
}

void AutoProbeCaptionPreview::request_unload_cleanup() {
    if (impl_ == nullptr) {
        return;
    }
    Impl* abandoned = impl_;
    impl_ = nullptr;
    // ViceHook reload terminates the script fiber without running this
    // destructor. Transfer ownership to the pinned cleanup thread without
    // deleting or touching Impl after the final SetEvent.
    abandoned->signal_unload_cleanup();
}

std::string AutoProbeCaptionPreview::hud_status() const {
    if (cleanup_unavailable_) {
        return "hud_cleanup_unavailable";
    }
    if (impl_ == nullptr) {
        return {};
    }
    const std::lock_guard lock(impl_->mutex);
    return impl_->hud_status;
}

}  // namespace leonidaradio::radio
