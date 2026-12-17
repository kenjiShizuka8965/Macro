#pragma once
// gfx standard library: signed-distance primitives as kernel-graph builders (see Math.hpp). Sources: the standard
// geometric forms (Inigo Quilez documents the same formulas on iquilezles.org/articles/distfunctions - no licence
// grant there, so these are re-derived from the geometry: sphere |p|-r; box the max/max-component form; capsule =
// distance to a segment; torus |(|p.xz|-r)|-h); the quadratic smooth minimum is Quilez's polynomial smin (also in
// the report-F verification scripts).
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// Distance to a sphere of radius r at the origin (negative inside).
inline Expr SdSphere(Expr p, float r) { return Length3(p) - r; }

/// Distance to a box with half-extents b at the origin (negative inside).
inline Expr SdBox(Expr p, Vec3 b) {
    const Expr d = Abs(p) - Combine(b.x, b.y, b.z, 0);
    const Expr outside = Length3(Max(d, Expr(0.0f)));
    const Expr inside = Min(Max(d.x(), Max(d.y(), d.z())), Expr(0.0f));
    return outside + inside;
}

/// Distance to a capsule from a to b with radius r (the segment distance minus r).
inline Expr SdCapsule(Expr p, Vec3 a, Vec3 b, float r) {
    const Expr pa = p - Combine(a.x, a.y, a.z, 0), ba = Combine(b.x - a.x, b.y - a.y, b.z - a.z, 0);
    const Expr h = Saturate(Dot3(pa, ba) / Max(Dot3(ba, ba), Expr(1e-12f)));
    return Length3(pa - ba * h) - r;
}

/// Distance to a torus at the origin, main radius r, tube radius t, around the y axis.
inline Expr SdTorus(Expr p, float r, float t) {
    const Expr qx = Sqrt(p.x() * p.x() + p.z() * p.z()) - r; // (|p.xz| - r, p.y)
    return Sqrt(qx * qx + p.y() * p.y()) - t;
}

/// Quadratic smooth minimum (Quilez): a C1 blend of width k - k is also the blend's bounding-box inflation.
inline Expr SmoothMin(Expr a, Expr b, float k) {
    const Expr h = Saturate(0.5f + 0.5f * (b - a) / k);
    return Mix(b, a, h) - k * h * (1.0f - h);
}

} // namespace macro::gfx::lib
