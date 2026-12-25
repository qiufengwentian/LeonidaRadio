#include "leonidaradio/settings/detail/runtime_control.hpp"

#include "leonidaradio/hud/render.hpp"

#include <windows.h>
#include <windowsx.h>

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace leonidaradio::settings::detail {

using Microsoft::WRL::ComPtr;
using namespace leonidaradio::hud;

struct UiResources {
    std::unique_ptr<TextLayoutCache> ui_layouts;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1HwndRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
};

void UiResourcesDeleter::operator()(void* pointer) const noexcept {
    delete static_cast<UiResources*>(pointer);
}

UiResources* ui_resources(SettingsControl& control) noexcept {
    return static_cast<UiResources*>(control.ui.get());
}

const UiResources* ui_resources(const SettingsControl& control) noexcept {
    return static_cast<const UiResources*>(control.ui.get());
}

namespace {

constexpr UINT kHotkeyModifiers = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
constexpr UINT kHotkeyVirtualKey = '0';
constexpr double kPanelX = 64.0;
constexpr double kPanelY = 43.0;
constexpr double kPanelWidth = 748.0;
constexpr double kPanelHeight = 614.0;
constexpr double kContentX = kPanelX + 176.0;
constexpr double kContentWidth = kPanelX + kPanelWidth - 24.0 - kContentX;

D2D1_COLOR_F to_color(std::uint32_t bgra, double alpha = 1.0) noexcept {
    const double a = static_cast<double>((bgra >> 24) & 0xFFu) / 255.0 * alpha;
    return D2D1::ColorF(
        static_cast<float>((bgra >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((bgra >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(bgra & 0xFFu) / 255.0f,
        static_cast<float>(a));
}

const wchar_t* nav_label(UiLanguage language, SettingsPage page) noexcept {
    static constexpr const wchar_t* chinese[6] = {
        L"外观与字体", L"字幕与行人", L"歌词设置", L"战术板", L"资源管理", L"运行诊断"};
    static constexpr const wchar_t* english[6] = {
        L"Appearance", L"Captions & NPCs", L"Lyrics", L"Tactical board", L"Resources", L"Diagnostics"};
    return language == UiLanguage::english
        ? english[static_cast<std::size_t>(page)]
        : chinese[static_cast<std::size_t>(page)];
}

const wchar_t* page_description(UiLanguage language, SettingsPage page) noexcept {
    static constexpr const wchar_t* chinese[6] = {
        L"调整界面与文字，效果即时同步至画面。",
        L"分别设置歌词、底部字幕和行人对话的呈现方式。",
        L"调整右侧歌词高亮与进度显示，即时同步至画面。",
        L"调整画面中的警频战术板与材质。",
        L"资源管理由后续设置票接入。",
        L"运行诊断由后续设置票接入。"};
    static constexpr const wchar_t* english[6] = {
        L"Tune the interface and typography. Changes appear live.",
        L"Choose how lyrics and bottom captions appear.",
        L"Adjust lyric highlights and progress display live.",
        L"Adjust the police dispatch board and its material.",
        L"Resource management is provided by its own settings ticket.",
        L"Runtime diagnostics are provided by their own settings ticket."};
    return language == UiLanguage::english
        ? english[static_cast<std::size_t>(page)]
        : chinese[static_cast<std::size_t>(page)];
}

const wchar_t* caption_label(UiLanguage language, CaptionMode mode) noexcept {
    if (language == UiLanguage::english) {
        if (mode == CaptionMode::bilingual) return L"Bilingual";
        if (mode == CaptionMode::original) return L"Original";
        return L"Translation";
    }
    if (mode == CaptionMode::bilingual) return L"双语";
    if (mode == CaptionMode::original) return L"原文";
    return L"译文";
}

const wchar_t* order_label(UiLanguage language, BilingualOrder order) noexcept {
    if (language == UiLanguage::english) {
        return order == BilingualOrder::translation_first
            ? L"Translation on top"
            : L"Original on top";
    }
    return order == BilingualOrder::translation_first ? L"译文在上" : L"原文在上";
}

const wchar_t* language_label(UiLanguage language) noexcept {
    if (language == UiLanguage::english) return L"English";
    if (language == UiLanguage::traditional_chinese) return L"繁體中文";
    return L"简体中文";
}

UiLanguage next_language(UiLanguage language) noexcept {
    if (language == UiLanguage::simplify_chinese) return UiLanguage::traditional_chinese;
    if (language == UiLanguage::traditional_chinese) return UiLanguage::english;
    return UiLanguage::simplify_chinese;
}

CaptionMode next_caption(CaptionMode mode) noexcept {
    if (mode == CaptionMode::bilingual) return CaptionMode::original;
    if (mode == CaptionMode::original) return CaptionMode::translation;
    return CaptionMode::bilingual;
}

void layout_rects(SettingsControl& control) {
    SettingsDiagnostics& d = control.diagnostics;
    d.panel_rect = RECT{
        static_cast<LONG>(kPanelX), static_cast<LONG>(kPanelY),
        static_cast<LONG>(kPanelX + kPanelWidth), static_cast<LONG>(kPanelY + kPanelHeight)};
    for (std::size_t index = 0; index < d.nav_rects.size(); ++index) {
        const LONG top = static_cast<LONG>(kPanelY + 86.0 + index * 43.0);
        d.nav_rects[index] = RECT{
            static_cast<LONG>(kPanelX + 10.0), top,
            static_cast<LONG>(kPanelX + 141.0), top + 39};
    }
    d.close_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 58.0), static_cast<LONG>(kPanelY + 18.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 22.0), static_cast<LONG>(kPanelY + 52.0)};
    d.spacing_track_rect = RECT{
        static_cast<LONG>(kContentX + 10.0), static_cast<LONG>(kPanelY + 207.0),
        static_cast<LONG>(kContentX + kContentWidth - 10.0), static_cast<LONG>(kPanelY + 225.0)};
    d.preset_compact_rect = RECT{
        static_cast<LONG>(kContentX + 14.0), static_cast<LONG>(kPanelY + 230.0),
        static_cast<LONG>(kContentX + 120.0), static_cast<LONG>(kPanelY + 260.0)};
    d.preset_standard_rect = RECT{
        static_cast<LONG>(kContentX + 126.0), static_cast<LONG>(kPanelY + 230.0),
        static_cast<LONG>(kContentX + 232.0), static_cast<LONG>(kPanelY + 260.0)};
    d.ui_selector_rect = RECT{
        static_cast<LONG>(kContentX + kContentWidth - 150.0), static_cast<LONG>(kPanelY + 304.0),
        static_cast<LONG>(kContentX + kContentWidth - 12.0), static_cast<LONG>(kPanelY + 337.0)};
    d.lyrics_selector_rect = RECT{
        static_cast<LONG>(kContentX + kContentWidth - 150.0), static_cast<LONG>(kPanelY + 162.0),
        static_cast<LONG>(kContentX + kContentWidth - 12.0), static_cast<LONG>(kPanelY + 195.0)};
    d.bottom_selector_rect = RECT{
        static_cast<LONG>(kContentX + kContentWidth - 150.0), static_cast<LONG>(kPanelY + 218.0),
        static_cast<LONG>(kContentX + kContentWidth - 12.0), static_cast<LONG>(kPanelY + 251.0)};
    d.order_selector_rect = RECT{
        static_cast<LONG>(kContentX + kContentWidth - 170.0), static_cast<LONG>(kPanelY + 274.0),
        static_cast<LONG>(kContentX + kContentWidth - 12.0), static_cast<LONG>(kPanelY + 307.0)};
    d.reset_page_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 248.0), static_cast<LONG>(kPanelY + kPanelHeight - 43.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 174.0), static_cast<LONG>(kPanelY + kPanelHeight - 14.0)};
    d.reset_all_rect = RECT{
        static_cast<LONG>(kPanelX + kPanelWidth - 166.0), static_cast<LONG>(kPanelY + kPanelHeight - 43.0),
        static_cast<LONG>(kPanelX + kPanelWidth - 14.0), static_cast<LONG>(kPanelY + kPanelHeight - 14.0)};
}

bool hit(const RECT& rect, LONG x, LONG y) noexcept {
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

bool ensure_device(UiResources& ui, HWND window) noexcept {
    if (ui.target != nullptr) {
        return true;
    }
    RECT client{};
    if (!GetClientRect(window, &client)) {
        return false;
    }
    if (ui.factory == nullptr &&
        FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory),
            reinterpret_cast<void**>(ui.factory.GetAddressOf())))) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties();
    properties.dpiX = 96.0f;
    properties.dpiY = 96.0f;
    D2D1_HWND_RENDER_TARGET_PROPERTIES window_properties =
        D2D1::HwndRenderTargetProperties(
            window,
            D2D1::SizeU(
                static_cast<UINT32>(std::max<LONG>(1, client.right - client.left)),
                static_cast<UINT32>(std::max<LONG>(1, client.bottom - client.top))));
    if (FAILED(ui.factory->CreateHwndRenderTarget(
            properties, window_properties, ui.target.GetAddressOf()))) {
        return false;
    }
    ui.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    ui.target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return SUCCEEDED(ui.target->CreateSolidColorBrush(to_color(0xFFFFFFFFu), ui.brush.GetAddressOf()));
}

void fill_round(
    ID2D1HwndRenderTarget* target,
    ID2D1SolidColorBrush* brush,
    const RECT& rect,
    std::uint32_t bgra,
    double alpha,
    float radius) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    const D2D1_RECT_F d2d = D2D1::RectF(
        static_cast<float>(rect.left), static_cast<float>(rect.top),
        static_cast<float>(rect.right), static_cast<float>(rect.bottom));
    brush->SetColor(to_color(bgra, alpha));
    target->FillRoundedRectangle(D2D1::RoundedRect(d2d, radius, radius), brush);
}

void stroke_round(
    ID2D1HwndRenderTarget* target,
    ID2D1SolidColorBrush* brush,
    const RECT& rect,
    std::uint32_t bgra,
    float radius) {
    const D2D1_RECT_F d2d = D2D1::RectF(
        static_cast<float>(rect.left), static_cast<float>(rect.top),
        static_cast<float>(rect.right), static_cast<float>(rect.bottom));
    brush->SetColor(to_color(bgra));
    target->DrawRoundedRectangle(D2D1::RoundedRect(d2d, radius, radius), brush, 1.0f);
}

std::shared_ptr<const LineLayout> fixed_line(
    TextLayoutCache& cache,
    const wchar_t* text,
    double size) {
    return cache.layout_line(text, {.font_size = size, .spacing_percent = 0});
}

// HUD 的 NativeTextRenderer 只接受 ID2D1DeviceContext（HUD 覆盖层持有一个）。
// 设置窗自带的是 ID2D1HwndRenderTarget，因此这里直接在该渲染目标上按
// #5 相同的字形游标语义绘制：灰色抗锯齿、每个字形 run 用自身字号与
// 字距，不做额外缩放，保证预览与真实 HUD 使用同一份字形数据。
void draw_glyph_runs_on_target(
    ID2D1RenderTarget* target,
    const LineLayout& layout,
    double origin_x,
    double origin_y,
    std::uint32_t bgra,
    double alpha,
    ID2D1SolidColorBrush* brush) {
    if (target == nullptr || brush == nullptr || layout.native_font_face == nullptr ||
        alpha <= 0.0) {
        return;
    }
    auto* font_face = static_cast<IDWriteFontFace*>(layout.native_font_face);
    brush->SetColor(to_color(bgra, alpha));
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    for (const PositionedGlyphRun& run : layout.runs) {
        if (run.glyph_indices.empty() ||
            run.glyph_indices.size() != run.glyph_advances.size()) {
            continue;
        }
        std::vector<FLOAT> advances;
        advances.reserve(run.glyph_advances.size());
        for (const double advance : run.glyph_advances) {
            advances.push_back(static_cast<FLOAT>(advance));
        }
        std::vector<DWRITE_GLYPH_OFFSET> offsets(run.glyph_indices.size());
        for (std::size_t index = 0; index < offsets.size(); ++index) {
            offsets[index].advanceOffset = index < run.glyph_offsets_x.size()
                ? static_cast<FLOAT>(run.glyph_offsets_x[index])
                : 0.0f;
            offsets[index].ascenderOffset = index < run.glyph_offsets_y.size()
                ? static_cast<FLOAT>(run.glyph_offsets_y[index])
                : 0.0f;
        }
        DWRITE_GLYPH_RUN glyph_run{};
        glyph_run.fontFace = font_face;
        glyph_run.fontEmSize = static_cast<FLOAT>(run.font_size);
        glyph_run.glyphCount = static_cast<UINT32>(run.glyph_indices.size());
        glyph_run.glyphIndices = run.glyph_indices.data();
        glyph_run.glyphAdvances = advances.data();
        glyph_run.glyphOffsets = offsets.data();
        glyph_run.isSideways = FALSE;
        glyph_run.bidiLevel = 0;
        target->DrawGlyphRun(
            D2D1_POINT_2F{
                static_cast<FLOAT>(origin_x + run.x),
                static_cast<FLOAT>(origin_y + run.y)},
            &glyph_run,
            brush,
            DWRITE_MEASURING_MODE_NATURAL);
    }
}

void draw_ui_text(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double x,
    double baseline_y,
    std::uint32_t bgra,
    double alpha = 1.0) {
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(ui.target.Get(), *line, x, baseline_y, bgra, alpha, ui.brush.Get());
    }
}

void draw_ui_centered(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double center,
    double baseline_y,
    std::uint32_t bgra) {
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(
            ui.target.Get(), *line, center - line->width / 2.0, baseline_y, bgra, 1.0, ui.brush.Get());
    }
}

void draw_ui_right(
    UiResources& ui,
    TextLayoutCache& cache,
    const wchar_t* text,
    double size,
    double right,
    double baseline_y,
    std::uint32_t bgra) {
    const auto line = fixed_line(cache, text, size);
    if (line != nullptr) {
        draw_glyph_runs_on_target(
            ui.target.Get(), *line, right - line->width, baseline_y, bgra, 1.0, ui.brush.Get());
    }
}

void draw_preview_lines(
    UiResources& ui,
    ID2D1HwndRenderTarget* target,
    double x,
    double top,
    const SettingsDiagnostics& diagnostics,
    const std::shared_ptr<const LineLayout>& chinese,
    const std::shared_ptr<const LineLayout>& english) {
    const bool chinese_first =
        diagnostics.preview_first_text == L"海岸公路畅通，在旧餐馆旁会合。";
    double y = top;
    if (chinese_first) {
        if (chinese != nullptr) {
            draw_glyph_runs_on_target(target, *chinese, x, y, 0xFFF5F5EEu, 1.0, ui.brush.Get());
            y += 33.0;
        }
        if (english != nullptr) {
            draw_glyph_runs_on_target(
                target, *english, x, y + 10.0, 0xFFA7B9C4u, 1.0, ui.brush.Get());
        }
    } else {
        if (english != nullptr) {
            draw_glyph_runs_on_target(target, *english, x, y, 0xFFA7B9C4u, 1.0, ui.brush.Get());
            y += 24.0;
        }
        if (chinese != nullptr) {
            draw_glyph_runs_on_target(
                target, *chinese, x, y + 10.0, 0xFFF5F5EEu, 1.0, ui.brush.Get());
        }
    }
}

void paint_window(HWND window) noexcept {
    auto* control = reinterpret_cast<SettingsControl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (control == nullptr || control->ui == nullptr) return;
    try {
        UiResources& resources = *ui_resources(*control);
        if (!ensure_device(resources, window)) return;
        if (resources.ui_layouts == nullptr) return;
        SettingsDiagnostics snapshot;
        std::shared_ptr<const LineLayout> preview_chinese;
        std::shared_ptr<const LineLayout> preview_english;
        {
            std::lock_guard lock(control->mutex);
            publish_locked(*control);
            snapshot = control->diagnostics;
            preview_chinese = control->preview_chinese;
            preview_english = control->preview_english;
        }
        const SettingsState& state = snapshot.state;
        const UiLanguage language = state.ui_language;
        auto* target = resources.target.Get();
        auto* brush = resources.brush.Get();
        auto& ui = resources;
        const auto& d = snapshot;
        target->BeginDraw();
        target->Clear(to_color(0x00000000u, 0.0));

        fill_round(target, brush, d.panel_rect, 0xFF141B21u, 0.965, 17.0f);
        stroke_round(target, brush, d.panel_rect, 0x33FFFFFFu, 17.0f);
        const RECT header{
            d.panel_rect.left + 1, d.panel_rect.top + 1,
            d.panel_rect.right - 1, d.panel_rect.top + 66};
        fill_round(target, brush, header, 0xFF242B31u, 0.96, 15.0f);
        draw_ui_text(ui, *resources.ui_layouts,
            language == UiLanguage::english ? L"Overlay settings" : L"叠加层设置",
            17.0, kPanelX + 78.0, kPanelY + 36.0, 0xFFE8EEF1u);
        draw_ui_text(ui, *resources.ui_layouts,
            language == UiLanguage::english ? L"LEONIDA RADIO · PLUGIN SETTINGS" : L"LEONIDA RADIO · 插件设置",
            11.0, kPanelX + 78.0, kPanelY + 55.0, 0xFF929FA8u);
        draw_ui_centered(ui, *resources.ui_layouts, L"×", 22.0,
            (d.close_rect.left + d.close_rect.right) / 2.0,
            d.close_rect.top + 24.0, 0xFFDDE7ECu);

        const RECT nav_bg{
            static_cast<LONG>(kPanelX + 1.0), static_cast<LONG>(kPanelY + 67.0),
            static_cast<LONG>(kPanelX + 161.0), d.panel_rect.bottom - 54};
        fill_round(target, brush, nav_bg, 0x20090F15u, 0.65, 0.0f);
        for (std::size_t index = 0; index < d.nav_rects.size(); ++index) {
            const SettingsPage page = static_cast<SettingsPage>(index);
            if (page == control->page) {
                fill_round(target, brush, d.nav_rects[index], 0x288CE5E8u, 0.42, 7.0f);
                const RECT marker{
                    d.nav_rects[index].left, d.nav_rects[index].top + 10,
                    d.nav_rects[index].left + 2, d.nav_rects[index].bottom - 10};
                fill_round(target, brush, marker, 0xFF8CE5E8u, 1.0, 1.0f);
            }
            draw_ui_text(ui, *resources.ui_layouts, nav_label(language, page), 13.5,
                d.nav_rects[index].left + 14.0, d.nav_rects[index].top + 25.0,
                page == control->page ? 0xFFC8F5F6u : 0xFFAAB7BFu);
        }
        const RECT content_divider{
            static_cast<LONG>(kPanelX + 161.0), static_cast<LONG>(kPanelY + 67.0),
            static_cast<LONG>(kPanelX + 162.0), d.panel_rect.bottom - 54};
        fill_round(target, brush, content_divider, 0x18FFFFFFu, 1.0, 0.0f);

        draw_ui_text(ui, *resources.ui_layouts, nav_label(language, control->page), 24.0,
            kContentX, kPanelY + 110.0, 0xFFE8EEF1u);
        draw_ui_text(ui, *resources.ui_layouts, page_description(language, control->page), 12.5,
            kContentX, kPanelY + 139.0, 0xFF929FA8u);

        const auto card = [&](double top, double height) {
            const RECT rect{
                static_cast<LONG>(kContentX), static_cast<LONG>(top),
                static_cast<LONG>(kContentX + kContentWidth), static_cast<LONG>(top + height)};
            fill_round(target, brush, rect, 0x0BFFFFFFu, 0.8, 10.0f);
            stroke_round(target, brush, rect, 0x16FFFFFFu, 10.0f);
        };

        if (control->page == SettingsPage::appearance) {
            card(kPanelY + 158.0, 126.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"Chinese character spacing" : L"中文字符间距",
                15.0, kContentX + 16.0, kPanelY + 190.0, 0xFFE1E8EDu);
            const std::wstring percent = std::to_wstring(state.han_spacing_percent) + L"%";
            const RECT chip{
                static_cast<LONG>(kContentX + kContentWidth - 67.0), static_cast<LONG>(kPanelY + 168.0),
                static_cast<LONG>(kContentX + kContentWidth - 16.0), static_cast<LONG>(kPanelY + 192.0)};
            fill_round(target, brush, chip, 0x288CE5E8u, 0.5, 5.0f);
            draw_ui_centered(ui, *resources.ui_layouts, percent.c_str(), 14.0,
                (chip.left + chip.right) / 2.0, kPanelY + 187.0, 0xFF8CE5E8u);
            const RECT& track = d.spacing_track_rect;
            fill_round(target, brush, track, 0x50FFFFFFu, 0.5, 2.0f);
            const double fraction = static_cast<double>(state.han_spacing_percent + 50) / 50.0;
            const LONG knob_x = track.left + static_cast<LONG>(
                std::clamp(fraction, 0.0, 1.0) * static_cast<double>(track.right - track.left));
            const RECT knob{knob_x - 7, track.top - 5, knob_x + 7, track.bottom + 5};
            fill_round(target, brush, knob, 0xFF8CE5E8u, 1.0, 7.0f);
            draw_ui_text(ui, *resources.ui_layouts, L"−50%", 11.0,
                track.left, kPanelY + 246.0, 0xFF7E8C97u);
            draw_ui_right(ui, *resources.ui_layouts, L"0%", 11.0,
                track.right, kPanelY + 246.0, 0xFF7E8C97u);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"Compact −40%" : L"紧凑 −40%",
                12.0, d.preset_compact_rect.left + 9.0, kPanelY + 251.0,
                state.han_spacing_percent == -40 ? 0xFF8CE5E8u : 0xFFB5C3CBu);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"Standard 0%" : L"标准 0%",
                12.0, d.preset_standard_rect.left + 9.0, kPanelY + 251.0,
                state.han_spacing_percent == 0 ? 0xFF8CE5E8u : 0xFFB5C3CBu);
            stroke_round(target, brush, d.preset_compact_rect, 0x448CE5E8u, 5.0f);
            stroke_round(target, brush, d.preset_standard_rect, 0x30FFFFFFu, 5.0f);

            card(kPanelY + 297.0, 106.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"Interface language" : L"界面语言",
                15.0, kContentX + 16.0, kPanelY + 328.0, 0xFFE1E8EDu);
            fill_round(target, brush, d.ui_selector_rect, 0xFF161E25u, 1.0, 6.0f);
            stroke_round(target, brush, d.ui_selector_rect, 0x28FFFFFFu, 6.0f);
            draw_ui_centered(ui, *resources.ui_layouts, language_label(language), 13.0,
                (d.ui_selector_rect.left + d.ui_selector_rect.right) / 2.0,
                kPanelY + 331.0, 0xFFD9E5EBu);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"Target resolution" : L"目标分辨率",
                15.0, kContentX + 16.0, kPanelY + 377.0, 0xFFE1E8EDu);
            draw_ui_right(ui, *resources.ui_layouts, L"1920 × 1080", 13.0,
                kContentX + kContentWidth - 16.0, kPanelY + 377.0, 0xFFD9E5EBu);

            card(kPanelY + 415.0, 112.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"LIVE FONT PREVIEW" : L"实时字体预览",
                11.0, kContentX + 16.0, kPanelY + 439.0, 0xFF88B7BDu);
            draw_preview_lines(
                ui, target, kContentX + 16.0, kPanelY + 448.0,
                d, preview_chinese, preview_english);
        } else if (control->page == SettingsPage::captions) {
            card(kPanelY + 158.0, 186.0);
            const wchar_t* labels[3] = {
                language == UiLanguage::english ? L"Right-side lyrics" : L"右侧歌词",
                language == UiLanguage::english ? L"Bottom captions" : L"底部字幕",
                language == UiLanguage::english ? L"Bilingual order" : L"双语显示顺序"};
            const RECT* selectors[3] = {
                &d.lyrics_selector_rect, &d.bottom_selector_rect, &d.order_selector_rect};
            const wchar_t* values[3] = {
                caption_label(language, state.lyrics_mode),
                caption_label(language, state.bottom_caption_mode),
                order_label(language, state.bilingual_order)};
            for (int index = 0; index < 3; ++index) {
                draw_ui_text(ui, *resources.ui_layouts, labels[index], 15.0,
                    kContentX + 16.0, kPanelY + 187.0 + index * 56.0, 0xFFE1E8EDu);
                fill_round(target, brush, *selectors[index], 0xFF161E25u, 1.0, 6.0f);
                stroke_round(target, brush, *selectors[index], 0x28FFFFFFu, 6.0f);
                draw_ui_centered(ui, *resources.ui_layouts, values[index], 13.0,
                    (selectors[index]->left + selectors[index]->right) / 2.0,
                    selectors[index]->top + 24.0, 0xFFD9E5EBu);
            }
            card(kPanelY + 360.0, 130.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english ? L"LIVE FONT PREVIEW" : L"实时字体预览",
                11.0, kContentX + 16.0, kPanelY + 384.0, 0xFF88B7BDu);
            draw_preview_lines(
                ui, target, kContentX + 16.0, kPanelY + 394.0,
                d, preview_chinese, preview_english);
        } else {
            card(kPanelY + 158.0, 116.0);
            draw_ui_text(ui, *resources.ui_layouts,
                language == UiLanguage::english
                    ? L"Wired by this page's own settings ticket. No actions are available yet."
                    : L"此页由后续设置票接入，当前没有可执行动作。",
                14.0, kContentX + 16.0, kPanelY + 214.0, 0xFFB5C3CBu);
        }

        fill_round(target, brush, d.reset_page_rect, 0x0FFFFFFFu, 0.6, 6.0f);
        stroke_round(target, brush, d.reset_page_rect, 0x30FFFFFFu, 6.0f);
        draw_ui_centered(ui, *resources.ui_layouts,
            language == UiLanguage::english ? L"Reset page" : L"恢复本页", 13.0,
            (d.reset_page_rect.left + d.reset_page_rect.right) / 2.0,
            d.reset_page_rect.top + 19.0, 0xFFD9E5EBu);
        fill_round(target, brush, d.reset_all_rect, 0x0FFFFFFFu, 0.6, 6.0f);
        stroke_round(target, brush, d.reset_all_rect, 0x30FFFFFFu, 6.0f);
        draw_ui_centered(ui, *resources.ui_layouts,
            language == UiLanguage::english ? L"Reset all" : L"全部恢复默认", 13.0,
            (d.reset_all_rect.left + d.reset_all_rect.right) / 2.0,
            d.reset_all_rect.top + 19.0, 0xFFD9E5EBu);
        draw_ui_text(ui, *resources.ui_layouts,
            language == UiLanguage::english
                ? (d.last_save_status == "failed"
                    ? L"Could not save settings. Changes apply only to this session."
                    : L"Changes applied live")
                : (d.last_save_status == "failed"
                    ? L"无法保存设置，更改仅在本次运行中生效。"
                    : L"更改已实时生效"),
            12.0, kPanelX + 20.0, d.panel_rect.bottom - 21.0, 0xFF98A8B1u);
        if (FAILED(target->EndDraw())) {
            resources.target.Reset();
            resources.brush.Reset();
        }
        ValidateRect(window, nullptr);
    } catch (...) {
    }
}

void set_capture(SettingsControl& control, bool active) noexcept {
    if (active == control.capture_active) return;
    if (active) {
        SetCapture(control.window);
    } else if (GetCapture() == control.window) {
        ReleaseCapture();
    }
    control.capture_active = active;
}

void state_changed(SettingsControl& control, SettingsState state) {
    update_state(control, state, true);
}

void on_press(SettingsControl& control, LONG x, LONG y) {
    auto& d = control.diagnostics;
    for (std::size_t index = 0; index < d.nav_rects.size(); ++index) {
        if (hit(d.nav_rects[index], x, y)) {
            select_page(control, static_cast<SettingsPage>(index));
            return;
        }
    }
    if (hit(d.close_rect, x, y)) {
        request_window_close(&control, true);
        return;
    }
    if (hit(d.reset_all_rect, x, y)) {
        reset_all_state(control);
        return;
    }
    if (hit(d.reset_page_rect, x, y)) {
        reset_page_state(control, control.page);
        return;
    }
    if (control.page == SettingsPage::appearance) {
        if (hit(d.spacing_track_rect, x, y)) {
            control.drag_track = true;
            set_capture(control, true);
            const double fraction = std::clamp(
                static_cast<double>(x - d.spacing_track_rect.left) /
                    static_cast<double>(d.spacing_track_rect.right - d.spacing_track_rect.left),
                0.0, 1.0);
            SettingsState state = control.state_snapshot;
            state.han_spacing_percent = -50 + static_cast<int>(std::lround(fraction * 50.0));
            update_state(control, state, true);
            return;
        }
        if (hit(d.preset_compact_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.han_spacing_percent = -40;
            update_state(control, state, true);
            return;
        }
        if (hit(d.preset_standard_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.han_spacing_percent = 0;
            update_state(control, state, true);
            return;
        }
        if (hit(d.ui_selector_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.ui_language = next_language(state.ui_language);
            update_state(control, state, true);
            return;
        }
    } else if (control.page == SettingsPage::captions) {
        if (hit(d.lyrics_selector_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.lyrics_mode = next_caption(state.lyrics_mode);
            {
                std::lock_guard lock(control.mutex);
                control.preview_channel = PreviewChannel::lyrics;
            }
            update_state(control, state, true);
            return;
        }
        if (hit(d.bottom_selector_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.bottom_caption_mode = next_caption(state.bottom_caption_mode);
            {
                std::lock_guard lock(control.mutex);
                control.preview_channel = PreviewChannel::bottom_caption;
            }
            update_state(control, state, true);
            return;
        }
        if (hit(d.order_selector_rect, x, y)) {
            SettingsState state = control.state_snapshot;
            state.bilingual_order = state.bilingual_order == BilingualOrder::translation_first
                ? BilingualOrder::original_first
                : BilingualOrder::translation_first;
            update_state(control, state, true);
            return;
        }
    }
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* control = reinterpret_cast<SettingsControl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        control = static_cast<SettingsControl*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(control));
        if (control != nullptr) {
            control->window = window;
        }
        return TRUE;
    }
    if (control == nullptr) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        switch (message) {
            case WM_PAINT:
                paint_window(window);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_MOUSEMOVE:
                if (control->drag_track) {
                    const RECT& track = control->diagnostics.spacing_track_rect;
                    const LONG x = GET_X_LPARAM(lparam);
                    const double fraction = std::clamp(
                        static_cast<double>(x - track.left) /
                            static_cast<double>(track.right - track.left),
                        0.0, 1.0);
                    SettingsState state = control->state_snapshot;
                    state.han_spacing_percent = -50 + static_cast<int>(std::lround(fraction * 50.0));
                    update_state(*control, state, true);
                }
                return 0;
            case WM_LBUTTONDOWN:
                on_press(*control, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
                return 0;
            case WM_LBUTTONUP:
                control->drag_track = false;
                set_capture(*control, false);
                return 0;
            case WM_CAPTURECHANGED:
                control->drag_track = false;
                control->capture_active = false;
                return 0;
            case WM_KEYDOWN:
                if (!control->open) return 0;
                if (wparam == VK_ESCAPE) {
                    request_window_close(control, true);
                } else if (wparam == VK_TAB) {
                    const SettingsPage next = static_cast<SettingsPage>(
                        (static_cast<std::size_t>(control->page) + 1) % 6);
                    select_page(*control, next);
                }
                return 0;
            case WM_ACTIVATE:
                if (LOWORD(wparam) == WA_INACTIVE) {
                    if (control->suppress_focus_loss) {
                        return 0;
                    }
                    control->focused = false;
                    if (control->open) {
                        request_window_close(control, true);
                    }
                } else {
                    control->focused = true;
                    control->suppress_focus_loss = false;
                    publish_locked(*control);
                }
                return 0;
            case WM_KILLFOCUS:
                if (control->suppress_focus_loss) {
                    return 0;
                }
                if (control->open) {
                    request_window_close(control, true);
                }
                return 0;
            case kMessageOpen:
                request_window_open(control);
                return 0;
            case kMessageClose:
                request_window_close(control, true);
                return 0;
            case kMessageStop:
                if (control->options.register_hotkey) {
                    (void)UnregisterHotKey(window, kHotkeyId);
                }
                request_window_close(control, false);
                DestroyWindow(window);
                PostQuitMessage(0);
                return 0;
            case WM_HOTKEY:
                if (wparam == kHotkeyId) {
                    if (control->open) {
                        request_window_close(control, true);
                    } else {
                        request_window_open(control);
                    }
                }
                return 0;
            case WM_CLOSE:
                request_window_close(control, true);
                return 0;
            case WM_DESTROY:
                control->window = nullptr;
                control->open = false;
                control->focused = false;
                control->drag_track = false;
                control->capture_active = false;
                if (GetCapture() == window) {
                    ReleaseCapture();
                }
                return 0;
            default:
                return DefWindowProcW(window, message, wparam, lparam);
        }
    } catch (...) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

}  // namespace

bool create_settings_window(SettingsControl& control) {
    control.ui.reset(new UiResources());
    auto* resources = static_cast<UiResources*>(control.ui.get());
    if (control.font == nullptr) {
        return false;
    }
    resources->ui_layouts = std::make_unique<TextLayoutCache>(*control.font, 512);
    layout_rects(control);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = kWindowClass;
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (RegisterClassExW(&window_class) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    const int screen_width = GetSystemMetrics(SM_CXSCREEN);
    const int screen_height = GetSystemMetrics(SM_CYSCREEN);
    const int width = std::clamp(screen_width, 820, 1600);
    const int height = std::clamp(screen_height, 720, 1000);
    control.window = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kWindowClass,
        L"LeonidaRadio Settings",
        WS_POPUP,
        0, 0, width, height,
        nullptr, nullptr, GetModuleHandleW(nullptr), &control);
    if (control.window == nullptr) {
        return false;
    }
    SetLayeredWindowAttributes(control.window, 0, 255, LWA_ALPHA);
    control.diagnostics.hotkey_registered = control.options.register_hotkey &&
        RegisterHotKey(
            control.window,
            kHotkeyId,
            kHotkeyModifiers,
            kHotkeyVirtualKey) != FALSE;
    if (!control.diagnostics.hotkey_registered && control.options.register_hotkey) {
        control.last_error = "RegisterHotKey failed";
    }
    return true;
}

DWORD WINAPI settings_ui_thread(void* parameter) noexcept {
    auto* control = static_cast<SettingsControl*>(parameter);
    if (control == nullptr) {
        return 0;
    }
    bool created = false;
    try {
        created = create_settings_window(*control);
        if (created) {
            {
                std::lock_guard lock(control->mutex);
                publish_locked(*control);
            }
            if (control->ready_event != nullptr) {
                SetEvent(control->ready_event);
            }
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    } catch (...) {
        created = false;
    }
    {
        std::lock_guard lock(control->mutex);
        control->window = nullptr;
        control->open = false;
        control->focused = false;
        control->capture_active = false;
        control->drag_track = false;
        control->diagnostics.running = false;
        control->diagnostics.hotkey_registered = false;
        publish_locked(*control);
    }
    if (control->ready_event != nullptr) {
        SetEvent(control->ready_event);
    }
    return 0;
}

void request_window_open(SettingsControl* control) noexcept {
    if (control == nullptr || control->window == nullptr) {
        return;
    }
    {
        std::lock_guard lock(control->mutex);
        control->suppress_focus_loss = true;
        control->open = true;
        control->focused = true;
        control->page = SettingsPage::appearance;
        control->focused_control = "nav.0";
        control->preview_channel = PreviewChannel::lyrics;
        refresh_preview(*control);
        publish_locked(*control);
    }
    const HWND window = control->window;
    SetWindowPos(
        window,
        HWND_TOPMOST,
        0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(window, nullptr, FALSE);
    UpdateWindow(window);
    {
        std::lock_guard lock(control->mutex);
        control->suppress_focus_loss = false;
    }
}

void request_window_close(SettingsControl* control, bool hidden) noexcept {
    if (control == nullptr) {
        return;
    }
    {
        std::lock_guard lock(control->mutex);
        control->open = false;
        control->focused = false;
        control->drag_track = false;
        control->capture_active = false;
        control->page = SettingsPage::appearance;
        publish_locked(*control);
    }
    if (hidden && control->window != nullptr) {
        if (GetCapture() == control->window) {
            ReleaseCapture();
        }
        ShowWindow(control->window, SW_HIDE);
    }
}

}  // namespace leonidaradio::settings::detail
