// Baseline TIFF (Tiff.hpp): the first image, chunky (interleaved) 8-bit gray / gray+alpha / RGB / RGBA, YCbCr
// (subsampled), or 1-8 bit palette, in strips; uncompressed, PackBits, LZW (with horizontal predictor) or Deflate.
#include "Tiff.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

extern "C" char* stbi_zlib_decode_malloc_guesssize_headerflag(const char* buffer, int len, int initial_size, int* outlen, int parse_header);
extern "C" void stbi_image_free(void* p);

namespace macro {

namespace {

bool Lzw(const std::uint8_t* in, std::size_t n, std::vector<std::uint8_t>& out, std::size_t want) {
    std::vector<std::vector<std::uint8_t>> table;
    auto reset = [&] {
        table.assign(258, {});
        for (int i = 0; i < 256; ++i) { table[std::size_t(i)] = {std::uint8_t(i)}; }
    };
    reset();
    std::size_t bit = 0;
    int width = 9;
    std::vector<std::uint8_t> prev;
    auto read = [&]() -> int {
        if ((bit + std::size_t(width) + 7) / 8 > n) { return 257; }
        int v = 0;
        for (int i = 0; i < width; ++i, ++bit) { v = v << 1 | ((in[bit >> 3] >> (7 - (bit & 7))) & 1); }
        return v;
    };
    while (out.size() < want) {
        const int code = read();
        if (code == 257) { break; }
        if (code == 256) { reset(), width = 9, prev.clear(); continue; }
        std::vector<std::uint8_t> entry;
        if (std::size_t(code) < table.size()) { entry = table[std::size_t(code)]; }
        else if (std::size_t(code) == table.size() && !prev.empty()) { entry = prev, entry.push_back(prev[0]); }
        else { return false; }
        out.insert(out.end(), entry.begin(), entry.end());
        if (!prev.empty() && table.size() < 4096) { prev.push_back(entry[0]), table.push_back(prev); }
        prev = std::move(entry);
        const std::size_t next = table.size() + 1; // TIFF's "early change"
        width = next >= 2048 ? 12 : next >= 1024 ? 11 : next >= 512 ? 10 : 9;
    }
    return true;
}

} // namespace

std::optional<ImageRgba8> DecodeTiff(std::span<const std::byte> file, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<ImageRgba8> {
        if (error) { *error = why; }
        return std::nullopt;
    };
    const auto* b = reinterpret_cast<const std::uint8_t*>(file.data());
    const std::size_t size = file.size();
    if (size < 8 || !((b[0] == 'I' && b[1] == 'I') || (b[0] == 'M' && b[1] == 'M'))) { return fail("not a TIFF file"); }
    const bool le = b[0] == 'I';
    auto u16 = [&](std::size_t at) -> std::uint32_t { return at + 2 > size ? 0u : le ? b[at] | b[at + 1] << 8 : b[at] << 8 | b[at + 1]; };
    auto u32 = [&](std::size_t at) -> std::uint32_t {
        return at + 4 > size ? 0u : le ? std::uint32_t(b[at] | b[at + 1] << 8 | b[at + 2] << 16) | std::uint32_t(b[at + 3]) << 24
                                       : std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3]);
    };
    if (u16(2) != 42) { return fail("not a classic TIFF (BigTIFF is not supported)"); }
    const std::size_t ifd = u32(4);
    const std::uint32_t entries = u16(ifd);
    if (ifd + 2 + std::size_t(entries) * 12 > size || entries > 1000) { return fail("corrupt TIFF directory"); }
    std::uint32_t width = 0, height = 0, compression = 1, photometric = 2, spp = 1, rowsPerStrip = ~0u, predictor = 1, planar = 1;
    std::uint32_t subX = 2, subY = 2; // YCbCr subsampling (tag 530; TIFF's default 2 x 2)
    float ref[6] = {0, 255, 128, 255, 128, 255}, coef[3] = {0.299f, 0.587f, 0.114f}; // ReferenceBlackWhite, YCbCrCoefficients
    std::vector<std::uint32_t> bits, offsets, counts, colourMap;
    for (std::uint32_t e = 0; e < entries; ++e) {
        const std::size_t at = ifd + 2 + std::size_t(e) * 12;
        const std::uint32_t tag = u16(at), type = u16(at + 2), count = u32(at + 4);
        if (type == 5 && (tag == 532 || tag == 529) && count <= 6) { // rationals
            const std::size_t data = u32(at + 8);
            if (data + std::size_t(count) * 8 > size) { return fail("corrupt TIFF tag"); }
            for (std::uint32_t i = 0; i < count; ++i) {
                const float v = float(u32(data + i * 8)) / float(std::max(u32(data + i * 8 + 4), 1u));
                (tag == 532 ? ref : coef)[i] = v;
            }
            continue;
        }
        const std::uint32_t unit = type == 3 ? 2 : type == 4 ? 4 : type == 1 ? 1 : 0;
        if (!unit || count > (1u << 24)) { continue; }
        const std::size_t data = std::size_t(unit) * count <= 4 ? at + 8 : u32(at + 8);
        if (data + std::size_t(unit) * count > size) { return fail("corrupt TIFF tag"); }
        auto values = [&] {
            std::vector<std::uint32_t> v(count);
            for (std::uint32_t i = 0; i < count; ++i) { v[i] = unit == 2 ? u16(data + i * 2) : unit == 4 ? u32(data + i * 4) : b[data + i]; }
            return v;
        };
        const std::uint32_t first = count ? values()[0] : 0;
        switch (tag) {
        case 256: width = first; break;
        case 257: height = first; break;
        case 258: bits = values(); break;
        case 259: compression = first; break;
        case 262: photometric = first; break;
        case 273: offsets = values(); break;
        case 277: spp = first; break;
        case 278: rowsPerStrip = first; break;
        case 279: counts = values(); break;
        case 284: planar = first; break;
        case 317: predictor = first; break;
        case 320: colourMap = values(); break;
        case 530: if (count >= 2) { subX = values()[0], subY = values()[1]; } break;
        default: break;
        }
    }
    if (width == 0 || height == 0 || width > 16384 || height > 16384) { return fail("TIFF image size out of range"); }
    if (offsets.empty() || offsets.size() != counts.size()) { return fail("TIFF without strips (tiled TIFF is not supported)"); }
    if (planar != 1 || spp < 1 || spp > 4) { return fail("planar or unusual TIFF layout"); }
    const std::uint32_t depth = bits.empty() ? 1 : bits[0];
    if (!((depth == 8) || (photometric == 3 && depth <= 8))) { return fail("TIFF bit depth not supported (8-bit or palette only)"); }
    const bool ycc = photometric == 6 && spp == 3;
    if (ycc && !((subX == 1 || subX == 2 || subX == 4) && (subY == 1 || subY == 2 || subY == 4))) { return fail("TIFF YCbCr subsampling not supported"); }
    // YCbCr: data units of subX x subY lumas then Cb, Cr; rows of units (subY image rows each)
    const std::size_t unitsX = ycc ? (width + subX - 1) / subX : 0, unitBytes = ycc ? std::size_t(subX) * subY + 2 : 0;
    const std::size_t rowBytes = ycc ? unitsX * unitBytes : photometric == 3 ? (std::size_t(width) * depth + 7) / 8 : std::size_t(width) * spp;
    const std::size_t rows = ycc ? (height + subY - 1) / subY : height;
    if (ycc) { rowsPerStrip = rowsPerStrip == ~0u ? ~0u : (rowsPerStrip + subY - 1) / subY; } // (strips hold whole unit rows)
    const std::size_t want = rowBytes * rows;
    std::vector<std::uint8_t> raw;
    raw.reserve(want);
    for (std::size_t s = 0; s < offsets.size() && raw.size() < want; ++s) {
        if (offsets[s] > size || counts[s] > size - offsets[s]) { return fail("TIFF strip out of range"); }
        const std::uint8_t* in = b + offsets[s];
        const std::size_t n = counts[s];
        const std::size_t stripWant = std::min(want - raw.size(), rowBytes * std::min<std::size_t>(rowsPerStrip, rows));
        std::vector<std::uint8_t> strip;
        if (compression == 1) {
            strip.assign(in, in + std::min(n, stripWant));
        } else if (compression == 32773) { // PackBits
            for (std::size_t i = 0; i < n && strip.size() < stripWant;) {
                const int c = std::int8_t(in[i++]);
                if (c >= 0) {
                    const std::size_t len = std::min<std::size_t>(std::size_t(c) + 1, n - i);
                    strip.insert(strip.end(), in + i, in + i + len), i += len;
                } else if (c != -128 && i < n) {
                    strip.insert(strip.end(), std::size_t(1 - c), in[i++]);
                }
            }
        } else if (compression == 5) {
            if (!Lzw(in, n, strip, stripWant)) { return fail("corrupt TIFF LZW data"); }
        } else if (compression == 8 || compression == 32946) { // Deflate (zlib)
            int len = 0;
            char* out = stbi_zlib_decode_malloc_guesssize_headerflag(reinterpret_cast<const char*>(in), int(n), int(stripWant), &len, 1);
            if (!out) { return fail("corrupt TIFF Deflate data"); }
            strip.assign(out, out + len);
            stbi_image_free(out);
        } else {
            return fail("TIFF compression not supported (none, PackBits, LZW, Deflate)");
        }
        strip.resize(std::min(strip.size(), stripWant));
        if (predictor == 2 && depth == 8 && !ycc) { // horizontal differencing, per row
            const std::size_t rows = strip.size() / rowBytes;
            for (std::size_t r = 0; r < rows; ++r) {
                for (std::size_t x = spp; x < rowBytes; ++x) { strip[r * rowBytes + x] = std::uint8_t(strip[r * rowBytes + x] + strip[r * rowBytes + x - spp]); }
            }
        }
        raw.insert(raw.end(), strip.begin(), strip.end());
    }
    if (raw.size() < want) { return fail("truncated TIFF image data"); }
    ImageRgba8 img;
    img.width = int(width), img.height = int(height);
    img.rgba.resize(std::size_t(width) * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t* o = &img.rgba[(std::size_t(y) * width + x) * 4];
            const std::uint8_t* p = &raw[std::min(raw.size() - 1, std::size_t(y) * rowBytes + (photometric == 3 || ycc ? 0 : std::size_t(x) * spp))];
            if (ycc) { // TIFF 6 section 21: ReferenceBlackWhite range, YCbCrCoefficients matrix
                const std::uint8_t* u = &raw[std::size_t(y / subY) * rowBytes + std::size_t(x / subX) * unitBytes];
                const float lum = (float(u[(y % subY) * subX + x % subX]) - ref[0]) * 255.0f / std::max(ref[1] - ref[0], 1.0f);
                const float cb = (float(u[subX * subY]) - ref[2]) * 127.0f / std::max(ref[3] - ref[2], 1.0f);
                const float cr = (float(u[subX * subY + 1]) - ref[4]) * 127.0f / std::max(ref[5] - ref[4], 1.0f);
                const float r = lum + cr * (2.0f - 2.0f * coef[0]), bl = lum + cb * (2.0f - 2.0f * coef[2]);
                const float g = (lum - coef[0] * r - coef[2] * bl) / coef[1];
                auto c = [](float v) { return std::uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f)); };
                o[0] = c(r), o[1] = c(g), o[2] = c(bl), o[3] = 255;
            } else if (photometric == 3) { // palette: colour map is 3 * 2^depth 16-bit values (R... G... B...)
                const std::size_t bitAt = std::size_t(x) * depth;
                const std::uint32_t i = (p[bitAt / 8] >> (8 - depth - bitAt % 8)) & ((1u << depth) - 1);
                const std::size_t n = std::size_t(1) << depth;
                if (colourMap.size() < 3 * n) { return fail("TIFF palette missing"); }
                o[0] = std::uint8_t(colourMap[i] >> 8), o[1] = std::uint8_t(colourMap[n + i] >> 8), o[2] = std::uint8_t(colourMap[2 * n + i] >> 8), o[3] = 255;
            } else if (spp >= 3) {
                o[0] = p[0], o[1] = p[1], o[2] = p[2], o[3] = spp == 4 ? p[3] : 255;
            } else {
                const std::uint8_t g = photometric == 0 ? std::uint8_t(255 - p[0]) : p[0]; // 0 = white is zero
                o[0] = o[1] = o[2] = g, o[3] = spp == 2 ? p[1] : 255;
            }
        }
    }
    return img;
}

} // namespace macro
