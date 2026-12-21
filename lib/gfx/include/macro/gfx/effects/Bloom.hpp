#pragma once
// Bloom on a finished view image (post tone mapping), built from layer-1 kernels:
// a soft-threshold bright pass, a half-resolution downsample chain (the 13-tap dual-filter of Jimenez 2014,
// "Next Generation Post Processing in Call of Duty: Advanced Warfare", sampled as 4 bilinear corners), a
// 9-tap separable Gaussian per level (5 bilinear samples per axis), an additive upsample chain, and the
// final combine. Every tunable is baked into the plan; changing a setting re-records (the plan cache hashes
// constants), so there are no per-frame uniforms to update.
#include <string>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct BloomSettings {
    std::string name = "bloom";
    float threshold = 0.9f;   ///< luma above this contributes (the views are post tone mapping)
    float softKnee = 0.5f;    ///< quadratic knee width under the threshold (0 = hard cut)
    float intensity = 0.25f;  ///< how much of the gathered light is added back onto the image
    int levels = 6;           ///< downsample chain length (each level halves the resolution)
};

Image Bloom(FrameBuilder& f, Image colour, const BloomSettings& settings = {});

} // namespace macro::gfx
