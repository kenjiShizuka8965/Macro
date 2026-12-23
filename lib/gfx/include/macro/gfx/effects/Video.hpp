#pragma once
// Video frames as decoded (NV12: a luma plane, then a half-size plane of interleaved Cb Cr) turned into colour on the
// GPU. The CPU only copies the planes into a "carrier" RGBA8 image (4 bytes a texel: no conversion, 1.5 bytes a
// pixel instead of 4 for RGBA), and one kernel does the YCbCr -> linear RGB maths per pixel, chroma upsampled
// bilinearly. Rows of the carrier: the luma rows (h), then the chroma rows ((h + 1) / 2), each Nv12CarrierWidth
// words wide.
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct Nv12Colour {
    bool bt709 = true;      ///< BT.709 (HD) matrix; false = BT.601 (SD)
    bool fullRange = false; ///< 0-255 levels; false = studio 16-235 (240 for chroma)
};

inline std::uint32_t Nv12CarrierWidth(std::uint32_t w) { return (w + 3) / 4; }
inline std::uint32_t Nv12CarrierHeight(std::uint32_t h) { return h + (h + 1) / 2; }

/// NV12 bytes (luma w x h, then (w + 1) / 2 x (h + 1) / 2 Cb Cr pairs, tightly packed) into the carrier's words
/// (rows padded to whole words).
void PackNv12Carrier(std::span<const std::uint8_t> nv12, std::uint32_t w, std::uint32_t h, std::vector<std::uint32_t>& carrier);

/// The w x h colour image (RGBA16F, linear, alpha 1) of a carrier image (RGBA8 data, not sRGB).
Image Nv12ToLinear(FrameBuilder& f, std::string_view name, Image carrier, std::uint32_t w, std::uint32_t h, Nv12Colour colour);

/// The same maths on the CPU for one pixel (the reference the kernel is tested against): linear RGB.
void Nv12PixelReference(std::span<const std::uint8_t> nv12, std::uint32_t w, std::uint32_t h, std::uint32_t x, std::uint32_t y, Nv12Colour colour, float rgb[3]);

} // namespace macro::gfx
