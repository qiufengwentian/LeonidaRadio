#include "leonidaradio/hud/render.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace leonidaradio::hud {

namespace {

using Microsoft::WRL::ComPtr;

class ScopedCom {
public:
    ScopedCom() {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        owned_ = SUCCEEDED(result);
    }
    ~ScopedCom() {
        if (owned_) {
            CoUninitialize();
        }
    }
    ScopedCom(const ScopedCom&) = delete;
    ScopedCom& operator=(const ScopedCom&) = delete;

private:
    bool owned_ = false;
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

}  // namespace

NativeTextRenderer::NativeTextRenderer() = default;
NativeTextRenderer::~NativeTextRenderer() = default;

bool NativeTextRenderer::draw_glyph_runs(
    void* render_target,
    const LineLayout& layout,
    double origin_x,
    double origin_y,
    std::uint32_t text_color,
    double opacity) const {
    auto* target = static_cast<ID2D1RenderTarget*>(render_target);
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

OffscreenFrame NativeTextRenderer::render_offscreen(
    const MapleFont&,
    const LineLayout& layout,
    std::uint32_t width,
    std::uint32_t height,
    double origin_x,
    double origin_y,
    std::uint32_t text_color,
    double opacity,
    const std::filesystem::path& png_path) const {
    OffscreenFrame frame;
    if (width == 0 || height == 0) {
        return frame;
    }
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.premultiplied_bgra.assign(static_cast<std::size_t>(frame.stride) * height, 0);
    if (layout.native_font_face == nullptr) {
        return frame;
    }
    const ScopedCom com;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wic)))) {
        return frame;
    }
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(wic->CreateBitmap(
            width,
            height,
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad,
            bitmap.GetAddressOf()))) {
        return frame;
    }
    ComPtr<ID2D1Factory> d2d_factory;
    if (FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory),
            reinterpret_cast<void**>(d2d_factory.GetAddressOf())))) {
        return frame;
    }
    const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(d2d_factory->CreateWicBitmapRenderTarget(bitmap.Get(), properties, target.GetAddressOf()))) {
        return frame;
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0.0f));
    (void)draw_glyph_runs(
        target.Get(),
        layout,
        origin_x,
        origin_y,
        text_color,
        opacity);
    if (FAILED(target->EndDraw())) {
        return frame;
    }
    ComPtr<IWICBitmapLock> lock;
    WICRect rectangle{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
    if (FAILED(bitmap->Lock(&rectangle, WICBitmapLockRead, lock.GetAddressOf()))) {
        return frame;
    }
    UINT buffer_size = 0;
    BYTE* buffer = nullptr;
    UINT stride = 0;
    if (FAILED(lock->GetDataPointer(&buffer_size, &buffer)) ||
        FAILED(lock->GetStride(&stride)) ||
        buffer == nullptr ||
        buffer_size < frame.premultiplied_bgra.size() ||
        stride < frame.stride) {
        return frame;
    }
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(
            frame.premultiplied_bgra.data() + static_cast<std::size_t>(row) * frame.stride,
            buffer + static_cast<std::size_t>(row) * stride,
            frame.stride);
    }
    if (!png_path.empty()) {
        save_png(wic.Get(), bitmap.Get(), png_path);
    }
    return frame;
}

}  // namespace leonidaradio::hud
