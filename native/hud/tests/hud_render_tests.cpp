#include "leonidaradio/hud/font.hpp"
#include "leonidaradio/hud/layout.hpp"
#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/hud/render.hpp"

#include <d2d1.h>
#include <dxgi.h>
#include <objbase.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>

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

std::filesystem::path output_dir() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".") / ".tmp" / "hud-native";
}

struct AlphaStats {
    std::uint64_t transparent = 0;
    std::uint64_t opaque = 0;
    std::uint64_t middle = 0;
    std::uint64_t premultiplied_violations = 0;
    std::uint32_t max_alpha = 0;
    std::uint32_t min_x = 0xFFFFFFFFu;
    std::uint32_t min_y = 0xFFFFFFFFu;
    std::uint32_t max_x = 0;
    std::uint32_t max_y = 0;
    std::uint64_t dark_pixels = 0;
};

AlphaStats analyze(const leonidaradio::hud::OffscreenFrame& frame) {
    AlphaStats stats;
    for (std::uint32_t y = 0; y < frame.height; ++y) {
        for (std::uint32_t x = 0; x < frame.width; ++x) {
            const std::uint8_t* pixel = &frame.premultiplied_bgra[y * frame.stride + x * 4];
            const std::uint32_t alpha = pixel[3];
            if (alpha == 0) {
                ++stats.transparent;
                CHECK(pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0);
                continue;
            }
            stats.min_x = std::min(stats.min_x, x);
            stats.min_y = std::min(stats.min_y, y);
            stats.max_x = std::max(stats.max_x, x);
            stats.max_y = std::max(stats.max_y, y);
            stats.max_alpha = std::max(stats.max_alpha, alpha);
            if (alpha == 255) {
                ++stats.opaque;
            } else {
                ++stats.middle;
            }
            if (pixel[2] < alpha / 4) {
                ++stats.dark_pixels;
            }
            if (pixel[0] > alpha || pixel[1] > alpha || pixel[2] > alpha) {
                ++stats.premultiplied_violations;
            }
        }
    }
    return stats;
}

std::uint8_t alpha_at(const leonidaradio::hud::OffscreenFrame& frame, std::uint32_t x, std::uint32_t y) {
    if (x >= frame.width || y >= frame.height) {
        return 0;
    }
    return frame.premultiplied_bgra[static_cast<std::size_t>(y) * frame.stride + x * 4 + 3];
}

std::uint64_t max_alpha_in_ring(
    const leonidaradio::hud::OffscreenFrame& frame,
    std::uint32_t cx, std::uint32_t cy, double inner_radius, double outer_radius) {
    std::uint64_t found = 0;
    for (std::uint32_t y = 0; y < frame.height; ++y) {
        for (std::uint32_t x = 0; x < frame.width; ++x) {
            const double dx = static_cast<double>(x) - cx;
            const double dy = static_cast<double>(y) - cy;
            const double distance = std::sqrt(dx * dx + dy * dy);
            if (distance >= inner_radius && distance <= outer_radius) {
                found = std::max<std::uint64_t>(found, alpha_at(frame, x, y));
            }
        }
    }
    return found;
}

void test_offscreen_real_pixels_are_transparent_premultiplied_and_cache_stable() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 256);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto layout = cache->layout_line(
        L"海岸公路 · Sunset FM 123",
        {.font_size = 96.0, .spacing_percent = -40});
    CHECK(layout != nullptr);
    if (!layout) {
        return;
    }
    const auto first = renderer->render_offscreen(
        *font, *layout, 1800, 220, 48.0, 150.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "fixed-line.pbgra.png");
    const auto second = renderer->render_offscreen(
        *font, *layout, 1800, 220, 48.0, 150.0, 0xFFFFFEF5u, 1.0);
    CHECK(first.premultiplied_bgra.size() == static_cast<std::size_t>(first.stride) * first.height);
    CHECK(first.premultiplied_bgra == second.premultiplied_bgra);
    CHECK(cache->statistics().line_layout_builds == 1);
    CHECK(cache->statistics().cache_hits == 0);
    const AlphaStats stats = analyze(first);
    std::fprintf(stderr,
        "layout width=%.3f height=%.3f top=%.3f bottom=%.3f runs=%zu\n",
        layout->width, layout->height, layout->top, layout->bottom, layout->runs.size());
    for (const auto& run : layout->runs) {
        double advances = 0.0;
        for (double advance : run.glyph_advances) {
            advances += advance;
        }
        std::fprintf(stderr,
            "run x=%.3f y=%.3f advance=%.3f em=%.3f glyphs=%zu sum_adv=%.3f\n",
            run.x, run.y, run.advance, run.font_size, run.glyph_indices.size(), advances);
    }
    CHECK(stats.transparent > 300000);
    CHECK(stats.middle > 1000);
    CHECK(stats.opaque > 1000);
    CHECK(stats.premultiplied_violations == 0);
    CHECK(stats.max_alpha >= 240 && stats.max_alpha <= 255);
    CHECK(stats.min_x >= 30 && stats.min_x < 100);
    CHECK(stats.max_x > 1200 && stats.max_x < 1780);
    CHECK(stats.min_y > 30 && stats.max_y < 210);
    CHECK(std::filesystem::exists(output_dir() / "fixed-line.pbgra.png"));
    CHECK(std::filesystem::file_size(output_dir() / "fixed-line.pbgra.png") > 2000);

    const auto color_only = renderer->render_offscreen(
        *font, *layout, 1800, 220, 48.0, 150.0, 0xFF2FE8C8u, 1.0);
    CHECK(cache->statistics().line_layout_builds == 1);
    CHECK(color_only.premultiplied_bgra != first.premultiplied_bgra);
    CHECK(analyze(color_only).middle > 1000);
}

void test_glyph_runs_have_a_light_shadow_and_can_disable_it() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto layout = cache->layout_line(
        L"海风 Shaping", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(layout != nullptr);
    if (!layout) {
        return;
    }
    const auto shadowed = renderer->render_offscreen(
        *font, *layout, 760, 180, 40.0, 90.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "shadow.pbgra.png");
    const auto plain = renderer->render_offscreen(
        *font, *layout, 760, 180, 40.0, 90.0, 0xFFFFFEF5u, 1.0, {},
        leonidaradio::hud::TextShadowStyle{.enabled = false});
    CHECK(shadowed.premultiplied_bgra != plain.premultiplied_bgra);
    CHECK(shadowed.premultiplied_bgra.size() == plain.premultiplied_bgra.size());
    const auto shadow_stats = analyze(shadowed);
    const auto plain_stats = analyze(plain);
    CHECK(shadow_stats.transparent < plain_stats.transparent);
    CHECK(shadow_stats.premultiplied_violations == 0);
    CHECK(plain_stats.premultiplied_violations == 0);
    CHECK(shadow_stats.max_alpha >= 240 && shadow_stats.max_alpha <= 255);
}

void test_shadow_follows_the_hud_design_stage_scale() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto layout = cache->layout_line(
        L"海岸 Shaping", {.font_size = 96.0, .spacing_percent = -40});
    CHECK(layout != nullptr);
    if (!layout) {
        return;
    }
    // Check first that the public style rejects the old unscaled kernel when
    // the glyph itself stays at its 4K size.
    auto layout_at_4k = cache->layout_line(
        L"海岸 Shaping", {.font_size = 192.0, .spacing_percent = -40});
    CHECK(layout_at_4k != nullptr);
    if (!layout_at_4k) {
        return;
    }
    leonidaradio::hud::TextShadowStyle unscaled;
    auto scaled = unscaled;
    scaled.design_scale = 2.0;
    const auto at_1080 = renderer->render_offscreen(
        *font, *layout, 1200, 520, 40.0, 160.0, 0xFFFFFEF5u, 1.0, {}, unscaled);
    const auto at_4k_unscaled_shadow = renderer->render_offscreen(
        *font, *layout_at_4k, 1200, 520, 40.0, 160.0, 0xFFFFFEF5u, 1.0, {}, unscaled);
    const auto at_4k = renderer->render_offscreen(
        *font, *layout_at_4k, 1200, 520, 40.0, 160.0, 0xFFFFFEF5u, 1.0, {}, scaled);
    CHECK(at_1080.premultiplied_bgra.size() == at_4k.premultiplied_bgra.size());
    CHECK(at_4k.premultiplied_bgra != at_4k_unscaled_shadow.premultiplied_bgra);
    const auto small_shadow = analyze(at_1080);
    const auto unscaled_shadow = analyze(at_4k_unscaled_shadow);
    const auto large_shadow = analyze(at_4k);
    CHECK(large_shadow.transparent < small_shadow.transparent);
    CHECK(large_shadow.max_y > small_shadow.max_y);
    // An unscaled shadow grows much less around doubled glyphs than around
    // the 1080 design glyphs. A design-scaled shadow grows proportionally.
    const std::int64_t small_extent = static_cast<std::int64_t>(small_shadow.max_y) - small_shadow.min_y;
    const std::int64_t unscaled_extent = static_cast<std::int64_t>(unscaled_shadow.max_y) - unscaled_shadow.min_y;
    const std::int64_t large_extent = static_cast<std::int64_t>(large_shadow.max_y) - large_shadow.min_y;
    std::fprintf(stderr, "shadow extents: 1080=%lld 4k-unscaled=%lld 4k-scaled=%lld\n",
        static_cast<long long>(small_extent), static_cast<long long>(unscaled_extent),
        static_cast<long long>(large_extent));
    CHECK(large_extent > unscaled_extent + 4);
}

void test_bottom_radio_has_two_shadow_layers_and_a_local_radial_backdrop() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto layout = cache->layout_line(
        L"把车窗摇下来吧", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(layout != nullptr);
    if (!layout) {
        return;
    }
    leonidaradio::hud::TextShadowStyle single;
    leonidaradio::hud::TextShadowStyle radio = single;
    radio.second_enabled = true;
    radio.second_color = 0x99000000u;
    const auto narrow = renderer->render_offscreen(
        *font, *layout, 760, 240, 80.0, 160.0, 0xFFFFFEF5u, 1.0, {}, single);
    const auto dual = renderer->render_offscreen(
        *font, *layout, 760, 240, 80.0, 160.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "radio-shadow.pbgra.png", radio);
    CHECK(single.enabled && !single.second_enabled);
    CHECK(dual.premultiplied_bgra != narrow.premultiplied_bgra);
    const auto single_stats = analyze(narrow);
    const auto dual_stats = analyze(dual);
    CHECK(dual_stats.transparent < single_stats.transparent);
    CHECK(single_stats.premultiplied_violations == 0);
    CHECK(dual_stats.premultiplied_violations == 0);
    CHECK(dual_stats.max_alpha >= 240 && dual_stats.max_alpha <= 255);
    // A 15px CSS blur (sigma 7.5) places visible soft black around the glyphs
    // well outside the offset shadow about the first glyph run.
    const std::uint32_t cx = static_cast<std::uint32_t>(80.0 + layout->runs.front().x + 22.0);
    const std::uint32_t cy = 160u - 20u;
    const std::uint64_t single_far = max_alpha_in_ring(narrow, cx, cy, 30.0, 64.0);
    const std::uint64_t dual_far = max_alpha_in_ring(dual, cx, cy, 30.0, 64.0);
    const std::uint64_t single_near = max_alpha_in_ring(narrow, cx, cy, 0.0, 20.0);
    const std::uint64_t dual_near = max_alpha_in_ring(dual, cx, cy, 0.0, 20.0);
    std::fprintf(stderr, "radio shadow alpha: near=%llu/%llu far=%llu/%llu dark=%llu/%llu\n",
        static_cast<unsigned long long>(single_near), static_cast<unsigned long long>(dual_near),
        static_cast<unsigned long long>(single_far), static_cast<unsigned long long>(dual_far),
        static_cast<unsigned long long>(single_stats.dark_pixels),
        static_cast<unsigned long long>(dual_stats.dark_pixels));
    CHECK(dual_stats.dark_pixels > single_stats.dark_pixels + 2000u);
    CHECK(dual_stats.dark_pixels > single_stats.dark_pixels * 17u / 10u);
    CHECK(dual_stats.min_y + 4u < single_stats.min_y);
    CHECK(dual_stats.max_y > single_stats.max_y + 4u);
    CHECK(dual_near >= single_near);

    // The Demo radio caption paints a dark radial ellipse inside its padding
    // box; surrounding pixels stay transparent for the actual host beneath.
    const leonidaradio::hud::RadioCaptionBackdrop backdrop{180.0, 60.0, 580.0, 180.0};
    const auto blank = cache->layout_line(L" ", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(blank != nullptr);
    if (!blank) {
        return;
    }
    const auto shadow_only = renderer->render_offscreen(
        *font, *blank, 580, 180, 130.0, 112.0, 0xFFFFFEF5u, 1.0, {}, radio);
    const auto with_backdrop = renderer->render_offscreen(
        *font, *blank, 580, 180, 130.0, 112.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "radio-caption.pbgra.png", radio, backdrop);
    CHECK(with_backdrop.premultiplied_bgra != shadow_only.premultiplied_bgra);
    CHECK(analyze(with_backdrop).premultiplied_violations == 0);
    CHECK(alpha_at(with_backdrop, 380, 120) >= 175u);
    CHECK(alpha_at(with_backdrop, 380, 120) <= 183u);
    CHECK(alpha_at(with_backdrop, 180, 120) > alpha_at(shadow_only, 180, 120));
    CHECK(alpha_at(with_backdrop, 579, 120) > alpha_at(shadow_only, 579, 120));
    CHECK(alpha_at(with_backdrop, 179, 120) == 0u);
    CHECK(alpha_at(with_backdrop, 380, 59) == 0u);
    CHECK(alpha_at(with_backdrop, 380, 180) == 0u);
    CHECK(alpha_at(with_backdrop, 0, 0) == 0u);
    // 48% of the farthest-corner x radius (~282.84px) is about 135.8px.
    // Sampling the middle row avoids glyphs and isolates the gradient itself.
    const auto middle = [&](std::uint32_t column) { return alpha_at(with_backdrop, column, 120); };
    CHECK(middle(380) >= 175u);
    CHECK(middle(380 - 30) > middle(380 - 100));
    CHECK(middle(380 - 100) > middle(380 - 140));
    CHECK(middle(380 - 140) > middle(380 - 170));
    CHECK(middle(380 - 170) > middle(380 - 195));
    CHECK(alpha_at(with_backdrop, 380, 70) > shadow_only.premultiplied_bgra[0]);
    CHECK(alpha_at(with_backdrop, 240, 120) >= 5u);
}

void test_second_shadow_layer_follows_the_hud_design_stage_scale() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto compact = cache->layout_line(
        L"把车窗摇下来吧", {.font_size = 60.0, .spacing_percent = -40});
    const auto expanded = cache->layout_line(
        L"把车窗摇下来吧", {.font_size = 80.0, .spacing_percent = -40});
    CHECK(compact && expanded);
    if (!compact || !expanded) {
        return;
    }
    leonidaradio::hud::TextShadowStyle one_and_a_half;
    one_and_a_half.design_scale = 1.5;
    one_and_a_half.second_enabled = true;
    auto doubled = one_and_a_half;
    doubled.design_scale = 2.0;
    const auto at_1080 = renderer->render_offscreen(
        *font, *compact, 960, 360, 320.0, 230.0, 0xFFFFFEF5u, 1.0, {}, one_and_a_half);
    const auto at_4k_unscaled = renderer->render_offscreen(
        *font, *expanded, 960, 360, 320.0, 230.0, 0xFFFFFEF5u, 1.0, {}, one_and_a_half);
    const auto at_4k = renderer->render_offscreen(
        *font, *expanded, 960, 360, 320.0, 230.0, 0xFFFFFEF5u, 1.0, {}, doubled);
    CHECK(at_1080.premultiplied_bgra.size() == at_4k.premultiplied_bgra.size());
    CHECK(at_4k.premultiplied_bgra != at_4k_unscaled.premultiplied_bgra);
    const auto small_stats = analyze(at_1080);
    const auto unscaled_stats = analyze(at_4k_unscaled);
    const auto large_stats = analyze(at_4k);
    CHECK(large_stats.transparent < small_stats.transparent);
    CHECK(large_stats.transparent < unscaled_stats.transparent);
    CHECK(large_stats.min_y < unscaled_stats.min_y);
    CHECK(large_stats.min_x <= unscaled_stats.min_x);
    CHECK(small_stats.premultiplied_violations == 0 && large_stats.premultiplied_violations == 0);
}

void test_rejected_shadow_properties_fall_back_to_readable_plain_text() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto layout = cache->layout_line(
        L"海岸 Shaping", {.font_size = 48.0, .spacing_percent = -40});
    CHECK(layout != nullptr);
    if (!layout) {
        return;
    }
    leonidaradio::hud::TextShadowStyle rejected;
    rejected.blur_sigma = std::numeric_limits<double>::infinity();
    const auto fallback = renderer->render_offscreen(
        *font, *layout, 760, 180, 40.0, 90.0, 0xFFFFFEF5u, 1.0, {}, rejected);
    const auto plain = renderer->render_offscreen(
        *font, *layout, 760, 180, 40.0, 90.0, 0xFFFFFEF5u, 1.0, {},
        leonidaradio::hud::TextShadowStyle{.enabled = false});
    CHECK(fallback.premultiplied_bgra.size() == plain.premultiplied_bgra.size());
    CHECK(plain.premultiplied_bgra.size() == static_cast<std::size_t>(plain.stride) * plain.height);
    int max_delta = 0;
    for (std::size_t i = 0; i < plain.premultiplied_bgra.size(); ++i) {
        const int delta = static_cast<int>(fallback.premultiplied_bgra[i]) -
                          static_cast<int>(plain.premultiplied_bgra[i]);
        max_delta = std::max(max_delta, std::abs(delta));
    }
    // Separate real WARP rasterizations can differ by one 8-bit coverage
    // step. The readable fallback still has full glyph coverage and no shadow.
    CHECK(max_delta <= 1);
    CHECK(analyze(fallback).opaque == analyze(plain).opaque);
    CHECK(analyze(fallback).opaque > 1000);
}

void test_end_draw_device_loss_preserves_target_lost_outcome() {
    using leonidaradio::hud::RenderOutcome;
    using leonidaradio::hud::render_outcome_from_end_draw;
    CHECK(render_outcome_from_end_draw(S_OK, true) == RenderOutcome::ok);
    CHECK(render_outcome_from_end_draw(S_OK, false) == RenderOutcome::failed);
    CHECK(render_outcome_from_end_draw(E_FAIL, true) == RenderOutcome::failed);
    for (const HRESULT lost : {D2DERR_RECREATE_TARGET,
                               DXGI_ERROR_DEVICE_REMOVED,
                               DXGI_ERROR_DEVICE_RESET,
                               DXGI_ERROR_DEVICE_HUNG}) {
        CHECK(render_outcome_from_end_draw(lost, true) == RenderOutcome::target_lost);
        CHECK(render_outcome_from_end_draw(lost, false) == RenderOutcome::target_lost);
    }
}

void test_font_size_and_spacing_change_the_native_pixels() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 256);
    auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto small_layout = cache->layout_line(L"海岸公路", {.font_size = 32.0, .spacing_percent = -40});
    const auto large_layout = cache->layout_line(L"海岸公路", {.font_size = 64.0, .spacing_percent = -40});
    const auto normal = cache->layout_line(L"海岸公路", {.font_size = 64.0, .spacing_percent = 0});
    const auto tight = cache->layout_line(L"海岸公路", {.font_size = 64.0, .spacing_percent = -50});
    CHECK(small_layout && large_layout && normal && tight);
    if (!small_layout || !large_layout || !normal || !tight) {
        return;
    }
    const auto small_pixels = renderer->render_offscreen(
        *font, *small_layout, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "size-48.pbgra.png");
    const auto large_pixels = renderer->render_offscreen(
        *font, *large_layout, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "size-96.pbgra.png");
    CHECK(small_pixels.premultiplied_bgra != large_pixels.premultiplied_bgra);
    const auto small_box = analyze(small_pixels);
    const auto large_box = analyze(large_pixels);
    CHECK(large_box.max_x - large_box.min_x > (small_box.max_x - small_box.min_x) * 1.7);
    CHECK(large_box.max_y - large_box.min_y > (small_box.max_y - small_box.min_y) * 1.7);
    CHECK(cache->statistics().line_layout_builds == 4);
    const auto normal_pixels = renderer->render_offscreen(
        *font, *normal, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "spacing-0.pbgra.png");
    const auto tight_pixels = renderer->render_offscreen(
        *font, *tight, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0,
        output_dir() / "spacing-50.pbgra.png");
    CHECK(normal_pixels.premultiplied_bgra != tight_pixels.premultiplied_bgra);
    const auto normal_box = analyze(normal_pixels);
    const auto tight_box = analyze(tight_pixels);
    CHECK(tight_box.max_x - tight_box.min_x < normal_box.max_x - normal_box.min_x);
    // The shadow blur expands the ink box beyond the glyph outline. Compare
    // the actual top rows using no shadow to isolate glyph geometry.
    const auto normal_plain = renderer->render_offscreen(
        *font, *normal, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0, {},
        leonidaradio::hud::TextShadowStyle{.enabled = false});
    const auto tight_plain = renderer->render_offscreen(
        *font, *tight, 800, 220, 40.0, 150.0, 0xFFFFFEF5u, 1.0, {},
        leonidaradio::hud::TextShadowStyle{.enabled = false});
    const auto normal_plain_box = analyze(normal_plain);
    const auto tight_plain_box = analyze(tight_plain);
    CHECK(tight_plain_box.max_y - tight_plain_box.min_y == normal_plain_box.max_y - normal_plain_box.min_y);
}

leonidaradio::hud::HudScene radio_sample(
    const std::filesystem::path& font_path,
    std::vector<leonidaradio::hud::HudLineSpec> lines) {
    leonidaradio::hud::HudScene scene;
    scene.font_path = font_path.wstring();
    scene.style = leonidaradio::hud::HudSceneStyle::radio_caption;
    scene.lines = std::move(lines);
    return scene;
}

void test_radio_caption_scene_paints_the_demo_caption_box_through_the_normal_entry() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    const auto font_file = std::filesystem::path(root != nullptr ? root : ".") /
                           "demos" / "hud" / "Maple.ttf";
    const auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    const auto scene = radio_sample(font_file, {
        {.text = L"把车窗摇下来吧，让海风陪你走完这一段。",
         .design_font_size = 25.0,
         // Demo 1080p: caption top 867.25 + padding 15 + speaker 16 +
         // margin 11 + half-leading 2.875 + Maple ascent 25.5.
         .design_baseline_y = 937.625,
         .color = 0xFFFFFEF5u,
         .opacity = 1.0},
    });
    const auto frame = renderer->render_scene_offscreen(
        *cache, scene, 1920, 1080, output_dir() / "radio-scene.pbgra.png");
    CHECK(!frame.premultiplied_bgra.empty());
    CHECK(analyze(frame).premultiplied_violations == 0);
    // Demo measurement at 1920x1080: .radio-caption spans x 658.844..1261.141
    // and y 867.250..969.000 (602.297 by 101.750).
    std::uint32_t min_x = 1920, max_x = 0, min_y = 1080, max_y = 0;
    for (std::uint32_t y = 0; y < 1080; ++y) {
        for (std::uint32_t x = 0; x < 1920; ++x) {
            if (alpha_at(frame, x, y) == 0) {
                continue;
            }
            min_x = std::min(min_x, x);
            max_x = std::max(max_x, x);
            min_y = std::min(min_y, y);
            max_y = std::max(max_y, y);
        }
    }
    std::fprintf(stderr, "radio scene alpha bounds: x=%u..%u y=%u..%u\n",
        min_x, max_x, min_y, max_y);
    CHECK(min_y >= 866u && min_y <= 868u);
    CHECK(max_y >= 968u && max_y <= 970u);
    // Native outlines are ~1.5% narrower than Chrome's measured Han spans;
    // the Demo box is 602.297px wide, so allow that font-engine difference.
    CHECK(min_x >= 662u && min_x <= 666u);
    CHECK(max_x >= 1253u && max_x <= 1258u);
}

void test_radio_caption_second_line_shadows_keep_their_own_opacity() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    const auto font_file = std::filesystem::path(
        std::getenv("LEONIDARADIO_SOURCE_DIR") != nullptr
            ? std::getenv("LEONIDARADIO_SOURCE_DIR") : ".") /
        "demos" / "hud" / "Maple.ttf";
    const auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    auto scene = radio_sample(font_file, {
        {.text = L"海", .design_font_size = 25.0, .design_baseline_y = 904.734,
         .color = 0xFFFFFEF5u, .opacity = 1.0},
        {.text = L"Roll your window down. Let the sea breeze take you home.",
         .design_font_size = 18.0, .design_baseline_y = 940.539,
         .color = 0xFFE8E7DFu, .opacity = 0.78},
    });
    const auto visible = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    CHECK(!visible.premultiplied_bgra.empty());
    scene.lines[1].color = 0x00000000u;
    const auto translucent_mask = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    scene.lines[1].opacity = 1.0;
    const auto opaque_mask = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    CHECK(visible.premultiplied_bgra.size() == opaque_mask.premultiplied_bgra.size());
    CHECK(translucent_mask.premultiplied_bgra.size() == opaque_mask.premultiplied_bgra.size());
    int max_delta = 0;
    std::uint64_t differing_pixels = 0;
    std::uint64_t shadow_only_pixels = 0;
    for (std::size_t index = 0; index < opaque_mask.premultiplied_bgra.size(); index += 4) {
        const bool differs = std::abs(
            static_cast<int>(translucent_mask.premultiplied_bgra[index + 3]) -
            static_cast<int>(opaque_mask.premultiplied_bgra[index + 3])) > 0;
        if (differs) {
            ++differing_pixels;
        }
        for (std::size_t channel = 0; channel < 4; ++channel) {
            max_delta = std::max(max_delta, std::abs(
                static_cast<int>(translucent_mask.premultiplied_bgra[index + channel]) -
                static_cast<int>(opaque_mask.premultiplied_bgra[index + channel])));
        }
        const std::uint32_t y = static_cast<std::uint32_t>(index / 4) / 1920u;
        if (y > 945u && opaque_mask.premultiplied_bgra[index + 3] != 0) {
            ++shadow_only_pixels;
        }
    }
    std::fprintf(stderr,
        "second-line opacity: shadow pixels below baseline=%llu translucent-vs-opaque differing=%llu max_delta=%d\n",
        static_cast<unsigned long long>(shadow_only_pixels),
        static_cast<unsigned long long>(differing_pixels), max_delta);
    CHECK(shadow_only_pixels > 100u);
    CHECK(visible.premultiplied_bgra != translucent_mask.premultiplied_bgra);
    CHECK(max_delta <= 1);
}

void test_standard_scene_fades_text_and_shadow_together() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    const auto font_file = std::filesystem::path(root != nullptr ? root : ".") /
                           "demos" / "hud" / "Maple.ttf";
    const auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    leonidaradio::hud::HudScene scene;
    scene.font_path = font_file.wstring();
    scene.style = leonidaradio::hud::HudSceneStyle::standard;
    scene.lines = {
        {.text = L"让海风陪你走完这一段",
         .design_font_size = 25.0,
         .design_baseline_y = 904.0,
         .color = 0xFFFFFEF5u,
         .opacity = 1.0},
    };
    const auto opaque = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    CHECK(!opaque.premultiplied_bgra.empty());
    const auto opaque_stats = analyze(opaque);
    CHECK(opaque_stats.premultiplied_violations == 0);
    CHECK(opaque_stats.max_alpha >= 240u);
    CHECK(opaque_stats.max_y > 900u);

    scene.lines[0].opacity = 0.31;
    const auto translucent = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    CHECK(translucent.premultiplied_bgra.size() == opaque.premultiplied_bgra.size());
    const auto translucent_stats = analyze(translucent);
    CHECK(translucent_stats.premultiplied_violations == 0);
    CHECK(translucent_stats.max_alpha > 40u);
    CHECK(translucent_stats.max_alpha < 120u);
    std::uint32_t max_alpha_ratio = 0;
    for (std::size_t index = 0; index < opaque.premultiplied_bgra.size(); index += 4) {
        const std::uint32_t opaque_pixel_alpha = opaque.premultiplied_bgra[index + 3];
        const std::uint32_t translucent_pixel_alpha = translucent.premultiplied_bgra[index + 3];
        CHECK(translucent_pixel_alpha <= opaque_pixel_alpha);
        if (opaque_pixel_alpha >= 100u) {
            max_alpha_ratio = std::max(
                max_alpha_ratio,
                (translucent_pixel_alpha * 100u + opaque_pixel_alpha - 1u) /
                    opaque_pixel_alpha);
        }
    }
    std::fprintf(stderr,
        "standard fade: opaque max_alpha=%u translucent max_alpha=%u max_alpha_ratio=%u%%\n",
        opaque_stats.max_alpha, translucent_stats.max_alpha, max_alpha_ratio);
    CHECK(max_alpha_ratio <= 40u);

    scene.lines[0].opacity = 0.0;
    const auto invisible = renderer->render_scene_offscreen(*cache, scene, 1920, 1080);
    std::uint64_t visible_pixels = 0;
    for (std::size_t index = 3; index < invisible.premultiplied_bgra.size(); index += 4) {
        if (invisible.premultiplied_bgra[index] != 0) {
            ++visible_pixels;
        }
    }
    CHECK(visible_pixels == 0u);
}

void test_right_aligned_scene_line_keeps_text_inside_the_right_margin() {
    auto font = load_font();
    CHECK(font != nullptr);
    if (!font) {
        return;
    }
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    const auto font_file = std::filesystem::path(root != nullptr ? root : ".") /
                           "demos" / "hud" / "Maple.ttf";
    const auto cache = std::make_unique<leonidaradio::hud::TextLayoutCache>(*font, 16);
    const auto renderer = std::make_unique<leonidaradio::hud::NativeTextRenderer>();
    leonidaradio::hud::HudScene scene;
    scene.font_path = font_file.wstring();
    scene.style = leonidaradio::hud::HudSceneStyle::standard;
    scene.lines = {
        {.text = L"诊断候选 · Love On Your Side — THE THOMPSON TWINS · t=138.31s / 191.53s",
         .design_font_size = 16.0,
         .design_center_x = 1880.0,
         .design_baseline_y = 862.0,
         .color = 0xFFD8E7FFu,
         .opacity = 0.88,
         .design_horizontal_alignment =
             leonidaradio::hud::HudLineSpec::HorizontalAlignment::right},
        {.text = L"让海风陪你走完这一段，直到下一首歌在电台响起。",
         .design_font_size = 25.0,
         .design_center_x = 1880.0,
         .design_baseline_y = 898.0,
         .color = 0xFFFFFEF5u,
         .opacity = 1.0,
         .design_horizontal_alignment =
             leonidaradio::hud::HudLineSpec::HorizontalAlignment::right},
    };
    const auto frame = renderer->render_scene_offscreen(
        *cache, scene, 1920, 1080, output_dir() / "right-aligned-caption.pbgra.png");
    CHECK(!frame.premultiplied_bgra.empty());
    std::uint32_t min_x = 1920, max_x = 0;
    for (std::uint32_t y = 840; y < 960; ++y) {
        for (std::uint32_t x = 0; x < 1920; ++x) {
            if (alpha_at(frame, x, y) == 0) {
                continue;
            }
            min_x = std::min(min_x, x);
            max_x = std::max(max_x, x);
        }
    }
    std::fprintf(stderr, "right aligned alpha bounds: x=%u..%u\n", min_x, max_x);
    CHECK(min_x >= 40u);
    CHECK(max_x >= 1830u && max_x <= 1890u);
}

}  // namespace

int main() {
    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com_result)) {
        std::fprintf(stderr, "COM initialization failed: 0x%08lX\n", com_result);
        return 1;
    }
    std::error_code ignored;
    std::filesystem::create_directories(output_dir(), ignored);
    test_offscreen_real_pixels_are_transparent_premultiplied_and_cache_stable();
    test_glyph_runs_have_a_light_shadow_and_can_disable_it();
    test_shadow_follows_the_hud_design_stage_scale();
    test_bottom_radio_has_two_shadow_layers_and_a_local_radial_backdrop();
    test_second_shadow_layer_follows_the_hud_design_stage_scale();
    test_rejected_shadow_properties_fall_back_to_readable_plain_text();
    test_end_draw_device_loss_preserves_target_lost_outcome();
    test_font_size_and_spacing_change_the_native_pixels();
    test_radio_caption_scene_paints_the_demo_caption_box_through_the_normal_entry();
    test_radio_caption_second_line_shadows_keep_their_own_opacity();
    test_standard_scene_fades_text_and_shadow_together();
    test_right_aligned_scene_line_keeps_text_inside_the_right_margin();
    CoUninitialize();
    if (failures != 0) {
        std::fprintf(stderr, "%d render test checks failed\n", failures);
        return 1;
    }
    std::puts("HUD render tests passed.");
    return 0;
}
