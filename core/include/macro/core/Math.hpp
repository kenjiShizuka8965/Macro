#pragma once
// MacroEngine core maths: one small, constexpr-friendly vector library used by every module.
// World space is in metres, +X right, +Y up, angles in radians (counter-clockwise).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace macro {

inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr float kTau = 2.0f * kPi;

constexpr float DegToRad(float degrees) noexcept { return degrees * (kPi / 180.0f); }
constexpr float RadToDeg(float radians) noexcept { return radians * (180.0f / kPi); }

template <typename T>
constexpr T Lerp(T a, T b, float t) noexcept { return a + (b - a) * t; }

constexpr float Clamp01(float v) noexcept { return std::clamp(v, 0.0f, 1.0f); }

/// Moves `current` towards `target` by at most `maxDelta` (never overshoots).
constexpr float MoveTowards(float current, float target, float maxDelta) noexcept {
    if (current < target) { return std::min(current + maxDelta, target); }
    return std::max(current - maxDelta, target);
}

/// Wraps an angle to (-pi, pi].
inline float WrapAngle(float radians) noexcept {
    radians = std::fmod(radians + kPi, kTau);
    if (radians <= 0.0f) { radians += kTau; }
    return radians - kPi;
}

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2() noexcept = default;
    constexpr Vec2(float x_, float y_) noexcept : x(x_), y(y_) {}

    static constexpr Vec2 Zero() noexcept { return {0.0f, 0.0f}; }
    static constexpr Vec2 One() noexcept { return {1.0f, 1.0f}; }
    static constexpr Vec2 UnitX() noexcept { return {1.0f, 0.0f}; }
    static constexpr Vec2 UnitY() noexcept { return {0.0f, 1.0f}; }
    /// Unit vector pointing along `radians` (0 = +X).
    static Vec2 FromAngle(float radians) noexcept { return {std::cos(radians), std::sin(radians)}; }

    constexpr Vec2 operator-() const noexcept { return {-x, -y}; }
    constexpr Vec2 operator+(Vec2 o) const noexcept { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(Vec2 o) const noexcept { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(Vec2 o) const noexcept { return {x * o.x, y * o.y}; }
    constexpr Vec2 operator/(Vec2 o) const noexcept { return {x / o.x, y / o.y}; }
    constexpr Vec2 operator*(float s) const noexcept { return {x * s, y * s}; }
    constexpr Vec2 operator/(float s) const noexcept { return {x / s, y / s}; }
    constexpr Vec2& operator+=(Vec2 o) noexcept { x += o.x; y += o.y; return *this; }
    constexpr Vec2& operator-=(Vec2 o) noexcept { x -= o.x; y -= o.y; return *this; }
    constexpr Vec2& operator*=(float s) noexcept { x *= s; y *= s; return *this; }
    constexpr Vec2& operator/=(float s) noexcept { x /= s; y /= s; return *this; }
    constexpr bool operator==(const Vec2&) const noexcept = default;

    constexpr float Dot(Vec2 o) const noexcept { return x * o.x + y * o.y; }
    /// 2D cross product (z component of the 3D cross). Positive when `o` is counter-clockwise of this.
    constexpr float Cross(Vec2 o) const noexcept { return x * o.y - y * o.x; }
    constexpr float LengthSq() const noexcept { return x * x + y * y; }
    float Length() const noexcept { return std::sqrt(LengthSq()); }
    float Angle() const noexcept { return std::atan2(y, x); }
    /// Counter-clockwise perpendicular (left normal).
    constexpr Vec2 Perp() const noexcept { return {-y, x}; }

    Vec2 Normalized() const noexcept {
        const float len = Length();
        return len > 1e-8f ? Vec2{x / len, y / len} : Vec2{};
    }
    Vec2 Rotated(float radians) const noexcept {
        const float c = std::cos(radians), s = std::sin(radians);
        return {x * c - y * s, x * s + y * c};
    }
    Vec2 ClampedLength(float maxLength) const noexcept {
        const float lenSq = LengthSq();
        if (lenSq <= maxLength * maxLength || lenSq < 1e-12f) { return *this; }
        return *this * (maxLength / std::sqrt(lenSq));
    }
    static float Distance(Vec2 a, Vec2 b) noexcept { return (b - a).Length(); }
    static constexpr float DistanceSq(Vec2 a, Vec2 b) noexcept { return (b - a).LengthSq(); }
};

constexpr Vec2 operator*(float s, Vec2 v) noexcept { return v * s; }

/// Axis-aligned rectangle stored as min/max corners.
struct Rect {
    Vec2 min{};
    Vec2 max{};

    static constexpr Rect FromPosSize(Vec2 pos, Vec2 size) noexcept { return {pos, pos + size}; }
    static constexpr Rect FromCenter(Vec2 center, Vec2 halfExtents) noexcept {
        return {center - halfExtents, center + halfExtents};
    }
    constexpr Vec2 Size() const noexcept { return max - min; }
    constexpr Vec2 Center() const noexcept { return (min + max) * 0.5f; }
    constexpr bool Contains(Vec2 p) const noexcept {
        return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y;
    }
    constexpr bool Overlaps(const Rect& o) const noexcept {
        return min.x <= o.max.x && max.x >= o.min.x && min.y <= o.max.y && max.y >= o.min.y;
    }
    constexpr Rect Expanded(float amount) const noexcept {
        return {min - Vec2{amount, amount}, max + Vec2{amount, amount}};
    }
};

/// Rigid 2D transform (position, rotation, non-uniform scale).
struct Transform2D {
    Vec2 position{};
    float rotation = 0.0f;
    Vec2 scale{1.0f, 1.0f};

    Vec2 TransformPoint(Vec2 local) const noexcept { return position + (local * scale).Rotated(rotation); }
    Vec2 TransformDirection(Vec2 local) const noexcept { return local.Rotated(rotation); }
    Vec2 InverseTransformPoint(Vec2 world) const noexcept { return (world - position).Rotated(-rotation) / scale; }
    Vec2 Forward() const noexcept { return Vec2::FromAngle(rotation); }
    Vec2 Right() const noexcept { return Vec2::FromAngle(rotation - kPi * 0.5f); }

    /// Composes parent * child (child expressed in parent space).
    Transform2D operator*(const Transform2D& child) const noexcept {
        return {TransformPoint(child.position), rotation + child.rotation, scale * child.scale};
    }
};

/// Column-major 3x3 affine matrix (enough for 2D cameras & batching). m[col][row].
struct Mat3 {
    float m[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    static constexpr Mat3 Identity() noexcept { return {}; }
    static constexpr Mat3 Translation(Vec2 t) noexcept {
        Mat3 r; r.m[2][0] = t.x; r.m[2][1] = t.y; return r;
    }
    static constexpr Mat3 Scale(Vec2 s) noexcept {
        Mat3 r; r.m[0][0] = s.x; r.m[1][1] = s.y; return r;
    }
    static Mat3 Rotation(float radians) noexcept {
        Mat3 r; const float c = std::cos(radians), s = std::sin(radians);
        r.m[0][0] = c; r.m[0][1] = s; r.m[1][0] = -s; r.m[1][1] = c; return r;
    }
    static Mat3 FromTransform(const Transform2D& t) noexcept {
        return Translation(t.position) * Rotation(t.rotation) * Scale(t.scale);
    }
    /// Maps the rectangle `view` onto normalised device coordinates [-1, 1].
    static constexpr Mat3 Ortho(const Rect& view) noexcept {
        const Vec2 size = view.Size();
        Mat3 r;
        r.m[0][0] = 2.0f / size.x;
        r.m[1][1] = 2.0f / size.y;
        r.m[2][0] = -(view.max.x + view.min.x) / size.x;
        r.m[2][1] = -(view.max.y + view.min.y) / size.y;
        return r;
    }

    constexpr Mat3 operator*(const Mat3& o) const noexcept {
        Mat3 r;
        for (int c = 0; c < 3; ++c) {
            for (int row = 0; row < 3; ++row) {
                r.m[c][row] = m[0][row] * o.m[c][0] + m[1][row] * o.m[c][1] + m[2][row] * o.m[c][2];
            }
        }
        return r;
    }
    constexpr Vec2 TransformPoint(Vec2 p) const noexcept {
        return {m[0][0] * p.x + m[1][0] * p.y + m[2][0], m[0][1] * p.x + m[1][1] * p.y + m[2][1]};
    }
    const float* Data() const noexcept { return &m[0][0]; }
};

/// Linear RGBA colour, components 0..1.
struct Color {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;

    static constexpr Color FromRGBA8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) noexcept {
        return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
    }
    static constexpr Color FromHex(std::uint32_t rgba) noexcept {
        return FromRGBA8((rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, rgba & 0xFF);
    }
    constexpr Color WithAlpha(float alpha) const noexcept { return {r, g, b, alpha}; }
    static constexpr Color Lerp(Color a, Color b, float t) noexcept {
        return {macro::Lerp(a.r, b.r, t), macro::Lerp(a.g, b.g, t), macro::Lerp(a.b, b.b, t), macro::Lerp(a.a, b.a, t)};
    }
    constexpr std::uint32_t ToRGBA8() const noexcept {
        auto c = [](float v) { return static_cast<std::uint32_t>(Clamp01(v) * 255.0f + 0.5f); };
        return (c(r)) | (c(g) << 8) | (c(b) << 16) | (c(a) << 24); // little-endian byte order R,G,B,A
    }

    static constexpr Color White() noexcept { return {1, 1, 1, 1}; }
    static constexpr Color Black() noexcept { return {0, 0, 0, 1}; }
    static constexpr Color Red() noexcept { return {1, 0, 0, 1}; }
    static constexpr Color Green() noexcept { return {0, 1, 0, 1}; }
    static constexpr Color Blue() noexcept { return {0, 0, 1, 1}; }
    static constexpr Color Yellow() noexcept { return {1, 1, 0, 1}; }
    static constexpr Color Magenta() noexcept { return {1, 0, 1, 1}; }
    static constexpr Color Transparent() noexcept { return {0, 0, 0, 0}; }
};

} // namespace macro
