// GPU particles (Particles.hpp). State: 8 words per particle - position xyz + age, velocity xyz + lifetime (floats);
// age >= lifetime = dead (the zeroed buffer starts all dead). Spawning fills a ring: this frame's new particles take
// slots head .. head + count - 1 (mod max), so no atomics or free lists are needed.
#include "macro/gfx/Particles.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace macro::gfx {

namespace {

constexpr std::uint32_t kWords = 8;

/// A float in [0, 1) from an integer hash (Kernel.hpp's recipe); `salt` gives independent streams.
Expr Random(Expr bits, std::uint32_t salt) {
    Expr h = IMul(IXor(bits, Bits(salt)), Bits(0x9e3779b9u));
    h = IMul(IXor(h, IShr(h, Bits(15))), Bits(0x85ebca6bu));
    h = IXor(h, IShr(h, Bits(13)));
    return ToFloat(IShr(h, Bits(8))) * (1.0f / 16777216.0f);
}

Expr Vec(Vec3 v, float w = 0.0f) { return Combine(Expr(v.x), Expr(v.y), Expr(v.z), Expr(w)); }

} // namespace

StorageBuffer SimulateParticles(FrameBuilder& f, ParticleState& st, const ParticleSettings& s, const Mat4& emitter, float dt) {
    const std::uint32_t max = std::clamp<std::uint32_t>(s.maxParticles, 1u, 1u << 22);
    const StorageBuffer buffer = f.Storage(st.name, max * kWords);
    dt = std::clamp(dt, 0.0f, 0.1f); // (a long hitch would launch everything through the ground)
    st.carry += s.spawnPerSecond * dt;
    const std::uint32_t spawn = std::min<std::uint32_t>(std::uint32_t(st.carry), max);
    st.carry -= float(spawn);
    const std::uint32_t head = st.head;
    st.head = (st.head + spawn) % max;
    st.time += dt;
    const std::uint32_t seed = std::uint32_t(++st.frames * 0x632be5abu);
    const StorageBuffer buffers[] = {buffer};
    const std::uint32_t width = std::min<std::uint32_t>(max, 1024u), rows = (max + width - 1) / width;
    f.Compute(st.name + ".step", width, rows, {}, buffers, [&](KernelContext& k) {
        const Expr idx = k.ThreadIndex();
        const Expr at = IMul(idx, Bits(kWords));
        const Expr p = k.Load(0, at), v = k.Load(0, IAdd(at, Bits(4)));
        const Expr frame = k.Uniform({float(head), float(spawn), dt, float(max)});
        const Expr seedBits = ToInt(k.Uniform(float(seed & 0xffffffu)).x()); // (a whole float: exact below 2^24)
        // This frame's spawns: slot - head (mod max) < count.
        Expr rel = ToFloat(idx) - frame.x();
        rel = rel + Select(Less(rel, Expr(0.0f)), frame.w(), Expr(0.0f));
        const Expr spawning = Less(rel, frame.y());
        // New particle: inside the spawn sphere, launched with velocity + spread (random direction), in emitter space.
        const Expr key = IXor(idx, seedBits);
        auto unit = [&](std::uint32_t salt) { // a random direction (normalised gaussian-ish: 3 uniforms - 0.5)
            const Expr d = Combine(Random(key, salt) - 0.5f, Random(key, salt + 1) - 0.5f, Random(key, salt + 2) - 0.5f, Expr(0.0f));
            return d / Sqrt(Max(Dot3(d, d), Expr(1e-8f)));
        };
        const Expr c0 = k.Uniform({emitter.m[0][0], emitter.m[0][1], emitter.m[0][2], 0.0f}), c1 = k.Uniform({emitter.m[1][0], emitter.m[1][1], emitter.m[1][2], 0.0f});
        const Expr c2 = k.Uniform({emitter.m[2][0], emitter.m[2][1], emitter.m[2][2], 0.0f}), c3 = k.Uniform({emitter.m[3][0], emitter.m[3][1], emitter.m[3][2], 0.0f});
        const Expr local = unit(1) * (Random(key, 4) * s.spawnRadius);
        const Expr spawnPos = c0 * local.x() + c1 * local.y() + c2 * local.z() + c3;
        const Expr launch = Vec(s.velocity) + unit(5) * (Random(key, 8) * s.spread);
        const Expr spawnVel = c0 * launch.x() + c1 * launch.y() + c2 * launch.z();
        const Expr life = Expr(s.lifetimeMin) + Random(key, 9) * (s.lifetimeMax - s.lifetimeMin);
        // Alive particle: drag, gravity, ground bounce.
        const Expr step = frame.z();
        Expr vel = v * Exp(step * -s.drag) + Vec(s.gravity) * step;
        Expr pos = p + vel * step;
        const Expr below = Less(pos.y(), Expr(s.groundY)) * Less(vel.y(), Expr(0.0f));
        pos = Combine(pos.x(), Select(below, Expr(s.groundY), pos.y()), pos.z(), p.w() + step);                       // w: age
        vel = Combine(vel.x() * Select(below, Expr(0.8f), Expr(1.0f)), Select(below, -vel.y() * s.bounce, vel.y()), vel.z(), v.w()); // w: life
        const Expr alive = Less(p.w(), v.w());
        const Expr newP = Select(spawning, Combine(spawnPos.x(), spawnPos.y(), spawnPos.z(), Expr(0.0f)), Select(alive, pos, p));
        const Expr newV = Select(spawning, Combine(spawnVel.x(), spawnVel.y(), spawnVel.z(), life), Select(alive, vel, v));
        k.Store(0, at, newP);
        return k.Store(0, IAdd(at, Bits(4)), newV);
    });
    return buffer;
}

Image DrawParticles(FrameBuilder& f, StorageBuffer particles, const ParticleSettings& s, Image target, std::string_view depth,
                    const Mat4& viewProjection, Vec3 right, Vec3 up, bool flipY) {
    // The quad: corners (x, y) in [-1, 1], two triangles.
    static const float kQuad[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    // Record: view-projection (0-15), right (16-19), up (20-23), first particle, size start, size end, flip (24-27),
    // colour start (28-31), colour end (32-35).
    static const KernelGraph vertex = BuildVertexProgram([](KernelContext& k) {
        auto inst4 = [&](int i) { return Combine(k.Instance(i), k.Instance(i + 1), k.Instance(i + 2), k.Instance(i + 3)); };
        const Expr index = ToInt(k.Instance(24) + k.InstanceIndex());
        const Expr at = IMul(index, Bits(kWords));
        const Expr p = k.Load(0, at), v = k.Load(0, IAdd(at, Bits(4)));
        const Expr t = Saturate(p.w() / Max(v.w(), Expr(1e-6f)));
        const Expr size = k.Instance(25) + (k.Instance(26) - k.Instance(25)) * t;
        const Expr corner = Combine(k.Attribute(0), k.Attribute(1), 0.0f, 0.0f);
        const Expr world = Combine(p.x(), p.y(), p.z(), 1.0f) + inst4(16) * (corner.x() * size) + inst4(20) * (corner.y() * size);
        Expr clip = inst4(0) * world.x() + inst4(4) * world.y() + inst4(8) * world.z() + inst4(12);
        clip = Combine(clip.x(), clip.y() * (1.0f - 2.0f * k.Instance(27)), clip.z(), clip.w());
        const Expr dead = 1.0f - Less(p.w(), v.w());
        clip = Select(dead, Combine(0.0f, 0.0f, 2.0f, 1.0f), clip); // dead: outside the depth range (clipped)
        const Expr colour = inst4(28) + (inst4(32) - inst4(28)) * t;
        return VertexOutput{clip, {colour, corner}};
    }, 2);
    static const KernelGraph fragment = BuildProgram([](KernelContext& k) {
        const Expr c = k.Varying(0), q = k.Varying(1);
        const Expr soft = Saturate(1.0f - Dot3(Combine(q.x(), q.y(), 0.0f, 0.0f), Combine(q.x(), q.y(), 0.0f, 0.0f)));
        return Combine(c.x(), c.y(), c.z(), c.w() * soft * soft);
    }, 0);
    const std::uint32_t max = std::max<std::uint32_t>(1, particles.words / kWords);
    std::vector<std::vector<float>> records;
    std::vector<MeshDraw> draws;
    for (std::uint32_t first = 0; first < max; first += 65535) {
        std::vector<float> r(viewProjection.Data(), viewProjection.Data() + 16);
        r.insert(r.end(), {right.x, right.y, right.z, 0.0f, up.x, up.y, up.z, 0.0f, float(first), s.sizeStart, s.sizeEnd, flipY ? 1.0f : 0.0f});
        r.insert(r.end(), s.colourStart.begin(), s.colourStart.end());
        r.insert(r.end(), s.colourEnd.begin(), s.colourEnd.end());
        records.push_back(std::move(r));
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
        MeshDraw d{0x9a37'0000'0001ull, 1, kQuad, 0, 0, records[i]};
        d.instances = std::min<std::uint32_t>(65535u, max - std::uint32_t(i) * 65535u);
        draws.push_back(d);
    }
    const StorageBuffer buffers[] = {particles};
    MeshPass p;
    p.vertexFloats = 2, p.instanceFloats = 36, p.vertex = &vertex, p.varyings = 2, p.fragment = &fragment;
    p.buffers = buffers, p.draws = draws;
    p.blend = s.additive ? Blend::Additive : Blend::Alpha;
    p.base = target, p.depth = depth, p.clearDepth = false, p.depthWrite = false, p.depthTest = !depth.empty();
    p.cull = Cull::None;
    return f.RasterMeshes("particles", target.desc, p);
}

} // namespace macro::gfx
