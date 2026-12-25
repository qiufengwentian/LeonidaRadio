#include "leonidaradio/hud/font.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::wstring widen(std::string_view value) {
    return std::wstring(value.begin(), value.end());
}

std::filesystem::path font_path() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".") / "demos" / "hud" / "Maple.ttf";
}

std::string utf8(std::u32string_view value) {
    std::string output;
    for (const char32_t code_point : value) {
        if (code_point <= 0x7F) {
            output.push_back(static_cast<char>(code_point));
        } else if (code_point <= 0x7FF) {
            output.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
            output.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
        } else {
            output.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
            output.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
        }
    }
    return output;
}

void test_missing_font_fails_explicitly() {
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    const auto path = (std::filesystem::temp_directory_path() / "leonidaradio-missing-maple.ttf").wstring();
    const auto error = leonidaradio::hud::MapleFont::open(
        path, L"Maple Mono CN", utf8(U"海岸 English"), font);
    CHECK(error == leonidaradio::hud::FontLoadError::file_not_found);
    CHECK(font == nullptr);
}

void test_invalid_font_file_fails_explicitly() {
    const auto path = std::filesystem::temp_directory_path() / "leonidaradio-invalid-maple.ttf";
    {
        FILE* file = nullptr;
        CHECK(_wfopen_s(&file, path.c_str(), L"wb") == 0);
        if (file != nullptr) {
            std::fputs("not a font", file);
            std::fclose(file);
        }
    }
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    const auto error = leonidaradio::hud::MapleFont::open(
        path.wstring(), L"Maple Mono CN", utf8(U"海岸 English"), font);
    CHECK(error == leonidaradio::hud::FontLoadError::unsupported_file ||
          error == leonidaradio::hud::FontLoadError::invalid_face);
    CHECK(font == nullptr);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

void test_bundled_maple_loads_privately_with_mixed_coverage() {
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    const auto error = leonidaradio::hud::MapleFont::open(
        font_path().wstring(), L"Maple Mono CN", utf8(U"海岸公路畅通，在旧餐馆旁会合。\nSunset FM · 123"), font);
    CHECK(error == leonidaradio::hud::FontLoadError::none);
    CHECK(font != nullptr);
    if (font) {
        CHECK(font->identity().family_name == "Maple Mono CN");
        CHECK(font->identity().face_name == "Regular");
        CHECK(font->identity().face_count == 1u);
        CHECK(font->identity().design_units_per_em == 1000u);
        CHECK(font->native_face() != nullptr);
        CHECK(font->glyph_index(U'海') != 0u);
        CHECK(font->glyph_index(U'A') != 0u);
        const auto metrics = font->measure_han_glyph(U"海");
        CHECK(metrics.advance > 0.0);
        CHECK(metrics.width > 0.0);
        CHECK(metrics.height > 0.0);
        CHECK(metrics.width <= metrics.advance);
        CHECK(metrics.left >= 0.0);
    }
}

void test_family_mismatch_and_missing_glyph_fail() {
    std::unique_ptr<leonidaradio::hud::MapleFont> wrong_family;
    CHECK(leonidaradio::hud::MapleFont::open(
        font_path().wstring(), L"Not Maple", utf8(U"海岸"), wrong_family) ==
        leonidaradio::hud::FontLoadError::family_mismatch);
    CHECK(wrong_family == nullptr);

    std::unique_ptr<leonidaradio::hud::MapleFont> missing_glyph;
    CHECK(leonidaradio::hud::MapleFont::open(
        font_path().wstring(), L"Maple Mono CN", utf8(U"\uAC00"), missing_glyph) ==
        leonidaradio::hud::FontLoadError::missing_glyph);
    CHECK(missing_glyph == nullptr);
}

void test_han_ink_bounds_match_the_font_outline_not_control_points() {
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    CHECK(leonidaradio::hud::MapleFont::open(
              font_path().wstring(), L"Maple Mono CN", utf8(U"海岸"), font) ==
          leonidaradio::hud::FontLoadError::none);
    if (!font) {
        return;
    }
    // Independent fontTools measurement of demos/hud/Maple.ttf:
    // glyph uni6D77 (海): xMin=161.9375, xMax=1065, yMin=-73, yMax=834,
    // advance=1200, unitsPerEm=1000. Control points outside the curve must
    // not widen the measured ink box.
    const auto metrics = font->measure_han_glyph(U"海");
    std::fprintf(stderr,
        "measured 海 advance=%.7f left=%.7f top=%.7f width=%.7f height=%.7f\n",
        metrics.advance, metrics.left, metrics.top, metrics.width, metrics.height);
    CHECK(std::abs(metrics.advance - 1.2) < 1e-5);
    CHECK(std::abs(metrics.left - 0.1619375) < 1e-4);
    CHECK(std::abs(metrics.width - 0.9030625) < 1e-4);
    CHECK(std::abs(metrics.height - 0.907) < 1e-4);
}

}  // namespace

int main() {
    test_missing_font_fails_explicitly();
    test_invalid_font_file_fails_explicitly();
    test_bundled_maple_loads_privately_with_mixed_coverage();
    test_family_mismatch_and_missing_glyph_fail();
    test_han_ink_bounds_match_the_font_outline_not_control_points();
    if (failures != 0) {
        std::fprintf(stderr, "%d font test checks failed\n", failures);
        return 1;
    }
    std::puts("HUD font tests passed.");
    return 0;
}
