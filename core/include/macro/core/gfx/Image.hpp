#pragma once
// Image formats and CPU-side image data shared by the renderers (screenshots, read-backs, PNG encoding).
#include <cstdint>
#include <vector>

namespace macro::gfx {

/// SRGBA8: textures only (Texture / Upload inputs, never an output): 8-bit sRGB-encoded colour, decoded to linear
/// when sampled - a quarter of the memory of linear RGBA16F with no banding in the darks. Pixels are given linear.
enum class Format : std::uint8_t { RGBA8, RGBA16F, RGBA32F, SRGBA8 };

/// The largest image side the renderer takes (its heap layout counts words in 32 bits: 16384^2 x 4 words fits).
inline constexpr std::uint32_t kMaxImageSide = 16384;

struct ImageDesc {
    std::uint32_t width = 0, height = 0;
    Format format = Format::RGBA16F;
    friend bool operator==(const ImageDesc&, const ImageDesc&) = default;
};

/// An image read back to the CPU: RGBA fp32.
struct ImageData {
    ImageDesc desc{};
    std::vector<float> rgba;
};

} // namespace macro::gfx
