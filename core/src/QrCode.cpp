// QR code encoder (ISO/IEC 18004:2015), byte mode. The structure follows the standard's steps: data bits -> codewords
// with Reed-Solomon error correction per block -> interleave -> function patterns -> zigzag placement -> mask with
// the lowest penalty -> format and version bits. Checked module for module against the segno library (tests).
#include "macro/core/QrCode.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>

namespace macro {
namespace {

constexpr std::int8_t kEccPerBlock[4][41] = {
    {-1, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
};
constexpr std::int8_t kBlocks[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8, 8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},
};
constexpr int kFormatEcc[4] = {1, 0, 3, 2}; // L M Q H as the format bits write them

int RawDataModules(int ver) {
    int n = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        const int align = ver / 7 + 2;
        n -= (25 * align - 10) * align - 55;
        if (ver >= 7) { n -= 36; }
    }
    return n;
}
int DataCodewords(int ver, QrEcc e) { return RawDataModules(ver) / 8 - kEccPerBlock[int(e)][ver] * kBlocks[int(e)][ver]; }

std::uint8_t GfMul(std::uint8_t x, std::uint8_t y) { // GF(2^8) modulo x^8 + x^4 + x^3 + x^2 + 1
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return std::uint8_t(z);
}
std::vector<std::uint8_t> RsDivisor(int degree) {
    std::vector<std::uint8_t> r(std::size_t(degree), 0);
    r.back() = 1;
    std::uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (std::size_t j = 0; j < r.size(); ++j) {
            r[j] = GfMul(r[j], root);
            if (j + 1 < r.size()) { r[j] ^= r[j + 1]; }
        }
        root = GfMul(root, 0x02);
    }
    return r;
}
std::vector<std::uint8_t> RsRemainder(std::span<const std::uint8_t> data, const std::vector<std::uint8_t>& divisor) {
    std::vector<std::uint8_t> r(divisor.size(), 0);
    for (std::uint8_t b : data) {
        const std::uint8_t factor = b ^ r[0];
        r.erase(r.begin()), r.push_back(0);
        for (std::size_t i = 0; i < r.size(); ++i) { r[i] ^= GfMul(divisor[i], factor); }
    }
    return r;
}

struct Grid {
    int size;
    std::vector<std::uint8_t> dark, function;
    explicit Grid(int s) : size(s), dark(std::size_t(s * s), 0), function(std::size_t(s * s), 0) {}
    void Set(int x, int y, bool d) { dark[std::size_t(y * size + x)] = d, function[std::size_t(y * size + x)] = 1; }
    bool Get(int x, int y) const { return dark[std::size_t(y * size + x)] != 0; }
};

std::vector<int> AlignmentPositions(int ver) {
    if (ver == 1) { return {}; }
    const int count = ver / 7 + 2;
    const int step = (ver * 8 + count * 3 + 5) / (count * 4 - 4) * 2;
    std::vector<int> r{6};
    for (int pos = ver * 4 + 10; int(r.size()) < count; pos -= step) { r.insert(r.begin() + 1, pos); }
    return r;
}

void DrawFormat(Grid& g, QrEcc e, int mask) {
    const int data = kFormatEcc[int(e)] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i) { rem = (rem << 1) ^ ((rem >> 9) * 0x537); }
    const int bits = (data << 10 | rem) ^ 0x5412;
    auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
    for (int i = 0; i <= 5; ++i) { g.Set(8, i, bit(i)); }
    g.Set(8, 7, bit(6)), g.Set(8, 8, bit(7)), g.Set(7, 8, bit(8));
    for (int i = 9; i < 15; ++i) { g.Set(14 - i, 8, bit(i)); }
    for (int i = 0; i < 8; ++i) { g.Set(g.size - 1 - i, 8, bit(i)); }
    for (int i = 8; i < 15; ++i) { g.Set(8, g.size - 15 + i, bit(i)); }
    g.Set(8, g.size - 8, true); // (always dark)
}

void DrawFunctionPatterns(Grid& g, int ver) {
    for (int i = 0; i < g.size; ++i) { g.Set(6, i, i % 2 == 0), g.Set(i, 6, i % 2 == 0); } // timing
    auto finder = [&](int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= g.size || y >= g.size) { continue; }
                const int d = std::max(std::abs(dx), std::abs(dy));
                g.Set(x, y, d != 2 && d != 4);
            }
        }
    };
    finder(3, 3), finder(g.size - 4, 3), finder(3, g.size - 4);
    const std::vector<int> align = AlignmentPositions(ver);
    const int n = int(align.size());
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) { continue; } // (the finders' corners)
            for (int dy = -2; dy <= 2; ++dy) { for (int dx = -2; dx <= 2; ++dx) { g.Set(align[i] + dx, align[j] + dy, std::max(std::abs(dx), std::abs(dy)) != 1); } }
        }
    }
    DrawFormat(g, QrEcc::L, 0); // (reserve the area; written for real once the mask is chosen)
    if (ver >= 7) {
        int rem = ver;
        for (int i = 0; i < 12; ++i) { rem = (rem << 1) ^ ((rem >> 11) * 0x1F25); }
        const long bits = long(ver) << 12 | rem;
        for (int i = 0; i < 18; ++i) {
            const bool b = ((bits >> i) & 1) != 0;
            const int a = g.size - 11 + i % 3, c = i / 3;
            g.Set(a, c, b), g.Set(c, a, b);
        }
    }
}

void DrawCodewords(Grid& g, const std::vector<std::uint8_t>& data) {
    std::size_t i = 0;
    for (int right = g.size - 1; right >= 1; right -= 2) {
        if (right == 6) { right = 5; }
        for (int vert = 0; vert < g.size; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? g.size - 1 - vert : vert;
                if (!g.function[std::size_t(y * g.size + x)] && i < data.size() * 8) {
                    g.dark[std::size_t(y * g.size + x)] = (data[i >> 3] >> (7 - int(i & 7))) & 1;
                    ++i;
                }
            }
        }
    }
}

void ApplyMask(Grid& g, int mask) {
    for (int y = 0; y < g.size; ++y) {
        for (int x = 0; x < g.size; ++x) {
            bool invert = false;
            switch (mask) {
                case 0: invert = (x + y) % 2 == 0; break;
                case 1: invert = y % 2 == 0; break;
                case 2: invert = x % 3 == 0; break;
                case 3: invert = (x + y) % 3 == 0; break;
                case 4: invert = (x / 3 + y / 2) % 2 == 0; break;
                case 5: invert = x * y % 2 + x * y % 3 == 0; break;
                case 6: invert = (x * y % 2 + x * y % 3) % 2 == 0; break;
                default: invert = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
            }
            if (invert && !g.function[std::size_t(y * g.size + x)]) { g.dark[std::size_t(y * g.size + x)] ^= 1; }
        }
    }
}

/// The standard's penalty (N1 runs, N2 2x2 blocks, N3 finder-like 1:1:3:1:1 runs with 4 light modules beside, N4
/// dark/light balance).
long Penalty(const Grid& g) {
    long result = 0;
    const int n = g.size;
    auto line = [&](bool rows) {
        for (int a = 0; a < n; ++a) {
            int run = 0;
            bool colour = false;
            std::vector<std::uint8_t> v(static_cast<std::size_t>(n));
            for (int b = 0; b < n; ++b) { v[std::size_t(b)] = rows ? g.Get(b, a) : g.Get(a, b); }
            for (int b = 0; b < n; ++b) {
                if (b == 0 || v[std::size_t(b)] != colour) { if (run >= 5) { result += 3 + run - 5; } colour = v[std::size_t(b)], run = 1; }
                else { ++run; }
            }
            if (run >= 5) { result += 3 + run - 5; }
            // 1011101 with 0000 before or after (light outside the symbol counts)
            auto at = [&](int i) { return i >= 0 && i < n && v[std::size_t(i)] != 0; };
            for (int b = -4; b < n; ++b) {
                static constexpr int pattern[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
                bool fwd = true, back = true;
                for (int k = 0; k < 11 && (fwd || back); ++k) {
                    fwd &= at(b + k) == (pattern[k] != 0);
                    back &= at(b + k) == (pattern[10 - k] != 0);
                }
                result += (fwd ? 40 : 0) + (back ? 40 : 0);
            }
        }
    };
    line(true), line(false);
    for (int y = 0; y + 1 < n; ++y) {
        for (int x = 0; x + 1 < n; ++x) {
            const bool c = g.Get(x, y);
            if (c == g.Get(x + 1, y) && c == g.Get(x, y + 1) && c == g.Get(x + 1, y + 1)) { result += 3; }
        }
    }
    long dark = 0;
    for (std::uint8_t d : g.dark) { dark += d; }
    const long total = long(n) * n;
    const long k = (std::abs(dark * 20 - total * 10) + total - 1) / total - 1;
    result += std::max(0L, k) * 10;
    return result;
}

} // namespace

bool EncodeQr(std::span<const std::uint8_t> data, QrCode& out, QrEcc ecc, int minVersion, int maxVersion, int mask) {
    minVersion = std::clamp(minVersion, 1, 40), maxVersion = std::clamp(maxVersion, minVersion, 40);
    int ver = minVersion;
    for (;; ++ver) {
        const int countBits = ver < 10 ? 8 : 16;
        if (4 + countBits + int(data.size()) * 8 <= DataCodewords(ver, ecc) * 8 && data.size() < (1u << countBits)) { break; }
        if (ver == maxVersion) { return false; }
    }
    // data bits: byte mode, count, bytes, terminator, padding
    const int capacity = DataCodewords(ver, ecc) * 8;
    std::vector<bool> bits;
    auto put = [&](std::uint32_t v, int n) { for (int i = n - 1; i >= 0; --i) { bits.push_back(((v >> i) & 1) != 0); } };
    put(0x4, 4), put(std::uint32_t(data.size()), ver < 10 ? 8 : 16);
    for (std::uint8_t b : data) { put(b, 8); }
    put(0, std::min(4, capacity - int(bits.size())));
    put(0, (8 - int(bits.size()) % 8) % 8);
    for (std::uint8_t pad = 0xEC; int(bits.size()) < capacity; pad ^= 0xEC ^ 0x11) { put(pad, 8); }
    std::vector<std::uint8_t> codewords(bits.size() / 8, 0);
    for (std::size_t i = 0; i < bits.size(); ++i) { codewords[i >> 3] |= std::uint8_t(bits[i] << (7 - (i & 7))); }
    // error correction per block, then interleave
    const int blocks = kBlocks[int(ecc)][ver], eccLen = kEccPerBlock[int(ecc)][ver], raw = RawDataModules(ver) / 8;
    const int shortBlocks = blocks - raw % blocks, shortLen = raw / blocks;
    const std::vector<std::uint8_t> divisor = RsDivisor(eccLen);
    std::vector<std::vector<std::uint8_t>> parts;
    for (int i = 0, k = 0; i < blocks; ++i) {
        const int len = shortLen - eccLen + (i < shortBlocks ? 0 : 1);
        std::vector<std::uint8_t> block(codewords.begin() + k, codewords.begin() + k + len);
        k += len;
        const std::vector<std::uint8_t> e = RsRemainder(block, divisor);
        if (i < shortBlocks) { block.push_back(0); } // (a gap so every block lines up)
        block.insert(block.end(), e.begin(), e.end());
        parts.push_back(std::move(block));
    }
    std::vector<std::uint8_t> all;
    for (std::size_t i = 0; i < parts[0].size(); ++i) {
        for (int j = 0; j < blocks; ++j) {
            if (i != std::size_t(shortLen - eccLen) || j >= shortBlocks) { all.push_back(parts[std::size_t(j)][i]); }
        }
    }
    Grid g(ver * 4 + 17);
    DrawFunctionPatterns(g, ver);
    DrawCodewords(g, all);
    if (mask < 0 || mask > 7) {
        long best = -1;
        for (int m = 0; m < 8; ++m) {
            ApplyMask(g, m), DrawFormat(g, ecc, m);
            const long p = Penalty(g);
            if (best < 0 || p < best) { best = p, mask = m; }
            ApplyMask(g, m); // (undo: masking is an XOR)
        }
    }
    ApplyMask(g, mask), DrawFormat(g, ecc, mask);
    out.version = ver, out.size = g.size, out.mask = mask, out.ecc = ecc, out.modules = std::move(g.dark);
    return true;
}

} // namespace macro
