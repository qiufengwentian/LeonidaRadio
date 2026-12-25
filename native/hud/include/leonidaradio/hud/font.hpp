#pragma once

#include <memory>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::hud {

enum class FontLoadError {
    none,
    file_not_found,
    unsupported_file,
    invalid_face,
    family_mismatch,
    missing_glyph,
    factory_unavailable,
};

struct FontIdentity {
    std::string family_name;
    std::string face_name;
    std::uint32_t face_count = 0;
    std::uint16_t design_units_per_em = 0;
};

struct HanGlyphMetrics {
    double advance = 0.0;
    double left = 0.0;
    double top = 0.0;
    double width = 0.0;
    double height = 0.0;
};

struct GlyphInkBounds {
    double advance = 0.0;
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    bool has_ink = false;
};

class MapleFont {
public:
    ~MapleFont();
    MapleFont(const MapleFont&) = delete;
    MapleFont& operator=(const MapleFont&) = delete;
    MapleFont(MapleFont&& other) noexcept;
    MapleFont& operator=(MapleFont&& other) noexcept;

    static FontLoadError open(
        const std::wstring& absolute_font_path,
        const std::wstring& expected_family,
        std::string_view required_sample_utf8,
        std::unique_ptr<MapleFont>& out);

    [[nodiscard]] const FontIdentity& identity() const noexcept;
    [[nodiscard]] HanGlyphMetrics measure_han_glyph(std::u32string_view grapheme) const;
    // Exact quadratic/cubic outline extrema in em units, measured with the
    // same font face used for shaping. Positive y points down. The input is
    // a shaped glyph index, not its original Unicode code point.
    [[nodiscard]] GlyphInkBounds measure_glyph(std::uint16_t glyph_index) const noexcept;
    [[nodiscard]] std::uint16_t glyph_index(std::uint32_t code_point) const;
    [[nodiscard]] void* native_face() const noexcept;

private:
    struct Impl;
    explicit MapleFont(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace leonidaradio::hud
