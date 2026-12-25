#pragma once

#include "leonidaradio/hud/layout.hpp"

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
};

class NativeTextRenderer {
public:
    NativeTextRenderer();
    ~NativeTextRenderer();
    NativeTextRenderer(const NativeTextRenderer&) = delete;
    NativeTextRenderer& operator=(const NativeTextRenderer&) = delete;

    [[nodiscard]] bool clear_target(void* render_target) const;

    [[nodiscard]] bool draw_glyph_runs(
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
