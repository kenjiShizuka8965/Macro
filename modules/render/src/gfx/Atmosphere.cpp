#include "Atmosphere.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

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
    std::vector<float>& t; // (the bake's: kept with it between bakes)
    void Build(float rs, float ms) {
        t.assign(std::size_t(kMu) * kH * 3, 0.0f);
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


/// Multiple scattering (Hillaire 2020, section 5.5): for a point at altitude h lit by the sun at cos zenith mu, the
/// second-order light arriving from every direction (isotropic phase, plus the ground's bounce) and the fraction f of
/// light the surrounding air re-scatters back; all orders as L2 / (1 - f). 32 x 32 (altitude squared, mu linear),
/// RGB per unit sun illuminance; multiplies the local scattering coefficient in the sky march.
struct MultiScattering {
    static constexpr int kN = 32;
    std::vector<float>& m;
    void Build(const Transmittance& T, float rs, float ms) {
        m.assign(std::size_t(kN) * kN * 3, 0.0f);
        constexpr int kDirs = 64, kSteps = 20;
        for (int j = 0; j < kN; ++j) {
            const float a = (float(j) + 0.5f) / kN, h = a * a * (kRt - kRg), r = kRg + h;
            for (int i = 0; i < kN; ++i) {
                const float mu = -1.0f + 2.0f * (float(i) + 0.5f) / kN, sinS = std::sqrt(std::max(0.0f, 1.0f - mu * mu));
                double L2[3] = {0, 0, 0}, F[3] = {0, 0, 0};
                for (int dIdx = 0; dIdx < kDirs; ++dIdx) { // (directions on a Fibonacci sphere: even coverage)
                    const float z = 1.0f - 2.0f * (float(dIdx) + 0.5f) / kDirs, rr = std::sqrt(std::max(0.0f, 1.0f - z * z)), phi = float(dIdx) * 2.39996323f;
                    const float dx = rr * std::cos(phi), dy = z, dz = rr * std::sin(phi);
                    const float tg = DistanceToGround(r, dy), len = tg > 0.0f ? tg : DistanceToTop(r, dy), dt = len / kSteps;
                    float tv[3] = {1, 1, 1}, ext[3], ts[3];
                    for (int st = 0; st < kSteps; ++st) {
                        const float t = (float(st) + 0.5f) * dt, px = dx * t, py = r + dy * t, pz = dz * t, pr = std::sqrt(px * px + py * py + pz * pz);
                        const Densities d = DensityAt(pr - kRg);
                        Extinction(d, rs, ms, ext);
                        T.Lookup(pr - kRg, (px * sinS + py * mu) / pr, ts); // (sun in the x-y plane)
                        for (int k = 0; k < 3; ++k) {
                            const float scat = kRayleigh[k] * d.rayleigh * rs + kMieScatter * d.mie * ms;
                            const float step = std::exp(-ext[k] * dt), w = tv[k] * (1.0f - step) / std::max(ext[k], 1e-9f);
                            L2[k] += w * scat * ts[k] / (4.0f * kPi); // (isotropic phase)
                            F[k] += w * scat;
                            tv[k] *= step;
                        }
                    }
                    if (tg > 0.0f) { // the ground under that direction, lit by the sun
                        const float px = dx * tg, py = r + dy * tg, pz = dz * tg, pr = std::sqrt(px * px + py * py + pz * pz), muG = (px * sinS + py * mu) / pr;
                        T.Lookup(0.0f, muG, ts);
                        for (int k = 0; k < 3; ++k) { L2[k] += tv[k] * ts[k] * std::max(muG, 0.0f) * kGroundAlbedo / kPi; }
                    }
                }
                float* o = m.data() + (std::size_t(j) * kN + std::size_t(i)) * 3;
                for (int k = 0; k < 3; ++k) {
                    const double l2 = L2[k] / kDirs, f = std::min(F[k] / kDirs, 0.99); // (averages over the sphere; f < 1)
                    o[k] = float(l2 / (1.0 - f));
                }
            }
        }
    }
    void Lookup(float h, float mu, float out[3]) const {
        const float fj = std::clamp(std::sqrt(std::clamp(h / (kRt - kRg), 0.0f, 1.0f)) * kN - 0.5f, 0.0f, float(kN - 1)), fi = std::clamp((mu + 1.0f) * 0.5f * kN - 0.5f, 0.0f, float(kN - 1));
        const int j0 = std::min(int(fj), kN - 2), i0 = std::min(int(fi), kN - 2);
        const float wj = fj - float(j0), wi = fi - float(i0);
        auto at = [&](int j, int i, int c) { return m[(std::size_t(j) * kN + std::size_t(i)) * 3 + std::size_t(c)]; };
        for (int c = 0; c < 3; ++c) {
            const float lo = at(j0, i0, c) + (at(j0, i0 + 1, c) - at(j0, i0, c)) * wi, hi = at(j0 + 1, i0, c) + (at(j0 + 1, i0 + 1, c) - at(j0 + 1, i0, c)) * wi;
            out[c] = lo + (hi - lo) * wj;
        }
    }
};

} // namespace

bool BakeAtmosphere(const View3D::Atmosphere& settings, Vec3 sunDirection, std::array<float, 3> sunColour, float altitudeMetres, AtmosphereBake& out) {
    const float rs = std::max(settings.rayleigh, 0.0f), ms = std::max(settings.mie, 0.0f);
    const Vec3 towards = (sunDirection * -1.0f).Normalized();
    const float inputs[] = {rs, ms, towards.y, sunColour[0], sunColour[1], sunColour[2], altitudeMetres};
    std::uint64_t version = 1469598103934665603ull;
    for (float v : inputs) { version = (version ^ std::bit_cast<std::uint32_t>(v)) * 1099511628211ull; }
    if (version == out.version && !out.skyView.empty()) { return false; } // (the table is relative to the sun's azimuth: only its height matters)
    out.version = version;
    Transmittance T{out.transmittance};
    MultiScattering MS{out.multiScattering};
    if (out.transmittanceScales[0] != rs || out.transmittanceScales[1] != ms || out.transmittance.empty() || out.multiScattering.empty()) {
        T.Build(rs, ms), MS.Build(T, rs, ms), out.transmittanceScales[0] = rs, out.transmittanceScales[1] = ms;
    }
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
            float tv[3] = {1, 1, 1}, L[3] = {0, 0, 0}, ext[3], ts[3], psi[3];
            for (int s = 0; s < kSteps; ++s) {
                const float t = (float(s) + 0.5f) * dt;
                const float px = dx * t, py = r0 + dy * t, pz = dz * t, r = std::sqrt(px * px + py * py + pz * pz);
                const Densities d = DensityAt(r - kRg);
                Extinction(d, rs, ms, ext);
                const float muSun = (px * cosS + py * sinS) / r;
                T.Lookup(r - kRg, muSun, ts);
                MS.Lookup(r - kRg, muSun, psi);
                for (int k = 0; k < 3; ++k) {
                    const float scatter = kRayleigh[k] * d.rayleigh * rs * phaseR + kMieScatter * d.mie * ms * phaseM;
                    const float multiple = (kRayleigh[k] * d.rayleigh * rs + kMieScatter * d.mie * ms) * psi[k]; // (all higher orders, isotropic)
                    const float step = std::exp(-ext[k] * dt);
                    L[k] += tv[k] * (scatter * ts[k] + multiple) * (1.0f - step) / std::max(ext[k], 1e-9f);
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
    T.Lookup(r0 - kRg, 1.0f, ts);
    out.zenithOpticalDepth = {-std::log(std::max(ts[0], 1e-6f)), -std::log(std::max(ts[1], 1e-6f)), -std::log(std::max(ts[2], 1e-6f))};
    return true;
}

namespace {
#include "BrightStars.inc"
/// A blackbody's colour at `kelvin`, normalised to luminance 1 (Tanner Helland's fit, linearised).
std::array<float, 3> StarColour(float kelvin) {
    const float t = std::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
    float r = t <= 66 ? 255.0f : 329.698727f * std::pow(t - 60, -0.1332047592f);
    float g = t <= 66 ? 99.4708025861f * std::log(t) - 161.1195681661f : 288.1221695283f * std::pow(t - 60, -0.0755148492f);
    float b = t >= 66 ? 255.0f : t <= 19 ? 0.0f : 138.5177312231f * std::log(t - 10) - 305.0447927307f;
    auto lin = [](float v) { v = std::clamp(v / 255.0f, 0.0f, 1.0f); return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    r = lin(r), g = lin(g), b = lin(b);
    const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    return {r / y, g / y, b / y};
}
} // namespace

const std::vector<float>& StarMap(int& width, int& height) {
    constexpr int W = 2048, H = 1024;
    width = W, height = H;
    static const std::vector<float> map = [] {
        std::vector<float> m(std::size_t(W) * H * 4, 0.0f);
        for (std::size_t i = 0; i < std::size_t(W) * H; ++i) { m[i * 4 + 3] = 1.0f; }
        // magnitude 0: illuminance 5e-7 (scene units) - the artistic scale (starBrightness 1); flux / texel solid angle
        for (const auto& st : kBrightStars) {
            const float ra = float(st[0]) * 0.01f, dec = float(st[1]) * 0.01f - 90.0f, mag = float(st[2]) * 0.01f - 2.0f;
            const float flux = 5e-7f * std::pow(10.0f, -0.4f * mag);
            const std::array<float, 3> c = StarColour(float(st[3]) * 10.0f);
            const float fx = ra / 360.0f * W - 0.5f, fy = (90.0f - dec) / 180.0f * H - 0.5f; // (bilinear splat into 4 texels)
            const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const int x = ((x0 + dx) % W + W) % W, y = std::clamp(y0 + dy, 0, H - 1);
                    const float w = (dx ? fx - float(x0) : 1.0f - (fx - float(x0))) * (dy ? fy - float(y0) : 1.0f - (fy - float(y0)));
                    const float lat = (90.0f - (float(y) + 0.5f) / H * 180.0f) * 0.0174533f;
                    const float solid = (2.0f * kPi / W) * (kPi / H) * std::max(std::cos(lat), 0.01f);
                    float* o = m.data() + (std::size_t(y) * W + std::size_t(x)) * 4;
                    for (int k = 0; k < 3; ++k) { o[k] += c[std::size_t(k)] * flux * w / solid; }
                }
            }
        }
        return m;
    }();
    return map;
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
