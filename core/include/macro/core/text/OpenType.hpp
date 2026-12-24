#pragma once
// OpenType / TrueType fonts without third-party code: outlines (TrueType glyf, CFF incl. CID-keyed), metrics, cmap,
// and shaping (GSUB substitutions: ligatures, contextual alternates...; GPOS positioning: kerning, mark attachment;
// the old 'kern' table as a fallback). Used by the glyph atlas (MSDF) and the UI's text layout.
//
//   auto face = text::FontFace::Load(bytes);               // .ttf / .otf / .ttc (index)
//   std::vector<text::ShapedGlyph> run;
//   text::Shape(*face, "office AV", run);                  // "ffi" ligature, A-V kerning (font units)
//   face->Outline(run[0].glyph, path);                     // moves / lines / quadratics / cubics, font units, y up
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace macro::text {

struct PathCommand {
    enum Kind : std::uint8_t { Move, Line, Quad, Cubic } kind;
    float x, y;            ///< end point
    float x1 = 0, y1 = 0;  ///< control point (Quad, Cubic)
    float x2 = 0, y2 = 0;  ///< second control point (Cubic)
};

struct GlyphBounds { float x0 = 0, y0 = 0, x1 = 0, y1 = 0; bool empty = true; };

constexpr std::uint32_t Tag(const char (&t)[5]) {
    return std::uint32_t(std::uint8_t(t[0])) << 24 | std::uint32_t(std::uint8_t(t[1])) << 16 | std::uint32_t(std::uint8_t(t[2])) << 8 | std::uint8_t(t[3]);
}

class FontFace {
public:
    /// Parses a font (keeps its own copy of the bytes). `index` picks a face of a collection (.ttc / .otc).
    static std::unique_ptr<FontFace> Load(std::span<const std::uint8_t> bytes, int index = 0, std::string* error = nullptr);
    static int FaceCount(std::span<const std::uint8_t> bytes);
    ~FontFace();

    std::uint16_t unitsPerEm = 1000;
    std::int16_t ascender = 0, descender = 0, lineGap = 0; ///< hhea (typo metrics when USE_TYPO_METRICS is set)
    std::uint32_t numGlyphs = 0;
    bool cff = false;                                      ///< outlines are CFF (cubic) rather than glyf (quadratic)
    std::string familyName, styleName;

    std::uint32_t GlyphIndex(std::uint32_t codepoint) const;          ///< 0 = .notdef (not in the font)
    float Advance(std::uint32_t glyph) const;                         ///< horizontal advance, font units
    float LeftSideBearing(std::uint32_t glyph) const;
    bool Outline(std::uint32_t glyph, std::vector<PathCommand>& out) const;
    GlyphBounds Bounds(std::uint32_t glyph) const;
    // ---- colour glyphs (emoji)
    /// A PNG picture for the glyph (CBDT/CBLC: Noto Color Emoji; sbix: Apple Color Emoji), from the strike nearest
    /// to `ppem` pixels per em (the smallest one at least that big). Metrics are pixels of that strike: the bitmap's
    /// left edge at `bearingX` from the pen, its top `bearingY` above the baseline (sbix: `bottomY` is its bottom,
    /// and the height comes from the PNG).
    struct ColorBitmap {
        std::span<const std::uint8_t> png;
        float ppem = 0, bearingX = 0, bearingY = 0, bottomY = 0, advance = 0;
        bool fromBottom = false;
    };
    bool BitmapGlyph(std::uint32_t glyph, float ppem, ColorBitmap& out) const;
    /// COLR v0 layers (bottom first) with CPAL palette 0 colours: 0xRRGGBBAA, or `foreground` for the text colour.
    struct ColorLayer { std::uint32_t glyph = 0, rgba = 0; bool foreground = false; };
    bool ColorLayers(std::uint32_t glyph, std::vector<ColorLayer>& out) const;
    bool HasColorGlyphs() const { return HasTable(Tag("CBDT")) || HasTable(Tag("sbix")) || HasTable(Tag("COLR")); }
    /// 'kern' table pair value (font units); GPOS kerning is applied by Shape().
    float KernTable(std::uint32_t left, std::uint32_t right) const;
    bool HasTable(std::uint32_t tag) const;

    struct Impl;
    const Impl& Internal() const { return *m_impl; }

private:
    FontFace();
    std::unique_ptr<Impl> m_impl;
};

struct ShapedGlyph {
    std::uint32_t glyph = 0;
    std::uint32_t cluster = 0;            ///< byte offset of the first character it came from
    float xAdvance = 0, yAdvance = 0;     ///< font units
    float xOffset = 0, yOffset = 0;       ///< font units (marks sit on their base by offset)
};

struct ShapeOptions {
    std::uint32_t script = 0;             ///< OpenType script tag ('latn', 'cyrl', 'arab'...); 0 = guess from the text
    std::uint32_t language = 0;           ///< OpenType language system tag; 0 = default
    bool rtl = false;                     ///< the run is right-to-left (glyphs come out in visual order)
    bool kerning = true;                  ///< GPOS 'kern' (or the kern table)
    bool ligatures = true;                ///< 'liga' / 'clig'
    std::vector<std::pair<std::uint32_t, bool>> features; ///< extra / disabled features ({Tag("smcp"), true})
};

/// UTF-8 text -> positioned glyphs (one direction, one script, one font). Invalid UTF-8 becomes U+FFFD.
void Shape(const FontFace& face, std::string_view utf8, std::vector<ShapedGlyph>& out, const ShapeOptions& options = {});

} // namespace macro::text
