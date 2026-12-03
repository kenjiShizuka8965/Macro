#pragma once
// Engine-wide components every module may rely on. Module-specific components (Sprite, RigidBody,
// AudioEmitter, ...) live in their own module's headers.
#include <array>
#include <string_view>
#include "macro/core/Ecs.hpp"
#include "macro/core/Math.hpp"

namespace macro {

/// Local transform (relative to Parent if present, otherwise world). Metres / radians.
struct Transform {
    Transform2D local{};
};

/// Cached world transform, written by the engine's TransformSystem each frame (LateUpdate + after physics).
struct WorldTransform {
    Transform2D value{};
    Transform2D previous{}; ///< value at the previous fixed step, used for render interpolation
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

/// Generic tag for "remove at end of frame".
struct PendingDestroy {};

} // namespace macro
