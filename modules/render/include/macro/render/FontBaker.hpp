#pragma once
// Font baking (stb_truetype) behind the render module's font loader.
#include <cstdint>
#include <vector>

#include "macro/core/render/Font.hpp"

namespace macro {

/// Bakes a TrueType / OpenType file into `font` (metrics + glyph table) and an RGBA8 atlas (white, signed distance in
/// alpha, font.atlasWidth x font.atlasHeight). Used by the font loader; no GPU needed (tools, tests).
bool BakeFontAtlas(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba);

} // namespace macro
