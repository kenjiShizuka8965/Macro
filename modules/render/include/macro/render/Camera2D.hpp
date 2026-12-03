#pragma once
#include "macro/core/Units.hpp"

namespace macro {

/// World camera. `referenceExtent` is the area (metres) guaranteed visible; on screens with a
/// different aspect the view expands on the longer axis (same "Expand" rule as the UI canvas).
struct Camera2D {
    Vec2 center{};
    float rotation = 0.0f;
    Vec2 referenceExtent{32.0f, 18.0f};
    float zoom = 1.0f;

    Vec2 VisibleExtent(Vec2 viewportPixels) const noexcept {
        const Vec2 ref = referenceExtent / zoom;
        const float viewportAspect = viewportPixels.x / viewportPixels.y;
        const float refAspect = ref.x / ref.y;
        return viewportAspect > refAspect ? Vec2{ref.y * viewportAspect, ref.y} : Vec2{ref.x, ref.x / viewportAspect};
    }
    Mat3 ViewProjection(Vec2 viewportPixels) const noexcept {
        const Vec2 half = VisibleExtent(viewportPixels) * 0.5f;
        return Mat3::Ortho(Rect{-half, half}) * Mat3::Rotation(-rotation) * Mat3::Translation(-center);
    }
    /// Window pixel (origin bottom-left) -> world point.
    Vec2 ScreenToWorld(Vec2 pixels, Vec2 viewportPixels) const noexcept {
        const Vec2 extent = VisibleExtent(viewportPixels);
        const Vec2 local{(pixels.x / viewportPixels.x - 0.5f) * extent.x, (pixels.y / viewportPixels.y - 0.5f) * extent.y};
        return center + local.Rotated(rotation);
    }
    Vec2 WorldToScreen(Vec2 world, Vec2 viewportPixels) const noexcept {
        const Vec2 extent = VisibleExtent(viewportPixels);
        const Vec2 local = (world - center).Rotated(-rotation);
        return {(local.x / extent.x + 0.5f) * viewportPixels.x, (local.y / extent.y + 0.5f) * viewportPixels.y};
    }
};

} // namespace macro
