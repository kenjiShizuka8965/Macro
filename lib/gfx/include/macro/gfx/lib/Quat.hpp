#pragma once
// gfx standard library: quaternion helpers as kernel-graph builders (see Math.hpp), a quaternion in the xyzw of a
// float4. Sources: the standard formulas as in linmath.h (WTFPL) and GLM (MIT) - Hamilton product, the efficient
// rotation of a vector, slerp with the dot < 0 flip (the anti-parallel pitfall), axis-angle construction.
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// Hamilton product a * b (combines two rotations).
inline Expr QuatMul(Expr a, Expr b) {
    const Expr xyz = a.Swz(3, 3, 3, 3) * b.Swz(0, 1, 2, 3) + b.Swz(3, 3, 3, 3) * a.Swz(0, 1, 2, 3) + Cross3(a.Swz(0, 1, 2, 3), b.Swz(0, 1, 2, 3));
    const Expr w = a.w() * b.w() - (a.x() * b.x() + a.y() * b.y() + a.z() * b.z());
    return Combine(xyz.x(), xyz.y(), xyz.z(), w);
}

/// Rotates v by the unit quaternion q (the efficient form, no matrix): v + 2 cross(q.xyz, cross(q.xyz, v) + w v).
inline Expr QuatRotate(Expr q, Expr v) {
    const Expr axis = q.Swz(0, 1, 2, 3);
    const Expr t = Cross3(axis, v) + axis * q.w();
    return v + (Cross3(axis, t) * 2.0f);
}

/// Slerp between unit quaternions along the shortest arc: b is flipped when dot(a, b) < 0 (the double-cover fix),
/// tiny angles fall back to a normalised lerp.
inline Expr QuatSlerp(Expr a, Expr b, Expr t) {
    const Expr dot = a.x() * b.x() + a.y() * b.y() + a.z() * b.z() + a.w() * b.w();
    const Expr flip = Select(Less(dot, Expr(0.0f)), Expr(-1.0f), Expr(1.0f)); // dot < 0: negate b
    const Expr bn = b * flip;
    const Expr cosTheta = Clamp(dot * flip, Expr(-1.0f), Expr(1.0f));
    const Expr theta = Atan2(Sqrt(Max(1.0f - cosTheta * cosTheta, Expr(0.0f))), cosTheta); // acos, branch-free
    const Expr sinTheta = Sin(theta);
    const Expr sinSafe = Max(sinTheta, Expr(1e-6f));
    const Expr norm = Sqrt(Max(Dot4(a, a), Expr(1e-12f)));
    const Expr slerp = (a * (Sin((1.0f - t) * theta) / sinSafe) + bn * (Sin(t * theta) / sinSafe)) / norm;
    const Expr lerp = Mix(a, bn, t); // nearly parallel: a normalised lerp is numerically safer
    return Select(sinTheta - 1e-4f, slerp, lerp / Sqrt(Max(Dot4(lerp, lerp), Expr(1e-12f))));
}

/// A unit quaternion rotating by `angle` radians around `axis` (the axis is normalised first).
inline Expr QuatFromAxisAngle(Expr axis, Expr angle) {
    const Expr n = Normalize3(axis);
    const Expr half = angle * 0.5f;
    return Combine(n.x() * Sin(half), n.y() * Sin(half), n.z() * Sin(half), Cos(half));
}

} // namespace macro::gfx::lib
