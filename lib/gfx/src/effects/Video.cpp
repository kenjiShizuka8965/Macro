#include "macro/gfx/effects/Video.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "macro/gfx/lib/Colour.hpp"

namespace macro::gfx {

void PackNv12Carrier(std::span<const std::uint8_t> nv12, std::uint32_t w, std::uint32_t h, std::vector<std::uint32_t>& carrier) {
    const std::uint32_t cw = Nv12CarrierWidth(w), ch = (h + 1) / 2, pairs = (w + 1) / 2;
    carrier.assign(std::size_t(cw) * Nv12CarrierHeight(h), 0u);
    if (nv12.size() < std::size_t(w) * h + std::size_t(pairs) * ch * 2) { return; }
    auto* dst = reinterpret_cast<std::uint8_t*>(carrier.data()); // (little-endian words: byte i of a row = channel i % 4)
    const std::size_t stride = std::size_t(cw) * 4;
    for (std::uint32_t r = 0; r < h; ++r) { std::memcpy(dst + r * stride, nv12.data() + std::size_t(r) * w, w); }
    const std::uint8_t* uv = nv12.data() + std::size_t(w) * h;
    for (std::uint32_t r = 0; r < ch; ++r) { std::memcpy(dst + (h + r) * stride, uv + std::size_t(r) * pairs * 2, std::size_t(pairs) * 2); }
}

namespace {

struct Matrix {
    float yScale, yOffset, cScale; // Y = (y - yOffset) * yScale, C = (c - 128/255) * cScale (inputs 0..1)
    float rCr, gCb, gCr, bCb;
};

Matrix MatrixFor(Nv12Colour c) {
    Matrix m{};
    m.yScale = c.fullRange ? 1.0f : 255.0f / 219.0f, m.yOffset = c.fullRange ? 0.0f : 16.0f / 255.0f, m.cScale = c.fullRange ? 1.0f : 255.0f / 224.0f;
    if (c.bt709) { m.rCr = 1.5748f, m.gCb = -0.187324f, m.gCr = -0.468124f, m.bCb = 1.8556f; }
    else { m.rCr = 1.402f, m.gCb = -0.344136f, m.gCr = -0.714136f, m.bCb = 1.772f; }
    return m;
}

float SrgbDecodeCpu(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

} // namespace

// Chroma siting: H.264 / HEVC default (left): chroma sample i sits on luma column 2i, between rows 2j and 2j + 1.
Image Nv12ToLinear(FrameBuilder& f, std::string_view name, Image carrier, std::uint32_t w, std::uint32_t h, Nv12Colour colour) {
    const Matrix m = MatrixFor(colour);
    const float maxPair = float((w + 1) / 2 - 1), maxCRow = float((h + 1) / 2 - 1), chromaTop = float(h);
    return f.Kernel(std::string(name), {carrier}, {w, h, Format::RGBA16F}, [=](KernelContext& k) {
        const Expr p = k.Pixel() - 0.5f; // integer pixel
        // Luma: byte x of row y = channel (x % 4) of word x / 4.
        const Expr word = Floor(p.x() * 0.25f);
        const Expr lane = p.x() - word * 4.0f;
        const Expr texel = k.Texel(0, Combine(word, p.y(), 0.0f, 0.0f));
        const Expr oneHot = Combine(Less(lane, 0.5f), Less(Abs(lane - 1.0f), 0.5f), Less(Abs(lane - 2.0f), 0.5f), Less(2.5f, lane));
        const Expr y = Dot4(texel, oneHot);
        // Chroma pair i: bytes 2i, 2i + 1 = .xy of word i / 2 (i even) or .zw (i odd). Bilinear over 4 pairs.
        auto pair = [&](Expr i, Expr row) {
            const Expr wd = Floor(i * 0.5f);
            const Expr t = k.Texel(0, Combine(wd, chromaTop + row, 0.0f, 0.0f));
            return Mix(t.Swz(0, 1, 0, 1), t.Swz(2, 3, 2, 3), i - wd * 2.0f);
        };
        const Expr cx = p.x() * 0.5f, cy = Max(p.y() * 0.5f - 0.25f, 0.0f);
        const Expr x0 = Floor(cx), y0 = Floor(cy), fx = cx - x0, fy = cy - y0;
        const Expr x1 = Min(x0 + 1.0f, maxPair), y1 = Min(y0 + 1.0f, maxCRow);
        const Expr c = Mix(Mix(pair(x0, y0), pair(x1, y0), fx), Mix(pair(x0, y1), pair(x1, y1), fx), fy);
        const Expr Y = (y - m.yOffset) * m.yScale;
        const Expr cb = (c.x() - 128.0f / 255.0f) * m.cScale, cr = (c.y() - 128.0f / 255.0f) * m.cScale;
        const Expr rgb = Saturate(Combine(Y + cr * m.rCr, Y + cb * m.gCb + cr * m.gCr, Y + cb * m.bCb, 0.0f));
        const Expr lin = lib::SrgbDecode(rgb); // (video's transfer curve, close enough to sRGB's - as the CPU path decoded it)
        return Combine(lin.x(), lin.y(), lin.z(), 1.0f);
    });
}

void Nv12PixelReference(std::span<const std::uint8_t> nv12, std::uint32_t w, std::uint32_t h, std::uint32_t x, std::uint32_t y, Nv12Colour colour, float rgb[3]) {
    const Matrix m = MatrixFor(colour);
    const std::uint32_t pairs = (w + 1) / 2, crows = (h + 1) / 2;
    const std::uint8_t* uv = nv12.data() + std::size_t(w) * h;
    const float cx = float(x) * 0.5f, cy = std::max(float(y) * 0.5f - 0.25f, 0.0f);
    const std::uint32_t x0 = std::uint32_t(cx), y0 = std::uint32_t(cy), x1 = std::min(x0 + 1, pairs - 1), y1 = std::min(y0 + 1, crows - 1);
    const float fx = cx - float(x0), fy = cy - float(y0);
    float c[2];
    for (int k = 0; k < 2; ++k) {
        auto at = [&](std::uint32_t i, std::uint32_t r) { return float(uv[(std::size_t(r) * pairs + i) * 2 + k]) / 255.0f; };
        const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx, bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
        c[k] = top + (bottom - top) * fy;
    }
    const float Y = (float(nv12[std::size_t(y) * w + x]) / 255.0f - m.yOffset) * m.yScale;
    const float cb = (c[0] - 128.0f / 255.0f) * m.cScale, cr = (c[1] - 128.0f / 255.0f) * m.cScale;
    const float v[3] = {Y + cr * m.rCr, Y + cb * m.gCb + cr * m.gCr, Y + cb * m.bCb};
    for (int i = 0; i < 3; ++i) { rgb[i] = SrgbDecodeCpu(std::clamp(v[i], 0.0f, 1.0f)); }
}

} // namespace macro::gfx
