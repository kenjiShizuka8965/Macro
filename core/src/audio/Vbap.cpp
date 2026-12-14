#include "macro/core/audio/Vbap.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/simd/F32x4.hpp"

namespace macro::dsp {

namespace {
constexpr float kDeg = 3.14159265358979f / 180.0f;
float Wrap(float a) { // to (-pi, pi]
    const float twoPi = 6.28318530717959f;
    a = std::fmod(a + 3.14159265358979f, twoPi);
    return (a < 0 ? a + twoPi : a) - 3.14159265358979f;
}
} // namespace

SpeakerLayout SpeakerLayout::Stereo() { return {2, {-30 * kDeg, 30 * kDeg}}; }
SpeakerLayout SpeakerLayout::Surround51() { return {6, {-30 * kDeg, 30 * kDeg, 0, kLfe, -110 * kDeg, 110 * kDeg}}; }
SpeakerLayout SpeakerLayout::Surround71() { return {8, {-30 * kDeg, 30 * kDeg, 0, kLfe, -150 * kDeg, 150 * kDeg, -90 * kDeg, 90 * kDeg}}; }

void VbapGains(const SpeakerLayout& layout, float azimuth, float elevation, std::span<float> gains) {
    const std::size_t n = std::min(layout.channels, gains.size());
    std::fill(gains.begin(), gains.begin() + std::ptrdiff_t(n), 0.0f);
    // Speakers sorted by azimuth (skipping the LFE); find the pair enclosing the source (wrapping round).
    std::array<std::size_t, SpeakerLayout::kMax> order{};
    std::size_t count = 0;
    for (std::size_t c = 0; c < n; ++c) { if (layout.azimuth[c] != SpeakerLayout::kLfe) { order[count++] = c; } }
    if (count == 0) { return; }
    std::sort(order.begin(), order.begin() + std::ptrdiff_t(count), [&](std::size_t a, std::size_t b) { return layout.azimuth[a] < layout.azimuth[b]; });
    const float az = Wrap(azimuth);
    std::array<float, SpeakerLayout::kMax> g{};
    if (count == 1) {
        g[order[0]] = 1;
    } else {
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t a = order[k], b = order[(k + 1) % count];
            const float a0 = layout.azimuth[a];
            float span = Wrap(layout.azimuth[b] - a0);
            if (span <= 0) { span += 6.28318530717959f; }
            float rel = Wrap(az - a0);
            if (rel < 0) { rel += 6.28318530717959f; }
            if (rel > span + 1e-6f) { continue; }
            if (span >= 3.14159f) { // a gap wider than 180 deg (stereo's back): hold the nearer speaker, cross over
                const float t = std::clamp((rel - (span * 0.5f - 0.5236f)) / 1.0472f, 0.0f, 1.0f); // in the middle 60 deg
                g[a] = std::cos(t * 1.5707963f), g[b] = std::sin(t * 1.5707963f);
                break;
            }
            // g = L^-1 p with L = [ua ub] (2D unit vectors x = sin az, y = cos az)
            const float ax = std::sin(a0), ay = std::cos(a0), bx = std::sin(a0 + span), by = std::cos(a0 + span);
            const float px = std::sin(az), py = std::cos(az);
            const float det = ax * by - bx * ay;
            if (std::fabs(det) < 1e-6f) { g[a] = g[b] = 0.70710678f; break; } // coincident speakers: share equally
            const float ga = (px * by - bx * py) / det, gb = (ax * py - px * ay) / det;
            g[a] = std::max(ga, 0.0f), g[b] = std::max(gb, 0.0f);
            break;
        }
    }
    // Elevation: towards an even spread (sound from above/below has no ring direction).
    const float up = std::clamp(std::fabs(elevation) / 1.5707963f, 0.0f, 1.0f);
    float power = 0;
    for (std::size_t k = 0; k < count; ++k) { power += g[order[k]] * g[order[k]]; }
    const float norm = power > 0 ? 1.0f / std::sqrt(power) : 0.0f;
    const float even = 1.0f / std::sqrt(float(count));
    power = 0;
    for (std::size_t k = 0; k < count; ++k) {
        const std::size_t c = order[k];
        gains[c] = g[c] * norm * (1.0f - up) + even * up;
        power += gains[c] * gains[c];
    }
    const float renorm = 1.0f / std::sqrt(power);
    for (std::size_t k = 0; k < count; ++k) { gains[order[k]] *= renorm; }
}

void MixMono(std::span<const float> in, std::span<const float> gains, std::span<float> out) {
    const std::size_t ch = gains.size(), frames = std::min(in.size(), ch ? out.size() / ch : 0);
    std::size_t i = 0;
    if (ch == 2) { // interleaved L R: two frames per F32x4
        const simd::F32x4 g(gains[0], gains[1], gains[0], gains[1]);
        for (; i + 2 <= frames; i += 2) {
            const simd::F32x4 x(in[i], in[i], in[i + 1], in[i + 1]);
            (simd::F32x4::Load(&out[i * 2]) + x * g).Store(&out[i * 2]);
        }
    } else if (ch >= 4 && ch % 4 == 0) {
        for (; i < frames; ++i) {
            const simd::F32x4 x(in[i]);
            for (std::size_t c = 0; c < ch; c += 4) { (simd::F32x4::Load(&out[i * ch + c]) + x * simd::F32x4::Load(&gains[c])).Store(&out[i * ch + c]); }
        }
    }
    for (; i < frames; ++i) { for (std::size_t c = 0; c < ch; ++c) { out[i * ch + c] += in[i] * gains[c]; } }
}

} // namespace macro::dsp
