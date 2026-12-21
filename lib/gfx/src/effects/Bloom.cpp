// Bloom as gfx kernels (see Bloom.hpp). The bright pass is a full-res kernel, the downsample chain halves
// per level, each level gets a separable 9-tap Gaussian (5 bilinear samples per axis), smaller blurred
// levels add into larger ones on the way up (the additive upsample), and the combine adds `intensity` of
// level 0 back onto the view's colour. Layer-1 kernels only: the compiler fuses the bright pass into the
// first downsample; blur taps are constant-offset loops the fusion budget keeps as single kernels.
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/effects/Bloom.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace macro::gfx {

using namespace lib; // (gfx standard library helpers: PerceptualLuma, Expr maths)

namespace {

/// Jimenez's soft-threshold bright pass: quadratic knee under the threshold, hard above it. The colour is
/// scaled by its luma's contribution, so hue survives and only brightness is gated.
Expr BrightColour(Expr c, float threshold, float knee) {
    const Expr l = PerceptualLuma(c);
    const Expr soft = Clamp(l - threshold + knee, 0.0f, 2.0f * knee);
    const Expr contribution = knee > 0.0f
        ? Max(soft * soft / (4.0f * knee + 1e-4f), l - threshold)
        : Max(l - threshold, Expr(0.0f));
    return c * Saturate(contribution / Max(l, Expr(1e-4f)));
}

/// This pixel's uv in an image of size d (Pixel() is the pixel centre in output pixels). Sample(i, dx, dy) reads
/// integer texels at the *output* pixel's coordinate, so images of another size are read with SampleUV.
Expr PixelUV(KernelContext& k, const ImageDesc& d) {
    return k.Pixel() * Combine(1.0f / float(d.width), 1.0f / float(d.height), 0.0f, 0.0f);
}

/// 9-tap Gaussian along one axis, as 5 bilinear samples (the linear-sampling weights of Leverovsky).
Expr Gaussian(KernelContext& k, const ImageDesc& d, bool horizontal) {
    constexpr float w0 = 0.2270270270f, w1 = 0.3162162162f, w2 = 0.0702702703f;
    constexpr float o1 = 1.3846153846f, o2 = 3.2307692308f;
    const float ux = horizontal ? 1.0f / float(d.width) : 0.0f, uy = horizontal ? 0.0f : 1.0f / float(d.height);
    const Expr uv = PixelUV(k, d);
    const Expr d1 = Combine(o1 * ux, o1 * uy, 0.0f, 0.0f), d2 = Combine(o2 * ux, o2 * uy, 0.0f, 0.0f);
    return k.SampleUV(0, uv) * w0 + (k.SampleUV(0, uv + d1) + k.SampleUV(0, uv - d1)) * w1
         + (k.SampleUV(0, uv + d2) + k.SampleUV(0, uv - d2)) * w2;
}

} // namespace

Image Bloom(FrameBuilder& f, Image colour, const BloomSettings& s) {
    const ImageDesc full = colour.desc;
    const int levels = std::max(1, std::min(s.levels, 8));

    // 1 + 2. downsample chain (each level half the size; 4 bilinear taps one source texel off the centre = a 4x4
    //    box). The first level applies the bright pass to each tap, so nothing runs at full resolution but the
    //    final combine (op_bench fx.bloom: a full-size bright pass + blur was 70% of the software cost).
    std::vector<Image> level;
    Image prev = colour;
    for (int i = 1; i <= levels; ++i) {
        const ImageDesc d{std::max(1u, full.width >> i), std::max(1u, full.height >> i), full.format};
        if (d.width <= 1 && d.height <= 1) { break; } // the chain stops at 1x1
        const ImageDesc src = prev.desc;
        const bool first = i == 1;
        prev = f.Kernel(s.name + ".down" + std::to_string(i), {prev}, d, [&](KernelContext& k) {
            const Expr uv = PixelUV(k, d);
            const float sx = 1.0f / float(src.width), sy = 1.0f / float(src.height);
            auto tap = [&](float dx, float dy) {
                const Expr c = k.SampleUV(0, uv + Combine(dx, dy, 0.0f, 0.0f));
                return first ? BrightColour(c, s.threshold, s.softKnee) : c;
            };
            return (tap(-sx, -sy) + tap(sx, -sy) + tap(-sx, sy) + tap(sx, sy)) * 0.25f;
        });
        level.push_back(prev);
    }
    if (level.empty()) { return colour; } // a 1x1 or 2x1 image: nothing to bloom

    // 3. per level, smallest first: separable blur, then add the smaller level's blurred image (bilinear
    //    SampleUV(1) upsamples it) - the additive upsample chain
    std::vector<Image> blurred(level.size());
    for (int i = int(level.size()) - 1; i >= 0; --i) {
        const Image src = level[std::size_t(i)];
        const ImageDesc d = src.desc;
        const bool haveUp = i + 1 < int(blurred.size()) && blurred[std::size_t(i + 1)].desc.width > 0;
        const std::string tag = std::to_string(i);
        const Image h = f.Kernel(s.name + ".h" + tag, {src}, d, [&](KernelContext& k) { return Gaussian(k, d, true); });
        if (haveUp) {
            const std::vector<Image> inputs{h, blurred[std::size_t(i + 1)]};
            blurred[std::size_t(i)] = f.Kernel(s.name + ".v" + tag, inputs, d, [&](KernelContext& k) { return Gaussian(k, d, false) + k.SampleUV(1, PixelUV(k, d)); });
        } else {
            blurred[std::size_t(i)] = f.Kernel(s.name + ".v" + tag, {h}, d, [&](KernelContext& k) { return Gaussian(k, d, false); });
        }
    }

    // 4. combine: the view's colour + intensity * bloom (the half-size blur, upsampled bilinearly)
    const std::vector<Image> inputs{colour, blurred[0]};
    return f.Kernel(s.name + ".combine", inputs, full, [&](KernelContext& k) {
        return k.Sample(0) + k.SampleUV(1, PixelUV(k, full)) * Expr(s.intensity);
    });
}

} // namespace macro::gfx
