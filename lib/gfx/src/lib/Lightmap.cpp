// Lightmap baking (Lightmap.hpp): texels found on the CPU, then one frame of compute steps - direct light with
// shadow rays, then each bounce through the lighting cache - and the result read back and dilated.
#include "macro/gfx/lib/Lightmap.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/lib/Sampling.hpp"

namespace macro::gfx::lib {

namespace {

constexpr std::uint32_t kTexelWords = 8, kTriWords = 16, kLightWords = 16;

std::uint32_t Spread(std::uint32_t v) { // Morton: the bits of v with a zero between each
    v &= 0xFFFFu;
    v = (v | (v << 8)) & 0x00FF00FFu, v = (v | (v << 4)) & 0x0F0F0F0Fu, v = (v | (v << 2)) & 0x33333333u, v = (v | (v << 1)) & 0x55555555u;
    return v;
}

struct Texel { std::uint32_t index; Vec3 p, n; std::uint32_t tri = 0; float w0 = 1, w1 = 0, w2 = 0; };

/// Texel centres inside each triangle (UV space), then texels within half a texel of an edge not taken yet (their
/// point clamped onto the triangle). Morton-ordered.
std::vector<Texel> FindTexels(const LightmapScene& s, std::uint32_t R) {
    std::vector<std::int32_t> taken(std::size_t(R) * R, -1);
    std::vector<Texel> out;
    const std::size_t tris = s.indices.size() / 3;
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t t = 0; t < tris; ++t) {
            const std::uint32_t i0 = s.indices[t * 3], i1 = s.indices[t * 3 + 1], i2 = s.indices[t * 3 + 2];
            if (std::max({i0, i1, i2}) >= s.positions.size() || std::max({i0, i1, i2}) >= s.uv.size()) { continue; }
            const Vec2 a = s.uv[i0] * float(R), b = s.uv[i1] * float(R), c = s.uv[i2] * float(R);
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::fabs(area) < 1e-12f) { continue; }
            const float grow = pass == 0 ? 0.0f : 0.5f;
            const int x0 = std::max(0, int(std::floor(std::min({a.x, b.x, c.x}) - grow))), x1 = std::min(int(R) - 1, int(std::ceil(std::max({a.x, b.x, c.x}) + grow)));
            const int y0 = std::max(0, int(std::floor(std::min({a.y, b.y, c.y}) - grow))), y1 = std::min(int(R) - 1, int(std::ceil(std::max({a.y, b.y, c.y}) + grow)));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const std::size_t at = std::size_t(y) * R + std::size_t(x);
                    if (taken[at] >= 0) { continue; }
                    const Vec2 p{float(x) + 0.5f, float(y) + 0.5f};
                    float w1 = ((p.x - a.x) * (c.y - a.y) - (c.x - a.x) * (p.y - a.y)) / area;
                    float w2 = ((b.x - a.x) * (p.y - a.y) - (p.x - a.x) * (b.y - a.y)) / area;
                    float w0 = 1.0f - w1 - w2;
                    const bool inside = w0 >= 0 && w1 >= 0 && w2 >= 0;
                    if (pass == 0 && !inside) { continue; }
                    if (pass == 1) { // within half a texel of the triangle? (distance to its edges in texels)
                        auto edge = [&](Vec2 e0, Vec2 e1) {
                            const Vec2 d = e1 - e0;
                            const float l2 = d.x * d.x + d.y * d.y, u = l2 > 0 ? std::clamp(((p.x - e0.x) * d.x + (p.y - e0.y) * d.y) / l2, 0.0f, 1.0f) : 0.0f;
                            const Vec2 q{e0.x + d.x * u - p.x, e0.y + d.y * u - p.y};
                            return q.x * q.x + q.y * q.y;
                        };
                        if (std::min({edge(a, b), edge(b, c), edge(c, a)}) > 0.25f) { continue; }
                        w0 = std::max(w0, 0.0f), w1 = std::max(w1, 0.0f), w2 = std::max(w2, 0.0f);
                        const float sum = w0 + w1 + w2;
                        w0 /= sum, w1 /= sum, w2 /= sum;
                    }
                    Texel tx;
                    tx.index = std::uint32_t(at), tx.tri = std::uint32_t(t), tx.w0 = w0, tx.w1 = w1, tx.w2 = w2;
                    tx.p = s.positions[i0] * w0 + s.positions[i1] * w1 + s.positions[i2] * w2;
                    const Vec3 n = (i2 < s.normals.size() ? s.normals[i0] * w0 + s.normals[i1] * w1 + s.normals[i2] * w2 : Vec3{});
                    tx.n = n.Length() > 1e-8f ? n.Normalized() : Cross(s.positions[i1] - s.positions[i0], s.positions[i2] - s.positions[i0]).Normalized();
                    taken[at] = std::int32_t(t);
                    out.push_back(tx);
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [R](const Texel& l, const Texel& r) {
        const std::uint32_t lm = Spread(l.index % R) | (Spread(l.index / R) << 1), rm = Spread(r.index % R) | (Spread(r.index / R) << 1);
        return lm < rm;
    });
    return out;
}

void PutF(std::vector<std::uint32_t>& w, std::size_t at, std::initializer_list<float> v) {
    for (float x : v) { w[at++] = std::bit_cast<std::uint32_t>(x); }
}

} // namespace

Lightmap BakeLightmap(Renderer& renderer, const LightmapScene& scene, std::span<const LightmapLight> lights, const LightmapOptions& options) {
    Lightmap out;
    const std::uint32_t R = std::clamp<std::uint32_t>(options.resolution, 4, 4096);
    out.width = out.height = R;
    out.irradiance.assign(std::size_t(R) * R * 4, 0.0f);
    const std::vector<Texel> texels = FindTexels(scene, R);
    const std::uint32_t n = std::uint32_t(texels.size()), tris = std::uint32_t(scene.indices.size() / 3);
    out.texels = n;
    if (n == 0 || tris == 0) { return out; }
    // Buffers: texels (p, index bits; n), triangles (lightmap UVs, albedo, geometric normal), lights.
    std::vector<std::uint32_t> texelWords(std::size_t(n) * kTexelWords), triWords(std::size_t(tris) * kTriWords), lightWords(std::max<std::size_t>(lights.size(), 1) * kLightWords);
    for (std::uint32_t i = 0; i < n; ++i) {
        PutF(texelWords, std::size_t(i) * kTexelWords, {texels[i].p.x, texels[i].p.y, texels[i].p.z, 0.0f, texels[i].n.x, texels[i].n.y, texels[i].n.z, 0.0f});
        texelWords[std::size_t(i) * kTexelWords + 3] = texels[i].index;
    }
    for (std::uint32_t t = 0; t < tris; ++t) {
        const std::uint32_t i0 = scene.indices[t * 3], i1 = scene.indices[t * 3 + 1], i2 = scene.indices[t * 3 + 2];
        auto uvOf = [&](std::uint32_t i) { return i < scene.uv.size() ? scene.uv[i] : Vec2{}; };
        auto posOf = [&](std::uint32_t i) { return i < scene.positions.size() ? scene.positions[i] : Vec3{}; };
        const Vec3 albedo = t < scene.albedo.size() ? scene.albedo[t] : Vec3{0.7f, 0.7f, 0.7f};
        const Vec3 ng = Cross(posOf(i1) - posOf(i0), posOf(i2) - posOf(i0)).Normalized();
        PutF(triWords, std::size_t(t) * kTriWords, {uvOf(i0).x * float(R), uvOf(i0).y * float(R), uvOf(i1).x * float(R), uvOf(i1).y * float(R), uvOf(i2).x * float(R),
                                                   uvOf(i2).y * float(R), 0.0f, 0.0f, albedo.x, albedo.y, albedo.z, 0.0f, ng.x, ng.y, ng.z, 0.0f});
    }
    for (std::size_t l = 0; l < lights.size(); ++l) {
        const LightmapLight& L = lights[l];
        const Vec3 d = L.direction.Length() > 1e-8f ? L.direction.Normalized() : Vec3{0, -1, 0};
        PutF(lightWords, l * kLightWords, {L.position.x, L.position.y, L.position.z, float(int(L.kind)), d.x, d.y, d.z, L.range, L.colour.x, L.colour.y, L.colour.z, L.spotCos,
                                           L.spotSoftCos, 0.0f, 0.0f, 0.0f});
    }
    // The meta pass: each texel's albedo (its triangle's, times its texture at the texel's material UV) - the
    // bounces read it where they land; w = 0 (no texel there): the triangle's own albedo
    std::vector<std::uint32_t> albedoWords(std::size_t(R) * R * 4, 0);
    for (const Texel& tx : texels) {
        const std::uint32_t t = tx.tri;
        Vec3 a = t < scene.albedo.size() ? scene.albedo[t] : Vec3{0.7f, 0.7f, 0.7f};
        const int ti = t < scene.texture.size() ? scene.texture[t] : -1;
        if (ti >= 0 && std::size_t(ti) < scene.textures.size()) {
            const LightmapScene::Texture& tex = scene.textures[std::size_t(ti)];
            const std::uint32_t i0 = scene.indices[t * 3], i1 = scene.indices[t * 3 + 1], i2 = scene.indices[t * 3 + 2];
            auto muv = [&](std::uint32_t i) { return i < scene.materialUv.size() ? scene.materialUv[i] : Vec2{}; };
            const Vec2 uv = muv(i0) * tx.w0 + muv(i1) * tx.w1 + muv(i2) * tx.w2;
            if (tex.width && tex.height && tex.rgba.size() >= std::size_t(tex.width) * tex.height * 4) {
                const float fx = (uv.x - std::floor(uv.x)) * float(tex.width) - 0.5f, fy = (uv.y - std::floor(uv.y)) * float(tex.height) - 0.5f;
                const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
                const float ax = fx - float(x0), ay = fy - float(y0);
                auto at = [&](int x, int y, int c) {
                    x = ((x % int(tex.width)) + int(tex.width)) % int(tex.width), y = ((y % int(tex.height)) + int(tex.height)) % int(tex.height);
                    return tex.rgba[(std::size_t(y) * tex.width + std::size_t(x)) * 4 + std::size_t(c)];
                };
                float c3[3];
                for (int c = 0; c < 3; ++c) {
                    c3[c] = (at(x0, y0, c) * (1 - ax) + at(x0 + 1, y0, c) * ax) * (1 - ay) + (at(x0, y0 + 1, c) * (1 - ax) + at(x0 + 1, y0 + 1, c) * ax) * ay;
                }
                a = Vec3{a.x * c3[0], a.y * c3[1], a.z * c3[2]};
            }
        }
        PutF(albedoWords, std::size_t(tx.index) * 4, {a.x, a.y, a.z, 1.0f});
    }
    std::vector<Vec3> all(scene.positions);
    const RtScene rt = RtScene::Build(all, scene.indices);
    static std::uint64_t bakes = 0;
    const std::string tag = "bake.lightmap." + std::to_string(++bakes);
    FrameBuilder& f = renderer.BeginFrame();
    const RtBuffers bvh = RtUpload(f, tag, rt, 1);
    const std::uint32_t mapWords = R * R * 4;
    // 0 nodes, 1 triangles, 2 texels, 3 tris, 4 lights, 5 direct, 6 / 7 the lighting cache (ping-pong), 8 albedo per texel
    const StorageBuffer bufs[] = {bvh.nodes, bvh.triangles, f.Storage(tag + ".texels", n * kTexelWords, texelWords, 1), f.Storage(tag + ".tris", tris * kTriWords, triWords, 1),
                                  f.Storage(tag + ".lights", std::uint32_t(lightWords.size()), lightWords, 1), f.Storage(tag + ".direct", mapWords),
                                  f.Storage(tag + ".cacheA", mapWords), f.Storage(tag + ".cacheB", mapWords),
                                  f.Storage(tag + ".albedo", mapWords, albedoWords, 1)};
    const float bias = options.bias;
    const int lightCount = int(lights.size());
    auto texelAt = [n](KernelContext& k, Expr& p, Expr& nn, Expr& slot) { // this thread's texel (or a dropped store)
        const Expr i = k.ThreadIndex();
        const Expr live = Less(ToFloat(i), Expr(float(n) - 0.5f));
        const Expr at = Select(live, IMul(i, Bits(kTexelWords)), Bits(0u));
        const Expr pw = k.Load(2, at);
        p = Combine(pw.x(), pw.y(), pw.z(), Expr(0.0f)), nn = k.Load(2, IAdd(at, Bits(4u)));
        slot = Select(live, IMul(pw.w(), Bits(4u)), Bits(0x0FFFFFF0u)); // (w holds the index's bits) // first word of its lightmap texel
    };
    // 0. Leaks: texels inside closed geometry move out past the nearest back face their surface rays meet.
    float texelWorld = 0.0f;
    {
        std::vector<std::int32_t> at(std::size_t(R) * R, -1);
        for (std::uint32_t i = 0; i < n; ++i) { at[texels[i].index] = std::int32_t(i); }
        std::uint32_t samples = 0;
        for (std::uint32_t i = 0; i + 1 < R * R && samples < 4096; ++i) {
            if (at[i] >= 0 && at[i + 1] >= 0 && (i + 1) % R != 0) { texelWorld += (texels[std::size_t(at[i + 1])].p - texels[std::size_t(at[i])].p).Length(), ++samples; }
        }
        texelWorld = samples ? texelWorld / float(samples) : 0.01f;
    }
    if (options.fixLeaks) {
        const float reach = texelWorld * 1.5f;
        f.Compute("bake lightmap leaks", n, 1, {}, bufs, [&, reach](KernelContext& k) {
            k.DisjointWrites(2);
            const Expr i = k.ThreadIndex();
            const Expr live = Less(ToFloat(i), Expr(float(n) - 0.5f));
            const Expr at = Select(live, IMul(i, Bits(kTexelWords)), Bits(0x0FFFFFF0u));
            const Expr pw = k.Load(2, Select(live, at, Bits(0u))), nn = k.Load(2, Select(live, IAdd(at, Bits(4u)), Bits(4u)));
            const Expr p = Combine(pw.x(), pw.y(), pw.z(), Expr(0.0f)) + nn * (bias * 0.5f);
            Expr t, b;
            TangentFrame(nn, t, b);
            Expr best = Expr(1e9f), move = Expr(0.0f);
            for (int d = 0; d < 8; ++d) {
                const float a = float(d) * 0.7853982f;
                const Expr dir = t * std::cos(a) + b * std::sin(a);
                const Expr hit = RtTrace(k, 0, 1, p, dir, reach, false);
                const Expr ng = k.Load(3, IAdd(IMul(ToInt(Max(hit.y(), Expr(0.0f))), Bits(kTriWords)), Bits(12u)));
                const Expr back = Less(Expr(-0.5f), hit.y()) * Less(Expr(0.0f), Dot3(dir, ng)) * Less(hit.x(), best);
                best = Select(back, hit.x(), best), move = Select(back, dir * (hit.x() + bias), move);
            }
            const Expr q = Combine(pw.x(), pw.y(), pw.z(), Expr(0.0f)) + move;
            return k.Store(2, at, Combine(q.x(), q.y(), q.z(), pw.w()));
        });
    }
    // 1. Direct light: every light, with a shadow ray.
    f.Compute("bake lightmap direct", n, 1, {}, bufs, [&](KernelContext& k) {
        k.DisjointWrites(5), k.DisjointWrites(6);
        Expr p, nn, slot;
        texelAt(k, p, nn, slot);
        const Expr origin = p + nn * bias;
        const Expr e = k.Loop(lightCount, Expr(0.0f), [&](Expr l, Expr acc) {
            const Expr at = IMul(ToInt(l), Bits(kLightWords));
            const Expr lp = k.Load(4, at), ld = k.Load(4, IAdd(at, Bits(4u))), lc = k.Load(4, IAdd(at, Bits(8u))), lx = k.Load(4, IAdd(at, Bits(12u)));
            const Expr directional = Less(Abs(lp.w() - 1.0f), Expr(0.5f)), spot = Less(Abs(lp.w() - 2.0f), Expr(0.5f));
            const Expr toLight = Combine(lp.x(), lp.y(), lp.z(), 0.0f) - origin;
            const Expr dist2 = Max(Dot3(toLight, toLight), Expr(1e-8f)), dist = Sqrt(dist2);
            const Expr dirL = Select(directional, Combine(-ld.x(), -ld.y(), -ld.z(), 0.0f), toLight * (1.0f / dist));
            const Expr cosN = Max(Dot3(nn, dirL), Expr(0.0f));
            // falloff as the engine's lights: windowed (UE4's (1 - (d/r)^4)^2) over d^2 + 1, 1 for directional
            const Expr ratio = Select(Less(ld.w(), Expr(1e-6f)), Expr(0.0f), dist / Max(ld.w(), Expr(1e-6f))); // (range 0: no window)
            const Expr window = Saturate(1.0f - ratio * ratio * ratio * ratio);
            const Expr fall = Select(directional, Expr(1.0f), window * window / (dist2 + 1.0f));
            const Expr cone = Saturate((Dot3(Combine(-dirL.x(), -dirL.y(), -dirL.z(), 0.0f), ld) - lc.w()) / Max(lx.x() - lc.w(), Expr(1e-4f)));
            const Expr spotFactor = Select(spot, cone * cone * (3.0f - 2.0f * cone), Expr(1.0f)); // (smoothstep, as the renderer)
            const Expr tMax = Select(directional, Expr(1e6f), dist);
            const Expr lit = cosN * fall * spotFactor;
            const Expr hit = RtTrace(k, 0, 1, origin, dirL, 1e6f, true);
            const Expr blocked = Less(Expr(-0.5f), hit.y()) * Less(hit.x(), tMax - bias);
            return acc + Combine(lc.x(), lc.y(), lc.z(), 0.0f) * (lit * (1.0f - blocked));
        });
        const Expr value = Combine(e.x(), e.y(), e.z(), Expr(1.0f));
        k.Store(5, slot, value);
        return k.Store(6, slot, value);
    });
    // 2. Bounces: each texel's hemisphere rays read the previous cache where they land (albedo there times its
    // irradiance = pi times the radiance leaving it); back faces count black (no light through closed geometry).
    const std::uint32_t rays = std::max<std::uint32_t>(options.rays, 1);
    const Vec3 sky = options.sky * 3.14159265f;
    for (std::uint32_t b = 0; b < options.bounces; ++b) {
        const int from = 6 + int(b % 2), to = 6 + int((b + 1) % 2);
        f.Compute("bake lightmap bounce", n, 1, {}, bufs, [&, from, to, b](KernelContext& k) {
            k.DisjointWrites(to);
            Expr p, nn, slot;
            texelAt(k, p, nn, slot);
            const Expr origin = p + nn * bias;
            const Expr seed = ToFloat(k.ThreadIndex());
            const Expr h1 = Fract(Sin(seed * 12.9898f + float(b) * 3.1f) * 43758.5453f), h2 = Fract(Sin(seed * 78.233f + float(b) * 1.7f) * 43758.5453f);
            const Expr gathered = k.Loop(int(rays), Expr(0.0f), [&](Expr r, Expr acc) {
                const Expr u = Combine(Fract(r * 0.7548776662f + h1), Fract(r * 0.5698402910f + h2), 0.0f, 0.0f); // R2, shifted per texel
                const Expr dir = CosineHemisphere(nn, u);
                const Expr hit = RtTrace(k, 0, 1, origin, dir, 1e6f, false);
                const Expr found = Less(Expr(-0.5f), hit.y());
                const Expr tw = IMul(ToInt(Max(hit.y(), Expr(0.0f))), Bits(kTriWords));
                const Expr uv01 = k.Load(3, tw), uv2 = k.Load(3, IAdd(tw, Bits(4u))), albedo = k.Load(3, IAdd(tw, Bits(8u))), ng = k.Load(3, IAdd(tw, Bits(12u)));
                const Expr bu = hit.z(), bv = hit.w(), bw = 1.0f - bu - bv;
                const Expr tx = uv01.x() * bw + uv01.z() * bu + uv2.x() * bv, ty = uv01.y() * bw + uv01.w() * bu + uv2.y() * bv;
                const Expr texel = IAdd(IMul(ToInt(Clamp(Floor(ty), Expr(0.0f), Expr(float(R - 1)))), Bits(R)), ToInt(Clamp(Floor(tx), Expr(0.0f), Expr(float(R - 1)))));
                const Expr there = k.Load(from, IMul(texel, Bits(4u)));
                const Expr front = Less(Dot3(dir, ng), Expr(0.0f));
                const Expr texelAlbedo = k.Load(8, IMul(texel, Bits(4u)));
                const Expr bounced = Select(texelAlbedo.w() - 0.5f, texelAlbedo, albedo) * there * front;
                const Expr add = Select(found, Combine(bounced.x(), bounced.y(), bounced.z(), 0.0f), Combine(sky.x, sky.y, sky.z, 0.0f));
                return acc + add;
            });
            const Expr direct = k.Load(5, slot);
            const Expr total = direct + gathered * (1.0f / float(rays));
            return k.Store(to, slot, Combine(total.x(), total.y(), total.z(), Expr(1.0f)));
        });
    }
    const int last = 6 + int(options.bounces % 2);
    auto readMap = [&](int buffer) {
        return f.Readback(f.Kernel("bake lightmap read", {}, std::span<const StorageBuffer>(bufs + buffer, 1), {R, R, Format::RGBA32F}, [R](KernelContext& k) {
            const Expr px = k.Pixel();
            return k.Load(0, IMul(ToInt((px.y() - 0.5f) * float(R) + px.x() - 0.5f), Bits(4u)));
        }));
    };
    const bool denoise = options.denoisePasses > 0 && options.bounces > 0;
    const ReadbackId id = readMap(last), directId = denoise ? readMap(5) : ReadbackId{};
    renderer.EndFrame();
    if (const ImageData* d = renderer.Read(id); d && d->rgba.size() == out.irradiance.size()) { out.irradiance = d->rgba; }
    if (const ImageData* d = denoise ? renderer.Read(directId) : nullptr; d && d->rgba.size() == out.irradiance.size()) {
        // A-trous over the bounced part (total - direct): 5x5 B3-spline taps at spacing 1, 2, 4..., each weighted by
        // the texels' world distance (in texel sizes) and normal agreement; covered texels only.
        std::vector<Vec3> pos(std::size_t(R) * R), nrm(std::size_t(R) * R);
        std::vector<std::uint8_t> cov(std::size_t(R) * R, 0);
        for (const Texel& t : texels) { pos[t.index] = t.p, nrm[t.index] = t.n, cov[t.index] = 1; }
        std::vector<float> ind(std::size_t(R) * R * 3), next(ind.size());
        for (std::size_t i = 0; i < std::size_t(R) * R; ++i) {
            for (int c = 0; c < 3; ++c) { ind[i * 3 + std::size_t(c)] = std::max(out.irradiance[i * 4 + std::size_t(c)] - d->rgba[i * 4 + std::size_t(c)], 0.0f); }
        }
        const float kTap[3] = {3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
        for (std::uint32_t pass = 0; pass < options.denoisePasses; ++pass) {
            const int step = 1 << pass;
            const float reach = texelWorld * float(step) * 2.5f; // (world distance at which a tap's weight is e^-1)
            for (std::uint32_t y = 0; y < R; ++y) {
                for (std::uint32_t x = 0; x < R; ++x) {
                    const std::size_t at = std::size_t(y) * R + x;
                    if (!cov[at]) { continue; }
                    float sum[3] = {0, 0, 0}, wsum = 0;
                    for (int dy = -2; dy <= 2; ++dy) {
                        for (int dx = -2; dx <= 2; ++dx) {
                            const int nx = int(x) + dx * step, ny = int(y) + dy * step;
                            if (nx < 0 || ny < 0 || nx >= int(R) || ny >= int(R)) { continue; }
                            const std::size_t o = std::size_t(ny) * R + std::size_t(nx);
                            if (!cov[o]) { continue; }
                            const float dist = (pos[o] - pos[at]).Length() / reach, agree = std::max(Dot(nrm[o], nrm[at]), 0.0f);
                            const float w = kTap[std::abs(dx)] * kTap[std::abs(dy)] * std::exp(-dist * dist) * agree * agree * agree * agree;
                            for (int c = 0; c < 3; ++c) { sum[c] += ind[o * 3 + std::size_t(c)] * w; }
                            wsum += w;
                        }
                    }
                    for (int c = 0; c < 3; ++c) { next[at * 3 + std::size_t(c)] = wsum > 0 ? sum[c] / wsum : ind[at * 3 + std::size_t(c)]; }
                }
            }
            ind.swap(next);
        }
        for (std::size_t i = 0; i < std::size_t(R) * R; ++i) {
            if (!cov[i]) { continue; }
            for (int c = 0; c < 3; ++c) { out.irradiance[i * 4 + std::size_t(c)] = d->rgba[i * 4 + std::size_t(c)] + ind[i * 3 + std::size_t(c)]; }
        }
    }
    for (std::size_t i = 3; i < out.irradiance.size(); i += 4) { out.irradiance[i] = out.irradiance[i] > 0.5f ? 1.0f : 0.0f; }
    // Dilation: empty texels next to covered ones take their mean, `dilate` rings out (alpha stays 0 there).
    std::vector<float> filled(out.irradiance.size());
    std::vector<std::uint8_t> has(std::size_t(R) * R);
    for (std::size_t i = 0; i < has.size(); ++i) { has[i] = out.irradiance[i * 4 + 3] > 0.5f; }
    for (std::uint32_t ring = 0; ring < options.dilate; ++ring) {
        filled = out.irradiance;
        std::vector<std::uint8_t> next = has;
        for (std::uint32_t y = 0; y < R; ++y) {
            for (std::uint32_t x = 0; x < R; ++x) {
                const std::size_t at = std::size_t(y) * R + x;
                if (has[at]) { continue; }
                float sum[3] = {0, 0, 0};
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = int(x) + dx, ny = int(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= int(R) || ny >= int(R) || !has[std::size_t(ny) * R + std::size_t(nx)]) { continue; }
                        for (int c = 0; c < 3; ++c) { sum[c] += out.irradiance[(std::size_t(ny) * R + std::size_t(nx)) * 4 + std::size_t(c)]; }
                        ++count;
                    }
                }
                if (count == 0) { continue; }
                for (int c = 0; c < 3; ++c) { filled[at * 4 + std::size_t(c)] = sum[c] / float(count); }
                next[at] = 1;
            }
        }
        out.irradiance.swap(filled), has.swap(next);
    }
    return out;
}

} // namespace macro::gfx::lib
