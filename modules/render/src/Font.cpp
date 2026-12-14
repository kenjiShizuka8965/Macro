// Font baking: TrueType / OpenType -> glyph atlas (stb_truetype). See macro/render/Font.hpp.
#include "macro/core/render/Font.hpp"
#include "macro/render/FontBaker.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include "stb_truetype.h" // implementation in stb_impl.c

namespace macro {

bool BakeFontAtlas(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba) {
    // stb_truetype trusts the file's tables (a hostile file could make it read out of bounds): fonts are meant to come
    // from the game's own assets. The size is capped and the font must have a valid table offset.
    if (bytes.size() < 12 || bytes.size() > 64u * 1024u * 1024u) { return false; }
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
    stbtt_fontinfo info;
    const int offset = stbtt_GetFontOffsetForIndex(data, 0);
    if (offset < 0 || !stbtt_InitFont(&info, data, offset)) { return false; }

    // Signed distance field glyphs (Valve, Green 2007, "Improved Alpha-Tested Magnification for Vector Textures and
    // Special Effects"): each texel stores the distance to the outline, 0.5 = on it, so one small atlas draws sharp
    // text at any size; the shader turns distance into coverage one screen pixel wide.
    constexpr float kBake = 48.0f;   // pixels from ascent to descent
    constexpr int kPadding = 6;      // distance range around each glyph, in baked pixels
    constexpr unsigned char kOnEdge = 128;
    constexpr float kDistScale = static_cast<float>(kOnEdge) / static_cast<float>(kPadding); // alpha per pixel of distance
    constexpr int kW = 1024, kH = 1024;
    std::vector<unsigned char> alpha(static_cast<std::size_t>(kW * kH), 0);
    const float scale = stbtt_ScaleForPixelHeight(&info, kBake);

    font = Font{};
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    font.bakedHeight = kBake;
    font.ascent = static_cast<float>(ascent) * scale;
    font.descent = -static_cast<float>(descent) * scale;
    font.lineGap = static_cast<float>(gap) * scale;
    font.atlasWidth = kW;
    font.atlasHeight = kH;
    font.sdf = true;
    font.sdfSpread = static_cast<float>(kPadding);

    // Shelf packing: glyphs left to right, a new row when the line is full.
    int penX = 1, penY = 1, rowHeight = 0;
    for (std::uint32_t codepoint = Font::kFirst; codepoint <= Font::kLast; ++codepoint) {
        Font::Glyph& g = font.glyphs[codepoint - Font::kFirst];
        const int index = stbtt_FindGlyphIndex(&info, static_cast<int>(codepoint));
        if (index == 0 && codepoint != ' ') { continue; }
        int advance = 0, bearing = 0;
        stbtt_GetGlyphHMetrics(&info, index, &advance, &bearing);
        g.advance = static_cast<float>(advance) * scale;
        g.present = true;
        int w = 0, h = 0, xoff = 0, yoff = 0;
        unsigned char* bitmap = stbtt_GetGlyphSDF(&info, scale, index, kPadding, kOnEdge, kDistScale, &w, &h, &xoff, &yoff);
        if (!bitmap) { continue; } // empty glyph (space): advance only
        if (penX + w + 1 > kW) { penX = 1; penY += rowHeight + 1; rowHeight = 0; }
        if (penY + h + 1 > kH) { stbtt_FreeSDF(bitmap, nullptr); return false; } // atlas full (cannot happen for Latin-1 at 48 px)
        for (int y = 0; y < h; ++y) {
            std::memcpy(&alpha[static_cast<std::size_t>((penY + y) * kW + penX)], bitmap + y * w, static_cast<std::size_t>(w));
        }
        stbtt_FreeSDF(bitmap, nullptr);
        g.u0 = static_cast<float>(penX) / kW;
        g.v0 = static_cast<float>(penY) / kH;
        g.u1 = static_cast<float>(penX + w) / kW;
        g.v1 = static_cast<float>(penY + h) / kH;
        g.x0 = static_cast<float>(xoff);
        g.y0 = static_cast<float>(yoff);
        g.x1 = static_cast<float>(xoff + w);
        g.y1 = static_cast<float>(yoff + h);
        penX += w + 1;
        rowHeight = std::max(rowHeight, h);
    }
    // White texels with the distance in alpha (Shape::SdfGlyph turns it into coverage).
    rgba.resize(alpha.size());
    for (std::size_t i = 0; i < alpha.size(); ++i) { rgba[i] = 0x00FFFFFFu | (static_cast<std::uint32_t>(alpha[i]) << 24); }
    return true;
}

} // namespace macro
