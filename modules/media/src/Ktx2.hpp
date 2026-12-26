#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {
/// Decodes level 0 of a KTX2 texture (Basis Universal ETC1S / UASTC, or uncompressed RGBA8) to RGBA8.
std::optional<ImageRgba8> DecodeKtx2(std::span<const std::byte> file, std::string* error);
/// A Basis Universal KTX2 texture transcoded to BC7, every mip level down to 1x1: the levels the file has are
/// transcoded; any missing below them are made from the smallest one (averaged, as solid BC7 blocks).
std::optional<ImageBc7> DecodeKtx2Bc7(std::span<const std::byte> file, std::string* error);
/// One BC7 block (mode 6) of a single colour - exact to within one 8-bit step (the shared p-bit).
void SolidBc7Block(const std::uint8_t rgba[4], std::uint32_t out[4]);
} // namespace macro
