#include "macro/media/MediaModule.hpp"

#include "macro/core/Services.hpp"

#include <algorithm>
#include <cstdint>

#include "stb_image.h"       // declarations only: the implementation is stb_media_impl.c
#include "stb_image_write.h"

namespace macro {
namespace {

/// stb backend: decodes PNG, JPEG, BMP, TGA, GIF (first frame), PSD, HDR (tone-clamped), PIC and PNM; encodes PNG,
/// JPEG (quality 90), BMP and TGA.
class StbMediaCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {"png", "jpg", "jpeg", "bmp", "tga", "gif", "psd", "hdr", "pic", "pnm", "ppm", "pgm"}; }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        auto fail = [&](const char* why) -> std::optional<ImageRgba8> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (file.empty() || file.size() > std::size_t(INT32_MAX)) { return fail("empty or too large"); }
        int w = 0, h = 0, n = 0;
        unsigned char* pixels = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(file.data()), int(file.size()), &w, &h, &n, 4);
        if (!pixels) { return fail(stbi_failure_reason() ? stbi_failure_reason() : "cannot decode"); }
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { // larger than any GPU accepts (and a sign of a hostile file)
            stbi_image_free(pixels);
            return fail("image larger than 16384 pixels");
        }
        ImageRgba8 out;
        out.width = w, out.height = h;
        out.rgba.assign(pixels, pixels + std::size_t(w) * std::size_t(h) * 4);
        stbi_image_free(pixels);
        return out;
    }

    ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const override {
        ByteBuffer out;
        if (image.width <= 0 || image.height <= 0 || image.rgba.size() < std::size_t(image.width) * std::size_t(image.height) * 4) { return out; }
        auto sink = [](void* context, void* data, int size) {
            auto* o = static_cast<ByteBuffer*>(context);
            const auto* b = static_cast<const std::byte*>(data);
            o->insert(o->end(), b, b + size);
        };
        const int w = image.width, h = image.height;
        const void* px = image.rgba.data();
        int ok = 0;
        if (format == "png") { ok = stbi_write_png_to_func(sink, &out, w, h, 4, px, w * 4); }
        else if (format == "jpg" || format == "jpeg") { ok = stbi_write_jpg_to_func(sink, &out, w, h, 4, px, 90); }
        else if (format == "bmp") { ok = stbi_write_bmp_to_func(sink, &out, w, h, 4, px); }
        else if (format == "tga") { ok = stbi_write_tga_to_func(sink, &out, w, h, 4, px); }
        if (!ok) { out.clear(); }
        return out;
    }

    /// stb_image's inflater (the one PNG uses). gzip: the member header is skipped here (RFC 1952), the trailer CRC
    /// is not checked; only the first member is read.
    std::optional<ByteBuffer> Decompress(std::span<const std::byte> data, std::string_view container, std::size_t maxSize, std::string* error) const override {
        auto fail = [&](const char* why) -> std::optional<ByteBuffer> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (data.size() > std::size_t(INT32_MAX)) { return fail("compressed data larger than 2 GB"); }
        std::size_t start = 0;
        int header = 0;
        if (container == "gzip") {
            const auto b = [&](std::size_t i) { return i < data.size() ? std::uint8_t(data[i]) : std::uint8_t(0); };
            if (data.size() < 18 || b(0) != 0x1f || b(1) != 0x8b || b(2) != 8) { return fail("not a gzip (deflate) stream"); }
            const std::uint8_t flags = b(3);
            start = 10;
            if (flags & 4) { start += 2 + std::size_t(b(start) | b(start + 1) << 8); } // FEXTRA
            for (int field : {8, 16}) {                                               // FNAME, FCOMMENT: zero-terminated
                if (flags & field) {
                    while (start < data.size() && b(start) != 0) { ++start; }
                    ++start;
                }
            }
            if (flags & 2) { start += 2; } // FHCRC
            if (start >= data.size()) { return fail("gzip header truncated"); }
        } else if (container == "zlib") {
            header = 1;
        } else if (container != "deflate") {
            return fail("unknown compression container");
        }
        int length = 0;
        char* raw = stbi_zlib_decode_malloc_guesssize_headerflag(reinterpret_cast<const char*>(data.data() + start), int(data.size() - start),
                                                                  int(std::min<std::size_t>(data.size() * 4, 1u << 30)), &length, header);
        if (!raw) { return fail(stbi_failure_reason() ? stbi_failure_reason() : "corrupt compressed data"); }
        if (std::size_t(length) > maxSize) {
            stbi_image_free(raw);
            return fail("decompressed data larger than allowed");
        }
        ByteBuffer out(reinterpret_cast<const std::byte*>(raw), reinterpret_cast<const std::byte*>(raw) + length);
        stbi_image_free(raw);
        return out;
    }
};

} // namespace

std::unique_ptr<IMediaCodecs> CreateDefaultMediaCodecs() { return std::make_unique<StbMediaCodecs>(); }

bool MediaModule::Initialize(EngineContext& ctx) {
    ctx.services->Provide<IMediaCodecs>(m_codecs.get(), ctx.owner);
    return true;
}

void MediaModule::Shutdown(EngineContext& ctx) { ctx.services->Revoke<IMediaCodecs>(); }

} // namespace macro
