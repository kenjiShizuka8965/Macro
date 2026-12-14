#pragma once
// Media encoding / decoding as one shared service (the media module provides it; render, models, tools use it), so
// codec libraries live in one place and can be swapped (stb today; libspng, dav1d, ... later).
//
//   IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>();
//   if (auto image = codecs->DecodeImage(bytes)) { ...image->width, image->rgba... }
//   ByteBuffer png = codecs->EncodeImage(image, "png");
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/FileSystem.hpp" // ByteBuffer

namespace macro {

/// 8-bit RGBA pixels, rows top to bottom.
struct ImageRgba8 {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

class IMediaCodecs {
public:
    virtual ~IMediaCodecs() = default;
    /// File extensions DecodeImage understands (lower case, no dot): "png", "jpg", ...
    virtual std::vector<std::string> ImageFormats() const = 0;
    /// Any supported image file -> RGBA8. nullopt (and `error`) for corrupt, unsupported or oversized (> 16384 px) files.
    virtual std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error = nullptr) const = 0;
    /// RGBA8 -> a file in `format` ("png"). Empty on failure.
    virtual ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const = 0;
    /// Unpacks `data` stored as `container`: "gzip", "zlib" or "deflate" (raw). nullopt (and `error`) when corrupt,
    /// unsupported, or the result would exceed `maxSize` bytes. Default: unsupported.
    virtual std::optional<ByteBuffer> Decompress(std::span<const std::byte> data, std::string_view container, std::size_t maxSize,
                                                 std::string* error = nullptr) const {
        (void)data, (void)container, (void)maxSize;
        if (error) { *error = "this media backend cannot decompress"; }
        return std::nullopt;
    }
};

} // namespace macro
