#pragma once
// Volumetric height fog (froxels): the view is cut into a grid of cells along screen x / y and distance; each
// cell's fog density (exponential in height), sun light (Henyey-Greenstein phase, sun shadow map) and sky light are
// integrated front to back once per frame, and every lit pixel looks up how much light the fog between it and the
// camera adds and how much of its own colour gets through. Gives distance haze, ground fog and sun shafts through
// shadowed gaps at the cost of one small compute pass (48 x 27 x 64 cells by default) + 8 buffer reads per pixel.
#include "macro/core/Math.hpp"

namespace macro {

struct FogSettings {
    bool enabled = false;
    float density = 0.03f;        ///< extinction per metre at baseHeight (0.03: about 50 % gone after 23 m)
    float heightFalloff = 0.15f;  ///< density falls by e every 1 / heightFalloff metres above baseHeight (0: uniform)
    float baseHeight = 0.0f;      ///< below it the density stays at `density`
    Color albedo{0.9f, 0.93f, 1.0f, 1.0f}; ///< scattered share per colour (linear)
    float anisotropy = 0.6f;      ///< Henyey-Greenstein g: 0 even, towards 1 a bright halo around the sun
    float ambient = 1.0f;         ///< sky light multiplier
    float maxDistance = 150.0f;   ///< the grid's reach (beyond it: the fog up to maxDistance)
    int gridX = 48, gridY = 27, gridZ = 64;
};

} // namespace macro
