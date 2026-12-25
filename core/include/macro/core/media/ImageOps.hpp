#pragma once
// Image helpers on 8-bit RGBA (sRGB) pixels: resize, pixel-art upscale, crop / fit, flips and rotations, palette
// quantise + remap with dithering, colour adjustments. CPU, allocation per result image only; used by the sprite tools,
// the editor's thumbnails and mods (through the mod SDK).
//
// Resizing filters in linear light with premultiplied alpha (no dark fringes between a sprite and its transparent
// border, no darkened gradients); the pixel-art scalers and palette work stay in sRGB as artists expect.

#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/media/IMediaCodecs.hpp" // ImageRgba8

namespace macro::image {

enum class Filter : std::uint8_t {
    Nearest,  ///< pixel art: hard edges, exact colours
    Box,      ///< area average: best for large downscales (thumbnails)
    Bilinear, ///< triangle filter (widened when shrinking, so it does not alias)
    Lanczos3, ///< sharpest general-purpose filter (slight ringing on hard edges)
};

struct ResizeOptions {
    Filter filter = Filter::Lanczos3;
    bool linearLight = true; ///< filter in linear light (correct); false = in sRGB values (what most editors do)
};

/// A resized copy (sizes below 1 become 1). Separable two-pass filter with precomputed weights.
ImageRgba8 Resize(const ImageRgba8& src, int width, int height, const ResizeOptions& options = {});

/// Pixel-art upscalers that keep edges crisp: Scale2x / Scale3x (EPX / AdvMAME) and Scale4x (2x twice).
ImageRgba8 Scale2x(const ImageRgba8& src);
ImageRgba8 Scale3x(const ImageRgba8& src);
ImageRgba8 Scale4x(const ImageRgba8& src);

/// The rectangle clipped to the image (empty image when nothing is left).
ImageRgba8 Crop(const ImageRgba8& src, int x, int y, int width, int height);

enum class Fit : std::uint8_t {
    Stretch, ///< exactly width x height, aspect ignored
    Contain, ///< whole image visible, scaled to fit, the rest padded with `pad` (letterbox)
    Cover,   ///< fills width x height, scaled to cover, the overflow cropped (centred)
};
/// Changes the size / aspect: the result is always width x height.
ImageRgba8 FitTo(const ImageRgba8& src, int width, int height, Fit fit, const ResizeOptions& options = {}, std::uint32_t pad = 0);
/// The same pixels on a larger canvas (or cropped to a smaller one), placed at (x, y); new area filled with `fill`.
ImageRgba8 Canvas(const ImageRgba8& src, int width, int height, int x, int y, std::uint32_t fill = 0);

ImageRgba8 FlipHorizontal(const ImageRgba8& src);
ImageRgba8 FlipVertical(const ImageRgba8& src);
ImageRgba8 Rotate90(const ImageRgba8& src, int quarterTurnsClockwise);
/// The smallest rectangle holding every pixel with alpha > threshold (x, y, w, h; w = 0 when fully transparent).
struct PixelRect { int x = 0, y = 0, width = 0, height = 0; };
PixelRect OpaqueBounds(const ImageRgba8& src, std::uint8_t alphaThreshold = 0);

// --- palettes -----------------------------------------------------------------------------------------------------
// Colours are 0xAABBGGRR (byte order R, G, B, A in memory, like the pixels).

/// A palette of at most `colors` (2..256) for the image: median cut on the opaque pixels, then `kmeansIterations`
/// rounds of k-means refinement. A fully transparent entry is added first when the image has transparent pixels.
std::vector<std::uint32_t> Quantize(const ImageRgba8& src, int colors, int kmeansIterations = 4);

enum class Dither : std::uint8_t {
    None,
    FloydSteinberg, ///< error diffusion: smoothest, but patterns crawl in animation
    Bayer4,         ///< ordered 4x4: stable between frames (good for animated sprites)
    Bayer8,
    Noise,          ///< interleaved-gradient noise threshold: stable, less regular than Bayer
};
struct RemapOptions {
    Dither dither = Dither::None;
    float strength = 1.0f;        ///< ordered / noise dither amplitude (1 = one palette step)
    std::uint8_t alphaCutoff = 128; ///< alpha below this maps to the palette's transparent entry (if any)
};
/// Every pixel replaced by its nearest palette colour (perceptually weighted RGB distance).
ImageRgba8 Remap(const ImageRgba8& src, std::span<const std::uint32_t> palette, const RemapOptions& options = {});
/// The same, as palette indices (one byte per pixel; palettes up to 256).
std::vector<std::uint8_t> RemapIndices(const ImageRgba8& src, std::span<const std::uint32_t> palette, const RemapOptions& options = {});

// --- colour adjustments ---------------------------------------------------------------------------------------------
struct Adjustments {
    float brightness = 0.0f; ///< -1..1 added (in sRGB values)
    float contrast = 1.0f;   ///< around mid-grey
    float saturation = 1.0f; ///< 0 = greyscale
    float hueDegrees = 0.0f; ///< rotation around the grey axis
    float gamma = 1.0f;      ///< out = in^(1/gamma)
    float exposure = 0.0f;   ///< stops, in linear light
    bool invert = false;
};
/// One pass through a per-channel lookup table (hue / saturation need the full matrix path).
void Adjust(ImageRgba8& image, const Adjustments& adjustments);
/// Alpha-premultiplied copy and back (what the GPU blends and filters want).
void Premultiply(ImageRgba8& image);
void Unpremultiply(ImageRgba8& image);

} // namespace macro::image
