#pragma once
// Animated GIF / APNG decoding for the built-in codecs (Animation.cpp).
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro::media {

bool IsApng(std::span<const std::byte> file); ///< a PNG with an animation control chunk (acTL)
std::optional<ImageAnimation> DecodeApng(std::span<const std::byte> file, std::string* error, std::size_t maxBytes);
std::optional<ImageAnimation> DecodeGifAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes);

} // namespace macro::media
