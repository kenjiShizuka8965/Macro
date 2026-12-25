#pragma once
// Colour accessibility helpers.
//   Simulate    how a colour looks with protanopia / deuteranopia / tritanopia / achromatopsia (Machado et al. 2009,
//               in linear light), at a severity 0..1 (anomalous trichromacy in between)
//   Daltonize   a correction filter: the detail a viewer loses is moved into channels they still see
//   Palettes    Okabe-Ito: eight colours distinguishable with every common colour-vision deficiency
//   Contrast    WCAG contrast ratio and a nudge that brings text up to a target ratio
//   Shader      the same maths as GLSL for a full-screen filter (players turn it on in settings)
// Colours are sRGB-encoded (like macro::Color); the maths converts to linear light and back.

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "macro/core/Math.hpp"

namespace macro { struct ImageRgba8; }

namespace macro::access {

enum class ColorVision : std::uint8_t { Normal, Protan, Deutan, Tritan, Achromat };
const char* ColorVisionName(ColorVision v);

/// Row-major 3x3, acting on linear RGB.
using Matrix3 = std::array<float, 9>;
Matrix3 SimulationMatrix(ColorVision vision, float severity = 1.0f);
/// Simulation, then the lost difference redistributed (Fidaner-style): one matrix for the whole correction.
Matrix3 CorrectionMatrix(ColorVision vision, float severity = 1.0f);

Color Simulate(Color c, ColorVision vision, float severity = 1.0f);
Color Daltonize(Color c, ColorVision vision, float severity = 1.0f);
/// Filters an image in place: simulation (for designers checking their art) or correction (for players).
void SimulateImage(ImageRgba8& image, ColorVision vision, float severity = 1.0f);
void DaltonizeImage(ImageRgba8& image, ColorVision vision, float severity = 1.0f);
/// GLSL: `vec3 macroColorFilter(vec3 srgb)` with the matrix baked in (simulate or correct).
std::string FilterGlsl(ColorVision vision, float severity, bool correct);

/// Okabe-Ito: black, orange, sky blue, bluish green, yellow, blue, vermillion, reddish purple.
std::span<const Color> SafePalette();

/// WCAG 2 relative luminance and contrast ratio (1 .. 21).
float RelativeLuminance(Color c);
float ContrastRatio(Color a, Color b);
/// `foreground` made lighter or darker (whichever reaches it) until it has `minRatio` against `background`.
Color EnsureContrast(Color foreground, Color background, float minRatio = 4.5f);

} // namespace macro::access
