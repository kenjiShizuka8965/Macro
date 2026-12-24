#pragma once
// 3D maths in the same style as Math.hpp. Right-handed: +X right, +Y up, -Z forward (glTF's convention), metres.
// Matrices are column-major (m[col][row]) and multiply column vectors: world = model * local.
// Clip space depth is 0..1 (Vulkan, Metal, WebGPU, D3D); the GL backend remaps it with one multiply.
#include <cmath>

#include "macro/core/Math.hpp"

namespace macro {

struct Vec3 {
    float x = 0, y = 0, z = 0;

    constexpr Vec3 operator+(Vec3 o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(Vec3 o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator-() const noexcept { return {-x, -y, -z}; }
    constexpr Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator*(Vec3 o) const noexcept { return {x * o.x, y * o.y, z * o.z}; }
    constexpr Vec3 operator/(float s) const noexcept { return {x / s, y / s, z / s}; }
    constexpr Vec3& operator+=(Vec3 o) noexcept { x += o.x, y += o.y, z += o.z; return *this; }
    constexpr Vec3& operator-=(Vec3 o) noexcept { x -= o.x, y -= o.y, z -= o.z; return *this; }
    constexpr Vec3& operator*=(float s) noexcept { x *= s, y *= s, z *= s; return *this; }
    constexpr bool operator==(const Vec3&) const noexcept = default;

    float Length() const noexcept { return std::sqrt(x * x + y * y + z * z); }
    constexpr float LengthSquared() const noexcept { return x * x + y * y + z * z; }
    Vec3 Normalized() const noexcept {
        const float l = Length();
        return l > 1e-12f ? *this / l : Vec3{};
    }
};
constexpr Vec3 operator*(float s, Vec3 v) noexcept { return v * s; }
constexpr float Dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr Vec3 Cross(Vec3 a, Vec3 b) noexcept { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
constexpr Vec3 Min(Vec3 a, Vec3 b) noexcept { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
constexpr Vec3 Max(Vec3 a, Vec3 b) noexcept { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

struct Vec4 {
    float x = 0, y = 0, z = 0, w = 0;
    constexpr Vec4 operator+(Vec4 o) const noexcept { return {x + o.x, y + o.y, z + o.z, w + o.w}; }
    constexpr Vec4 operator-(Vec4 o) const noexcept { return {x - o.x, y - o.y, z - o.z, w - o.w}; }
    constexpr Vec4 operator*(float s) const noexcept { return {x * s, y * s, z * s, w * s}; }
    constexpr Vec3 Xyz() const noexcept { return {x, y, z}; }
    constexpr bool operator==(const Vec4&) const noexcept = default;
};
constexpr float Dot(Vec4 a, Vec4 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

/// Unit quaternion rotation (x, y, z = axis * sin(angle / 2), w = cos(angle / 2)), as glTF stores them.
struct Quat {
    float x = 0, y = 0, z = 0, w = 1;

    static Quat AxisAngle(Vec3 axis, float radians) noexcept {
        const Vec3 a = axis.Normalized() * std::sin(radians * 0.5f);
        return {a.x, a.y, a.z, std::cos(radians * 0.5f)};
    }
    /// Yaw (around +Y), then pitch (around +X), then roll (around -Z): a first-person camera.
    static Quat Euler(float yaw, float pitch, float roll = 0.0f) noexcept {
        return AxisAngle({0, 1, 0}, yaw) * AxisAngle({1, 0, 0}, pitch) * AxisAngle({0, 0, -1}, roll);
    }
    constexpr Quat operator*(Quat o) const noexcept {
        return {w * o.x + x * o.w + y * o.z - z * o.y, w * o.y - x * o.z + y * o.w + z * o.x,
                w * o.z + x * o.y - y * o.x + z * o.w, w * o.w - x * o.x - y * o.y - z * o.z};
    }
    constexpr Quat Conjugate() const noexcept { return {-x, -y, -z, w}; }
    Quat Normalized() const noexcept {
        const float l = std::sqrt(x * x + y * y + z * z + w * w);
        return l > 1e-12f ? Quat{x / l, y / l, z / l, w / l} : Quat{};
    }
    /// Rotates a vector (v' = q v q*), in the cheap form: v + 2w(u x v) + 2u x (u x v).
    constexpr Vec3 Rotate(Vec3 v) const noexcept {
        const Vec3 u{x, y, z};
        const Vec3 t = Cross(u, v) * 2.0f;
        return v + t * w + Cross(u, t);
    }
    constexpr bool operator==(const Quat&) const noexcept = default;
};

/// Shortest-path spherical interpolation (falls back to normalised lerp when nearly parallel).
inline Quat Slerp(Quat a, Quat b, float t) noexcept {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}, d = -d; }
    if (d > 0.9995f) {
        return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t}.Normalized();
    }
    const float theta = std::acos(d), s = std::sin(theta);
    const float wa = std::sin((1 - t) * theta) / s, wb = std::sin(t * theta) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

struct Mat4 {
    float m[4][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};

    static constexpr Mat4 Identity() noexcept { return {}; }
    static constexpr Mat4 Translation(Vec3 t) noexcept {
        Mat4 r;
        r.m[3][0] = t.x, r.m[3][1] = t.y, r.m[3][2] = t.z;
        return r;
    }
    static constexpr Mat4 Scale(Vec3 s) noexcept {
        Mat4 r;
        r.m[0][0] = s.x, r.m[1][1] = s.y, r.m[2][2] = s.z;
        return r;
    }
    static constexpr Mat4 Rotation(Quat q) noexcept {
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
        Mat4 r;
        r.m[0][0] = 1 - 2 * (yy + zz), r.m[0][1] = 2 * (xy + wz), r.m[0][2] = 2 * (xz - wy);
        r.m[1][0] = 2 * (xy - wz), r.m[1][1] = 1 - 2 * (xx + zz), r.m[1][2] = 2 * (yz + wx);
        r.m[2][0] = 2 * (xz + wy), r.m[2][1] = 2 * (yz - wx), r.m[2][2] = 1 - 2 * (xx + yy);
        return r;
    }
    /// Translation * Rotation * Scale (glTF node order).
    static constexpr Mat4 Trs(Vec3 t, Quat r, Vec3 s) noexcept {
        Mat4 out = Rotation(r);
        for (int c = 0; c < 3; ++c) {
            const float k = c == 0 ? s.x : c == 1 ? s.y : s.z;
            out.m[c][0] *= k, out.m[c][1] *= k, out.m[c][2] *= k;
        }
        out.m[3][0] = t.x, out.m[3][1] = t.y, out.m[3][2] = t.z;
        return out;
    }
    /// Perspective projection, vertical field of view, depth 0 (near) .. 1 (far).
    static Mat4 Perspective(float fovY, float aspect, float zNear, float zFar) noexcept {
        const float f = 1.0f / std::tan(fovY * 0.5f);
        Mat4 r;
        r.m[0][0] = f / aspect;
        r.m[1][1] = f;
        r.m[2][2] = zFar / (zNear - zFar);
        r.m[2][3] = -1.0f;
        r.m[3][2] = zNear * zFar / (zNear - zFar);
        r.m[3][3] = 0.0f;
        return r;
    }
    /// Orthographic projection of a box (depth 0..1), e.g. for directional-light shadow maps.
    static constexpr Mat4 Orthographic(float left, float right, float bottom, float top, float zNear, float zFar) noexcept {
        Mat4 r;
        r.m[0][0] = 2 / (right - left), r.m[1][1] = 2 / (top - bottom), r.m[2][2] = 1 / (zNear - zFar);
        r.m[3][0] = -(right + left) / (right - left), r.m[3][1] = -(top + bottom) / (top - bottom), r.m[3][2] = zNear / (zNear - zFar);
        return r;
    }
    /// View matrix of a camera at `eye` looking at `target`.
    static Mat4 LookAt(Vec3 eye, Vec3 target, Vec3 up = {0, 1, 0}) noexcept {
        const Vec3 f = (target - eye).Normalized(), s = Cross(f, up).Normalized(), u = Cross(s, f);
        Mat4 r;
        r.m[0][0] = s.x, r.m[1][0] = s.y, r.m[2][0] = s.z;
        r.m[0][1] = u.x, r.m[1][1] = u.y, r.m[2][1] = u.z;
        r.m[0][2] = -f.x, r.m[1][2] = -f.y, r.m[2][2] = -f.z;
        r.m[3][0] = -Dot(s, eye), r.m[3][1] = -Dot(u, eye), r.m[3][2] = Dot(f, eye);
        return r;
    }

    constexpr Mat4 operator*(const Mat4& o) const noexcept {
        Mat4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                r.m[c][row] = m[0][row] * o.m[c][0] + m[1][row] * o.m[c][1] + m[2][row] * o.m[c][2] + m[3][row] * o.m[c][3];
            }
        }
        return r;
    }
    constexpr Vec4 operator*(Vec4 v) const noexcept {
        return {m[0][0] * v.x + m[1][0] * v.y + m[2][0] * v.z + m[3][0] * v.w, m[0][1] * v.x + m[1][1] * v.y + m[2][1] * v.z + m[3][1] * v.w,
                m[0][2] * v.x + m[1][2] * v.y + m[2][2] * v.z + m[3][2] * v.w, m[0][3] * v.x + m[1][3] * v.y + m[2][3] * v.z + m[3][3] * v.w};
    }
    constexpr Vec3 TransformPoint(Vec3 p) const noexcept { return (*this * Vec4{p.x, p.y, p.z, 1}).Xyz(); }
    constexpr Vec3 TransformDirection(Vec3 d) const noexcept { return (*this * Vec4{d.x, d.y, d.z, 0}).Xyz(); }
    constexpr Vec3 Translation() const noexcept { return {m[3][0], m[3][1], m[3][2]}; }
    constexpr Mat4 Transposed() const noexcept {
        Mat4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) { r.m[c][row] = m[row][c]; }
        }
        return r;
    }
    /// General inverse (cofactors). Returns identity for a singular matrix.
    Mat4 Inverse() const noexcept;
    const float* Data() const noexcept { return &m[0][0]; }
    constexpr bool operator==(const Mat4&) const noexcept = default;
};

/// Rotation from an orthonormal basis: the columns of a rotation matrix (where X, Y and Z end up). Shepperd's method.
inline Quat QuatFromBasis(Vec3 x, Vec3 y, Vec3 z) noexcept {
    const float trace = x.x + y.y + z.z;
    Quat q;
    if (trace > 0) {
        const float s = std::sqrt(trace + 1.0f) * 2;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(1.0f + x.x - y.y - z.z) * 2;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(1.0f + y.y - x.x - z.z) * 2;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(1.0f + z.z - x.x - y.y) * 2;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    return q.Normalized();
}
/// The rotation of a transform (its columns normalised: scale removed).
inline Quat RotationOf(const Mat4& m) noexcept {
    const Vec3 x{m.m[0][0], m.m[0][1], m.m[0][2]}, y{m.m[1][0], m.m[1][1], m.m[1][2]}, z{m.m[2][0], m.m[2][1], m.m[2][2]};
    return QuatFromBasis(x.Normalized(), y.Normalized(), z.Normalized());
}

inline Mat4 Mat4::Inverse() const noexcept {
    const float* a = &m[0][0];
    float inv[16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    const float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (std::fabs(det) < 1e-20f) { return {}; }
    Mat4 r;
    float* o = &r.m[0][0];
    for (int i = 0; i < 16; ++i) { o[i] = inv[i] / det; }
    return r;
}

/// Axis-aligned box (empty when min > max).
struct Aabb {
    Vec3 min{1e30f, 1e30f, 1e30f}, max{-1e30f, -1e30f, -1e30f};
    constexpr bool Empty() const noexcept { return min.x > max.x; }
    constexpr void Add(Vec3 p) noexcept { min = Min(min, p), max = Max(max, p); }
    constexpr void Add(const Aabb& b) noexcept { if (!b.Empty()) { min = Min(min, b.min), max = Max(max, b.max); } }
    constexpr Vec3 Center() const noexcept { return (min + max) * 0.5f; }
    constexpr Vec3 Extent() const noexcept { return (max - min) * 0.5f; }
    /// The box around this box after a transform (Arvo 1990: per-axis abs of the matrix).
    Aabb Transformed(const Mat4& t) const noexcept {
        if (Empty()) { return *this; }
        const Vec3 c = t.TransformPoint(Center()), e = Extent();
        Vec3 ext;
        for (int row = 0; row < 3; ++row) {
            const float v = std::fabs(t.m[0][row]) * e.x + std::fabs(t.m[1][row]) * e.y + std::fabs(t.m[2][row]) * e.z;
            (row == 0 ? ext.x : row == 1 ? ext.y : ext.z) = v;
        }
        return {c - ext, c + ext};
    }
};

/// The six planes of a view-projection matrix (Gribb & Hartmann 2001), normals pointing inwards, for culling.
struct Frustum {
    Vec4 planes[6];
    static Frustum FromMatrix(const Mat4& vp) noexcept {
        const auto row = [&](int r) { return Vec4{vp.m[0][r], vp.m[1][r], vp.m[2][r], vp.m[3][r]}; };
        const Vec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
        Frustum f;
        f.planes[0] = r3 + r0, f.planes[1] = r3 - r0; // left, right
        f.planes[2] = r3 + r1, f.planes[3] = r3 - r1; // bottom, top
        f.planes[4] = r2, f.planes[5] = r3 - r2;      // near (depth 0..1), far
        for (Vec4& p : f.planes) {
            const float l = p.Xyz().Length();
            if (l > 0) { p = p * (1.0f / l); }
        }
        return f;
    }
    /// False when the box is entirely outside one plane (conservative: may keep a few boxes near corners).
    bool Intersects(const Aabb& b) const noexcept {
        if (b.Empty()) { return false; }
        const Vec3 c = b.Center(), e = b.Extent();
        for (const Vec4& p : planes) {
            const float r = e.x * std::fabs(p.x) + e.y * std::fabs(p.y) + e.z * std::fabs(p.z);
            if (Dot(p.Xyz(), c) + p.w < -r) { return false; }
        }
        return true;
    }
};

} // namespace macro
