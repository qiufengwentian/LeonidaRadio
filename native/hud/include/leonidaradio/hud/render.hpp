#pragma once

#include "leonidaradio/hud/layout.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace leonidaradio::hud {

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
    // Offset and sigma are authored in 1920x1080 design pixels. The overlay
    // applies the same stage scale as the glyph layout and positions.
    double design_scale = 1.0;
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

    [[nodiscard]] RenderOutcome draw_glyph_runs(
        void* render_target,
        const LineLayout& layout,
        double origin_x,
        double origin_y,
        std::uint32_t text_color,
        double opacity,
        const TextShadowStyle& shadow = {}) const;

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
        const TextShadowStyle& shadow = {}) const;
};

}  // namespace leonidaradio::hud
