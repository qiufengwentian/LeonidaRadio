#include "leonidaradio/hud/render.hpp"
#include "leonidaradio/hud/overlay.hpp"

#include <windows.h>
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace leonidaradio::hud {

namespace {

using Microsoft::WRL::ComPtr;

// d2d1.lib does not export built-in effect CLSIDs; use the documented GUID
// value from d2d1effects.h directly instead of requiring a symbol export.
constexpr GUID kShadowEffectId{
    0xC67EA361, 0x1863, 0x4E69, {0x89, 0xDB, 0x69, 0x5D, 0x3E, 0x9A, 0x5B, 0x6B}};

class ScopedCom {
public:
    ScopedCom() {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized_ = SUCCEEDED(result);
        succeeded_ = initialized_ || result == RPC_E_CHANGED_MODE;
    }
    ~ScopedCom() {
        if (initialized_) {
            CoUninitialize();
        }
    }
    [[nodiscard]] bool succeeded() const noexcept { return succeeded_; }
    ScopedCom(const ScopedCom&) = delete;
    ScopedCom& operator=(const ScopedCom&) = delete;

private:
    bool initialized_ = false;
    bool succeeded_ = false;
};

D2D1_COLOR_F to_color(std::uint32_t bgra, double opacity) {
    const double alpha = static_cast<double>((bgra >> 24) & 0xFFu) / 255.0 *
                         std::clamp(opacity, 0.0, 1.0);
    const double red = static_cast<double>((bgra >> 16) & 0xFFu) / 255.0;
    const double green = static_cast<double>((bgra >> 8) & 0xFFu) / 255.0;
    const double blue = static_cast<double>(bgra & 0xFFu) / 255.0;
    return D2D1_COLOR_F{
        static_cast<FLOAT>(red),
        static_cast<FLOAT>(green),
        static_cast<FLOAT>(blue),
        static_cast<FLOAT>(alpha)};
}

HRESULT save_png(IWICImagingFactory* factory, IWICBitmap* bitmap, const std::filesystem::path& path) {
    ComPtr<IWICStream> stream;
    HRESULT result = factory->CreateStream(stream.GetAddressOf());
    if (FAILED(result)) {
        return result;
    }
    result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(result)) {
        return result;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (FAILED(result)) {
        return result;
    }
    result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(result)) {
        return result;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    result = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (FAILED(result)) {
        return result;
    }
    result = frame->Initialize(nullptr);
    if (FAILED(result)) {
        return result;
    }
    UINT width = 0;
    UINT height = 0;
    result = bitmap->GetSize(&width, &height);
    if (FAILED(result)) {
        return result;
    }
    result = frame->SetSize(width, height);
    if (FAILED(result)) {
        return result;
    }
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    result = frame->SetPixelFormat(&format);
    if (FAILED(result)) {
        return result;
    }
    ComPtr<IWICFormatConverter> converter;
    result = factory->CreateFormatConverter(converter.GetAddressOf());
    if (FAILED(result)) {
        return result;
    }
    result = converter->Initialize(
        bitmap,
        GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(result)) {
        return result;
    }
    result = frame->WriteSource(converter.Get(), nullptr);
    if (FAILED(result)) {
        return result;
    }
    result = frame->Commit();
    if (FAILED(result)) {
        return result;
    }
    return encoder->Commit();
}

OffscreenFrame empty_frame(std::uint32_t width, std::uint32_t height) {
    OffscreenFrame frame;
    if (width == 0 || height == 0) {
        return frame;
    }
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.premultiplied_bgra.assign(static_cast<std::size_t>(frame.stride) * height, 0);
    return frame;
}

// Both offscreen entry points render on the real WARP Direct2D target and keep
// the same readback path, so normal scene tests observe production drawing.
template <typename Draw>
OffscreenFrame render_warp_offscreen(
    std::uint32_t width,
    std::uint32_t height,
    const std::filesystem::path& png_path,
    Draw&& draw) {
    OffscreenFrame frame = empty_frame(width, height);
    if (frame.premultiplied_bgra.empty()) {
        return frame;
    }
    const ScopedCom com;
    if (!com.succeeded()) {
        return frame;
    }
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wic)))) {
        return frame;
    }
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> d3d_context;
    ComPtr<IDXGIDevice> dxgi_device;
    if (FAILED(D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            d3d.GetAddressOf(),
            nullptr,
            d3d_context.GetAddressOf()))) {
        return frame;
    }
    D3D11_TEXTURE2D_DESC texture_description{};
    texture_description.Width = width;
    texture_description.Height = height;
    texture_description.MipLevels = 1;
    texture_description.ArraySize = 1;
    texture_description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texture_description.SampleDesc.Count = 1;
    texture_description.Usage = D3D11_USAGE_DEFAULT;
    texture_description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(d3d->CreateTexture2D(&texture_description, nullptr, texture.GetAddressOf()))) {
        return frame;
    }
    ComPtr<IDXGISurface> surface;
    if (FAILED(texture.As(&surface)) || FAILED(d3d.As(&dxgi_device))) {
        return frame;
    }
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext> target;
    if (FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory1),
            nullptr,
            reinterpret_cast<void**>(d2d_factory.GetAddressOf()))) ||
        FAILED(d2d_factory->CreateDevice(dxgi_device.Get(), d2d_device.GetAddressOf())) ||
        FAILED(d2d_device->CreateDeviceContext(
            D2D1_DEVICE_CONTEXT_OPTIONS_NONE, target.GetAddressOf()))) {
        return frame;
    }
    const D2D1_BITMAP_PROPERTIES1 bitmap_properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    ComPtr<ID2D1Bitmap1> render_bitmap;
    if (FAILED(target->CreateBitmapFromDxgiSurface(
            surface.Get(), &bitmap_properties, render_bitmap.GetAddressOf()))) {
        return frame;
    }
    target->SetTarget(render_bitmap.Get());
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const RenderOutcome outcome = draw(target.Get());
    target->SetTarget(nullptr);
    if (outcome != RenderOutcome::ok) {
        return frame;
    }
    // D2D1.1 flushes device-context commands with Flush (not a D3D11 immediate
    // context call), so issue the readback after the rendered batch is done.
    target->Flush(nullptr, nullptr);
    D3D11_TEXTURE2D_DESC staging_description = texture_description;
    staging_description.Usage = D3D11_USAGE_STAGING;
    staging_description.BindFlags = 0;
    staging_description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_description.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(d3d->CreateTexture2D(&staging_description, nullptr, staging.GetAddressOf()))) {
        return frame;
    }
    d3d_context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(d3d_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)) ||
        mapped.pData == nullptr || mapped.RowPitch < frame.stride) {
        return frame;
    }
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(
            frame.premultiplied_bgra.data() + static_cast<std::size_t>(row) * frame.stride,
            static_cast<const std::uint8_t*>(mapped.pData) +
                static_cast<std::size_t>(row) * mapped.RowPitch,
            frame.stride);
    }
    d3d_context->Unmap(staging.Get(), 0);
    if (!png_path.empty()) {
        ComPtr<IWICBitmap> bitmap;
        if (SUCCEEDED(wic->CreateBitmapFromMemory(
                width,
                height,
                GUID_WICPixelFormat32bppPBGRA,
                frame.stride,
                static_cast<UINT>(frame.premultiplied_bgra.size()),
                frame.premultiplied_bgra.data(),
                bitmap.GetAddressOf()))) {
            save_png(wic.Get(), bitmap.Get(), png_path);
        }
    }
    return frame;
}

bool record_glyph_runs(
    ID2D1DeviceContext* target,
    const LineLayout& layout,
    double origin_x,
    double origin_y,
    std::uint32_t text_color,
    double opacity) {
    auto* font_face = static_cast<IDWriteFontFace*>(layout.native_font_face);
    if (target == nullptr || font_face == nullptr || opacity <= 0.0) {
        return false;
    }
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(target->CreateSolidColorBrush(to_color(text_color, opacity), brush.GetAddressOf()))) {
        return false;
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    bool drew_any = false;
    for (const PositionedGlyphRun& run : layout.runs) {
        if (run.glyph_indices.empty() || run.glyph_indices.size() != run.glyph_advances.size()) {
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
            brush.Get(),
            DWRITE_MEASURING_MODE_NATURAL);
        drew_any = true;
    }
    return drew_any;
}

}  // namespace

RenderOutcome render_outcome_from_end_draw(
    HRESULT end_draw_result, bool drew_any) noexcept {
    if (end_draw_result == D2DERR_RECREATE_TARGET ||
        end_draw_result == DXGI_ERROR_DEVICE_REMOVED ||
        end_draw_result == DXGI_ERROR_DEVICE_RESET ||
        end_draw_result == DXGI_ERROR_DEVICE_HUNG) {
        return RenderOutcome::target_lost;
    }
    return SUCCEEDED(end_draw_result) && drew_any
        ? RenderOutcome::ok : RenderOutcome::failed;
}

NativeTextRenderer::NativeTextRenderer() = default;
NativeTextRenderer::~NativeTextRenderer() = default;

RenderOutcome NativeTextRenderer::clear_target(void* render_target) const {
    auto* target = static_cast<ID2D1DeviceContext*>(render_target);
    if (target == nullptr) {
        return RenderOutcome::failed;
    }
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0.0f));
    return render_outcome_from_end_draw(target->EndDraw(), true);
}

RenderOutcome NativeTextRenderer::draw_radio_caption_backdrop(
    void* render_target,
    const RadioCaptionBackdrop& backdrop) const {
    auto* target = static_cast<ID2D1DeviceContext*>(render_target);
    if (target == nullptr || !std::isfinite(backdrop.left) ||
        !std::isfinite(backdrop.top) || !std::isfinite(backdrop.right) ||
        !std::isfinite(backdrop.bottom) || backdrop.right <= backdrop.left ||
        backdrop.bottom <= backdrop.top) {
        return RenderOutcome::failed;
    }
    target->BeginDraw();
    const D2D1_GRADIENT_STOP stops[] = {
        {0.0f, to_color(0xB5081016u, 1.0)},
        {0.48f, to_color(0x80081016u, 1.0)},
        {0.73f, D2D1_COLOR_F{0.0f, 0.0f, 0.0f, 0.0f}},
    };
    ComPtr<ID2D1GradientStopCollection1> stop_collection;
    const HRESULT stops_result = target->CreateGradientStopCollection(
        stops,
        static_cast<UINT32>(std::size(stops)),
        D2D1_COLOR_SPACE_SRGB,
        D2D1_COLOR_SPACE_SRGB,
        D2D1_BUFFER_PRECISION_8BPC_UNORM,
        D2D1_EXTEND_MODE_CLAMP,
        D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED,
        stop_collection.GetAddressOf());
    ComPtr<ID2D1RadialGradientBrush> brush;
    bool painted = false;
    if (SUCCEEDED(stops_result)) {
        // CSS `radial-gradient(ellipse at center, ...)` defaults to the
        // farthest-corner sizing. The ellipse passes through the caption box
        // corner, so both axes are sqrt(2) times the half box dimensions.
        constexpr double kFarthestCorner = 1.4142135623730951;
        const FLOAT rx = static_cast<FLOAT>(
            (backdrop.right - backdrop.left) * kFarthestCorner / 2.0);
        const FLOAT ry = static_cast<FLOAT>(
            (backdrop.bottom - backdrop.top) * kFarthestCorner / 2.0);
        const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES brush_properties = D2D1::RadialGradientBrushProperties(
            D2D1::Point2F(
                static_cast<FLOAT>((backdrop.left + backdrop.right) / 2.0),
                static_cast<FLOAT>((backdrop.top + backdrop.bottom) / 2.0)),
            D2D1::Point2F(0.0f, 0.0f),
            rx,
            ry);
        if (SUCCEEDED(target->CreateRadialGradientBrush(
                &brush_properties, nullptr, stop_collection.Get(), brush.GetAddressOf()))) {
            target->FillRectangle(
                D2D1::RectF(
                    static_cast<FLOAT>(backdrop.left),
                    static_cast<FLOAT>(backdrop.top),
                    static_cast<FLOAT>(backdrop.right),
                    static_cast<FLOAT>(backdrop.bottom)),
                brush.Get());
            painted = true;
        }
    }
    return render_outcome_from_end_draw(target->EndDraw(), painted);
}

RenderOutcome NativeTextRenderer::draw_glyph_runs(
    void* render_target,
    const LineLayout& layout,
    double origin_x,
    double origin_y,
    std::uint32_t text_color,
    double opacity,
    const TextShadowStyle& shadow) const {
    auto* target = static_cast<ID2D1DeviceContext*>(render_target);
    if (target == nullptr || layout.native_font_face == nullptr || opacity <= 0.0) {
        return RenderOutcome::failed;
    }
    const bool draw_near = shadow.enabled && shadow.color != 0u;
    const bool draw_far = shadow.enabled && shadow.second_enabled &&
                          shadow.second_color != 0u;
    if (!draw_near && !draw_far) {
        target->BeginDraw();
        const bool drew = record_glyph_runs(
            target, layout, origin_x, origin_y, text_color, opacity);
        return render_outcome_from_end_draw(target->EndDraw(), drew);
    }
    // DrawGlyphRun cannot draw into a command list's own target while the
    // shadow effect consumes that list (D1159). Record closed text geometry
    // once, blur its alpha with Direct2D's built-in shadow effect, then draw
    // the unmodified glyphs over it.
    ComPtr<ID2D1Image> previous_target;
    target->GetTarget(previous_target.GetAddressOf());
    ComPtr<ID2D1CommandList> glyphs;
    if (FAILED(target->CreateCommandList(glyphs.GetAddressOf()))) {
        return RenderOutcome::failed;
    }
    target->SetTarget(glyphs.Get());
    target->BeginDraw();
    // Shadow colors carry their own alpha. Standard scenes fade the whole
    // line, shadow included, while the radio caption's second-layer shadow
    // keeps its own opacity independent of the text line.
    const double shadow_opacity = shadow.second_enabled ? 1.0 : opacity;
    bool recorded = false;
    recorded = record_glyph_runs(
        target, layout, origin_x, origin_y, 0xFFFFFFFFu, shadow_opacity);
    const HRESULT recorded_result = target->EndDraw();
    const HRESULT close_result = glyphs->Close();
    target->SetTarget(previous_target.Get());
    if (recorded_result == D2DERR_RECREATE_TARGET ||
        recorded_result == DXGI_ERROR_DEVICE_REMOVED ||
        recorded_result == DXGI_ERROR_DEVICE_RESET ||
        recorded_result == DXGI_ERROR_DEVICE_HUNG) {
        return RenderOutcome::target_lost;
    }
    if (!recorded || FAILED(recorded_result) || FAILED(close_result)) {
        return RenderOutcome::failed;
    }
    const auto draw_plain = [&]() -> RenderOutcome {
        target->BeginDraw();
        const bool drew = record_glyph_runs(
            target, layout, origin_x, origin_y, text_color, opacity);
        return render_outcome_from_end_draw(target->EndDraw(), drew);
    };
    const double scale = shadow.design_scale > 0.0 &&
                         std::isfinite(shadow.design_scale) ? shadow.design_scale : 1.0;
    const auto make_shadow = [&](double offset_x, double offset_y, double blur_sigma,
                                  std::uint32_t bgra, ComPtr<ID2D1Effect>& effect,
                                  D2D1_POINT_2F& offset) -> bool {
        if (!std::isfinite(offset_x) || !std::isfinite(offset_y) ||
            !std::isfinite(blur_sigma) ||
            FAILED(target->CreateEffect(kShadowEffectId, effect.GetAddressOf()))) {
            return false;
        }
        const FLOAT sigma = static_cast<FLOAT>(std::max(0.0, blur_sigma * scale));
        const D2D1_VECTOR_4F color{
            static_cast<FLOAT>((bgra >> 16) & 0xFFu) / 255.0f,
            static_cast<FLOAT>((bgra >> 8) & 0xFFu) / 255.0f,
            static_cast<FLOAT>(bgra & 0xFFu) / 255.0f,
            static_cast<FLOAT>((bgra >> 24) & 0xFFu) / 255.0f};
        if (FAILED(effect->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, sigma)) ||
            FAILED(effect->SetValue(D2D1_SHADOW_PROP_COLOR, color))) {
            effect.Reset();
            return false;
        }
        effect->SetInput(0, glyphs.Get());
        offset = D2D1_POINT_2F{
            static_cast<FLOAT>(offset_x * scale),
            static_cast<FLOAT>(offset_y * scale)};
        return true;
    };
    ComPtr<ID2D1Effect> near_effect;
    ComPtr<ID2D1Effect> far_effect;
    D2D1_POINT_2F near_offset{};
    D2D1_POINT_2F far_offset{};
    if (draw_near && !make_shadow(
            shadow.offset_x, shadow.offset_y, shadow.blur_sigma, shadow.color,
            near_effect, near_offset)) {
        // Keep a readable baseline if a driver rejects the primary effect.
        return draw_plain();
    }
    if (draw_far && !make_shadow(
            shadow.second_offset_x, shadow.second_offset_y, shadow.second_blur_sigma,
            shadow.second_color, far_effect, far_offset)) {
        // The wide soft layer can degrade independently; keep the primary
        // shadow and the text rather than dropping the whole drawing batch.
        far_effect.Reset();
    }
    if (near_effect == nullptr && far_effect == nullptr) {
        return draw_plain();
    }
    target->BeginDraw();
    if (far_effect != nullptr) {
        target->DrawImage(
            far_effect.Get(), &far_offset, nullptr,
            D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    }
    if (near_effect != nullptr) {
        target->DrawImage(
            near_effect.Get(), &near_offset, nullptr,
            D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    }
    const bool drew = record_glyph_runs(
        target, layout, origin_x, origin_y, text_color, opacity);
    return render_outcome_from_end_draw(target->EndDraw(), drew);
}

RenderOutcome NativeTextRenderer::draw_scene(
    void* render_target,
    TextLayoutCache& layouts,
    const HudScene& scene,
    std::uint32_t width,
    std::uint32_t height) const {
    auto* target = static_cast<ID2D1DeviceContext*>(render_target);
    if (target == nullptr) {
        return RenderOutcome::failed;
    }
    const DesignStage stage = fit_design_stage(width, height);
    const double scale = stage.scale;
    std::vector<std::shared_ptr<const LineLayout>> line_layouts;
    line_layouts.reserve(scene.lines.size());
    for (const HudLineSpec& line : scene.lines) {
        if (line.opacity <= 0.0 || line.text.empty()) {
            continue;
        }
        line_layouts.push_back(layouts.layout_line(
            line.text,
            TextStyle{
                .font_size = line.design_font_size * scale,
                .spacing_percent = scene.spacing_percent,
                .minimum_gap_em = 0.02,
                .text_color = line.color}));
    }
    const RenderOutcome clear_outcome = clear_target(target);
    if (clear_outcome != RenderOutcome::ok) {
        return clear_outcome;
    }
    bool drew_any = false;
    TextShadowStyle shadow;
    shadow.design_scale = scale;
    RadioCaptionBackdrop backdrop;
    const auto line_origin_x = [&](const HudLineSpec& line, double width) {
        const double anchor_x = stage.offset_x + line.design_center_x * scale;
        return line.design_horizontal_alignment == HudLineSpec::HorizontalAlignment::right
                   ? anchor_x - width
                   : anchor_x - width / 2.0;
    };
    if (scene.style == HudSceneStyle::radio_caption) {
        shadow.offset_x = 0.0;
        shadow.offset_y = 2.0;
        shadow.blur_sigma = 2.0;
        shadow.color = 0xFF000000u;
        shadow.second_enabled = true;
        shadow.second_offset_x = 0.0;
        shadow.second_offset_y = 0.0;
        shadow.second_blur_sigma = 7.5;
        shadow.second_color = 0x99000000u;
        // The Demo's `.radio-caption` background covers the complete CSS box:
        // 15px top padding, a 16px normal-line-height speaker strip, its 11px
        // gap, the paragraph line boxes and 21px bottom padding. Maple's
        // hhea metrics (1.02 ascent, 0.30 descent) put the baseline 0.36em
        // below the line box center, so derive each paragraph's complete
        // 1.55 line box from its rendered baseline instead of using ink.
        double text_left = std::numeric_limits<double>::infinity();
        double paragraph_top = std::numeric_limits<double>::infinity();
        double text_right = -std::numeric_limits<double>::infinity();
        double paragraph_bottom = -std::numeric_limits<double>::infinity();
        constexpr double kRadioLineHeight = 1.55;
        constexpr double kMapleBaselineBelowCenter = 0.36;
        constexpr double kRadioAboveParagraphs = 15.0 + 16.0 + 11.0;
        constexpr double kRadioPaddingBottom = 21.0;
        constexpr double kRadioPaddingHorizontal = 37.0;
        std::size_t candidate = 0;
        for (const HudLineSpec& line : scene.lines) {
            if (line.opacity <= 0.0 || line.text.empty()) {
                continue;
            }
            const std::shared_ptr<const LineLayout>& line_layout = line_layouts[candidate++];
            if (line_layout == nullptr) {
                continue;
            }
            const double origin_x = line_origin_x(line, line_layout->width);
            const double origin_y = stage.offset_y + line.design_baseline_y * scale;
            const double font_size = line.design_font_size * scale;
            const double line_box_height = font_size * kRadioLineHeight;
            const double line_box_top = origin_y - line_box_height / 2.0 -
                                        font_size * kMapleBaselineBelowCenter;
            text_left = std::min(text_left, origin_x);
            text_right = std::max(text_right, origin_x + line_layout->width);
            paragraph_top = std::min(paragraph_top, line_box_top);
            paragraph_bottom = std::max(paragraph_bottom, line_box_top + line_box_height);
        }
        if (std::isfinite(text_left) && std::isfinite(paragraph_top) &&
            std::isfinite(text_right) && std::isfinite(paragraph_bottom)) {
            backdrop.left = text_left - kRadioPaddingHorizontal * scale;
            backdrop.top = paragraph_top - kRadioAboveParagraphs * scale;
            backdrop.right = text_right + kRadioPaddingHorizontal * scale;
            backdrop.bottom = paragraph_bottom + kRadioPaddingBottom * scale;
            const RenderOutcome backdrop_outcome =
                draw_radio_caption_backdrop(target, backdrop);
            if (backdrop_outcome != RenderOutcome::ok) {
                return backdrop_outcome;
            }
        }
    }
    std::size_t layout_index = 0;
    for (const HudLineSpec& line : scene.lines) {
        if (line.opacity <= 0.0 || line.text.empty()) {
            continue;
        }
        const std::shared_ptr<const LineLayout>& line_layout = line_layouts[layout_index++];
        if (line_layout == nullptr) {
            continue;
        }
        const double origin_x = line_origin_x(line, line_layout->width);
        const double origin_y = stage.offset_y + line.design_baseline_y * scale;
        const RenderOutcome draw_outcome = draw_glyph_runs(
            target,
            *line_layout,
            origin_x,
            origin_y,
            line.color,
            line.opacity,
            shadow);
        if (draw_outcome != RenderOutcome::ok) {
            return draw_outcome;
        }
        drew_any = true;
    }
    return drew_any ? RenderOutcome::ok : RenderOutcome::failed;
}

OffscreenFrame NativeTextRenderer::render_offscreen(
    const MapleFont&,
    const LineLayout& layout,
    std::uint32_t width,
    std::uint32_t height,
    double origin_x,
    double origin_y,
    std::uint32_t text_color,
    double opacity,
    const std::filesystem::path& png_path,
    const TextShadowStyle& shadow,
    const RadioCaptionBackdrop& backdrop) const {
    if (layout.native_font_face == nullptr) {
        return empty_frame(width, height);
    }
    return render_warp_offscreen(width, height, png_path, [&](ID2D1DeviceContext* target) {
        if (clear_target(target) != RenderOutcome::ok) {
            return RenderOutcome::failed;
        }
        if (backdrop.right > backdrop.left && backdrop.bottom > backdrop.top) {
            const RenderOutcome backdrop_outcome =
                draw_radio_caption_backdrop(target, backdrop);
            if (backdrop_outcome != RenderOutcome::ok) {
                return backdrop_outcome;
            }
        }
        return draw_glyph_runs(
            target, layout, origin_x, origin_y, text_color, opacity, shadow);
    });
}

OffscreenFrame NativeTextRenderer::render_scene_offscreen(
    TextLayoutCache& layouts,
    const HudScene& scene,
    std::uint32_t width,
    std::uint32_t height,
    const std::filesystem::path& png_path) const {
    return render_warp_offscreen(width, height, png_path, [&](ID2D1DeviceContext* target) {
        return draw_scene(target, layouts, scene, width, height);
    });
}

}  // namespace leonidaradio::hud
