#pragma once
// Engine-wide components every module may rely on. Module-specific components (Sprite, RigidBody,
// AudioEmitter, ...) live in their own module's headers.
#include <array>
#include <string_view>
#include "macro/core/Ecs.hpp"
#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro {

/// Local transform (relative to Parent if present, otherwise world). Metres / radians.
struct Transform {
    Transform2D local{};
};

/// Cached world transform, written by the engine's TransformSystem each frame (LateUpdate + after physics).
struct WorldTransform {
    Transform2D value{};
    Transform2D previous{}; ///< value at the previous fixed step, used for render interpolation

    /// The pose to *draw* at: between the last two fixed steps (alpha = FrameTime::interpolation).
    /// Everything drawn together with a sprite must use this, or it visibly jitters against it whenever
    /// the display rate and the fixed rate differ (e.g. 60 Hz screen, 120 Hz physics).
    Transform2D Interpolated(float alpha) const {
        Transform2D t = value;
        t.position = previous.position + (value.position - previous.position) * alpha;
        t.rotation = previous.rotation + WrapAngle(value.rotation - previous.rotation) * alpha;
        return t;
    }
};

/// Scene hierarchy link. Children follow their parent's transform.
struct Parent {
    Entity entity{};
};

/// Fixed-size debug name (trivially copyable, unlike std::string).
struct Name {
    std::array<char, 32> text{};

    static Name From(std::string_view s) noexcept {
        Name n;
        const auto count = std::min(s.size(), n.text.size() - 1);
        for (std::size_t i = 0; i < count; ++i) { n.text[i] = s[i]; }
        return n;
    }
    std::string_view View() const noexcept { return text.data(); }
};

/// 3D pose in metres (right-handed, +Y up). 3D renderers and Box3D physics read and write it; 2D systems ignore it.
struct Transform3D {
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
    Mat4 Matrix() const noexcept { return Mat4::Trs(position, rotation, scale); }
};

/// Where a physics body was one fixed step ago (written by the 3D physics module before each step), so drawing can
/// blend to the current pose by FrameTime::interpolation and bodies move smoothly at any frame rate.
struct PreviousTransform3D {
    Vec3 position{};
    Quat rotation{};
};
/// The transform to draw: `now` blended from `previous` by `alpha` (0 = last step, 1 = now); `now` without history.
inline Transform3D Interpolated(const Transform3D& now, const PreviousTransform3D* previous, float alpha) noexcept {
    if (!previous) { return now; }
    Transform3D t = now;
    t.position = previous->position + (now.position - previous->position) * alpha;
    t.rotation = Slerp(previous->rotation, now.rotation, alpha);
    return t;
}

/// Generic tag for "remove at end of frame".
struct PendingDestroy {};

} // namespace macro
