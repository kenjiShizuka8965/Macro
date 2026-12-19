#pragma once
// Font baking (stb_truetype) behind the render module's font loader.
#include <cstdint>
#include <memory>
#include <vector>

#include "macro/core/render/Font.hpp"

namespace macro {

/// Bakes a TrueType / OpenType file into `font` (metrics + glyph table) and an RGBA8 atlas (white, signed distance in
/// alpha, font.atlasWidth x font.atlasHeight). Used by the font loader; no GPU needed (tools, tests).
bool BakeFontAtlas(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba);

/// As BakeFontAtlas, and keeps the baker (font.source) so characters outside Latin-1 are baked on first use, from
/// the font or its fallbacks (system fonts, MACRO_FONT_FALLBACKS). Null on failure.
std::shared_ptr<FontGlyphSource> BakeFont(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba);
/// After font.texture exists: glyphs baked later update it (FontGlyphSource::Flush).
class IRenderDevice;
void AttachFontTexture(Font& font, IRenderDevice* device);

} // namespace macro
