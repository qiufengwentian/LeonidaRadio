#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace leonidaradio::hud {

struct HudOverlayControl;

struct HudLineSpec {
    std::wstring text;
    double design_font_size = 25.0;
    // Anchor coordinate for the selected alignment on the 1920x1080 stage.
    double design_center_x = 960.0;
    double design_baseline_y = 903.0;
    std::uint32_t color = 0xFFFFFEF5u;
    double opacity = 1.0;
    enum class HorizontalAlignment {
        center,
        right,
    };
    HorizontalAlignment design_horizontal_alignment = HorizontalAlignment::center;
};

// The default keeps lyrics and pedestrian captions transparent with the
// generic light text shadow. radio_caption selects the confirmed Demo bottom
// caption: its dual text shadow and original radial backdrop.
enum class HudSceneStyle {
    standard,
    radio_caption,
};

struct HudScene {
    std::wstring font_path;
    std::wstring expected_family = L"Maple Mono CN";
    int spacing_percent = -40;
    bool visible = true;
    HudSceneStyle style = HudSceneStyle::standard;
    std::vector<HudLineSpec> lines;

    // Bilingual 1080p diagnostic sample used by this ticket to prove Maple
    // Chinese and English first display. Production bottom subtitles and their
    // translation mode are supplied by the later timeline/resource binding.
    [[nodiscard]] static HudScene first_screen(const std::filesystem::path& maple_font_path);
};

struct HudSceneCommitToken {
    const void* context = nullptr;
    bool (*is_current)(const void* context) noexcept = nullptr;

    // Adapters call this immediately before changing their visible scene.
    // The check must be short and must not call back into the overlay.
    [[nodiscard]] bool current() const noexcept {
        return is_current == nullptr || is_current(context);
    }
};

enum class OverlayError {
    none,
    invalid_argument,
    thread_failed,
    startup_timeout,
    font_file_not_found,
    font_unsupported,
    font_invalid_face,
    font_family_mismatch,
    font_missing_glyph,
    directwrite_unavailable,
    window_class_failed,
    window_create_failed,
    device_unavailable,
    graphics_unavailable,
    composition_unavailable,
    render_failed,
};

struct HudOverlayOptions {
    // When null, the overlay follows the foreground top-level window in this
    // process. A caller that already owns a target window (for example an
    // embedding host or a windowed test harness) may pin that same-process
    // window explicitly; visibility and minimization still hide the overlay.
    HWND target_window = nullptr;
    std::wstring adapter_name;
    bool allow_warp_fallback = true;
    // The worker keeps this module mapped until its window, graphics objects,
    // and exit observer have been released. When set, the caller must drop
    // HudOverlay before the loader's last reference so the non-blocking
    // destructor can relinquish only the API reference.
    bool hold_module_reference = false;
    void (*exit_observer)(void*) noexcept = nullptr;
    void* exit_observer_context = nullptr;
};

struct HudOverlayDiagnostics {
    OverlayError start_error = OverlayError::none;
    bool running = false;
    bool worker_exited = false;
    bool window_created = false;
    bool graphics_ready = false;
    bool visible = false;
    std::uint64_t scene_revision = 0;
    std::uint64_t draw_count = 0;
    std::uint64_t commit_count = 0;
    std::uint64_t hide_count = 0;
    std::uint64_t device_rebuilds = 0;
    std::uint64_t line_layout_builds = 0;
    std::uint64_t shaping_token_builds = 0;
    std::uint64_t compressed_han_builds = 0;
    std::uint64_t layout_cache_entries = 0;
    std::uint64_t raw_cache_entries = 0;
    std::uint64_t compressed_cache_entries = 0;
    std::uint64_t layout_cache_hits = 0;
    std::uint64_t last_draw_microseconds = 0;
    std::uint64_t max_draw_microseconds = 0;
    std::uint32_t surface_width = 0;
    std::uint32_t surface_height = 0;
    RECT target_client_screen{};
    RECT overlay_window_rect{};
    std::uint32_t target_client_width = 0;
    std::uint32_t target_client_height = 0;
    std::uint32_t window_dpi = 0;
    double layout_scale = 0.0;
    double layout_offset_x = 0.0;
    double layout_offset_y = 0.0;
    std::string font_family;
    std::string backend;
    std::string adapter_name;
    bool warp_software_device = false;
    std::string last_rebuild_reason;
    std::string layout_last_rebuild_reason;
    std::string last_error;
};

class HudOverlay {
public:
    ~HudOverlay();
    HudOverlay(const HudOverlay&) = delete;
    HudOverlay& operator=(const HudOverlay&) = delete;
    HudOverlay(HudOverlay&&) = delete;
    HudOverlay& operator=(HudOverlay&&) = delete;

    static OverlayError start(
        const HudScene& scene,
        const HudOverlayOptions& options,
        std::unique_ptr<HudOverlay>& out,
        std::uint32_t startup_timeout_ms = 5000) noexcept;

    [[nodiscard]] bool set_scene(const HudScene& scene) noexcept;
    // Commits only if the caller's submission is still current while the
    // pending-scene queue is locked. Identical visible scenes are accepted
    // without scheduling another frame or layout build.
    [[nodiscard]] bool set_scene(
        const HudScene& scene,
        HudSceneCommitToken commit) noexcept;
    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;
    [[nodiscard]] HudOverlayDiagnostics diagnostics() const noexcept;
    // Revision assigned to the latest accepted pending scene. The worker
    // publishes this value through diagnostics().scene_revision only after it
    // has read and drawn that scene.
    [[nodiscard]] std::uint64_t pending_scene_revision() const noexcept;

private:
    explicit HudOverlay(HudOverlayControl* control) noexcept;
    HudOverlayControl* control_ = nullptr;
};

}  // namespace leonidaradio::hud
