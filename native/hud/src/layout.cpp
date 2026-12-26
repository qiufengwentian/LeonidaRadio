#include "leonidaradio/hud/layout.hpp"

#include <windows.h>
#include <dwrite_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace leonidaradio::hud {

DesignStage fit_design_stage(double viewport_width, double viewport_height) noexcept {
    if (!std::isfinite(viewport_width) || !std::isfinite(viewport_height) ||
        viewport_width <= 0.0 || viewport_height <= 0.0) {
        return {};
    }
    DesignStage stage;
    stage.scale = std::min(viewport_width / 1920.0, viewport_height / 1080.0);
    if (!std::isfinite(stage.scale) || stage.scale <= 0.0) {
        return {};
    }
    // Match demos/hud/hud.js fitStage(): the scaled 1920x1080 stage is
    // centered and placed at whole device pixels. Scale itself is never
    // rounded, so glyph sizes remain proportional across viewports.
    stage.offset_x = std::round((viewport_width - 1920.0 * stage.scale) / 2.0);
    stage.offset_y = std::round((viewport_height - 1080.0 * stage.scale) / 2.0);
    return stage;
}

namespace {

using Microsoft::WRL::ComPtr;

bool is_han(char32_t code_point) {
    return (code_point >= 0x3400u && code_point <= 0x4DBFu) ||
           (code_point >= 0x4E00u && code_point <= 0x9FFFu) ||
           (code_point >= 0xF900u && code_point <= 0xFAFFu) ||
           (code_point >= 0x20000u && code_point <= 0x3134Fu);
}

bool is_combining_or_variation(char32_t code_point) {
    return (code_point >= 0x0300u && code_point <= 0x036Fu) ||
           (code_point >= 0xFE00u && code_point <= 0xFE0Fu) ||
           (code_point >= 0x20000u && code_point <= 0x323AFu);
}

std::wstring utf16_from_utf32(std::u32string_view value) {
    std::wstring output;
    for (const char32_t code_point : value) {
        if (code_point <= 0xFFFFu) {
            output.push_back(static_cast<wchar_t>(code_point));
        } else {
            const char32_t offset = code_point - 0x10000u;
            output.push_back(static_cast<wchar_t>(0xD800u + (offset >> 10)));
            output.push_back(static_cast<wchar_t>(0xDC00u + (offset & 0x3FFu)));
        }
    }
    return output;
}

std::u32string utf32_from_utf16(std::wstring_view value) {
    std::u32string output;
    for (std::size_t index = 0; index < value.size();) {
        const wchar_t first = value[index++];
        if (first >= 0xD800 && first <= 0xDBFF && index < value.size()) {
            const wchar_t second = value[index];
            if (second >= 0xDC00 && second <= 0xDFFF) {
                ++index;
                output.push_back(0x10000u + ((static_cast<char32_t>(first) - 0xD800u) << 10) +
                                 (static_cast<char32_t>(second) - 0xDC00u));
                continue;
            }
        }
        output.push_back(static_cast<char32_t>(first));
    }
    return output;
}

struct RawToken {
    std::wstring text;
    std::vector<std::uint16_t> glyphs;
    std::vector<double> advances;
    std::vector<double> offsets_x;
    std::vector<double> offsets_y;
    double advance = 0.0;
    bool han = false;
    bool has_ink = false;
    double ink_left = 0.0;
    double ink_width = 0.0;
    double ink_top = 0.0;
    double ink_bottom = 0.0;
    DWRITE_SCRIPT_ANALYSIS script{};
};

struct CompressedToken {
    double advance = 0.0;
    double origin_x = 0.0;
};

struct TextAnalysisSource final : IDWriteTextAnalysisSource {
    std::wstring text;
    std::wstring locale = L"zh-CN";
    LONG reference_count = 1;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteTextAnalysisSource)) {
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
    HRESULT STDMETHODCALLTYPE GetTextAtPosition(
        UINT32 text_position,
        WCHAR const** text_string,
        UINT32* text_length) override {
        if (text_position >= text.size()) {
            *text_string = nullptr;
            *text_length = 0;
            return S_OK;
        }
        *text_string = text.data() + text_position;
        *text_length = static_cast<UINT32>(text.size() - text_position);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextBeforePosition(
        UINT32 text_position,
        WCHAR const** text_string,
        UINT32* text_length) override {
        if (text_position == 0 || text_position > text.size()) {
            *text_string = nullptr;
            *text_length = 0;
            return S_OK;
        }
        *text_string = text.data();
        *text_length = text_position;
        return S_OK;
    }
    DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }
    HRESULT STDMETHODCALLTYPE GetLocaleName(
        UINT32 text_position,
        UINT32* text_length,
        WCHAR const** locale_name) override {
        *text_length = text_position < text.size() ? static_cast<UINT32>(text.size() - text_position) : 0;
        *locale_name = locale.c_str();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNumberSubstitution(
        UINT32 text_position,
        UINT32* text_length,
        IDWriteNumberSubstitution** number_substitution) override {
        *text_length = text_position < text.size() ? static_cast<UINT32>(text.size() - text_position) : 0;
        *number_substitution = nullptr;
        return S_OK;
    }
};

struct ScriptAnalysisSink final : IDWriteTextAnalysisSink {
    std::vector<DWRITE_SCRIPT_ANALYSIS> scripts;
    LONG reference_count = 1;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteTextAnalysisSink)) {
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
    HRESULT STDMETHODCALLTYPE SetScriptAnalysis(
        UINT32 text_position,
        UINT32 text_length,
        DWRITE_SCRIPT_ANALYSIS const* script_analysis) override {
        if (scripts.size() < text_position + text_length) {
            scripts.resize(text_position + text_length);
        }
        for (UINT32 index = 0; index < text_length; ++index) {
            scripts[text_position + index] = *script_analysis;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLineBreakpoints(
        UINT32,
        UINT32,
        DWRITE_LINE_BREAKPOINT const*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetBidiLevel(UINT32, UINT32, UINT8, UINT8) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetNumberSubstitution(
        UINT32,
        UINT32,
        IDWriteNumberSubstitution*) override {
        return S_OK;
    }
};

struct ShapedToken {
    std::vector<std::uint16_t> glyphs;
    std::vector<double> advances;
    std::vector<double> offsets_x;
    std::vector<double> offsets_y;
    double advance = 0.0;
};

struct Shaper {
    ComPtr<IDWriteTextAnalyzer> analyzer;
    std::wstring locale = L"zh-CN";

    Shaper() {
        ComPtr<IDWriteFactory> factory;
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(factory.GetAddressOf())))) {
            return;
        }
        if (FAILED(factory->CreateTextAnalyzer(analyzer.GetAddressOf()))) {
            return;
        }
    }

    bool ready() const noexcept {
        return analyzer != nullptr;
    }

    std::vector<DWRITE_SCRIPT_ANALYSIS> analyze(const std::wstring& text) const {
        std::vector<DWRITE_SCRIPT_ANALYSIS> scripts(text.size());
        if (!ready() || text.empty()) {
            return scripts;
        }
        ComPtr<TextAnalysisSource> source(new TextAnalysisSource());
        source->text = text;
        source->locale = locale;
        ComPtr<ScriptAnalysisSink> sink(new ScriptAnalysisSink());
        if (SUCCEEDED(analyzer->AnalyzeScript(
                source.Get(), 0, static_cast<UINT32>(text.size()), sink.Get()))) {
            scripts = std::move(sink->scripts);
            scripts.resize(text.size());
        }
        return scripts;
    }

    ShapedToken shape(const std::wstring& text, IDWriteFontFace* face, double font_size,
                      DWRITE_SCRIPT_ANALYSIS script) const {
        ShapedToken result;
        if (!ready() || text.empty() || face == nullptr) {
            return result;
        }
        const UINT32 length = static_cast<UINT32>(text.size());
        const UINT32 max_glyphs = std::max<UINT32>(length * 3, 8);
        std::vector<UINT16> cluster_map(length);
        std::vector<DWRITE_SHAPING_TEXT_PROPERTIES> text_props(length);
        std::vector<UINT16> glyphs(max_glyphs);
        std::vector<DWRITE_SHAPING_GLYPH_PROPERTIES> glyph_props(max_glyphs);
        UINT32 actual = 0;
        if (FAILED(analyzer->GetGlyphs(
                text.c_str(), length, face, FALSE, FALSE, &script, locale.c_str(),
                nullptr, nullptr, nullptr, 0,
                max_glyphs, cluster_map.data(), text_props.data(),
                glyphs.data(), glyph_props.data(), &actual))) {
            return result;
        }
        glyphs.resize(actual);
        glyph_props.resize(actual);
        std::vector<FLOAT> advances(actual);
        std::vector<DWRITE_GLYPH_OFFSET> offsets(actual);
        if (FAILED(analyzer->GetGlyphPlacements(
                text.c_str(), cluster_map.data(), text_props.data(), length,
                glyphs.data(), glyph_props.data(), actual, face,
                static_cast<FLOAT>(font_size), FALSE, FALSE, &script, locale.c_str(),
                nullptr, nullptr, 0, advances.data(), offsets.data()))) {
            return result;
        }
        result.glyphs = std::move(glyphs);
        result.advances.reserve(actual);
        result.offsets_x.reserve(actual);
        result.offsets_y.reserve(actual);
        for (UINT32 index = 0; index < actual; ++index) {
            result.advances.push_back(static_cast<double>(advances[index]));
            result.offsets_x.push_back(static_cast<double>(offsets[index].advanceOffset));
            result.offsets_y.push_back(static_cast<double>(offsets[index].ascenderOffset));
            result.advance += static_cast<double>(advances[index]);
        }
        return result;
    }
};

std::vector<RawToken> tokenize_line(const std::wstring& text, const Shaper& shaper) {
    std::vector<RawToken> tokens;
    const std::u32string codepoints = utf32_from_utf16(text);
    const auto scripts = shaper.analyze(text);
    std::size_t utf16_cursor = 0;
    for (std::size_t index = 0; index < codepoints.size();) {
        const char32_t first = codepoints[index];
        if (is_han(first)) {
            std::size_t end = index + 1;
            while (end < codepoints.size() &&
                   is_combining_or_variation(codepoints[end]) &&
                   !(codepoints[end] >= 0x20000u && codepoints[end] <= 0x323AFu)) {
                ++end;
            }
            const std::u32string cluster = codepoints.substr(index, end - index);
            const std::wstring cluster_text = utf16_from_utf32(cluster);
            DWRITE_SCRIPT_ANALYSIS script{};
            if (utf16_cursor < scripts.size()) {
                script = scripts[utf16_cursor];
            }
            RawToken token;
            token.text = cluster_text;
            token.han = true;
            token.script = script;
            tokens.push_back(std::move(token));
            utf16_cursor += cluster_text.size();
            index = end;
            continue;
        }
        std::size_t end = index + 1;
        while (end < codepoints.size() && !is_han(codepoints[end])) {
            ++end;
        }
        const std::wstring run = utf16_from_utf32(codepoints.substr(index, end - index));
        RawToken token;
        token.text = run;
        if (utf16_cursor < scripts.size()) {
            token.script = scripts[utf16_cursor];
        }
        tokens.push_back(std::move(token));
        utf16_cursor += run.size();
        index = end;
    }
    return tokens;
}

}  // namespace

struct TextLayoutCache::Impl {
    const MapleFont* font = nullptr;
    std::size_t capacity = 256;
    std::size_t compressed_capacity = 4096;
    Shaper shaper;
    LayoutStatistics stats;
    std::uint64_t sequence = 0;

    struct RawKey {
        std::wstring content;
        double font_size = 0.0;
        std::uint32_t script = 0;
        std::uint32_t shapes = 0;
        auto operator<=>(const RawKey&) const = default;
    };
    struct LineKey {
        std::wstring content;
        double font_size = 0.0;
        int spacing_percent = 0;
        double minimum_gap_em = 0.0;
        auto operator<=>(const LineKey&) const = default;
    };

    struct RawCached {
        RawToken token;
        std::uint64_t use_tick = 0;
    };
    struct CompressedCached {
        CompressedToken token;
        std::uint64_t use_tick = 0;
    };
    std::map<RawKey, RawCached> raw_cache;
    // Keyed by the full shaped cluster (including bit-exact shaping values),
    // so compression is per Han cluster and the node clips at its own side
    // bearings while the cluster origin remains the direct metric center.
    std::map<std::wstring, CompressedCached> compressed_cache;
    struct CachedLine {
        std::shared_ptr<const LineLayout> layout;
        std::uint64_t use_tick = 0;
    };
    std::map<LineKey, CachedLine> lines;
    std::uint64_t use_clock = 0;

    RawToken shape_token(const RawToken& source, const TextStyle& style) {
        RawKey key{source.text, style.font_size,
                   static_cast<std::uint32_t>(source.script.script),
                   static_cast<std::uint32_t>(source.script.shapes)};
        const auto found = raw_cache.find(key);
        if (found != raw_cache.end()) {
            found->second.use_tick = ++use_clock;
            return found->second.token;
        }
        RawToken token = source;
        IDWriteFontFace* face = static_cast<IDWriteFontFace*>(font->native_face());
        const ShapedToken shaped = shaper.shape(token.text, face, style.font_size, token.script);
        token.glyphs = shaped.glyphs;
        token.advances = shaped.advances;
        token.offsets_x = shaped.offsets_x;
        token.offsets_y = shaped.offsets_y;
        token.advance = shaped.advance;
        bool has_ink = false;
        if (token.han) {
            const std::u32string cluster = utf32_from_utf16(token.text);
            const HanGlyphMetrics metrics = font->measure_han_glyph(cluster);
            token.ink_left = metrics.left * style.font_size;
            token.ink_width = metrics.width * style.font_size;
            token.ink_top = metrics.top * style.font_size;
            token.ink_bottom = (metrics.top + metrics.height) * style.font_size;
            has_ink = metrics.width > 0.0 || metrics.height > 0.0;
        } else {
            // Shaping may substitute glyphs, add marks, or apply GPOS offsets.
            // Take each final glyph's real outline and fold in its placement
            // relative to the token origin. DWRITE_GLYPH_OFFSET uses positive
            // y upward, while layout coordinates are positive downward.
            double pen_x = 0.0;
            double top = std::numeric_limits<double>::infinity();
            double bottom = -std::numeric_limits<double>::infinity();
            for (std::size_t index = 0; index < token.glyphs.size(); ++index) {
                const GlyphInkBounds ink = font->measure_glyph(token.glyphs[index]);
                if (ink.has_ink) {
                    const double offset_x =
                        index < token.offsets_x.size() ? token.offsets_x[index] : 0.0;
                    const double offset_y =
                        index < token.offsets_y.size() ? token.offsets_y[index] : 0.0;
                    const double glyph_origin_x = pen_x + offset_x;
                    // DWRITE_GLYPH_OFFSET moves glyphs up for positive
                    // ascenderOffset. Layout y grows downward.
                    top = std::min(top, (ink.top * style.font_size) - offset_y);
                    bottom = std::max(bottom, (ink.bottom * style.font_size) - offset_y);
                    token.ink_left = has_ink
                        ? std::min(token.ink_left, glyph_origin_x + ink.left * style.font_size)
                        : glyph_origin_x + ink.left * style.font_size;
                    has_ink = true;
                }
                pen_x += index < token.advances.size() ? token.advances[index] : 0.0;
            }
            if (has_ink) {
                token.ink_top = top;
                token.ink_bottom = bottom;
            }
        }
        token.has_ink = has_ink;
        ++stats.shaping_token_builds;
        if (raw_cache.size() >= capacity) {
            auto oldest = raw_cache.begin();
            for (auto current = raw_cache.begin(); current != raw_cache.end(); ++current) {
                if (current->second.use_tick < oldest->second.use_tick) {
                    oldest = current;
                }
            }
            raw_cache.erase(oldest);
        }
        auto inserted = raw_cache.emplace(std::move(key), RawCached{token, ++use_clock});
        stats.raw_cache_entries = raw_cache.size();
        return inserted.first->second.token;
    }

    CompressedToken compressed_han(const RawToken& token, const TextStyle& style) {
        std::wstring identity;
        identity.reserve(token.glyphs.size() * 40 + 40);
        const auto append_bits = [&identity](double value) {
            const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
            for (unsigned shift = 0; shift < 64; shift += 16) {
                identity.push_back(static_cast<wchar_t>((bits >> shift) & 0xFFFFu));
            }
        };
        for (std::size_t index = 0; index < token.glyphs.size(); ++index) {
            identity.push_back(static_cast<wchar_t>(token.glyphs[index]));
            const double advance = index < token.advances.size() ? token.advances[index] : 0.0;
            const double offset_x = index < token.offsets_x.size() ? token.offsets_x[index] : 0.0;
            const double offset_y = index < token.offsets_y.size() ? token.offsets_y[index] : 0.0;
            append_bits(advance);
            append_bits(offset_x);
            append_bits(offset_y);
        }
        identity.push_back(static_cast<wchar_t>(static_cast<std::uint16_t>(style.spacing_percent + 50)));
        append_bits(style.minimum_gap_em);
        append_bits(style.font_size);
        const std::wstring& key = identity;
        const auto found = compressed_cache.find(key);
        if (found != compressed_cache.end()) {
            found->second.use_tick = ++use_clock;
            return found->second.token;
        }
        const double compression = std::clamp(-style.spacing_percent, 0, 50) / 100.0;
        const double minimum_gap = style.minimum_gap_em * style.font_size;
        CompressedToken result;
        result.advance = token.advance;
        const double original = token.advance;
        const double ink = token.ink_width;
        const double side_bearing = std::max(0.0, original - ink);
        if (style.spacing_percent == 0) {
            result.advance = original;
            result.origin_x = 0.0;
        } else {
            result.advance =
                std::min(original, std::max(ink + minimum_gap, original - compression * side_bearing));
            result.origin_x = (result.advance - ink) / 2.0 - token.ink_left;
        }
        ++stats.compressed_han_builds;
        if (compressed_cache.size() >= compressed_capacity) {
            auto oldest = compressed_cache.begin();
            for (auto current = compressed_cache.begin(); current != compressed_cache.end(); ++current) {
                if (current->second.use_tick < oldest->second.use_tick) {
                    oldest = current;
                }
            }
            compressed_cache.erase(oldest);
        }
        compressed_cache.emplace(identity, CompressedCached{result, ++use_clock});
        stats.compressed_cache_entries = compressed_cache.size();
        return result;
    }

    std::shared_ptr<const LineLayout> build(const std::wstring& text, const TextStyle& style) {
        const std::vector<RawToken> prototypes = tokenize_line(text, shaper);
        std::vector<RawToken> raw;
        raw.reserve(prototypes.size());
        for (const RawToken& prototype : prototypes) {
            raw.push_back(shape_token(prototype, style));
        }
        auto layout = std::make_shared<LineLayout>();
        layout->text = text;
        layout->style = style;
        layout->native_font_face = font->native_face();
        layout->build_sequence = ++sequence;
        double pen_x = 0.0;
        double min_y = std::numeric_limits<double>::infinity();
        double max_y = -std::numeric_limits<double>::infinity();
        for (std::size_t index = 0; index < raw.size(); ++index) {
            const RawToken& token = raw[index];
            CompressedToken positioning{token.advance, 0.0};
            if (token.han) {
                positioning = compressed_han(token, style);
            }
            PositionedGlyphRun run;
            run.x = pen_x + positioning.origin_x;
            run.y = 0.0;
            run.advance = positioning.advance;
            run.font_size = style.font_size;
            run.glyph_indices = token.glyphs;
            run.glyph_advances = token.advances;
            run.glyph_offsets_x = token.offsets_x;
            run.glyph_offsets_y = token.offsets_y;
            if (token.han) {
                for (double& offset : run.glyph_offsets_x) {
                    offset += positioning.origin_x;
                }
                run.x = pen_x;
                min_y = std::min(min_y, token.ink_top);
                max_y = std::max(max_y, token.ink_bottom);
            } else {
                if (token.has_ink) {
                    min_y = std::min(min_y, token.ink_top);
                    max_y = std::max(max_y, token.ink_bottom);
                }
            }
            layout->runs.push_back(std::move(run));
            pen_x += positioning.advance;
        }
        layout->width = pen_x;
        layout->right = pen_x;
        if (std::isfinite(min_y)) {
            layout->top = min_y;
            layout->bottom = max_y;
            layout->height = max_y - min_y;
        }
        return layout;
    }
};

TextLayoutCache::TextLayoutCache(const MapleFont& font, std::size_t capacity)
    : impl_(std::make_unique<Impl>()) {
    impl_->font = &font;
    impl_->capacity = capacity == 0 ? 1 : capacity;
}

TextLayoutCache::~TextLayoutCache() = default;

std::shared_ptr<const LineLayout> TextLayoutCache::layout_line(
    const std::wstring& text,
    const TextStyle& style) {
    const TextStyle normalized{.font_size = style.font_size,
                               .spacing_percent = std::clamp(style.spacing_percent, -50, 0),
                               .minimum_gap_em = style.minimum_gap_em,
                               .text_color = 0};
    Impl::LineKey key{text, normalized.font_size, normalized.spacing_percent, normalized.minimum_gap_em};
    const auto found = impl_->lines.find(key);
    if (found != impl_->lines.end()) {
        found->second.use_tick = ++impl_->use_clock;
        ++impl_->stats.cache_hits;
        return found->second.layout;
    }
    std::string rebuild_reason = "content";
    if (impl_->stats.line_layout_builds == 0) {
        rebuild_reason = "initial";
    } else {
        const Impl::LineKey* closest = nullptr;
        std::uint64_t closest_use_tick = 0;
        int fewest_changes = 4;
        for (const auto& [cached_key, cached] : impl_->lines) {
            if (cached_key.content != key.content) {
                continue;
            }
            const int changes =
                static_cast<int>(cached_key.font_size != key.font_size) +
                static_cast<int>(cached_key.spacing_percent != key.spacing_percent) +
                static_cast<int>(cached_key.minimum_gap_em != key.minimum_gap_em);
            if (changes < fewest_changes ||
                (changes == fewest_changes && cached.use_tick > closest_use_tick)) {
                fewest_changes = changes;
                closest = &cached_key;
                closest_use_tick = cached.use_tick;
            }
        }
        if (closest != nullptr) {
            if (closest->font_size != key.font_size) {
                rebuild_reason = "font_size";
            } else if (closest->spacing_percent != key.spacing_percent) {
                rebuild_reason = "spacing";
            } else if (closest->minimum_gap_em != key.minimum_gap_em) {
                rebuild_reason = "constraint";
            }
        }
    }
    auto layout = impl_->build(text, normalized);
    impl_->stats.last_rebuild_reason = rebuild_reason;
    ++impl_->stats.line_layout_builds;
    if (impl_->lines.size() >= impl_->capacity) {
        auto oldest = impl_->lines.begin();
        for (auto current = impl_->lines.begin(); current != impl_->lines.end(); ++current) {
            if (current->second.use_tick < oldest->second.use_tick) {
                oldest = current;
            }
        }
        impl_->lines.erase(oldest);
    }
    const std::shared_ptr<const LineLayout> result = layout;
    impl_->lines.emplace(key, Impl::CachedLine{std::move(layout), ++impl_->use_clock});
    impl_->stats.cache_entries = impl_->lines.size();
    impl_->stats.raw_cache_entries = impl_->raw_cache.size();
    impl_->stats.compressed_cache_entries = impl_->compressed_cache.size();
    return result;
}

const LayoutStatistics& TextLayoutCache::statistics() const noexcept {
    return impl_->stats;
}

}  // namespace leonidaradio::hud
