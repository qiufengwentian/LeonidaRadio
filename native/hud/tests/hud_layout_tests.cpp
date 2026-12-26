#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::unique_ptr<leonidaradio::hud::MapleFont> load_font() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    const auto path = (std::filesystem::path(root != nullptr ? root : ".") / "demos" / "hud" / "Maple.ttf").wstring();
    std::unique_ptr<leonidaradio::hud::MapleFont> font;
    const auto error = leonidaradio::hud::MapleFont::open(
        path, L"Maple Mono CN", "Coastal Road 123 海岸公路", font);
    CHECK(error == leonidaradio::hud::FontLoadError::none);
    return font;
}

void test_han_spacing_changes_only_han_advance_and_keeps_absolute_geometry() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 256);
    leonidaradio::hud::TextStyle style;
    style.font_size = 100.0;
    const auto normal = cache->layout_line(L"海岸", {.font_size = 100.0, .spacing_percent = 0});
    const auto compact = cache->layout_line(L"海岸", {.font_size = 100.0, .spacing_percent = -40});
    const auto tight = cache->layout_line(L"海岸", {.font_size = 100.0, .spacing_percent = -50});
    CHECK(normal && compact && tight);
    if (!normal || !compact || !tight) {
        return;
    }
    CHECK(tight->width < compact->width);
    CHECK(compact->width < normal->width);
    CHECK(compact->width > 0.0 && tight->width > 0.0);
    CHECK(tight->runs.size() == 2);
    CHECK(compact->runs.size() == 2);
    CHECK(normal->runs.size() == 2);
    CHECK(normal->left == compact->left && compact->left == tight->left);

    const auto english0 = cache->layout_line(L"Sunset FM 123", {.font_size = 100.0, .spacing_percent = 0});
    const auto english40 = cache->layout_line(L"Sunset FM 123", {.font_size = 100.0, .spacing_percent = -40});
    const auto english50 = cache->layout_line(L"Sunset FM 123", {.font_size = 100.0, .spacing_percent = -50});
    CHECK(english0 && english40 && english50);
    if (english0 && english40 && english50) {
        CHECK(english0->width == english40->width);
        CHECK(english0->width == english50->width);
        CHECK(english0->runs.size() == 1);
        CHECK(english0->runs[0].glyph_indices == english40->runs[0].glyph_indices);
        CHECK(english0->runs[0].glyph_advances == english40->runs[0].glyph_advances);
        CHECK(english0->runs[0].glyph_advances == english50->runs[0].glyph_advances);
        CHECK(english0->runs[0].glyph_offsets_x == english40->runs[0].glyph_offsets_x);
    }
    CHECK(style.spacing_percent == -40);
}

void test_mixed_line_keeps_english_word_internal_shaping() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 256);
    const auto normal = cache->layout_line(L"海岸 English 123", {.font_size = 72.0, .spacing_percent = 0});
    const auto compact = cache->layout_line(L"海岸 English 123", {.font_size = 72.0, .spacing_percent = -40});
    CHECK(normal && compact);
    if (!normal || !compact) {
        return;
    }
    const auto& normal_runs = normal->runs;
    const auto& compact_runs = compact->runs;
    CHECK(normal_runs.size() == compact_runs.size());
    if (normal_runs.size() != compact_runs.size()) {
        return;
    }
    bool found_english = false;
    for (std::size_t index = 0; index < normal_runs.size(); ++index) {
        if (normal_runs[index].glyph_indices.size() > 1 &&
            normal_runs[index].glyph_indices != compact_runs[index].glyph_indices) {
            ++failures;
        }
        if (normal_runs[index].glyph_indices.size() > 1) {
            CHECK(normal_runs[index].glyph_advances == compact_runs[index].glyph_advances);
            CHECK(normal_runs[index].glyph_offsets_x == compact_runs[index].glyph_offsets_x);
            found_english = true;
        }
    }
    CHECK(found_english);
    CHECK(compact->width < normal->width);
    CHECK(normal->width < 1000.0 && normal->width > 0.0);
}

void test_scale_and_cache_recompute_are_real_and_color_independent() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 256);
    const auto first = cache->layout_line(L"海岸 123", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(first != nullptr);
    const auto stats0 = cache->statistics();
    CHECK(stats0.line_layout_builds == 1);
    CHECK(stats0.cache_entries == 1);
    CHECK(!stats0.last_rebuild_reason.empty());

    const auto same = cache->layout_line(L"海岸 123", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(same != nullptr);
    CHECK(cache->statistics().line_layout_builds == 1);
    CHECK(cache->statistics().cache_hits == 1);
    CHECK(same->build_sequence == first->build_sequence);

    const auto color_only = cache->layout_line(
        L"海岸 123", {.font_size = 48.0, .spacing_percent = -40, .text_color = 0xFF00FF00u});
    CHECK(color_only != nullptr);
    CHECK(cache->statistics().line_layout_builds == 1);
    CHECK(cache->statistics().cache_hits == 2);
    CHECK(color_only->build_sequence == first->build_sequence);
    CHECK(color_only->width == first->width);
    CHECK(color_only->runs[0].glyph_indices == first->runs[0].glyph_indices);

    const auto larger = cache->layout_line(L"海岸 123", {.font_size = 96.0, .spacing_percent = -40});
    CHECK(larger != nullptr);
    const auto stats1 = cache->statistics();
    CHECK(stats1.line_layout_builds == 2);
    CHECK(stats1.last_rebuild_reason == "font_size");
    CHECK(larger->height > first->height * 1.8);
    CHECK(larger->width > first->width * 1.8);

    const auto back = cache->layout_line(L"海岸 123", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(back != nullptr);
    CHECK(cache->statistics().line_layout_builds == 2);
    CHECK(cache->statistics().cache_hits == 3);
    CHECK(back->build_sequence == first->build_sequence);

    const auto spacing_changed = cache->layout_line(L"海岸 123", {.font_size = 48.0, .spacing_percent = -50});
    CHECK(spacing_changed != nullptr);
    CHECK(cache->statistics().line_layout_builds == 3);
}

void test_cache_eviction_returns_the_new_layout_and_tracks_real_reason() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 2);
    const auto a = cache->layout_line(L"第一行", {.font_size = 48.0, .spacing_percent = -40});
    const auto b = cache->layout_line(L"第二行", {.font_size = 48.0, .spacing_percent = -40});
    const auto c = cache->layout_line(L"第三行", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(a && b && c);
    if (!a || !b || !c) {
        return;
    }
    CHECK(c->text == L"第三行");
    CHECK(c->width > 0.0 && c->runs.size() == 3);
    CHECK(a->text == L"第一行");
    CHECK(b->text == L"第二行");
    CHECK(cache->statistics().cache_entries == 2);
    CHECK(cache->statistics().line_layout_builds == 3);

    const auto second_same = cache->layout_line(L"第三行", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(second_same == c);
    CHECK(cache->statistics().cache_entries == 2);
    CHECK(cache->statistics().line_layout_builds == 3);

    const auto resized = cache->layout_line(L"第三行", {.font_size = 64.0, .spacing_percent = -40});
    CHECK(resized && resized->text == L"第三行");
    CHECK(resized != c);
    CHECK(resized->width > c->width);
    CHECK(cache->statistics().line_layout_builds == 4);
    CHECK(cache->statistics().cache_entries == 2);
    CHECK(cache->statistics().last_rebuild_reason == "font_size");
}

void test_rebuild_reason_follows_most_recent_request_after_cache_hit() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 8);
    const auto first = cache->layout_line(L"海岸", {.font_size = 48.0, .spacing_percent = -40});
    const auto other = cache->layout_line(L"Radio", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(first && other);
    if (!first || !other) {
        return;
    }
    const auto hit = cache->layout_line(L"海岸", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(hit == first);
    CHECK(cache->statistics().cache_hits == 1);
    const auto resized = cache->layout_line(L"海岸", {.font_size = 72.0, .spacing_percent = -40});
    CHECK(resized != nullptr);
    CHECK(cache->statistics().line_layout_builds == 3);
    CHECK(cache->statistics().last_rebuild_reason == "font_size");
}

void test_rebuild_reason_reports_the_changed_style_not_the_first_cached_variant() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 8);
    for (const auto& variant : {std::pair{48.0, -40}, std::pair{48.0, 0}, std::pair{96.0, -40}}) {
        const auto layout = cache->layout_line(
            L"海岸", {.font_size = variant.first, .spacing_percent = variant.second});
        CHECK(layout != nullptr);
    }
    CHECK(cache->statistics().line_layout_builds == 3);
    const auto spacing_only = cache->layout_line(
        L"海岸", {.font_size = 96.0, .spacing_percent = -50});
    CHECK(spacing_only != nullptr);
    CHECK(cache->statistics().line_layout_builds == 4);
    CHECK(cache->statistics().last_rebuild_reason == "spacing");

    const auto resized = cache->layout_line(
        L"海岸", {.font_size = 120.0, .spacing_percent = -50});
    CHECK(resized != nullptr);
    CHECK(cache->statistics().line_layout_builds == 5);
    CHECK(cache->statistics().last_rebuild_reason == "font_size");

    const auto new_content = cache->layout_line(
        L"山路", {.font_size = 48.0, .spacing_percent = -50});
    CHECK(new_content != nullptr);
    CHECK(cache->statistics().line_layout_builds == 6);
    CHECK(cache->statistics().last_rebuild_reason == "content");
}

void test_rebuild_reason_breaks_style_candidate_ties_by_most_recent_use() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 8);
    CHECK(cache->layout_line(L"海岸", {.font_size = 48.0, .spacing_percent = -50}) != nullptr);
    CHECK(cache->layout_line(L"海岸", {.font_size = 96.0, .spacing_percent = -40}) != nullptr);
    const auto tied = cache->layout_line(
        L"海岸", {.font_size = 96.0, .spacing_percent = -50});
    CHECK(tied != nullptr);
    // 48/-50 differs only in font size and 96/-40 differs only in spacing.
    // The most recently used relevant layout (96/-40) identifies spacing.
    CHECK(cache->statistics().last_rebuild_reason == "spacing");

    auto recent_cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 8);
    const auto normal = recent_cache->layout_line(
        L"海岸", {.font_size = 48.0, .spacing_percent = -50});
    CHECK(recent_cache->layout_line(
        L"海岸", {.font_size = 96.0, .spacing_percent = -40}) != nullptr);
    // A hit makes 48/-50 the most recently used tied candidate.
    CHECK(recent_cache->layout_line(
        L"海岸", {.font_size = 48.0, .spacing_percent = -50}) == normal);
    CHECK(recent_cache->layout_line(
        L"海岸", {.font_size = 96.0, .spacing_percent = -50}) != nullptr);
    CHECK(recent_cache->statistics().last_rebuild_reason == "font_size");
}

void test_single_entry_cache_eviction_returns_requested_text_and_size() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 1);
    const auto first = cache->layout_line(L"第一行", {.font_size = 48.0, .spacing_percent = -40});
    const auto second = cache->layout_line(L"第二行", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(first && second);
    if (!first || !second) {
        return;
    }
    CHECK(second != first);
    CHECK(second->text == L"第二行");
    CHECK(second->runs.size() == 3);
    CHECK(cache->statistics().cache_entries == 1);
    const auto missing_after_eviction = cache->layout_line(
        L"第一行", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(missing_after_eviction != nullptr);
    CHECK(missing_after_eviction != first);
    CHECK(cache->statistics().line_layout_builds == 3);
    const auto resized = cache->layout_line(
        L"第一行", {.font_size = 64.0, .spacing_percent = -40});
    CHECK(resized != nullptr);
    CHECK(resized->text == L"第一行");
    CHECK(resized->width > missing_after_eviction->width);
    CHECK(cache->statistics().last_rebuild_reason == "font_size");
    CHECK(cache->statistics().cache_entries == 1);
}

void test_zero_spacing_preserves_directwrite_glyph_offsets_and_advances() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto normal = cache->layout_line(
        L"海岸 123 English", {.font_size = 100.0, .spacing_percent = 0});
    CHECK(normal != nullptr);
    if (!normal) {
        return;
    }
    double pen = 0.0;
    int han_runs = 0;
    for (const auto& run : normal->runs) {
        CHECK(run.x == pen);
        CHECK(run.font_size == 100.0);
        double glyph_advances = 0.0;
        for (const double advance : run.glyph_advances) {
            glyph_advances += advance;
        }
        CHECK(std::abs(run.advance - glyph_advances) < 1e-6);
        if (run.glyph_indices.size() == 1 && !run.glyph_offsets_x.empty()) {
            ++han_runs;
            CHECK(run.glyph_offsets_x[0] == 0.0);
            CHECK(run.glyph_offsets_y[0] == 0.0);
        }
        pen += run.advance;
    }
    CHECK(han_runs == 2);
    CHECK(std::abs(normal->width - pen) < 1e-9);
}

void test_token_caches_reuse_shared_han_clusters_and_latin_segments() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto first = cache->layout_line(
        L"海风 sunset", {.font_size = 48.0, .spacing_percent = -40});
    const auto second = cache->layout_line(
        L"海山 sunset", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(first && second);
    if (!first || !second) {
        return;
    }
    const auto stats = cache->statistics();
    // 海 is shaped and compressed once and reused by the second line.
    // The shared Latin segment " sunset" is shaped once.
    CHECK(stats.shaping_token_builds == 4);
    CHECK(stats.compressed_han_builds == 3);
    CHECK(stats.line_layout_builds == 2);
    CHECK(stats.raw_cache_entries == 4);
    CHECK(stats.compressed_cache_entries == 3);

    const auto same = cache->layout_line(
        L"海风 sunset", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(same == first);
    CHECK(cache->statistics().cache_hits == 1);
    CHECK(cache->statistics().shaping_token_builds == 4);
    CHECK(cache->statistics().compressed_han_builds == 3);
}

void test_latin_vertical_ink_bounds_match_the_font_outline() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    // Independent fontTools outline measurement of demos/hud/Maple.ttf:
    // "English 123" has yMin=-240, yMax=757 at unitsPerEm=1000. The
    // outline sink uses screen coordinates (positive y points down).
    const auto english = cache->layout_line(
        L"English 123", {.font_size = 100.0, .spacing_percent = -40});
    CHECK(english != nullptr);
    if (!english) {
        return;
    }
    std::fprintf(stderr, "English 123 ink top=%.6f bottom=%.6f height=%.6f\n",
        english->top, english->bottom, english->height);
    CHECK(std::abs(english->top - (-75.7)) < 0.05);
    CHECK(std::abs(english->bottom - 24.0) < 0.05);
    CHECK(std::abs(english->height - 99.7) < 0.05);

    const auto sentence = cache->layout_line(
        L"Roll your window down. Let the sea breeze take you home.",
        {.font_size = 100.0, .spacing_percent = -40});
    CHECK(sentence != nullptr);
    if (sentence) {
        CHECK(std::abs(sentence->top - (-75.7)) < 0.05);
        CHECK(std::abs(sentence->bottom - 22.9) < 0.05);
        CHECK(std::abs(sentence->height - 98.6) < 0.05);
    }

    const auto han_only = cache->layout_line(
        L"海", {.font_size = 100.0, .spacing_percent = -40});
    CHECK(han_only != nullptr);
    if (han_only) {
        CHECK(std::abs(han_only->top - (-83.4)) < 0.05);
        CHECK(std::abs(han_only->bottom - 7.3) < 0.05);
    }
}

void test_stage_fit_centers_the_1920_by_1080_design_without_distorting_scale() {
    using leonidaradio::hud::fit_design_stage;

    // Reference viewports named in the feasibility handoff.
    for (const auto& [width, height] : {std::pair{1920.0, 1080.0},
                                        std::pair{2560.0, 1440.0},
                                        std::pair{3840.0, 2160.0}}) {
        const auto stage = fit_design_stage(width, height);
        CHECK(std::abs(stage.scale - width / 1920.0) < 1e-12);
        CHECK(stage.offset_x == 0.0);
        CHECK(stage.offset_y == 0.0);
    }

    // demos/hud/hud.js fitStage(): a 1400x860 viewport scales by 1400/1920
    // and centers the 787.5px tall stage, yielding a 36.25px vertical inset.
    const auto letterboxed = fit_design_stage(1400.0, 860.0);
    CHECK(std::abs(letterboxed.scale - 1400.0 / 1920.0) < 1e-12);
    CHECK(letterboxed.offset_x == 0.0);
    CHECK(letterboxed.offset_y == 36.0);
    // A centered 960 design-anchor lands at the viewport center in scale
    // space, then at a whole device pixel after the stage rounding.
    CHECK(std::abs(960.0 * letterboxed.scale + letterboxed.offset_x - 700.0) < 1e-9);
    // The Chinese baseline moves with the same stage offset: 934 * 1400/1920
    // + 36 = 717.0417 physical pixels.
    CHECK(std::abs(934.0 * letterboxed.scale + letterboxed.offset_y - 717.0416667) < 1e-5);

    // Portrait/tall narrow viewport is height-limited and gets a horizontal
    // letterbox. Width must never cause horizontal stretching.
    const auto narrow = fit_design_stage(700.0, 900.0);
    CHECK(std::abs(narrow.scale - 700.0 / 1920.0) < 1e-12);
    CHECK(std::abs(narrow.offset_y - (900.0 - 1080.0 * narrow.scale) / 2.0) <= 0.5);
    CHECK(narrow.offset_x == 0.0);

    // An arbitrary wide viewport is height-limited; the horizontal inset is
    // rounded to a physical device pixel, as in the browser demo.
    const auto wide = fit_design_stage(2100.0, 700.0);
    CHECK(std::abs(wide.scale - 700.0 / 1080.0) < 1e-12);
    CHECK(wide.offset_y == 0.0);
    CHECK(std::abs(wide.offset_x - std::round((2100.0 - 1920.0 * wide.scale) / 2.0)) < 1e-9);
    CHECK(wide.offset_x == 428.0);

    // Invalid/zero viewports are not displayable rather than producing NaN.
    const auto invalid = fit_design_stage(0.0, 1080.0);
    CHECK(invalid.scale == 0.0 && invalid.offset_x == 0.0 && invalid.offset_y == 0.0);
}

}  // namespace

int main() {
    test_han_spacing_changes_only_han_advance_and_keeps_absolute_geometry();
    test_mixed_line_keeps_english_word_internal_shaping();
    test_scale_and_cache_recompute_are_real_and_color_independent();
    test_cache_eviction_returns_the_new_layout_and_tracks_real_reason();
    test_rebuild_reason_follows_most_recent_request_after_cache_hit();
    test_rebuild_reason_reports_the_changed_style_not_the_first_cached_variant();
    test_rebuild_reason_breaks_style_candidate_ties_by_most_recent_use();
    test_single_entry_cache_eviction_returns_requested_text_and_size();
    test_zero_spacing_preserves_directwrite_glyph_offsets_and_advances();
    test_token_caches_reuse_shared_han_clusters_and_latin_segments();
    test_latin_vertical_ink_bounds_match_the_font_outline();
    test_stage_fit_centers_the_1920_by_1080_design_without_distorting_scale();
    if (failures != 0) {
        std::fprintf(stderr, "%d layout test checks failed\n", failures);
        return 1;
    }
    std::puts("HUD layout tests passed.");
    return 0;
}
