// KTX2 textures: Basis Universal (ETC1S / UASTC, optionally zstd-supercompressed) through the basis_universal
// transcoder (vendor/basisu, Apache-2.0), and plain uncompressed RGBA8 KTX2. Level 0, layer 0, face 0, to RGBA8.
// DecodeKtx2Bc7: straight to BC7 for devices that sample it (gfx Format::BC7).
#include "Ktx2.hpp"

#include <algorithm>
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

void SolidBc7Block(const std::uint8_t rgba[4], std::uint32_t out[4]) {
    // Mode 6: 7-bit endpoints + one p-bit per endpoint (shared by its channels), 4-bit indices. Both endpoints the
    // colour, every index 0: the texel is (c7 << 1) | p. p = the majority of the channels' low bits.
    int odd = 0;
    for (int c = 0; c < 4; ++c) { odd += rgba[c] & 1; }
    const std::uint64_t p = odd >= 2 ? 1 : 0;
    std::uint64_t lo = 1u << 6, hi = 0;
    int bit = 7;
    auto put = [&](std::uint64_t v, int n) {
        for (int i = 0; i < n; ++i, ++bit) {
            if (!((v >> i) & 1)) { continue; }
            if (bit < 64) { lo |= 1ull << bit; } else { hi |= 1ull << (bit - 64); }
        }
    };
    for (int c = 0; c < 4; ++c) {
        const int c7 = std::clamp((int(rgba[c]) - int(p)) / 2 + ((int(rgba[c]) - int(p)) % 2 > 0 ? 1 : 0), 0, 127); // (nearest to the value)
        put(std::uint64_t(c7), 7), put(std::uint64_t(c7), 7);
    }
    put(p, 1), put(p, 1);
    out[0] = std::uint32_t(lo), out[1] = std::uint32_t(lo >> 32), out[2] = std::uint32_t(hi), out[3] = std::uint32_t(hi >> 32);
}

std::optional<ImageBc7> DecodeKtx2Bc7(std::span<const std::byte> file, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<ImageBc7> {
        if (error) { *error = why; }
        return std::nullopt;
    };
    if (file.size() < 80 || std::memcmp(file.data(), "\xABKTX 20\xBB\r\n\x1A\n", 12) != 0) { return fail("not a KTX2 file"); }
    if (file.size() > 0x7fffffffu) { return fail("KTX2 file too large"); }
    std::uint32_t vkFormat = 0;
    std::memcpy(&vkFormat, file.data() + 12, 4);
    if (vkFormat != 0) { return fail("not Basis Universal (BC7 transcoding is for Basis KTX2 files)"); }
    static std::once_flag once;
    std::call_once(once, [] { basist::basisu_transcoder_init(); });
    basist::ktx2_transcoder t;
    if (!t.init(file.data(), std::uint32_t(file.size()))) { return fail("corrupt KTX2 / Basis file"); }
    if (basist::basis_tex_format_is_hdr(t.get_basis_tex_format())) { return fail("KTX2 Basis HDR textures not supported yet"); }
    const std::uint32_t width = t.get_width(), height = t.get_height();
    if (width == 0 || height == 0 || width > 16384 || height > 16384) { return fail("KTX2 image size out of range (1..16384)"); }
    if (!t.start_transcoding()) { return fail("KTX2 Basis transcoding failed to start"); }
    ImageBc7 out;
    out.width = int(width), out.height = int(height);
    std::uint32_t w = width, h = height, level = 0;
    std::vector<std::uint8_t> last; // the smallest transcoded level as RGBA8 (for the levels the file lacks)
    std::uint32_t lastW = 0, lastH = 0;
    for (;; ++level) {
        const std::uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        const std::size_t at = out.words.size();
        out.words.resize(at + std::size_t(bw) * bh * 4, 0u);
        if (level < t.get_levels()) {
            if (!t.transcode_image_level(level, 0, 0, out.words.data() + at, bw * bh, basist::transcoder_texture_format::cTFBC7_RGBA)) {
                return fail("KTX2 Basis transcoding to BC7 failed");
            }
            if (level + 1 >= t.get_levels() && (w > 1 || h > 1)) { // the last level the file has: kept as RGBA to make the rest
                last.resize(std::size_t(w) * h * 4);
                if (!t.transcode_image_level(level, 0, 0, last.data(), w * h, basist::transcoder_texture_format::cTFRGBA32)) { return fail("KTX2 Basis transcoding failed"); }
                lastW = w, lastH = h;
            }
        } else { // a level the file lacks: the previous one halved (box filter), each 4x4 block solid
            const std::uint32_t nw = std::max(lastW / 2, 1u), nh = std::max(lastH / 2, 1u);
            std::vector<std::uint8_t> next(std::size_t(nw) * nh * 4);
            for (std::uint32_t y = 0; y < nh; ++y) {
                for (std::uint32_t x = 0; x < nw; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        unsigned sum = 0, n = 0;
                        for (std::uint32_t dy = 0; dy < 2; ++dy) {
                            for (std::uint32_t dx = 0; dx < 2; ++dx) {
                                const std::uint32_t sx = std::min(x * 2 + dx, lastW - 1), sy = std::min(y * 2 + dy, lastH - 1);
                                sum += last[(std::size_t(sy) * lastW + sx) * 4 + std::size_t(c)], ++n;
                            }
                        }
                        next[(std::size_t(y) * nw + x) * 4 + std::size_t(c)] = std::uint8_t((sum + n / 2) / n);
                    }
                }
            }
            last = std::move(next), lastW = nw, lastH = nh;
            for (std::uint32_t by = 0; by < bh; ++by) {
                for (std::uint32_t bx = 0; bx < bw; ++bx) {
                    unsigned sum[4] = {}, n = 0;
                    for (std::uint32_t y = by * 4; y < std::min(by * 4 + 4, lastH); ++y) {
                        for (std::uint32_t x = bx * 4; x < std::min(bx * 4 + 4, lastW); ++x, ++n) {
                            for (int c = 0; c < 4; ++c) { sum[c] += last[(std::size_t(y) * lastW + x) * 4 + std::size_t(c)]; }
                        }
                    }
                    std::uint8_t colour[4];
                    for (int c = 0; c < 4; ++c) { colour[c] = std::uint8_t(n ? (sum[c] + n / 2) / n : 0); }
                    SolidBc7Block(colour, out.words.data() + at + (std::size_t(by) * bw + bx) * 4);
                }
            }
        }
        if (w == 1 && h == 1) { break; }
        w = std::max(w / 2, 1u), h = std::max(h / 2, 1u);
    }
    return out;
}

} // namespace macro
