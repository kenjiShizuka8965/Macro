#pragma once
// Font baking (core/text: OpenType parser + MSDF) behind the render module's font loader.
#include <cstdint>
#include <functional>
#include <span>
#include <memory>
#include <vector>

#include "macro/core/render/Font.hpp"

namespace macro {

/// Bakes a TrueType / OpenType file into `font` (metrics + glyph table) and an RGBA8 atlas (MTSDF: rgb multi-channel
/// distance, alpha true distance; font.atlasWidth x font.atlasHeight, linear - not sRGB). Used by the font loader; no GPU needed (tools, tests).
bool BakeFontAtlas(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba);

/// As BakeFontAtlas, and keeps the baker (font.source) so characters outside Latin-1 are baked on first use, from
/// the font or its fallbacks (SetFontFallbackFiles first, then system fonts). Null on failure.
std::shared_ptr<FontGlyphSource> BakeFont(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba);
/// Colour emoji (CBDT / sbix) are PNG pictures: the render module hands the font baker a PNG decoder (from the media
/// module's IMediaCodecs). Without one, bitmap emoji are skipped (COLR layered glyphs still work).
using FontImageDecoder = std::function<bool(std::span<const std::uint8_t> png, int& width, int& height, std::vector<std::uint8_t>& rgba)>;
void SetFontImageDecoder(FontImageDecoder decoder);
/// Font files tried before the system's fallback fonts (a game's own, or a test's); resets the fallback list.
void SetFontFallbackFiles(std::vector<std::string> files);
/// After font.texture exists: glyphs baked later update it (FontGlyphSource::Flush).
class IRenderDevice;
void AttachFontTexture(Font& font, IRenderDevice* device);

} // namespace macro
