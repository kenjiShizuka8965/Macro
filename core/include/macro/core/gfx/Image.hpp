#pragma once
// Image formats and CPU-side image data shared by the renderers (screenshots, read-backs, PNG encoding).
#include <cstdint>
#include <vector>

namespace macro::gfx {

enum class Format : std::uint8_t { RGBA8, RGBA16F, RGBA32F };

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
