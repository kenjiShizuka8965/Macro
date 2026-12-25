// Three-band materials, air absorption, and impulse responses (image sources + stochastic ray tracing) for
// AcousticScene (Acoustics.hpp).
#include "macro/core/audio/Acoustics.hpp"

#include <algorithm>
#include <cmath>

namespace macro::dsp {

// --- materials (Steam Audio's table: absorption, scattering, transmission per band) ----------------------------------
namespace {
AcousticMaterial Make(Bands a, float scattering, Bands t) {
    AcousticMaterial m;
    m.absorptionBands = a, m.transmissionBands = t, m.scattering = scattering;
    m.absorption = a.Mean(), m.transmission = t.Mean();
    return m;
}
} // namespace
AcousticMaterial AcousticMaterial::Generic() { return Make({0.10f, 0.20f, 0.30f}, 0.05f, {0.100f, 0.050f, 0.030f}); }
AcousticMaterial AcousticMaterial::Brick() { return Make({0.03f, 0.04f, 0.07f}, 0.05f, {0.015f, 0.015f, 0.015f}); }
AcousticMaterial AcousticMaterial::Concrete() { return Make({0.05f, 0.07f, 0.08f}, 0.05f, {0.015f, 0.002f, 0.001f}); }
AcousticMaterial AcousticMaterial::Ceramic() { return Make({0.01f, 0.02f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}); }
AcousticMaterial AcousticMaterial::Gravel() { return Make({0.60f, 0.70f, 0.80f}, 0.05f, {0.031f, 0.012f, 0.008f}); }
AcousticMaterial AcousticMaterial::Carpet() { return Make({0.24f, 0.69f, 0.73f}, 0.05f, {0.020f, 0.005f, 0.003f}); }
AcousticMaterial AcousticMaterial::Glass() { return Make({0.06f, 0.03f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}); }
AcousticMaterial AcousticMaterial::Plaster() { return Make({0.12f, 0.06f, 0.04f}, 0.05f, {0.056f, 0.056f, 0.004f}); }
AcousticMaterial AcousticMaterial::Wood() { return Make({0.11f, 0.07f, 0.06f}, 0.05f, {0.070f, 0.014f, 0.005f}); }
AcousticMaterial AcousticMaterial::Metal() { return Make({0.20f, 0.07f, 0.06f}, 0.05f, {0.200f, 0.025f, 0.010f}); }
AcousticMaterial AcousticMaterial::Rock() { return Make({0.13f, 0.20f, 0.24f}, 0.05f, {0.015f, 0.002f, 0.001f}); }

// --- air ----------------------------------------------------------------------------------------------------------
float AirAbsorptionDb(float f, const Air& air) {
    const double T = std::max(air.temperatureK, 200.0f), T0 = 293.15, T01 = 273.16;
    const double pr = 101325.0, pa = std::max(air.pressurePa, 1000.0f);
    const double psat = pr * std::pow(10.0, -6.8346 * std::pow(T01 / T, 1.261) + 4.6151);
    const double h = std::clamp(double(air.humidity), 0.0, 100.0) * (psat / pr) / (pa / pr); // molar water vapour, %
    const double frO = (pa / pr) * (24.0 + 4.04e4 * h * (0.02 + h) / (0.391 + h));
    const double frN = (pa / pr) * std::pow(T / T0, -0.5) * (9.0 + 280.0 * h * std::exp(-4.170 * (std::pow(T / T0, -1.0 / 3.0) - 1.0)));
    const double ff = double(f) * double(f);
    const double alpha = 8.686 * ff * (1.84e-11 * (pr / pa) * std::sqrt(T / T0) +
                                        std::pow(T / T0, -2.5) * (0.01275 * std::exp(-2239.1 / T) / (frO + ff / frO) + 0.1068 * std::exp(-3352.0 / T) / (frN + ff / frN)));
    return float(alpha);
}

Bands AirGain(float distance, const Air& air) {
    Bands g;
    for (int b = 0; b < 3; ++b) {
        const float gain = std::pow(10.0f, -AirAbsorptionDb(kBandCentres[b], air) * std::max(distance, 0.0f) / 10.0f);
        (b == 0 ? g.low : b == 1 ? g.mid : g.high) = gain;
    }
    return g;
}

// --- per-band transmission --------------------------------------------------------------------------------------
Bands AcousticScene::TransmissionBands(Vec3 a, Vec3 b) const {
    const Vec3 d = b - a;
    const float len = d.Length();
    if (len < 1e-5f || m_tris.empty()) { return Bands::All(1.0f); }
    const Vec3 dir = d * (1.0f / len);
    std::vector<std::pair<float, std::uint32_t>> hits;
    m_bvh.Raycast(a, dir, len, [&](std::uint32_t i, float) {
        float t;
        if (HitTri(m_tris[i], a, dir, len - 1e-4f, t)) { hits.push_back({t, m_tris[i].material}); }
    });
    std::sort(hits.begin(), hits.end());
    Bands pass = Bands::All(1.0f);
    float entry = -1e9f;
    std::uint32_t wall = ~0u;
    for (const auto& [t, material] : hits) {
        if (material == wall && t - entry < 1.0f) { wall = ~0u; continue; } // (a solid wall's exit face)
        pass = pass * m_materials[material].Transmission(), wall = material, entry = t;
    }
    return pass;
}

// --- impulse responses ------------------------------------------------------------------------------------------------
namespace {
struct Plane { Vec3 n; float d; };
Vec3 Reflect(Vec3 p, const Plane& pl) { return p - pl.n * (2.0f * (Dot(pl.n, p) - pl.d)); }
struct Random {
    std::uint32_t s;
    float Next() { s ^= s << 13, s ^= s >> 17, s ^= s << 5; return float(s & 0xffffff) / float(0x1000000); }
};
} // namespace

AcousticScene::EnergyResponse AcousticScene::ComputeResponse(Vec3 listener, Vec3 emitter, const ResponseSettings& rs) const {
    EnergyResponse out;
    out.binSeconds = std::max(rs.binSeconds, 1e-4f);
    const std::size_t bins = std::size_t(std::max(rs.duration, 0.01f) / out.binSeconds) + 1;
    out.energy.assign(bins, Bands{});
    const float c = speedOfSound;
    auto deposit = [&](float time, Bands e) {
        const std::size_t bin = std::size_t(std::max(time, 0.0f) / out.binSeconds);
        if (bin < bins) { out.energy[bin] = out.energy[bin] + e; }
    };
    // direct sound
    const float direct = std::max((emitter - listener).Length(), 0.05f);
    {
        const Bands e = TransmissionBands(listener, emitter) * AirGain(direct, rs.air) * (1.0f / (direct * direct));
        out.specular.push_back({direct / c, e, (emitter - listener) * (1.0f / direct), 0});
        deposit(direct / c, e);
    }
    // the planes to mirror in: every distinct triangle plane (or, in big scenes, the ones probes from both ends find)
    std::vector<Plane> planes;
    auto addPlane = [&](Vec3 n, float d) {
        for (const Plane& q : planes) { if ((Dot(q.n, n) > 0.999f && std::fabs(q.d - d) < 0.01f) || (Dot(q.n, n) < -0.999f && std::fabs(q.d + d) < 0.01f)) { return; } }
        planes.push_back({n, d});
    };
    for (const Tri& t : m_tris) { addPlane(t.n, Dot(t.n, t.a)); if (planes.size() > 24) { break; } }
    if (planes.size() > 24) {
        planes.clear();
        for (const Vec3 from : {listener, emitter}) {
            for (int i = 0; i < 128 && planes.size() < 24; ++i) {
                Hit h;
                const Vec3 dir = SphereDirection(i, 128);
                if (Raycast(from, dir, 200.0f, h)) { addPlane(h.normal, Dot(h.normal, from + dir * h.t)); }
            }
        }
    }
    // image sources: depth-first over plane sequences, each path checked against the real geometry
    const int order = std::clamp(rs.imageOrder, 0, 4);
    std::vector<int> seq;
    std::vector<Vec3> images;
    auto validate = [&]() {
        const std::size_t k = seq.size();
        Vec3 target = listener;
        Bands e = Bands::All(1.0f);
        Vec3 firstDir{};
        for (std::size_t j = k; j-- > 0;) {
            const Plane& pl = planes[std::size_t(seq[j])];
            const Vec3 img = images[j];
            const Vec3 to = img - target;
            const float denom = Dot(pl.n, to);
            if (std::fabs(denom) < 1e-6f) { return; }
            const float t = (pl.d - Dot(pl.n, target)) / denom;
            if (t <= 1e-4f || t >= 1.0f) { return; }
            const Vec3 x = target + to * t;
            const Vec3 seg = x - target;
            const float segLen = seg.Length();
            Hit h;
            if (!Raycast(target, seg * (1.0f / segLen), segLen + 0.01f, h) || std::fabs(h.t - segLen) > 0.02f || std::fabs(Dot(h.normal, pl.n)) < 0.999f) { return; }
            if (j == k - 1) { firstDir = seg * (1.0f / segLen); }
            const AcousticMaterial& m = MaterialOf(h.triangle);
            e = e * (Bands::All(1.0f) + m.Absorption() * -1.0f) * (1.0f - m.scattering);
            target = x + h.normal * 1e-3f;
        }
        // the last leg: from the first bounce to the emitter, unobstructed
        const Vec3 leg = emitter - target;
        const float legLen = leg.Length();
        Hit h;
        if (legLen > 1e-4f && Raycast(target, leg * (1.0f / legLen), legLen - 1e-3f, h)) { return; }
        const float pathLen = (images.back() - listener).Length();
        e = e * AirGain(pathLen, rs.air) * (1.0f / (pathLen * pathLen));
        out.specular.push_back({pathLen / c, e, firstDir, int(k)});
        deposit(pathLen / c, e);
    };
    auto recurse = [&](auto&& self, int depth) -> void {
        if (depth > 0) { validate(); }
        if (depth == order) { return; }
        for (int p = 0; p < int(planes.size()); ++p) {
            if (!seq.empty() && seq.back() == p) { continue; }
            const Vec3 prev = images.empty() ? emitter : images.back();
            const Plane& pl = planes[std::size_t(p)];
            if (images.empty() && std::fabs(Dot(pl.n, prev) - pl.d) < 1e-4f) { continue; }
            seq.push_back(p), images.push_back(Reflect(prev, pl));
            self(self, depth + 1);
            seq.pop_back(), images.pop_back();
        }
    };
    recurse(recurse, 0);
    // stochastic tail: rays from the emitter; energy counted when a ray crosses the listener's sphere, but only once
    // its path is no longer one the image sources already covered (a diffuse bounce, or more specular bounces)
    if (!m_tris.empty() && rs.tailRays > 0) {
        Random rnd{rs.seed * 2654435761u + 12345u};
        const float r = std::max(rs.listenerRadius, 0.05f);
        const float sphereVolume = 4.18879f * r * r * r;
        const float rayEnergy = 12.5663706f / float(rs.tailRays); // (4 pi: the direct sound at 1 m is 1)
        const float maxPath = rs.duration * c;
        for (int i = 0; i < rs.tailRays; ++i) {
            Vec3 o = emitter;
            Vec3 d = SphereDirection(i, rs.tailRays);
            Bands e = Bands::All(rayEnergy);
            float travelled = 0.0f;
            int specularBounces = 0;
            bool diffuse = false;
            for (int bounce = 0; bounce <= rs.maxBounces && travelled < maxPath; ++bounce) {
                Hit h;
                const bool hit = Raycast(o, d, maxPath - travelled, h);
                const float segLen = hit ? h.t : maxPath - travelled;
                // the receiver: the chord this segment cuts through the listener's sphere
                const Vec3 toL = listener - o;
                const float along = Dot(toL, d);
                if (along > 0.0f && along - r < segLen) {
                    const float miss2 = toL.LengthSquared() - along * along;
                    if (miss2 < r * r && (diffuse || specularBounces > order)) {
                        const float half = std::sqrt(r * r - miss2);
                        const float chord = std::min(along + half, segLen) - std::max(along - half, 0.0f);
                        if (chord > 0.0f) { deposit((travelled + along) / c, e * AirGain(travelled + along, rs.air) * (chord / sphereVolume)); }
                    }
                }
                if (!hit) { break; }
                travelled += segLen;
                const AcousticMaterial& m = MaterialOf(h.triangle);
                e = e * (Bands::All(1.0f) + m.Absorption() * -1.0f);
                if (e.Mean() < rayEnergy * 1e-7f) { break; }
                o = o + d * segLen + h.normal * 1e-3f;
                if (rnd.Next() < m.scattering) { // diffuse: cosine-weighted around the normal
                    const float u1 = rnd.Next(), u2 = rnd.Next();
                    const float rr = std::sqrt(u1), phi = 6.2831853f * u2;
                    const Vec3 n = h.normal;
                    const Vec3 t = std::fabs(n.x) < 0.9f ? Cross(n, Vec3{1, 0, 0}).Normalized() : Cross(n, Vec3{0, 1, 0}).Normalized();
                    const Vec3 bt = Cross(n, t);
                    d = (t * (rr * std::cos(phi)) + bt * (rr * std::sin(phi)) + n * std::sqrt(std::max(0.0f, 1.0f - u1))).Normalized();
                    diffuse = true;
                } else {
                    d = d - h.normal * (2.0f * Dot(d, h.normal));
                    ++specularBounces;
                }
            }
        }
    }
    std::sort(out.specular.begin(), out.specular.end(), [](const Arrival& a, const Arrival& b) { return a.time < b.time; });
    return out;
}

std::vector<float> AcousticScene::SynthesizeIR(const EnergyResponse& resp, int sampleRate, std::uint32_t seed) {
    const std::size_t bins = resp.energy.size();
    const float sr = float(std::max(sampleRate, 8000));
    const std::size_t n = std::size_t(float(bins) * resp.binSeconds * sr) + 1;
    const float perBin = resp.binSeconds * sr;
    // the diffuse part: energy minus what the specular taps carry
    std::vector<Bands> diffuse = resp.energy;
    for (const Arrival& a : resp.specular) {
        const std::size_t b = std::size_t(a.time / resp.binSeconds);
        if (b < bins) { diffuse[b] = Bands{std::max(0.0f, diffuse[b].low - a.energy.low), std::max(0.0f, diffuse[b].mid - a.energy.mid), std::max(0.0f, diffuse[b].high - a.energy.high)}; }
    }
    std::vector<float> ir(n, 0.0f);
    Random rnd{seed * 747796405u + 1u};
    for (int band = 0; band < 3; ++band) {
        std::vector<float> x(n, 0.0f);
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t b = std::min(bins - 1, std::size_t(float(i) / perBin));
            const float amp = std::sqrt(diffuse[b][band] / perBin) * 1.7320508f; // (uniform noise in -1..1 has energy 1/3)
            x[i] = (rnd.Next() * 2.0f - 1.0f) * amp;
        }
        for (const Arrival& a : resp.specular) {
            const std::size_t i = std::size_t(a.time * sr);
            if (i < n) { x[i] += std::sqrt(a.energy[band]); }
        }
        // band split (Linkwitz-Riley: two Butterworth sections each side) so the bands sum flat
        Biquad f1, f2, f3, f4;
        if (band == 0) { f1.Set(Biquad::Type::LowPass, sr, 800.0f), f2.Set(Biquad::Type::LowPass, sr, 800.0f); }
        else if (band == 1) { f1.Set(Biquad::Type::HighPass, sr, 800.0f), f2.Set(Biquad::Type::HighPass, sr, 800.0f), f3.Set(Biquad::Type::LowPass, sr, 8000.0f), f4.Set(Biquad::Type::LowPass, sr, 8000.0f); }
        else { f1.Set(Biquad::Type::HighPass, sr, 8000.0f), f2.Set(Biquad::Type::HighPass, sr, 8000.0f); }
        for (std::size_t i = 0; i < n; ++i) {
            float v = f2.Process(f1.Process(x[i]));
            if (band == 1) { v = f4.Process(f3.Process(v)); }
            ir[i] += v;
        }
    }
    return ir;
}

float AcousticScene::DecayTime(const EnergyResponse& resp, int band) {
    const std::size_t n = resp.energy.size();
    if (n < 4) { return 0.0f; }
    std::vector<double> tail(n + 1, 0.0);
    for (std::size_t i = n; i-- > 0;) { tail[i] = tail[i + 1] + double(resp.energy[i][band]); }
    if (tail[0] <= 0.0) { return 0.0f; }
    auto timeAt = [&](double db) {
        for (std::size_t i = 0; i < n; ++i) { if (10.0 * std::log10(std::max(tail[i], 1e-30) / tail[0]) <= db) { return float(i) * resp.binSeconds; } }
        return -1.0f;
    };
    const float t5 = timeAt(-5.0), t35 = timeAt(-35.0);
    if (t5 >= 0.0f && t35 > t5) { return (t35 - t5) * 2.0f; }
    const float t25 = timeAt(-25.0); // (short responses: T20)
    return t5 >= 0.0f && t25 > t5 ? (t25 - t5) * 3.0f : 0.0f;
}

} // namespace macro::dsp
