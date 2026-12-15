// KTX2 textures: Basis Universal (ETC1S / UASTC, optionally zstd-supercompressed) through the basis_universal
// transcoder (vendor/basisu, Apache-2.0), and plain uncompressed RGBA8 KTX2. Level 0, layer 0, face 0, to RGBA8.
// GPU-native transcoding (BC7 / ASTC uploads) comes with compressed texture support in gfx.
#include "Ktx2.hpp"

#include <cstring>
#include <mutex>

#include "basisu_prefix.h" // (FLT_MIN, INFINITY: see there)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif
#include "basisu_transcoder.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace macro {

std::optional<ImageRgba8> DecodeKtx2(std::span<const std::byte> file, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<ImageRgba8> {
        if (error) { *error = why; }
        return std::nullopt;
    };
    if (file.size() < 80 || std::memcmp(file.data(), "\xABKTX 20\xBB\r\n\x1A\n", 12) != 0) { return fail("not a KTX2 file"); }
    if (file.size() > 0x7fffffffu) { return fail("KTX2 file too large"); }
    auto u32 = [&](std::size_t at) {
        std::uint32_t v;
        std::memcpy(&v, file.data() + at, 4);
        return v;
    };
    const std::uint32_t vkFormat = u32(12), width = u32(20), height = u32(24), supercompression = u32(44);
    if (width == 0 || height == 0 || width > 16384 || height > 16384) { return fail("KTX2 image size out of range (1..16384)"); }
    // Uncompressed R8G8B8A8 (UNORM 37 / SRGB 43), no supercompression: level 0 straight from the level index.
    if ((vkFormat == 37 || vkFormat == 43) && supercompression == 0) {
        std::uint64_t offset, length;
        std::memcpy(&offset, file.data() + 80, 8);
        std::memcpy(&length, file.data() + 88, 8);
        const std::uint64_t need = std::uint64_t(width) * height * 4;
        if (file.size() < 104 || offset > file.size() || file.size() - offset < need || length < need) { return fail("truncated KTX2 level"); }
        ImageRgba8 out;
        out.width = int(width), out.height = int(height);
        const auto* p = reinterpret_cast<const std::uint8_t*>(file.data()) + offset;
        out.rgba.assign(p, p + need);
        return out;
    }
    if (vkFormat != 0) { return fail("KTX2 format not supported yet (only Basis Universal and RGBA8)"); }
    static std::once_flag once;
    std::call_once(once, [] { basist::basisu_transcoder_init(); });
    basist::ktx2_transcoder t;
    if (!t.init(file.data(), std::uint32_t(file.size()))) { return fail("corrupt KTX2 / Basis file"); }
    if (basist::basis_tex_format_is_hdr(t.get_basis_tex_format())) { return fail("KTX2 Basis HDR textures not supported yet"); }
    if (!t.start_transcoding()) { return fail("KTX2 Basis transcoding failed to start"); }
    ImageRgba8 out;
    out.width = int(width), out.height = int(height);
    out.rgba.resize(std::size_t(width) * height * 4);
    if (!t.transcode_image_level(0, 0, 0, out.rgba.data(), width * height, basist::transcoder_texture_format::cTFRGBA32)) {
        return fail("KTX2 Basis transcoding failed");
    }
    return out;
}

} // namespace macro
