#include "leonidaradio/hud/font.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace leonidaradio::hud {

namespace {

using Microsoft::WRL::ComPtr;

bool file_exists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::string utf8_from_wide(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string output(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), size, nullptr, nullptr);
    return output;
}

std::u32string decode_utf8(std::string_view value) {
    std::u32string output;
    for (size_t index = 0; index < value.size();) {
        const unsigned char first = static_cast<unsigned char>(value[index]);
        char32_t code_point = 0xFFFD;
        size_t length = 1;
        if (first < 0x80) {
            code_point = first;
        } else if ((first & 0xE0) == 0xC0 && index + 1 < value.size()) {
            code_point = static_cast<char32_t>(first & 0x1F) << 6;
            code_point |= static_cast<unsigned char>(value[index + 1]) & 0x3F;
            length = 2;
        } else if ((first & 0xF0) == 0xE0 && index + 2 < value.size()) {
            code_point = static_cast<char32_t>(first & 0x0F) << 12;
            code_point |= (static_cast<unsigned char>(value[index + 1]) & 0x3F) << 6;
            code_point |= static_cast<unsigned char>(value[index + 2]) & 0x3F;
            length = 3;
        } else if ((first & 0xF8) == 0xF0 && index + 3 < value.size()) {
            code_point = static_cast<char32_t>(first & 0x07) << 18;
            code_point |= (static_cast<unsigned char>(value[index + 1]) & 0x3F) << 12;
            code_point |= (static_cast<unsigned char>(value[index + 2]) & 0x3F) << 6;
            code_point |= static_cast<unsigned char>(value[index + 3]) & 0x3F;
            length = 4;
        }
        output.push_back(code_point);
        index += length;
    }
    return output;
}

std::string localized_name(IDWriteFontFace3* face, DWRITE_INFORMATIONAL_STRING_ID id) {
    ComPtr<IDWriteLocalizedStrings> strings;
    BOOL exists = FALSE;
    if (FAILED(face->GetInformationalStrings(id, strings.GetAddressOf(), &exists)) ||
        !exists || strings == nullptr || strings->GetCount() == 0) {
        return {};
    }
    UINT32 index = 0;
    BOOL found = FALSE;
    if (FAILED(strings->FindLocaleName(L"en-us", &index, &found)) || !found) {
        index = 0;
    }
    UINT32 length = 0;
    if (FAILED(strings->GetStringLength(index, &length))) {
        return {};
    }
    std::wstring name(length, L'\0');
    if (FAILED(strings->GetString(index, name.data(), length + 1))) {
        return {};
    }
    return utf8_from_wide(name);
}

struct OutlineBoundsSink final : ID2D1SimplifiedGeometrySink {
    LONG reference_count = 1;
    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();
    bool has_points = false;
    double current_x = 0.0;
    double current_y = 0.0;

    void include(float x, float y) noexcept {
        has_points = true;
        current_x = static_cast<double>(x);
        current_y = static_cast<double>(y);
        min_x = std::min(min_x, current_x);
        max_x = std::max(max_x, current_x);
        min_y = std::min(min_y, current_y);
        max_y = std::max(max_y, current_y);
    }

    void include_cubic(float c1x, float c1y, float c2x, float c2y, float x, float y) noexcept {
        const double p0 = current_x;
        const double p1 = static_cast<double>(c1x);
        const double p2 = static_cast<double>(c2x);
        const double p3 = static_cast<double>(x);
        const double q0 = current_y;
        const double q1 = static_cast<double>(c1y);
        const double q2 = static_cast<double>(c2y);
        const double q3 = static_cast<double>(y);
        include(x, y);
        const auto include_extrema = [](double a, double b, double c, double d, auto&& take) {
            // Derivative of a cubic Bezier: 3 * (v0*t^2 + v1*t + v2).
            const double v0 = -a + 3.0 * b - 3.0 * c + d;
            const double v1 = 2.0 * (a - 2.0 * b + c);
            const double v2 = b - a;
            const auto evaluate = [&](double t) {
                const double u = 1.0 - t;
                return u * u * u * a + 3.0 * u * u * t * b +
                       3.0 * u * t * t * c + t * t * t * d;
            };
            if (std::abs(v0) < 1e-12) {
                if (std::abs(v1) < 1e-12) {
                    return;
                }
                const double t = -v2 / v1;
                if (t > 0.0 && t < 1.0) {
                    take(evaluate(t));
                }
                return;
            }
            const double discriminant = v1 * v1 - 4.0 * v0 * v2;
            if (discriminant < 0.0) {
                return;
            }
            const double root = std::sqrt(discriminant);
            for (const double t : {(-v1 + root) / (2.0 * v0), (-v1 - root) / (2.0 * v0)}) {
                if (t > 0.0 && t < 1.0) {
                    take(evaluate(t));
                }
            }
        };
        include_extrema(p0, p1, p2, p3, [this](double value) {
            min_x = std::min(min_x, value);
            max_x = std::max(max_x, value);
        });
        include_extrema(q0, q1, q2, q3, [this](double value) {
            min_y = std::min(min_y, value);
            max_y = std::max(max_y, value);
        });
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID2D1SimplifiedGeometrySink)) {
            *object = this;
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&reference_count));
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&reference_count);
        if (count == 0) {
            delete this;
        }
        return static_cast<ULONG>(count);
    }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F start, D2D1_FIGURE_BEGIN) override {
        include(start.x, start.y);
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 count) override {
        for (UINT32 index = 0; index < count; ++index) {
            include(points[index].x, points[index].y);
        }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* segments, UINT32 count) override {
        for (UINT32 index = 0; index < count; ++index) {
            include_cubic(
                segments[index].point1.x,
                segments[index].point1.y,
                segments[index].point2.x,
                segments[index].point2.y,
                segments[index].point3.x,
                segments[index].point3.y);
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {}
    HRESULT STDMETHODCALLTYPE Close() override {
        return S_OK;
    }
};

}  // namespace

struct MapleFont::Impl {
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFontFile> font_file;
    ComPtr<IDWriteFontFace> face;
    ComPtr<IDWriteFontFace3> face3;
    FontIdentity identity;
    DWRITE_FONT_METRICS metrics{};
};

MapleFont::MapleFont(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
MapleFont::~MapleFont() = default;
MapleFont::MapleFont(MapleFont&& other) noexcept = default;
MapleFont& MapleFont::operator=(MapleFont&& other) noexcept = default;

FontLoadError MapleFont::open(
    const std::wstring& absolute_font_path,
    const std::wstring& expected_family,
    std::string_view required_sample_utf8,
    std::unique_ptr<MapleFont>& out) {
    out.reset();
    if (!file_exists(absolute_font_path)) {
        return FontLoadError::file_not_found;
    }

    auto impl = std::make_unique<Impl>();
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_ISOLATED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(impl->factory.GetAddressOf())))) {
        return FontLoadError::factory_unavailable;
    }
    if (FAILED(impl->factory->CreateFontFileReference(
            absolute_font_path.c_str(), nullptr, impl->font_file.GetAddressOf()))) {
        return FontLoadError::unsupported_file;
    }

    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE file_type = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE face_type = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32 face_count = 0;
    if (FAILED(impl->font_file->Analyze(&supported, &file_type, &face_type, &face_count)) ||
        !supported || face_count == 0) {
        return FontLoadError::unsupported_file;
    }
    IDWriteFontFile* files[1] = {impl->font_file.Get()};
    if (FAILED(impl->factory->CreateFontFace(
            face_type, 1, files, 0, DWRITE_FONT_SIMULATIONS_NONE, impl->face.GetAddressOf()))) {
        return FontLoadError::invalid_face;
    }

    impl->face->GetMetrics(&impl->metrics);
    if (impl->metrics.designUnitsPerEm == 0 || impl->face->GetGlyphCount() == 0 ||
        FAILED(impl->face.As(&impl->face3))) {
        return FontLoadError::invalid_face;
    }
    impl->identity.family_name =
        localized_name(impl->face3.Get(), DWRITE_INFORMATIONAL_STRING_WIN32_FAMILY_NAMES);
    impl->identity.face_name =
        localized_name(impl->face3.Get(), DWRITE_INFORMATIONAL_STRING_WIN32_SUBFAMILY_NAMES);
    if (impl->identity.family_name.empty()) {
        return FontLoadError::invalid_face;
    }
    if (impl->identity.family_name != utf8_from_wide(expected_family)) {
        return FontLoadError::family_mismatch;
    }
    impl->identity.face_count = face_count;
    impl->identity.design_units_per_em = impl->metrics.designUnitsPerEm;

    for (const char32_t code_point : decode_utf8(required_sample_utf8)) {
        if (code_point == U'\n' || code_point == U'\r') {
            continue;
        }
        const UINT32 characters[1] = {static_cast<UINT32>(code_point)};
        UINT16 glyph = 0;
        if (FAILED(impl->face->GetGlyphIndices(characters, 1, &glyph)) || glyph == 0) {
            return FontLoadError::missing_glyph;
        }
        WORD char_type = 0;
        if (GetStringTypeW(CT_CTYPE1, reinterpret_cast<LPCWCH>(&code_point), 1, &char_type) &&
            (char_type & C1_SPACE) != 0) {
            continue;
        }
        ComPtr<OutlineBoundsSink> sink(new OutlineBoundsSink());
        if (FAILED(impl->face->GetGlyphRunOutline(
                1.0f, &glyph, nullptr, nullptr, 1, FALSE, FALSE, sink.Get())) ||
            !sink->has_points) {
            return FontLoadError::missing_glyph;
        }
    }

    out = std::unique_ptr<MapleFont>(new MapleFont(std::move(impl)));
    return FontLoadError::none;
}

const FontIdentity& MapleFont::identity() const noexcept {
    return impl_->identity;
}

HanGlyphMetrics MapleFont::measure_han_glyph(std::u32string_view grapheme) const {
    HanGlyphMetrics result;
    if (grapheme.empty()) {
        return result;
    }
    std::vector<UINT32> characters;
    characters.reserve(grapheme.size());
    for (const char32_t code_point : grapheme) {
        characters.push_back(static_cast<UINT32>(code_point));
    }
    std::vector<UINT16> glyphs(characters.size());
    if (FAILED(impl_->face->GetGlyphIndices(
            characters.data(), static_cast<UINT32>(characters.size()), glyphs.data()))) {
        return result;
    }
    const UINT32 glyph_count = static_cast<UINT32>(glyphs.size());
    std::vector<DWRITE_GLYPH_METRICS> glyph_metrics(glyph_count);
    if (FAILED(impl_->face->GetDesignGlyphMetrics(glyphs.data(), glyph_count, glyph_metrics.data()))) {
        return result;
    }
    const double units_per_em = static_cast<double>(impl_->metrics.designUnitsPerEm);
    double advance = 0.0;
    for (const DWRITE_GLYPH_METRICS& metric : glyph_metrics) {
        advance += static_cast<double>(metric.advanceWidth) / units_per_em;
    }
    result.advance = advance;

    ComPtr<OutlineBoundsSink> sink(new OutlineBoundsSink());
    if (FAILED(impl_->face->GetGlyphRunOutline(
            1.0f,
            glyphs.data(),
            nullptr,
            nullptr,
            glyph_count,
            FALSE,
            FALSE,
            sink.Get())) ||
        !sink->has_points) {
        return result;
    }
    result.left = sink->min_x;
    result.top = sink->min_y;
    result.width = sink->max_x - sink->min_x;
    result.height = sink->max_y - sink->min_y;
    return result;
}

GlyphInkBounds MapleFont::measure_glyph(std::uint16_t glyph_index) const noexcept {
    GlyphInkBounds result;
    if (glyph_index == 0) {
        return result;
    }
    try {
        DWRITE_GLYPH_METRICS metric{};
        if (FAILED(impl_->face->GetDesignGlyphMetrics(&glyph_index, 1, &metric))) {
            return result;
        }
        const double upem = static_cast<double>(impl_->metrics.designUnitsPerEm);
        result.advance = static_cast<double>(metric.advanceWidth) / upem;
        ComPtr<OutlineBoundsSink> sink(new OutlineBoundsSink());
        if (SUCCEEDED(impl_->face->GetGlyphRunOutline(
                1.0f,
                &glyph_index,
                nullptr,
                nullptr,
                1,
                FALSE,
                FALSE,
                sink.Get())) &&
            sink->has_points) {
            result.left = sink->min_x;
            result.top = sink->min_y;
            result.right = sink->max_x;
            result.bottom = sink->max_y;
            result.has_ink = true;
        }
    } catch (...) {
        return {};
    }
    return result;
}

std::uint16_t MapleFont::glyph_index(std::uint32_t code_point) const {
    const UINT32 characters[1] = {code_point};
    UINT16 glyph = 0;
    if (FAILED(impl_->face->GetGlyphIndices(characters, 1, &glyph))) {
        return 0;
    }
    return glyph;
}

void* MapleFont::native_face() const noexcept {
    return impl_->face.Get();
}

}  // namespace leonidaradio::hud
