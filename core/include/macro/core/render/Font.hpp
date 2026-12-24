#pragma once
// Font asset: a TrueType / OpenType file baked once into a signed-distance-field glyph atlas (stb_truetype), so text
// stays sharp when scaled (Valve, Green 2007).
//
//     FontHandle title = ctx.assets->Load<Font>("game://fonts/Title.ttf");
//     if (const Font* f = ctx.assets->Get(title)) { renderer.DrawText(*f, "SCORE 120", pos, height, Color::White()); }
//
// Latin-1 (U+0020..U+00FF) is baked when the font loads. Any other character is baked the first time it is drawn
// (Font::source): from the font itself, else from fallback fonts (the system's: CJK, Hangul, Arabic, Devanagari...),
// into the same atlas; a character no font has draws as '?'. A missing or broken file gives a fallback Font
// (isFallback, no texture) that IRenderer2D draws with the built-in debug font, so text never disappears.
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>
#include "macro/core/Assets.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro {

struct Font;

/// Bakes characters outside Latin-1 on demand (the render module's atlas; see Font::Find). Flush uploads what was
/// baked since the last call (one texture update per text draw that needed new glyphs).
class FontGlyphSource {
public:
    virtual ~FontGlyphSource() = default;
    virtual void Bake(std::uint32_t codepoint, Font& font) = 0; ///< adds font.more[codepoint] (present or not)
    virtual void Flush() = 0;
};

struct Font {
    struct Glyph {
        float u0 = 0, v0 = 0, u1 = 0, v1 = 0; ///< atlas UVs (rows top-down)
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0; ///< quad relative to the pen on the baseline, in baked pixels (y down)
        float advance = 0;                    ///< pen advance in baked pixels
        bool present = false;
    };
    static constexpr std::uint32_t kFirst = 32, kLast = 255;

    TextureId texture{};
    int atlasWidth = 0, atlasHeight = 0;
    float bakedHeight = 0;    ///< pixel height the atlas was baked at (ascent - descent)
    float ascent = 0;         ///< baseline below the top of the line, in baked pixels
    float descent = 0;        ///< below the baseline (positive), in baked pixels
    float lineGap = 0;
    std::array<Glyph, kLast - kFirst + 1> glyphs{};
    bool sdf = false;         ///< the atlas alpha is a distance field (0.5 = outline), drawn with Shape::SdfGlyph
    float sdfSpread = 0;      ///< baked pixels of distance on each side of the outline
    bool isFallback = false;
    /// Pair kerning in baked pixels (the font's kern / GPOS pair adjustments, Latin-1 pairs; "AV" closer): key a << 8 | b.
    std::unordered_map<std::uint16_t, float> kerning;
    float Kerning(std::uint32_t a, std::uint32_t b) const {
        if (kerning.empty() || a > 255 || b > 255) { return 0.0f; }
        const auto it = kerning.find(std::uint16_t(a << 8 | b));
        return it == kerning.end() ? 0.0f : it->second;
    }
    /// Glyphs baked on demand (outside Latin-1, or Latin-1 ones the font lacks), and who bakes them.
    mutable std::unordered_map<std::uint32_t, Glyph> more;
    std::shared_ptr<FontGlyphSource> source;

    const Glyph* Find(std::uint32_t codepoint) const {
        if (codepoint >= kFirst && codepoint <= kLast) {
            const Glyph& g = glyphs[codepoint - kFirst];
            if (g.present) { return &g; }
        }
        auto it = more.find(codepoint);
        if (it == more.end()) {
            if (!source || codepoint < kFirst) { return nullptr; }
            source->Bake(codepoint, const_cast<Font&>(*this)); // (the atlas is a cache: logically const)
            it = more.find(codepoint);
            if (it == more.end()) { return nullptr; }
        }
        return it->second.present ? &it->second : nullptr;
    }
};

using FontHandle = AssetHandle<Font>;

} // namespace macro
