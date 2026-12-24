#pragma once
// SVG (the static subset icons and UI art use): parse, then rasterise to RGBA8 at any size - crisp at every DPI,
// one small file instead of a set of PNGs.
//
//   const SvgImage svg = ParseSvg(text);
//   std::vector<std::uint8_t> rgba = RasterizeSvg(svg, 128, 128);   // straight alpha, row 0 at the top
//
// Supported: <svg> (width / height / viewBox), <g>, <path> (M L H V C S Q T A Z, relative forms), <rect> (rx / ry),
// <circle>, <ellipse>, <line>, <polyline>, <polygon>; transform (matrix / translate / scale / rotate / skewX /
// skewY); fill / stroke (named colours, #rgb, #rrggbb, rgb(), none, url(#gradient)), fill-rule (nonzero / evenodd),
// stroke-width, stroke-linejoin (round / miter / bevel, as round), stroke-linecap (butt / round / square),
// opacity / fill-opacity / stroke-opacity, the style="" attribute; <linearGradient> / <radialGradient> with <stop>s
// (gradientUnits, gradientTransform, spreadMethod pad). Not: text, filters, masks, clip paths, patterns, CSS sheets.
// Anti-aliased by exact coverage per pixel row (a signed-area scanline rasteriser, as font renderers use).
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Math.hpp"

namespace macro {

struct SvgPaint {
    enum class Kind : std::uint8_t { None, Colour, Linear, Radial };
    Kind kind = Kind::None;
    Color colour{0, 0, 0, 1};
    struct Stop { float offset; Color colour; };
    std::vector<Stop> stops;
    Vec2 p0{}, p1{};          ///< linear: from / to; radial: centre, (radius, 0) - in the shape's user space after `transform`
    float radius = 0;
    float inverse[6] = {1, 0, 0, 1, 0, 0}; ///< canvas -> gradient space (2x3: a b c d e f)
};

struct SvgShape {
    std::vector<std::vector<Vec2>> contours; ///< flattened, in canvas units (viewBox applied later), closed or open
    std::vector<bool> closed;
    SvgPaint fill, stroke;
    float strokeWidth = 1.0f, opacity = 1.0f;
    bool evenOdd = false;
    enum class Cap : std::uint8_t { Butt, Round, Square } cap = Cap::Butt;
};

struct SvgImage {
    float width = 0, height = 0;          ///< intrinsic size (px)
    Rect viewBox{{0, 0}, {0, 0}};         ///< user-space area shown (empty: 0 0 width height)
    std::vector<SvgShape> shapes;
    std::string error;                    ///< non-empty: not an SVG this parser understands
};

SvgImage ParseSvg(std::string_view text);
/// RGBA8, straight alpha, row 0 at the top, the viewBox fitted into width x height (preserveAspectRatio xMidYMid meet).
std::vector<std::uint8_t> RasterizeSvg(const SvgImage& svg, int width, int height);

} // namespace macro
