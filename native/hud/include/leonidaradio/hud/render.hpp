#pragma once

#include "leonidaradio/hud/layout.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace leonidaradio::hud {

struct HudScene;

struct OffscreenFrame {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::vector<std::uint8_t> premultiplied_bgra;
};

// Mirrors the Demo HUD's text-shadow: 0 2px 5px rgb(0 0 0 / 60%) in
// design-stage pixels. Sigma is 2.5 because the CSS blur radius is 2 sigma.
struct TextShadowStyle {
    bool enabled = true;
    double offset_x = 0.0;
    double offset_y = 2.0;
    double blur_sigma = 2.5;
    std::uint32_t color = 0x99000000u;
    // Optional wider, softer layer drawn behind the offset shadow. The Demo
    // radio caption uses (0, 0, sigma 7.5, #0009) as this second layer.
    bool second_enabled = false;
    double second_offset_x = 0.0;
    double second_offset_y = 0.0;
    double second_blur_sigma = 7.5;
    std::uint32_t second_color = 0x99000000u;
    // Offset and sigma are authored in 1920x1080 design pixels. The overlay
    // applies the same stage scale as the glyph layout and positions.
    double design_scale = 1.0;
};

// Physical-pixel box of the Demo radio caption in which its radial background
// is painted. The gradient is the confirmed CSS ellipse at center:
// #081016b5, #08101680 at 48%, transparent at 73%, clipped to this box.
struct RadioCaptionBackdrop {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
};

// Differs from the plain success boolean so a Direct2D context can report
// D2DERR_RECREATE_TARGET and a removed DXGI device without losing the cause.
enum class RenderOutcome {
    ok,
    target_lost,
    failed,
};

[[nodiscard]] RenderOutcome render_outcome_from_end_draw(
    HRESULT end_draw_result, bool drew_any) noexcept;

class NativeTextRenderer {
public:
    NativeTextRenderer();
    ~NativeTextRenderer();
    NativeTextRenderer(const NativeTextRenderer&) = delete;
    NativeTextRenderer& operator=(const NativeTextRenderer&) = delete;

    [[nodiscard]] RenderOutcome clear_target(void* render_target) const;

    [[nodiscard]] RenderOutcome draw_radio_caption_backdrop(
        void* render_target,
        const RadioCaptionBackdrop& backdrop) const;

    [[nodiscard]] RenderOutcome draw_glyph_runs(
        void* render_target,
        const LineLayout& layout,
        double origin_x,
        double origin_y,
        std::uint32_t text_color,
        double opacity,
        const TextShadowStyle& shadow = {}) const;

    [[nodiscard]] RenderOutcome draw_scene(
        void* render_target,
        TextLayoutCache& layouts,
        const HudScene& scene,
        std::uint32_t width,
        std::uint32_t height) const;

    [[nodiscard]] OffscreenFrame render_offscreen(
        const MapleFont& font,
        const LineLayout& layout,
        std::uint32_t width,
        std::uint32_t height,
        double origin_x,
        double origin_y,
        std::uint32_t text_color,
        double opacity,
        const std::filesystem::path& png_path = {},
        const TextShadowStyle& shadow = {},
        const RadioCaptionBackdrop& backdrop = {}) const;

    [[nodiscard]] OffscreenFrame render_scene_offscreen(
        TextLayoutCache& layouts,
        const HudScene& scene,
        std::uint32_t width,
        std::uint32_t height,
        const std::filesystem::path& png_path = {}) const;
};

}  // namespace leonidaradio::hud
