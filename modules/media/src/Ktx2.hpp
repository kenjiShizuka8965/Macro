#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {
/// Decodes level 0 of a KTX2 texture (Basis Universal ETC1S / UASTC, or uncompressed RGBA8) to RGBA8.
std::optional<ImageRgba8> DecodeKtx2(std::span<const std::byte> file, std::string* error);
} // namespace macro
