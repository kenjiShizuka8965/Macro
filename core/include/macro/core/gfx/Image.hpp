#pragma once
// Image formats and CPU-side image data shared by the renderers (screenshots, read-backs, PNG encoding).
#include <cstdint>
#include <vector>

namespace macro::gfx {

/// SRGBA8: textures only (Texture / Upload inputs, never an output): 8-bit sRGB-encoded colour, decoded to linear
/// when sampled - a quarter of the memory of linear RGBA16F with no banding in the darks. Pixels are given linear.
///
/// BC7 / BC7SRGB: block-compressed textures (16 bytes per 4x4 block, a quarter of RGBA8's memory and sample
/// bandwidth), sampled natively - Texture(..., TextureMode::Filtered) with packed words only, where
/// GpuCapabilities::textureBC7. The words hold every mip level's blocks, level 0 first, down to 1x1
/// (CompressedWords). Never a kernel output or a heap image: devices without it skip the frame.
enum class Format : std::uint8_t { RGBA8, RGBA16F, RGBA32F, SRGBA8, BC7, BC7SRGB };

inline constexpr bool IsCompressed(Format f) { return f == Format::BC7 || f == Format::BC7SRGB; }
/// Words of a compressed texture with all its mip levels (blocks of 4x4 texels, 4 words each; 1x1 at the end).
inline std::uint32_t CompressedWords(std::uint32_t width, std::uint32_t height) {
    std::uint32_t words = 0;
    for (std::uint32_t w = width, h = height;; w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) {
        words += ((w + 3) / 4) * ((h + 3) / 4) * 4;
        if (w == 1 && h == 1) { break; }
    }
    return words;
}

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
