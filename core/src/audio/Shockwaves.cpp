#include "macro/core/audio/Shockwaves.hpp"

#include <algorithm>
#include <cmath>

namespace macro::dsp {

std::vector<float> NWave(float peak, float seconds, int sampleRate) {
    const std::size_t n = std::max<std::size_t>(2, std::size_t(seconds * float(sampleRate)));
    std::vector<float> w(n);
    for (std::size_t i = 0; i < n; ++i) { w[i] = peak * (1.0f - 2.0f * float(i) / float(n - 1)); }
    return w;
}

Crack BulletCrack(Vec3 muzzle, Vec3 dir, float v, Vec3 L, float diameter, float length, float c, float p0) {
    Crack out;
    dir = dir.Normalized();
    const Vec3 rel = L - muzzle;
    const float along = Dot(rel, dir);
    const Vec3 closest = muzzle + dir * along;
    out.missDistance = std::max((L - closest).Length(), 1e-3f);
    const float M = v / c;
    if (M <= 1.0f) { return out; }
    // The shock heard was emitted where the line to the listener is normal to the Mach cone: it makes an angle theta
    // with the trajectory where cos(theta) = 1 / M (= sin of the cone's half-angle), so the emission point is
    // b / tan(theta) = b / sqrt(M^2 - 1) back from the closest approach. (That is where t + distance / c is smallest.)
    const float back = out.missDistance / std::sqrt(M * M - 1.0f);
    const float s = along - back; // distance along the trajectory of the emission point
    if (s < 0.0f) { return out; } // (beside or behind the muzzle: the cone never sweeps over; only the muzzle blast is heard)
    out.origin = muzzle + dir * s;
    out.arrival = s / v + (L - out.origin).Length() / c;
    out.heard = true;
    // Whitham: the N-wave at miss distance b for a slender body of diameter d, length l
    const float b = out.missDistance, d = diameter, l = std::max(length, d);
    const float m2 = std::pow(M * M - 1.0f, 0.125f);
    out.peakPa = 0.53f * p0 * m2 * d / (std::pow(b, 0.75f) * std::pow(l, 0.25f));
    out.duration = 1.82f * M * std::pow(b, 0.25f) * d / (c * std::pow(M * M - 1.0f, 0.375f) * std::pow(l, 0.25f));
    return out;
}

Blast BlastAt(float R, float W, float c, float p0) {
    Blast b;
    W = std::max(W, 1e-6f), R = std::max(R, 0.05f);
    const float w3 = std::cbrt(W);
    const float Z = R / w3;
    b.scaledDistance = Z;
    // Kinney & Graham, "Explosive Shocks in Air" (1985): scaled overpressure and positive duration
    const float ps = 808.0f * (1.0f + (Z / 4.5f) * (Z / 4.5f)) /
                     (std::sqrt(1.0f + (Z / 0.048f) * (Z / 0.048f)) * std::sqrt(1.0f + (Z / 0.32f) * (Z / 0.32f)) * std::sqrt(1.0f + (Z / 1.35f) * (Z / 1.35f)));
    b.peakPa = ps * p0;
    const float tdMs = w3 * 980.0f * (1.0f + std::pow(Z / 0.54f, 10.0f)) /
                       ((1.0f + std::pow(Z / 0.02f, 3.0f)) * (1.0f + std::pow(Z / 0.74f, 6.0f)) * std::sqrt(1.0f + (Z / 6.9f) * (Z / 6.9f)));
    b.duration = tdMs / 1000.0f;
    b.arrival = R / c;
    return b;
}

std::vector<float> BlastWaveform(const Blast& b, float seconds, int sampleRate) {
    const std::size_t n = std::size_t(std::max(seconds, 0.0f) * float(sampleRate));
    std::vector<float> w(n, 0.0f);
    const float td = std::max(b.duration, 1e-4f);
    const float decay = 1.8f; // (waveform parameter: how fast the positive phase falls)
    for (std::size_t i = 0; i < n; ++i) {
        const float t = float(i) / float(sampleRate);
        const float x = t / td;
        w[i] = b.peakPa * (1.0f - x) * std::exp(-decay * x) * (x > 4.0f ? std::exp(-(x - 4.0f)) : 1.0f); // positive, then negative, then gone
    }
    return w;
}

std::vector<float> Thunder(const ThunderSettings& s, Vec3 L, float seconds, int sampleRate) {
    const std::size_t n = std::size_t(std::max(seconds, 0.0f) * float(sampleRate));
    std::vector<float> out(n, 0.0f);
    std::uint32_t r = s.seed * 2654435761u + 7u;
    auto rnd = [&]() { r ^= r << 13, r ^= r >> 17, r ^= r << 5; return float(r & 0xffffff) / float(0xffffff) * 2.0f - 1.0f; };
    // a tortuous channel: a random walk steered back towards the ground
    const Vec3 total = s.ground - s.cloud;
    const float step = total.Length() / float(std::max(s.segments, 1));
    Vec3 p = s.cloud, dir = total.Normalized();
    const float c = SpeedOfSound(s.air.temperatureK);
    const float sr = float(sampleRate);
    for (int i = 0; i < s.segments; ++i) {
        const Vec3 toGround = (s.ground - p).Normalized();
        dir = (dir + Vec3{rnd(), rnd() * 0.5f, rnd()} * s.tortuosity + toGround * 0.25f).Normalized();
        const Vec3 q = p + dir * step;
        const Vec3 mid = (p + q) * 0.5f;
        const float dist = std::max((mid - L).Length(), 1.0f);
        const float arrival = dist / c;
        // each segment: an N-wave whose length grows with distance (non-linear stretching), spread over 1/r,
        // and air absorption: high frequencies gone first -> wider pulses, rendered with a one-pole low-pass
        const float len = 0.002f + 0.004f * std::sqrt(dist / 100.0f);
        const float peak = s.peakPa * (std::fabs(rnd()) * 0.8f + 0.2f) / dist * 50.0f;
        const float absorb = AirAbsorptionDb(4000.0f, s.air) * dist; // dB lost at 4 kHz
        const float cutoff = std::clamp(4000.0f * std::pow(10.0f, -absorb / 40.0f), 60.0f, 8000.0f);
        const float a = std::exp(-6.2831853f * cutoff / sr);
        const std::size_t start = std::size_t(arrival * sr), len_s = std::max<std::size_t>(2, std::size_t(len * sr));
        float y = 0.0f;
        for (std::size_t k = 0; k < len_s * 6 && start + k < n; ++k) {
            const float x = k < len_s ? peak * (1.0f - 2.0f * float(k) / float(len_s - 1)) : 0.0f;
            y = a * y + (1.0f - a) * x;
            out[start + k] += y;
        }
        p = q;
    }
    return out;
}

} // namespace macro::dsp
