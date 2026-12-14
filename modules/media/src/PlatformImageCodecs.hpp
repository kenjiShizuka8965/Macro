#pragma once
// The operating system's image decoders as an IMediaCodecs layer (PlatformImageCodecs.cpp), and format sniffing.
#include <memory>
#include <span>
#include <string>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

/// Apple ImageIO or Windows WIC; nullptr where the system has none to offer (Linux, the Web: the built-in decoders).
std::unique_ptr<IMediaCodecs> CreatePlatformImageCodecs();

/// The image format from the file's first bytes: "png", "jpg", "webp", "avif", "heic", "jxl", "tiff", ... or "" when
/// unknown (TGA has no signature).
std::string SniffImageFormat(std::span<const std::byte> file);

} // namespace macro
