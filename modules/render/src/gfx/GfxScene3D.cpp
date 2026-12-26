#include "GfxScene3D.hpp"
#include "macro/gfx/lib/RadianceSweep.hpp"

#include "macro/gfx/lib/Colour.hpp"
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/effects/Antialias.hpp"
#include "macro/gfx/effects/Bloom.hpp"
#include "macro/gfx/sim/Fluid.hpp"
#include "macro/gfx/effects/Fog.hpp"
#include "macro/gfx/lib/RayTracing.hpp"
#include "macro/gfx/sim/Particles.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <map>
#include <string_view>
#include <cmath>

namespace macro::gfx3d {

using gfx::Expr;
using gfx::Image;
using gfx::KernelContext;

using namespace gfx::lib; // (gfx standard library helpers)

namespace {

// Mesh vertex in the gfx buffers: position 3, normal 3, tangent 4, uv 2, colour 4 (linear).
constexpr std::size_t kRtTextures = 8; // (base colour textures the path tracer samples; more: their factor alone)
constexpr std::uint32_t kVertexFloats = 17; // (16 = the lightmap UV, packed: Vertex3D::lightmapUv)
// GPU-skinned meshes: the vertex, then joints 4 (as floats) and weights 4 (0..1)
constexpr std::uint32_t kSkinVertexFloats = kVertexFloats + 8;
// Draw record: model 16, view-projection 16, shadow view-projection 16, base colour 4 (linear), material 4
// (metallic, roughness, normal scale, occlusion strength), emissive 4 (rgb, unlit), extra 4 (alpha cutoff).
constexpr std::uint32_t kRecordFloats = 80; ///< 64..79: PBR extension values (ExtendedLit passes only read them)
constexpr std::uint32_t kVaryings = 10, kVaryingsExtended = 14;

float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float LinearToSrgb(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }
/// ACES fitted (Narkowicz 2015) and its inverse: the scene value that maps to display value y (y < ~0.99).
Expr AcesFitted(Expr x) { x = Max(x, Expr(0.0f)); return Saturate((x * (x * 2.51f + 0.03f)) / (x * (x * 2.43f + 0.59f) + 0.14f)); }
Expr AcesInverse(Expr y) {
    y = Clamp(y, Expr(0.0f), Expr(0.985f));
    const Expr a = y * 2.43f - 2.51f, b = y * 0.59f - 0.03f, c = y * 0.14f;
    return (-b - Sqrt(Max(b * b - a * c * 4.0f, Expr(0.0f)))) / (a * 2.0f);
}
float AcesInverse(float y) {
    y = std::clamp(y, 0.0f, 0.985f);
    const float a = 2.43f * y - 2.51f, b = 0.59f * y - 0.03f, c = 0.14f * y;
    return (-b - std::sqrt(std::max(b * b - 4.0f * a * c, 0.0f))) / (2.0f * a);
}

void PushVertex(std::vector<float>& out, const Vertex3D& v) {
    const float c[4] = {SrgbToLinear(float(v.color & 255u) / 255.0f), SrgbToLinear(float((v.color >> 8) & 255u) / 255.0f),
                        SrgbToLinear(float((v.color >> 16) & 255u) / 255.0f), float(v.color >> 24) / 255.0f};
    out.insert(out.end(), {v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z, v.tangent.x, v.tangent.y,
                           v.tangent.z, v.tangent.w, v.uv.x, v.uv.y, c[0], c[1], c[2], c[3], std::bit_cast<float>(v.lightmapUv)});
}

/// Column-major 4x4 from instance floats [i, i + 16) times v.
Expr MulMat(KernelContext& k, int first, Expr v) {
    auto col = [&](int c) { return Combine(k.Instance(first + c * 4), k.Instance(first + c * 4 + 1), k.Instance(first + c * 4 + 2), k.Instance(first + c * 4 + 3)); };
    return col(0) * v.x() + col(1) * v.y() + col(2) * v.z() + col(3) * v.w();
}
Expr Attr4(KernelContext& k, int first) { return Combine(k.Attribute(first), k.Attribute(first + 1), k.Attribute(first + 2), k.Attribute(first + 3)); }
Expr Inst4(KernelContext& k, int first) { return Combine(k.Instance(first), k.Instance(first + 1), k.Instance(first + 2), k.Instance(first + 3)); }

/// The model matrix times v: the draw record's (floats 0-15), or for instanced draws (DrawInstanced) the instance's
/// from the view's instance buffer (storage buffer 0; record float 62 = the draw's first instance).
Expr ModelMul(KernelContext& k, bool instanced, Expr v, int buffer = 0) {
    if (!instanced) { return MulMat(k, 0, v); }
    const Expr at = gfx::IMul(gfx::ToInt(k.Instance(62) + k.InstanceIndex()), gfx::Bits(16));
    auto col = [&](int c) { return k.Load(buffer, gfx::IAdd(at, gfx::Bits(std::uint32_t(c * 4)))); };
    return col(0) * v.x() + col(1) * v.y() + col(2) * v.z() + col(3) * v.w();
}

/// VAT crowds (DrawVat; always instanced): this vertex's position (w = 1) and normal at the instance's frame -
/// buffer 1 = per-instance frame offsets, buffer 2 = the clip (8 floats per vertex per frame), record 79 = vertex
/// count + frame count * 65536, position.x = the vertex's index. Frames blend linearly and loop.
std::pair<Expr, Expr> VatVertex(KernelContext& k, int framesBuffer = 1) {
    const Expr packed = k.Instance(79);
    const Expr frames = gfx::Floor(packed / 65536.0f), verts = packed - frames * 65536.0f;
    Expr f = k.LoadWord(framesBuffer, gfx::ToInt(k.Instance(62) + k.InstanceIndex())).x();
    f = f - gfx::Floor(f / frames) * frames;
    const Expr f0 = gfx::Floor(f), w = f - f0;
    const Expr f1 = gfx::Select(gfx::Less(f0 + 1.0f, frames), f0 + 1.0f, Expr(0.0f));
    auto at = [&](Expr frame) { return gfx::IMul(gfx::IAdd(gfx::IMul(gfx::ToInt(frame), gfx::ToInt(verts)), gfx::ToInt(k.Attribute(0))), gfx::Bits(8)); };
    const Expr a0 = at(f0), a1 = at(f1);
    const Expr p = gfx::Mix(k.Load(2, a0), k.Load(2, a1), w), n = gfx::Mix(k.Load(2, gfx::IAdd(a0, gfx::Bits(4))), k.Load(2, gfx::IAdd(a1, gfx::Bits(4))), w);
    return {Combine(p.x(), p.y(), p.z(), 1.0f), Combine(p.w(), n.x(), n.y(), 0.0f)};
}

/// GPU skinning: the joint-weighted sum of the view's joint matrices (storage buffer 0: 16 floats per joint, column
/// major, relative to the mesh like CPU skinning's), record float 79 = the draw's first joint. Returns the skinned
/// position (w = 1), normal and tangent (w = 0) in mesh space.
struct Skinned3 { Expr pos, normal, tangent; };
Skinned3 SkinVertex(KernelContext& k, int jointBuffer = 0) {
    const Expr first = gfx::ToInt(k.Instance(79));
    Expr c0 = k.Const(0, 0, 0, 0), c1 = c0, c2 = c0, c3 = c0;
    for (int j = 0; j < 4; ++j) {
        const Expr w = k.Attribute(int(kVertexFloats) + 4 + j);
        const Expr at = gfx::IMul(gfx::IAdd(first, gfx::ToInt(k.Attribute(int(kVertexFloats) + j))), gfx::Bits(16));
        c0 = c0 + k.Load(jointBuffer, at) * w, c1 = c1 + k.Load(jointBuffer, gfx::IAdd(at, gfx::Bits(4))) * w;
        c2 = c2 + k.Load(jointBuffer, gfx::IAdd(at, gfx::Bits(8))) * w, c3 = c3 + k.Load(jointBuffer, gfx::IAdd(at, gfx::Bits(12))) * w;
    }
    auto mul = [&](Expr v) { return c0 * v.x() + c1 * v.y() + c2 * v.z() + c3 * v.w(); };
    return {mul(Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f)), mul(Combine(k.Attribute(3), k.Attribute(4), k.Attribute(5), 0.0f)),
            mul(Combine(k.Attribute(6), k.Attribute(7), k.Attribute(8), 0.0f))};
}

/// The lit pass's vertex program (built once per variant). The view's image is drawn as a texture whose row 0 is the
/// top, so y is flipped here (and the winding with it: the passes cull the other side).
gfx::KernelGraph BuildLitVertex(bool extended, bool instanced, bool vat = false, bool hull = false, bool skin = false) {
    gfx::KernelGraph g = gfx::BuildVertexProgram([=](KernelContext& k) {
        const auto animated = vat ? VatVertex(k) : std::pair<Expr, Expr>{};
        const Skinned3 skinned = skin ? SkinVertex(k) : Skinned3{};
        Expr pos = vat ? animated.first : skin ? skinned.pos : Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
        if (hull) { pos = pos + Combine(k.Attribute(3), k.Attribute(4), k.Attribute(5), 0.0f) * k.Instance(76); } // toon outline: pushed out along the normal
        const Expr world = ModelMul(k, instanced, pos);
        Expr clip = MulMat(k, 16, world);
        clip = Combine(clip.x(), -clip.y(), clip.z(), clip.w());
        const Expr normal = ModelMul(k, instanced, vat ? animated.second : skin ? skinned.normal : Combine(k.Attribute(3), k.Attribute(4), k.Attribute(5), 0.0f));
        const Expr tangent = ModelMul(k, instanced, skin ? skinned.tangent : Combine(k.Attribute(6), k.Attribute(7), k.Attribute(8), 0.0f));
        const Expr shadow = MulMat(k, 32, world + Normalize3(normal) * k.Instance(63)); // normal offset: no acne on curved surfaces
        const Expr lm = k.Attribute(16); // the lightmap UV, unorm16 x2 (into uv's zw)
        const Expr lmu = gfx::ToFloat(gfx::IAnd(lm, gfx::Bits(0xFFFFu))) * (1.0f / 65535.0f), lmv = gfx::ToFloat(gfx::IShr(lm, gfx::Bits(16u))) * (1.0f / 65535.0f);
        std::vector<Expr> v = {world, normal, Combine(tangent.x(), tangent.y(), tangent.z(), k.Attribute(9)), Combine(k.Attribute(10), k.Attribute(11), lmu, lmv),
                               Attr4(k, 12), shadow, Inst4(k, 48), Inst4(k, 52), Inst4(k, 56), Inst4(k, 60)};
        if (extended) { v.insert(v.end(), {Inst4(k, 64), Inst4(k, 68), Inst4(k, 72), Inst4(k, 76)}); } // the PBR extension values
        return gfx::VertexOutput{clip, v};
    }, extended ? kVaryingsExtended : kVaryings);
    g.flatFrom = 6; // varyings 6.. are the draw record's material values: flat, not interpolated (report F5)
    return g;
}
const gfx::KernelGraph& LitVertex(bool extended = false, bool instanced = false, bool vat = false, bool hull = false, bool skin = false) {
    if (skin) {
        static const gfx::KernelGraph s[2] = {BuildLitVertex(false, false, false, false, true), BuildLitVertex(true, false, false, false, true)};
        return s[extended ? 1 : 0];
    }
    static const gfx::KernelGraph g[8] = {BuildLitVertex(false, false), BuildLitVertex(true, false), BuildLitVertex(false, true), BuildLitVertex(true, true),
                                          BuildLitVertex(false, true, true), BuildLitVertex(true, true, true), BuildLitVertex(false, false, false, true),
                                          BuildLitVertex(false, true, false, true)};
    if (hull) { return g[6 + (instanced ? 1 : 0)]; }
    return g[vat ? 4 + (extended ? 1 : 0) : (extended ? 1 : 0) + (instanced ? 2 : 0)];
}

/// Shadow map pass: light-space clip position; the fragment program stores its depth.
const gfx::KernelGraph& ShadowVertex(bool instanced = false, bool vat = false, bool skin = false) {
    static const gfx::KernelGraph skinBuilt = gfx::BuildVertexProgram([](KernelContext& k) {
        const Expr clip = MulMat(k, 32, ModelMul(k, false, SkinVertex(k).pos)); // (normal / tangent unused: removed as dead code)
        return gfx::VertexOutput{clip, {clip}};
    }, 1);
    if (skin) { return skinBuilt; }
    static const gfx::KernelGraph vatBuilt = gfx::BuildVertexProgram([](KernelContext& k) {
        const Expr world = ModelMul(k, true, VatVertex(k).first);
        const Expr clip = MulMat(k, 32, world);
        return gfx::VertexOutput{clip, {clip}};
    }, 1);
    if (vat) { return vatBuilt; }
    static const gfx::KernelGraph built[2] = {
        gfx::BuildVertexProgram([](KernelContext& k) {
            const Expr world = ModelMul(k, false, Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f));
            const Expr clip = MulMat(k, 32, world);
            return gfx::VertexOutput{clip, {clip}};
        }, 1),
        gfx::BuildVertexProgram([](KernelContext& k) {
            const Expr world = ModelMul(k, true, Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f));
            const Expr clip = MulMat(k, 32, world);
            return gfx::VertexOutput{clip, {clip}};
        }, 1)};
    return built[instanced ? 1 : 0];
}
/// Shadow depth in an RGBA8 target: 24 bits as three base-255 digits (exact under unorm rounding: each channel
/// stores a whole k / 255). A quarter of the memory and write bandwidth of RGBA32F (2048^2: 16 MB, was 64 MB),
/// about float32's precision near 1. ShadowDepth decodes it.
const gfx::KernelGraph& ShadowFragment() {
    static const gfx::KernelGraph g = gfx::BuildProgram([](KernelContext& k) {
        const Expr c = k.Varying(0);
        const Expr a0 = Saturate(c.z() / c.w()) * 255.0f;
        const Expr r = Floor(a0), a1 = (a0 - r) * 255.0f;
        const Expr gg = Floor(a1), a2 = (a1 - gg) * 255.0f;
        const Expr b = Min(Floor(a2 + 0.5f), Expr(255.0f));
        return Combine(r * (1.0f / 255.0f), gg * (1.0f / 255.0f), b * (1.0f / 255.0f), 1.0f);
    }, 0);
    return g;
}
/// Spot / point light shadow tiles: the shadow vertex's clip position moved into its atlas tile (record 56 = tile
/// scale, 57-58 = tile centre in clip units), the unmoved one as varying 0; the fragment drops what falls outside the
/// tile (no viewport per tile: one shared atlas image and depth buffer).
const gfx::KernelGraph& LocalShadowVertex(bool instanced, bool vat, bool skin) {
    auto build = [](bool inst, bool v, bool sk) {
        return gfx::BuildVertexProgram([=](KernelContext& k) {
            const Expr pos = v ? VatVertex(k).first : sk ? SkinVertex(k).pos : Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
            const Expr clip = MulMat(k, 32, ModelMul(k, inst, pos));
            const Expr placed = Combine(clip.x() * k.Instance(56) + k.Instance(57) * clip.w(), clip.y() * k.Instance(56) + k.Instance(58) * clip.w(), clip.z(), clip.w());
            return gfx::VertexOutput{placed, {clip}};
        }, 1);
    };
    static const gfx::KernelGraph g[4] = {build(false, false, false), build(true, false, false), build(false, false, true), build(true, true, false)};
    return g[vat ? 3 : skin ? 2 : instanced ? 1 : 0];
}
const gfx::KernelGraph& LocalShadowFragment() {
    static const gfx::KernelGraph g = gfx::BuildProgram([](KernelContext& k) {
        const Expr c = k.Varying(0);
        const Expr a0 = Saturate(c.z() / c.w()) * 255.0f;
        const Expr r = Floor(a0), a1 = (a0 - r) * 255.0f;
        const Expr gg = Floor(a1), a2 = (a1 - gg) * 255.0f;
        const Expr b = Min(Floor(a2 + 0.5f), Expr(255.0f));
        const Expr inside = Min(1.0f - Abs(c.x() / c.w()), 1.0f - Abs(c.y() / c.w()));
        return ClipIfNegative(Min(inside, c.w()), Combine(r * (1.0f / 255.0f), gg * (1.0f / 255.0f), b * (1.0f / 255.0f), 1.0f));
    }, 0);
    return g;
}
/// Depth export (View3D::depthTarget): linear eye-space depth from the lit vertex's world position (varying 0) and
/// the view matrix's third row (uniform 0): -(row . world), metres in front of the camera.
const gfx::KernelGraph& DepthExportFragment() {
    static const gfx::KernelGraph g = [] {
        gfx::KernelGraph out;
        std::vector<std::array<float, 4>> scratch;
        KernelContext k(out, scratch);
        const Expr row = k.Uniform({0, 0, 0, 0}), w = k.Varying(0);
        const Expr z = -(row.x() * w.x() + row.y() * w.y() + row.z() * w.z() + row.w());
        out.root = Combine(z, z, z, 1.0f).id;
        return out;
    }();
    return g;
}
constexpr float kNoDepth = 65504.0f; ///< (the largest half float: no geometry)

/// Depth + motion pass (scene depth and TAA): record 0-15 = the jittered clip matrix this pass rasterises with,
/// 16-31 = this frame's unjittered one, 32-47 = last frame's (plain draws: premultiplied by the draw's world
/// matrix this / last frame; instanced: view-projections only, the instance matrices come from buffers), 62 / 79 as
/// in the lit records. Buffers - instanced: 0 instances, 1 last frame's instances; skinned: 0 joints, 1 last
/// frame's joints; VAT: 0 instances, 1 frames, 2 clip, 3 last frame's instances, 4 last frame's frames.
/// Varyings: this frame's clip, last frame's clip, the world position (linear depth for any projection).
const gfx::KernelGraph& MotionVertex(bool instanced, bool vat, bool skin) {
    auto build = [](bool inst, bool v, bool sk) {
        return gfx::BuildVertexProgram([=](KernelContext& k) {
            const Expr rest = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
            Expr now = rest, before = rest;
            if (v) { now = VatVertex(k, 1).first, before = VatVertex(k, 4).first; }
            if (sk) { now = SkinVertex(k, 0).pos, before = SkinVertex(k, 1).pos; }
            if (inst) { now = ModelMul(k, true, now, 0), before = ModelMul(k, true, before, v ? 3 : 1); }
            // the clip position computed exactly as the lit vertex does (world, then view-projection): the lit passes
            // depth-test against this pass's depth with less-or-equal, so the two must agree to the bit
            const Expr world = inst ? now : MulMat(k, 48, now); // (plain: the world matrix at 48-63)
            Expr clip = MulMat(k, 0, world);
            // (row 0 at the top, as the lit vertex) + a small push away: llvmpipe's depth for the same position differs
            // between the two programs by up to ~1e-5 even with invariant positions (2e-6 left holes in the culling test)
            // - pushed, the lit pass still passes its less-or-equal test. 1% of the remaining depth range is ~1% of the
            // distance (0.5 m at 50 m): a hidden surface that close only costs shading.
            // Plus a fixed 3e-5 of w: near the far plane the remaining range is ~1e-4, so 1% of it alone is far below the
            // ~1e-5 disagreement and the lit pass failed its test there (the far-horizon hole). Both terms are linear in
            // clip space; the few fragments the fixed term pushes past the far plane just skip the pre-pass (their
            // pixels keep "no depth": shaded without the pre-pass's help, never hidden by it).
            clip = Combine(clip.x(), -clip.y(), clip.z() + (clip.w() - clip.z()) * (0.01f * GfxScene3D::prePassPushScale) + clip.w() * (3e-5f * GfxScene3D::prePassPushScale), clip.w());
            return gfx::VertexOutput{clip, {MulMat(k, 16, now), MulMat(k, 32, before), world}};
        }, 3);
    };
    static const gfx::KernelGraph g[4] = {build(false, false, false), build(true, false, false), build(false, false, true), build(true, true, false)};
    return g[vat ? 3 : skin ? 2 : instanced ? 1 : 0];
}
/// (linear depth, screen motion this frame -> last frame in uv units (x right, y down), last frame's depth there).
const gfx::KernelGraph& MotionFragment() {
    static const gfx::KernelGraph g = [] {
        gfx::KernelGraph out;
        std::vector<std::array<float, 4>> scratch;
        KernelContext k(out, scratch);
        const Expr row = k.Uniform({0, 0, 0, 0});
        const Expr now = k.Varying(0), before = k.Varying(1), w = k.Varying(2);
        const Expr z = -(row.x() * w.x() + row.y() * w.y() + row.z() * w.z() + row.w());
        auto uv = [](Expr c) { const Expr iw = 1.0f / Max(Abs(c.w()), Expr(1e-6f)) * Select(c.w(), Expr(1.0f), Expr(-1.0f)); return Combine(c.x() * iw * 0.5f + 0.5f, 0.5f - c.y() * iw * 0.5f, 0.0f, 0.0f); };
        const Expr m = uv(before) - uv(now);
        out.root = Combine(z, m.x(), m.y(), before.w()).id; // (w: perspective clip w = linear depth)
        return out;
    }();
    return g;
}

Expr ShadowDepth(Expr texel) { return gfx::Dot3(texel, gfx::Combine(1.0f, 1.0f / 255.0f, 1.0f / 65025.0f, 0.0f)); }

/// Which material textures a pass binds, and its pipeline state: draws in a row with the same key share a pass.
/// Material texture inputs of a lit pass: base colour, metal-rough, normal, occlusion, emissive, then (extended passes)
/// the PBR extensions' maps in PbrTextureSet order. -1 = none.
constexpr int kMaterialSlots = 16; ///< 0-4 glTF maps, 5-13 PBR extension maps, 14 height (parallax), 15 lightmap
using MaterialSlots = std::array<int, kMaterialSlots>;

struct PassKey {
    TextureId textures[kMaterialSlots]{};
    bool blend = false, doubleSided = false;
    bool mask = false; ///< alpha-tested: only these programs may discard (a discard turns off early depth / hidden-surface removal)
    gfx::Topology topology = gfx::Topology::Triangles;
    bool extended = false; ///< PBR extensions: the longer vertex output and the layered fragment program
    bool instanced = false; ///< DrawInstanced: model matrices from the view's instance buffer
    std::uint64_t vat = 0;  ///< DrawVat: the clip's id (its own buffer)
    bool toon = false, hull = false; ///< toon ramp shading; toon outline (inverted hull: back faces drawn, pushed out)
    bool skin = false; ///< GPU skinning (kSkinVertexFloats vertices, the view's joint matrices in buffer 0)
    bool operator==(const PassKey& o) const noexcept {
        if (vat != o.vat || toon != o.toon || hull != o.hull || skin != o.skin) { return false; }
        for (int i = 0; i < kMaterialSlots; ++i) {
            if (!(textures[i] == o.textures[i])) { return false; }
        }
        return blend == o.blend && doubleSided == o.doubleSided && mask == o.mask && topology == o.topology && extended == o.extended && instanced == o.instanced;
    }
};

PassKey KeyOf(const Material3D& m, gfx::Topology topology = gfx::Topology::Triangles) {
    PassKey k;
    k.topology = topology;
    k.extended = m.pbr.Any() && !m.toon.enabled;
    k.toon = m.toon.enabled, k.hull = m.toon.hull;
    k.textures[0] = m.baseColorTexture, k.textures[1] = m.metallicRoughnessTexture, k.textures[2] = m.normalTexture;
    k.textures[3] = m.occlusionTexture, k.textures[4] = m.emissiveTexture;
    if (k.extended) { // the extensions' maps (slots 5..13, the PbrTextureSet order)
        const PbrTextureSet& x = m.pbrTextures;
        const TextureId ext[9] = {x.clearcoat, x.clearcoatRoughness, x.clearcoatNormal, x.sheenColor, x.sheenRoughness, x.specular, x.specularColor, x.transmission, x.thickness};
        for (int i = 0; i < 9; ++i) { k.textures[5 + i] = ext[i]; }
    }
    if (m.alpha != Material3D::Alpha::Mask && m.heightScale > 0.0f) { k.textures[14] = m.heightTexture; }
    k.textures[15] = m.lightmapTexture;
    k.blend = m.alpha == Material3D::Alpha::Blend || m.pbr.transmission > 0.0f, k.doubleSided = m.doubleSided, k.mask = m.alpha == Material3D::Alpha::Mask;
    return k;
}

struct LightUniforms {
    std::vector<std::array<float, 4>> pos, dir, colour, cone;
    std::array<float, 4> camera{}, sky{}, ground{}, shadow{};
    /// Shadow cascades (after the lights): per cascade its light view-projection rows 0-3, then (depth bias, normal
    /// offset, atlas quadrant x, y in uv). Empty: one map (record 32-47 / the shadowClip varying).
    std::vector<std::array<float, 4>> cascades;
    /// Spot / point shadows (after the cascades): per light, its tile count in `localTiles` (0, 1 or 6); per tile the
    /// light view-projection rows 0-3, then (depth bias, normal offset, tile origin u, v); plus one row (tile scale).
    std::vector<int> localTiles;
    std::vector<std::array<float, 4>> local;
};

/// The lit programs' uniform values, in the order LitFragment creates its Uniform nodes: camera, shadow, ground, sky,
/// then per light pos, dir, colour, cone. A cached program reads them from MeshPass::uniforms (same order).
std::vector<std::array<float, 4>> LitUniformValues(const LightUniforms& L) {
    std::vector<std::array<float, 4>> u{L.camera, L.shadow, L.ground, L.sky};
    for (std::size_t i = 0; i < L.pos.size(); ++i) { u.insert(u.end(), {L.pos[i], L.dir[i], L.colour[i], L.cone[i]}); }
    u.insert(u.end(), L.cascades.begin(), L.cascades.end());
    u.insert(u.end(), L.local.begin(), L.local.end());
    return u;
}

/// What a lit program's shape depends on besides its texture slots: the light count, each light's type and whether
/// it casts the sun shadow (the values themselves are uniforms).
std::string LitProgramKey(const MaterialSlots& slot, int shadowSlot, const LightUniforms& L, bool blend, bool mask, bool extended, bool toon = false) {
    std::string key = extended ? "X" : toon ? "T" : "";
    for (int s : slot) { key += char('a' + (s + 1)); }
    key += char('a' + (shadowSlot + 1));
    key += blend ? 'B' : 'O';
    key += mask ? 'M' : '-';
    for (std::size_t i = 0; i < L.pos.size(); ++i) { key += char('0' + int(L.pos[i][3])), key += L.colour[i][3] > 0.5f ? 'S' : '-'; }
    if (!L.cascades.empty()) { key += "C" + std::to_string(L.cascades.size() / 6); }
    if (L.shadow[3] > 0.0f) { key += 'P'; } // (soft sun shadows)
    for (int t : L.localTiles) { key += char('a' + t); }
    return key;
}

/// The lit fragment program for one pass (textures present in `slot`, -1 = none; shadow map in shadowSlot).
/// Ray tracing in the lit pass: buffers base (BVH nodes), base + 1 (triangles), base + 2 (per triangle: base colour, three vertex normals;
/// barycentric-interpolated); uniforms: view-projection rows 0-3, (max roughness, fovea, fovea centre x, y), (selective rate, noise shift x, y, 0).
struct RtUse { int base = -1; bool shadows = false, reflections = false; const std::vector<std::array<float, 4>>* uniforms = nullptr; };
/// Decals in the lit pass: `slot[i]` = decal i's texture input (-1: tint only); uniforms, 6 per decal: world -> box
/// rows 0-2, (unused, angle fade, roughness, 0), tint (linear, alpha), projection direction (world, unit).
struct DecalUse { std::vector<int> slot; const std::vector<std::array<float, 4>>* uniforms = nullptr; };
/// Tone mapping as the lit pass needs it: unlit colours are pre-inverted (uniform: 1 / exposure).
struct ToneUse { bool aces = true; std::array<float, 4> inverseExposure{1, 1, 1, 1}; };
/// Screen-space AO in the lit pass: texture input `slot` (half-resolution, x = ambient visibility), -1 = none.
struct AoUse { int slot = -1; };
/// Spot / point light shadows in the lit pass: the local shadow atlas's texture input, -1 = none.
struct LocalShadowUse { int slot = -1; };
/// Clustered lights in the lit pass: buffers base (lights), base + 1 (clusters); uniforms (grid x, y, slices per log
/// depth, log near) and the view matrix's third row (view depth). base -1 = none.
struct ClusterUse { int base = -1; std::array<float, 4> params{}, depthRow{}; };
/// Aerial perspective in the lit pass: the sky table's texture input (-1 = none); uniforms (towards the sun xyz,
/// distance scale), (sun direction on the ground plane x, z), (extinction per metre rgb).
struct AtmosphereUse { int slot = -1; std::array<std::array<float, 4>, 3> uniforms{}; };
/// Image-based lighting in the lit pass (View3D::Environment): the reflection atlas inputs (-1 = none; next = the sky
/// fading in), uniforms: 9 irradiance coefficients, (cos, sin of the rotation, levels, intensity), (blend, 0, 0, 0).
struct EnvironmentUse {
    int atlasSlot = -1, nextSlot = -1;
    std::array<std::array<float, 4>, 11> uniforms{};
};
constexpr float kEnvAtlasWidth = 256.0f; // (BakeEnvironment's level 0)
/// Local reflection probes in the lit pass (View3D::probes): one atlas input each (-1 = that probe not in this pass),
/// 3 uniforms each: (box min, blend), (box max, levels), (capture position, intensity).
struct ProbeUse { std::vector<int> slots; const std::vector<std::array<float, 4>>* uniforms = nullptr; };
constexpr std::size_t kMaxProbes = 4;

/// The equirect uv of world direction `d` (unit) for a sky turned by (cos, sin) about +Y (Environment.hpp's mapping).
Expr EnvironmentUv(Expr d, Expr c, Expr s) {
    const Expr x = d.x() * c - d.z() * s, z = d.x() * s + d.z() * c;
    const Expr u = Atan2(x, -z) * (1.0f / 6.2831853f) + 0.5f;
    const Expr v = Atan2(Sqrt(Max(x * x + z * z, Expr(0.0f))), d.y()) * (1.0f / 3.14159265f);
    return Combine(u, v, 0.0f, 0.0f);
}

/// Prefiltered radiance from a reflection atlas at uv and roughness: the two nearest levels, blended.
Expr EnvironmentAtlas(KernelContext& k, int slot, Expr uv, Expr roughness, Expr levels) {
    const Expr lod = Clamp(roughness, Expr(0.0f), Expr(1.0f)) * (levels - 1.0f);
    const Expr i0 = Floor(lod), i1 = Min(i0 + 1.0f, levels - 1.0f), t = lod - i0;
    const Expr total = 1.0f - Exp(levels * -0.6931472f); // 1 - 2^-levels: the atlas height in level-0 widths / 2
    auto level = [&](Expr i) {
        const Expr scale = Exp(i * -0.6931472f); // 2^-i
        const Expr wpx = scale * kEnvAtlasWidth, hpx = wpx * 0.5f;
        const Expr u = Clamp(uv.x(), 0.5f / wpx, 1.0f - 0.5f / wpx), v = Clamp(uv.y(), 0.5f / hpx, 1.0f - 0.5f / hpx);
        const Expr top = (1.0f - scale) / total, height = scale * 0.5f / total;
        return k.SampleUV(slot, Combine(u * scale, top + v * height, 0.0f, 0.0f));
    };
    return Mix(level(i0), level(i1), t);
}
/// Screen-space reflections in the lit pass: texture inputs (scene depth + motion, last frame's scene colour), -1 =
/// none; uniforms: view-projection rows 0-3, (max distance, max roughness, thickness, steps).
struct SsrUse { int depthSlot = -1, historySlot = -1, steps = 24; std::array<std::array<float, 4>, 5> uniforms{}; bool present = false; }; ///< present: its uniforms are in the list (read or not)
/// Contact shadows: the scene depth (pre-pass: view depth in .x), view-projection rows, (length, thickness, steps).
struct ContactUse { int depthSlot = -1; std::array<std::array<float, 4>, 5> uniforms{}; };
/// Radiance sweeping (View3D::RadianceVolume): the ambient-cube image's input slot, the grid (constants in the program).
struct RadianceUse { int slot = -1; gfx::lib::RadianceGrid grid; float intensity = 1.0f; };
/// Order-independent transparency: the per-pixel counters and layer buffers (pass buffer indices) and K.
struct OitUse { int counters = -1, layers = -1, k = 4; bool interlock = false; };
constexpr std::size_t kMaxDecals = 16, kMaxDecalTextures = 4, kDecalUniforms = 6;

Expr LitFragment(KernelContext& k, const MaterialSlots& slot, int shadowSlot, const LightUniforms& L, bool blend, bool mask, bool extended, bool toon,
                 int fogBuffer = -1, const std::vector<std::array<float, 4>>* fogUniforms = nullptr, const RtUse& rt = {}, const DecalUse& decals = {},
                 const ToneUse& tone = {}, const AoUse& ao = {}, const LocalShadowUse& localShadow = {}, const ClusterUse& cluster = {}, const AtmosphereUse& atmosphere = {}, const SsrUse& ssr = {}, const EnvironmentUse& env = {}, const ProbeUse& probes = {}, const ContactUse& contact = {}, const RadianceUse& radiance = {}, const OitUse& oit = {}) {
    // Every uniform first, in LitUniformValues order (a cached program is fed by index); the fog's after them.
    std::vector<Expr> U;
    for (const auto& v : LitUniformValues(L)) { U.push_back(k.Uniform(v)); }
    std::array<Expr, 6> fogU{};
    if (fogBuffer >= 0 && fogUniforms) { for (int i = 0; i < 6; ++i) { fogU[std::size_t(i)] = k.Uniform((*fogUniforms)[std::size_t(i)]); } }
    std::array<Expr, 6> rtU{};
    if (rt.base >= 0 && rt.uniforms) { for (int i = 0; i < 6; ++i) { rtU[std::size_t(i)] = k.Uniform((*rt.uniforms)[std::size_t(i)]); } }
    const Expr uInvExposure = k.Uniform(tone.inverseExposure); // (after the ray tracing's, before the decals')
    const Expr uCluster = cluster.base >= 0 ? k.Uniform(cluster.params) : Expr(0.0f), uDepthRow = cluster.base >= 0 ? k.Uniform(cluster.depthRow) : Expr(0.0f);
    std::array<Expr, 3> atmosphereU{};
    if (atmosphere.slot >= 0) { for (int i = 0; i < 3; ++i) { atmosphereU[std::size_t(i)] = k.Uniform(atmosphere.uniforms[std::size_t(i)]); } }
    std::array<Expr, 5> ssrU{};
    if (ssr.depthSlot >= 0 || ssr.present) { for (int i = 0; i < 5; ++i) { ssrU[std::size_t(i)] = k.Uniform(ssr.uniforms[std::size_t(i)]); } } // (present: keeps the later uniforms' indices in toon / hull passes)
    std::array<Expr, 11> envU{};
    if (env.atlasSlot >= 0) { for (int i = 0; i < 11; ++i) { envU[std::size_t(i)] = k.Uniform(env.uniforms[std::size_t(i)]); } }
    std::vector<Expr> probeU;
    if (probes.uniforms) { for (std::size_t i = 0; i < probes.slots.size() * 3; ++i) { probeU.push_back(k.Uniform((*probes.uniforms)[i])); } }
    std::vector<Expr> decalU; // (the order LitUniformValues + fog + rt + 1 / exposure + clusters + atmosphere + reflections + environment + probes + decals)
    if (decals.uniforms) { for (std::size_t i = 0; i < decals.slot.size() * kDecalUniforms; ++i) { decalU.push_back(k.Uniform((*decals.uniforms)[i])); } }
    std::array<Expr, 5> contactU{}; // (last of all: only the opaque passes, the same ones that read the decals')
    if (contact.depthSlot >= 0) { for (int i = 0; i < 5; ++i) { contactU[std::size_t(i)] = k.Uniform(contact.uniforms[std::size_t(i)]); } }
    const Expr uCamera = U[0], uShadow = U[1], uGround = U[2], uSky = U[3];
    const Expr world = k.Varying(0), tangentIn = k.Varying(2), uv = k.Varying(3), vcolour = k.Varying(4), shadowClip = k.Varying(5);
    const Expr baseFactor = k.Varying(6), material = k.Varying(7), emissiveIn = k.Varying(8), extra = k.Varying(9);
    Expr surfaceUv = uv;
    if (slot[14] >= 0) { // parallax occlusion mapping: walk down the view ray in 16 layers to where it meets the height map
        const Expr n0 = Normalize3(k.Varying(1));
        const Expr t0 = Normalize3(tangentIn - n0 * Dot3(n0, tangentIn));
        const Expr b0 = Cross3(n0, t0) * tangentIn.w();
        const Expr toEye = Normalize3(uCamera - world);
        const Expr vz = Max(Dot3(toEye, n0), Expr(0.08f)); // (grazing views: capped, else the layers spread too far)
        const Expr depth = -extra.y(); // (the record's parallax depth, in texture repeats)
        // the tangent runs along +u and the bitangent along +v (dP/du, dP/dv: FinishMesh, MikkTSpace); deeper layers
        // lie away from the eye
        const Expr stepU = -Dot3(toEye, t0) / vz * depth, stepV = -Dot3(toEye, b0) / vz * depth;
        constexpr int kLayers = 16;
        Expr found = Expr(0.0f), hitU = uv.x(), hitV = uv.y();
        Expr prevGap = Expr(0.0f); // (layer depth - map depth at the previous layer: negative = still above)
        for (int i = 1; i <= kLayers; ++i) {
            const float layer = float(i) / float(kLayers);
            const Expr u = uv.x() + stepU * layer, vv = uv.y() + stepV * layer;
            const Expr below = 1.0f - k.SampleUV(slot[14], Fract(Combine(u, vv, 0.0f, 0.0f))).x();
            const Expr gap = layer - below;
            // the first layer under the map: interpolate between it and the layer before (the secant)
            const Expr f = Saturate(prevGap / Min(prevGap - gap, Expr(-1e-5f)));
            const float prevLayer = float(i - 1) / float(kLayers);
            const Expr at = prevLayer + f * (1.0f / float(kLayers));
            const Expr take = (1.0f - found) * Less(Expr(0.0f), gap + 1e-6f);
            hitU = Mix(hitU, uv.x() + stepU * at, take), hitV = Mix(hitV, uv.y() + stepV * at, take);
            found = Max(found, take);
            prevGap = gap;
        }
        hitU = Mix(uv.x() + stepU, hitU, found), hitV = Mix(uv.y() + stepV, hitV, found); // (never met: the deepest layer)
        surfaceUv = Combine(hitU, hitV, uv.z(), uv.w());
    }
    const Expr wrapped = Fract(surfaceUv); // glTF textures repeat
    auto tex = [&](int i) { return k.SampleUV(slot[std::size_t(i)], wrapped); };
    Expr base = baseFactor * vcolour;
    if (slot[0] >= 0) { base = base * tex(0); }
    // Decals: the world position in each decal's box; inside it, the picture replaces the base colour by its alpha,
    // faded on surfaces turned from the projection and towards the box's z ends.
    Expr decalCover = Expr(0.0f), decalRough = Expr(0.0f);
    if (!decals.slot.empty()) {
        const Expr w1 = Combine(world.x(), world.y(), world.z(), 1.0f), geo = Normalize3(k.Varying(1));
        for (std::size_t i = 0; i < decals.slot.size(); ++i) {
            const Expr* u = &decalU[i * kDecalUniforms];
            const Expr p = Combine(Dot4(u[0], w1), Dot4(u[1], w1), Dot4(u[2], w1), 0.0f);
            const Expr inside = Less(Abs(p.x()), Expr(0.5f)) * Less(Abs(p.y()), Expr(0.5f)) * Less(Abs(p.z()), Expr(0.5f));
            const Expr z2 = p.z() * p.z() * 4.0f, ends = Saturate(1.0f - z2 * z2);
            const Expr feather = Saturate((0.5f - Max(Abs(p.x()), Abs(p.y()))) * 20.0f); // (a soft 5% rim: tint-only decals)
            const Expr facing = Dot3(geo, -u[5]); // (the surface faces back along the projection)
            const Expr angle = Saturate((facing - u[3].y()) / Max(1.0f - u[3].y(), Expr(1e-3f)));
            Expr picture = u[4];
            if (decals.slot[i] >= 0) { picture = picture * k.SampleUV(decals.slot[i], Combine(p.x() + 0.5f, 0.5f - p.y(), 0.0f, 0.0f)); }
            const Expr a = Saturate(picture.w() * inside * ends * angle * feather);
            base = Combine(Mix(base.x(), picture.x(), a), Mix(base.y(), picture.y(), a), Mix(base.z(), picture.z(), a), base.w());
            const Expr ra = a * (1.0f - Less(u[3].z(), Expr(0.0f))); // roughness only where the decal sets one
            decalRough = Mix(decalRough, u[3].z(), ra), decalCover = Max(decalCover, ra);
        }
    }
    // Unlit: the colour as given on screen, so pre-inverted through the tone map that follows the passes.
    // (uInvExposure: 1 / exposure, the display peak, 1 / peak - the tone map is peak * ACES(x / peak))
    const Expr ib = base * uInvExposure.z(), ip = uInvExposure.x() * uInvExposure.y();
    // (alpha as given: an unlit blended material is see-through too; opaque passes set alpha to 1 later anyway)
    const Expr unlitColour = tone.aces ? Combine(AcesInverse(ib.x()) * ip, AcesInverse(ib.y()) * ip, AcesInverse(ib.z()) * ip, base.w())
                                       : Combine(base.x(), base.y(), base.z(), base.w());
    Expr metallic = material.x(), roughness = material.y();
    if (slot[1] >= 0) {
        const Expr mr = tex(1);
        roughness = roughness * mr.y(), metallic = metallic * mr.z();
    }
    if (!decals.slot.empty()) { roughness = Mix(roughness, decalRough, decalCover); }
    roughness = Clamp(roughness, Expr(0.045f), Expr(1.0f));
    Expr n = Normalize3(k.Varying(1));
    if (slot[2] >= 0) {
        const Expr t = Normalize3(tangentIn - n * Dot3(n, tangentIn));
        const Expr b = Cross3(n, t) * tangentIn.w();
        Expr m = tex(2) * 2.0f - 1.0f;
        m = Combine(m.x() * material.z(), m.y() * material.z(), m.z(), 0.0f);
        n = Normalize3(t * m.x() + b * m.y() + n * m.z());
    }
    const Expr camera = uCamera;
    const Expr v = Normalize3(camera - world);
    const Expr nv = Max(Dot3(n, v), Expr(1e-4f));
    // PBR extensions (extended passes): x0 = clearcoat, clearcoat roughness, sheen roughness, transmission;
    // x1 = sheen colour, specular; x2 = dielectric F0 (ior, specular colour), diffuse transmission; x3 = volume tint.
    Expr x0 = extended ? k.Varying(10) : Expr(0.0f), x1 = extended ? k.Varying(11) : Expr(0.0f);
    Expr x2 = extended ? k.Varying(12) : Expr(0.0f), x3 = extended ? k.Varying(13) : Expr(1.0f);
    Expr gn = Normalize3(k.Varying(1)); // the clearcoat's normal: the geometric one, or its own normal map
    if (extended) { // the extensions' maps scale their factors (glTF channels)
        const Expr one = Expr(1.0f);
        const Expr cc = slot[5] >= 0 ? tex(5).x() : one, ccr = slot[6] >= 0 ? tex(6).y() : one;
        const Expr sr = slot[9] >= 0 ? tex(9).w() : one, tr = slot[12] >= 0 ? tex(12).x() : one;
        x0 = Combine(x0.x() * cc, x0.y() * ccr, x0.z() * sr, x0.w() * tr);
        const Expr sc = slot[8] >= 0 ? tex(8) : Expr(1.0f), sp = slot[10] >= 0 ? tex(10).w() : one;
        x1 = Combine(x1.x() * sc.x(), x1.y() * sc.y(), x1.z() * sc.z(), x1.w() * sp);
        if (slot[11] >= 0) { const Expr c = tex(11); x2 = Combine(Min(x2.x() * c.x(), one), Min(x2.y() * c.y(), one), Min(x2.z() * c.z(), one), x2.w()); }
        if (slot[13] >= 0) { const Expr t = tex(13).y(); x3 = Combine(Pow(x3.x(), t), Pow(x3.y(), t), Pow(x3.z(), t), 1.0f); } // tint = colour^(thickness / distance)
        if (slot[7] >= 0) {
            const Expr t = Normalize3(tangentIn - gn * Dot3(gn, tangentIn));
            const Expr b = Cross3(gn, t) * tangentIn.w();
            const Expr m = tex(7) * 2.0f - 1.0f;
            gn = Normalize3(t * m.x() + b * m.y() + gn * m.z());
        }
    }
    // Toon (record 64..76): t0 = shade tint, border; t1 = rim colour, power; t2 = terminator colour, blur.
    const Expr t0 = toon ? k.Varying(10) : Expr(0.0f), t1 = toon ? k.Varying(11) : Expr(0.0f), t2 = toon ? k.Varying(12) : Expr(0.0f);
    const Expr transmission = extended ? x0.w() * (1.0f - metallic) : Expr(0.0f);
    const Expr diffuseTransmission = extended ? x2.w() * (1.0f - metallic) : Expr(0.0f);
    const Expr albedo = base * (1.0f - metallic) * (1.0f - transmission);
    const Expr f0 = extended ? Mix(Combine(x2.x(), x2.y(), x2.z(), 0.0f), base, metallic) : Mix(Expr(0.04f), base, metallic);
    const Expr f90 = extended ? Mix(x1.w(), Expr(1.0f), metallic) : Expr(1.0f); // KHR_materials_specular: the dielectric lobe's weight
    // Clearcoat (geometric normal, F0 0.04) and sheen (Charlie distribution, Neubelt visibility)
    const Expr ccRough = extended ? Clamp(x0.y(), Expr(0.045f), Expr(1.0f)) : Expr(1.0f), cca2 = ccRough * ccRough * ccRough * ccRough;
    const Expr gnv = Max(Dot3(gn, v), Expr(1e-4f));
    const Expr ccFresnelV = extended ? x0.x() * (0.04f + 0.96f * Pow(1.0f - gnv, Expr(5.0f))) : Expr(0.0f);
    const Expr sheenAlpha = extended ? Max(x0.z() * x0.z(), Expr(0.007f)) : Expr(1.0f);
    const Expr sheenColour = extended ? Combine(x1.x(), x1.y(), x1.z(), 0.0f) : Expr(0.0f);
    const Expr sheenScale = extended ? 1.0f - Max(Max(x1.x(), x1.y()), x1.z()) * 0.157f : Expr(1.0f); // ~ 1 - max(sheen) * E(sheen)
    const Expr a = roughness * roughness, a2 = a * a;
    const Expr kk = (roughness + 1.0f) * (roughness + 1.0f) / 8.0f;
    // Sun shadow: 3x3 PCF on the depth stored by the shadow pass.
    Expr shadow = Expr(1.0f), mapUnsure = Expr(1.0f); // (unsure: rays decide - no map, an edge, or outside it)
    if (shadowSlot >= 0) {
        Expr p = shadowClip / shadowClip.w();
        Expr tile = Expr(0.0f), cascadeBias = uShadow.z(), softScale = uShadow.w(); // (softScale: shadow uv per depth unit of blocker distance)
        float tileScale = 1.0f;
        const std::size_t cascades = L.cascades.size() / 6;
        if (cascades > 0) { // the first cascade that holds this point (nearest first: the sharpest one that covers it)
            const std::size_t base = 4 + 4 * L.pos.size();
            const Expr gn0 = Normalize3(k.Varying(1));
            for (std::size_t c = cascades; c-- > 0;) {
                const Expr* m = &U[base + c * 6];
                const Expr wp = Combine(world.x(), world.y(), world.z(), 1.0f) + gn0 * m[4].y();
                const Expr clip = Combine(Dot4(m[0], wp), Dot4(m[1], wp), Dot4(m[2], wp), Dot4(m[3], wp));
                const Expr pc = clip / clip.w();
                const Expr holds = Less(Abs(pc.x()), Expr(0.97f)) * Less(Abs(pc.y()), Expr(0.97f)) * Less(pc.z(), Expr(1.0f));
                const bool last = c + 1 == cascades;
                p = last ? pc : Select(holds - 0.5f, pc, p);
                tile = last ? Combine(m[4].z(), m[4].w(), 0.0f, 0.0f) : Select(holds - 0.5f, Combine(m[4].z(), m[4].w(), 0.0f, 0.0f), tile);
                cascadeBias = last ? m[4].x() : Select(holds - 0.5f, m[4].x(), cascadeBias);
                softScale = last ? m[5].x() : Select(holds - 0.5f, m[5].x(), softScale);
            }
            tileScale = 0.5f;
        }
        const Expr suv = Combine(p.x() * 0.5f + 0.5f, p.y() * 0.5f + 0.5f, 0.0f, 0.0f) * tileScale + tile;
        const Expr texel = uShadow.y(), bias = cascadeBias;
        Expr lit = Expr(0.0f);
        float taps = 9.0f;
        if (L.shadow[3] > 0.0f) { // PCSS: the blockers' average depth sets the filter's width (wider farther from them)
            const Expr receiver = p.z() - bias;
            const Expr search = texel * 6.0f;
            Expr blockerSum = Expr(0.0f), blockers = Expr(0.0f);
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    const Expr stored = ShadowDepth(k.SampleNearest(shadowSlot, suv + Combine(search * float(x), search * float(y), 0.0f, 0.0f)));
                    const Expr blocks = Less(stored, receiver);
                    blockerSum = blockerSum + stored * blocks, blockers = blockers + blocks;
                }
            }
            const Expr blocker = blockerSum / Max(blockers, Expr(1.0f));
            const Expr width = Clamp((receiver - blocker) * softScale, texel, texel * 32.0f) * (1.0f / 1.5f);
            // the 4x4 grid turned by a per-pixel angle (interleaved gradient noise): wide kernels show noise, which
            // TAA averages away, instead of bands
            const Expr px = k.Pixel();
            const Expr angle = Fract(52.9829189f * Fract(px.x() * 0.06711056f + px.y() * 0.00583715f)) * 6.2831853f;
            const Expr ca = Cos(angle) * width, sa = Sin(angle) * width;
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    const float ox = float(x) - 1.5f, oy = float(y) - 1.5f;
                    const Expr stored = ShadowDepth(k.SampleNearest(shadowSlot, suv + Combine(ca * ox - sa * oy, sa * ox + ca * oy, 0.0f, 0.0f)));
                    lit = lit + Select(stored - receiver, Expr(1.0f), Expr(0.0f));
                }
            }
            lit = Select(blockers - 0.5f, lit, Expr(16.0f)); // (no blocker nearby: fully lit, no filter needed)
            taps = 16.0f;
        } else {
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    const Expr stored = ShadowDepth(k.SampleNearest(shadowSlot, suv + Combine(texel * float(x), texel * float(y), 0.0f, 0.0f)));
                    lit = lit + Select(stored - (p.z() - bias), Expr(1.0f), Expr(0.0f)); // stored > depth - bias: lit
                }
            }
        }
        const Expr inside = Less(Abs(p.x()), Expr(1.0f)) * Less(Abs(p.y()), Expr(1.0f)) * Less(p.z(), Expr(1.0f));
        shadow = Mix(Expr(1.0f), lit / taps, inside);
        mapUnsure = Max(1.0f - inside, Less(Expr(0.5f), lit) * Less(lit, Expr(taps - 0.5f)));
    }
    if (contact.depthSlot >= 0) { // contact shadows: march a short ray towards the sun through the scene depth
        std::size_t sun = L.pos.size();
        for (std::size_t i = 0; i < L.pos.size(); ++i) { if (L.pos[i][3] < 0.5f && L.colour[i][3] > 0.5f) { sun = i; break; } }
        if (sun < L.pos.size()) {
            const Expr toSun = -U[5 + 4 * sun];
            const Expr gn = Normalize3(k.Varying(1));
            const Expr start = world + gn * 0.02f;
            const Expr origin = k.Pixel();
            const Expr length = contactU[4].x(), thickness = contactU[4].y();
            const std::uint32_t steps = std::uint32_t(std::max(contact.uniforms[4][2], 1.0f));
            const float inv = 1.0f / float(steps);
            const Expr facing = Less(Expr(0.0f), Dot3(gn, toSun)); // (facing away: the lighting is dark there anyway)
            const Expr hit = k.LoopWhile(steps, Expr(0.0f), [&](Expr i, Expr) {
                const Expr d = (i + 1.0f) * inv * length;
                const Expr p = start + toSun * d;
                const Expr hp = Combine(p.x(), p.y(), p.z(), Expr(1.0f));
                const Expr w = Dot4(contactU[3], hp);
                const Expr iw = 1.0f / Max(w, Expr(1e-4f));
                const Expr u = Dot4(contactU[0], hp) * iw * 0.5f + 0.5f, vv = 0.5f - Dot4(contactU[1], hp) * iw * 0.5f;
                const Expr onScreen = Less(Expr(0.0f), w) * Less(Expr(0.0f), u) * Less(u, Expr(1.0f)) * Less(Expr(0.0f), vv) * Less(vv, Expr(1.0f));
                const Expr scene = k.SampleNearest(contact.depthSlot, Combine(u, vv, 0.0f, 0.0f)).x();
                const Expr behind = w - scene;
                const Expr du = (u - origin.x() / origin.z()) * origin.z(), dv = (vv - origin.y() / origin.w()) * origin.w();
                const Expr away = Less(Expr(2.0f), du * du + dv * dv); // (the first pixel or so: the surface itself)
                const Expr found = onScreen * away * Less(w * 0.002f, behind) * Less(behind, thickness);
                const Expr keep = Less(i + 1.0f, Expr(float(steps))) * (1.0f - found) * onScreen * facing;
                return std::pair{found, keep - 0.5f};
            });
            shadow = shadow * (1.0f - hit.x());
        }
    }
    Expr colour = Expr(0.0f);
    for (std::size_t i = 0; i < L.pos.size(); ++i) {
        const Expr lp = U[4 + 4 * i], ld = U[5 + 4 * i], lc = U[6 + 4 * i], cone = U[7 + 4 * i];
        Expr l, attenuation;
        if (L.pos[i][3] < 0.5f) { // directional
            l = -ld;
            attenuation = L.colour[i][3] > 0.5f ? shadow : Expr(1.0f);
            if (rt.base >= 0 && rt.shadows && L.colour[i][3] > 0.5f) { // a ray to the sun instead of the shadow map
                const Expr facing = Dot3(n, l);
                const Expr wanted = Less(Expr(0.0f), facing) * mapUnsure; // (facing away, or the map is sure: no ray)
                const Expr origin = Select(wanted - 0.5f, world + n * 0.01f + l * 0.01f, gfx::Combine(1e9f, 1e9f, 1e9f, 0.0f));
                const Expr hit = gfx::RtTrace(k, rt.base, rt.base + 1, origin, l, 1000.0f, true, 1024);
                attenuation = Select(wanted - 0.5f, Select(hit.y() + 0.5f, Expr(0.0f), Expr(1.0f)), Select(facing, shadow, Expr(1.0f)));
            }
        } else {
            const Expr d = lp - world;
            const Expr dist = Sqrt(Max(Dot3(d, d), Expr(1e-8f)));
            l = d / dist;
            const Expr r = dist / Max(ld.w(), Expr(1e-4f));
            Expr window = Saturate(1.0f - r * r * r * r);
            attenuation = window * window / (dist * dist + 1.0f);
            if (L.pos[i][3] > 1.5f) { // spot: smoothstep between the cone angles
                const Expr t = Saturate((Dot3(-l, ld) - cone.y()) / Max(cone.x() - cone.y(), Expr(1e-4f)));
                attenuation = attenuation * t * t * (3.0f - 2.0f * t);
            }
            const int tiles = i < L.localTiles.size() ? L.localTiles[i] : 0;
            if (tiles > 0 && localShadow.slot >= 0) { // its shadow tile (point: the cube face the point lies on), 3x3 PCF
                std::size_t first = 4 + 4 * L.pos.size() + L.cascades.size();
                for (std::size_t j = 0; j < i; ++j) { first += std::size_t(L.localTiles[j]) * 5; }
                std::size_t totalTiles = 0;
                for (int t : L.localTiles) { totalTiles += std::size_t(t); }
                const Expr scale = U[4 + 4 * L.pos.size() + L.cascades.size() + totalTiles * 5]; // (tile scale, atlas texel)
                std::array<Expr, 5> m;
                for (int r = 0; r < 5; ++r) { m[std::size_t(r)] = U[first + std::size_t(r)]; }
                if (tiles == 6) {
                    const Expr v = world - lp;
                    const Expr ax = Abs(v.x()), ay = Abs(v.y()), az = Abs(v.z());
                    const Expr isX = Less(ay, ax + 1e-6f) * Less(az, ax + 1e-6f), isY = (1.0f - isX) * Less(az, ay + 1e-6f);
                    const Expr face = Select(isX - 0.5f, Select(v.x(), Expr(0.0f), Expr(1.0f)),
                                             Select(isY - 0.5f, Select(v.y(), Expr(2.0f), Expr(3.0f)), Select(v.z(), Expr(4.0f), Expr(5.0f))));
                    for (int r = 0; r < 5; ++r) {
                        Expr row = U[first + 25 + std::size_t(r)];
                        for (int fIdx = 4; fIdx >= 0; --fIdx) { row = Select(Less(Abs(face - float(fIdx)), Expr(0.5f)) - 0.5f, U[first + std::size_t(fIdx * 5 + r)], row); }
                        m[std::size_t(r)] = row;
                    }
                }
                const Expr wp = Combine(world.x(), world.y(), world.z(), 1.0f) + Normalize3(k.Varying(1)) * m[4].y();
                const Expr clip = Combine(Dot4(m[0], wp), Dot4(m[1], wp), Dot4(m[2], wp), Dot4(m[3], wp));
                const Expr pc = clip / Max(clip.w(), Expr(1e-6f));
                const Expr suv = Combine(pc.x() * 0.5f + 0.5f, pc.y() * 0.5f + 0.5f, 0.0f, 0.0f) * scale.x() + Combine(m[4].z(), m[4].w(), 0.0f, 0.0f);
                Expr litTaps = Expr(0.0f);
                for (int y = -1; y <= 1; ++y) {
                    for (int x = -1; x <= 1; ++x) {
                        const Expr stored = ShadowDepth(k.SampleNearest(localShadow.slot, suv + Combine(scale.y() * float(x), scale.y() * float(y), 0.0f, 0.0f)));
                        litTaps = litTaps + Select(stored - (pc.z() - m[4].x()), Expr(1.0f), Expr(0.0f));
                    }
                }
                const Expr inside = Less(Expr(0.0f), clip.w()) * Less(pc.z(), Expr(1.0f));
                attenuation = attenuation * Mix(Expr(1.0f), litTaps / 9.0f, inside);
            }
        }
        if (toon) { // ramp on half-Lambert (the cast shadow pulls it into shade, never to black) + the warm terminator band
            const bool directional = L.pos[i][3] < 0.5f;
            const Expr ndl = Dot3(n, l);
            const Expr ramp = directional ? (ndl * 0.5f + 0.5f) * attenuation : ndl * 0.5f + 0.5f;
            const Expr t = Saturate((ramp - (t0.w() - t2.w() * 0.5f)) / Max(t2.w(), Expr(1e-3f)));
            const Expr shade = Mix(Combine(t0.x(), t0.y(), t0.z(), Expr(1.0f)), Expr(1.0f), t);
            const Expr band = Saturate(1.0f - Abs(ndl) * 4.0f);
            colour = colour + (albedo * shade + Combine(t2.x(), t2.y(), t2.z(), Expr(0.0f)) * band) * lc * (directional ? Expr(1.0f) : attenuation);
            continue;
        }
        const Expr nl = Max(Dot3(n, l), Expr(0.0f));
        const Expr h = Normalize3(l + v);
        const Expr nh = Max(Dot3(n, h), Expr(0.0f)), vh = Max(Dot3(v, h), Expr(0.0f));
        const Expr denom = nh * nh * (a2 - 1.0f) + 1.0f;
        const Expr dterm = a2 / (3.14159265f * denom * denom);
        const Expr vis = 1.0f / ((nl * (1.0f - kk) + kk) * (nv * (1.0f - kk) + kk) * 4.0f);
        const Expr fresnel = f0 + (f90 - f0) * Pow(1.0f - vh, Expr(5.0f));
        const Expr specular = dterm * vis * fresnel;
        if (extended) {
            const Expr gnl = Max(Dot3(gn, l), Expr(0.0f)), gnh = Max(Dot3(gn, h), Expr(0.0f));
            const Expr ccd = gnh * gnh * (cca2 - 1.0f) + 1.0f;
            const Expr kc = (ccRough + 1.0f) * (ccRough + 1.0f) / 8.0f;
            const Expr ccVis = 1.0f / ((gnl * (1.0f - kc) + kc) * (gnv * (1.0f - kc) + kc) * 4.0f);
            const Expr ccSpec = cca2 / (3.14159265f * ccd * ccd) * ccVis * (0.04f + 0.96f * Pow(1.0f - vh, Expr(5.0f)));
            const Expr sinH = Sqrt(Max(1.0f - nh * nh, Expr(0.0f)));
            const Expr sheenD = (2.0f + 1.0f / sheenAlpha) * Pow(sinH, 1.0f / sheenAlpha) / (2.0f * 3.14159265f);
            const Expr sheenV = 1.0f / Max(4.0f * (nl + nv - nl * nv), Expr(1e-4f));
            const Expr diffuseT = (1.0f - fresnel) * albedo / 3.14159265f;
            const Expr back = diffuseTransmission * albedo / 3.14159265f * Max(Dot3(-n, l), Expr(0.0f)); // thin translucency
            const Expr layered = ((diffuseT * (1.0f - diffuseTransmission) + specular) * nl * sheenScale + sheenColour * sheenD * sheenV * nl + back) * (1.0f - ccFresnelV) +
                                 ccSpec * x0.x() * gnl;
            colour = colour + layered * lc * attenuation * 3.14159265f;
            continue;
        }
        const Expr diffuse = (1.0f - fresnel) * albedo / 3.14159265f;
        colour = colour + (diffuse + specular) * lc * nl * attenuation * 3.14159265f;
    }
    // Clustered lights (beyond the 8 unrolled ones): this pixel's cluster's list, GGX + Lambert, no shadows.
    if (cluster.base >= 0) {
        const Expr px = k.Pixel();
        const Expr viewDepth = Max(-(Dot3(uDepthRow, world) + uDepthRow.w()), Expr(1e-3f));
        // (uniform: grid cells per pixel)
        const Expr cx = Min(Floor(px.x() * uCluster.x()), Expr(15.0f)), cy = Min(Floor(px.y() * uCluster.y()), Expr(8.0f));
        const Expr cz = Clamp(Floor((Log(viewDepth) - uCluster.w()) * uCluster.z()), Expr(0.0f), Expr(23.0f));
        const Expr cell = gfx::ToInt((cz * 9.0f + cy) * 16.0f + cx);
        const Expr head = k.LoadWord(cluster.base + 1, gfx::IMul(cell, gfx::Bits(2u)));
        const Expr first = head.x(), count = gfx::ToFloat(k.LoadWord(cluster.base + 1, gfx::IAdd(gfx::IMul(cell, gfx::Bits(2u)), gfx::Bits(1u))).x());
        const Expr sum = k.LoopWhile(64, Expr(0.0f), [&](Expr i, Expr acc) {
            const Expr live = Less(i, count);
            const Expr index = k.LoadWord(cluster.base + 1, gfx::IAdd(first, gfx::ToInt(i))).x();
            const Expr at = gfx::IMul(index, gfx::Bits(16u));
            const Expr lp = k.Load(cluster.base, at), ld = k.Load(cluster.base, gfx::IAdd(at, gfx::Bits(4u)));
            const Expr lc = k.Load(cluster.base, gfx::IAdd(at, gfx::Bits(8u))), cone = k.Load(cluster.base, gfx::IAdd(at, gfx::Bits(12u)));
            const Expr d = Combine(lp.x(), lp.y(), lp.z(), 0.0f) - Combine(world.x(), world.y(), world.z(), 0.0f);
            const Expr dist = Sqrt(Max(Dot3(d, d), Expr(1e-8f)));
            const Expr l = d / dist;
            const Expr r = dist / Max(lp.w(), Expr(1e-4f));
            const Expr window = Saturate(1.0f - r * r * r * r);
            Expr attenuation = window * window / (dist * dist + 1.0f);
            const Expr t = Saturate((Dot3(-l, ld) - cone.y()) / Max(cone.x() - cone.y(), Expr(1e-4f)));
            attenuation = attenuation * Select(ld.w() - 1.5f, t * t * (3.0f - 2.0f * t), Expr(1.0f)); // (spots: the cone)
            const Expr nl = Max(Dot3(n, l), Expr(0.0f));
            const Expr h = Normalize3(l + v);
            const Expr nh = Max(Dot3(n, h), Expr(0.0f)), vh = Max(Dot3(v, h), Expr(0.0f));
            const Expr denom = nh * nh * (a2 - 1.0f) + 1.0f;
            const Expr fresnel = f0 + (f90 - f0) * Pow(1.0f - vh, Expr(5.0f));
            const Expr specular = a2 / (3.14159265f * denom * denom) / ((nl * (1.0f - kk) + kk) * (nv * (1.0f - kk) + kk) * 4.0f) * fresnel;
            const Expr diffuse = (1.0f - fresnel) * albedo / 3.14159265f; // (as the unrolled lights)
            const Expr contribution = (diffuse + specular) * Combine(lc.x(), lc.y(), lc.z(), 0.0f) * nl * attenuation * 3.14159265f;
            return std::pair{acc + contribution * live, Less(i + 1.0f, count) - 0.5f};
        });
        colour = colour + Combine(sum.x(), sum.y(), sum.z(), 0.0f);
    }
    // Ambient (hemisphere, or the environment's irradiance) with the analytic environment BRDF (Karis 2014).
    Expr ambient = Mix(uGround, uSky, n.y() * 0.5f + 0.5f);
    const Expr reflectDir = n * (Dot3(n, v) * 2.0f) - v;
    Expr skyReflection = ambient; // what a reflection ray that leaves the scene sees
    if (env.atlasSlot >= 0) {
        const Expr x = n.x(), y = n.y(), z = n.z();
        const Expr basis[9] = {Expr(0.282095f), y * 0.488603f, z * 0.488603f, x * 0.488603f, x * y * 1.092548f, y * z * 1.092548f,
                               (z * z * 3.0f - 1.0f) * 0.315392f, x * z * 1.092548f, (x * x - y * y) * 0.546274f};
        Expr e = envU[0] * basis[0];
        for (int i = 1; i < 9; ++i) { e = e + envU[std::size_t(i)] * basis[i]; }
        ambient = Max(e, Expr(0.0f));
        const Expr p = envU[9], uvR = EnvironmentUv(reflectDir, p.x(), p.y());
        Expr r = EnvironmentAtlas(k, env.atlasSlot, uvR, roughness, p.z());
        if (env.nextSlot >= 0) { r = Mix(r, EnvironmentAtlas(k, env.nextSlot, uvR, roughness, p.z()), envU[10].x()); }
        skyReflection = r * p.w();
    }
    if (!probes.slots.empty()) { // local probes: box-projected reflections and their light, over the global environment
        const Expr wp = Combine(world.x(), world.y(), world.z(), 0.0f);
        Expr covered = Expr(0.0f), probeAmbient = Expr(0.0f), probeReflection = Expr(0.0f);
        auto safe = [](Expr c) { return Select(Less(Abs(c), Expr(1e-5f)), Expr(1e-5f), c); };
        const Expr inv = Combine(1.0f / safe(reflectDir.x()), 1.0f / safe(reflectDir.y()), 1.0f / safe(reflectDir.z()), 0.0f);
        for (std::size_t i = 0; i < probes.slots.size(); ++i) {
            if (probes.slots[i] < 0) { continue; }
            const Expr lo = probeU[i * 3], hi = probeU[i * 3 + 1], at = probeU[i * 3 + 2];
            const Expr inside = Min(wp - lo, hi - wp);                                 // distance to each face (negative outside)
            const Expr edge = Min(Min(inside.x(), inside.y()), inside.z());
            const Expr weight = Saturate(edge / Max(lo.w(), Expr(1e-3f))) * (1.0f - covered); // (earlier probes take precedence)
            const Expr t1 = (hi - wp) * inv, t2 = (lo - wp) * inv, tf = Max(t1, t2);
            const Expr t = Max(Min(Min(tf.x(), tf.y()), tf.z()), Expr(0.0f));
            const Expr hit = wp + reflectDir * t, d = hit - at;
            const Expr dir = d * (1.0f / Sqrt(Max(Dot3(d, d), Expr(1e-8f))));
            const Expr r = EnvironmentAtlas(k, probes.slots[i], EnvironmentUv(dir, Expr(1.0f), Expr(0.0f)), roughness, hi.w()) * at.w();
            // ambient: the roughest level along the normal (a cosine-weighted average of the room, near enough)
            const Expr a = EnvironmentAtlas(k, probes.slots[i], EnvironmentUv(n, Expr(1.0f), Expr(0.0f)), Expr(1.0f), hi.w()) * at.w();
            probeReflection = probeReflection + r * weight, probeAmbient = probeAmbient + a * weight, covered = covered + weight;
        }
        ambient = probeAmbient + ambient * (1.0f - covered);
        skyReflection = probeReflection + skyReflection * (1.0f - covered);
    }
    if (slot[15] >= 0) { // a baked lightmap: irradiance E at the vertices' lightmap UV, in the lights' units (a live light
        // of intensity I lights a surface by albedo I cos / d^2 here: no 1 / pi in this renderer's convention)
        const Expr lm = k.SampleUV(slot[15], Combine(uv.z(), uv.w(), 0.0f, 0.0f));
        ambient = Combine(lm.x(), lm.y(), lm.z(), 0.0f);
    }
    const Expr rr = roughness * Expr(-1.0f) + 1.0f;
    const Expr rrz = roughness * -0.572f + 1.04f, rrw = roughness * 0.022f - 0.04f, rry = roughness * -0.0275f + 0.0425f;
    const Expr a004 = Min(rr * rr, Exp(nv * (-9.28f * 0.6931472f))) * rr + rry;
    const Expr envSpecular = f0 * (a004 * -1.04f + rrz) + (a004 * 1.04f + rrw);
    Expr occlusion = Expr(1.0f);
    if (slot[3] >= 0) { occlusion = 1.0f + material.w() * (tex(3).x() - 1.0f); }
    if (ao.slot >= 0) { const Expr px = k.Pixel(); occlusion = occlusion * k.SampleUV(ao.slot, Combine(px.x() / px.z(), px.y() / px.w(), 0.0f, 0.0f)).x(); }
    Expr specularAmbient = skyReflection;
    if (rt.base >= 0 && rt.reflections && !toon) { // a reflection ray where it shows: glossy, and inside the fovea
        Expr weight = Saturate(Expr(1.0f) - roughness / rtU[4].x());
        const Expr hp = Combine(world.x(), world.y(), world.z(), Expr(1.0f));
        const Expr clip = Combine(Dot4(rtU[0], hp), Dot4(rtU[1], hp), Dot4(rtU[2], hp), Dot4(rtU[3], hp));
        const Expr ndc = clip / Max(clip.w(), Expr(1e-6f));
        const Expr fx = ndc.x() - rtU[4].z(), fy = ndc.y() - rtU[4].w(); // (from the fovea's centre: the gaze, or the middle)
        const Expr centre = Sqrt(fx * fx + fy * fy);
        weight = weight * Select(rtU[4].y(), Saturate((rtU[4].y() - centre) / (rtU[4].y() * 0.25f + 1e-4f)), Expr(1.0f));
        const Expr r = n * (Dot3(n, v) * 2.0f) - v;
        // Selective (rtU[5].x = rate > 0): trace with probability p = rate x benefit (weight x specular strength,
        // x4: a fully glossy, quarter-strong reflection always traces), the pixel picked by interleaved gradient
        // noise moved every frame (rtU[5].y); traced pixels weigh their reflection by 1 / p (TAA averages them).
        const Expr spec = Dot3(envSpecular, gfx::Combine(0.2126f, 0.7152f, 0.0722f, 0.0f));
        const Expr p = Select(rtU[5].x(), Max(Min(rtU[5].x() * weight * spec * 4.0f, Expr(1.0f)), Expr(0.02f)), Expr(1.0f));
        const Expr px = k.Pixel();
        const Expr nx = px.x() + rtU[5].y(), ny = px.y() + rtU[5].z();
        const Expr g = nx * 0.06711056f + ny * 0.00583715f;
        const Expr noise = gfx::Fract((g - gfx::Floor(g)) * 52.9829189f);
        const Expr traced = Less(noise, p);
        weight = weight * traced / p;
        const Expr origin = Select(weight - 0.001f, world + n * 0.01f, gfx::Combine(1e9f, 1e9f, 1e9f, 0.0f));
        const Expr hit = gfx::RtTrace(k, rt.base, rt.base + 1, origin, r, 200.0f, false, 1024);
        const Expr at = gfx::IMul(gfx::ToInt(Max(hit.y(), Expr(0.0f))), gfx::Bits(16));
        const Expr hitColour = k.Load(rt.base + 2, at);
        const Expr bu = hit.z(), bv = hit.w();
        Expr hn = Normalize3(Xyz(k.Load(rt.base + 2, gfx::IAdd(at, gfx::Bits(4)))) * (1.0f - bu - bv) + Xyz(k.Load(rt.base + 2, gfx::IAdd(at, gfx::Bits(8)))) * bu +
                             Xyz(k.Load(rt.base + 2, gfx::IAdd(at, gfx::Bits(12)))) * bv);
        hn = hn * Select(Dot3(hn, r), Expr(-1.0f), Expr(1.0f)); // facing the ray
        Expr sunLight = Expr(0.0f);
        for (std::size_t i = 0; i < L.pos.size(); ++i) {
            if (L.pos[i][3] < 0.5f) { sunLight = sunLight + U[6 + 4 * i] * Max(Dot3(hn, -U[5 + 4 * i]), Expr(0.0f)); }
        }
        const Expr surface = hitColour * (sunLight + Mix(uGround, uSky, hn.y() * 0.5f + 0.5f));
        const Expr sky = env.atlasSlot >= 0 ? skyReflection : Mix(uGround, uSky, Saturate(r.y() * 0.5f + 0.5f));
        const Expr reflected = Select(hit.y() + 0.5f, surface, sky);
        specularAmbient = skyReflection + (reflected - skyReflection) * weight; // (weight can pass 1: 1 / p for a selectively traced pixel)
    } else if (ssr.depthSlot >= 0 && !toon) { // screen-space: march the reflection through the scene depth
        const Expr weight = Saturate(Expr(1.0f) - roughness / ssrU[4].y());
        const Expr r = n * (Dot3(n, v) * 2.0f) - v;
        const Expr start = world + n * 0.02f;
        const Expr origin = k.Pixel(); // (hits inside the first 2 pixels are the surface itself: depth quantised at grazing angles)
        const float steps = float(std::max(ssr.steps, 1));
        const Expr hit = k.LoopWhile(std::uint32_t(std::max(ssr.steps, 1)), Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)), [&](Expr i, Expr) {
            const Expr along = (i + 1.0f) * (1.0f / steps);
            const Expr d = along * along * ssrU[4].x(); // (quadratic spacing: fine near, coarse far)
            const Expr p = start + r * d;
            const Expr hp = Combine(p.x(), p.y(), p.z(), Expr(1.0f));
            const Expr w = Dot4(ssrU[3], hp);
            const Expr iw = 1.0f / Max(w, Expr(1e-4f));
            const Expr u = Dot4(ssrU[0], hp) * iw * 0.5f + 0.5f, vv = 0.5f - Dot4(ssrU[1], hp) * iw * 0.5f; // (pixel rows run down)
            const Expr onScreen = Less(Expr(0.0f), w) * Less(Expr(0.0f), u) * Less(u, Expr(1.0f)) * Less(Expr(0.0f), vv) * Less(vv, Expr(1.0f));
            const Expr scene = k.SampleNearest(ssr.depthSlot, Combine(u, vv, 0.0f, 0.0f)).x();
            const Expr behind = w - scene;
            const Expr du = (u - origin.x() / origin.z()) * origin.z(), dv = (vv - origin.y() / origin.w()) * origin.w();
            const Expr away = Less(Expr(4.0f), du * du + dv * dv);
            const Expr found = onScreen * away * Less(Expr(0.0f), behind) * Less(behind, ssrU[4].z() + d * 0.02f);
            const Expr keep = Less(i + 1.0f, Expr(steps)) * (1.0f - found) * onScreen * Less(Expr(0.0f), weight);
            return std::pair{Combine(u, vv, found, d), keep - 0.5f};
        });
        const Expr hitUv = Combine(hit.x(), hit.y(), 0.0f, 0.0f);
        const Expr motion = k.SampleNearest(ssr.depthSlot, hitUv);
        const Expr reflected = k.SampleUV(ssr.historySlot, Combine(hit.x() + motion.y(), hit.y() + motion.z(), 0.0f, 0.0f));
        const Expr edge = Saturate(Min(Min(hit.x(), 1.0f - hit.x()), Min(hit.y(), 1.0f - hit.y())) * 12.0f);
        const Expr facing = Saturate((Expr(0.7f) - Dot3(r, v)) * 3.0f); // (rays back towards the camera: unreliable)
        const Expr far = Saturate((1.0f - hit.w() / ssrU[4].x()) * 4.0f);
        const Expr amount = weight * hit.z() * edge * facing * far;
        specularAmbient = Mix(skyReflection, Combine(reflected.x(), reflected.y(), reflected.z(), 0.0f), amount);
    }
    Expr ambientTerm = (albedo * ambient + envSpecular * specularAmbient) * occlusion;
    if (extended) { ambientTerm = (ambientTerm * sheenScale + sheenColour * ambient * occlusion * 0.1f) * (1.0f - ccFresnelV) + ccFresnelV * ambient * occlusion; }
    if (toon) { // flat ambient (no specular) and a hard rim
        ambientTerm = albedo * ambient * occlusion + Combine(t1.x(), t1.y(), t1.z(), Expr(0.0f)) * Saturate((Pow(1.0f - nv, Max(t1.w(), Expr(0.5f))) - 0.35f) / 0.1f);
    }
    colour = colour + ambientTerm;
    if (radiance.slot >= 0) { // the local lights, swept through the grid: diffuse (albedo x irradiance, as the analytic lights' pi cancels)
        colour = colour + albedo * gfx::lib::SampleRadiance(k, radiance.slot, radiance.grid, world + n * (radiance.grid.cell * 0.5f), n) * radiance.intensity;
    }
    Expr emissive = Combine(emissiveIn.x(), emissiveIn.y(), emissiveIn.z(), 0.0f);
    if (slot[4] >= 0) { emissive = emissive * tex(4); }
    colour = colour + emissive;
    if (extended) { colour = colour * Mix(Expr(1.0f), Combine(x3.x(), x3.y(), x3.z(), Expr(1.0f)), transmission); } // volume tint (thick glass)
    if (fogBuffer >= 0) { colour = gfx::ApplyFroxels(k, fogBuffer, colour, world, uCamera, fogU); } // the fog between it and the camera
    if (atmosphere.slot >= 0) { // aerial perspective: the air in front dims it and scatters the sky's colour in
        const Expr toward = Combine(world.x(), world.y(), world.z(), 0.0f) - Combine(uCamera.x(), uCamera.y(), uCamera.z(), 0.0f);
        const Expr dist = Sqrt(Max(Dot3(toward, toward), Expr(1e-8f)));
        const Expr metres = dist * atmosphereU[0].w();
        const Expr t = Combine(Exp(atmosphereU[2].x() * -1.0f * metres), Exp(atmosphereU[2].y() * -1.0f * metres), Exp(atmosphereU[2].z() * -1.0f * metres), 0.0f);
        const Expr unit = toward / dist; // (below the horizon: the horizon's sky - what the air scatters in, not the ground's)
        const Expr sky = SkyRadiance(k, atmosphere.slot, Combine(unit.x(), Max(unit.y(), Expr(0.0025f)), unit.z(), 0.0f), atmosphereU[1]); // (0.0025: the table's first row above the horizon)
        colour = Combine(colour.x() * t.x() + sky.x() * (1.0f - t.x()), colour.y() * t.y() + sky.y() * (1.0f - t.y()), colour.z() * t.z() + sky.z() * (1.0f - t.z()), colour.w());
    }
    const Expr mapped = Max(colour, Expr(0.0f)); // scene-referred: the tone map is a pass after everything is added
    // Transmission: what is behind shows through the transmitting share (blended pass; not refracted or tinted yet).
    const Expr alpha = extended ? base.w() * (1.0f - transmission * (1.0f - (f0.x() + (1.0f - f0.x()) * Pow(1.0f - nv, Expr(5.0f))))) : base.w();
    const Expr lit = Combine(mapped.x(), mapped.y(), mapped.z(), alpha);
    // Mask: alpha cut (extra.y = 1 for mask materials); unlit: the base colour alone.
    // Mask pixels below the cutoff are dropped (no colour, no depth: what is behind shows through and casts no hole).
    const Expr masked = Select(extra.y(), Combine(lit.x(), lit.y(), lit.z(), Expr(1.0f)), lit);
    Expr result = Select(emissiveIn.w(), unlitColour, masked);
    if (!blend) { result = Combine(result.x(), result.y(), result.z(), Expr(1.0f)); } // opaque: texture alpha is not coverage
    if (blend && oit.counters >= 0) { // order-independent: this fragment goes into its pixel's list (sorted and blended later)
        k.DisjointWrites(oit.layers); // (each fragment writes the slot its atomic counter gave it)
        const Expr px = k.Pixel();
        const Expr pixel = gfx::IAdd(gfx::IMul(gfx::ToInt(Floor(px.y())), gfx::ToInt(px.z())), gfx::ToInt(Floor(px.x())));
        const Expr a = Saturate(result.w());
        const Expr toward = Combine(world.x(), world.y(), world.z(), 0.0f) - Combine(uCamera.x(), uCamera.y(), uCamera.z(), 0.0f);
        const Expr dist = Sqrt(Max(Dot3(toward, toward), Expr(1e-12f)));
        const Expr K = gfx::Bits(std::uint32_t(oit.k));
        auto slotWord = [&](Expr slot) { return gfx::IMul(gfx::IAdd(gfx::IMul(pixel, K), slot), gfx::Bits(3u)); };
        auto write = [&](Expr at) {
            k.StoreWord(oit.layers, at, gfx::PackHalf2(Combine(result.x() * a, result.y() * a, Expr(0.0f), Expr(0.0f))));
            k.StoreWord(oit.layers, gfx::IAdd(at, gfx::Bits(1u)), gfx::PackHalf2(Combine(result.z() * a, a, Expr(0.0f), Expr(0.0f))));
            k.StoreWord(oit.layers, gfx::IAdd(at, gfx::Bits(2u)), dist);
        };
        if (oit.interlock) { // one fragment of the pixel at a time: append, or once full replace the farthest layer if nearer
            k.Interlock([&] {
                const Expr countBits = k.LoadWord(oit.counters, pixel).x();
                const Expr count = gfx::ToFloat(countBits);
                Expr farSlot = gfx::Bits(0u), farDist = Expr(-1.0f);
                for (int i = 0; i < oit.k; ++i) {
                    const Expr d = k.LoadWord(oit.layers, gfx::IAdd(slotWord(gfx::Bits(std::uint32_t(i))), gfx::Bits(2u))).x();
                    const Expr farther = Less(farDist, d);
                    farSlot = Select(farther, gfx::Bits(std::uint32_t(i)), farSlot), farDist = Select(farther, d, farDist);
                }
                const Expr full = Less(Expr(float(oit.k) - 0.5f), count);
                const Expr keep = Select(full, Less(dist, farDist), Expr(1.0f));
                write(Select(keep, slotWord(Select(full, farSlot, countBits)), gfx::Bits(0x0FFFFFF0u)));
                k.StoreWord(oit.counters, pixel, Select(full, countBits, gfx::IAdd(countBits, gfx::Bits(1u))));
            });
        } else { // first come: slots in arrival order, past K dropped
            const Expr slot = k.Atomic(gfx::AtomicOp::Add, oit.counters, pixel, gfx::Bits(1u));
            const Expr kept = Less(gfx::ToFloat(slot), Expr(float(oit.k)));
            write(Select(kept, slotWord(slot), gfx::Bits(0x0FFFFFF0u)));
        }
        return k.Finish(Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f))); // (nothing drawn: additive zero; Finish keeps the stores)
    }
    // Only alpha-tested materials get a discard: in any other program it would turn off early depth testing (and
    // hidden-surface removal on tile-based GPUs), shading every hidden pixel of the overdraw.
    if (!mask) { return result; }
    // Mipmaps average a cut-out texture's alpha towards its mean, so lashes, brows and eye parts fell under the cutoff
    // and vanished a few metres away. Scale alpha up by ~1/4 per mip level the sampler goes down (the level estimated
    // from the UV footprint of a 1024-texel texture; a level out either way changes little) to keep their coverage.
    const Expr texels = Max(Fwidth(uv.x()), Fwidth(uv.y())) * 1024.0f;
    const Expr level = Max(Log(Max(texels, Expr(1.0f))) * 1.4427f, Expr(0.0f));
    const Expr alphaKept = base.w() * (level * 0.25f + 1.0f);
    return ClipIfNegative(Select(extra.y(), alphaKept - extra.x(), Expr(1.0f)), result);
}

} // namespace

/// A soft body's mesh, built once per body: cloth = per particle [index, left, right, back, front] (neighbours for
/// the normal), two triangles per grid cell; hair = per particle [index], line segments along each strand.
Image GfxScene3D::DrawSoftBodyMesh(gfx::FrameBuilder& f, SoftBodyState& st, const XpbdBody& body, gfx::StorageBuffer particles, Image target,
                                   const std::string& depth, const Mat4& viewProjection, Color colour, std::uint64_t id) {
    const bool cloth = body.gridWidth > 0;
    const int n = int(body.positions.size());
    if (st.vertices.empty()) {
        if (cloth) {
            const int w = body.gridWidth, h = n / w;
            for (int i = 0; i < n; ++i) {
                const int x = i % w, z = i / w;
                st.vertices.insert(st.vertices.end(), {float(i), float(z * w + std::max(x - 1, 0)), float(z * w + std::min(x + 1, w - 1)), float(std::max(z - 1, 0) * w + x),
                                                       float(std::min(z + 1, h - 1) * w + x)});
            }
            for (int z = 0; z + 1 < h; ++z) {
                for (int x = 0; x + 1 < w; ++x) {
                    const std::uint32_t a = std::uint32_t(z * w + x), b = a + 1, c = a + std::uint32_t(w), d = c + 1;
                    st.indices.insert(st.indices.end(), {a, c, b, b, c, d});
                }
            }
        } else {
            const int p = std::max(body.strandPoints, 2);
            for (int i = 0; i < n; ++i) { st.vertices.insert(st.vertices.end(), {float(i), 0.0f, 0.0f, 0.0f, 0.0f}); }
            for (int i = 0; i + 1 < n; ++i) {
                if ((i + 1) % p != 0) { st.indices.insert(st.indices.end(), {std::uint32_t(i), std::uint32_t(i + 1)}); }
            }
        }
    }
    static const gfx::KernelGraph vertex = gfx::BuildVertexProgram([](KernelContext& k) {
        auto load = [&](int a) { const Expr p = k.Load(0, gfx::IMul(gfx::ToInt(k.Attribute(a)), gfx::Bits(12))); return Combine(p.x(), p.y(), p.z(), Expr(0.0f)); };
        const Expr p = load(0);
        const Expr normal = Normalize3(Cross3(load(2) - load(1), load(4) - load(3)));
        Expr clip = Inst4(k, 0) * p.x() + Inst4(k, 4) * p.y() + Inst4(k, 8) * p.z() + Inst4(k, 12);
        clip = Combine(clip.x(), -clip.y(), clip.z(), clip.w()); // (the view's image: row 0 at the top)
        return gfx::VertexOutput{clip, {normal, Inst4(k, 16)}};
    }, 2);
    static const gfx::KernelGraph fragment = gfx::BuildProgram([](KernelContext& k) {
        const Expr nrm = k.Varying(0), c = k.Varying(1);
        const Expr sun = Combine(Expr(0.4f), Expr(0.8f), Expr(0.35f), Expr(0.0f));
        const Expr light = Abs(Dot3(nrm, sun)) * 0.75f + 0.3f; // two-sided lambert + ambient
        return Combine(c.x() * light, c.y() * light, c.z() * light, c.w());
    }, 0);
    std::vector<float>& rec = st.record;
    rec.assign(viewProjection.Data(), viewProjection.Data() + 16);
    rec.insert(rec.end(), {SrgbToLinear(colour.r), SrgbToLinear(colour.g), SrgbToLinear(colour.b), 1.0f});
    gfx::MeshDraw d{0x50f7'b0d1'0000'0000ull ^ id, 1, st.vertices, 0, 0, rec, st.indices};
    const gfx::StorageBuffer buffers[] = {particles};
    gfx::MeshPass p;
    p.vertexFloats = 5, p.instanceFloats = 20, p.vertex = &vertex, p.varyings = 2, p.fragment = &fragment;
    p.buffers = buffers, p.draws = std::span(&d, 1), p.base = target, p.depth = depth, p.clearDepth = false;
    p.cull = gfx::Cull::None, p.topology = cloth ? gfx::Topology::Triangles : gfx::Topology::Lines;
    return f.RasterMeshes("3D soft body", target.desc, p);
}

namespace {
std::array<float, 6> BoundingBox(std::span<const Vertex3D> vertices) {
    std::array<float, 6> b{1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
    for (const Vertex3D& v : vertices) {
        const float p[3] = {v.position.x, v.position.y, v.position.z};
        for (int a = 0; a < 3; ++a) { b[std::size_t(a)] = std::min(b[std::size_t(a)], p[a]), b[std::size_t(a) + 3] = std::max(b[std::size_t(a) + 3], p[a]); }
    }
    return vertices.empty() ? std::array<float, 6>{} : b;
}
std::array<float, 4> BoundingSphere(std::span<const Vertex3D> vertices) { // (box centre, farthest vertex)
    if (vertices.empty()) { return {0, 0, 0, 0}; }
    Vec3 lo = vertices[0].position, hi = lo;
    for (const Vertex3D& v : vertices) {
        lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
        hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
    }
    const Vec3 c = (lo + hi) * 0.5f;
    float r2 = 0;
    for (const Vertex3D& v : vertices) { const Vec3 d = v.position - c; r2 = std::max(r2, d.x * d.x + d.y * d.y + d.z * d.z); }
    return {c.x, c.y, c.z, std::sqrt(r2)};
}
} // namespace

void GfxScene3D::CreateMesh(std::uint32_t id, const MeshData& data) {
    Mesh m;
    m.skinned = data.skinned;
    // Each vertex once plus an index list (drawn indexed: up to 3x less vertex work and memory than expanding).
    m.vertices.reserve(data.vertices.size() * kVertexFloats);
    for (const Vertex3D& v : data.vertices) { PushVertex(m.vertices, v); }
    m.indices.reserve(data.indices.size());
    m.topology = data.topology == MeshData::Topology::Lines ? gfx::Topology::Lines : data.topology == MeshData::Topology::Points ? gfx::Topology::Points : gfx::Topology::Triangles;
    const std::size_t per = m.topology == gfx::Topology::Triangles ? 3 : m.topology == gfx::Topology::Lines ? 2 : 1;
    for (std::size_t t = 0; t + per <= data.indices.size(); t += per) { // primitives with an index past the vertices are dropped
        bool ok = true;
        for (std::size_t c = 0; c < per; ++c) { ok = ok && data.indices[t + c] < data.vertices.size(); }
        if (ok) { m.indices.insert(m.indices.end(), data.indices.begin() + std::ptrdiff_t(t), data.indices.begin() + std::ptrdiff_t(t + per)); }
    }
    if (m.skinned) { m.source = data.vertices; }
    m.bounds = BoundingSphere(data.vertices), m.box = BoundingBox(data.vertices);
    BuildSkinVertices(m);
    auto& slot = m_meshes[id];
    m.version = slot.version + 1;
    slot = std::move(m);
}

void GfxScene3D::UpdateVertices(std::uint32_t id, std::span<const Vertex3D> vertices) {
    const auto it = m_meshes.find(id);
    if (it == m_meshes.end()) { return; }
    Mesh& m = it->second;
    if (vertices.size() * kVertexFloats != m.vertices.size()) { return; } // the index list assumes the same vertex count
    m.vertices.clear();
    for (const Vertex3D& v : vertices) { PushVertex(m.vertices, v); }
    if (m.skinned) { m.source.assign(vertices.begin(), vertices.end()); }
    m.bounds = BoundingSphere(vertices), m.box = BoundingBox(vertices);
    BuildSkinVertices(m);
    ++m.version; // re-uploaded by the backend
}

void GfxScene3D::DestroyMesh(std::uint32_t id) { m_meshes.erase(id); }

void GfxScene3D::BuildSkinVertices(Mesh& m) {
    m.skinVertices.clear(), m.maxJoint = 0;
    if (!m.skinned || m.topology != gfx::Topology::Triangles || m.source.size() * kVertexFloats != m.vertices.size()) { return; }
    m.skinVertices.reserve(m.source.size() * kSkinVertexFloats);
    for (std::size_t i = 0; i < m.source.size(); ++i) {
        const Vertex3D& v = m.source[i];
        m.skinVertices.insert(m.skinVertices.end(), m.vertices.begin() + std::ptrdiff_t(i * kVertexFloats), m.vertices.begin() + std::ptrdiff_t((i + 1) * kVertexFloats));
        for (int j = 0; j < 4; ++j) { m.skinVertices.push_back(v.weights[j] ? float(v.joints[j]) : 0.0f); }
        for (int j = 0; j < 4; ++j) { m.skinVertices.push_back(float(v.weights[j]) * (1.0f / 255.0f)); }
        for (int j = 0; j < 4; ++j) { if (v.weights[j]) { m.maxJoint = std::max<std::uint32_t>(m.maxJoint, v.joints[j]); } }
    }
}

bool GfxScene3D::GpuSkinned(const Mesh& mesh, const Draw3D& draw, const View3D& view) const {
    return !forceCpuSkinning && !mesh.skinVertices.empty() && draw.jointCount > mesh.maxJoint && std::size_t(draw.firstJoint) + draw.jointCount <= view.joints.size() &&
           draw.instanceCount == 0 && !draw.vat && !draw.material.toon.hull && draw.firstJoint < (1u << 24); // (record float 79: exact up to 2^24)
}

std::span<const float> GfxScene3D::Vertices(const Mesh& mesh, const Draw3D& draw, const View3D& view) {
    if (!mesh.skinned || draw.jointCount == 0 || std::size_t(draw.firstJoint) + draw.jointCount > view.joints.size()) { return mesh.vertices; }
    // The shadow and lit passes draw the same skinned mesh: skin it once per frame.
    for (const Skinned& s : m_skinned) {
        if (s.mesh == &mesh && s.joints == view.joints.data() + draw.firstJoint) { return m_frameVertices[s.slot]; }
    }
    // Linear blend skinning on the CPU (joint matrices are relative to the mesh: the record's model matrix follows).
    // Each vertex once, written over a copy of the bind pose, whose uv / colour (sRGB-decoded at load) are already right.
    const std::size_t n = mesh.source.size();
    m_skinPos.resize(n), m_skinNrm.resize(n), m_skinTan.resize(n);
    const Mat4* joints = view.joints.data() + draw.firstJoint;
    for (std::size_t i = 0; i < n; ++i) {
        const Vertex3D& v = mesh.source[i];
        float m[12] = {}; // 3 x 4 (the last row of an affine matrix is 0 0 0 1)
        for (int j = 0; j < 4; ++j) {
            const float w = float(v.weights[j]) * (1.0f / 255.0f);
            if (w <= 0.0f || v.joints[j] >= draw.jointCount) { continue; }
            const Mat4& jm = joints[v.joints[j]];
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 3; ++r) { m[c * 3 + r] += jm.m[c][r] * w; }
            }
        }
        auto dir = [&](Vec3 d) { return Vec3{m[0] * d.x + m[3] * d.y + m[6] * d.z, m[1] * d.x + m[4] * d.y + m[7] * d.z, m[2] * d.x + m[5] * d.y + m[8] * d.z}; };
        const Vec3 p = dir(v.position);
        m_skinPos[i] = {p.x + m[9], p.y + m[10], p.z + m[11]};
        m_skinNrm[i] = dir(v.normal);
        m_skinTan[i] = dir({v.tangent.x, v.tangent.y, v.tangent.z});
    }
    const std::size_t slot = m_frameVertices.size();
    std::vector<float>& out = m_frameVertices.emplace_back(mesh.vertices);
    for (std::size_t i = 0; i < n && (i + 1) * kVertexFloats <= out.size(); ++i) {
        float* o = out.data() + i * kVertexFloats;
        const Vec3 p = m_skinPos[i], nr = m_skinNrm[i], t = m_skinTan[i];
        o[0] = p.x, o[1] = p.y, o[2] = p.z, o[3] = nr.x, o[4] = nr.y, o[5] = nr.z, o[6] = t.x, o[7] = t.y, o[8] = t.z;
    }
    m_skinned.push_back({&mesh, joints, slot});
    return out;
}

namespace {

/// Auto exposure: this frame's correction (1x1, RGBA32F: x = log2 of the factor on top of View3D::exposure, y = 1 once
/// adapted) from last frame's log-average luminance; this frame's average is reduced for the next one. Histories: the
/// correction and the average.
Image AutoExposure(gfx::FrameBuilder& f, const View3D& view, Image scene, const std::string& tag) {
    const View3D::AutoExposure& a = view.autoExposure;
    const gfx::ImageDesc one{1, 1, gfx::Format::RGBA32F};
    const std::string avgName = "3D exposure average " + tag, stateName = "3D exposure " + tag;
    const Image lastAverage = f.History(avgName, one), lastState = f.History(stateName, one);
    const float lo = std::log2(std::max(a.minScale, 1e-4f)), hi = std::log2(std::max(a.maxScale, a.minScale));
    const float offset = std::log2(std::max(a.key, 1e-4f)) - std::log2(std::max(view.exposure, 1e-4f));
    const float dt = std::max(a.dt, 0.0f), up = 1.0f - std::exp(-dt * std::max(a.speedUp, 0.0f)), down = 1.0f - std::exp(-dt * std::max(a.speedDown, 0.0f));
    const Image state = f.Kernel("3D exposure adapt", {lastAverage, lastState}, one, [lo, hi, offset, up, down](KernelContext& k) {
        const Expr u = k.Uniform({lo, hi, offset, 0}), rate = k.Uniform({up, down, 0, 0});
        const Expr avg = k.SampleUV(0, gfx::Combine(0.5f, 0.5f, 0.0f, 0.0f)), prev = k.SampleUV(1, gfx::Combine(0.5f, 0.5f, 0.0f, 0.0f));
        const Expr target = Clamp(u.z() - avg.x(), u.x(), u.y());
        const Expr moved = prev.x() + (target - prev.x()) * Select(target - prev.x(), rate.x(), rate.y());
        const Expr adapted = Select(prev.y() - 0.5f, moved, target);             // (the first measured frame: at once)
        const Expr next = Select(avg.y() - 0.5f, adapted, prev.x() * prev.y()); // (no average yet: as before)
        return Combine(next, Max(avg.y(), prev.y()), 0.0f, 1.0f);
    });
    f.StoreHistory(stateName, state);
    // This frame's average: log2 luminance at a quarter resolution (4 bilinear taps = a 4x4 block), then one pass
    // that sums it in workgroup memory (each thread a strided share, a 64-wide tree per group, one partial per
    // group), and a 1x1 kernel adding the partials - three steps whatever the resolution (it was a 4x4 reduction
    // chain: six steps at 1080p, each a barrier and a tiny dispatch).
    const float iw0 = 1.0f / float(scene.desc.width), ih0 = 1.0f / float(scene.desc.height);
    const gfx::ImageDesc quarter{std::max(1u, (scene.desc.width + 3) / 4), std::max(1u, (scene.desc.height + 3) / 4), gfx::Format::RGBA32F};
    const Image luminance = f.Kernel("3D exposure luminance", {scene}, quarter, [iw0, ih0](KernelContext& k) {
        const Expr px = k.Pixel(), inv = k.Uniform({iw0, ih0, 0, 0});
        Expr sum = Expr(0.0f), weight = Expr(0.0f);
        for (int t = 0; t < 4; ++t) {
            const float ox = (t & 1) ? 1.0f : -1.0f, oy = (t & 2) ? 1.0f : -1.0f; // (2x2 texel corners of the 4x4 block)
            const Expr uv = Combine((px.x() * 4.0f - 2.0f + ox + 1.0f) * inv.x(), (px.y() * 4.0f - 2.0f + oy + 1.0f) * inv.y(), 0.0f, 0.0f);
            const Expr inside = Less(uv.x(), Expr(1.0f)) * Less(uv.y(), Expr(1.0f)); // (blocks past the edge: skipped)
            const Expr value = Clamp(Log(Max(Luma(k.SampleUV(0, uv)), Expr(1e-5f))) * 1.442695f, Expr(-16.0f), Expr(16.0f));
            sum = sum + value * inside, weight = weight + inside;
        }
        return Combine(sum / Max(weight, Expr(1e-6f)), Min(weight, Expr(1.0f)), 0.0f, 1.0f);
    });
    const std::uint32_t lw = quarter.width, texels = quarter.width * quarter.height;
    const std::uint32_t groups = std::clamp<std::uint32_t>((texels + 64 * 16 - 1) / (64 * 16), 1u, 64u), threads = groups * 64;
    const std::uint32_t per = (texels + threads - 1) / threads;
    const gfx::StorageBuffer partial = f.Storage("3D exposure partial " + tag, groups * 2);
    const gfx::StorageBuffer partialBufs[] = {partial};
    const Image luminanceIn[] = {luminance};
    f.Compute("3D exposure sum", threads, 1, luminanceIn, partialBufs, [lw, texels, threads, per](KernelContext& k) {
        const int sh = KernelContext::kShared;
        k.Shared(128); // [0, 64): weighted sums, [64, 128): weights
        const Expr tid = k.ThreadId().x(), l = gfx::IAnd(tid, gfx::Bits(63u)), g = gfx::IShr(tid, gfx::Bits(6u));
        const Expr own = k.Loop(int(per), gfx::Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr acc) {
            const Expr idx = gfx::IAdd(tid, gfx::IMul(gfx::ToInt(i), gfx::Bits(threads)));
            const Expr inside = gfx::Less(gfx::ToFloat(idx), Expr(float(texels)));
            const Expr v = k.Texel(0, gfx::Combine(gfx::ToFloat(gfx::IMod(idx, gfx::Bits(lw))), gfx::ToFloat(gfx::IDiv(idx, gfx::Bits(lw))), 0.0f, 0.0f));
            return acc + gfx::Combine(v.x() * v.y(), v.y(), 0.0f, 0.0f) * inside;
        });
        k.StoreWord(sh, l, own.x()), k.StoreWord(sh, gfx::IAdd(l, gfx::Bits(64u)), own.y());
        k.Loop(6, Expr(0.0f), [&](Expr i, Expr acc) { // the tree: 32, 16 ... 1 threads add their partner's
            const Expr stride = gfx::IShr(gfx::Bits(32u), gfx::ToInt(i));
            const Expr active = gfx::Less(gfx::ToFloat(l), gfx::ToFloat(stride));
            const Expr to = gfx::Select(active, l, gfx::Bits(4096u)); // (inactive threads: past the end - dropped)
            const Expr a = k.LoadWord(sh, l) + k.LoadWord(sh, gfx::IAdd(l, stride)), w = k.LoadWord(sh, gfx::IAdd(l, gfx::Bits(64u))) + k.LoadWord(sh, gfx::IAdd(gfx::IAdd(l, stride), gfx::Bits(64u)));
            k.StoreWord(sh, to, a);
            return acc + k.StoreWord(sh, gfx::IAdd(to, gfx::Bits(64u)), w);
        });
        const Expr first = gfx::Select(gfx::Less(gfx::ToFloat(l), Expr(0.5f)), gfx::IMul(g, gfx::Bits(2u)), gfx::Bits(0x0FFFFFFFu)); // (thread 0 of the group writes)
        k.StoreWord(0, first, k.LoadWord(sh, gfx::Bits(0u)));
        return k.StoreWord(0, gfx::IAdd(first, gfx::Bits(1u)), k.LoadWord(sh, gfx::Bits(64u)));
    });
    Image level = f.Kernel("3D exposure average", {}, partialBufs, one, [groups](KernelContext& k) {
        const Expr total = k.Loop(int(groups), gfx::Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr acc) {
            const Expr at = gfx::IMul(gfx::ToInt(i), gfx::Bits(2u));
            return acc + gfx::Combine(k.LoadWord(0, at).x(), k.LoadWord(0, gfx::IAdd(at, gfx::Bits(1u))).x(), 0.0f, 0.0f);
        });
        return gfx::Combine(total.x() / gfx::Max(total.y(), Expr(1e-6f)), gfx::Min(total.y(), Expr(1.0f)), 0.0f, 1.0f);
    });
    f.StoreHistory(avgName, level);
    return state;
}

/// Depth of field: a 24-tap golden-angle gather over the larger of this pixel's blur circle and a quarter of the
/// largest; a tap counts where its own circle reaches this pixel (taps behind this pixel: no wider than this pixel's).
Image DepthOfFieldPass(gfx::FrameBuilder& f, const View3D& view, Image scene, Image depth) {
    const View3D::DepthOfField& d = view.depthOfField;
    const float H = float(std::max(view.height, 1)), focal = std::max(d.focalLength, 1e-3f), focus = std::max(d.focusDistance, focal * 1.01f);
    const float aperture = focal / std::max(d.fStop, 0.5f);
    const float scale = aperture * focal / (focus - focal) / 0.024f * H; // blur diameter (px) = scale * |1 - focus / depth|
    const float maxPx = std::max(d.maxBlur * H, 1.0f);
    const std::array<float, 4> u{scale * 0.5f, focus, maxPx * 0.5f, 0.0f}; // (radii)
    return f.Kernel("3D depth of field", {scene, depth}, scene.desc, [u](KernelContext& k) {
        const Expr U = k.Uniform(u), px = k.Pixel();
        const Expr uv = Combine(px.x() / px.z(), px.y() / px.w(), 0.0f, 0.0f);
        auto coc = [&](Expr z) { return Min(Abs(1.0f - U.y() / Max(z, Expr(1e-3f))) * U.x(), U.z()); };
        const Expr zc = k.SampleNearest(1, uv).x(), cc = coc(zc);
        const Expr radius = Max(cc, U.z() * 0.25f);
        const Expr centre = k.Sample(0);
        Expr sum = Combine(centre.x(), centre.y(), centre.z(), 1.0f), weight = Expr(1.0f);
        constexpr int kTaps = 24;
        for (int t = 0; t < kTaps; ++t) {
            const float rho = std::sqrt((float(t) + 0.5f) / kTaps), angle = float(t) * 2.39996323f;
            const Expr off = radius * rho;
            const Expr at = Combine(uv.x() + off * std::cos(angle) / px.z(), uv.y() + off * std::sin(angle) / px.w(), 0.0f, 0.0f);
            const Expr zs = k.SampleNearest(1, at).x();
            const Expr cs = Select(zs - zc, Min(coc(zs), cc), coc(zs)); // (behind this pixel: limited to this pixel's circle)
            const Expr w = Saturate((cs - off) * 2.0f + 0.5f); // (in focus: the taps past half a pixel drop out)
            const Expr c = k.SampleNearest(0, at); // (nearest, like the depth: a bilinear tap would mix in its neighbours' colour at the wrong weight)
            sum = sum + Combine(c.x(), c.y(), c.z(), 1.0f) * w, weight = weight + w;
        }
        const Expr out = sum / weight;
        return Combine(out.x(), out.y(), out.z(), centre.w());
    });
}

/// Motion blur along each pixel's motion vector (to last frame, scaled by the shutter, clamped), centred on the
/// pixel; taps behind this pixel count only as far as their own motion reaches it.
Image MotionBlurPass(gfx::FrameBuilder& f, const View3D& view, Image scene, Image depth) {
    const View3D::MotionBlur& m = view.motionBlur;
    const int taps = std::clamp(m.samples, 2, 32);
    const std::array<float, 4> u{m.shutter, std::max(m.maxBlur, 0.0f), float(std::max(view.width, 1)) / float(std::max(view.height, 1)), 0.0f};
    return f.Kernel("3D motion blur " + std::to_string(taps), {scene, depth}, scene.desc, [u, taps](KernelContext& k) {
        const Expr U = k.Uniform(u), px = k.Pixel();
        const Expr uv = Combine(px.x() / px.z(), px.y() / px.w(), 0.0f, 0.0f);
        const Expr here = k.SampleNearest(1, uv);
        Expr mv = Combine(here.y(), here.z(), 0.0f, 0.0f) * U.x();
        const Expr len = Sqrt(Max(mv.x() * mv.x() + mv.y() * mv.y() / (U.z() * U.z()), Expr(1e-12f))); // (in widths)
        mv = mv * Min(Expr(1.0f), U.y() / len);
        const Expr centre = k.Sample(0);
        Expr sum = Combine(centre.x(), centre.y(), centre.z(), 1.0f), weight = Expr(1.0f);
        for (int t = 0; t < taps; ++t) {
            const float s = (float(t) + 0.5f) / float(taps) - 0.5f;
            if (std::fabs(s) < 1e-4f) { continue; }
            const Expr at = Combine(uv.x() + mv.x() * s, uv.y() + mv.y() * s, 0.0f, 0.0f);
            const Expr there = k.SampleNearest(1, at);
            const Expr reach = Sqrt(there.y() * there.y() + there.z() * there.z()) * U.x() / Max(Sqrt(mv.x() * mv.x() + mv.y() * mv.y()), Expr(1e-6f));
            const Expr w = Select(there.x() - here.x() * 1.02f, Saturate(reach * 2.0f), Expr(1.0f)); // (behind: only if it moves this far too)
            const Expr c = k.SampleUV(0, at);
            sum = sum + Combine(c.x(), c.y(), c.z(), 1.0f) * w, weight = weight + w;
        }
        const Expr out = sum / weight;
        return Combine(out.x(), out.y(), out.z(), centre.w());
    });
}

/// The 32^3 lookup table baked from the grading controls (strip layout, RGBA16F, sRGB in and out); re-uploaded when
/// the controls change.
Image GradingLut(gfx::FrameBuilder& f, const View3D::ColorGrading& g, const std::string& tag, std::pair<std::uint64_t, std::vector<float>>& cache) {
    constexpr int N = 32;
    const float params[] = {g.temperature, g.tint, g.contrast, g.saturation, g.lift[0], g.lift[1], g.lift[2], g.gamma[0], g.gamma[1], g.gamma[2], g.gain[0], g.gain[1], g.gain[2]};
    std::uint64_t version = 1469598103934665603ull;
    for (float p : params) { version = (version ^ std::bit_cast<std::uint32_t>(p)) * 1099511628211ull; }
    std::vector<float>& rgba = cache.second;
    if (cache.first == version && !rgba.empty()) { return f.Texture("3D grading lut " + tag, gfx::ImageDesc{N * N, N, gfx::Format::RGBA16F}, rgba, version); }
    cache.first = version, rgba.assign(std::size_t(N) * N * N * 4, 0.0f);
    const float balance[3] = {1.0f + 0.1f * g.temperature, 1.0f - 0.1f * g.tint, 1.0f - 0.1f * g.temperature};
    for (int b = 0; b < N; ++b) {
        for (int gy = 0; gy < N; ++gy) {
            for (int r = 0; r < N; ++r) {
                float c[3] = {float(r) / (N - 1), float(gy) / (N - 1), float(b) / (N - 1)};
                for (int i = 0; i < 3; ++i) {
                    float v = SrgbToLinear(c[i]) * balance[i];
                    v = g.gain[i] * (v + g.lift[i] * (1.0f - v));
                    c[i] = std::pow(std::max(v, 0.0f), 1.0f / std::max(g.gamma[i], 1e-3f));
                }
                const float luma = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
                float* o = rgba.data() + (std::size_t(gy) * N * N + std::size_t(b) * N + std::size_t(r)) * 4;
                for (int i = 0; i < 3; ++i) {
                    const float lin = luma + (c[i] - luma) * g.saturation;
                    const float srgb = (LinearToSrgb(std::clamp(lin, 0.0f, 1.0f)) - 0.5f) * g.contrast + 0.5f;
                    o[i] = std::clamp(srgb, 0.0f, 1.0f);
                }
                o[3] = 1.0f;
            }
        }
    }
    return f.Texture("3D grading lut " + tag, gfx::ImageDesc{N * N, N, gfx::Format::RGBA16F}, rgba, version);
}

/// A display-linear colour through a strip lookup table (sRGB in and out), mixed with the input by `strength`.
Expr ApplyLut(KernelContext& k, int slot, int n, Expr linear, Expr strength) {
    const Expr s = SrgbEncode(linear);
    const float N = float(n);
    const Expr blue = s.z() * (N - 1.0f), slice = Floor(blue), t = blue - slice;
    const Expr x = (s.x() * (N - 1.0f) + 0.5f) / (N * N), y = (s.y() * (N - 1.0f) + 0.5f) / N;
    const Expr a = k.SampleUV(slot, Combine(x + slice / N, y, 0.0f, 0.0f));
    const Expr b = k.SampleUV(slot, Combine(x + Min(slice + 1.0f, Expr(N - 1.0f)) / N, y, 0.0f, 0.0f));
    const Expr graded = SrgbDecode(Combine(Mix(a.x(), b.x(), t), Mix(a.y(), b.y(), t), Mix(a.z(), b.z(), t), 0.0f));
    return Combine(Mix(linear.x(), graded.x(), strength), Mix(linear.y(), graded.y(), strength), Mix(linear.z(), graded.z(), strength), 0.0f);
}

} // namespace

namespace {

/// The light the path-tracer light buffer's light at word `la` (16 words: position, type; direction, range; colour,
/// inner cos; outer cos) reflects at `p` (normal `n`, towards the viewer `v`): the raster's falloff (window^2 /
/// (d^2 + 1), smoothstep spot cones) and BRDF (GGX + Lambert, x pi), shadowed by a ray through the BVH (buffers 0, 1).
/// `on` (0 / 1): lanes with no surface trace nothing. Shared by the path tracer and its feature images.
/// A path-tracer hit's base colour: the triangle's factor (`base`) times its base colour texture, if it has one
/// (word 3 of its 16 extra words; the textures are the kernel's inputs `firstTex`.. - bilinear, repeating).
Expr PathAlbedoAt(KernelContext& k, int extra, int firstTex, int texCount, Expr tri, Expr bu, Expr bv, Expr base) {
    using namespace gfx;
    if (texCount == 0) { return base; }
    const Expr at = IMul(tri, Bits(16));
    const Expr e0 = k.Load(extra, at), uv01 = k.Load(extra, IAdd(at, Bits(4))), uv2 = k.Load(extra, IAdd(at, Bits(8)));
    const Expr w0 = 1.0f - bu - bv;
    const Expr uv = Combine(uv01.x() * w0 + uv01.z() * bu + uv2.x() * bv, uv01.y() * w0 + uv01.w() * bu + uv2.y() * bv, Expr(0.0f), Expr(0.0f));
    const Expr wrapped = uv - Floor(uv);
    Expr texel = Expr(1.0f);
    for (int i = 0; i < texCount; ++i) { texel = Select(Less(Abs(e0.w() - float(i)), Expr(0.5f)) - 0.5f, k.SampleUV(firstTex + i, wrapped), texel); }
    return base * texel;
}

/// Sobol-Burley sampling (Burley 2020, "Practical Hash-based Owen Scrambling"): point `index` of the 4-D Sobol
/// sequence, its index shuffled and each dimension Owen-scrambled by hashes of `seed` (a pixel's, per 4-D set) - well
/// spread samples for any prefix of the sequence, decorrelated between pixels and sets.
std::array<Expr, 4> SobolOwen4(Expr index, Expr seed) {
    using namespace gfx;
    static const std::array<std::array<std::uint32_t, 32>, 4> kDirections = [] { // (Joe-Kuo: s, a, m for dimensions 2-4)
        std::array<std::array<std::uint32_t, 32>, 4> v{};
        for (int k = 0; k < 32; ++k) { v[0][std::size_t(k)] = 1u << (31 - k); }
        const int sA[3] = {1, 2, 3}, aA[3] = {0, 1, 1};
        const std::uint32_t mA[3][3] = {{1, 0, 0}, {1, 3, 0}, {1, 3, 1}};
        for (int d = 0; d < 3; ++d) {
            auto& V = v[std::size_t(d + 1)];
            const int s = sA[d], a = aA[d];
            for (int k = 0; k < 32; ++k) {
                if (k < s) { V[std::size_t(k)] = mA[d][k] << (31 - k); continue; }
                std::uint32_t x = V[std::size_t(k - s)] ^ (V[std::size_t(k - s)] >> s);
                for (int j = 1; j < s; ++j) { if ((a >> (s - 1 - j)) & 1) { x ^= V[std::size_t(k - j)]; } }
                V[std::size_t(k)] = x;
            }
        }
        return v;
    }();
    auto reverse = [](Expr x) {
        x = IOr(IAnd(IShr(x, Bits(1)), Bits(0x55555555u)), IShl(IAnd(x, Bits(0x55555555u)), Bits(1)));
        x = IOr(IAnd(IShr(x, Bits(2)), Bits(0x33333333u)), IShl(IAnd(x, Bits(0x33333333u)), Bits(2)));
        x = IOr(IAnd(IShr(x, Bits(4)), Bits(0x0F0F0F0Fu)), IShl(IAnd(x, Bits(0x0F0F0F0Fu)), Bits(4)));
        x = IOr(IAnd(IShr(x, Bits(8)), Bits(0x00FF00FFu)), IShl(IAnd(x, Bits(0x00FF00FFu)), Bits(8)));
        return IOr(IShr(x, Bits(16)), IShl(x, Bits(16)));
    };
    auto scramble = [&](Expr x, Expr s) { // nested uniform (Owen) scramble: Laine-Karras on the reversed bits
        x = reverse(x);
        x = IAdd(x, s);
        x = IXor(x, IMul(x, Bits(0x6c50b47cu))), x = IXor(x, IMul(x, Bits(0xb82f1e52u)));
        x = IXor(x, IMul(x, Bits(0xc7afe638u))), x = IXor(x, IMul(x, Bits(0x8d22f6e6u)));
        return reverse(x);
    };
    auto combine = [](Expr s, std::uint32_t v) { return IXor(s, IAdd(Bits(v + 0x9e3779b9u), IAdd(IShl(s, Bits(6)), IShr(s, Bits(2))))); };
    const Expr shuffled = scramble(index, combine(seed, 0)); // (all 32 bits vary: the shuffle flips high bits by low ones)
    std::array<Expr, 4> out;
    for (std::size_t d = 0; d < 4; ++d) {
        Expr x = Bits(0);
        for (int k = 0; k < 32; ++k) { x = IXor(x, IAnd(ISub(Bits(0), IAnd(IShr(shuffled, Bits(std::uint32_t(k))), Bits(1))), Bits(kDirections[d][std::size_t(k)]))); }
        out[d] = ToFloat(IShr(scramble(x, combine(seed, std::uint32_t(d + 1))), Bits(8))) * (1.0f / 16777216.0f);
    }
    return out;
}

/// Hanika's shadow terminator fix ("Hacking the shadow terminator", 2021): the shadow rays of a point on a flat
/// triangle with smooth normals start from where the vertices' tangent planes put it (each vertex's plane lifts the
/// point only where it is below it, blended by the barycentrics), so low-poly curves are not shadowed in facets.
/// Returns the shift to add to the hit point. `flip` (+-1): the normals turned to face the ray.
Expr TerminatorShift(KernelContext& k, int extra, int info, Expr tri, Expr bu, Expr bv, Expr flip) {
    using namespace gfx;
    const Expr ea = IMul(tri, Bits(16)), ia = IMul(tri, Bits(16));
    const Expr w2 = k.Load(extra, IAdd(ea, Bits(8))), w3 = k.Load(extra, IAdd(ea, Bits(12)));
    const Expr e1 = Combine(w2.z(), w2.w(), w3.x(), Expr(0.0f)), e2 = Combine(w3.y(), w3.z(), w3.w(), Expr(0.0f));
    const Expr na = Xyz(k.Load(info, IAdd(ia, Bits(4)))) * flip, nb = Xyz(k.Load(info, IAdd(ia, Bits(8)))) * flip, nc = Xyz(k.Load(info, IAdd(ia, Bits(12)))) * flip;
    const Expr fromA = e1 * bu + e2 * bv, fromB = fromA - e1, fromC = fromA - e2; // (the point minus each vertex)
    const Expr da = Min(Dot3(fromA, na), Expr(0.0f)), db = Min(Dot3(fromB, nb), Expr(0.0f)), dc = Min(Dot3(fromC, nc), Expr(0.0f));
    return -(na * (da * (1.0f - bu - bv)) + nb * (db * bu) + nc * (dc * bv));
}

Expr PathLightAt(KernelContext& k, int lights, Expr la, Expr p, Expr n, Expr v, Expr albedo, Expr metallic, Expr rough, Expr on, Expr shadowShift = Expr(0.0f)) {
    using namespace gfx;
    const Expr lp = k.Load(lights, la), ld = k.Load(lights, IAdd(la, Bits(4))), lc = k.Load(lights, IAdd(la, Bits(8))), lx = k.Load(lights, IAdd(la, Bits(12)));
    const Expr directional = Less(lp.w(), Expr(0.5f)), spot = Less(Expr(1.5f), lp.w());
    const Expr toL = Combine(lp.x(), lp.y(), lp.z(), Expr(0.0f)) - p;
    const Expr dist2 = Max(Dot3(toL, toL), Expr(1e-8f)), dist = Sqrt(dist2);
    const Expr l = Select(directional - 0.5f, Combine(-ld.x(), -ld.y(), -ld.z(), Expr(0.0f)), toL * (1.0f / dist));
    const Expr r = dist / ld.w(), window = Saturate(1.0f - r * r * r * r);
    const Expr t0 = Saturate((Dot3(-l, Combine(ld.x(), ld.y(), ld.z(), Expr(0.0f))) - lx.x()) / Max(lc.w() - lx.x(), Expr(1e-4f)));
    const Expr fall = Select(directional - 0.5f, Expr(1.0f), window * window / (dist2 + 1.0f) * Select(spot - 0.5f, t0 * t0 * (3.0f - 2.0f * t0), Expr(1.0f)));
    const Expr ndl = Max(Dot3(n, l), Expr(0.0f));
    const Expr shadowOrigin = Select(on * ndl * fall - 1e-9f, p + shadowShift, Combine(1e9f, 1e9f, 1e9f, 0.0f));
    const Expr shadow = RtTrace(k, 0, 1, shadowOrigin, l, 1000.0f, true, 1024);
    const Expr blocked = Less(Expr(-0.5f), shadow.y()) * Less(shadow.x(), Select(directional - 0.5f, Expr(1000.0f), dist - 2e-3f)); // (not past the light)
    const Expr lit = (1.0f - blocked) * on * ndl * fall;
    const Expr rr = Clamp(rough, Expr(0.045f), Expr(1.0f)), a2 = rr * rr * rr * rr, kk = (rr + 1.0f) * (rr + 1.0f) / 8.0f;
    const Expr hv = Normalize3(l + v);
    const Expr nv = Max(Dot3(n, v), Expr(1e-4f)), nh = Max(Dot3(n, hv), Expr(0.0f)), vh = Max(Dot3(v, hv), Expr(0.0f));
    const Expr den = nh * nh * (a2 - 1.0f) + 1.0f;
    const Expr base = Combine(albedo.x(), albedo.y(), albedo.z(), Expr(0.0f));
    const Expr f0 = Mix(Expr(0.04f), base, metallic);
    const Expr fres = f0 + (1.0f - f0) * Pow(1.0f - vh, Expr(5.0f));
    const Expr spec = a2 / (den * den) / ((ndl * (1.0f - kk) + kk) * (nv * (1.0f - kk) + kk) * 4.0f); // (D x pi x V)
    const Expr brdf = (1.0f - fres) * base * (1.0f - metallic) + fres * spec;
    return brdf * Combine(lc.x(), lc.y(), lc.z(), Expr(0.0f)) * lit;
}

} // namespace

Image GfxScene3D::RecordScene(gfx::FrameBuilder& f, const View3D& view, const TextureLookup& texture) {
    ++m_frame;
    m_passes = 0;
    m_depth = {};
    const gfx::ImageDesc depthDesc{std::uint32_t(std::max(view.width, 1)), std::uint32_t(std::max(view.height, 1)), view.depthFull ? gfx::Format::RGBA32F : gfx::Format::RGBA16F};
    const std::array<float, 4> depthRow = {view.view.m[0][2], view.view.m[1][2], view.view.m[2][2], view.view.m[3][2]};
    // Temporal anti-aliasing: this frame's sub-pixel jitter (Halton 2, 3; 8 phases) moves the projection; everything
    // below draws with viewProj (jittered), the resolve at the end reprojects with the unjittered matrices.
    const bool perspective = std::fabs(view.projection.m[2][3] + 1.0f) < 1e-3f && std::fabs(view.projection.m[3][3]) < 1e-3f;
    const bool taa = view.antiAlias == View3D::AntiAlias::Taa && perspective;
    TaaState* taaState = taa ? &m_taa[view.target.value] : nullptr;
    Mat4 projection = view.projection;
    std::array<float, 2> jitter{0, 0};
    if (taa) {
        auto halton = [](std::uint32_t i, std::uint32_t b) { float f = 1, r = 0; for (++i; i > 0; i /= b) { f /= float(b), r += f * float(i % b); } return r; };
        const std::uint32_t phase = taaState->frames % 8;
        jitter = {(halton(phase, 2) - 0.5f) * 2.0f / float(std::max(view.width, 1)), (halton(phase, 3) - 0.5f) * 2.0f / float(std::max(view.height, 1))}; // (NDC units)
        projection.m[2][0] -= jitter[0], projection.m[2][1] -= jitter[1]; // ndc += jitter (w = -z_view)
    }
    m_lastJitter = jitter;
    const Mat4 viewProj = projection * view.view;
    const bool aoOn = view.ambientOcclusion.enabled && perspective && view.ambientOcclusion.intensity > 0.0f;
    const bool ssrOn = view.reflections.enabled && perspective && !view.rayTracing.reflections;
    const bool dofOn = view.depthOfField.enabled && perspective && view.depthOfField.maxBlur > 0.0f;
    const bool blurOn = view.motionBlur.enabled && view.motionBlur.shutter > 0.0f && view.motionBlur.samples > 1;
    // Many instances: the depth pre-pass pays for itself - occlusion culling of the lit passes against it, and the lit
    // passes reuse its depth (each visible pixel shaded once) - so GPU culling turns it on from kOcclusionInstances.
    const bool occlusionPrePass = view.gpuCulling && perspective && view.instances.size() >= kOcclusionInstances && !disableOcclusionPrePass;
    const bool contactOn = view.shadows.contactShadows > 0.0f && perspective && view.hasShadows;
    const bool sharedDepthUsers = view.depthTarget.IsValid() || taa || aoOn || ssrOn || dofOn || blurOn || contactOn;
    const bool wantDepth = sharedDepthUsers || occlusionPrePass;
    const std::string exportDepthName = "3D export depth " + std::to_string(view.target.value);
    const gfx::ImageDesc target{std::uint32_t(std::max(view.width, 1)), std::uint32_t(std::max(view.height, 1)), gfx::Format::RGBA16F};
    auto topologyOf = [&](const Draw3D& d) {
        const auto it = m_meshes.find(d.mesh.value);
        return it == m_meshes.end() ? gfx::Topology::Triangles : it->second.topology;
    };
    auto unlitDraw = [&](const Draw3D& d) { return topologyOf(d) != gfx::Topology::Triangles; };
    const Mat4* shadowVP = &view.shadowViewProjection; // (the cascade being drawn, while the shadow passes run)
    // Draw records (shared by the shadow and lit passes).
    auto record = [&](const Draw3D& d) {
        std::array<float, kRecordFloats> r{};
        const Mat4& vp = viewProj;
        std::copy(d.world.Data(), d.world.Data() + 16, r.begin());
        std::copy(vp.Data(), vp.Data() + 16, r.begin() + 16);
        std::copy(shadowVP->Data(), shadowVP->Data() + 16, r.begin() + 32);
        const Material3D& m = d.material;
        r[48] = SrgbToLinear(m.baseColor.r), r[49] = SrgbToLinear(m.baseColor.g), r[50] = SrgbToLinear(m.baseColor.b), r[51] = m.baseColor.a;
        r[52] = m.metallic, r[53] = m.roughness, r[54] = m.normalScale, r[55] = m.occlusionStrength;
        r[56] = m.emissive.x, r[57] = m.emissive.y, r[58] = m.emissive.z, r[59] = m.unlit || unlitDraw(d) ? 1.0f : 0.0f; // (lines / points: unlit)
        r[60] = m.alphaCutoff, r[61] = m.alpha == Material3D::Alpha::Mask ? 1.0f : -(m.heightTexture.IsValid() ? std::max(m.heightScale, 0.0f) : 0.0f), // (> 0: mask; else minus the parallax depth)
                r[62] = float(d.firstInstance);
        // The lit vertex moves the shadow lookup along the normal (VAT draws: 0): at least 1.5 shadow texels (the map
        // covers ~2 x shadows.distance), else curved surfaces shadow themselves in bands ("onion layers").
        r[63] = std::max(view.shadows.normalBias, 3.0f * view.shadows.distance / float(std::max(view.shadows.resolution, 1)));
        if (d.vat) { r[63] = 0.0f, r[79] = float(std::min(d.vat->vertexCount, 65535u)) + float(std::min(d.vat->frameCount, 255u)) * 65536.0f; }
        if (m.toon.enabled || m.toon.hull) { // toon values (toon passes read 64..76 instead of the PBR extensions)
            const ToonShading& t = m.toon;
            r[64] = t.shadeTint.x, r[65] = t.shadeTint.y, r[66] = t.shadeTint.z, r[67] = t.border;
            r[68] = t.rimColor.x, r[69] = t.rimColor.y, r[70] = t.rimColor.z, r[71] = t.rimPower;
            r[72] = t.terminatorColor.x, r[73] = t.terminatorColor.y, r[74] = t.terminatorColor.z, r[75] = t.blur;
            r[76] = t.outlineWidth;
        } else if (m.pbr.Any()) { // PBR extensions (read by extended passes only)
            const PbrExtensions& x = m.pbr;
            const float f = (x.ior - 1.0f) / (x.ior + 1.0f);
            r[64] = x.clearcoat, r[65] = x.clearcoatRoughness, r[66] = x.sheenRoughness, r[67] = x.transmission;
            r[68] = x.sheenColor.x, r[69] = x.sheenColor.y, r[70] = x.sheenColor.z, r[71] = x.specular;
            r[72] = std::min(f * f * x.specularColor.x, 1.0f) * x.specular, r[73] = std::min(f * f * x.specularColor.y, 1.0f) * x.specular;
            r[74] = std::min(f * f * x.specularColor.z, 1.0f) * x.specular, r[75] = x.diffuseTransmission;
            const float depth = x.attenuationDistance > 0 ? x.thickness / x.attenuationDistance : 0.0f;
            r[76] = std::pow(x.attenuationColor.x, depth), r[77] = std::pow(x.attenuationColor.y, depth), r[78] = std::pow(x.attenuationColor.z, depth);
        }
        return r;
    };
    static_assert(kRecordFloats == 80, "GfxScene3D::FrameRecords holds 80-float records");
    std::vector<std::array<float, kRecordFloats>>& records = FrameRecords(); // stable storage for the passes' spans (pooled across frames)
    std::size_t chunks = 0; // instanced draws of more than 65535 copies take one record per 65535
    for (const Draw3D& d : view.draws) { chunks += d.instanceCount > 65535 ? (d.instanceCount - 1) / 65535 : 0; }
    for (const Draw3D& d : view.shadowCasters) { chunks += d.instanceCount > 65535 ? (d.instanceCount - 1) / 65535 : 0; }
    const int cascadeCount = view.shadowCascades.size() > 1 ? int(std::min<std::size_t>(view.shadowCascades.size(), 4)) : 1;
    records.reserve(2 * (view.draws.size() + chunks) + std::size_t(cascadeCount) * (view.shadowCasters.size() + chunks)); // x2: toon outlines add a copy per draw; one set per shadow cascade (spans into records must not move)
    // Instanced draws' world matrices (DrawInstanced), uploaded once per view; vertex programs read them by instance.
    gfx::StorageBuffer instanceBuffer{};
    if (!view.instances.empty()) {
        instanceBuffer = f.Storage("3D instances " + std::to_string(view.target.value), std::uint32_t(view.instances.size() * 16),
                                   std::span(reinterpret_cast<const std::uint32_t*>(view.instances.data()->Data()), view.instances.size() * 16), m_frame);
    }
    const gfx::StorageBuffer instanceBuffers[] = {instanceBuffer};
    // VAT crowds: the instances' frame offsets (per view) and each clip's frames (uploaded once per clip id)
    gfx::StorageBuffer frameBuffer{};
    if (!view.instanceFrames.empty()) {
        frameBuffer = f.Storage("3D instance frames " + std::to_string(view.target.value), std::uint32_t(view.instanceFrames.size()),
                                std::span(reinterpret_cast<const std::uint32_t*>(view.instanceFrames.data()), view.instanceFrames.size()), m_frame);
    }
    auto vatBuffers = [&](const VatClip& c) {
        const gfx::StorageBuffer clip = f.Storage("3D vat " + std::to_string(c.id), std::uint32_t(c.data.size()),
                                                  std::span(reinterpret_cast<const std::uint32_t*>(c.data.data()), c.data.size()), c.id);
        return std::vector<gfx::StorageBuffer>{instanceBuffer, frameBuffer, clip};
    };
    // GPU skinning: the view's joint matrices (16 floats each), uploaded each frame - instead of every skinned vertex
    auto gpuSkin = [&](const Draw3D& d) {
        const auto it = m_meshes.find(d.mesh.value);
        return it != m_meshes.end() && GpuSkinned(it->second, d, view);
    };
    gfx::StorageBuffer jointBuffer{};
    if (!view.joints.empty() && (std::any_of(view.draws.begin(), view.draws.end(), gpuSkin) || std::any_of(view.shadowCasters.begin(), view.shadowCasters.end(), gpuSkin))) {
        jointBuffer = f.Storage("3D joints " + std::to_string(view.target.value), std::uint32_t(view.joints.size() * 16),
                                std::span(reinterpret_cast<const std::uint32_t*>(view.joints.data()->Data()), view.joints.size() * 16), m_frame);
    }
    const gfx::StorageBuffer jointBuffers[] = {jointBuffer};
    // Pushes a draw: plain, or its instanced copies in chunks of 65535 (record float 62 = the chunk's first instance).
    auto pushDraw = [&](std::vector<gfx::MeshDraw>& out, const Draw3D& d, const Mesh& mesh, std::span<const float> v, bool perFrame, bool skin = false) {
        const auto& r = records.back();
        const std::uint64_t meshKey = d.mesh.value | (skin ? 1ull << 40 : 0); // (the skinned layout is another buffer than the plain one)
        gfx::MeshDraw md{meshKey, perFrame ? m_frame : mesh.version, v, 0, 0, std::span<const float>(r.data(), r.size()), std::span<const std::uint32_t>(mesh.indices)};
        if (d.instanceCount == 0) { out.push_back(md); return; }
        for (std::uint32_t first = 0; first < d.instanceCount; first += 65535) {
            if (first > 0) {
                records.push_back(records.back()), records.back()[62] = float(d.firstInstance + first);
                md.record = std::span<const float>(records.back().data(), records.back().size());
            }
            md.instances = std::min<std::uint32_t>(65535u, d.instanceCount - first);
            out.push_back(md);
        }
    };
    // GPU culling of one instanced draw: a compute step tests each instance's bounding sphere against `fr` (and, with
    // `pyramid`, last frame's depth) and packs the survivors into `out` (from the draw's first instance on), their
    // number into word `word` of `counts`.
    auto CullInstances = [&](const Draw3D& d, const Mesh& mesh, const Frustum& fr, gfx::StorageBuffer out, gfx::StorageBuffer counts, std::uint32_t word,
                             const std::array<Image, 6>* pyramid, const Mat4& pyramidViewProjection, const gfx::ImageDesc& pyramidDesc,
                             gfx::StorageBuffer prevSource = {}, gfx::StorageBuffer prevOut = {}) { // (prev: last frame's matrices, packed into the same slots)
        (void)d.world; // (instanced draws are placed by the instance matrices alone, as ModelMul)
        const Vec3 c{mesh.bounds[0], mesh.bounds[1], mesh.bounds[2]};
        const float radius = mesh.bounds[3] * cullRadiusScale;
        const std::array<float, 4> head{float(d.firstInstance), float(d.instanceCount), float(word), radius}, centre{c.x, c.y, c.z, float(view.instances.size())};
        std::array<std::array<float, 4>, 6> planes{};
        for (int k = 0; k < 6; ++k) { planes[std::size_t(k)] = {fr.planes[k].x, fr.planes[k].y, fr.planes[k].z, fr.planes[k].w}; }
        const bool withPrev = prevSource.IsValid() && prevOut.IsValid();
        std::vector<gfx::StorageBuffer> buffers{instanceBuffer, out, counts};
        if (withPrev) { buffers.push_back(prevSource), buffers.push_back(prevOut); }
        const std::uint32_t width = std::min<std::uint32_t>(d.instanceCount, 1024u), rows = (d.instanceCount + width - 1) / width;
        std::array<std::array<float, 4>, 6> occ{};
        for (int r = 0; r < 4; ++r) { occ[std::size_t(r)] = {pyramidViewProjection.m[0][r], pyramidViewProjection.m[1][r], pyramidViewProjection.m[2][r], pyramidViewProjection.m[3][r]}; }
        occ[4] = {view.projection.m[0][0] * 0.5f, view.projection.m[1][1] * 0.5f, float(pyramidDesc.width), float(pyramidDesc.height)};
        const float farZ = std::fabs(view.projection.m[2][2] + 1.0f) > 1e-6f ? view.projection.m[3][2] / (view.projection.m[2][2] + 1.0f) : 1e9f;
        occ[5] = {farZ, 0, 0, 0};
        const bool occlusion = pyramid != nullptr;
        std::vector<Image> images;
        if (occlusion) { images.assign(pyramid->begin(), pyramid->end()); }
        f.Compute(std::string(occlusion ? "3D cull occlusion" : "3D cull") + (withPrev ? " +prev" : ""), width, rows, images, buffers, [head, centre, planes, occ, occlusion, withPrev](KernelContext& k) {
            const Expr idx = k.ThreadIndex();
            const Expr u = k.Uniform(head), cw = k.Uniform(centre);
            const Expr at = gfx::IMul(gfx::IAdd(gfx::ToInt(u.x()), idx), gfx::Bits(16u));
            const Expr c0 = k.Load(0, at), c1 = k.Load(0, gfx::IAdd(at, gfx::Bits(4u))), c2 = k.Load(0, gfx::IAdd(at, gfx::Bits(8u))), c3 = k.Load(0, gfx::IAdd(at, gfx::Bits(12u)));
            const Expr p = c0 * cw.x() + c1 * cw.y() + c2 * cw.z() + c3;
            const Expr r = u.w() * Sqrt(Max(Max(Dot3(c0, c0), Dot3(c1, c1)), Dot3(c2, c2)));
            Expr inside = Less(gfx::ToFloat(idx), u.y());
            for (const auto& pl : planes) {
                const Expr plane = k.Uniform(pl);
                inside = inside * Less(r * -1.0f, Dot3(plane, p) + plane.w());
            }
            if (occlusion) { // hidden behind last frame's depth (its pyramid level where the sphere spans <= 2 texels)
                const Expr hp = Combine(p.x(), p.y(), p.z(), Expr(1.0f));
                const std::array<Expr, 4> row{k.Uniform(occ[0]), k.Uniform(occ[1]), k.Uniform(occ[2]), k.Uniform(occ[3])};
                const Expr proj = k.Uniform(occ[4]);
                const Expr w = Dot4(row[3], hp), nearest = w - r;
                const Expr iw = 1.0f / Max(w, Expr(1e-4f));
                const Expr cu = Dot4(row[0], hp) * iw * 0.5f + 0.5f, cv = 0.5f - Dot4(row[1], hp) * iw * 0.5f;
                const Expr ru = r * proj.x() / Max(nearest, Expr(1e-3f)), rv = r * proj.y() / Max(nearest, Expr(1e-3f));
                const Expr u0 = cu - ru, u1 = cu + ru, v0 = cv - rv, v1 = cv + rv;
                const Expr inside01 = Less(Expr(0.0f), u0) * Less(u1, Expr(1.0f)) * Less(Expr(0.0f), v0) * Less(v1, Expr(1.0f)) * Less(Expr(0.05f), nearest);
                const Expr spanPx = Max((u1 - u0) * proj.z(), (v1 - v0) * proj.w());
                // level l has 2^(l+3)-pixel texels: the first whose texel is at least the span, so the 4 corners see every texel
                const Expr level = Clamp(Floor(Log(Max(spanPx, Expr(1.0f))) * 1.442695f) + 1.0f - 3.0f, Expr(0.0f), Expr(5.0f));
                Expr farthest = Expr(0.0f);
                for (int l = 0; l < 6; ++l) {
                    Expr m = Expr(0.0f);
                    for (const auto& [x, y] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{0, 1}, std::pair{1, 1}}) {
                        m = Max(m, k.SampleNearest(l, Combine(x ? u1 : u0, y ? v1 : v0, 0.0f, 0.0f)).x());
                    }
                    farthest = farthest + m * Less(Abs(level - float(l)), Expr(0.5f));
                }
                const Expr fits = Less(spanPx, Exp((level + 3.0f) * 0.6931472f) + 0.5f); // (bigger than a 1/256 texel: not tested)
                // (spheres reaching the far plane: never - the depth there is clipped / pushed differently per pass)
                const Expr beforeFar = Less(w + r, k.Uniform(occ[5]).x() * 0.98f);
                const Expr hidden = inside01 * fits * beforeFar * Less(farthest * 1.01f + 0.05f, nearest);
                inside = inside * (1.0f - hidden);
            }
            // Each kept instance writes the slot the atomic counter gave it alone; culled ones drop their stores (an index
            // past the buffer: they used to share one spare slot, a harmless but real race the memory checker found).
            k.DisjointWrites(1), k.DisjointWrites(4);
            const Expr slot = k.Atomic(gfx::AtomicOp::Add, 2, gfx::ToInt(u.z()), gfx::ToInt(inside));
            const Expr dst = Select(inside - 0.5f, gfx::IMul(gfx::ToInt(u.x() + gfx::ToFloat(slot)), gfx::Bits(16u)), gfx::Bits(0x0FFFFFF0u));
            k.Store(1, dst, c0), k.Store(1, gfx::IAdd(dst, gfx::Bits(4u)), c1), k.Store(1, gfx::IAdd(dst, gfx::Bits(8u)), c2);
            if (withPrev) {
                for (std::uint32_t c = 0; c < 4; ++c) { k.Store(4, gfx::IAdd(dst, gfx::Bits(c * 4)), k.Load(3, gfx::IAdd(at, gfx::Bits(c * 4)))); }
            }
            return k.Store(1, gfx::IAdd(dst, gfx::Bits(12u)), c3);
        });
    };
    // 1. Shadow map: depth of the casters seen from the sun.
    Image shadowMap{};
    const int shadowSize = std::clamp(view.shadows.resolution, 256, 2048);
    // One map per cascade (or the one map); each cached on its own.
    auto renderShadowMap = [&](const Mat4& lightViewProjection, int mapSize, const std::string& shadowName, ShadowCache& cache) -> Image {
        Image shadowMap{};
        shadowVP = &lightViewProjection;
        // The shadow map only changes when a caster, a caster's mesh or the light does: hash what the shadow pass reads
        // (mesh, its version, world matrix, light view-projection - not the camera) and reuse last frame's map when it
        // is the same (static scenes: no shadow pass at all; it was ~1/3 of Sponza's GPU frame on an M1).
        std::vector<gfx::MeshDraw> draws, instancedDraws, skinDraws;
        std::vector<std::pair<const Draw3D*, const Mesh*>> instancedCasters; // (parallel to instancedDraws when each is one chunk)
        std::map<const VatClip*, std::vector<gfx::MeshDraw>> vatDraws;
        std::uint64_t key = 0xcbf29ce484222325ull ^ std::uint64_t(mapSize);
        auto mix = [&](std::uint64_t v) { key = (key ^ v) * 0x100000001b3ull; };
        bool dynamic = false;
        for (const Draw3D& d : view.shadowCasters) {
            const auto it = m_meshes.find(d.mesh.value);
            if (it == m_meshes.end() || it->second.topology != gfx::Topology::Triangles) { continue; } // (lines / points cast none)
            records.push_back(record(d));
            const auto& r = records.back();
            if (GpuSkinned(it->second, d, view)) { // (joints move every frame: never a cached map)
                records.back()[79] = float(d.firstJoint);
                pushDraw(skinDraws, d, it->second, it->second.skinVertices, false, true), dynamic = true;
                continue;
            }
            const std::span<const float> v = Vertices(it->second, d, view);
            const bool perFrame = v.data() != it->second.vertices.data();
            dynamic = dynamic || perFrame; // skinned / morphing: changes every frame
            mix(d.mesh.value), mix(it->second.version);
            for (int k : {0, 32}) {
                for (int c = 0; c < 16; ++c) { mix(std::bit_cast<std::uint32_t>(r[std::size_t(k + c)])); }
            }
            if (d.instanceCount > 0) { // their matrices too
                mix(d.instanceCount);
                for (std::uint32_t c = 0; c < d.instanceCount; ++c) { mix(std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(view.instances[d.firstInstance + c].Data()), 64))); }
            }
            if (d.vat) { pushDraw(vatDraws[d.vat], d, it->second, v, perFrame), dynamic = true; continue; } // (animated: redrawn every frame)
            pushDraw(d.instanceCount > 0 ? instancedDraws : draws, d, it->second, v, perFrame);
            if (d.instanceCount > 0) { instancedCasters.push_back({&d, &it->second}); }
        }
        const gfx::ImageDesc shadowDesc{std::uint32_t(mapSize), std::uint32_t(mapSize), gfx::Format::RGBA8};
        const bool reuse = !dynamic && cache.valid && cache.key == key && m_frame - cache.frame < 256; // (refreshed now and then: cheap safety)
        if (reuse) {
            shadowMap = f.History(shadowName, shadowDesc);
            draws.clear(), instancedDraws.clear(); // (their records stay unused)
        }
        gfx::MeshPass p{.vertexFloats = kVertexFloats, .instanceFloats = kRecordFloats, .vertex = &ShadowVertex(), .varyings = 1,
                        .fragment = &ShadowFragment(), .draws = draws, .clear = {1, 1, 1, 1}, .cull = gfx::Cull::None};
        p.depth = shadowName; // (shared with the instanced casters' pass)
        if (!reuse) {
            shadowMap = f.RasterMeshes("3D shadow map", shadowDesc, p); // depth packed: ShadowFragment
            if (!instancedDraws.empty()) {
                // GPU culling against the light's frustum (each caster one chunk: <= 65535 instances)
                const bool cull = view.gpuCulling && instanceBuffer.IsValid() && instancedCasters.size() == instancedDraws.size() &&
                                  std::all_of(instancedCasters.begin(), instancedCasters.end(), [](const auto& c) { return c.first->instanceCount <= 65535; });
                std::vector<gfx::StorageBuffer> shadowBuffers(std::begin(instanceBuffers), std::end(instanceBuffers));
                if (cull) {
                    const std::uint32_t n = std::uint32_t(instancedCasters.size());
                    const gfx::StorageBuffer out = f.Storage(shadowName + " culled", std::uint32_t(view.instances.size() * 16 + 16));
                    const gfx::StorageBuffer counts = f.Storage(shadowName + " counts", n, KeepWords(std::vector<std::uint32_t>(n, 0u)), m_frame);
                    const Frustum lightFrustum = Frustum::FromMatrix(lightViewProjection);
                    for (std::uint32_t k = 0; k < n; ++k) {
                        CullInstances(*instancedCasters[k].first, *instancedCasters[k].second, lightFrustum, out, counts, k, nullptr, Mat4{}, shadowDesc);
                        instancedDraws[k].countWord = k;
                    }
                    shadowBuffers = {out, counts}, p.countBuffer = 1;
                }
                p.vertex = &ShadowVertex(true), p.draws = instancedDraws, p.buffers = shadowBuffers, p.base = shadowMap, p.clearDepth = false;
                shadowMap = f.RasterMeshes("3D shadow map (instanced)", shadowDesc, p);
                p.countBuffer = -1;
            }
            if (!skinDraws.empty()) { // GPU-skinned casters
                p.vertexFloats = kSkinVertexFloats, p.vertex = &ShadowVertex(false, false, true), p.draws = skinDraws, p.buffers = jointBuffers;
                p.base = shadowMap, p.clearDepth = false;
                shadowMap = f.RasterMeshes("3D shadow map (skinned)", shadowDesc, p);
                p.vertexFloats = kVertexFloats;
            }
            for (auto& [clip, list] : vatDraws) { // vertex-animated crowds
                const std::vector<gfx::StorageBuffer> b = vatBuffers(*clip);
                p.vertex = &ShadowVertex(true, true), p.draws = list, p.buffers = b, p.base = shadowMap, p.clearDepth = false;
                shadowMap = f.RasterMeshes("3D shadow map (vat)", shadowDesc, p);
            }
            f.StoreHistory(shadowName, shadowMap);
            cache = {key, m_frame, !dynamic};
            ++m_passes;
        }
        shadowVP = &view.shadowViewProjection;
        return shadowMap;
    };
    std::array<float, 2> atlasTexel{0, 0}; // (cascades: one texel of the 2x2 atlas)
    if (view.hasShadows && !view.shadowCasters.empty() && (!view.rayTracing.shadows || view.rayTracing.hybridShadows)) { // (all-ray shadows need no map)
        const std::string base = "3D shadow " + std::to_string(view.target.value);
        if (cascadeCount == 1) {
            shadowMap = renderShadowMap(view.shadowViewProjection, shadowSize, base, m_shadowCache[std::uint64_t(view.target.value) << 3]);
        } else { // each cascade at half the size, then one 2x2 atlas (the lit pass picks a quadrant: one lookup path)
            const int cascadeSize = std::max(shadowSize / 2, 128);
            Image maps[4];
            for (int c = 0; c < cascadeCount; ++c) {
                maps[c] = renderShadowMap(view.shadowCascades[std::size_t(c)].viewProjection, cascadeSize, base + " cascade " + std::to_string(c),
                                          m_shadowCache[(std::uint64_t(view.target.value) << 3) | std::uint64_t(c + 1)]);
            }
            for (int c = cascadeCount; c < 4; ++c) { maps[c] = maps[0]; }
            const std::uint32_t cs = std::uint32_t(cascadeSize);
            shadowMap = f.Kernel(base + " atlas", {maps[0], maps[1], maps[2], maps[3]}, {2 * cs, 2 * cs, gfx::Format::RGBA8}, [cs](KernelContext& k) {
                const Expr p = k.Pixel() - 0.5f;
                const Expr right = Less(Expr(float(cs) - 0.5f), p.x()), lower = Less(Expr(float(cs) - 0.5f), p.y());
                const Expr local = Combine(p.x() - right * float(cs), p.y() - lower * float(cs), 0.0f, 0.0f);
                const Expr a = k.Texel(0, local), b = k.Texel(1, local), c = k.Texel(2, local), d = k.Texel(3, local);
                return Select(lower - 0.5f, Select(right - 0.5f, d, c), Select(right - 0.5f, b, a));
            });
            atlasTexel = {1.0f / float(2 * cs), 0.0f};
        }
    }
    // 1b. Spot / point light shadows: every tile drawn into one atlas (4 x 4 tiles), sharing one depth buffer; each
    //     tile's passes keep their fragments inside it (LocalShadowFragment). Redrawn every frame (lights move).
    Image localAtlas{};
    const std::uint32_t localTile = std::uint32_t(std::clamp(view.shadows.localResolution, 128, 1024));
    std::vector<std::array<float, kRecordFloats>>& localRecords = FrameRecords();
    if (!view.localShadows.empty() && !view.localShadowCasters.empty()) {
        std::size_t localChunks = 0;
        for (const Draw3D& d : view.localShadowCasters) { localChunks += d.instanceCount > 65535 ? (d.instanceCount - 1) / 65535 + 1 : 1; }
        localRecords.reserve(view.localShadows.size() * localChunks);
        const gfx::ImageDesc atlasDesc{4 * localTile, 4 * localTile, gfx::Format::RGBA8};
        const std::string depthName = "3D local shadow depth " + std::to_string(view.target.value);
        for (std::size_t t = 0; t < view.localShadows.size(); ++t) {
            const View3D::LocalShadow& ls = view.localShadows[t];
            const float col = float(t % 4), row = float(t / 4);
            std::vector<gfx::MeshDraw> plainDraws, instancedDraws, skinDraws;
            std::vector<std::pair<const Draw3D*, const Mesh*>> instancedCasters; // (parallel to instancedDraws when each is one chunk)
            std::map<const VatClip*, std::vector<gfx::MeshDraw>> vatLists;
            shadowVP = &ls.viewProjection;
            const Frustum tileFrustum = Frustum::FromMatrix(ls.viewProjection);
            for (const Draw3D& d : view.localShadowCasters) {
                const auto it = m_meshes.find(d.mesh.value);
                if (it == m_meshes.end() || it->second.topology != gfx::Topology::Triangles) { continue; }
                if (d.instanceCount == 0 && !d.vat && !it->second.skinned) { // plain casters outside this tile's frustum: skipped (CPU)
                    const std::array<float, 4>& b = it->second.bounds;
                    const Vec3 c = d.world.TransformPoint({b[0], b[1], b[2]});
                    const float scale = std::max({Vec3{d.world.m[0][0], d.world.m[0][1], d.world.m[0][2]}.Length(), Vec3{d.world.m[1][0], d.world.m[1][1], d.world.m[1][2]}.Length(),
                                                  Vec3{d.world.m[2][0], d.world.m[2][1], d.world.m[2][2]}.Length()});
                    bool outside = false;
                    for (const Vec4& pl : tileFrustum.planes) { outside = outside || pl.x * c.x + pl.y * c.y + pl.z * c.z + pl.w < -b[3] * scale; }
                    if (outside) { continue; }
                }
                std::array<float, kRecordFloats> r = record(d);
                r[56] = 0.25f, r[57] = -1.0f + (2.0f * col + 1.0f) / 4.0f, r[58] = -1.0f + (2.0f * row + 1.0f) / 4.0f;
                const bool skin = gpuSkin(d);
                if (skin) { r[79] = float(d.firstJoint); }
                localRecords.push_back(r);
                const auto& rr = localRecords.back();
                const std::span<const float> v = skin ? std::span<const float>(it->second.skinVertices) : Vertices(it->second, d, view);
                const bool perFrame = !skin && v.data() != it->second.vertices.data();
                gfx::MeshDraw md{d.mesh.value | (skin ? 1ull << 40 : 0), perFrame ? m_frame : it->second.version, v, 0, 0, std::span<const float>(rr.data(), rr.size()),
                                 std::span<const std::uint32_t>(it->second.indices)};
                std::vector<gfx::MeshDraw>& list = d.vat ? vatLists[d.vat] : skin ? skinDraws : d.instanceCount > 0 ? instancedDraws : plainDraws;
                if (d.instanceCount == 0) { list.push_back(md); continue; }
                if (!d.vat) { instancedCasters.push_back({&d, &it->second}); }
                for (std::uint32_t first = 0; first < d.instanceCount; first += 65535) {
                    if (first > 0) {
                        localRecords.push_back(localRecords.back()), localRecords.back()[62] = float(d.firstInstance + first);
                        md.record = std::span<const float>(localRecords.back().data(), localRecords.back().size());
                    }
                    md.instances = std::min<std::uint32_t>(65535u, d.instanceCount - first);
                    list.push_back(md);
                }
            }
            shadowVP = &view.shadowViewProjection;
            gfx::MeshPass p{.vertexFloats = kVertexFloats, .instanceFloats = kRecordFloats, .varyings = 1, .fragment = &LocalShadowFragment(), .clear = {1, 1, 1, 1},
                            .cull = gfx::Cull::None};
            p.depth = depthName;
            auto run = [&](const std::vector<gfx::MeshDraw>& list, const gfx::KernelGraph& vertex, std::span<const gfx::StorageBuffer> buffers, std::uint32_t floats) {
                if (list.empty()) { return; }
                p.vertex = &vertex, p.draws = list, p.buffers = buffers, p.vertexFloats = floats;
                p.base = localAtlas, p.clearDepth = !localAtlas.IsValid();
                localAtlas = f.RasterMeshes("3D local shadows", atlasDesc, p);
            };
            run(plainDraws, LocalShadowVertex(false, false, false), {}, kVertexFloats);
            // instanced casters: culled per instance on the GPU against this tile's frustum (each caster one chunk)
            if (!instancedDraws.empty() && view.gpuCulling && instanceBuffer.IsValid() && instancedCasters.size() == instancedDraws.size() &&
                std::all_of(instancedCasters.begin(), instancedCasters.end(), [](const auto& c) { return c.first->instanceCount <= 65535; })) {
                const std::uint32_t n = std::uint32_t(instancedCasters.size());
                const std::string tag = depthName + " tile " + std::to_string(t);
                const gfx::StorageBuffer out = f.Storage(tag + " culled", std::uint32_t(view.instances.size() * 16 + 16));
                const gfx::StorageBuffer counts = f.Storage(tag + " counts", n, KeepWords(std::vector<std::uint32_t>(n, 0u)), m_frame);
                for (std::uint32_t k = 0; k < n; ++k) {
                    CullInstances(*instancedCasters[k].first, *instancedCasters[k].second, tileFrustum, out, counts, k, nullptr, Mat4{}, atlasDesc);
                    instancedDraws[k].countWord = k;
                }
                const gfx::StorageBuffer culledBuffers[] = {out, counts};
                p.countBuffer = 1;
                run(instancedDraws, LocalShadowVertex(true, false, false), culledBuffers, kVertexFloats);
                p.countBuffer = -1;
            } else {
                run(instancedDraws, LocalShadowVertex(true, false, false), instanceBuffers, kVertexFloats);
            }
            run(skinDraws, LocalShadowVertex(false, false, true), jointBuffers, kSkinVertexFloats);
            for (auto& [clip, list] : vatLists) {
                const std::vector<gfx::StorageBuffer> b = vatBuffers(*clip);
                run(list, LocalShadowVertex(true, true, false), b, kVertexFloats);
            }
        }
        ++m_passes;
    }
    // 2. Light uniforms for the lit passes.
    auto linear = [](Color c, float k) { return std::array<float, 4>{SrgbToLinear(c.r) * k, SrgbToLinear(c.g) * k, SrgbToLinear(c.b) * k, 0.0f}; };
    LightUniforms L;
    L.camera = {view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z, 0};
    L.sky = linear(view.ambientSky, 1.0f), L.ground = linear(view.ambientGround, 1.0f);
    const float soft = std::max(view.shadows.softness, 0.0f);
    L.shadow = {shadowMap.IsValid() ? 1.0f : 0.0f, 1.0f / float(shadowSize), view.shadowDepthBias,
                shadowMap.IsValid() && soft > 0.0f && view.shadowExtent > 0.0f ? soft * view.shadowDepthRange / view.shadowExtent : 0.0f}; // (plus the normal offset in the lit vertex)
    if (shadowMap.IsValid() && cascadeCount > 1) {
        L.shadow[1] = atlasTexel[0];
        for (int c = 0; c < cascadeCount; ++c) {
            const View3D::ShadowCascade& sc = view.shadowCascades[std::size_t(c)];
            for (int r = 0; r < 4; ++r) { L.cascades.push_back({sc.viewProjection.m[0][r], sc.viewProjection.m[1][r], sc.viewProjection.m[2][r], sc.viewProjection.m[3][r]}); }
            L.cascades.push_back({sc.depthBias, sc.normalBias, (c & 1) ? 0.5f : 0.0f, (c & 2) ? 0.5f : 0.0f});
            L.cascades.push_back({soft > 0.0f && sc.extent > 0.0f ? soft * sc.depthRange / sc.extent * 0.5f : 0.0f, 0, 0, 0}); // (x 0.5: a quarter of the atlas)
        }
    }
    bool sunAssigned = false;
    // Up to 8 lights shade through uniforms (unrolled per light). With more, those 8 are the directional and the
    // shadow-casting ones (in order) and every other spot / point light goes to the clustered path below.
    const bool sweeping = view.radiance.enabled && view.radiance.nx > 0 && view.radiance.ny > 0 && view.radiance.nz > 0 && view.radiance.ny * view.radiance.nz <= 1024;
    const bool clustered = !sweeping && view.lights.size() > 8 && perspective;
    std::vector<int> uniformIndex(view.lights.size(), -1); // view light -> L index
    std::vector<const Light3D*> clusterLights;
    std::vector<const Light3D*> sweptLights; // (radiance sweeping: every spot / point light goes through the grid)
    for (std::size_t li = 0; li < view.lights.size(); ++li) {
        const Light3D& l = view.lights[li];
        if (sweeping && l.type != Light3D::Type::Directional) { sweptLights.push_back(&l); continue; }
        const bool keep = !clustered || l.type == Light3D::Type::Directional || l.shadows;
        if (!keep || L.pos.size() == 8) {
            if (clustered && l.type != Light3D::Type::Directional && clusterLights.size() < 1024) { clusterLights.push_back(&l); }
            continue;
        }
        uniformIndex[li] = int(L.pos.size());
        const Vec3 d = l.direction.Normalized();
        L.pos.push_back({l.position.x, l.position.y, l.position.z, float(int(l.type))});
        L.dir.push_back({d.x, d.y, d.z, l.range});
        auto c = linear(l.color, l.intensity);
        const bool casts = (shadowMap.IsValid() || view.rayTracing.shadows) && !sunAssigned && l.type == Light3D::Type::Directional && l.shadows;
        c[3] = casts ? 1.0f : 0.0f;
        sunAssigned |= casts;
        L.colour.push_back(c);
        L.cone.push_back({std::cos(l.innerCone), std::cos(l.outerCone), 0, 0});
    }
    if (localAtlas.IsValid()) { // tiles per shaded light, in light order (the front end made them in that order)
        L.localTiles.assign(L.pos.size(), 0);
        for (std::size_t t = 0; t < view.localShadows.size(); ++t) {
            const View3D::LocalShadow& ls = view.localShadows[t];
            const int at = ls.light < uniformIndex.size() ? uniformIndex[ls.light] : -1;
            if (at < 0) { continue; }
            ++L.localTiles[std::size_t(at)];
            for (int r = 0; r < 4; ++r) { L.local.push_back({ls.viewProjection.m[0][r], ls.viewProjection.m[1][r], ls.viewProjection.m[2][r], ls.viewProjection.m[3][r]}); }
            L.local.push_back({ls.depthBias, ls.normalBias, float(t % 4) * 0.25f, float(t / 4) * 0.25f});
        }
        L.local.push_back({0.25f, 1.0f / float(4 * localTile), 0.0f, 0.0f});
    }
    // Atmosphere: the sky table (CPU, from the first directional light), the sun dimmed by the air, the ambient
    // colours from the sky; used by the sky background below and the lit passes' aerial perspective.
    Image skyLut{};
    AtmosphereUse atmosphereUse;
    std::array<std::array<float, 4>, 3> skyUniforms{};
    std::array<float, 4> sunDisk{};
    Image starMap{};
    std::array<std::array<float, 4>, 6> nightUniforms{}; // equatorial rows 0-2 (columns of world -> equatorial), (stars x night, zenith depth rgb), (moon dir, cos radius), (moon radiance rgb, umbra)
    if (view.atmosphere.enabled && perspective) {
        const auto sun = std::find_if(view.lights.begin(), view.lights.end(), [](const Light3D& l) { return l.type == Light3D::Type::Directional; });
        const Light3D fallback = Light3D::Sun({0.3f, -1.0f, 0.2f}, Color::White(), 3.0f);
        const Light3D& l = sun != view.lights.end() ? *sun : fallback;
        const auto c = linear(l.color, l.intensity);
        AtmosphereBake& bake = m_atmospheres[view.target.value];
        BakeAtmosphere(view.atmosphere, l.direction, {c[0], c[1], c[2]}, view.atmosphere.altitude + view.cameraPosition.y, bake);
        skyLut = f.Texture("3D sky " + std::to_string(view.target.value), gfx::ImageDesc{AtmosphereBake::kWidth, AtmosphereBake::kHeight, gfx::Format::RGBA16F}, bake.skyView, bake.version);
        if (sun != view.lights.end()) {
            const int at = uniformIndex[std::size_t(sun - view.lights.begin())];
            if (at >= 0) { for (int k = 0; k < 3; ++k) { L.colour[std::size_t(at)][std::size_t(k)] *= bake.sunTransmittance[std::size_t(k)]; } }
        }
        if (view.atmosphere.ambient) {
            L.sky = {bake.ambientSky[0], bake.ambientSky[1], bake.ambientSky[2], 0};
            L.ground = {bake.ambientGround[0], bake.ambientGround[1], bake.ambientGround[2], 0};
        }
        const Vec3 towards = (l.direction * -1.0f).Normalized();
        const float flat = std::sqrt(towards.x * towards.x + towards.z * towards.z);
        const std::array<float, 4> horizontal = flat > 1e-5f ? std::array<float, 4>{towards.x / flat, towards.z / flat, 0, 0} : std::array<float, 4>{1, 0, 0, 0};
        atmosphereUse.uniforms = {std::array<float, 4>{towards.x, towards.y, towards.z, std::max(view.atmosphere.aerialScale, 0.0f)}, horizontal,
                                  std::array<float, 4>{bake.extinction[0], bake.extinction[1], bake.extinction[2], 0}};
        // the sun's disk: its illuminance spread over the (enlarged) disk's solid angle, dimmed by the air
        const float radius = 0.00465f * std::max(view.atmosphere.sunDiskScale, 0.1f), cosR = std::cos(radius);
        const float perSolidAngle = 3.14159265f / (2.0f * 3.14159265f * (1.0f - cosR));
        sunDisk = {c[0] * bake.sunTransmittance[0] * perSolidAngle, c[1] * bake.sunTransmittance[1] * perSolidAngle, c[2] * bake.sunTransmittance[2] * perSolidAngle, cosR};
        if (view.atmosphere.nightSky) {
            int sw = 0, sh = 0;
            const std::vector<float>& stars = StarMap(sw, sh);
            starMap = f.Texture("3D stars", gfx::ImageDesc{std::uint32_t(sw), std::uint32_t(sh), gfx::Format::RGBA16F}, stars, 1);
            const float* m = view.atmosphere.equatorialToWorld;
            for (int j = 0; j < 3; ++j) { nightUniforms[std::size_t(j)] = {m[j], m[3 + j], m[6 + j], 0}; } // (R^T rows: world -> equatorial)
            const float sunAltitude = std::asin(std::clamp(towards.y, -1.0f, 1.0f)) * 57.29578f;
            const float night = std::clamp((2.0f - sunAltitude) / 14.0f, 0.0f, 1.0f); // (stars fade in from 2 deg above the horizon to 12 below)
            nightUniforms[3] = {night * std::max(view.atmosphere.starBrightness, 0.0f), bake.zenithOpticalDepth[0], bake.zenithOpticalDepth[1], bake.zenithOpticalDepth[2]};
            const Vec3 md = view.atmosphere.moonDirection.Normalized();
            const float mr = view.atmosphere.moonAngularRadius * std::max(view.atmosphere.moonScale, 0.1f);
            nightUniforms[4] = {md.x, md.y, md.z, std::cos(mr)};
            const float u = std::clamp(view.atmosphere.moonInUmbra, 0.0f, 1.0f), albedo = 0.12f;
            const float tint[3] = {1.0f - u * (1.0f - 0.03f), 1.0f - u * (1.0f - 0.008f), 1.0f - u * (1.0f - 0.003f)}; // (in the umbra: dim copper, sunlight bent through Earth's air)
            nightUniforms[5] = {c[0] * albedo * tint[0], c[1] * albedo * tint[1], c[2] * albedo * tint[2], std::sin(mr)};
        }
        const Mat4& vm = view.view;
        const float tanX = 1.0f / view.projection.m[0][0], tanY = 1.0f / view.projection.m[1][1];
        skyUniforms = {std::array<float, 4>{vm.m[0][0] * tanX, vm.m[1][0] * tanX, vm.m[2][0] * tanX, 0}, std::array<float, 4>{vm.m[0][1] * tanY, vm.m[1][1] * tanY, vm.m[2][1] * tanY, 0},
                       std::array<float, 4>{-vm.m[0][2], -vm.m[1][2], -vm.m[2][2], 0}};
    }
    std::vector<std::array<float, 4>> litUniforms = LitUniformValues(L);
    // Clustered lights: a 16 x 9 x 24 grid over the view (slices logarithmic in depth); each cluster lists the lights
    // whose spheres reach it (CPU: conservative screen boxes + depth ranges; at most 64 a cluster). Buffers: lights
    // (16 floats each: position + range, direction + type, colour, cos inner / outer), clusters (offset, count per
    // cluster, then the index lists).
    constexpr int kCx = 16, kCy = 9, kCz = 24, kPerCluster = 64;
    gfx::StorageBuffer clusterLightBuffer{}, clusterBuffer{};
    std::array<float, 4> clusterParams{}, clusterRange{};
    if (!clusterLights.empty()) {
        const float nearZ = view.projection.m[3][2] / view.projection.m[2][2];
        const float farZ = std::min(view.projection.m[3][2] / (view.projection.m[2][2] + 1.0f), 1000.0f);
        const float logRange = std::log(farZ / nearZ);
        std::vector<float> lights;
        lights.reserve(clusterLights.size() * 16);
        std::vector<std::vector<std::uint32_t>> cells(std::size_t(kCx * kCy * kCz));
        const Mat4 vp = view.projection * view.view;
        // Many lights: the grid is built on the GPU (one thread per cluster, an exact sphere / cluster-box test over
        // every light, fixed 64-light lists) - the CPU build is per light x covered clusters, slow past a few hundred.
        const bool gpuBuild = clusterLights.size() >= kGpuClusterLights || forceGpuClusters;
        for (std::size_t i = 0; i < clusterLights.size(); ++i) {
            const Light3D& l = *clusterLights[i];
            const Vec3 d = l.direction.Normalized();
            const auto c = linear(l.color, l.intensity);
            lights.insert(lights.end(), {l.position.x, l.position.y, l.position.z, l.range, d.x, d.y, d.z, float(int(l.type)), c[0], c[1], c[2], 0.0f,
                                         std::cos(l.innerCone), std::cos(l.outerCone), 0.0f, 0.0f});
            if (gpuBuild) { continue; }
            const Vec3 centre = view.view.TransformPoint(l.position);
            const float r = l.range, zLo = std::max(-centre.z - r, nearZ), zHi = std::min(-centre.z + r, farZ);
            if (zHi < nearZ || zLo > farZ) { continue; }
            int x0 = 0, x1 = kCx - 1, y0 = 0, y1 = kCy - 1;
            if (-centre.z - r > nearZ) { // in front of the camera: its box's screen bounds
                float nx0 = 1e9f, nx1 = -1e9f, ny0 = 1e9f, ny1 = -1e9f;
                for (int k = 0; k < 8; ++k) {
                    const Vec3 corner = l.position + Vec3{k & 1 ? r : -r, k & 2 ? r : -r, k & 4 ? r : -r};
                    const Vec4 cc = vp * Vec4{corner.x, corner.y, corner.z, 1.0f};
                    const float w = std::max(cc.w, 1e-4f);
                    nx0 = std::min(nx0, cc.x / w), nx1 = std::max(nx1, cc.x / w), ny0 = std::min(ny0, cc.y / w), ny1 = std::max(ny1, cc.y / w);
                }
                if (nx1 < -1.0f || nx0 > 1.0f || ny1 < -1.0f || ny0 > 1.0f) { continue; }
                x0 = std::clamp(int((nx0 * 0.5f + 0.5f) * kCx), 0, kCx - 1), x1 = std::clamp(int((nx1 * 0.5f + 0.5f) * kCx), 0, kCx - 1);
                y0 = std::clamp(int((0.5f - ny1 * 0.5f) * kCy), 0, kCy - 1), y1 = std::clamp(int((0.5f - ny0 * 0.5f) * kCy), 0, kCy - 1); // (row 0 at the top)
            }
            const int z0 = std::clamp(int(std::log(zLo / nearZ) / logRange * kCz), 0, kCz - 1), z1 = std::clamp(int(std::log(zHi / nearZ) / logRange * kCz), 0, kCz - 1);
            for (int z = z0; z <= z1; ++z) {
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        auto& cell = cells[std::size_t((z * kCy + y) * kCx + x)];
                        if (cell.size() < kPerCluster) { cell.push_back(std::uint32_t(i)); }
                    }
                }
            }
        }
        // (the data must outlive Record: f.Storage reads it when the frame runs)
        clusterLightBuffer = f.Storage("3D cluster lights " + std::to_string(view.target.value), std::uint32_t(lights.size()), KeepWords(lights), m_frame);
        if (gpuBuild) {
            constexpr std::uint32_t cellsCount = kCx * kCy * kCz, slots = kPerCluster + 1; // (+1: where misses write)
            clusterBuffer = f.Storage("3D clusters gpu " + std::to_string(view.target.value), cellsCount * (2 + slots));
            const gfx::StorageBuffer buffers[] = {clusterLightBuffer, clusterBuffer};
            const Mat4& vm = view.view;
            const std::array<std::array<float, 4>, 3> rows{std::array<float, 4>{vm.m[0][0], vm.m[1][0], vm.m[2][0], vm.m[3][0]}, std::array<float, 4>{vm.m[0][1], vm.m[1][1], vm.m[2][1], vm.m[3][1]},
                                                       std::array<float, 4>{vm.m[0][2], vm.m[1][2], vm.m[2][2], vm.m[3][2]}};
            const std::array<float, 4> lens{1.0f / view.projection.m[0][0], 1.0f / view.projection.m[1][1], nearZ, logRange / float(kCz)};
            const std::array<float, 4> counts{float(clusterLights.size()), 0, 0, 0};
            f.Compute("3D cluster build", kCx * kCy, kCz, {}, buffers, [rows, lens, counts](KernelContext& k) {
                const Expr id = k.ThreadId(); // (x: cell x + 16 y, y: slice)
                const Expr cx = gfx::ToFloat(gfx::IMod(id.x(), gfx::Bits(std::uint32_t(kCx)))), cy = Floor(gfx::ToFloat(id.x()) * (1.0f / kCx)), cz = gfx::ToFloat(id.y());
                const Expr L = k.Uniform(lens), n = k.Uniform(counts).x();
                const Expr r0 = k.Uniform(rows[0]), r1 = k.Uniform(rows[1]), r2 = k.Uniform(rows[2]);
                // the cluster's view-space box: x / y spans at its far depth (the wider end), depth between its slices
                const Expr d0 = L.z() * Exp(cz * L.w()), d1 = L.z() * Exp((cz + 1.0f) * L.w());
                const Expr nx0 = cx * (2.0f / kCx) - 1.0f, nx1 = (cx + 1.0f) * (2.0f / kCx) - 1.0f;
                const Expr ny0 = 1.0f - (cy + 1.0f) * (2.0f / kCy), ny1 = 1.0f - cy * (2.0f / kCy); // (row 0 at the top)
                const Expr bx0 = Min(nx0 * L.x() * d0, nx0 * L.x() * d1), bx1 = Max(nx1 * L.x() * d0, nx1 * L.x() * d1);
                const Expr by0 = Min(ny0 * L.y() * d0, ny0 * L.y() * d1), by1 = Max(ny1 * L.y() * d0, ny1 * L.y() * d1);
                const Expr cell = gfx::ToInt(cz * float(kCx * kCy) + cy * float(kCx) + cx);
                const Expr list = gfx::IAdd(gfx::Bits(cellsCount * 2), gfx::IMul(cell, gfx::Bits(slots)));
                k.DisjointWrites(1); // (each thread fills its own cell's list and header; misses go to that list's spare slot)
                const Expr found = k.LoopWhile(1024, Expr(0.0f), [&](Expr i, Expr count) {
                    const Expr lp = k.Load(0, gfx::IMul(gfx::ToInt(i), gfx::Bits(16u)));
                    const Expr hp = Combine(lp.x(), lp.y(), lp.z(), Expr(1.0f));
                    const Expr vx = Dot4(r0, hp), vy = Dot4(r1, hp), vz = -Dot4(r2, hp); // (vz: depth in front)
                    const Expr ex = Max(Max(bx0 - vx, vx - bx1), Expr(0.0f)), ey = Max(Max(by0 - vy, vy - by1), Expr(0.0f)), ez = Max(Max(d0 - vz, vz - d1), Expr(0.0f));
                    const Expr hit = Less(ex * ex + ey * ey + ez * ez, lp.w() * lp.w()) * Less(i, n) * Less(count, Expr(float(kPerCluster)));
                    const Expr at = gfx::IAdd(list, gfx::ToInt(Select(hit - 0.5f, count, Expr(float(kPerCluster))))); // (misses: the spare slot)
                    k.StoreWord(1, at, gfx::ToInt(i));
                    return std::pair{count + hit, Less(i + 1.0f, n) - 0.5f};
                });
                k.StoreWord(1, gfx::IMul(cell, gfx::Bits(2u)), list);
                return k.StoreWord(1, gfx::IAdd(gfx::IMul(cell, gfx::Bits(2u)), gfx::Bits(1u)), gfx::ToInt(found));
            });
        } else {
            std::vector<std::uint32_t> words(cells.size() * 2);
            for (std::size_t ci = 0; ci < cells.size(); ++ci) {
                words[ci * 2] = std::uint32_t(words.size()), words[ci * 2 + 1] = std::uint32_t(cells[ci].size());
                words.insert(words.end(), cells[ci].begin(), cells[ci].end());
            }
            clusterBuffer = f.Storage("3D clusters " + std::to_string(view.target.value), std::uint32_t(words.size()), KeepWords(words), m_frame);
        }
        clusterParams = {float(kCx) / float(std::max(view.width, 1)), float(kCy) / float(std::max(view.height, 1)), float(kCz) / logRange, std::log(nearZ)};
        clusterRange = depthRow;
    }
    // Volumetric fog: the froxel grid for this view, read by every lit pass (sun = the shadow-casting directional light)
    // Ray tracing: the view's triangles in a BVH (rebuilt when the scene changes, at most every rebuildFrames frames)
    RtUse rtUse;
    std::vector<std::array<float, 4>> rtUniforms;
    gfx::RtBuffers rtBuffers{};
    gfx::StorageBuffer rtInfo{};
    const RayTracingSettings& rts = view.rayTracing;
    if (rts.shadows || rts.reflections || rts.pathTrace) {
        const std::vector<Draw3D>& rtList = view.rtDraws.empty() ? view.draws : view.rtDraws; // (unculled when the front end gives them)
        std::uint64_t hash = 1469598103934665603ull;
        auto mix = [&](const void* p, std::size_t n) { const auto* b = static_cast<const unsigned char*>(p); for (std::size_t i = 0; i < n; ++i) { hash = (hash ^ b[i]) * 1099511628211ull; } };
        for (const Draw3D& d : rtList) {
            if (d.vat) { // crowds: the BVH holds each instance at its current whole frame (rebuilt as they move on)
                mix(&d.vat->id, sizeof d.vat->id), mix(&d.world, sizeof d.world), mix(&d.firstInstance, 8);
                for (std::uint32_t c = 0; c < d.instanceCount && d.firstInstance + c < view.instanceFrames.size(); ++c) {
                    const auto frame = std::uint32_t(std::max(view.instanceFrames[d.firstInstance + c], 0.0f));
                    mix(&frame, sizeof frame);
                }
                continue;
            }
            mix(&d.mesh, sizeof d.mesh), mix(&d.world, sizeof d.world), mix(&d.firstInstance, 8), mix(&d.jointCount, sizeof d.jointCount);
            mix(&d.material.baseColor, sizeof d.material.baseColor), mix(&d.material.baseColorTexture, sizeof d.material.baseColorTexture), mix(&d.material.emissive, sizeof d.material.emissive);
            if (d.jointCount) { mix(view.joints.data() + d.firstJoint, std::min<std::size_t>(d.jointCount, view.joints.size() - d.firstJoint) * sizeof(Mat4)); }
        }
        mix(view.instances.data(), view.instances.size() * sizeof(Mat4));
        if (hash != m_rt.hash && (m_rt.version == 0 || m_frameCount - m_rt.builtFrame >= std::uint64_t(std::max(rts.rebuildFrames, 1)))) {
            struct Item { float distance; const Draw3D* d; Mat4 world; const float* vatFrame = nullptr; }; // vatFrame: the clip frame's 8 floats per vertex
            std::vector<Item> items;
            for (const Draw3D& d : rtList) {
                const auto it = m_meshes.find(d.mesh.value);
                if (it == m_meshes.end() || it->second.topology != gfx::Topology::Triangles) { continue; }
                const VatClip* vat = d.vat && d.vat->frameCount > 0 && d.vat->data.size() >= std::size_t(d.vat->frameCount) * d.vat->vertexCount * 8 ? d.vat : nullptr;
                if (d.vat && !vat) { continue; }
                auto add = [&](const Mat4& w, std::uint32_t instance) {
                    const float* frame = nullptr;
                    if (vat) { // the whole frame the vertex program blends from (as VatVertex: frames loop)
                        const float at = instance < view.instanceFrames.size() ? std::max(view.instanceFrames[instance], 0.0f) : 0.0f;
                        frame = vat->data.data() + std::size_t(std::uint32_t(at) % vat->frameCount) * vat->vertexCount * 8;
                    }
                    items.push_back({(w.TransformPoint({}) - view.cameraPosition).Length(), &d, w, frame});
                };
                if (d.instanceCount == 0) { add(d.world, d.firstInstance); }
                for (std::uint32_t c = 0; c < d.instanceCount && d.firstInstance + c < view.instances.size(); ++c) { add(view.instances[d.firstInstance + c] * d.world, d.firstInstance + c); }
            }
            std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.distance < b.distance; });
            std::vector<Vec3> positions;
            m_rt.info.clear(), m_rt.emissive.clear(), m_rt.textures.clear();
            for (const Item& item : items) {
                const Mesh& mesh = m_meshes[item.d->mesh.value];
                const std::span<const float> v = Vertices(mesh, *item.d, view);
                // Indexed meshes (most): triangles through the index list, not consecutive vertices
                const std::size_t tris = v.empty() ? 0 : mesh.indices.empty() ? v.size() / (kVertexFloats * 3) : mesh.indices.size() / 3;
                auto corner = [&](std::size_t t, int k) {
                    const std::size_t i = mesh.indices.empty() ? t * 3 + std::size_t(k) : mesh.indices[t * 3 + std::size_t(k)];
                    const float* q = &v[std::min(i, v.size() / kVertexFloats - 1) * kVertexFloats];
                    if (item.vatFrame) { // VAT mesh: position.x is the vertex's index into the frame (px py pz nx ny nz 0 0)
                        return item.vatFrame + std::min(std::uint32_t(std::max(q[0], 0.0f)), item.d->vat->vertexCount - 1) * 8;
                    }
                    return q;
                };
                if (positions.size() / 3 + tris > rts.maxTriangles) { continue; }
                const Color c = item.d->material.baseColor;
                float texIndex = -1.0f; // (the base colour texture among the first kRtTextures; later ones: the factor alone)
                if (const TextureId bt = item.d->material.baseColorTexture; bt.IsValid() && !item.vatFrame) {
                    const auto it = std::find(m_rt.textures.begin(), m_rt.textures.end(), bt);
                    if (it != m_rt.textures.end()) { texIndex = float(it - m_rt.textures.begin()); }
                    else if (m_rt.textures.size() < kRtTextures) { texIndex = float(m_rt.textures.size()), m_rt.textures.push_back(bt); }
                }
                for (std::size_t t = 0; t < tris; ++t) {
                    Vec3 p[3];
                    for (int k = 0; k < 3; ++k) {
                        const float* q = corner(t, k);
                        p[k] = item.world.TransformPoint({q[0], q[1], q[2]});
                        positions.push_back(p[k]);
                    }
                    const Vec3 flat = Cross(p[1] - p[0], p[2] - p[0]).Normalized();
                    float info[16] = {SrgbToLinear(c.r), SrgbToLinear(c.g), SrgbToLinear(c.b), 1.0f};
                    for (int k = 0; k < 3; ++k) { // vertex normals: reflections interpolate them (smooth, not faceted)
                        const float* q = corner(t, k);
                        Vec3 nk = item.world.TransformDirection({q[3], q[4], q[5]});
                        nk = nk.Length() > 1e-6f ? nk.Normalized() : flat;
                        info[4 + k * 4] = nk.x, info[5 + k * 4] = nk.y, info[6 + k * 4] = nk.z, info[7 + k * 4] = 0.0f;
                    }
                    info[7] = std::clamp(item.d->material.metallic, 0.0f, 1.0f), info[11] = std::clamp(item.d->material.roughness, 0.02f, 1.0f); // (the normals' w: the path tracer's lobes)
                    for (float x : info) { m_rt.info.push_back(std::bit_cast<std::uint32_t>(x)); }
                    const Vec3 e = item.d->material.emissive; // (the path tracer: light the surface gives off, as the raster's)
                    float uv[6] = {};
                    if (texIndex >= 0.0f) { for (int k = 0; k < 3; ++k) { const float* q = corner(t, k); uv[k * 2] = q[10], uv[k * 2 + 1] = q[11]; } }
                    const Vec3 e1 = p[1] - p[0], e2 = p[2] - p[0]; // (the edges: the shadow terminator offset)
                    for (float x : {e.x, e.y, e.z, texIndex, uv[0], uv[1], uv[2], uv[3], uv[4], uv[5], e1.x, e1.y, e1.z, e2.x, e2.y, e2.z}) { m_rt.emissive.push_back(std::bit_cast<std::uint32_t>(x)); }
                }
            }
            m_rt.scene = gfx::RtScene::Build(positions);
            m_rt.hash = hash, m_rt.builtFrame = m_frameCount, ++m_rt.version;
            if (m_rt.info.empty()) { m_rt.info.assign(8, 0); }
            if (m_rt.emissive.empty()) { m_rt.emissive.assign(16, 0); }
        }
        if (m_rt.scene.nodeCount > 0) {
            rtBuffers = gfx::RtUpload(f, "3D rt " + std::to_string(view.target.value), m_rt.scene, m_rt.version);
            rtInfo = f.Storage("3D rt info " + std::to_string(view.target.value), std::uint32_t(m_rt.info.size()), m_rt.info, m_rt.version);
            const Mat4 vp = viewProj;
            for (int r = 0; r < 4; ++r) { rtUniforms.push_back({vp.m[0][r], vp.m[1][r], vp.m[2][r], vp.m[3][r]}); }
            rtUniforms.push_back({std::max(rts.maxRoughness, 0.01f), std::max(rts.fovea, 0.0f), rts.foveaX, rts.foveaY});
            const float frameOffset = float(m_frameCount % 64); // (the noise pattern's shift per frame: 64 distinct patterns)
            rtUniforms.push_back({std::clamp(rts.reflectionRate, 0.0f, 1.0f), frameOffset * 5.588238f, frameOffset * 3.3f, 0.0f});
            rtUse.shadows = rts.shadows, rtUse.reflections = rts.reflections, rtUse.uniforms = &rtUniforms;
        }
    }
    gfx::StorageBuffer froxels{};
    std::vector<std::array<float, 4>> fogUniforms;
    if (view.fog.enabled) {
        gfx::FroxelView fv;
        fv.viewProjection = viewProj, fv.camera = view.cameraPosition;
        fv.sky = {L.sky[0], L.sky[1], L.sky[2]};
        for (std::size_t li = 0; li < L.pos.size(); ++li) {
            if (L.pos[li][3] >= 0.5f) { continue; } // directional only
            fv.toSun = {-L.dir[li][0], -L.dir[li][1], -L.dir[li][2]}, fv.sun = {L.colour[li][0], L.colour[li][1], L.colour[li][2]};
            if (L.colour[li][3] > 0.5f) { break; } // the sun (casts the shadow) wins
        }
        if (shadowMap.IsValid() && cascadeCount == 1) { fv.shadowMap = shadowMap, fv.shadowViewProjection = view.shadowViewProjection, fv.shadowBias = view.shadowDepthBias * 2.0f; }
        if (shadowMap.IsValid() && cascadeCount > 1) { // the fog reaches far: the last cascade, its matrix aimed at its atlas quadrant
            const int c = cascadeCount - 1;
            const View3D::ShadowCascade& sc = view.shadowCascades[std::size_t(c)];
            Mat4 m = sc.viewProjection;
            const float ox = (c & 1) ? 0.5f : 0.0f, oy = (c & 2) ? 0.5f : 0.0f;
            for (int col = 0; col < 4; ++col) {
                m.m[col][0] = 0.5f * m.m[col][0] + (2.0f * ox - 0.5f) * m.m[col][3];
                m.m[col][1] = 0.5f * m.m[col][1] + (2.0f * oy - 0.5f) * m.m[col][3];
            }
            fv.shadowMap = shadowMap, fv.shadowViewProjection = m, fv.shadowBias = sc.depthBias * 2.0f;
        }
        froxels = gfx::BuildFroxels(f, "3D fog " + std::to_string(view.target.value), view.fog, fv);
        const auto fu = gfx::FroxelUniforms(view.fog, fv.viewProjection);
        fogUniforms.assign(fu.begin(), fu.end());
        litUniforms.insert(litUniforms.end(), fu.begin(), fu.end());
    }
    litUniforms.insert(litUniforms.end(), rtUniforms.begin(), rtUniforms.end()); // (after the fog's: LitFragment's order)
    // Tone mapping (a pass after the lit passes): the clear colour and unlit materials are pre-inverted.
    const bool aces = view.toneMap == View3D::ToneMap::Aces;
    const float exposure = std::max(view.exposure, 1e-4f);
    const float peak = m_headroom;
    auto toScene = [&](float srgb) { const float l = SrgbToLinear(srgb); return aces ? peak * AcesInverse(l / peak) / exposure : l; };
    const std::array<float, 4> clearScene{toScene(view.clear[0]), toScene(view.clear[1]), toScene(view.clear[2]), view.clear[3]};
    ToneUse toneUse;
    toneUse.aces = aces, toneUse.inverseExposure = {1.0f / exposure, peak, 1.0f / peak, 0};
    litUniforms.push_back(toneUse.inverseExposure);
    if (clusterBuffer.IsValid()) { litUniforms.push_back(clusterParams), litUniforms.push_back(clusterRange); } // (LitFragment: after 1 / exposure)
    if (skyLut.IsValid()) { litUniforms.insert(litUniforms.end(), atmosphereUse.uniforms.begin(), atmosphereUse.uniforms.end()); } // (then the atmosphere's)
    SsrUse ssrUse;
    if (ssrOn) {
        for (int r = 0; r < 4; ++r) { ssrUse.uniforms[std::size_t(r)] = {viewProj.m[0][r], viewProj.m[1][r], viewProj.m[2][r], viewProj.m[3][r]}; }
        ssrUse.steps = std::clamp(view.reflections.steps, 4, 128);
        ssrUse.uniforms[4] = {std::max(view.reflections.maxDistance, 0.1f), std::max(view.reflections.maxRoughness, 0.01f), std::max(view.reflections.thickness, 0.01f), float(ssrUse.steps)};
        litUniforms.insert(litUniforms.end(), ssrUse.uniforms.begin(), ssrUse.uniforms.end()); // (then the reflections')
    }
    // Image-based lighting (View3D::Environment): irradiance + the prefiltered reflection atlas; the background below.
    const View3D::Environment& envView = view.environment;
    const bool envOn = envView.enabled && envView.reflections.IsValid() && envView.levels > 0;
    EnvironmentUse envUse;
    Image envAtlas{}, envNextAtlas{};
    if (envOn && envView.lighting) {
        envAtlas = texture(envView.reflections);
        const bool fading = envView.blend > 0.0f && envView.nextReflections.IsValid();
        if (fading) { envNextAtlas = texture(envView.nextReflections); }
        for (int i = 0; i < 9; ++i) { envUse.uniforms[std::size_t(i)] = {envView.irradiance[i][0], envView.irradiance[i][1], envView.irradiance[i][2], 0}; }
        envUse.uniforms[9] = {std::cos(envView.rotation), std::sin(envView.rotation), float(envView.levels), envView.intensity};
        envUse.uniforms[10] = {fading ? std::clamp(envView.blend, 0.0f, 1.0f) : 0.0f, 0, 0, 0};
        litUniforms.insert(litUniforms.end(), envUse.uniforms.begin(), envUse.uniforms.end()); // (after the reflections', before the decals')
    }
    // Decals: up to 16, up to 4 distinct textures (one more texture input each for the opaque passes).
    std::vector<std::array<float, 4>> decalUniforms;
    std::vector<int> decalTexture; // per decal: index into decalTextures, -1 none
    std::vector<TextureId> decalTextures;
    for (const Decal3D& dc : view.decals) {
        if (decalTexture.size() >= kMaxDecals) { break; }
        int t = -1;
        if (dc.texture.IsValid()) {
            const auto it = std::find_if(decalTextures.begin(), decalTextures.end(), [&](TextureId x) { return x.value == dc.texture.value; });
            if (it != decalTextures.end()) { t = int(it - decalTextures.begin()); }
            else if (decalTextures.size() < kMaxDecalTextures) { t = int(decalTextures.size()), decalTextures.push_back(dc.texture); }
            else { continue; }
        }
        const Mat4 inv = dc.world.Inverse();
        for (int r = 0; r < 3; ++r) { decalUniforms.push_back({inv.m[0][r], inv.m[1][r], inv.m[2][r], inv.m[3][r]}); }
        decalUniforms.push_back({0.0f, std::clamp(dc.angleFade, -1.0f, 0.999f), dc.roughness, 0.0f});
        decalUniforms.push_back({SrgbToLinear(dc.tint.r), SrgbToLinear(dc.tint.g), SrgbToLinear(dc.tint.b), dc.tint.a});
        const Vec3 z{dc.world.m[2][0], dc.world.m[2][1], dc.world.m[2][2]};
        const float len = std::sqrt(z.x * z.x + z.y * z.y + z.z * z.z);
        decalUniforms.push_back({len > 0 ? -z.x / len : 0.0f, len > 0 ? -z.y / len : 0.0f, len > 0 ? -z.z / len : -1.0f, 0.0f}); // (projected along -z: onto what is behind the box's front)
        decalTexture.push_back(t);
    }
    // Local reflection probes (up to kMaxProbes): their atlases and box uniforms (after the environment's)
    std::vector<std::array<float, 4>> probeUniforms;
    std::vector<TextureId> probeTextures;
    for (const ReflectionProbe3D& pr : view.probes) {
        if (probeTextures.size() >= kMaxProbes) { break; }
        if (!pr.reflections.IsValid() || pr.levels <= 0) { continue; }
        probeTextures.push_back(pr.reflections);
        probeUniforms.push_back({pr.boxMin.x, pr.boxMin.y, pr.boxMin.z, std::max(pr.blend, 1e-3f)});
        probeUniforms.push_back({pr.boxMax.x, pr.boxMax.y, pr.boxMax.z, float(pr.levels)});
        probeUniforms.push_back({pr.position.x, pr.position.y, pr.position.z, pr.intensity});
    }
    litUniforms.insert(litUniforms.end(), probeUniforms.begin(), probeUniforms.end());
    litUniforms.insert(litUniforms.end(), decalUniforms.begin(), decalUniforms.end());
    // Radiance sweeping: the swept lights and what the opaque draws fill (their world bounding boxes) into the grid,
    // then the sweep; the lit passes read its ambient-cube image.
    RadianceUse radianceUse;
    Image radianceImage{};
    if (sweeping) {
        const View3D::RadianceVolume& rv = view.radiance;
        gfx::lib::RadianceGrid grid;
        grid.nx = std::uint32_t(rv.nx), grid.ny = std::uint32_t(rv.ny), grid.nz = std::uint32_t(rv.nz), grid.cell = std::max(rv.cell, 1e-3f), grid.origin = {rv.origin.x, rv.origin.y, rv.origin.z};
        if (rv.followCamera) { // centred on the camera, snapped to whole cells (a shift by a fraction of a cell would make the light crawl)
            const float c = grid.cell;
            grid.origin[0] = std::floor((view.cameraPosition.x - 0.5f * c * float(grid.nx)) / c) * c;
            grid.origin[2] = std::floor((view.cameraPosition.z - 0.5f * c * float(grid.nz)) / c) * c;
        }
        gfx::lib::RadianceCells cells(grid);
        for (const Light3D* l : sweptLights) {
            const auto c = linear(l->color, l->intensity);
            cells.AddLight({l->position.x, l->position.y, l->position.z}, {c[0], c[1], c[2]}, rv.lightRadius);
        }
        if (m_radianceVoxels.size() > 8192) { m_radianceVoxels.clear(); }
        auto addBox = [&](const Mesh& mesh, const Mat4& world, const Material3D& material) {
            const std::size_t triangles = mesh.topology == gfx::Topology::Triangles ? (mesh.indices.empty() ? mesh.vertices.size() / kVertexFloats : mesh.indices.size()) / 3 : 0;
            if (triangles > 0 && triangles <= 65536) { // triangle-exact: the cells the surfaces pass through (cached per pose)
                std::uint64_t key = 1469598103934665603ull;
                auto mix = [&](const void* p, std::size_t n) { const auto* b = static_cast<const unsigned char*>(p); for (std::size_t i = 0; i < n; ++i) { key = (key ^ b[i]) * 1099511628211ull; } };
                mix(&mesh, sizeof(void*)); // (the mesh's address: unique while it lives)
                mix(&mesh.version, sizeof mesh.version), mix(world.Data(), 64), mix(&grid, sizeof grid);
                auto [it, fresh] = m_radianceVoxels.try_emplace(key);
                if (fresh) {
                    auto vertex = [&](std::size_t i) {
                        const float* v = &mesh.vertices[i * kVertexFloats];
                        const Vec3 p = world.TransformPoint({v[0], v[1], v[2]});
                        return std::array<float, 3>{p.x, p.y, p.z};
                    };
                    for (std::size_t t = 0; t < triangles; ++t) {
                        const std::size_t i0 = mesh.indices.empty() ? t * 3 : mesh.indices[t * 3], i1 = mesh.indices.empty() ? t * 3 + 1 : mesh.indices[t * 3 + 1], i2 = mesh.indices.empty() ? t * 3 + 2 : mesh.indices[t * 3 + 2];
                        cells.TriangleCells(vertex(i0), vertex(i1), vertex(i2), it->second);
                    }
                    std::sort(it->second.begin(), it->second.end());
                    it->second.erase(std::unique(it->second.begin(), it->second.end()), it->second.end());
                }
                const auto colour = linear(material.baseColor, 1.0f);
                const float k = 1.0f - material.metallic;
                for (std::uint32_t cell : it->second) { cells.SetSolid(cell, 40.0f, {colour[0] * k, colour[1] * k, colour[2] * k}); }
                return;
            }
            Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 p = world.TransformPoint({mesh.box[(corner & 1) ? 3 : 0], mesh.box[(corner & 2) ? 4 : 1], mesh.box[(corner & 4) ? 5 : 2]});
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)}, hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            const auto colour = linear(material.baseColor, 1.0f);
            cells.AddBox({lo.x, lo.y, lo.z}, {hi.x, hi.y, hi.z}, 40.0f, {colour[0] * (1.0f - material.metallic), colour[1] * (1.0f - material.metallic), colour[2] * (1.0f - material.metallic)});
        };
        for (const Draw3D& d : view.draws) {
            if (d.material.alpha == Material3D::Alpha::Blend || !d.material.castsShadows) { continue; }
            const auto it = m_meshes.find(d.mesh.value);
            if (it == m_meshes.end()) { continue; }
            if (d.instanceCount > 0) {
                for (std::uint32_t i = 0; i < d.instanceCount && d.firstInstance + i < view.instances.size(); ++i) { addBox(it->second, view.instances[d.firstInstance + i] * d.world, d.material); }
            } else {
                addBox(it->second, d.world, d.material);
            }
        }
        std::vector<std::uint32_t> words(cells.data.size());
        std::memcpy(words.data(), cells.data.data(), words.size() * 4);
        auto& kept = m_radianceWords[view.target.value];
        kept = std::move(words);
        auto& keptAlbedo = m_radianceWords[view.target.value | 0x80000000u];
        keptAlbedo.resize(cells.albedo.size());
        std::memcpy(keptAlbedo.data(), cells.albedo.data(), keptAlbedo.size() * 4);
        const std::string tag = std::to_string(view.target.value);
        const gfx::StorageBuffer in = f.Storage("3D radiance cells " + tag, std::uint32_t(kept.size()), kept, m_frame);
        const gfx::StorageBuffer alb = rv.bounces > 0 ? f.Storage("3D radiance albedo " + tag, std::uint32_t(keptAlbedo.size()), keptAlbedo, m_frame) : gfx::StorageBuffer{};
        radianceImage = gfx::lib::SweepRadiance(f, "3D radiance " + tag, grid, in, alb, rv.bounces);
        radianceUse.grid = grid, radianceUse.intensity = rv.intensity;
    }
    ContactUse contactUse; // (after the decals': the last uniforms, only the opaque passes read them)
    if (contactOn) {
        for (int r = 0; r < 4; ++r) { contactUse.uniforms[std::size_t(r)] = {viewProj.m[0][r], viewProj.m[1][r], viewProj.m[2][r], viewProj.m[3][r]}; }
        contactUse.uniforms[4] = {view.shadows.contactShadows, std::clamp(view.shadows.contactShadows * 0.25f, 0.02f, 0.2f), 12.0f, 0.0f};
        litUniforms.insert(litUniforms.end(), contactUse.uniforms.begin(), contactUse.uniforms.end());
    }
    // 2b. Scene depth and motion, before the lit passes (a pre-pass: ambient occlusion reads it; and the lit chain is
    //     not broken - it was one depth pass after every lit group). Each draw's last-frame world matrix is the
    //     one drawn with the same mesh at the same place in the order last frame.
    bool prePassSolid = false; // a depth pre-pass drew the solid geometry into exportDepthName's depth buffer
    if (wantDepth) {
        MotionState& ms = m_motion[view.target.value];
        const Mat4 vpNow = view.projection * view.view, vpBefore = ms.frames > 0 ? ms.viewProjection : vpNow;
        std::unordered_map<std::uint64_t, Mat4> worlds;
        std::unordered_map<std::uint32_t, std::uint32_t> occurrence;
        auto previousOf = [&](const std::vector<Mat4>& before, const std::vector<Mat4>& now) { return before.size() == now.size() ? before : now; };
        const std::uint32_t tv = view.target.value;
        auto upload = [&](const char* what, const std::vector<Mat4>& m) {
            return m.empty() ? gfx::StorageBuffer{} : f.Storage(std::string(what) + std::to_string(tv), std::uint32_t(m.size() * 16), KeepWords(m), m_frame);
        };
        const std::vector<Mat4> instancesBefore = previousOf(ms.instances, view.instances), jointsBefore = previousOf(ms.joints, view.joints);
        const std::vector<float> framesBefore = ms.instanceFrames.size() == view.instanceFrames.size() ? ms.instanceFrames : view.instanceFrames;
        const gfx::StorageBuffer prevInstances = upload("3D instances before ", instancesBefore), prevJoints = jointBuffer.IsValid() ? upload("3D joints before ", jointsBefore) : gfx::StorageBuffer{};
        gfx::StorageBuffer prevFrames{};
        if (!framesBefore.empty()) {
            prevFrames = f.Storage("3D instance frames before " + std::to_string(tv), std::uint32_t(framesBefore.size()), KeepWords(framesBefore), m_frame);
        }
        std::vector<std::array<float, kRecordFloats>>& motionRecords = FrameRecords();
        motionRecords.reserve(view.draws.size() + chunks);
        // Two rounds: solid draws (writing the depth the lit passes then test against with less-or-equal), then
        // alpha-tested ones (this pass has no alpha test: they fill the depth + motion image where in front but do not
        // write the depth buffer - their lit pass writes it, cut out). Instanced draws are frustum culled per instance
        // on the GPU (now + last frame's matrices packed together).
        auto prePass = [&](bool cutouts) {
        std::vector<gfx::MeshDraw> plain, instanced, skinned;
        std::vector<std::pair<const Draw3D*, const Mesh*>> instancedSource; // (parallel to `instanced` when each is one chunk)
        std::map<const VatClip*, std::vector<gfx::MeshDraw>> vatLists;
        for (const Draw3D& d : view.draws) {
            const auto it = m_meshes.find(d.mesh.value);
            if (it == m_meshes.end() || it->second.topology != gfx::Topology::Triangles || d.material.alpha == Material3D::Alpha::Blend) { continue; }
            if ((d.material.alpha == Material3D::Alpha::Mask) != cutouts) { continue; }
            const std::uint64_t key = std::uint64_t(d.mesh.value) << 24 | occurrence[d.mesh.value]++;
            const auto prev = ms.worlds.find(key);
            const Mat4 worldBefore = prev != ms.worlds.end() ? prev->second : d.world;
            worlds[key] = d.world;
            std::array<float, kRecordFloats> r = record(d);
            const bool inst = d.instanceCount > 0, skin = gpuSkin(d);
            const Mat4& a = viewProj; // (clip = viewProj * world in the vertex program, as the lit passes)
            const Mat4 b = inst ? vpNow : vpNow * d.world, c = inst ? vpBefore : vpBefore * worldBefore;
            std::copy(a.Data(), a.Data() + 16, r.begin()), std::copy(b.Data(), b.Data() + 16, r.begin() + 16), std::copy(c.Data(), c.Data() + 16, r.begin() + 32);
            std::copy(d.world.Data(), d.world.Data() + 16, r.begin() + 48);
            if (inst) { r[62] = float(d.firstInstance); } // (instanced: the first instance; plain draws keep the world matrix's translation z there)
            if (skin) { r[79] = float(d.firstJoint); }
            motionRecords.push_back(r);
            const auto& rr = motionRecords.back();
            const std::uint64_t meshKey = d.mesh.value | (skin ? 1ull << 40 : 0);
            const std::span<const float> v = skin ? std::span<const float>(it->second.skinVertices) : Vertices(it->second, d, view);
            const bool perFrame = !skin && v.data() != it->second.vertices.data();
            gfx::MeshDraw md{meshKey, perFrame ? m_frame : it->second.version, v, 0, 0, std::span<const float>(rr.data(), rr.size()), std::span<const std::uint32_t>(it->second.indices)};
            std::vector<gfx::MeshDraw>& list = d.vat ? vatLists[d.vat] : skin ? skinned : inst ? instanced : plain;
            if (!inst) { list.push_back(md); continue; }
            if (!d.vat) { instancedSource.push_back({&d, &it->second}); }
            for (std::uint32_t first = 0; first < d.instanceCount; first += 65535) {
                if (first > 0) {
                    motionRecords.push_back(motionRecords.back()), motionRecords.back()[62] = float(d.firstInstance + first);
                    md.record = std::span<const float>(motionRecords.back().data(), motionRecords.back().size());
                }
                md.instances = std::min<std::uint32_t>(65535u, d.instanceCount - first);
                list.push_back(md);
            }
        }
        gfx::MeshPass p;
        p.vertexFloats = kVertexFloats, p.instanceFloats = kRecordFloats, p.varyings = 3;
        p.fragment = &MotionFragment(), p.uniforms = std::span(&depthRow, 1), p.blend = gfx::Blend::Opaque;
        p.clear = {kNoDepth, 0.0f, 0.0f, kNoDepth}, p.depth = exportDepthName, p.depthWrite = !cutouts, p.cull = gfx::Cull::None;
        auto run = [&](const std::vector<gfx::MeshDraw>& list, const gfx::KernelGraph& vertex, std::vector<gfx::StorageBuffer> buffers, std::uint32_t floats) {
            if (list.empty()) { return; }
            p.vertex = &vertex, p.draws = list, p.buffers = buffers, p.vertexFloats = floats;
            p.base = m_depth, p.clearDepth = !m_depth.IsValid();
            m_depth = f.RasterMeshes("3D depth + motion", depthDesc, p);
            ++m_passes;
        };
        run(plain, MotionVertex(false, false, false), {}, kVertexFloats);
        if (!instanced.empty() && view.gpuCulling && instancedSource.size() == instanced.size() &&
            std::all_of(instancedSource.begin(), instancedSource.end(), [](const auto& c) { return c.first->instanceCount <= 65535; })) {
            const std::uint32_t n = std::uint32_t(instanced.size());
            const std::string tag = exportDepthName + (cutouts ? " cutouts" : "");
            const gfx::StorageBuffer out = f.Storage(tag + " culled", std::uint32_t(view.instances.size() * 16 + 16));
            const gfx::StorageBuffer outPrev = f.Storage(tag + " culled before", std::uint32_t(view.instances.size() * 16 + 16));
            const gfx::StorageBuffer counts = f.Storage(tag + " counts", n, KeepWords(std::vector<std::uint32_t>(n, 0u)), m_frame);
            const Frustum viewFrustum = Frustum::FromMatrix(viewProj);
            for (std::uint32_t k = 0; k < n; ++k) {
                CullInstances(*instancedSource[k].first, *instancedSource[k].second, viewFrustum, out, counts, k, nullptr, Mat4{}, depthDesc, prevInstances, outPrev);
                instanced[k].countWord = k;
            }
            p.countBuffer = 2;
            run(instanced, MotionVertex(true, false, false), {out, outPrev, counts}, kVertexFloats);
            p.countBuffer = -1;
        } else {
            run(instanced, MotionVertex(true, false, false), {instanceBuffer, prevInstances}, kVertexFloats);
        }
        run(skinned, MotionVertex(false, false, true), {jointBuffer, prevJoints}, kSkinVertexFloats);
        for (auto& [clip, list] : vatLists) {
            std::vector<gfx::StorageBuffer> b = vatBuffers(*clip);
            b.push_back(prevInstances), b.push_back(prevFrames);
            run(list, MotionVertex(true, true, false), b, kVertexFloats);
        }
        };
        prePass(false);
        prePass(true);
        // (the lit passes can test against this depth buffer) - except when the pre-pass is only there for occlusion
        // culling: then the lit passes keep their own depth. Sharing needs the two programs' depths to agree to ~1e-5,
        // which llvmpipe and the software rasteriser do not at grazing angles near the far plane (the far-horizon
        // hole); the culling itself only needs this depth roughly (1% + 5 cm margins).
        prePassSolid = m_depth.IsValid() && sharedDepthUsers;
        ms.worlds = std::move(worlds), ms.viewProjection = vpNow, ms.instances = view.instances, ms.joints = view.joints, ms.instanceFrames = view.instanceFrames, ++ms.frames;
    }
    if (wantDepth && !m_depth.IsValid()) { // nothing opaque: all "no geometry"
        m_depth = f.Raster("3D depth export (empty)", depthDesc, {}, 0, {}, [](KernelContext&) { return Combine(Expr(kNoDepth), Expr(0.0f), Expr(0.0f), Expr(kNoDepth)); }, gfx::Blend::Opaque, {}, {kNoDepth, 0.0f, 0.0f, kNoDepth});
    }
    // 2b'. Occlusion culling's depth pyramid: this frame's scene depth (the pre-pass draws every opaque instance before
    //      the lit passes, so the lit passes cull against the finished depth: no lag), max-reduced to 1/8 .. 1/256 -
    //      six levels the culling step picks from by size.
    std::array<Image, 6> hiz{};
    bool hizValid = false;
    const Mat4 hizViewProjection = viewProj;
    if (view.gpuCulling && wantDepth && perspective && m_depth.IsValid() && !view.instances.empty()) {
        Image level = m_depth;
        for (int l = 0; l < 7; ++l) { // 1/4 (4x4 max), then halves; levels 1..6 kept (1/8 .. 1/256)
            const int n = l == 0 ? 4 : 2;
            const std::uint32_t w = std::max(1u, (level.desc.width + n - 1) / n), h = std::max(1u, (level.desc.height + n - 1) / n);
            const float iw = 1.0f / float(level.desc.width), ih = 1.0f / float(level.desc.height);
            level = f.Kernel("3D hiz " + std::to_string(n), {level}, gfx::ImageDesc{w, h, gfx::Format::RGBA16F}, [n, iw, ih](KernelContext& k) {
                const Expr px = k.Pixel(), inv = k.Uniform({iw, ih, 0, 0});
                Expr m = Expr(0.0f);
                for (int y = 0; y < n; ++y) {
                    for (int x = 0; x < n; ++x) {
                        const Expr uv = Combine((px.x() * float(n) - float(n) * 0.5f + float(x) + 0.5f) * inv.x(), (px.y() * float(n) - float(n) * 0.5f + float(y) + 0.5f) * inv.y(), 0.0f, 0.0f);
                        m = Max(m, k.SampleNearest(0, uv).x());
                    }
                }
                return Combine(m * occlusionDepthScale, 0.0f, 0.0f, 1.0f);
            });
            if (l >= 1) { hiz[std::size_t(l - 1)] = level; }
        }
        hizValid = true;
    }
    // 2c. Ambient occlusion from the depth (half resolution): visibility in x, depth in y for the depth-aware blur.
    Image aoImage{};
    if (aoOn && m_depth.IsValid()) {
        const std::uint32_t W = std::uint32_t(std::max(view.width, 1)), H = std::uint32_t(std::max(view.height, 1));
        const gfx::ImageDesc half{(W + 1) / 2, (H + 1) / 2, gfx::Format::RGBA16F};
        const float radius = std::max(view.ambientOcclusion.radius, 0.01f), intensity = view.ambientOcclusion.intensity;
        const std::array<float, 4> proj{projection.m[0][0], projection.m[1][1], projection.m[2][0], projection.m[2][1]};
        const std::array<float, 4> frame{float(m_frame % 64) * 0.618034f, 1.0f / float(W), 1.0f / float(H), 0.0f};
        const Image raw = f.Kernel("3D ao " + std::to_string(view.target.value), {m_depth}, half, [=](KernelContext& k) {
            const Expr P = k.Uniform(proj), F = k.Uniform(frame);
            const Expr px = k.Pixel();
            const Expr uv = Combine(px.x() / px.z(), px.y() / px.w(), 0.0f, 0.0f);
            auto position = [&](Expr at) { // view-space position of the surface at uv
                const Expr d = Min(k.SampleNearest(0, at).x(), Expr(1e4f));
                const Expr nx = at.x() * 2.0f - 1.0f, ny = 1.0f - at.y() * 2.0f;
                return Combine((nx + P.z()) * d / P.x(), (ny + P.w()) * d / P.y(), -d, 0.0f);
            };
            const Expr here = position(uv);
            const Expr d = -here.z();
            auto pick = [](Expr a, Expr b) { return Select(Less(Abs(a.z()), Abs(b.z())), a, b); }; // (the side on the same surface)
            const Expr ox = Combine(F.y(), 0.0f, 0.0f, 0.0f), oy = Combine(0.0f, F.z(), 0.0f, 0.0f);
            const Expr dx = pick(position(uv + ox) - here, here - position(uv - ox)), dy = pick(position(uv + oy) - here, here - position(uv - oy));
            Expr n = Normalize3(Cross3(dy, dx));
            n = n * Select(Dot3(n, -here), Expr(1.0f), Expr(-1.0f)); // (facing the camera)
            const Expr noise = Fract(Fract(px.x() * 0.06711056f + px.y() * 0.00583715f) * 52.9829189f + F.x());
            const Expr ruv = Min(Expr(radius) / Max(d, Expr(0.1f)) * 0.5f, Expr(0.1f));
            Expr sum = Expr(0.0f);
            constexpr int kSamples = 8;
            for (int i = 0; i < kSamples; ++i) {
                const Expr a = (noise + float(i)) * 2.3999632f; // (golden angle spiral)
                const float rf = std::sqrt((float(i) + 0.5f) / float(kSamples));
                const Expr off = Combine(Cos(a) * P.x(), Sin(a) * P.y(), 0.0f, 0.0f) * (ruv * rf);
                const Expr v = position(uv + Combine(off.x(), -off.y(), 0.0f, 0.0f)) - here;
                const Expr vv = Dot3(v, v);
                sum = sum + Max(Dot3(v, n) - d * 0.01f, Expr(0.0f)) / (vv + 0.01f) * Saturate(1.0f - vv / (radius * radius));
            }
            const Expr visibility = Select(Less(d, Expr(9999.0f)), Saturate(1.0f - sum * (2.0f * intensity / float(kSamples))), Expr(1.0f));
            return Combine(visibility, d, 0.0f, 1.0f);
        });
        aoImage = f.Kernel("3D ao blur " + std::to_string(view.target.value), {raw}, half, [](KernelContext& k) {
            const Expr c = k.Sample(0);
            Expr sum = Expr(0.0f), weight = Expr(0.0f);
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    const Expr s = k.Sample(0, x, y);
                    const Expr w = Less(Abs(s.y() - c.y()), c.y() * 0.05f + 0.02f); // (same surface only)
                    sum = sum + s.x() * w, weight = weight + w;
                }
            }
            return Combine(sum / Max(weight, Expr(1.0f)), c.y(), 0.0f, 1.0f);
        });
    }
    // 3. Lit passes: runs of draws with the same textures and pipeline state (draws are already in order: opaque
    //    front to back, then blended back to front).
    Image colour{};
    bool depthCleared = false;
    // Order-independent transparency: per-pixel counters (cleared each frame) and up to K layers per pixel (rgba fp16
    // premultiplied + distance: 3 words each); the transparent passes fill them, a resolve sorts and blends after.
    const int oitLayers = std::clamp(view.transparencyLayers, 0, 8);
    const bool oitOn = oitLayers > 0 && f.FragmentStores();
    gfx::StorageBuffer oitCounters{}, oitLayersBuf{};
    bool oitUsed = false;
    if (oitOn) {
        const std::uint32_t pixels = target.width * target.height;
        const std::string tag = std::to_string(view.target.value);
        oitCounters = f.Storage("3D oit counters " + tag, (pixels + 3) & ~3u); // (cleared four words a thread)
        oitLayersBuf = f.Storage("3D oit layers " + tag, pixels * std::uint32_t(oitLayers) * 3);
        const gfx::StorageBuffer clearBufs[] = {oitCounters};
        f.Compute("3D oit clear", (pixels + 3) / 4, 1, {}, clearBufs, [](KernelContext& k) {
            return k.Store(0, gfx::IMul(k.ThreadIndex(), gfx::Bits(4u)), Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)));
        });
    }
    const std::string ssrHistoryName = "3D ssr colour " + std::to_string(view.target.value);
    const Image ssrHistory = ssrOn && m_depth.IsValid() ? f.History(ssrHistoryName, target) : Image{}; // (last frame's scene, before post effects)
    if (envOn && envView.drawBackground && envView.background.IsValid() && view.projection.m[3][3] == 0.0f) { // the environment picture behind everything
        const Mat4& vm = view.view;
        const float tanX = 1.0f / view.projection.m[0][0], tanY = 1.0f / view.projection.m[1][1];
        const std::array<std::array<float, 4>, 3> basis{std::array<float, 4>{vm.m[0][0] * tanX, vm.m[1][0] * tanX, vm.m[2][0] * tanX, 0},
                                                        std::array<float, 4>{vm.m[0][1] * tanY, vm.m[1][1] * tanY, vm.m[2][1] * tanY, 0},
                                                        std::array<float, 4>{-vm.m[0][2], -vm.m[1][2], -vm.m[2][2], 0}};
        const bool fading = envView.blend > 0.0f && envView.nextBackground.IsValid();
        const std::array<float, 4> params{std::cos(envView.rotation), std::sin(envView.rotation), fading ? std::clamp(envView.blend, 0.0f, 1.0f) : 0.0f, envView.intensity};
        std::vector<Image> inputs{texture(envView.background)};
        if (fading) { inputs.push_back(texture(envView.nextBackground)); }
        colour = f.Kernel("3D environment " + std::to_string(view.target.value) + (fading ? "F" : ""), inputs, target, [basis, params, fading](KernelContext& k) {
            const Expr px = k.Pixel();
            const Expr right = k.Uniform(basis[0]), up = k.Uniform(basis[1]), forward = k.Uniform(basis[2]), p = k.Uniform(params);
            const Expr sx = px.x() / px.z() * 2.0f - 1.0f, sy = 1.0f - px.y() / px.w() * 2.0f; // (pixel rows run down)
            const Expr uv = EnvironmentUv(Normalize3(forward + right * sx + up * sy), p.x(), p.y());
            Expr c = k.SampleUV(0, uv);
            if (fading) { c = Mix(c, k.SampleUV(1, uv), p.z()); }
            c = c * p.w();
            return Combine(c.x(), c.y(), c.z(), 1.0f);
        });
    } else if (skyLut.IsValid()) { // the sky instead of the clear colour
        const std::array<std::array<float, 4>, 3> basis = skyUniforms;
        const std::array<float, 4> towards = atmosphereUse.uniforms[0], horizontal = atmosphereUse.uniforms[1], disk = sunDisk;
        const bool night = starMap.IsValid();
        const std::array<std::array<float, 4>, 6> nu = nightUniforms;
        std::vector<Image> skyInputs{skyLut};
        if (night) { skyInputs.push_back(starMap); }
        colour = f.Kernel("3D sky " + std::to_string(view.target.value) + (night ? "N" : ""), skyInputs, target, [basis, towards, horizontal, disk, night, nu](KernelContext& k) {
            const Expr px = k.Pixel();
            const Expr right = k.Uniform(basis[0]), up = k.Uniform(basis[1]), forward = k.Uniform(basis[2]);
            const Expr sun = k.Uniform(towards), flat = k.Uniform(horizontal), sunColour = k.Uniform(disk);
            const Expr sx = px.x() / px.z() * 2.0f - 1.0f, sy = 1.0f - px.y() / px.w() * 2.0f; // (pixel rows run down)
            const Expr dir = Normalize3(forward + right * sx + up * sy);
            const Expr sky = SkyRadiance(k, 0, dir, flat);
            const Expr c = Dot3(dir, sun);
            const Expr inDisk = Saturate((c - sunColour.w()) / ((1.0f - sunColour.w()) * 0.25f)); // (a soft rim)
            Expr out = Combine(sky.x() + sunColour.x() * inDisk, sky.y() + sunColour.y() * inDisk, sky.z() + sunColour.z() * inDisk, 0.0f);
            if (night) { // stars + the moon, through the air above (thicker towards the horizon)
                const Expr e0 = k.Uniform(nu[0]), e1 = k.Uniform(nu[1]), e2 = k.Uniform(nu[2]), sp = k.Uniform(nu[3]), moon = k.Uniform(nu[4]), moonC = k.Uniform(nu[5]);
                const Expr airMass = 1.0f / Max(dir.y(), Expr(0.03f));
                const Expr air = Combine(Exp(sp.y() * -1.0f * airMass), Exp(sp.z() * -1.0f * airMass), Exp(sp.w() * -1.0f * airMass), 0.0f) * Saturate(dir.y() * 50.0f + 0.5f); // (below the horizon: the ground)
                const Expr eq = Combine(Dot3(e0, dir), Dot3(e1, dir), Dot3(e2, dir), 0.0f);
                const Expr ra = Atan2(eq.z(), eq.x()) * (1.0f / 6.2831853f), dec = Atan2(eq.y(), Sqrt(Max(eq.x() * eq.x() + eq.z() * eq.z(), Expr(1e-12f))));
                const Expr star = k.SampleUV(1, Combine(Fract(ra), 0.5f - dec * (1.0f / 3.14159265f), 0.0f, 0.0f));
                // the moon: a sphere seen as a disk, lit from the sun's side (phases, earthshine); drawn over the sun
                const Expr cm = Dot3(dir, moon);
                const Expr onMoon = Saturate((cm - moon.w()) / ((1.0f - moon.w()) * 0.1f));
                const Expr t = (dir - moon * cm) / Max(moonC.w(), Expr(1e-6f)); // (position on the disk, |t| <= 1)
                const Expr normal = t - moon * Sqrt(Max(1.0f - Dot3(t, t), Expr(0.0f)));
                const Expr lit = Max(Dot3(normal, sun), Expr(0.0f)) + 0.002f; // (+ earthshine)
                const Expr moonLight = Combine(moonC.x(), moonC.y(), moonC.z(), 0.0f) * lit;
                const Expr behindMoon = out * (1.0f - onMoon); // (the sun and sky behind the disk are hidden)
                out = behindMoon + (star * sp.x() * (1.0f - onMoon) + moonLight * onMoon) * air + sky * onMoon;
            }
            return Combine(out.x(), out.y(), out.z(), 1.0f);
        });
    }
    std::size_t i = 0;
    // Toon outlines: each outlined draw gets a copy right after it (opaque, so before any blended draw).
    std::vector<Draw3D> withHulls;
    const bool anyHull = std::any_of(view.draws.begin(), view.draws.end(), [](const Draw3D& d) { return d.material.toon.enabled && d.material.toon.outlineWidth > 0 && !d.vat; });
    if (anyHull) {
        withHulls.reserve(view.draws.size() * 2);
        for (const Draw3D& d : view.draws) {
            withHulls.push_back(d);
            if (!d.material.toon.enabled || d.material.toon.outlineWidth <= 0 || d.vat) { continue; }
            Draw3D h = d;
            h.material = Material3D{};
            h.material.baseColor = d.material.toon.outlineColor, h.material.unlit = true, h.material.castsShadows = false;
            h.material.toon.hull = true, h.material.toon.outlineWidth = d.material.toon.outlineWidth;
            withHulls.push_back(h);
        }
    }
    const std::vector<Draw3D>& drawList = anyHull ? withHulls : view.draws;
    // GPU culling: opaque instanced draws get their visible instances packed (same slots' region of a second
    // instance buffer, from its start) and counted, one compute step per draw; the lit pass reads that buffer.
    auto cullable = [&](const Draw3D& d) {
        return d.instanceCount > 0 && !d.vat && !d.material.toon.hull && !KeyOf(d.material, topologyOf(d)).blend;
    };
    gfx::StorageBuffer culledInstances{}, cullCounts{};
    std::uint32_t cullIndex = 0;
    const Frustum cullFrustum = Frustum::FromMatrix(viewProj);
    if (view.gpuCulling && instanceBuffer.IsValid()) {
        std::uint32_t n = 0;
        bool ok = true;
        for (const Draw3D& d : drawList) {
            if (cullable(d)) { ++n, ok = ok && d.instanceCount <= 65535; }
        }
        if (n > 0 && ok) {
            const std::string tag = std::to_string(view.target.value);
            culledInstances = f.Storage("3D culled instances " + tag, std::uint32_t(view.instances.size() * 16 + 16));
            cullCounts = f.Storage("3D cull counts " + tag, n, KeepWords(std::vector<std::uint32_t>(n, 0u)), m_frame);
        }
    }
    auto cullDraw = [&](const Draw3D& d, const Mesh& mesh) { // -> the draw's count word
        const std::uint32_t word = cullIndex++;
        CullInstances(d, mesh, cullFrustum, culledInstances, cullCounts, word, hizValid ? &hiz : nullptr, hizViewProjection, depthDesc);
        return word;
    };
    // With a depth pre-pass, the lit passes draw into its depth buffer (less-or-equal: each solid pixel is shaded once,
    // hidden ones are rejected before their fragment program); the particles etc. after them test against it too.
    const std::string depthName = prePassSolid ? exportDepthName : "3D depth " + std::to_string(view.target.value);
    while (i < drawList.size()) {
        auto keyAt = [&](std::size_t n) {
            PassKey kk = KeyOf(drawList[n].material, topologyOf(drawList[n]));
            kk.instanced = drawList[n].instanceCount > 0, kk.vat = drawList[n].vat ? drawList[n].vat->id : 0, kk.skin = gpuSkin(drawList[n]);
            return kk;
        };
        const PassKey key = keyAt(i);
        const VatClip* vatClip = drawList[i].vat;
        std::vector<gfx::MeshDraw> draws;
        std::size_t j = i;
        for (; j < drawList.size() && keyAt(j) == key; ++j) {
            const Draw3D& d = drawList[j];
            const auto it = m_meshes.find(d.mesh.value);
            if (it == m_meshes.end()) { continue; }
            records.push_back(record(d));
            if (key.skin) { records.back()[79] = float(d.firstJoint), pushDraw(draws, d, it->second, it->second.skinVertices, false, true); continue; }
            const std::span<const float> v = Vertices(it->second, d, view);
            const bool perFrame = v.data() != it->second.vertices.data();
            pushDraw(draws, d, it->second, v, perFrame);
            if (cullCounts.IsValid() && cullable(d)) { draws.back().countWord = cullDraw(d, it->second); }
        }
        const bool culledPass = cullCounts.IsValid() && key.instanced && !vatClip && !key.blend && !key.hull;
        std::vector<Image> textures;
        MaterialSlots slot;
        slot.fill(-1);
        for (int t = 0; t < kMaterialSlots; ++t) { // (one binding per texture: packed maps share it)
            if (!key.textures[t].IsValid()) { continue; }
            for (int u = 0; u < t && slot[std::size_t(t)] < 0; ++u) { if (key.textures[u] == key.textures[t]) { slot[std::size_t(t)] = slot[std::size_t(u)]; } }
            if (slot[std::size_t(t)] < 0) { slot[std::size_t(t)] = int(textures.size()), textures.push_back(texture(key.textures[t])); }
        }
        const int shadowSlot = shadowMap.IsValid() ? int(textures.size()) : -1;
        if (shadowMap.IsValid()) { textures.push_back(shadowMap); }
        LocalShadowUse passLocal;
        if (localAtlas.IsValid() && !key.hull) { passLocal.slot = int(textures.size()), textures.push_back(localAtlas); }
        AtmosphereUse passAtmosphere = atmosphereUse;
        if (skyLut.IsValid()) { passAtmosphere.slot = int(textures.size()), textures.push_back(skyLut); }
        SsrUse passSsr;
        passSsr.present = ssrOn;
        if (ssrHistory.IsValid() && !key.hull && !key.toon) {
            passSsr = ssrUse, passSsr.depthSlot = int(textures.size()), textures.push_back(m_depth);
            passSsr.historySlot = int(textures.size()), textures.push_back(ssrHistory);
        }
        EnvironmentUse passEnv;
        if (envAtlas.IsValid()) {
            passEnv = envUse, passEnv.atlasSlot = int(textures.size()), textures.push_back(envAtlas);
            if (envNextAtlas.IsValid()) { passEnv.nextSlot = int(textures.size()), textures.push_back(envNextAtlas); }
        }
        ProbeUse passProbes;
        if (!probeTextures.empty()) { // (every pass: the decal uniforms after these are read by index)
            for (TextureId t : probeTextures) { passProbes.slots.push_back(int(textures.size())), textures.push_back(texture(t)); }
            passProbes.uniforms = &probeUniforms;
        }
        AoUse passAo;
        if (aoImage.IsValid() && !key.blend && !key.hull) { passAo.slot = int(textures.size()), textures.push_back(aoImage); }
        DecalUse passDecals;
        if (!key.blend && !key.hull && !decalTexture.empty()) { // (opaque and masked surfaces only)
            const int first = int(textures.size());
            for (TextureId t : decalTextures) { textures.push_back(texture(t)); }
            for (int t : decalTexture) { passDecals.slot.push_back(t < 0 ? -1 : first + t); }
            passDecals.uniforms = &decalUniforms;
        }
        RadianceUse passRadiance;
        if (radianceImage.IsValid() && !key.hull) { passRadiance = radianceUse, passRadiance.slot = int(textures.size()), textures.push_back(radianceImage); }
        ContactUse passContact;
        if (contactOn && m_depth.IsValid() && !key.blend && !key.hull) { passContact = contactUse, passContact.depthSlot = int(textures.size()), textures.push_back(m_depth); }
        gfx::MeshPass p;
        p.vertexFloats = key.skin ? kSkinVertexFloats : kVertexFloats, p.instanceFloats = kRecordFloats;
        p.vertex = &LitVertex(key.extended || key.toon, key.instanced, vatClip != nullptr, key.hull, key.skin), p.varyings = key.extended || key.toon ? kVaryingsExtended : kVaryings;
        std::vector<gfx::StorageBuffer> passBuffers;
        if (key.skin) { passBuffers.push_back(jointBuffer); } // (buffer 0: SkinVertex)
        else if (vatClip) { passBuffers = vatBuffers(*vatClip); }
        else if (culledPass) { passBuffers = {culledInstances, cullCounts}, p.countBuffer = 1; }
        else if (key.instanced) { passBuffers.assign(std::begin(instanceBuffers), std::end(instanceBuffers)); }
        const int fogBuffer = view.fog.enabled ? int(passBuffers.size()) : -1;
        if (view.fog.enabled) { passBuffers.push_back(froxels); }
        RtUse passRt = rtUse;
        if (rtUse.uniforms) { passRt.base = int(passBuffers.size()), passBuffers.push_back(rtBuffers.nodes), passBuffers.push_back(rtBuffers.triangles), passBuffers.push_back(rtInfo); }
        ClusterUse passCluster;
        if (clusterBuffer.IsValid()) {
            passCluster.base = int(passBuffers.size()), passCluster.params = clusterParams, passCluster.depthRow = clusterRange;
            passBuffers.push_back(clusterLightBuffer), passBuffers.push_back(clusterBuffer);
        }
        OitUse passOit;
        if (oitOn && key.blend && !key.hull) {
            passOit.counters = int(passBuffers.size()), passOit.layers = passOit.counters + 1, passOit.k = oitLayers, passOit.interlock = f.FragmentInterlock();
            passBuffers.push_back(oitCounters), passBuffers.push_back(oitLayersBuf);
            oitUsed = true;
        }
        p.buffers = passBuffers;
        // The program is built once per shape and reused (building it took ~0.1 ms of CPU per pass per frame: 4 ms for
        // Sponza's material passes); this frame's camera and light values go in as the pass's uniforms.
        const std::string programKey = LitProgramKey(slot, shadowSlot, L, key.blend, key.mask, key.extended, key.toon) + (fogBuffer >= 0 ? "F" + std::to_string(fogBuffer) : "") +
                                       (passRt.base >= 0 ? "R" + std::to_string(passRt.base) + (passRt.shadows ? "s" : "") + (passRt.reflections ? "r" : "") +
                                                               (f.HardwareRayQuery() ? "q" : "") : "");
        std::string decalKey = passDecals.slot.empty() ? std::string() : "D";
        for (int sl : passDecals.slot) { decalKey += char('a' + sl + 1); }
        const std::string fullKey = programKey + decalKey + (aces ? "A" : "N") + (passAo.slot >= 0 ? "O" + std::to_string(passAo.slot) : "") + (passLocal.slot >= 0 ? "L" + std::to_string(passLocal.slot) : "") + (passCluster.base >= 0 ? "K" + std::to_string(passCluster.base) : "") + (passAtmosphere.slot >= 0 ? "S" + std::to_string(passAtmosphere.slot) : "") + (passSsr.depthSlot >= 0 ? "W" + std::to_string(passSsr.depthSlot) + "." + std::to_string(passSsr.steps) : "") +
                                    (passEnv.atlasSlot >= 0 ? "E" + std::to_string(passEnv.atlasSlot) + "." + std::to_string(passEnv.nextSlot) : "") +
                                    (passProbes.slots.empty() ? std::string() : "P" + std::to_string(passProbes.slots.front()) + "x" + std::to_string(passProbes.slots.size())) +
                                    (passContact.depthSlot >= 0 ? "c" + std::to_string(passContact.depthSlot) : "") + (passSsr.present ? "w" : "") +
                                    (passRadiance.slot >= 0 ? "V" + std::to_string(passRadiance.slot) + "." + std::to_string(passRadiance.grid.nx) + "x" + std::to_string(passRadiance.grid.ny) + "x" +
                                                                  std::to_string(passRadiance.grid.nz) + "@" + std::to_string(passRadiance.grid.cell) + "," + std::to_string(passRadiance.grid.origin[0]) + "," +
                                                                  std::to_string(passRadiance.grid.origin[1]) + "," + std::to_string(passRadiance.grid.origin[2]) + "*" + std::to_string(passRadiance.intensity) : "") +
                                    (passOit.counters >= 0 ? "O" + std::to_string(passOit.counters) + "." + std::to_string(passOit.k) + (passOit.interlock ? "i" : "") : "");
        auto program = m_litPrograms.find(fullKey);
        if (program == m_litPrograms.end()) {
            if (m_litPrograms.size() >= 512) { m_litPrograms.clear(); } // (bounded: shapes rarely change)
            auto g = std::make_unique<gfx::KernelGraph>();
            std::vector<std::array<float, 4>> scratch;
            KernelContext k(*g, scratch);
            k.SetHardwareRayQuery(f.HardwareRayQuery()); // (RtTrace's lowering must match RtUpload's buffers: ray queries or a BVH)
            Expr root = LitFragment(k, slot, shadowSlot, L, key.blend, key.mask, key.extended, key.toon, fogBuffer, &fogUniforms, passRt, passDecals, toneUse, passAo, passLocal, passCluster, passAtmosphere, passSsr, passEnv, passProbes, passContact, passRadiance, passOit);
            if (!root.graph) { root = k.Const(root.constant, root.constant, root.constant, root.constant); }
            g->root = root.id;
            program = m_litPrograms.emplace(fullKey, std::move(g)).first;
        }
        p.fragment = program->second.get();
        p.uniforms = litUniforms;
        p.textures = textures, p.draws = draws;
        p.blend = passOit.counters >= 0 ? gfx::Blend::Additive : key.blend ? gfx::Blend::Alpha : gfx::Blend::Opaque; // (OIT: the list, nothing drawn)
        p.base = colour;
        p.clear = clearScene;
        p.depth = depthName;
        p.clearDepth = !depthCleared && !prePassSolid;
        depthCleared = true;
        p.depthWrite = !key.blend;
        p.cull = key.hull ? gfx::Cull::Back : key.doubleSided ? gfx::Cull::None : gfx::Cull::Front; // y is flipped: front faces wind clockwise
        p.topology = key.topology;
        colour = f.RasterMeshes("3D lit", target, p);
        ++m_passes;
        i = j;
    }
    if (oitUsed && colour.IsValid()) { // the transparent layers, nearest first, over what the opaque passes drew
        const gfx::StorageBuffer resolveBufs[] = {oitCounters, oitLayersBuf};
        const Image under[] = {colour};
        const int K = oitLayers;
        colour = f.Kernel("3D oit resolve", under, resolveBufs, colour.desc, [K](KernelContext& k) {
            const Expr px = k.Pixel();
            const Expr pixel = gfx::IAdd(gfx::IMul(gfx::ToInt(Floor(px.y())), gfx::ToInt(px.z())), gfx::ToInt(Floor(px.x())));
            const Expr count = Min(gfx::ToFloat(k.LoadWord(0, pixel).x()), Expr(float(K)));
            std::vector<Expr> c(static_cast<std::size_t>(K), Expr(0.0f)), d(static_cast<std::size_t>(K), Expr(0.0f));
            for (int i = 0; i < K; ++i) {
                const Expr at = gfx::IMul(gfx::IAdd(gfx::IMul(pixel, gfx::Bits(std::uint32_t(K))), gfx::Bits(std::uint32_t(i))), gfx::Bits(3u));
                const Expr rg = gfx::UnpackHalf2(k.LoadWord(1, at).x()), ba = gfx::UnpackHalf2(k.LoadWord(1, gfx::IAdd(at, gfx::Bits(1u))).x());
                const Expr valid = Less(Expr(float(i)), count);
                c[std::size_t(i)] = Select(valid, Combine(rg.x(), rg.y(), ba.x(), ba.y()), Expr(0.0f));
                d[std::size_t(i)] = Select(valid, k.LoadWord(1, gfx::IAdd(at, gfx::Bits(2u))).x(), Expr(1e30f)); // (empty slots: farthest, clear)
            }
            for (int a = 0; a < K; ++a) { // sorting network (odd-even transposition: K passes), nearest first
                for (int b = a % 2; b + 1 < K; b += 2) {
                    const Expr swap = Less(d[std::size_t(b + 1)], d[std::size_t(b)]);
                    const Expr d0 = Select(swap, d[std::size_t(b + 1)], d[std::size_t(b)]), d1 = Select(swap, d[std::size_t(b)], d[std::size_t(b + 1)]);
                    const Expr c0 = Select(swap, c[std::size_t(b + 1)], c[std::size_t(b)]), c1 = Select(swap, c[std::size_t(b)], c[std::size_t(b + 1)]);
                    d[std::size_t(b)] = d0, d[std::size_t(b + 1)] = d1, c[std::size_t(b)] = c0, c[std::size_t(b + 1)] = c1;
                }
            }
            Expr acc = Expr(0.0f), through = Expr(1.0f); // front to back: premultiplied colour, transmittance
            for (int i = 0; i < K; ++i) {
                acc = acc + c[std::size_t(i)] * through;
                through = through * (1.0f - c[std::size_t(i)].w());
            }
            const Expr behind = k.Sample(0);
            return Combine(acc.x() + behind.x() * through.x(), acc.y() + behind.y() * through.x(), acc.z() + behind.z() * through.x(), behind.w());
        });
    }
    if (!colour.IsValid()) { // nothing drawn: the clear colour
        gfx::MeshPass p{.vertexFloats = kVertexFloats, .instanceFloats = kRecordFloats, .vertex = &LitVertex(), .varyings = kVaryings,
                        .fragment = &ShadowFragment(), .clear = clearScene};
        colour = f.RasterMeshes("3D clear", target, p);
    }
    for (std::uint64_t id : view.simulationResets) { m_softBodies.erase(id), m_fluids.erase(id), m_particles.erase(id), ++m_simGeneration[id]; }
    auto simName = [&](const char* what, std::uint64_t id) {
        const auto g = m_simGeneration.find(id);
        return std::string(what) + std::to_string(id) + (g == m_simGeneration.end() ? std::string() : "." + std::to_string(g->second));
    };
    // GPU soft bodies (XPBD; stepped once per frame): cloth as a two-sided lambert sheet, hair as lines.
    for (const View3D::SoftBody& sb : view.softBodies) {
        if (!sb.body || sb.body->positions.empty()) { continue; }
        SoftBodyState& st = m_softBodies[sb.id];
        XpbdSettings settings = sb.settings;
        settings.name = simName("3D soft body ", sb.id);
        gfx::StorageBuffer buffer;
        if (settings.neuralWeights && sb.body->gridWidth > 0) { // NeDO
            if (st.nedoSource != settings.neuralWeights.get()) { st.nedoWeights.data = *settings.neuralWeights, st.nedoSource = settings.neuralWeights.get(); }
            gfx::NedoSettings ns;
            ns.name = settings.name + " nedo", ns.groundY = settings.groundY, ns.friction = std::min(settings.friction * 2.0f, 1.0f);
            ns.gravity = -settings.gravity.y;
            ns.layers = m_layerKind; // (NeDO: a down-positive scalar; XPBD: a vector)
            buffer = st.frame != m_frameCount ? gfx::SimulateNedo(f, st.nedo, *sb.body, ns, st.nedoWeights, sb.dt, sb.pins, sb.colliders)
                                              : f.Storage(ns.name + ".particles", std::uint32_t(sb.body->positions.size()) * 12u);
        } else {
            buffer = st.frame != m_frameCount ? gfx::SimulateXpbd(f, st.xpbd, *sb.body, settings, sb.dt, sb.pins, sb.colliders)
                                              : f.Storage(settings.name + ".particles", std::uint32_t(sb.body->positions.size()) * 12u);
        }
        st.frame = m_frameCount;
        colour = DrawSoftBodyMesh(f, st, *sb.body, buffer, colour, depthName, viewProj, sb.colour, sb.id);
    }
    // GPU liquids (PBF; stepped once per frame), drawn as alpha-blended soft sprites.
    for (const View3D::Fluid& fl : view.fluids) {
        FluidBody& st = m_fluids[fl.id];
        FluidSettings settings = fl.settings;
        settings.name = simName("3D fluid ", fl.id);
        if (st.state.frames == 0 && fl.start.empty()) { continue; } // (no start yet)
        const gfx::StorageBuffer buffer = st.frame != m_frameCount ? gfx::SimulateFluid(f, st.state, settings, fl.start, fl.dt)
                                                                   : f.Storage(settings.name + ".particles", std::max(st.state.particles, 1u) * 8u);
        st.frame = m_frameCount;
        ParticleSettings look;
        look.sizeStart = look.sizeEnd = settings.radius * 0.45f, look.additive = false;
        look.colourStart = look.colourEnd = {SrgbToLinear(fl.colour.r), SrgbToLinear(fl.colour.g), SrgbToLinear(fl.colour.b), fl.colour.a};
        const Mat4& v = view.view;
        colour = gfx::DrawParticles(f, buffer, look, colour, depthName, viewProj, {v.m[0][0], v.m[1][0], v.m[2][0]}, {v.m[0][1], v.m[1][1], v.m[2][1]}, true);
    }
    // GPU particles (stepped once per frame, drawn in every view), depth tested against the view, not written.
    for (const View3D::Particles& pd : view.particles) {
        ParticleEmitter& em = m_particles[pd.id];
        if (em.state.name == "particles") { em.state.name = simName("3D particles ", pd.id); }
        const gfx::StorageBuffer buffer = em.frame != m_frameCount ? gfx::SimulateParticles(f, em.state, pd.settings, pd.emitter, pd.dt)
                                                              : f.Storage(em.state.name, std::max<std::uint32_t>(pd.settings.maxParticles, 1u) * 8u);
        em.frame = m_frameCount;
        const Mat4& v = view.view;
        const Vec3 right{v.m[0][0], v.m[1][0], v.m[2][0]}, up{v.m[0][1], v.m[1][1], v.m[2][1]};
        colour = gfx::DrawParticles(f, buffer, pd.settings, colour, depthName, viewProj, right, up, true);
    }
    // Path tracing: the lit image replaced by a progressive path-traced one (reference mode)
    m_pathFeatures = {};
    if (rts.pathTrace && m_rt.scene.nodeCount > 0 && rtInfo.IsValid()) {
        const std::uint32_t W = std::uint32_t(std::max(view.width, 1)), H = std::uint32_t(std::max(view.height, 1));
        const gfx::ImageDesc d{W, H, gfx::Format::RGBA32F};
        // Every light of the view (not only the shaded eight): 16 floats each - position, type; direction, range;
        // linear colour x intensity, inner cone cos; outer cone cos. One is picked per bounce (next-event estimation).
        PathState& ps = m_paths[view.target.value];
        std::vector<std::uint32_t>& pathLights = ps.lights;
        pathLights.clear();
        for (const Light3D& l : view.lights) {
            const Vec3 dd = l.direction.Length() > 1e-6f ? l.direction.Normalized() : Vec3{0, -1, 0};
            const auto c = linear(l.color, l.intensity);
            for (float x : {l.position.x, l.position.y, l.position.z, float(int(l.type)), dd.x, dd.y, dd.z, std::max(l.range, 1e-4f), c[0], c[1], c[2], std::cos(l.innerCone),
                            std::cos(l.outerCone), 0.0f, 0.0f, 0.0f}) {
                pathLights.push_back(std::bit_cast<std::uint32_t>(x));
            }
        }
        const int lightCount = int(pathLights.size() / 16);
        if (pathLights.empty()) { pathLights.assign(16, 0); }
        std::uint64_t h = m_rt.version * 0x9E3779B97F4A7C15ull ^ (std::uint64_t(W) << 32 | H) ^ std::uint64_t(rts.pathBounces) << 56;
        auto mixF = [&](float v) { h = (h ^ std::bit_cast<std::uint32_t>(v)) * 0x100000001B3ull; };
        for (int c = 0; c < 4; ++c) { for (int r = 0; r < 4; ++r) { mixF(viewProj.m[c][r]); } }
        for (std::uint32_t v : pathLights) { h = (h ^ v) * 0x100000001B3ull; }
        for (float v : L.sky) { mixF(v); }
        if (h != ps.hash) { ps.hash = h, ps.samples = 0; }
        const std::string histName = "3D path " + std::to_string(view.target.value);
        const Image history = f.History(histName, d);
        const bool trace = ps.samples < std::uint32_t(std::max(rts.pathMaxSamples, 1));
        const Mat4 inv = viewProj.Inverse();
        std::vector<std::array<float, 4>> pu;
        for (int r = 0; r < 4; ++r) { pu.push_back({inv.m[0][r], inv.m[1][r], inv.m[2][r], inv.m[3][r]}); }
        pu.push_back({view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z, 0});
        pu.push_back({0, 1, 0, 0}), pu.push_back({0, 0, 0, 0}), pu.push_back(L.sky), pu.push_back(L.ground); // (5, 6: unused now)
        pu.push_back({float(ps.samples), 1.0f / float(ps.samples + 1), float(W), float(H)});
        const int bounces = std::clamp(rts.pathBounces, 1, 8);
        std::vector<Image> inputs{history}; // (then the base colour textures the BVH's triangles name)
        for (const TextureId id : m_rt.textures) { inputs.push_back(texture(id)); }
        const int texCount = int(m_rt.textures.size());
        const char* randomMode = std::getenv("MACRO_PATH_RANDOM");
        const bool sobol = !(randomMode && std::string_view(randomMode) == "hash");
        const char* terminatorMode = std::getenv("MACRO_PATH_TERMINATOR"); // (0: no shadow terminator fix - comparisons)
        const bool terminator = !(terminatorMode && std::string_view(terminatorMode) == "0");
        const std::string tagRt = std::to_string(view.target.value);
        const gfx::StorageBuffer rtBufs[] = {rtBuffers.nodes, rtBuffers.triangles, rtInfo,
                                             f.Storage("3D rt emissive " + tagRt, std::uint32_t(m_rt.emissive.size()), m_rt.emissive, m_rt.version),
                                             f.Storage("3D path lights " + tagRt, std::uint32_t(ps.lights.size()), ps.lights, h)};
        const bool hw = f.HardwareRayQuery();
        colour = f.Kernel(std::string("3D path trace ") + (trace ? "" : "(done) ") + std::to_string(view.target.value) + " t" + std::to_string(texCount) + (sobol ? "" : " hash") + (terminator ? "" : " noterm"), inputs, rtBufs, d,
                          [pu, trace, bounces, hw, lightCount, texCount, sobol, terminator](KernelContext& k) {
            using namespace macro::gfx; // (the integer ops of the random hash)
            k.SetHardwareRayQuery(hw);
            std::array<Expr, 10> u;
            for (std::size_t i = 0; i < u.size(); ++i) { u[i] = k.Uniform(pu[i]); }
            const Expr px = k.Pixel();
            const Expr prev = k.Sample(0);
            if (!trace) { return prev; }
            // random numbers: an integer hash of (pixel, frame, dimension)
            const Expr seed = IAdd(IMul(ToInt(px.x()), Bits(1973u)), IAdd(IMul(ToInt(px.y()), Bits(9277u)), IMul(ToInt(u[9].x()), Bits(26699u))));
            // Sobol-Burley 4-D sets (0: the pixel jitter; 1 + b: bounce b's direction, lobe and light), the pixel's
            // own scramble; MACRO_PATH_RANDOM=hash: the plain hash everywhere (comparisons)
            const Expr pixelSeed = IXor(IMul(ToInt(px.x()), Bits(0x8da6b343u)), IMul(ToInt(px.y()), Bits(0xd8163841u)));
            std::vector<std::array<Expr, 4>> sets;
            auto sob = [&](std::size_t set, std::size_t dim) {
                while (sets.size() <= set) { sets.push_back(SobolOwen4(ToInt(u[9].x()), IMul(IAdd(pixelSeed, Bits(std::uint32_t(sets.size()) * 0x9E3779B9u)), Bits(0x2545F491u)))); }
                return sets[set][dim];
            };
            auto rnd = [&](std::uint32_t dim) {
                Expr x = IXor(seed, Bits(dim * 0x9E3779B9u));
                x = IXor(x, IShr(x, Bits(16u))), x = IMul(x, Bits(0x7feb352du)), x = IXor(x, IShr(x, Bits(15u))), x = IMul(x, Bits(0x846ca68bu)), x = IXor(x, IShr(x, Bits(16u)));
                return ToFloat(IShr(x, Bits(8u))) * (1.0f / 16777216.0f);
            };
            // the camera ray through a jittered point of the pixel (anti-aliasing comes with the accumulation)
            auto pick = [&](std::uint32_t hashDim, std::size_t set, std::size_t dim) { return sobol ? sob(set, dim) : rnd(hashDim); };
            const Expr sx = (px.x() - 0.5f + pick(1, 0, 0)) / u[9].z() * 2.0f - 1.0f, sy = 1.0f - (px.y() - 0.5f + pick(2, 0, 1)) / u[9].w() * 2.0f;
            // two depths of the pixel give the ray's direction; it starts on that line where it passes the camera
            // (the camera itself for a perspective view, the camera's plane for an orthographic one)
            auto unproject = [&](float z) {
                const Expr clip = Combine(sx, sy, Expr(z), Expr(1.0f));
                const Expr wp = Combine(Dot4(u[0], clip), Dot4(u[1], clip), Dot4(u[2], clip), Dot4(u[3], clip));
                return Combine(wp.x() / wp.w(), wp.y() / wp.w(), wp.z() / wp.w(), Expr(0.0f));
            };
            const Expr nearP = unproject(0.25f), farP = unproject(0.75f);
            const Expr dir0 = Normalize3(farP - nearP);
            const Expr camAt = Combine(u[4].x(), u[4].y(), u[4].z(), Expr(0.0f));
            const Expr cam = nearP + dir0 * Dot3(camAt - nearP, dir0);
            auto skyOf = [&](Expr d) { return Mix(u[8], u[7], Saturate(d.y() * 0.5f + 0.5f)); };
            Expr origin = Combine(cam.x(), cam.y(), cam.z(), Expr(1.0f)); // w: still going
            Expr dir = dir0, through = Expr(1.0f), radiance = Expr(0.0f);
            for (int b = 0; b < bounces; ++b) { // (unrolled: each bounce its own trace)
                const Expr alive = origin.w();
                const Expr o = Select(alive - 0.5f, origin, Combine(1e9f, 1e9f, 1e9f, 0.0f));
                const Expr hit = gfx::RtTrace(k, 0, 1, Combine(o.x(), o.y(), o.z(), Expr(0.0f)), dir, 1000.0f, false, 1024);
                const Expr missed = Less(hit.y(), Expr(-0.5f)) * alive;
                radiance = radiance + through * skyOf(dir) * missed;
                const Expr hitNow = Less(Expr(-0.5f), hit.y()) * alive;
                const Expr at = gfx::IMul(gfx::ToInt(Max(hit.y(), Expr(0.0f))), gfx::Bits(16));
                const Expr bu = hit.z(), bv = hit.w();
                const Expr albedo = PathAlbedoAt(k, 3, 1, texCount, gfx::ToInt(Max(hit.y(), Expr(0.0f))), bu, bv, k.Load(2, at));
                Expr n = Normalize3(Xyz(k.Load(2, gfx::IAdd(at, gfx::Bits(4)))) * (1.0f - bu - bv) + Xyz(k.Load(2, gfx::IAdd(at, gfx::Bits(8)))) * bu +
                                    Xyz(k.Load(2, gfx::IAdd(at, gfx::Bits(12)))) * bv);
                const Expr flip = Select(Dot3(n, dir), Expr(-1.0f), Expr(1.0f));
                n = n * flip; // facing the ray
                const Expr p = Combine(o.x(), o.y(), o.z(), Expr(0.0f)) + dir * hit.x() + n * 1e-3f;
                const Expr shift = terminator ? TerminatorShift(k, 3, 2, gfx::ToInt(Max(hit.y(), Expr(0.0f))), bu, bv, flip) : Expr(0.0f);
                const Expr metallic = k.Load(2, gfx::IAdd(at, gfx::Bits(7))).x(), rough = k.Load(2, gfx::IAdd(at, gfx::Bits(11))).x();
                const Expr pSpec = metallic * 0.96f + 0.04f;
                const Expr emission = k.Load(3, gfx::IMul(gfx::ToInt(Max(hit.y(), Expr(0.0f))), gfx::Bits(16)));
                radiance = radiance + through * Combine(emission.x(), emission.y(), emission.z(), Expr(0.0f)) * hitNow; // emissive surfaces
                if (lightCount > 0) { // one light, picked uniformly (weight: the count), with a shadow ray - the raster's falloff
                    const Expr li = Min(Floor(pick(40 + std::uint32_t(b), std::size_t(b) + 1, 3) * float(lightCount)), Expr(float(lightCount - 1)));
                    const Expr la = gfx::IMul(gfx::ToInt(li), gfx::Bits(16));
                    radiance = radiance + through * PathLightAt(k, 4, la, p, n, -dir, albedo, metallic, rough, hitNow, shift) * float(lightCount);
                }
                // the next bounce: diffuse (cosine-weighted: the cosine and 1/pi cancel against the pdf, throughput x
                // albedo) or, with probability mix(0.04, 1, metallic), a glossy reflection (throughput x the specular
                // colour: white on dielectrics, the albedo on metals) - the lobe chosen with its own weight, so no division
                const Expr specular = Less(pick(30 + std::uint32_t(b), std::size_t(b) + 1, 2), pSpec);
                const Expr r1 = pick(10 + 2 * std::uint32_t(b), std::size_t(b) + 1, 0), r2 = pick(11 + 2 * std::uint32_t(b), std::size_t(b) + 1, 1);
                const Expr helper = Select(Less(Abs(n.y()), Expr(0.99f)), Combine(0.0f, 1.0f, 0.0f, 0.0f), Combine(1.0f, 0.0f, 0.0f, 0.0f));
                const Expr t = Normalize3(Combine(helper.y() * n.z() - helper.z() * n.y(), helper.z() * n.x() - helper.x() * n.z(), helper.x() * n.y() - helper.y() * n.x(), 0.0f));
                const Expr bt = Combine(n.y() * t.z() - n.z() * t.y(), n.z() * t.x() - n.x() * t.z(), n.x() * t.y() - n.y() * t.x(), 0.0f);
                const Expr radial = Sqrt(r1), phi = r2 * 6.2831853f;
                const Expr diffuseDir = Normalize3(t * (radial * Cos(phi)) + bt * (radial * Sin(phi)) + n * Sqrt(Max(1.0f - r1, Expr(0.0f))));
                const Expr mirror = dir - n * (Dot3(dir, n) * 2.0f);
                Expr glossy = Normalize3(mirror + diffuseDir * (rough * rough)); // (rougher: the mirror direction spread wider)
                glossy = Select(Dot3(glossy, n), glossy, mirror); // (never under the surface)
                const Expr specColour = Mix(Expr(1.0f), Combine(albedo.x(), albedo.y(), albedo.z(), Expr(1.0f)), metallic);
                dir = Select(specular - 0.5f, glossy, diffuseDir);
                through = through * Select(specular - 0.5f, specColour, Combine(albedo.x(), albedo.y(), albedo.z(), Expr(1.0f)));
                // Russian roulette from the third bounce: a path whose throughput is low ends with the chance it lacks,
                // the survivors weighted up by it (unbiased; fewer rays spent on paths that add little).
                Expr alive2 = hitNow;
                if (b >= 2) {
                    const Expr q = Clamp(Max(Max(through.x(), through.y()), through.z()), Expr(0.05f), Expr(1.0f));
                    const Expr survive = Less(rnd(50 + std::uint32_t(b)), q);
                    through = through * (1.0f / q), alive2 = alive2 * survive;
                }
                origin = Combine(p.x(), p.y(), p.z(), alive2);
            }
            const Expr sample = Combine(radiance.x(), radiance.y(), radiance.z(), Expr(1.0f));
            return prev + (sample - prev) * u[9].y(); // running mean (the first frame: the sample itself)
        });
        f.StoreHistory(histName, colour);
        if (trace) { ++ps.samples; }
        if (rts.pathFeatures) { // noise-free features from a ray through each pixel's centre
            const int featureLights = std::min(lightCount, 16);
            for (int which = 0; which < 4; ++which) {
                const std::span<const Image> textures(inputs.data() + 1, inputs.size() - 1);
                m_pathFeatures[std::size_t(which)] = f.Kernel("3D path features " + std::to_string(which) + " " + tagRt + " t" + std::to_string(texCount) + (terminator ? "" : " noterm"), textures, rtBufs, d,
                                                              [pu, hw, which, featureLights, texCount, terminator](KernelContext& k) {
                    using namespace macro::gfx;
                    k.SetHardwareRayQuery(hw);
                    std::array<Expr, 10> u;
                    for (std::size_t i = 0; i < u.size(); ++i) { u[i] = k.Uniform(pu[i]); }
                    const Expr px = k.Pixel();
                    const Expr sx = px.x() / u[9].z() * 2.0f - 1.0f, sy = 1.0f - px.y() / u[9].w() * 2.0f;
                    auto unproject = [&](float z) {
                        const Expr clip = Combine(sx, sy, Expr(z), Expr(1.0f));
                        const Expr wp = Combine(Dot4(u[0], clip), Dot4(u[1], clip), Dot4(u[2], clip), Dot4(u[3], clip));
                        return Combine(wp.x() / wp.w(), wp.y() / wp.w(), wp.z() / wp.w(), Expr(0.0f));
                    };
                    const Expr nearP = unproject(0.25f), dir = Normalize3(unproject(0.75f) - nearP);
                    const Expr camAt = Combine(u[4].x(), u[4].y(), u[4].z(), Expr(0.0f));
                    const Expr o = nearP + dir * Dot3(camAt - nearP, dir);
                    const Expr hit = RtTrace(k, 0, 1, o, dir, 1000.0f, false, 1024);
                    const Expr on = Less(Expr(-0.5f), hit.y());
                    const Expr tri = ToInt(Max(hit.y(), Expr(0.0f)));
                    const Expr at = IMul(tri, Bits(16));
                    const Expr albedo = PathAlbedoAt(k, 3, 0, texCount, tri, hit.z(), hit.w(), k.Load(2, at)) * on;
                    const Expr metallic = k.Load(2, IAdd(at, Bits(7))).x() * on, rough = k.Load(2, IAdd(at, Bits(11))).x() * on;
                    if (which == 0) { return Combine(albedo.x(), albedo.y(), albedo.z(), rough); }
                    if (which == 3) { const Expr wp = o + dir * hit.x(); return Combine(wp.x(), wp.y(), wp.z(), Expr(1.0f)) * on; }
                    const Expr bu = hit.z(), bv = hit.w();
                    Expr n = Normalize3(Xyz(k.Load(2, IAdd(at, Bits(4)))) * (1.0f - bu - bv) + Xyz(k.Load(2, IAdd(at, Bits(8)))) * bu + Xyz(k.Load(2, IAdd(at, Bits(12)))) * bv);
                    const Expr flip = Select(Dot3(n, dir), Expr(-1.0f), Expr(1.0f));
                    n = n * flip * on;
                    if (which == 1) { return Combine(n.x(), n.y(), n.z(), hit.x() * on); }
                    const Expr p = o + dir * hit.x() + n * 1e-3f;
                    const Expr emission = k.Load(3, IMul(tri, Bits(16)));
                    const Expr shift = terminator ? TerminatorShift(k, 3, 2, tri, bu, bv, flip) : Expr(0.0f);
                    Expr direct = Combine(emission.x(), emission.y(), emission.z(), Expr(0.0f)) * on; // (emission)
                    for (int li = 0; li < featureLights; ++li) { direct = direct + PathLightAt(k, 4, Bits(std::uint32_t(li * 16)), p, n, -dir, albedo, metallic, rough, on, shift); }
                    return Combine(direct.x(), direct.y(), direct.z(), metallic);
                });
            }
        }
    }
    // Post anti-aliasing on the lit view (SMAA by default).
    if (ssrHistory.IsValid()) { f.StoreHistory(ssrHistoryName, colour); }
    if (dofOn && m_depth.IsValid()) { colour = DepthOfFieldPass(f, view, colour, m_depth); }
    if (blurOn && m_depth.IsValid()) { colour = MotionBlurPass(f, view, colour, m_depth); }
    if (view.bloom) {
        // (scene-referred now: the threshold is the scene value ACES maps to 0.9, the knee widened to match)
        colour = gfx::Bloom(f, colour, {.name = "3D bloom " + std::to_string(view.target.value), .threshold = 1.77f / exposure, .softKnee = 1.0f / exposure});
    }
    { // the tone map: scene-referred linear -> display (before anti-aliasing: SMAA / FXAA see what is shown)
        const std::uint32_t W = std::uint32_t(std::max(view.width, 1)), H = std::uint32_t(std::max(view.height, 1));
        const gfx::ImageDesc d{W, H, gfx::Format::RGBA16F};
        const std::string tag = std::to_string(view.target.value);
        std::vector<Image> inputs{colour};
        int exposureSlot = -1, lutSlot = -1, lutSize = 0;
        if (view.autoExposure.enabled) {
            exposureSlot = int(inputs.size()), inputs.push_back(AutoExposure(f, view, colour, tag));
        }
        if (view.grading.enabled) {
            Image lut = view.grading.lut.IsValid() ? texture(view.grading.lut) : GradingLut(f, view.grading, tag, m_gradingLuts[view.target.value]);
            if (lut.IsValid() && lut.desc.height > 1 && lut.desc.width == lut.desc.height * lut.desc.height) {
                lutSlot = int(inputs.size()), lutSize = int(lut.desc.height), inputs.push_back(lut);
            }
        }
        const float strength = std::clamp(view.grading.strength, 0.0f, 1.0f);
        // HDR displays: the curve's shoulder moves up to the display's peak (peak * ACES(x / peak): the same slope
        // in the shadows, highlights up to `peak` times SDR white instead of clipped at white). The grading LUT
        // works on 0..1, so it sees the value over the peak.
        const float peak = m_headroom;
        colour = f.Kernel("3D tone map " + tag + (exposureSlot >= 0 ? "E" : "") + (lutSlot >= 0 ? "G" + std::to_string(lutSize) : "") + (peak > 1.0f ? "H" : ""), inputs, d,
                          [aces, exposure, exposureSlot, lutSlot, lutSize, strength, peak](KernelContext& k) {
            const Expr c = k.Sample(0);
            Expr e = Expr(exposure);
            if (exposureSlot >= 0) { e = e * Exp(k.SampleUV(exposureSlot, gfx::Combine(0.5f, 0.5f, 0.0f, 0.0f)).x() * 0.6931472f); } // (log2 of the correction)
            const Expr x = Combine(c.x(), c.y(), c.z(), 0.0f) * e;
            Expr m;
            if (peak > 1.0f) {
                const Expr p = k.Uniform({peak, 1.0f / peak, 0, 0});
                m = aces ? AcesFitted(x * p.y()) * p.x() : Min(Max(x, Expr(0.0f)), p.x());
                if (lutSlot >= 0) m = ApplyLut(k, lutSlot, lutSize, Saturate(m * p.y()), k.Uniform({strength, 0, 0, 0}).x()) * p.x();
            } else {
                m = aces ? AcesFitted(x) : Saturate(x);
                if (lutSlot >= 0) m = ApplyLut(k, lutSlot, lutSize, Saturate(m), k.Uniform({strength, 0, 0, 0}).x());
            }
            return Combine(m.x(), m.y(), m.z(), c.w());
        });
    }
    if (taa && m_upscaleTemporal) { // (Record resolves into the full-resolution history instead)
        ++taaState->frames;
    } else if (taa) { // temporal resolve: reproject last frame's result through this frame's depth, clamp, blend
        const std::uint32_t W = std::uint32_t(std::max(view.width, 1)), H = std::uint32_t(std::max(view.height, 1));
        const gfx::ImageDesc d{W, H, gfx::Format::RGBA16F};
        const std::string historyName = "3D taa " + std::to_string(view.target.value);
        const gfx::Image history = f.History(historyName, d);
        const std::string depthHistoryName = "3D taa depth " + std::to_string(view.target.value);
        const gfx::Image depthHistory = f.History(depthHistoryName, depthDesc); // (last frame's depth + motion buffer)
        const bool valid = taaState->frames > 0 && taaState->width == W && taaState->height == H;
        const Mat4 inverseView = view.view.Inverse(), prev = valid ? taaState->previousViewProjection : view.projection * view.view;
        std::array<std::array<float, 4>, 9> u{};
        for (int r = 0; r < 3; ++r) { u[std::size_t(r)] = {inverseView.m[0][r], inverseView.m[1][r], inverseView.m[2][r], inverseView.m[3][r]}; }
        for (int r = 0; r < 4; ++r) { u[std::size_t(3 + r)] = {prev.m[0][r], prev.m[1][r], prev.m[2][r], prev.m[3][r]}; }
        // (the unjittered projection: a still camera reprojects each pixel onto itself - with the jittered one the
        // history would be resampled half a pixel off every frame and the image would blur outwards)
        u[7] = {view.projection.m[0][0], view.projection.m[1][1], view.projection.m[2][0], view.projection.m[2][1]};
        u[8] = {valid ? 0.9f : 0.0f, float(W), float(H), 0.0f};
        const gfx::Image depthImage = m_depth;
        colour = f.Kernel("3D taa resolve " + std::to_string(view.target.value), {colour, history, depthImage, depthHistory}, d, [u](KernelContext& k) {
            std::array<Expr, 9> U;
            for (std::size_t i = 0; i < 9; ++i) { U[i] = k.Uniform(u[i]); }
            const Expr p = k.Pixel(); // (x + 0.5, y + 0.5): row 0 is the top (the lit vertex flips y)
            const Expr ndcX = p.x() / U[8].y() * 2.0f - 1.0f, ndcY = 1.0f - p.y() / U[8].z() * 2.0f;
            const Expr depth = Min(k.Sample(2).x(), Expr(10000.0f)); // (no geometry: far away - camera rotation still reprojects)
            const Expr view = Combine((ndcX + U[7].z()) * depth / U[7].x(), (ndcY + U[7].w()) * depth / U[7].y(), -depth, 1.0f);
            const Expr world = Combine(Dot4(U[0], view), Dot4(U[1], view), Dot4(U[2], view), 1.0f);
            const Expr clip = Combine(Dot4(U[3], world), Dot4(U[4], world), Dot4(U[5], world), Dot4(U[6], world));
            const Expr w = Max(clip.w(), Expr(1e-5f));
            const Expr uvCamera = Combine((clip.x() / w) * 0.5f + 0.5f, 0.5f - (clip.y() / w) * 0.5f, 0.0f, 0.0f);
            // Surfaces: their own motion (objects, skinning, VAT and the camera); no geometry: the camera's alone.
            const Expr dm = k.Sample(2);
            const Expr uvHere = Combine(p.x() / U[8].y(), p.y() / U[8].z(), 0.0f, 0.0f);
            const Expr surface = Less(dm.x(), Expr(60000.0f));
            const Expr uvPrev = Select(surface, uvHere + Combine(dm.y(), dm.z(), 0.0f, 0.0f), uvCamera);
            const Expr onScreen = Less(Expr(0.0f), uvPrev.x()) * Less(uvPrev.x(), Expr(1.0f)) * Less(Expr(0.0f), uvPrev.y()) * Less(uvPrev.y(), Expr(1.0f)) * Less(Expr(0.0f), clip.w());
            // The neighbourhood's colour box (3x3): history outside it is a different surface now (no ghosts).
            const Expr c = k.Sample(0);
            Expr lo = c, hi = c;
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    if (x == 0 && y == 0) { continue; }
                    const Expr n = k.Sample(0, x, y);
                    lo = Min(lo, n), hi = Max(hi, n);
                }
            }
            const Expr h = Clamp(k.SampleUV(1, uvPrev), lo, hi);
            // Disocclusion: what was at uvPrev last frame must be this surface (its depth then, w of the motion
            // buffer; no geometry: no geometry) - else the history is something now hidden or gone (no ghost trail).
            // Against the 3x3 neighbourhood's range: a silhouette pixel jitters between the surface and what is
            // behind it, and either is a fair history there.
            Expr dLo = Expr(1e9f), dHi = Expr(0.0f);
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    const Expr n = k.Sample(2, x, y);
                    const Expr e = Select(Less(n.x(), Expr(60000.0f)), n.w(), Expr(kNoDepth));
                    dLo = Min(dLo, e), dHi = Max(dHi, e);
                }
            }
            const Expr stored = k.SampleNearest(3, uvPrev).x();
            const Expr same = Less(dLo * 0.95f - 0.05f, stored) * Less(stored, dHi * 1.05f + 0.05f);
            const Expr weight = U[8].x() * onScreen * same;
            return Mix(c, h, weight);
        });
        f.StoreHistory(historyName, colour);
        f.StoreHistory(depthHistoryName, depthImage);
        taaState->previousViewProjection = view.projection * view.view, taaState->width = W, taaState->height = H, ++taaState->frames;
    } else if (view.antiAlias == View3D::AntiAlias::Smaa || (view.antiAlias == View3D::AntiAlias::Taa && !perspective)) {
        colour = gfx::Smaa(f, colour, {.name = "3D smaa " + std::to_string(view.target.value)});
    } else if (view.antiAlias == View3D::AntiAlias::Fxaa) {
        colour = gfx::Fxaa(f, colour, {.name = "3D fxaa " + std::to_string(view.target.value)});
    }
    if (const View3D::Lens& lens = view.lens; lens.enabled && (lens.vignette > 0 || lens.chromatic > 0 || lens.grain > 0 || lens.sharpen > 0)) {
        const std::uint32_t W = std::uint32_t(std::max(view.width, 1)), H = std::uint32_t(std::max(view.height, 1));
        const std::array<float, 4> u0{std::clamp(lens.vignette, 0.0f, 1.0f), std::clamp(lens.vignetteRadius, 0.05f, 2.0f), lens.chromatic, std::clamp(lens.grain, 0.0f, 1.0f)};
        const std::array<float, 4> u1{std::clamp(lens.sharpen, 0.0f, 1.0f), float(m_frameCount % 1024), float(W), float(H)};
        const bool ca = lens.chromatic > 0, sharpen = lens.sharpen > 0, grain = lens.grain > 0, vignette = lens.vignette > 0;
        const Image in[] = {colour};
        colour = f.Kernel(std::string("3D lens") + (ca ? " ca" : "") + (sharpen ? " sharpen" : "") + (grain ? " grain" : "") + (vignette ? " vignette" : ""), in,
                          {W, H, gfx::Format::RGBA16F}, [=](KernelContext& k) {
            using namespace macro::gfx;
            const Expr a = k.Uniform(u0), b = k.Uniform(u1);
            const Expr px = k.Pixel();
            const Expr uv = Combine(px.x() / b.z(), px.y() / b.w(), 0.0f, 0.0f);
            const Expr centre = k.Sample(0);
            Expr c = centre;
            if (ca) { // red out, blue in, along the line from the centre (wider at the edges)
                const Expr d = Combine((uv.x() - 0.5f) * 2.0f, (uv.y() - 0.5f) * 2.0f, 0.0f, 0.0f);
                const Expr shift = Combine(d.x() / b.z(), d.y() / b.w(), 0.0f, 0.0f) * (a.z() * 0.7071f);
                const Expr r = k.SampleUV(0, uv + shift), bl = k.SampleUV(0, uv - shift);
                c = Combine(r.x(), centre.y(), bl.z(), centre.w());
            }
            if (sharpen) { // contrast-adaptive (AMD CAS-like): the cross neighbours; less where contrast is already high
                const Expr n = k.Sample(0, 0, -1), s = k.Sample(0, 0, 1), e = k.Sample(0, 1, 0), w = k.Sample(0, -1, 0);
                const Expr lo = Min(Min(Min(n, s), Min(e, w)), centre), hi = Max(Max(Max(n, s), Max(e, w)), centre);
                const Expr amp = Saturate(Min(lo, Expr(1.0f) - hi) / Max(hi, Expr(1e-4f)));
                const Expr wgt = Sqrt(amp) * (b.x() * -0.125f - 0.075f); // (-1/8 .. -1/5)
                const Expr sharp = (centre + (n + s + e + w) * wgt) / (wgt * 4.0f + 1.0f);
                c = c + (Saturate(sharp) - centre);
            }
            if (vignette) {
                const Expr dx = (uv.x() - 0.5f) * (b.z() / b.w()), dy = uv.y() - 0.5f;
                const Expr r = Sqrt(dx * dx + dy * dy) / Sqrt(Expr(0.25f) * (b.z() / b.w()) * (b.z() / b.w()) + 0.25f);
                const Expr fall = Saturate((r - a.y()) / Max(Expr(1.0f) - a.y(), Expr(0.05f)));
                c = c * (Expr(1.0f) - a.x() * fall * fall);
            }
            if (grain) { // per pixel and frame noise, stronger in the darks (film)
                Expr h = IAdd(IMul(ToInt(px.x()), Bits(1973u)), IAdd(IMul(ToInt(px.y()), Bits(9277u)), IMul(ToInt(b.y()), Bits(26699u))));
                h = IXor(h, IShr(h, Bits(16u))), h = IMul(h, Bits(0x7feb352du)), h = IXor(h, IShr(h, Bits(15u))), h = IMul(h, Bits(0x846ca68bu)), h = IXor(h, IShr(h, Bits(16u)));
                const Expr noise = ToFloat(IShr(h, Bits(8u))) * (1.0f / 16777216.0f) - 0.5f;
                const Expr luma = Dot3(c, Combine(0.2126f, 0.7152f, 0.0722f, 0.0f));
                c = c + Combine(noise, noise, noise, 0.0f) * (a.w() * (Expr(1.0f) - Saturate(luma) * 0.6f));
            }
            return Combine(Max(c.x(), Expr(0.0f)), Max(c.y(), Expr(0.0f)), Max(c.z(), Expr(0.0f)), centre.w());
        });
    }
    return colour;
}


/// Render scale: the scene is recorded at scale x the target's size, then brought up to it. With TAA: a temporal
/// upscale (TAAU) - each output pixel takes this frame's low-resolution sample at its position (the jitter undone,
/// bilinear) and last frame's full-resolution result reprojected through the scene's motion, clamped to the low-res
/// neighbourhood, blended 1:9 (more samples per output pixel than plain TAA needs). Without TAA: bilinear + a
/// contrast-adaptive sharpen (FSR 1's RCAS idea). Either way ~1/scale^2 less shading work.
Image GfxScene3D::Record(gfx::FrameBuilder& f, const View3D& view, const TextureLookup& texture) {
    const float scale = std::clamp(view.renderScale, 0.25f, 1.0f);
    const int W = std::max(view.width, 1), H = std::max(view.height, 1);
    const int rw = std::max(1, int(std::lround(float(W) * scale))), rh = std::max(1, int(std::lround(float(H) * scale)));
    if (scale >= 0.999f || (rw == W && rh == H) || view.keepTarget) { return RecordScene(f, view, texture); }
    const bool perspective = std::fabs(view.projection.m[2][3] + 1.0f) < 1e-3f && std::fabs(view.projection.m[3][3]) < 1e-3f;
    const bool temporal = view.antiAlias == View3D::AntiAlias::Taa && perspective;
    // (the view is the device's own per-frame copy: its size is swapped for the recording and put back)
    View3D& v = const_cast<View3D&>(view);
    struct Restore { View3D& v; int w, h; ~Restore() { v.width = w, v.height = h; } } restore{v, view.width, view.height};
    v.width = rw, v.height = rh;
    m_upscaleTemporal = temporal;
    const Image low = RecordScene(f, v, texture);
    m_upscaleTemporal = false;
    v.width = restore.w, v.height = restore.h;
    const gfx::ImageDesc out{std::uint32_t(W), std::uint32_t(H), gfx::Format::RGBA16F};
    const std::array<float, 4> sizes{float(W), float(H), float(rw), float(rh)};
    if (!temporal || !m_depth.IsValid()) {
        const Image in[] = {low};
        return f.Kernel("3D upscale", in, out, [sizes](KernelContext& k) {
            const Expr sz = k.Uniform(sizes), px = k.Pixel();
            const Expr uv = Combine(px.x() / sz.x(), px.y() / sz.y(), 0.0f, 0.0f);
            const Expr t = Combine(1.0f / sz.z(), 1.0f / sz.w(), 0.0f, 0.0f);
            const Expr c = k.SampleUV(0, uv);
            const Expr n = k.SampleUV(0, uv - Combine(Expr(0.0f), t.y(), 0.0f, 0.0f)), s = k.SampleUV(0, uv + Combine(Expr(0.0f), t.y(), 0.0f, 0.0f));
            const Expr e = k.SampleUV(0, uv + Combine(t.x(), Expr(0.0f), 0.0f, 0.0f)), w = k.SampleUV(0, uv - Combine(t.x(), Expr(0.0f), 0.0f, 0.0f));
            const Expr lo = Min(Min(Min(n, s), Min(e, w)), c), hi = Max(Max(Max(n, s), Max(e, w)), c);
            // RCAS-like: sharpen less where the neighbourhood already spans a lot (no halos on hard edges)
            const Expr amount = Saturate(Min(lo, Expr(1.0f) - hi) / Max(hi, Expr(1e-4f))) * -0.15f;
            const Expr sharp = (c + (n + s + e + w) * amount) / (Expr(1.0f) + amount * 4.0f);
            return Combine(Max(sharp.x(), Expr(0.0f)), Max(sharp.y(), Expr(0.0f)), Max(sharp.z(), Expr(0.0f)), c.w());
        });
    }
    TaaState& st = m_taau[view.target.value];
    const std::string historyName = "3D taau " + std::to_string(view.target.value);
    const Image history = f.History(historyName, out);
    const bool valid = st.frames > 0 && st.width == std::uint32_t(W) && st.height == std::uint32_t(H);
    const Mat4 inverseView = view.view.Inverse(), prev = valid ? st.previousViewProjection : view.projection * view.view;
    std::array<std::array<float, 4>, 10> u{};
    for (int r = 0; r < 3; ++r) { u[std::size_t(r)] = {inverseView.m[0][r], inverseView.m[1][r], inverseView.m[2][r], inverseView.m[3][r]}; }
    for (int r = 0; r < 4; ++r) { u[std::size_t(3 + r)] = {prev.m[0][r], prev.m[1][r], prev.m[2][r], prev.m[3][r]}; }
    u[7] = {view.projection.m[0][0], view.projection.m[1][1], view.projection.m[2][0], view.projection.m[2][1]};
    u[8] = sizes;
    u[9] = {valid ? 0.9f : 0.0f, m_lastJitter[0] * 0.5f, -m_lastJitter[1] * 0.5f, 0.0f}; // (jitter in uv: y down)
    const Image depth = m_depth;
    const Image result = f.Kernel("3D taau resolve " + std::to_string(view.target.value), {low, history, depth}, out, [u](KernelContext& k) {
        std::array<Expr, 10> U;
        for (std::size_t i = 0; i < 10; ++i) { U[i] = k.Uniform(u[i]); }
        const Expr p = k.Pixel();
        const Expr uv = Combine(p.x() / U[8].x(), p.y() / U[8].y(), 0.0f, 0.0f);
        const Expr t = Combine(1.0f / U[8].z(), 1.0f / U[8].w(), 0.0f, 0.0f);
        // this frame's sample where this output pixel's centre landed in the jittered low-res image
        const Expr at = uv + Combine(U[9].y(), U[9].z(), 0.0f, 0.0f);
        const Expr c = k.SampleUV(0, at);
        Expr lo = c, hi = c;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                if (x == 0 && y == 0) { continue; }
                const Expr n = k.SampleUV(0, at + Combine(t.x() * float(x), t.y() * float(y), 0.0f, 0.0f));
                lo = Min(lo, n), hi = Max(hi, n);
            }
        }
        // reprojection: surfaces by their motion, no geometry by the camera's
        const Expr dm = k.SampleNearest(2, at);
        const Expr depthHere = Min(dm.x(), Expr(10000.0f));
        const Expr ndcX = uv.x() * 2.0f - 1.0f, ndcY = 1.0f - uv.y() * 2.0f;
        const Expr viewPos = Combine((ndcX + U[7].z()) * depthHere / U[7].x(), (ndcY + U[7].w()) * depthHere / U[7].y(), depthHere * -1.0f, 1.0f);
        const Expr world = Combine(Dot4(U[0], viewPos), Dot4(U[1], viewPos), Dot4(U[2], viewPos), 1.0f);
        const Expr clip = Combine(Dot4(U[3], world), Dot4(U[4], world), Dot4(U[5], world), Dot4(U[6], world));
        const Expr w = Max(clip.w(), Expr(1e-5f));
        const Expr uvCamera = Combine((clip.x() / w) * 0.5f + 0.5f, 0.5f - (clip.y() / w) * 0.5f, 0.0f, 0.0f);
        const Expr surface = Less(dm.x(), Expr(60000.0f));
        const Expr uvPrev = Select(surface, uv + Combine(dm.y(), dm.z(), 0.0f, 0.0f), uvCamera);
        const Expr onScreen = Less(Expr(0.0f), uvPrev.x()) * Less(uvPrev.x(), Expr(1.0f)) * Less(Expr(0.0f), uvPrev.y()) * Less(uvPrev.y(), Expr(1.0f)) * Less(Expr(0.0f), clip.w());
        const Expr h = Clamp(k.SampleUV(1, uvPrev), lo, hi);
        return Mix(c, h, U[9].x() * onScreen);
    });
    f.StoreHistory(historyName, result);
    st.previousViewProjection = view.projection * view.view, st.width = std::uint32_t(W), st.height = std::uint32_t(H), ++st.frames;
    return result;
}

} // namespace macro::gfx3d
