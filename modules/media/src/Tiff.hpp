#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {
/// Baseline TIFF (8-bit chunky gray / RGB / RGBA, palette; none, PackBits, LZW, Deflate; strips) to RGBA8.
std::optional<ImageRgba8> DecodeTiff(std::span<const std::byte> file, std::string* error);
} // namespace macro
