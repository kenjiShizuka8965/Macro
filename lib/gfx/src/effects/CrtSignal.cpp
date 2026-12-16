// The CRT's signal path (Crt.hpp, CrtSignalPath): RGB -> YIQ in gamma space -> chroma QAM on a subcarrier ->
// (RF: snow, ghost) -> the set's decode (luma notch / low-pass, chroma demodulation and low-pass) -> RGB.
#include <algorithm>
#include <cmath>
#include <string>

#include "macro/gfx/effects/Crt.hpp"

namespace macro::gfx {

namespace {
constexpr float kTwoPi = 6.28318531f;
Expr Rgb(Expr r, Expr g, Expr b) { return Combine(r, g, b, Expr(1.0f)); }
} // namespace

Image CrtSignalPath(FrameBuilder& f, Image source, const SignalSettings& s, std::uint64_t frame) {
    if (s.signal == CrtSignal::Rgb) { return source; }
    const ImageDesc desc = source.desc;
    const float cyclesPerPixel = s.cyclesPerLine / float(std::max(desc.width, 1u));
    const float period = 1.0f / cyclesPerPixel; // source pixels per subcarrier cycle
    const float framePhase = float(frame & 1u) * 0.5f;
    // Subcarrier phase (cycles) at pixel x of row y: NTSC's 227.5 cycles per line flip it by half a cycle each line,
    // and again each frame (dot crawl).
    auto phase = [&](Expr x, Expr y) { return x * cyclesPerPixel + y * 0.5f + framePhase; };
    // 1. Encode: r = the composite signal, g = luma alone, b = chroma alone (S-Video keeps them apart).
    const Image encoded = f.Kernel(s.name + ".encode", {source}, {desc.width, desc.height, Format::RGBA32F}, [&](KernelContext& k) {
        const Expr c = Sqrt(Max(k.Sample(0), Expr(0.0f))); // ~ gamma 2: the broadcast signal is gamma encoded
        const Expr y = Dot3(c, Rgb(0.299f, 0.587f, 0.114f)), i = Dot3(c, Rgb(0.596f, -0.274f, -0.322f)), q = Dot3(c, Rgb(0.211f, -0.523f, 0.312f));
        const Expr p = k.Pixel();
        const Expr a = phase(p.x() - 0.5f, p.y() - 0.5f) * kTwoPi;
        const Expr chroma = i * Cos(a) + q * Sin(a);
        return Combine(y + chroma, y, chroma, Expr(1.0f));
    });
    Image signal = encoded;
    if (s.signal == CrtSignal::Rf) { // snow + a delayed echo of the composite signal
        signal = f.Kernel(s.name + ".rf", {encoded}, encoded.desc, [&](KernelContext& k) {
            const Expr here = k.Sample(0);
            const Expr echo = k.SampleUV(0, Combine((k.Pixel().x() - s.ghostOffset) / float(desc.width), k.Pixel().y() / float(desc.height), Expr(0.0f), Expr(0.0f)));
            const Expr p = k.Pixel();
            const Expr seed = IXor(IMul(ToInt(p.x()), Bits(0x9e3779b9u)), IXor(IMul(ToInt(p.y()), Bits(0x85ebca6bu)), Bits(std::uint32_t(frame * 0xc2b2ae35u))));
            const Expr h = IMul(IXor(seed, IShr(seed, Bits(15))), Bits(0x2c1b3c6du));
            const Expr snow = (ToFloat(IShr(h, Bits(8))) * (1.0f / 16777216.0f) - 0.5f) * (2.0f * s.noise);
            const Expr composite = here.x() + echo.x() * s.ghost + snow;
            return Combine(composite, here.y(), here.z(), here.w());
        });
    }
    // 2. Decode, per line: luma = the signal averaged over one subcarrier period (a notch at the subcarrier; S-Video:
    //    the luma wire, slightly low-passed); chroma = the signal times the subcarrier, low-passed (demodulation).
    const int taps = std::clamp(int(std::ceil(period / std::max(s.chromaBandwidth, 0.05f) * 1.5f)), 2, 24);
    const float lumaWidth = period * 0.5f, chromaSigma = period / std::max(s.chromaBandwidth, 0.05f) * 0.5f;
    const bool composite = s.signal != CrtSignal::SVideo;
    float lumaNorm = 0;
    for (int t = -taps; t <= taps; ++t) { lumaNorm += std::clamp(lumaWidth + 0.5f - std::fabs(float(t)), 0.0f, 1.0f); }
    return f.Kernel(s.name, {signal}, desc, [&](KernelContext& k) {
        const Expr p = k.Pixel();
        // acc = (luma sum, I sum, Q sum, weight); the luma and chroma windows differ, so luma's weight rides in luma.
        const Expr sums = k.Loop(2 * taps + 1, Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)), [&](Expr t, Expr acc) {
            const Expr dx = t - float(taps);
            const Expr v = k.SampleUV(0, Combine((p.x() + dx) / float(desc.width), p.y() / float(desc.height), Expr(0.0f), Expr(0.0f)));
            const Expr wl = Saturate(lumaWidth + 0.5f - Abs(dx)); // box of one period (anti-aliased edges)
            const Expr wc = Exp(dx * dx * (-0.5f / (chromaSigma * chromaSigma)));
            const Expr a = phase(p.x() - 0.5f + dx, p.y() - 0.5f) * kTwoPi;
            const Expr line = composite ? v.x() : v.z();               // the wire chroma comes from
            const Expr luma = composite ? v.x() : v.y();
            return acc + Combine(luma * wl, line * Cos(a) * 2.0f * wc, line * Sin(a) * 2.0f * wc, wc); 
        });
        const Expr i = sums.y() / Max(sums.w(), Expr(1e-6f)), q = sums.z() / Max(sums.w(), Expr(1e-6f));
        // Luma: composite - the chroma rebuilt from the decoded I / Q (what a good set's notch / comb leaves), mixed with
        // the box-filtered signal by lumaSharpness (1 = sharp; lower = the softer notch of a cheap set).
        const Expr here = k.Sample(0);
        const Expr a0 = phase(p.x() - 0.5f, p.y() - 0.5f) * kTwoPi;
        const Expr sharp = composite ? here.x() - (i * Cos(a0) + q * Sin(a0)) : here.y();
        const Expr y = Mix(sums.x() * (1.0f / lumaNorm), sharp, Expr(std::clamp(s.lumaSharpness, 0.0f, 1.0f)));
        const Expr r = y + 0.956f * i + 0.621f * q, g = y - 0.272f * i - 0.647f * q, b = y - 1.106f * i + 1.703f * q;
        const Expr c = Max(Rgb(r, g, b), Expr(0.0f));
        return Combine(c.x() * c.x(), c.y() * c.y(), c.z() * c.z(), Expr(1.0f)); // back to linear
    });
}

} // namespace macro::gfx
