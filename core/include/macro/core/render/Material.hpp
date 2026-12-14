#pragma once
// 2D materials written in C++ with the gfx kernel ops: one definition that runs on every device - the gfx
// backends (Vulkan, WebGPU, software) evaluate the op graph directly, the OpenGL device gets GLSL generated from it.
//
//   ShaderId track = renderer.CreateMaterial([](MaterialContext& m) {
//       Expr f = m.Texture(0, m.Local() * 0.5f + 0.5f);          // distance field, bilinear
//       Expr road = Saturate(0.5f - (f.x() - 7.0f) / Fwidth(f.x()));
//       return Combine(road, road, road, 1.0f) * m.Colour();
//   });
//   renderer.DrawMaterial({.material = track, .texture0 = field, .center = ..., .size = ...});
//
// The quad's standard inputs (the same names the GLSL materials had):
//   Local()  -1..1 across the quad            Uv()     texture coordinates (rows top-down, like the images)
//   World()  position in world metres (or canvas units)   Colour() the draw's colour (linear)
//   Params() the draw's 4 parameters           Time()   seconds since start
//   Texture(i, uv) filtered as texture i says (Linear: bilinear), TextureNearest(i, uv), Texel(i, x, y) exact texel
// The function runs once, when the material is created: it records an op graph, which the devices keep (so a
// game library can be reloaded while its materials are drawn).
// Colours are linear on the gfx devices (blending in linear light); Srgb(0x2F6B35) converts authored hex colours.
// The OpenGL device keeps its classic gamma-space maths: there Srgb() and Colour() pass values through unchanged,
// so the same material looks as it always did on GL and correct on gfx.
#include <array>
#include <cmath>
#include <functional>
#include "macro/core/gfx/Kernel.hpp"

namespace macro {

using gfx::Expr;

class MaterialContext {
public:
    explicit MaterialContext(gfx::KernelContext& k, bool linearColours = true) : m_k(k), m_linearColours(linearColours) {}
    Expr Local() const { return m_k.Varying(0).Swz(0, 1, 0, 1); }   ///< .xy (zw repeat xy)
    Expr Uv() const { return m_k.Varying(0).Swz(2, 3, 2, 3); }
    Expr World() const { return m_k.Varying(1).Swz(0, 1, 0, 1); }
    Expr Colour() const { return m_k.Varying(2); }
    Expr Params() const { return m_k.Varying(3); }
    Expr Time() {
        if (!m_timeExpr.graph) { m_timeExpr = m_k.Uniform(0.0f), m_timeUniform = m_timeExpr.graph->Nodes()[m_timeExpr.id].uniform; }
        return m_timeExpr;
    }
    /// Recorded as a bilinear sample; devices switch it to nearest for textures created with TextureFilter::Nearest.
    Expr Texture(int i, Expr uv) { return m_k.SampleUV(i, uv); }
    Expr TextureNearest(int i, Expr uv) { return m_k.SampleNearest(i, uv); }
    Expr Texel(int i, int x, int y) { return m_k.Texel(i, m_k.Const(float(x), float(y), 0.0f, 0.0f)); }
    Expr Const(float x, float y, float z, float w) { return m_k.Const(x, y, z, w); }
    /// sRGB hex colour (0xRRGGBB) as a linear colour with alpha 1.
    Expr Srgb(std::uint32_t rgb) {
        auto lin = [this](std::uint32_t c) {
            const float v = float(c & 255u) / 255.0f;
            if (!m_linearColours) { return v; }
            return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        };
        return m_k.Const(lin(rgb >> 16), lin(rgb >> 8), lin(rgb), 1.0f);
    }
    gfx::KernelContext& Kernel() { return m_k; }
    /// Frame-uniform index of Time() (kNone if unused): the GL device maps it to its uTime uniform.
    std::uint32_t TimeUniform() const { return m_timeUniform; }

private:
    gfx::KernelContext& m_k;
    bool m_linearColours;
    Expr m_timeExpr;
    std::uint32_t m_timeUniform = gfx::kNone;
};

/// Returns the colour (linear, straight alpha) of one pixel of the quad.
using MaterialFn = std::function<Expr(MaterialContext&)>;

} // namespace macro
