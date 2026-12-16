#pragma once
// Post-process anti-aliasing on a finished (linear) image, built from layer-1 kernels:
//   Smaa: SMAA 1x (Jimenez et al. 2012), the default - three passes (luma edges, blending weights with the
//     reference area / search lookup textures, neighbourhood blend). The "medium" preset: no diagonal or corner
//     detection, 8 search steps. Sharp, stable, ~0.3 ms at 1080p on a GTX 1060-class GPU in the paper.
//   Fxaa: FXAA 3.11 console variant (Lottes 2011): one pass, cheapest, a little blurrier - low-end devices.
#include <string>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct SmaaSettings {
    std::string name = "smaa";
    float threshold = 0.1f;      ///< luma difference that makes an edge (SMAA's medium preset; lower finds more)
    int maxSearchSteps = 8;      ///< along each edge, 2 pixels per step
};
Image Smaa(FrameBuilder& f, Image colour, const SmaaSettings& settings = {});

struct FxaaSettings {
    std::string name = "fxaa";
    float edgeSharpness = 8.0f;   ///< FXAA console: 8 = sharp (2-4 softer)
    float edgeThreshold = 0.125f; ///< relative local contrast needed to filter
    float edgeThresholdMin = 0.05f;
};
Image Fxaa(FrameBuilder& f, Image colour, const FxaaSettings& settings = {});

} // namespace macro::gfx
