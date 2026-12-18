// CRT emulation from layer-1 ops. Read top to bottom: each stage is one kernel with a comment saying where the
// technique comes from. Tunables are uniforms (data, not shape), so changing them never recompiles the plan.
#include "macro/gfx/effects/Crt.hpp"
#include <algorithm>
#include <cmath>

namespace macro::gfx {

namespace {

constexpr float kTau = 6.28318530718f;
constexpr float kLn2 = 0.69314718056f;

/// Per-channel subpixel mask on *output* pixels, never warped (warping it causes moire - Lottes).
Expr Mask(KernelContext& k, Expr p, CrtMask type, float dark) {
    if (type == CrtMask::None) { return Expr(1.0f); }
    Expr x = p.x();
    if (type == CrtMask::ShadowMask) { x = (x + p.y() * 3.0f) * 0.5f; } // RRGGBB / GBBRRG: 2-pixel phosphors, staggered rows
    Expr col = Fract(x * (1.0f / 3.0f)) * 3.0f;                       // 0..3 across one triad
    Expr r = Less(col, 1.0f), g = Less(col, 2.0f) - r, b = 1.0f - Less(col, 2.0f);
    Expr m = k.Uniform(dark) + (1.0f - k.Uniform(dark)) * Combine(r, g, b, 1.0f);
    if (type == CrtMask::SlotMask) { // every other triad shifted by one line, dark gap every second line (Lottes' TV mask)
        Expr odd = Less(Fract(p.x() * (1.0f / 6.0f)), 0.5f);
        Expr lit = 1.0f - Less(Fract((p.y() + odd) * 0.5f), 0.5f);
        m = m * Mix(k.Uniform(dark), Expr(1.0f), lit);
    }
    return m;
}

float MaskAverage(CrtMask type, float dark) {
    switch (type) {
        case CrtMask::None: return 1.0f;
        case CrtMask::ApertureGrille:
        case CrtMask::ShadowMask: return (1.0f + 2.0f * dark) / 3.0f;
        case CrtMask::SlotMask: return (1.0f + 2.0f * dark) / 3.0f * (1.0f + dark) * 0.5f;
    }
    return 1.0f;
}

} // namespace

Image Crt(FrameBuilder& f, Image signal, ImageDesc screen, const CrtSettings& s, float seconds) {
    const ImageDesc src = signal.desc;
    const float sw = float(src.width), sh = float(src.height), ow = float(screen.width), oh = float(screen.height);

    // 1. Phosphor persistence (crtemu): the screen keeps glowing, max(new, old * decay) per channel.
    Image lit = signal;
    if (s.persistence[0] > 0.0f || s.persistence[1] > 0.0f || s.persistence[2] > 0.0f) {
        Image previous = f.History(s.name + ".phosphor", src);
        lit = f.Kernel(s.name + ".persistence", {signal, previous}, src, [&](KernelContext& k) {
            return Max(k.Sample(0), k.Sample(1) * k.Uniform({s.persistence[0], s.persistence[1], s.persistence[2], 0.0f}));
        });
        f.StoreHistory(s.name + ".phosphor", lit);
    }

    // 2. Horizontal beam filter at output width x source height (Lottes: filter at source resolution; CRTS uses a
    //    4-tap gaussian exp2(sharpness * d^2)). Convergence (crtemu) is a per-gun shift of the tap distances, so all
    //    three guns share the same 4 samples.
    const ImageDesc rowsDesc{screen.width, src.height, screen.format};
    Image rows = f.Kernel(s.name + ".beam-h", {lit}, rowsDesc, [&](KernelContext& k) {
        Expr p = k.Pixel();
        Expr sx = p.x() * (sw / ow);                 // continuous source x (texel centres at i + 0.5)
        Expr left = Floor(sx - 0.5f);
        Expr v = p.y() * (1.0f / sh);
        Expr shift = k.Uniform({s.convergence[0], s.convergence[1], s.convergence[2], 0.0f});
        Expr sharp = k.Uniform(s.sharpness * kLn2);  // exp2(a) = exp(a ln 2)
        Expr sum(0.0f), weights(0.0f);
        for (int i = -1; i <= 2; ++i) {
            Expr centre = left + (float(i) + 0.5f);
            Expr texel = k.SampleUV(0, Combine(centre * (1.0f / sw), v, 0.0f, 0.0f));
            Expr d = (sx - centre) + shift;
            Expr w = Exp(d * d * sharp);
            sum = sum + texel * w;
            weights = weights + w;
        }
        return sum / weights;
    });

    // 3. Halation: light scattered inside the glass - a wide separable gaussian of the whole picture at source
    //    resolution (the cheap place to blur), added after the mask so it softens the phosphor pattern.
    Image glow{};
    if (s.glow > 0.0f) {
        std::array<float, 4> w0{}, w1{}; // 9 taps: weights for offsets 0..4 (normalised)
        float wt[5], total = 0.0f;
        const float radius = std::max(s.glowRadius, 1e-3f); // (0: 0/0 -> NaN everywhere)
        for (int i = 0; i < 5; ++i) { wt[i] = std::exp(-0.5f * float(i * i) / (radius * radius)), total += i ? 2 * wt[i] : wt[i]; }
        for (int i = 0; i < 5; ++i) { wt[i] /= total; }
        w0 = {wt[0], wt[1], wt[2], wt[3]};
        w1 = {wt[4], 0, 0, 0};
        auto blur = [&](int dx, int dy) {
            return [=](KernelContext& k) {
                Expr a = k.Uniform(w0), b = k.Uniform(w1);
                Expr sum = k.Sample(0) * a.x();
                Expr ws[4] = {a.y(), a.z(), a.w(), b.x()};
                for (int i = 1; i <= 4; ++i) { sum = sum + (k.Sample(0, dx * i, dy * i) + k.Sample(0, -dx * i, -dy * i)) * ws[i - 1]; }
                return sum;
            };
        };
        glow = f.Kernel(s.name + ".glow-v", {f.Kernel(s.name + ".glow-h", {lit}, src, blur(1, 0))}, src, blur(0, 1));
    }

    // Exposure (CRTS tone curve): scanlines and mask remove light; boost mid-grey back while keeping peak white at 1.
    // Computed here once (Lottes: "use the CPU code and pass in as constants").
    const float thinMid = s.thinDark + (s.thinBright - s.thinDark) * std::sqrt(0.18f);
    const float darkening = std::min(1.0f, 0.5f / thinMid) * MaskAverage(s.mask, s.maskDark);
    const float midIn = 0.18f, midOut = std::min(0.18f / std::max(darkening, 0.2f), 0.9f);
    const float toneY = s.exposure ? (midOut - midIn) / ((1.0f - midIn) * midOut) : 0.0f;
    const float toneZ = s.exposure ? (midIn - midIn * midOut) / (midOut - midIn * midOut) : 1.0f;

    // 4. The tube at output resolution.
    std::vector<Image> inputs = {rows};
    if (glow.IsValid()) { inputs.push_back(glow); }
    return f.Kernel(s.name + ".tube", inputs, screen, [&](KernelContext& k) {
        Expr p = k.Pixel();
        Expr uv = Combine(p.x() * (1.0f / ow), p.y() * (1.0f / oh), 0.0f, 0.0f);
        // Curvature (crt-lottes Warp): bend each axis by the square of the other.
        Expr c = uv * 2.0f - 1.0f;
        Expr cyx = c.Swz(1, 0, 1, 0);
        Expr cw = c * (1.0f + cyx * cyx * k.Uniform({s.warpX, s.warpY, 0.0f, 0.0f}));
        Expr q = cw * 0.5f + 0.5f;
        Expr edge = Saturate((1.0f - Abs(cw)) * k.Const(ow * 0.5f, oh * 0.5f, 0.0f, 0.0f)); // 1-pixel antialiased border
        Expr inside = edge.x() * edge.y();

        // Scanlines (CRTS): the two nearest beam lines, windowed-cosine profile. Thickness follows each gun's
        // intensity (crt-beans): bright lines widen and merge, dark lines leave visible gaps.
        Expr t = q.y() * sh - 0.5f;
        Expr line = Floor(t);
        Expr off = t - line;
        Expr a = k.SampleUV(0, Combine(q.x(), (line + 0.5f) * (1.0f / sh), 0.0f, 0.0f));
        Expr b = k.SampleUV(0, Combine(q.x(), (line + 1.5f) * (1.0f / sh), 0.0f, 0.0f));
        Expr thinDark = k.Uniform(s.thinDark), thinBright = k.Uniform(s.thinBright);
        Expr ta = Mix(thinDark, thinBright, Sqrt(Saturate(a)));
        Expr tb = Mix(thinDark, thinBright, Sqrt(Saturate(b)));
        Expr wa = Cos(Min(off * ta, Expr(0.5f)) * kTau) * 0.5f + 0.5f;
        Expr wb = Cos(Min((1.0f - off) * tb, Expr(0.5f)) * kTau) * 0.5f + 0.5f;
        Expr colour = a * wa + b * wb;

        colour = colour * Mask(k, p, s.mask, s.maskDark);
        if (glow.IsValid()) { colour = colour + k.SampleUV(1, q) * k.Uniform(s.glow); }
        // Hum bar: a slow bright/dark band rolling up the screen (mains interference; the WarGames hum).
        Expr phase = (q.y() - k.Uniform(std::fmod(seconds * s.humSpeed, 1.0f))) * kTau;
        colour = colour * (1.0f - k.Uniform(s.humDepth) * (0.5f + 0.5f * Sin(phase)));
        // Exposure on the brightest channel, keeping hue (CRTS): colour / (peak * Y + Z).
        Expr peak = Max(Max(colour.x(), colour.y()), colour.z());
        colour = colour / (peak * k.Uniform(toneY) + k.Uniform(toneZ));
        Expr vig = Pow(Saturate(16.0f * q.x() * (1.0f - q.x()) * q.y() * (1.0f - q.y())) + 1e-4f, k.Uniform(s.vignette));
        Expr rgb = colour * (vig * inside);
        return Combine(rgb.x(), rgb.y(), rgb.z(), 1.0f);
    });
}

Image CrtBeamSimulator(FrameBuilder& f, Image signal, const BeamSimulatorSettings& s, std::uint64_t refresh) {
    const ImageDesc d = signal.desc;
    const float fph = std::max(s.framesPerHz, 1.0f);
    // The emulated tube's refresh counter and the beam position inside it (Blur Busters' crtHzCounter, crtRasterPos).
    const double frame = double(refresh);
    const double crtFrame = std::floor(frame / double(fph));
    const float rasterPos = float((frame - crtFrame * double(fph)) / double(fph));
    const bool newCrtFrame = refresh == 0 || std::floor(double(refresh - 1) / double(fph)) != crtFrame;

    // Three trailing frames are needed (Rejhon: two give seams at the top or the bottom). Histories: the last input,
    // and the two previous CRT frames; on the first refresh of a CRT frame everything moves back by one.
    Image last = f.History(s.name + ".last", d), h1 = f.History(s.name + ".prev1", d), h2 = f.History(s.name + ".prev2", d);
    const float advance = newCrtFrame ? 1.0f : 0.0f;
    Image prev1 = f.Kernel(s.name + ".prev1", {last, h1}, d, [&](KernelContext& k) { return Select(k.Uniform(advance), k.Sample(0), k.Sample(1)); });
    Image prev2 = f.Kernel(s.name + ".prev2", {h1, h2}, d, [&](KernelContext& k) { return Select(k.Uniform(advance), k.Sample(0), k.Sample(1)); });
    f.StoreHistory(s.name + ".last", signal);
    f.StoreHistory(s.name + ".prev1", prev1);
    f.StoreHistory(s.name + ".prev2", prev2);

    return f.Kernel(s.name + ".scan", {signal, prev1, prev2}, d, [&](KernelContext& k) {
        Expr p = k.Pixel();
        Expr framesPerHz = k.Uniform(fph);
        Expr tubeFrame = (1.0f - p.y() / p.w()) * framesPerHz;          // beam sweeps top to bottom
        Expr start = k.Uniform(rasterPos * fph), end = start + 1.0f;   // this refresh's slice of the sweep
        Expr budget = k.Uniform(fph * s.gain);                         // photons per pixel, spread over refreshes
        auto overlap = [](Expr a0, Expr a1, Expr b0, Expr b1) { return Max(Min(a1, b1) - Max(a0, b0), Expr(0.0f)); };
        Expr s2 = tubeFrame - framesPerHz, s1 = tubeFrame, s0 = tubeFrame + framesPerHz;
        Expr light = overlap(s2, s2 + k.Sample(2) * budget, start, end) + overlap(s1, s1 + k.Sample(1) * budget, start, end) +
                     overlap(s0, s0 + k.Sample(0) * budget, start, end);
        return Combine(light.x(), light.y(), light.z(), 1.0f);
    });
}

} // namespace macro::gfx
