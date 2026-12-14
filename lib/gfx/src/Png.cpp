// PNG encoder: 8- or 16-bit RGBA, sRGB-encoded from linear values. Dependency-free and lossless.
//
// Compression is the textbook pipeline, kept short enough to read in one sitting:
//   1. PNG row filters (None/Sub/Up/Average/Paeth), chosen per row by the "minimum sum of absolute
//      differences" heuristic from the PNG specification (section 12.8);
//   2. LZ77 with a 32 KiB window and hash chains (3-byte hashes);
//   3. deflate with the fixed Huffman code (RFC 1951 3.2.6), so no code tables are stored.
// Dynamic Huffman codes would save another ~10-20%; not worth the code yet. Effort 0 writes stored blocks.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <vector>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

namespace {

using Bytes = std::vector<std::uint8_t>;

std::uint32_t Crc(const std::uint8_t* data, std::size_t n, std::uint32_t crc = 0xffffffffu) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) { c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1; }
            t[i] = c;
        }
        return t;
    }();
    for (std::size_t i = 0; i < n; ++i) { crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8); }
    return crc;
}

void Be32(Bytes& v, std::uint32_t x) {
    v.push_back(std::uint8_t(x >> 24)), v.push_back(std::uint8_t(x >> 16)), v.push_back(std::uint8_t(x >> 8)), v.push_back(std::uint8_t(x));
}

void Chunk(Bytes& out, const char* type, const Bytes& data) {
    const std::size_t start = out.size();
    Be32(out, static_cast<std::uint32_t>(data.size()));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    Be32(out, Crc(out.data() + start + 4, out.size() - start - 4) ^ 0xffffffffu);
}

float Srgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

// ---- 1. row filters ----------------------------------------------------------------------

std::uint8_t Paeth(int a, int b, int c) {
    const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return std::uint8_t(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

/// Appends filter byte + filtered row. `prev` is the previous unfiltered row (zeros for the first).
void FilterRow(Bytes& out, const std::uint8_t* row, const std::uint8_t* prev, std::size_t n, std::size_t bpp, bool tryAll) {
    std::array<Bytes, 5> cand;
    std::size_t best = 0;
    std::uint64_t bestCost = ~0ull;
    for (std::size_t f = 0; f < (tryAll ? 5u : 1u); ++f) {
        Bytes& c = cand[f];
        c.resize(n);
        std::uint64_t cost = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const int a = i >= bpp ? row[i - bpp] : 0, b = prev[i], cc = i >= bpp ? prev[i - bpp] : 0;
            const int pred = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : Paeth(a, b, cc);
            c[i] = std::uint8_t(row[i] - pred);
            cost += std::uint64_t(std::abs(int(std::int8_t(c[i])))); // spec heuristic: signed magnitude
        }
        if (cost < bestCost) { bestCost = cost, best = f; }
    }
    out.push_back(std::uint8_t(best));
    out.insert(out.end(), cand[best].begin(), cand[best].end());
}

// ---- 2 + 3. LZ77 + fixed-Huffman deflate --------------------------------------------------

struct BitWriter {
    Bytes& out;
    std::uint32_t acc = 0;
    int count = 0;
    void Bits(std::uint32_t value, int n) { // LSB first, as deflate wants
        acc |= value << count;
        count += n;
        while (count >= 8) { out.push_back(std::uint8_t(acc)), acc >>= 8, count -= 8; }
    }
    void Huffman(std::uint32_t code, int n) { // Huffman codes are defined MSB first: reverse them
        std::uint32_t r = 0;
        for (int i = 0; i < n; ++i) { r = (r << 1) | ((code >> i) & 1u); }
        Bits(r, n);
    }
    void Flush() { if (count > 0) { out.push_back(std::uint8_t(acc)), acc = 0, count = 0; } }
};

constexpr std::array<std::uint16_t, 29> kLenBase = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<std::uint8_t, 29> kLenExtra = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<std::uint16_t, 30> kDistBase = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<std::uint8_t, 30> kDistExtra = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void Symbol(BitWriter& w, unsigned s) { // fixed literal/length code (RFC 1951 3.2.6)
    if (s < 144) { w.Huffman(0x30 + s, 8); }
    else if (s < 256) { w.Huffman(0x190 + (s - 144), 9); }
    else if (s < 280) { w.Huffman(s - 256, 7); }
    else { w.Huffman(0xc0 + (s - 280), 8); }
}

void Match(BitWriter& w, unsigned length, unsigned distance) {
    unsigned i = 28;
    while (kLenBase[i] > length) { --i; }
    Symbol(w, 257 + i);
    w.Bits(length - kLenBase[i], kLenExtra[i]);
    unsigned d = 29;
    while (kDistBase[d] > distance) { --d; }
    w.Huffman(d, 5);
    w.Bits(distance - kDistBase[d], kDistExtra[d]);
}

void DeflateFixed(Bytes& out, const Bytes& in, int maxChain) {
    constexpr std::size_t kWindow = 32768, kHashSize = 1u << 15, kMaxLen = 258;
    std::vector<std::int32_t> head(kHashSize, -1), prev(kWindow, -1);
    auto hash = [&](std::size_t i) { return ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & (kHashSize - 1); };
    BitWriter w{out};
    w.Bits(1, 1), w.Bits(1, 2); // final block, fixed Huffman
    std::size_t i = 0;
    while (i < in.size()) {
        unsigned bestLen = 0, bestDist = 0;
        if (i + 2 < in.size()) {
            const std::size_t h = hash(i);
            std::int32_t cand = head[h];
            const std::size_t limit = std::min(kMaxLen, in.size() - i);
            for (int chain = 0; cand >= 0 && i - std::size_t(cand) <= kWindow - 1 && chain < maxChain; ++chain) {
                const std::uint8_t* a = &in[std::size_t(cand)];
                const std::uint8_t* b = &in[i];
                if (a[bestLen] == b[bestLen]) { // quick reject: must beat the current best
                    unsigned len = 0;
                    while (len < limit && a[len] == b[len]) { ++len; }
                    if (len > bestLen) { bestLen = len, bestDist = unsigned(i - std::size_t(cand)); }
                    if (len == limit) { break; }
                }
                cand = prev[std::size_t(cand) & (kWindow - 1)];
            }
        }
        const std::size_t advance = bestLen >= 3 ? bestLen : 1;
        if (bestLen >= 3) { Match(w, bestLen, bestDist); } else { Symbol(w, in[i]); }
        for (std::size_t k = 0; k < advance; ++k, ++i) { // insert every position we pass into the hash chains
            if (i + 2 < in.size()) {
                const std::size_t h = hash(i);
                prev[i & (kWindow - 1)] = head[h];
                head[h] = std::int32_t(i);
            }
        }
    }
    Symbol(w, 256); // end of block
    w.Flush();
}

void DeflateStored(Bytes& z, const Bytes& raw) {
    for (std::size_t off = 0; off < raw.size() || off == 0;) {
        const std::size_t n = std::min<std::size_t>(65535, raw.size() - off);
        const bool last = off + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(std::uint8_t(n)), z.push_back(std::uint8_t(n >> 8));
        z.push_back(std::uint8_t(~n)), z.push_back(std::uint8_t(~n >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(off), raw.begin() + static_cast<std::ptrdiff_t>(off + n));
        off += n;
        if (last) { break; }
    }
}

} // namespace

ByteBuffer EncodePng(const ImageData& image, PngOptions options) {
    const std::uint32_t w = image.desc.width, h = image.desc.height;
    if (w == 0 || h == 0 || image.rgba.size() < std::size_t(w) * h * 4) { return {}; }
    const std::size_t bpp = options.sixteenBit ? 8 : 4, rowBytes = std::size_t(w) * bpp;

    // Raw scanlines, top row first (images store row 0 at the bottom), then filtered.
    Bytes filtered;
    filtered.reserve((rowBytes + 1) * h);
    Bytes row(rowBytes), prevRow(rowBytes, 0);
    for (std::uint32_t y = 0; y < h; ++y) {
        const float* p = image.rgba.data() + std::size_t(h - 1 - y) * w * 4;
        for (std::uint32_t x = 0; x < w * 4; ++x) {
            const float v = (x % 4 == 3) ? std::clamp(p[x], 0.0f, 1.0f) : Srgb(p[x]);
            if (options.sixteenBit) {
                const auto q = static_cast<std::uint16_t>(std::lround(v * 65535.0f));
                row[x * 2] = std::uint8_t(q >> 8), row[x * 2 + 1] = std::uint8_t(q);
            } else {
                row[x] = static_cast<std::uint8_t>(std::lround(v * 255.0f));
            }
        }
        if (options.effort <= 0) {
            filtered.push_back(0);
            filtered.insert(filtered.end(), row.begin(), row.end());
        } else {
            FilterRow(filtered, row.data(), prevRow.data(), rowBytes, bpp, true);
        }
        std::swap(row, prevRow);
    }

    Bytes z = {0x78, 0x01}; // zlib header: deflate, 32 KiB window
    if (options.effort <= 0) { DeflateStored(z, filtered); } else { DeflateFixed(z, filtered, options.effort >= 2 ? 256 : 24); }
    std::uint32_t s1 = 1, s2 = 0;
    for (std::uint8_t b : filtered) { s1 = (s1 + b) % 65521, s2 = (s2 + s1) % 65521; }
    Be32(z, (s2 << 16) | s1);

    Bytes png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    Bytes ihdr;
    Be32(ihdr, w), Be32(ihdr, h);
    ihdr.insert(ihdr.end(), {std::uint8_t(options.sixteenBit ? 16 : 8), 6, 0, 0, 0}); // RGBA, deflate, no interlace
    Chunk(png, "IHDR", ihdr);
    Chunk(png, "sRGB", {0}); // perceptual intent
    Chunk(png, "IDAT", z);
    Chunk(png, "IEND", {});
    ByteBuffer out(png.size());
    std::copy(png.begin(), png.end(), reinterpret_cast<std::uint8_t*>(out.data()));
    return out;
}

bool SaveImage(VirtualFileSystem& files, const Uri& uri, const ImageData& image, PngOptions options) {
    const ByteBuffer png = EncodePng(image, options);
    return !png.empty() && files.Write(uri, png.data(), png.size());
}

} // namespace macro::gfx
