#include "Atmosphere.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <mutex>

namespace macro::gfx3d {

namespace {

using gfx::Expr;

// Earth (km): ground and atmosphere top radii; scattering / absorption per km at sea level (Hillaire 2020, Table 1).
constexpr float kRg = 6360.0f, kRt = 6460.0f, kPi = 3.14159265f;
constexpr float kRayleigh[3] = {5.802e-3f, 13.558e-3f, 33.1e-3f};
constexpr float kMieScatter = 3.996e-3f, kMieExtinction = 3.996e-3f + 4.40e-3f, kMieG = 0.8f;
constexpr float kOzone[3] = {0.650e-3f, 1.881e-3f, 0.085e-3f};
constexpr float kGroundAlbedo = 0.3f;

struct Densities { float rayleigh, mie, ozone; };
Densities DensityAt(float h) { return {std::exp(-h / 8.0f), std::exp(-h / 1.2f), std::max(0.0f, 1.0f - std::fabs(h - 25.0f) / 15.0f)}; }

void Extinction(const Densities& d, float rs, float ms, float out[3]) {
    for (int i = 0; i < 3; ++i) { out[i] = kRayleigh[i] * d.rayleigh * rs + kMieExtinction * d.mie * ms + kOzone[i] * d.ozone; }
}
float DistanceToTop(float r, float mu) { return std::max(0.0f, -r * mu + std::sqrt(std::max(r * r * (mu * mu - 1.0f) + kRt * kRt, 0.0f))); }
float DistanceToGround(float r, float mu) { // -1: misses
    const float disc = r * r * (mu * mu - 1.0f) + kRg * kRg;
    if (disc < 0.0f || mu >= 0.0f) { return -1.0f; }
    const float t = -r * mu - std::sqrt(disc);
    return t > 0.0f ? t : -1.0f;
}

/// Transmittance to the top of the atmosphere by (altitude, cos zenith): 128 x 32, altitude squared towards the
/// ground; 0 where the ray meets the ground. Built once per scattering scale pair.
struct Transmittance {
    static constexpr int kMu = 128, kH = 32;
    float rs = -1, ms = -1;
    std::vector<float> t;
    void Build(float rayleigh, float mie) {
        rs = rayleigh, ms = mie, t.assign(std::size_t(kMu) * kH * 3, 0.0f);
        for (int j = 0; j < kH; ++j) {
            const float a = float(j) / (kH - 1), h = a * a * (kRt - kRg), r = kRg + h;
            for (int i = 0; i < kMu; ++i) {
                const float mu = -1.0f + 2.0f * float(i) / (kMu - 1);
                float* o = t.data() + (std::size_t(j) * kMu + std::size_t(i)) * 3;
                if (DistanceToGround(r, mu) > 0.0f) { continue; }
                const float len = DistanceToTop(r, mu), dt = len / 40.0f;
                float depth[3] = {0, 0, 0}, e[3];
                for (int s = 0; s < 40; ++s) {
                    const float x = (float(s) + 0.5f) * dt, rr = std::sqrt(r * r + x * x + 2.0f * r * mu * x);
                    Extinction(DensityAt(rr - kRg), rs, ms, e);
                    for (int c = 0; c < 3; ++c) { depth[c] += e[c] * dt; }
                }
                for (int c = 0; c < 3; ++c) { o[c] = std::exp(-depth[c]); }
            }
        }
    }
    void Lookup(float h, float mu, float out[3]) const {
        const float fj = std::sqrt(std::clamp(h / (kRt - kRg), 0.0f, 1.0f)) * (kH - 1), fi = std::clamp((mu + 1.0f) * 0.5f, 0.0f, 1.0f) * (kMu - 1);
        const int j0 = std::min(int(fj), kH - 2), i0 = std::min(int(fi), kMu - 2);
        const float wj = fj - float(j0), wi = fi - float(i0);
        auto at = [&](int j, int i, int c) { return t[(std::size_t(j) * kMu + std::size_t(i)) * 3 + std::size_t(c)]; };
        for (int c = 0; c < 3; ++c) {
            const float lo = at(j0, i0, c) + (at(j0, i0 + 1, c) - at(j0, i0, c)) * wi, hi = at(j0 + 1, i0, c) + (at(j0 + 1, i0 + 1, c) - at(j0 + 1, i0, c)) * wi;
            out[c] = lo + (hi - lo) * wj;
        }
    }
};

const Transmittance& TransmittanceFor(float rayleigh, float mie) {
    static std::mutex lock;
    static Transmittance table;
    std::scoped_lock guard(lock);
    if (table.rs != rayleigh || table.ms != mie) { table.Build(rayleigh, mie); }
    return table;
}

} // namespace

bool BakeAtmosphere(const View3D::Atmosphere& settings, Vec3 sunDirection, std::array<float, 3> sunColour, float altitudeMetres, AtmosphereBake& out) {
    const float rs = std::max(settings.rayleigh, 0.0f), ms = std::max(settings.mie, 0.0f);
    const Vec3 towards = (sunDirection * -1.0f).Normalized();
    const float inputs[] = {rs, ms, towards.y, sunColour[0], sunColour[1], sunColour[2], altitudeMetres};
    std::uint64_t version = 1469598103934665603ull;
    for (float v : inputs) { version = (version ^ std::bit_cast<std::uint32_t>(v)) * 1099511628211ull; }
    if (version == out.version && !out.skyView.empty()) { return false; } // (the table is relative to the sun's azimuth: only its height matters)
    out.version = version;
    const Transmittance& T = TransmittanceFor(rs, ms);
    const float r0 = kRg + std::max(altitudeMetres * 0.001f, 0.001f);
    const float sinS = std::clamp(towards.y, -1.0f, 1.0f), cosS = std::sqrt(std::max(0.0f, 1.0f - sinS * sinS));
    constexpr int W = AtmosphereBake::kWidth, H = AtmosphereBake::kHeight, kSteps = 32;
    out.skyView.assign(std::size_t(W) * H * 4, 0.0f);
    double upSum[3] = {0, 0, 0}, downSum[3] = {0, 0, 0}, upWeight = 0, downWeight = 0;
    for (int j = 0; j < H; ++j) {
        const float v = float(j) / (H - 1), a = 2.0f * std::fabs(v - 0.5f), e = (v < 0.5f ? -1.0f : 1.0f) * a * a * kPi * 0.5f;
        const float cosE = std::cos(e), sinE = std::sin(e);
        for (int i = 0; i < W; ++i) {
            const float phi = float(i) / (W - 1) * kPi;
            const float dx = cosE * std::cos(phi), dy = sinE, dz = cosE * std::sin(phi);
            const float c = dx * cosS + dy * sinS; // (the sun at azimuth 0)
            const float phaseR = 3.0f / (16.0f * kPi) * (1.0f + c * c);
            const float g2 = kMieG * kMieG;
            const float phaseM = 3.0f / (8.0f * kPi) * (1.0f - g2) * (1.0f + c * c) / ((2.0f + g2) * std::pow(1.0f + g2 - 2.0f * kMieG * c, 1.5f));
            const float tg = DistanceToGround(r0, dy), len = tg > 0.0f ? tg : DistanceToTop(r0, dy), dt = len / kSteps;
            float tv[3] = {1, 1, 1}, L[3] = {0, 0, 0}, ext[3], ts[3];
            for (int s = 0; s < kSteps; ++s) {
                const float t = (float(s) + 0.5f) * dt;
                const float px = dx * t, py = r0 + dy * t, pz = dz * t, r = std::sqrt(px * px + py * py + pz * pz);
                const Densities d = DensityAt(r - kRg);
                Extinction(d, rs, ms, ext);
                T.Lookup(r - kRg, (px * cosS + py * sinS) / r, ts);
                for (int k = 0; k < 3; ++k) {
                    const float scatter = kRayleigh[k] * d.rayleigh * rs * phaseR + kMieScatter * d.mie * ms * phaseM;
                    const float step = std::exp(-ext[k] * dt);
                    L[k] += tv[k] * scatter * ts[k] * (1.0f - step) / std::max(ext[k], 1e-9f);
                    tv[k] *= step;
                }
            }
            if (tg > 0.0f) { // the ground, lit by the sun through the atmosphere (Lambert)
                const float px = dx * tg, py = r0 + dy * tg, pz = dz * tg, r = std::sqrt(px * px + py * py + pz * pz);
                const float muS = (px * cosS + py * sinS) / r;
                T.Lookup(0.0f, muS, ts);
                for (int k = 0; k < 3; ++k) { L[k] += tv[k] * kGroundAlbedo / kPi * ts[k] * std::max(muS, 0.0f); }
            }
            float* o = out.skyView.data() + (std::size_t(j) * W + std::size_t(i)) * 4;
            for (int k = 0; k < 3; ++k) { o[k] = L[k] * sunColour[std::size_t(k)] * kPi; } // (scene units: a white diffuse surface reflects E)
            o[3] = 1.0f;
            // (irradiance weighting: cos zenith x solid angle = |sin e| cos e de dphi; de per row grows with |v - 0.5|)
            const double w = std::fabs(sinE) * cosE * (std::fabs(v - 0.5f) + 0.5f / (H - 1));
            for (int k = 0; k < 3; ++k) { (e > 0.0f ? upSum : downSum)[k] += double(o[k]) * w; }
            (e > 0.0f ? upWeight : downWeight) += w;
        }
    }
    for (int k = 0; k < 3; ++k) {
        out.ambientSky[std::size_t(k)] = float(upSum[k] / std::max(upWeight, 1e-12));
        out.ambientGround[std::size_t(k)] = float(downSum[k] / std::max(downWeight, 1e-12));
    }
    float ts[3];
    T.Lookup(r0 - kRg, sinS, ts);
    out.sunTransmittance = {ts[0], ts[1], ts[2]};
    float e0[3];
    Extinction(DensityAt(0.0f), rs, ms, e0);
    out.extinction = {e0[0] * 0.001f, e0[1] * 0.001f, e0[2] * 0.001f};
    return true;
}

Expr SkyRadiance(gfx::KernelContext& k, int slot, Expr dir, Expr sunHorizontal) {
    constexpr float W = float(AtmosphereBake::kWidth), H = float(AtmosphereBake::kHeight);
    const Expr horizontal = Sqrt(Max(dir.x() * dir.x() + dir.z() * dir.z(), Expr(1e-8f)));
    const Expr e = Atan2(dir.y(), horizontal);
    const Expr hx = dir.x() / horizontal, hz = dir.z() / horizontal;
    const Expr phi = Atan2(Abs(hx * sunHorizontal.y() - hz * sunHorizontal.x()), hx * sunHorizontal.x() + hz * sunHorizontal.y());
    const Expr a = Sqrt(Abs(e) * (2.0f / kPi));
    const Expr v = Select(e, a, a * -1.0f) * 0.5f + 0.5f;
    const Expr u = phi * (1.0f / kPi);
    return k.SampleUV(slot, gfx::Combine((u * (W - 1.0f) + 0.5f) / W, (v * (H - 1.0f) + 0.5f) / H, 0.0f, 0.0f));
}

} // namespace macro::gfx3d
