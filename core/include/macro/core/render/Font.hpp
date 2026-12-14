#pragma once
// Font asset: a TrueType / OpenType file baked once into a signed-distance-field glyph atlas (stb_truetype), so text
// stays sharp when scaled (Valve, Green 2007).
//
//     FontHandle title = ctx.assets->Load<Font>("game://fonts/Title.ttf");
//     if (const Font* f = ctx.assets->Get(title)) { renderer.DrawText(*f, "SCORE 120", pos, height, Color::White()); }
//
// Glyphs cover Latin-1 (U+0020..U+00FF); other characters draw as '?'. A missing or broken file gives a fallback
// Font (isFallback, no texture) that IRenderer2D draws with the built-in debug font, so text never disappears.
#include <array>
#include <cstdint>
#include <vector>
#include "macro/core/Assets.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro {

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

    const Glyph* Find(std::uint32_t codepoint) const noexcept {
        if (codepoint < kFirst || codepoint > kLast) { return nullptr; }
        const Glyph& g = glyphs[codepoint - kFirst];
        return g.present ? &g : nullptr;
    }
};

using FontHandle = AssetHandle<Font>;

} // namespace macro
