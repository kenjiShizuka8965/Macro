#include "macro/core/media/ImageOps.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace macro::image {
namespace {

constexpr float kPi = 3.14159265358979f;

const std::array<float, 256>& SrgbToLinear() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const float c = float(i) / 255.0f;
            t[std::size_t(i)] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return table;
}
constexpr int kEncodeSize = 4096;
const std::array<std::uint8_t, kEncodeSize + 1>& LinearToSrgb() {
    static const std::array<std::uint8_t, kEncodeSize + 1> table = [] {
        std::array<std::uint8_t, kEncodeSize + 1> t{};
        for (int i = 0; i <= kEncodeSize; ++i) {
            const float l = float(i) / float(kEncodeSize);
            const float c = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
            t[std::size_t(i)] = std::uint8_t(std::clamp(c * 255.0f + 0.5f, 0.0f, 255.0f));
        }
        return t;
    }();
    return table;
}
std::uint8_t ToByte(float v) { return std::uint8_t(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); }

ImageRgba8 Blank(int w, int h) {
    ImageRgba8 out;
    out.width = std::max(w, 0), out.height = std::max(h, 0);
    out.rgba.assign(std::size_t(out.width) * std::size_t(out.height) * 4, 0);
    return out;
}
std::uint32_t Px(const ImageRgba8& img, int x, int y) {
    x = std::clamp(x, 0, img.width - 1), y = std::clamp(y, 0, img.height - 1);
    std::uint32_t p;
    std::memcpy(&p, &img.rgba[(std::size_t(y) * std::size_t(img.width) + std::size_t(x)) * 4], 4);
    return p;
}
void Put(ImageRgba8& img, int x, int y, std::uint32_t p) { std::memcpy(&img.rgba[(std::size_t(y) * std::size_t(img.width) + std::size_t(x)) * 4], &p, 4); }

float Kernel(Filter f, float x) {
    x = std::fabs(x);
    switch (f) {
    case Filter::Box: return x <= 0.5f ? 1.0f : 0.0f;
    case Filter::Bilinear: return x < 1.0f ? 1.0f - x : 0.0f;
    case Filter::Lanczos3: {
        if (x < 1e-6f) { return 1.0f; }
        if (x >= 3.0f) { return 0.0f; }
        const float px = kPi * x;
        return 3.0f * std::sin(px) * std::sin(px / 3.0f) / (px * px);
    }
    case Filter::Nearest: break;
    }
    return 0.0f;
}
float Radius(Filter f) { return f == Filter::Lanczos3 ? 3.0f : f == Filter::Bilinear ? 1.0f : 0.5f; }

/// For each output sample: the first source index and its normalised weights (`taps` per sample, edges clamped).
struct Weights {
    int taps = 0;
    std::vector<int> first;
    std::vector<float> w;
};
Weights MakeWeights(int srcSize, int dstSize, Filter filter) {
    Weights out;
    const float scale = float(srcSize) / float(dstSize);
    const float widen = std::max(scale, 1.0f); // shrinking: stretch the kernel so it averages instead of aliasing
    const float support = Radius(filter) * widen;
    out.taps = int(std::ceil(support * 2.0f)) + 1;
    out.first.resize(std::size_t(dstSize));
    out.w.assign(std::size_t(dstSize) * std::size_t(out.taps), 0.0f);
    std::vector<float> tmp(std::size_t(out.taps));
    for (int i = 0; i < dstSize; ++i) {
        const float centre = (float(i) + 0.5f) * scale - 0.5f;
        const int first = int(std::floor(centre - support)) + 1;
        float sum = 0.0f;
        for (int t = 0; t < out.taps; ++t) {
            tmp[std::size_t(t)] = Kernel(filter, (float(first + t) - centre) / widen);
            sum += tmp[std::size_t(t)];
        }
        if (sum == 0.0f) { // (box on an exact half: take the nearest)
            const int nearest = std::clamp(int(std::lround(centre)) - first, 0, out.taps - 1);
            tmp.assign(tmp.size(), 0.0f), tmp[std::size_t(nearest)] = 1.0f, sum = 1.0f;
        }
        // fold taps that fall outside the image onto the edge pixel (clamp addressing), so `first` stays in range
        std::vector<float> folded(std::size_t(out.taps), 0.0f);
        const int start = std::clamp(first, 0, std::max(srcSize - out.taps, 0));
        for (int t = 0; t < out.taps; ++t) {
            const int src = std::clamp(first + t, 0, srcSize - 1);
            const int slot = std::clamp(src - start, 0, out.taps - 1);
            folded[std::size_t(slot)] += tmp[std::size_t(t)] / sum;
        }
        out.first[std::size_t(i)] = start;
        std::copy(folded.begin(), folded.end(), out.w.begin() + std::ptrdiff_t(std::size_t(i) * std::size_t(out.taps)));
    }
    return out;
}

} // namespace

ImageRgba8 Resize(const ImageRgba8& src, int width, int height, const ResizeOptions& options) {
    width = std::max(width, 1), height = std::max(height, 1);
    if (src.width <= 0 || src.height <= 0) { return Blank(width, height); }
    if (width == src.width && height == src.height) { return src; }
    ImageRgba8 out = Blank(width, height);
    if (options.filter == Filter::Nearest) {
        for (int y = 0; y < height; ++y) {
            const int sy = std::min(int((std::int64_t(y) * 2 + 1) * src.height / (std::int64_t(height) * 2)), src.height - 1);
            for (int x = 0; x < width; ++x) {
                const int sx = std::min(int((std::int64_t(x) * 2 + 1) * src.width / (std::int64_t(width) * 2)), src.width - 1);
                Put(out, x, y, Px(src, sx, sy));
            }
        }
        return out;
    }
    // decode to premultiplied (linear) floats
    const auto& toLinear = SrgbToLinear();
    const std::size_t srcPixels = std::size_t(src.width) * std::size_t(src.height);
    std::vector<float> in(srcPixels * 4);
    for (std::size_t i = 0; i < srcPixels; ++i) {
        const std::uint8_t* p = &src.rgba[i * 4];
        const float a = float(p[3]) * (1.0f / 255.0f);
        for (int c = 0; c < 3; ++c) { in[i * 4 + std::size_t(c)] = (options.linearLight ? toLinear[p[c]] : float(p[c]) * (1.0f / 255.0f)) * a; }
        in[i * 4 + 3] = a;
    }
    // horizontal: src.height rows of `width` samples
    const Weights wx = MakeWeights(src.width, width, options.filter);
    std::vector<float> mid(std::size_t(width) * std::size_t(src.height) * 4);
    for (int y = 0; y < src.height; ++y) {
        const float* row = &in[std::size_t(y) * std::size_t(src.width) * 4];
        float* o = &mid[std::size_t(y) * std::size_t(width) * 4];
        for (int x = 0; x < width; ++x) {
            const float* w = &wx.w[std::size_t(x) * std::size_t(wx.taps)];
            const float* s = row + std::size_t(wx.first[std::size_t(x)]) * 4;
            const int taps = std::min(wx.taps, src.width - wx.first[std::size_t(x)]);
            float r = 0, g = 0, b = 0, a = 0;
            for (int t = 0; t < taps; ++t) { r += s[t * 4] * w[t], g += s[t * 4 + 1] * w[t], b += s[t * 4 + 2] * w[t], a += s[t * 4 + 3] * w[t]; }
            o[x * 4] = r, o[x * 4 + 1] = g, o[x * 4 + 2] = b, o[x * 4 + 3] = a;
        }
    }
    // vertical: whole rows at a time (cache-friendly), then encode
    const Weights wy = MakeWeights(src.height, height, options.filter);
    const auto& toSrgb = LinearToSrgb();
    std::vector<float> acc(std::size_t(width) * 4);
    for (int y = 0; y < height; ++y) {
        std::fill(acc.begin(), acc.end(), 0.0f);
        const int first = wy.first[std::size_t(y)];
        const int taps = std::min(wy.taps, src.height - first);
        for (int t = 0; t < taps; ++t) {
            const float w = wy.w[std::size_t(y) * std::size_t(wy.taps) + std::size_t(t)];
            if (w == 0.0f) { continue; }
            const float* row = &mid[std::size_t(first + t) * std::size_t(width) * 4];
            for (std::size_t i = 0; i < acc.size(); ++i) { acc[i] += row[i] * w; }
        }
        std::uint8_t* o = &out.rgba[std::size_t(y) * std::size_t(width) * 4];
        for (int x = 0; x < width; ++x) {
            const float a = std::clamp(acc[std::size_t(x) * 4 + 3], 0.0f, 1.0f);
            const float inv = a > 1e-6f ? 1.0f / a : 0.0f;
            for (int c = 0; c < 3; ++c) {
                const float v = std::clamp(acc[std::size_t(x) * 4 + std::size_t(c)] * inv, 0.0f, 1.0f);
                o[x * 4 + c] = options.linearLight ? toSrgb[std::size_t(v * float(kEncodeSize) + 0.5f)] : ToByte(v);
            }
            o[x * 4 + 3] = ToByte(a);
        }
    }
    return out;
}

ImageRgba8 Scale2x(const ImageRgba8& src) {
    ImageRgba8 out = Blank(src.width * 2, src.height * 2);
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            const std::uint32_t P = Px(src, x, y), A = Px(src, x, y - 1), B = Px(src, x + 1, y), C = Px(src, x - 1, y), D = Px(src, x, y + 1);
            Put(out, x * 2, y * 2, C == A && C != D && A != B ? A : P);
            Put(out, x * 2 + 1, y * 2, A == B && A != C && B != D ? B : P);
            Put(out, x * 2, y * 2 + 1, D == C && D != B && C != A ? C : P);
            Put(out, x * 2 + 1, y * 2 + 1, B == D && B != A && D != C ? D : P);
        }
    }
    return out;
}

ImageRgba8 Scale3x(const ImageRgba8& src) {
    ImageRgba8 out = Blank(src.width * 3, src.height * 3);
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            const std::uint32_t A = Px(src, x - 1, y - 1), B = Px(src, x, y - 1), C = Px(src, x + 1, y - 1);
            const std::uint32_t D = Px(src, x - 1, y), E = Px(src, x, y), F = Px(src, x + 1, y);
            const std::uint32_t G = Px(src, x - 1, y + 1), H = Px(src, x, y + 1), I = Px(src, x + 1, y + 1);
            const bool db = D == B && D != H && B != F, bf = B == F && B != D && F != H, hd = H == D && H != F && D != B, fh = F == H && F != B && H != D;
            const std::uint32_t e[9] = {
                db ? D : E, (db && E != C) || (bf && E != A) ? B : E, bf ? F : E,
                (hd && E != A) || (db && E != G) ? D : E, E, (bf && E != I) || (fh && E != C) ? F : E,
                hd ? D : E, (fh && E != G) || (hd && E != I) ? H : E, fh ? F : E};
            for (int i = 0; i < 9; ++i) { Put(out, x * 3 + i % 3, y * 3 + i / 3, e[i]); }
        }
    }
    return out;
}

ImageRgba8 Scale4x(const ImageRgba8& src) { return Scale2x(Scale2x(src)); }

ImageRgba8 Crop(const ImageRgba8& src, int x, int y, int width, int height) {
    const int x0 = std::clamp(x, 0, src.width), y0 = std::clamp(y, 0, src.height);
    const int x1 = std::clamp(x + std::max(width, 0), 0, src.width), y1 = std::clamp(y + std::max(height, 0), 0, src.height);
    ImageRgba8 out = Blank(x1 - x0, y1 - y0);
    for (int row = 0; row < out.height; ++row) {
        std::memcpy(&out.rgba[std::size_t(row) * std::size_t(out.width) * 4], &src.rgba[(std::size_t(y0 + row) * std::size_t(src.width) + std::size_t(x0)) * 4], std::size_t(out.width) * 4);
    }
    return out;
}

ImageRgba8 Canvas(const ImageRgba8& src, int width, int height, int x, int y, std::uint32_t fill) {
    ImageRgba8 out = Blank(width, height);
    for (std::size_t i = 0; i < out.rgba.size(); i += 4) { std::memcpy(&out.rgba[i], &fill, 4); }
    const int sx0 = std::max(0, -x), sy0 = std::max(0, -y);
    const int w = std::min(src.width - sx0, out.width - std::max(x, 0)), h = std::min(src.height - sy0, out.height - std::max(y, 0));
    for (int row = 0; row < h; ++row) {
        if (w <= 0) { break; }
        std::memcpy(&out.rgba[(std::size_t(std::max(y, 0) + row) * std::size_t(out.width) + std::size_t(std::max(x, 0))) * 4],
                    &src.rgba[(std::size_t(sy0 + row) * std::size_t(src.width) + std::size_t(sx0)) * 4], std::size_t(w) * 4);
    }
    return out;
}

ImageRgba8 FitTo(const ImageRgba8& src, int width, int height, Fit fit, const ResizeOptions& options, std::uint32_t pad) {
    width = std::max(width, 1), height = std::max(height, 1);
    if (fit == Fit::Stretch || src.width <= 0 || src.height <= 0) { return Resize(src, width, height, options); }
    const double sx = double(width) / double(src.width), sy = double(height) / double(src.height);
    const double s = fit == Fit::Contain ? std::min(sx, sy) : std::max(sx, sy);
    const int w = std::max(1, int(std::lround(double(src.width) * s))), h = std::max(1, int(std::lround(double(src.height) * s)));
    const ImageRgba8 scaled = Resize(src, w, h, options);
    return Canvas(scaled, width, height, (width - w) / 2, (height - h) / 2, pad);
}

ImageRgba8 FlipHorizontal(const ImageRgba8& src) {
    ImageRgba8 out = Blank(src.width, src.height);
    for (int y = 0; y < src.height; ++y) { for (int x = 0; x < src.width; ++x) { Put(out, src.width - 1 - x, y, Px(src, x, y)); } }
    return out;
}
ImageRgba8 FlipVertical(const ImageRgba8& src) {
    ImageRgba8 out = Blank(src.width, src.height);
    const std::size_t row = std::size_t(src.width) * 4;
    for (int y = 0; y < src.height; ++y) { std::memcpy(&out.rgba[std::size_t(src.height - 1 - y) * row], &src.rgba[std::size_t(y) * row], row); }
    return out;
}
ImageRgba8 Rotate90(const ImageRgba8& src, int quarterTurnsClockwise) {
    const int q = ((quarterTurnsClockwise % 4) + 4) % 4;
    if (q == 0) { return src; }
    if (q == 2) { return FlipVertical(FlipHorizontal(src)); }
    ImageRgba8 out = Blank(src.height, src.width);
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            if (q == 1) { Put(out, src.height - 1 - y, x, Px(src, x, y)); } else { Put(out, y, src.width - 1 - x, Px(src, x, y)); }
        }
    }
    return out;
}

PixelRect OpaqueBounds(const ImageRgba8& src, std::uint8_t alphaThreshold) {
    int x0 = src.width, y0 = src.height, x1 = -1, y1 = -1;
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            if (src.rgba[(std::size_t(y) * std::size_t(src.width) + std::size_t(x)) * 4 + 3] > alphaThreshold) {
                x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            }
        }
    }
    if (x1 < 0) { return {}; }
    return {x0, y0, x1 - x0 + 1, y1 - y0 + 1};
}

// --- palettes -----------------------------------------------------------------------------------------------------
namespace {

/// "Redmean" weighted RGB distance: cheap and much closer to what eyes see than plain RGB.
float Distance(float r1, float g1, float b1, float r2, float g2, float b2) {
    const float rm = (r1 + r2) * 0.5f, dr = r1 - r2, dg = g1 - g2, db = b1 - b2;
    return (2.0f + rm / 256.0f) * dr * dr + 4.0f * dg * dg + (2.0f + (255.0f - rm) / 256.0f) * db * db;
}
struct Entry { float r, g, b, count; };
struct Box { int begin, end; };

int Nearest(std::span<const std::uint32_t> palette, float r, float g, float b, int transparent) {
    int best = -1;
    float bestD = 1e30f;
    for (std::size_t i = 0; i < palette.size(); ++i) {
        if (int(i) == transparent) { continue; }
        const std::uint32_t p = palette[i];
        const float d = Distance(r, g, b, float(p & 0xff), float((p >> 8) & 0xff), float((p >> 16) & 0xff));
        if (d < bestD) { bestD = d, best = int(i); }
    }
    return best < 0 ? std::max(transparent, 0) : best;
}

} // namespace

std::vector<std::uint32_t> Quantize(const ImageRgba8& src, int colors, int kmeansIterations) {
    colors = std::clamp(colors, 2, 256);
    // a 5-bit-per-channel histogram (with exact sums, so means are exact): bounds the work for any image size
    std::vector<float> sum(32768 * 3, 0.0f), count(32768, 0.0f);
    bool transparent = false;
    const std::size_t pixels = std::size_t(src.width) * std::size_t(src.height);
    for (std::size_t i = 0; i < pixels; ++i) {
        const std::uint8_t* p = &src.rgba[i * 4];
        if (p[3] < 128) { transparent = true; continue; }
        const int key = (p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10);
        sum[std::size_t(key) * 3] += p[0], sum[std::size_t(key) * 3 + 1] += p[1], sum[std::size_t(key) * 3 + 2] += p[2], count[std::size_t(key)] += 1.0f;
    }
    std::vector<Entry> entries;
    for (int k = 0; k < 32768; ++k) {
        if (count[std::size_t(k)] > 0) {
            const float n = count[std::size_t(k)];
            entries.push_back({sum[std::size_t(k) * 3] / n, sum[std::size_t(k) * 3 + 1] / n, sum[std::size_t(k) * 3 + 2] / n, n});
        }
    }
    std::vector<std::uint32_t> palette;
    if (transparent) { palette.push_back(0); --colors; }
    if (entries.empty()) { return palette; }
    // median cut: split the box with the most (count x extent) along its longest axis at the weighted median
    std::vector<Box> boxes{{0, int(entries.size())}};
    auto axisOf = [&](const Box& b, float* extent) {
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (int i = b.begin; i < b.end; ++i) {
            const float v[3] = {entries[std::size_t(i)].r, entries[std::size_t(i)].g, entries[std::size_t(i)].b};
            for (int c = 0; c < 3; ++c) { lo[c] = std::min(lo[c], v[c]), hi[c] = std::max(hi[c], v[c]); }
        }
        const float e[3] = {(hi[0] - lo[0]) * 1.0f, (hi[1] - lo[1]) * 1.2f, (hi[2] - lo[2]) * 0.8f}; // green weighs most
        const int axis = e[1] >= e[0] && e[1] >= e[2] ? 1 : e[0] >= e[2] ? 0 : 2;
        *extent = e[axis];
        return axis;
    };
    while (int(boxes.size()) < colors) {
        int pick = -1, pickAxis = 0;
        float bestScore = 0.0f;
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            if (boxes[i].end - boxes[i].begin < 2) { continue; }
            float extent = 0.0f;
            const int axis = axisOf(boxes[i], &extent);
            float n = 0.0f;
            for (int j = boxes[i].begin; j < boxes[i].end; ++j) { n += entries[std::size_t(j)].count; }
            const float score = extent * std::sqrt(n);
            if (score > bestScore) { bestScore = score, pick = int(i), pickAxis = axis; }
        }
        if (pick < 0) { break; }
        Box b = boxes[std::size_t(pick)];
        std::sort(entries.begin() + b.begin, entries.begin() + b.end, [&](const Entry& p, const Entry& q) {
            return pickAxis == 0 ? p.r < q.r : pickAxis == 1 ? p.g < q.g : p.b < q.b;
        });
        float total = 0.0f;
        for (int j = b.begin; j < b.end; ++j) { total += entries[std::size_t(j)].count; }
        float run = 0.0f;
        int split = b.begin + 1;
        for (int j = b.begin; j < b.end - 1; ++j) {
            run += entries[std::size_t(j)].count;
            split = j + 1;
            if (run >= total * 0.5f) { break; }
        }
        boxes[std::size_t(pick)] = {b.begin, split};
        boxes.push_back({split, b.end});
    }
    std::vector<std::array<float, 3>> centres;
    for (const Box& b : boxes) {
        double r = 0, g = 0, bl = 0, n = 0;
        for (int j = b.begin; j < b.end; ++j) {
            const Entry& e = entries[std::size_t(j)];
            r += e.r * e.count, g += e.g * e.count, bl += e.b * e.count, n += e.count;
        }
        centres.push_back({float(r / n), float(g / n), float(bl / n)});
    }
    // k-means refinement over the histogram entries
    for (int it = 0; it < kmeansIterations; ++it) {
        std::vector<std::array<double, 4>> acc(centres.size(), {0, 0, 0, 0});
        for (const Entry& e : entries) {
            std::size_t best = 0;
            float bestD = 1e30f;
            for (std::size_t c = 0; c < centres.size(); ++c) {
                const float d = Distance(e.r, e.g, e.b, centres[c][0], centres[c][1], centres[c][2]);
                if (d < bestD) { bestD = d, best = c; }
            }
            acc[best][0] += e.r * e.count, acc[best][1] += e.g * e.count, acc[best][2] += e.b * e.count, acc[best][3] += e.count;
        }
        for (std::size_t c = 0; c < centres.size(); ++c) {
            if (acc[c][3] > 0) { centres[c] = {float(acc[c][0] / acc[c][3]), float(acc[c][1] / acc[c][3]), float(acc[c][2] / acc[c][3])}; }
        }
    }
    for (const auto& c : centres) {
        palette.push_back(std::uint32_t(ToByte(c[0] / 255.0f)) | (std::uint32_t(ToByte(c[1] / 255.0f)) << 8) | (std::uint32_t(ToByte(c[2] / 255.0f)) << 16) | 0xff000000u);
    }
    return palette;
}

std::vector<std::uint8_t> RemapIndices(const ImageRgba8& src, std::span<const std::uint32_t> palette, const RemapOptions& options) {
    std::vector<std::uint8_t> out(std::size_t(src.width) * std::size_t(src.height), 0);
    if (palette.empty()) { return out; }
    int transparent = -1;
    for (std::size_t i = 0; i < palette.size() && i < 256; ++i) { if ((palette[i] >> 24) == 0) { transparent = int(i); break; } }
    const std::span<const std::uint32_t> pal = palette.first(std::min<std::size_t>(palette.size(), 256));
    // exact nearest-colour search behind a direct-mapped cache (images repeat colours a lot)
    struct Slot { std::uint32_t key = 0xffffffffu; std::uint8_t index = 0; };
    std::vector<Slot> cache(8192);
    auto lookup = [&](int r, int g, int b) {
        const std::uint32_t key = std::uint32_t(r) | (std::uint32_t(g) << 8) | (std::uint32_t(b) << 16);
        Slot& s = cache[((key * 2654435761u) >> 19) & 8191];
        if (s.key != key) { s.key = key, s.index = std::uint8_t(Nearest(pal, float(r), float(g), float(b), transparent)); }
        return s.index;
    };
    // ordered-dither amplitude: the typical spacing between palette colours (mean nearest-neighbour distance, per channel)
    float step = 0.0f;
    int counted = 0;
    for (std::size_t i = 0; i < pal.size(); ++i) {
        if (int(i) == transparent) { continue; }
        int nearest = 255;
        for (std::size_t j = 0; j < pal.size(); ++j) {
            if (j == i || int(j) == transparent) { continue; }
            int d = 0;
            for (int c = 0; c < 3; ++c) { d = std::max(d, std::abs(int((pal[i] >> (c * 8)) & 0xff) - int((pal[j] >> (c * 8)) & 0xff))); }
            nearest = std::min(nearest, d);
        }
        step += float(nearest), ++counted;
    }
    step = counted ? step / float(counted) : 255.0f;
    static constexpr std::uint8_t kBayer8[64] = {0, 32, 8, 40, 2, 34, 10, 42, 48, 16, 56, 24, 50, 18, 58, 26, 12, 44, 4, 36, 14, 46, 6, 38, 60, 28, 52, 20, 62, 30, 54, 22,
                                                 3, 35, 11, 43, 1, 33, 9, 41, 51, 19, 59, 27, 49, 17, 57, 25, 15, 47, 7, 39, 13, 45, 5, 37, 63, 31, 55, 23, 61, 29, 53, 21};
    const int w = src.width;
    std::vector<float> err, nextErr;
    if (options.dither == Dither::FloydSteinberg) { err.assign(std::size_t(w + 2) * 3, 0.0f), nextErr.assign(err.size(), 0.0f); }
    for (int y = 0; y < src.height; ++y) {
        const bool reverse = options.dither == Dither::FloydSteinberg && (y & 1); // serpentine: no diagonal drift
        for (int i = 0; i < w; ++i) {
            const int x = reverse ? w - 1 - i : i;
            const std::uint8_t* p = &src.rgba[(std::size_t(y) * std::size_t(w) + std::size_t(x)) * 4];
            std::uint8_t& o = out[std::size_t(y) * std::size_t(w) + std::size_t(x)];
            if (p[3] < options.alphaCutoff && transparent >= 0) { o = std::uint8_t(transparent); continue; }
            float r = p[0], g = p[1], b = p[2];
            float offset = 0.0f;
            switch (options.dither) {
            case Dither::Bayer4: offset = (float(kBayer8[(y & 3) * 8 + (x & 3)] / 4) + 0.5f) / 16.0f - 0.5f; break;
            case Dither::Bayer8: offset = (float(kBayer8[(y & 7) * 8 + (x & 7)]) + 0.5f) / 64.0f - 0.5f; break;
            case Dither::Noise: { const float f = 0.06711056f * float(x) + 0.00583715f * float(y); offset = std::fmod(52.9829189f * (f - std::floor(f)), 1.0f) - 0.5f; break; }
            case Dither::FloydSteinberg: {
                const float* e = &err[std::size_t(x + 1) * 3];
                r += e[0], g += e[1], b += e[2];
                break;
            }
            case Dither::None: break;
            }
            if (offset != 0.0f) { const float d = offset * step * options.strength; r += d, g += d, b += d; }
            const int ri = std::clamp(int(r + 0.5f), 0, 255), gi = std::clamp(int(g + 0.5f), 0, 255), bi = std::clamp(int(b + 0.5f), 0, 255);
            o = lookup(ri, gi, bi);
            if (options.dither == Dither::FloydSteinberg) {
                const std::uint32_t c = pal[o];
                const float er[3] = {r - float(c & 0xff), g - float((c >> 8) & 0xff), b - float((c >> 16) & 0xff)};
                const int fwd = reverse ? -1 : 1;
                for (int ch = 0; ch < 3; ++ch) {
                    const float e = std::clamp(er[ch], -255.0f, 255.0f) * options.strength;
                    err[std::size_t(x + 1 + fwd) * 3 + std::size_t(ch)] += e * (7.0f / 16.0f);
                    nextErr[std::size_t(x + 1 - fwd) * 3 + std::size_t(ch)] += e * (3.0f / 16.0f);
                    nextErr[std::size_t(x + 1) * 3 + std::size_t(ch)] += e * (5.0f / 16.0f);
                    nextErr[std::size_t(x + 1 + fwd) * 3 + std::size_t(ch)] += e * (1.0f / 16.0f);
                }
            }
        }
        if (options.dither == Dither::FloydSteinberg) { err.swap(nextErr), std::fill(nextErr.begin(), nextErr.end(), 0.0f); }
    }
    return out;
}

ImageRgba8 Remap(const ImageRgba8& src, std::span<const std::uint32_t> palette, const RemapOptions& options) {
    const std::vector<std::uint8_t> idx = RemapIndices(src, palette, options);
    ImageRgba8 out = Blank(src.width, src.height);
    if (palette.empty()) { return out; }
    for (std::size_t i = 0; i < idx.size(); ++i) { std::memcpy(&out.rgba[i * 4], &palette[idx[i]], 4); }
    return out;
}

// --- colour adjustments ---------------------------------------------------------------------------------------------
void Adjust(ImageRgba8& image, const Adjustments& a) {
    std::array<std::uint8_t, 256> lut{};
    const auto& toLinear = SrgbToLinear();
    const auto& toSrgb = LinearToSrgb();
    const float exposure = std::exp2(a.exposure);
    for (int i = 0; i < 256; ++i) {
        float v = float(i) / 255.0f;
        if (a.exposure != 0.0f) { v = float(toSrgb[std::size_t(std::clamp(toLinear[std::size_t(i)] * exposure, 0.0f, 1.0f) * float(kEncodeSize) + 0.5f)]) / 255.0f; }
        v = (v - 0.5f) * a.contrast + 0.5f + a.brightness;
        v = std::clamp(v, 0.0f, 1.0f);
        if (a.gamma != 1.0f && a.gamma > 0.0f) { v = std::pow(v, 1.0f / a.gamma); }
        if (a.invert) { v = 1.0f - v; }
        lut[std::size_t(i)] = ToByte(v);
    }
    const bool matrix = a.saturation != 1.0f || a.hueDegrees != 0.0f;
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (matrix) {
        // hue: rotation about the grey axis, then saturation towards Rec.709 luma
        const float h = a.hueDegrees * kPi / 180.0f, c = std::cos(h), s = std::sin(h);
        const float hue[9] = {0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f,
                              0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f,
                              0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f}; // (SVG hueRotate)
        const float lr = 0.2126f, lg = 0.7152f, lb = 0.0722f;
        const float sat = a.saturation;
        const float st[9] = {lr * (1 - sat) + sat, lg * (1 - sat), lb * (1 - sat), lr * (1 - sat), lg * (1 - sat) + sat, lb * (1 - sat),
                             lr * (1 - sat), lg * (1 - sat), lb * (1 - sat) + sat};
        for (int r = 0; r < 3; ++r) {
            for (int col = 0; col < 3; ++col) { m[r * 3 + col] = st[r * 3] * hue[col] + st[r * 3 + 1] * hue[3 + col] + st[r * 3 + 2] * hue[6 + col]; }
        }
    }
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        std::uint8_t* p = &image.rgba[i];
        p[0] = lut[p[0]], p[1] = lut[p[1]], p[2] = lut[p[2]];
        if (matrix) {
            const float r = p[0], g = p[1], b = p[2];
            p[0] = std::uint8_t(std::clamp(m[0] * r + m[1] * g + m[2] * b + 0.5f, 0.0f, 255.0f));
            p[1] = std::uint8_t(std::clamp(m[3] * r + m[4] * g + m[5] * b + 0.5f, 0.0f, 255.0f));
            p[2] = std::uint8_t(std::clamp(m[6] * r + m[7] * g + m[8] * b + 0.5f, 0.0f, 255.0f));
        }
    }
}

void Premultiply(ImageRgba8& image) {
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        const unsigned a = image.rgba[i + 3];
        for (int c = 0; c < 3; ++c) { image.rgba[i + std::size_t(c)] = std::uint8_t((image.rgba[i + std::size_t(c)] * a + 127) / 255); }
    }
}
void Unpremultiply(ImageRgba8& image) {
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        const unsigned a = image.rgba[i + 3];
        if (a == 0 || a == 255) { continue; }
        for (int c = 0; c < 3; ++c) { image.rgba[i + std::size_t(c)] = std::uint8_t(std::min(255u, (image.rgba[i + std::size_t(c)] * 255u + a / 2) / a)); }
    }
}

} // namespace macro::image
