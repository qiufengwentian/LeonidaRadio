#pragma once

#include "leonidaradio/hud/font.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::hud {

struct TextStyle {
    double font_size = 48.0;
    int spacing_percent = -40;
    double minimum_gap_em = 0.02;
    std::uint32_t text_color = 0xFFFFFEF5u;
};

struct PositionedGlyphRun {
    double x = 0.0;
    double y = 0.0;
    double advance = 0.0;
    std::vector<std::uint16_t> glyph_indices;
    std::vector<double> glyph_advances;
    std::vector<double> glyph_offsets_x;
    std::vector<double> glyph_offsets_y;
    double font_size = 0.0;
};

struct LineLayout {
    std::wstring text;
    TextStyle style;
    void* native_font_face = nullptr;
    std::vector<PositionedGlyphRun> runs;
    double width = 0.0;
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    double height = 0.0;
    std::uint64_t build_sequence = 0;
};

// Maps the 1920x1080 HUD design stage onto a physical-pixel viewport. The
// stage is centered, so non-16:9 viewports letterbox instead of pinning text
// to the top-left corner or clipping it asymmetrically.
struct DesignStage {
    double scale = 0.0;
    double offset_x = 0.0;
    double offset_y = 0.0;
};

[[nodiscard]] DesignStage fit_design_stage(
    double viewport_width,
    double viewport_height) noexcept;

struct LayoutStatistics {
    std::uint64_t line_layout_builds = 0;
    std::uint64_t shaping_token_builds = 0;
    std::uint64_t compressed_han_builds = 0;
    std::uint64_t cache_entries = 0;
    std::uint64_t raw_cache_entries = 0;
    std::uint64_t compressed_cache_entries = 0;
    std::uint64_t cache_hits = 0;
    std::string last_rebuild_reason;
};

class TextLayoutCache {
public:
    explicit TextLayoutCache(const MapleFont& font, std::size_t capacity = 256);
    ~TextLayoutCache();
    TextLayoutCache(const TextLayoutCache&) = delete;
    TextLayoutCache& operator=(const TextLayoutCache&) = delete;

    [[nodiscard]] std::shared_ptr<const LineLayout> layout_line(
        const std::wstring& text,
        const TextStyle& style);
    [[nodiscard]] const LayoutStatistics& statistics() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace leonidaradio::hud
