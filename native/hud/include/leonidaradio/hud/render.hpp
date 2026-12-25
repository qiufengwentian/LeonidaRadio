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

class NativeTextRenderer {
public:
    NativeTextRenderer();
    ~NativeTextRenderer();
    NativeTextRenderer(const NativeTextRenderer&) = delete;
    NativeTextRenderer& operator=(const NativeTextRenderer&) = delete;

    [[nodiscard]] bool draw_glyph_runs(
        void* render_target,
        const LineLayout& layout,
        double origin_x,
        double origin_y,
        std::uint32_t text_color,
        double opacity) const;

    [[nodiscard]] OffscreenFrame render_offscreen(
        const MapleFont& font,
        const LineLayout& layout,
        std::uint32_t width,
        std::uint32_t height,
        double origin_x,
        double origin_y,
        std::uint32_t text_color,
        double opacity,
        const std::filesystem::path& png_path = {}) const;
};

}  // namespace leonidaradio::hud
