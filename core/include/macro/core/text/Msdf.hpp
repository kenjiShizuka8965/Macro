#pragma once
// Multi-channel signed distance fields for glyphs (Chlumsky 2015, "Shape Decomposition for Multi-channel Distance
// Fields"): three distance channels whose median keeps corners sharp at any size, plus the true distance in alpha
// (an MTSDF). Text drawn from one small atlas stays crisp when scaled up, with no blurry or rounded corners.
//
//   text::MsdfGlyph g;
//   text::GenerateMsdf(path, 1.0f / face.unitsPerEm * 48.0f, 4.0f, g);   // 48 px per em, 4 px of distance range
//   // g.pixels: RGBA8, rows top-down; g.originX / originY: where the glyph's origin (pen, baseline) falls in it
#include <cstdint>
#include <vector>
#include "macro/core/text/OpenType.hpp"

namespace macro::text {

struct MsdfGlyph {
    int width = 0, height = 0;
    float originX = 0, originY = 0;   ///< the outline's origin in pixels from the bitmap's top-left (y down)
    std::vector<std::uint8_t> pixels; ///< RGBA8: rgb = multi-channel distance, a = true distance (0.5 = edge)
};

/// `scale`: pixels per font unit. `range`: pixels of distance on each side of the edge (the bitmap is padded by it).
/// Returns false for an empty outline (a space): width / height stay 0.
bool GenerateMsdf(const std::vector<PathCommand>& path, float scale, float range, MsdfGlyph& out);

} // namespace macro::text
