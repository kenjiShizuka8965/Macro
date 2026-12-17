#pragma once
// Compile-time screen-space unit system.
//
// The game picks a *reference resolution* (e.g. 1920x1080) once, at compile time. UI / screen-space
// positions can then be written either in reference pixels (`120_px`) or as a percentage of the
// reference canvas (`50_pct`), and are converted at compile time to normalised canvas coordinates
// (0,0 = bottom-left, 1,1 = top-right). At runtime `CanvasScaler` maps the canvas onto the real
// window using Unity-style "Expand" scaling: the whole reference canvas is always visible, scaled
// uniformly, and extra space on wider/taller screens extends past 0..1 (no letterboxing, no stretch).
//
//   constexpr macro::ReferenceResolution kRef{1920, 1080};
//   using Ui = macro::Canvas<kRef>;
//   constexpr macro::Vec2 hudPos = Ui::Point(40_px, 95_pct);   // consteval, zero runtime cost
#include "macro/core/Math.hpp"

namespace macro {

/// Pixel length on the reference canvas.
struct Px { float value; };
/// Percentage (0..100) of the reference canvas along an axis.
struct Pct { float value; };
/// Already-normalised canvas fraction (0..1).
struct Norm { float value; };

namespace literals {
consteval Px operator""_px(long double v) { return Px{static_cast<float>(v)}; }
consteval Px operator""_px(unsigned long long v) { return Px{static_cast<float>(v)}; }
consteval Pct operator""_pct(long double v) { return Pct{static_cast<float>(v)}; }
consteval Pct operator""_pct(unsigned long long v) { return Pct{static_cast<float>(v)}; }
consteval Norm operator""_n(long double v) { return Norm{static_cast<float>(v)}; }
} // namespace literals

template <typename T>
concept ScreenUnit = std::same_as<T, Px> || std::same_as<T, Pct> || std::same_as<T, Norm>;

struct ReferenceResolution {
    float width;
    float height;
    constexpr float Aspect() const noexcept { return width / height; }
};

/// Where a canvas-space element is pinned when the real screen has a different aspect ratio.
enum class Anchor : std::uint8_t { BottomLeft, Bottom, BottomRight, Left, Center, Right, TopLeft, Top, TopRight };

constexpr Vec2 AnchorPivot(Anchor a) noexcept {
    constexpr Vec2 table[] = {{0, 0}, {0.5f, 0}, {1, 0}, {0, 0.5f}, {0.5f, 0.5f}, {1, 0.5f}, {0, 1}, {0.5f, 1}, {1, 1}};
    return table[static_cast<int>(a)];
}

template <ReferenceResolution Ref>
struct Canvas {
    static constexpr ReferenceResolution kReference = Ref;

    /// Converts one axis value to a normalised canvas fraction. `axisLength` = reference width or height.
    template <ScreenUnit U>
    static constexpr float ToNorm(U v, float axisLength) noexcept {
        if constexpr (std::same_as<U, Px>) { return v.value / axisLength; }
        else if constexpr (std::same_as<U, Pct>) { return v.value / 100.0f; }
        else { return v.value; }
    }
    template <ScreenUnit X, ScreenUnit Y>
    static consteval Vec2 Point(X x, Y y) noexcept { return {ToNorm(x, Ref.width), ToNorm(y, Ref.height)}; }
    template <ScreenUnit X, ScreenUnit Y>
    static consteval Vec2 Size(X w, Y h) noexcept { return {ToNorm(w, Ref.width), ToNorm(h, Ref.height)}; }
    template <ScreenUnit X>
    static consteval float Width(X w) noexcept { return ToNorm(w, Ref.width); }
    template <ScreenUnit Y>
    static consteval float Height(Y h) noexcept { return ToNorm(h, Ref.height); }

    /// Runtime counterpart (for data loaded from files).
    template <ScreenUnit X, ScreenUnit Y>
    static constexpr Vec2 PointRuntime(X x, Y y) noexcept { return {ToNorm(x, Ref.width), ToNorm(y, Ref.height)}; }
};

/// Runtime mapping between the normalised reference canvas and actual window pixels ("Expand" mode).
class CanvasScaler {
public:
    constexpr CanvasScaler() noexcept = default;
    constexpr CanvasScaler(ReferenceResolution ref, Vec2 windowPixels) noexcept { Update(ref, windowPixels); }

    constexpr void Update(ReferenceResolution ref, Vec2 windowPixels) noexcept {
        m_reference = ref;
        m_window = windowPixels;
        const float sx = windowPixels.x / ref.width;
        const float sy = windowPixels.y / ref.height;
        m_scale = sx < sy ? sx : sy; // uniform: reference canvas always fully visible
        const Vec2 canvasPixels{ref.width * m_scale, ref.height * m_scale};
        m_offset = (windowPixels - canvasPixels) * 0.5f;
    }
    /// Normalised canvas point -> window pixel (origin bottom-left).
    constexpr Vec2 ToPixels(Vec2 norm) const noexcept {
        return m_offset + Vec2{norm.x * m_reference.width, norm.y * m_reference.height} * m_scale;
    }
    /// Window pixel -> normalised canvas point (may be outside 0..1 on non-reference aspects).
    constexpr Vec2 ToNorm(Vec2 pixels) const noexcept {
        const Vec2 local = (pixels - m_offset) / m_scale;
        return {local.x / m_reference.width, local.y / m_reference.height};
    }
    /// Places an element relative to the *real* screen edge given by `anchor`, with a canvas-space offset.
    constexpr Vec2 Anchored(Anchor anchor, Vec2 normOffset) const noexcept {
        const Vec2 pivot = AnchorPivot(anchor);
        const Vec2 edgePixels{m_window.x * pivot.x, m_window.y * pivot.y};
        const Vec2 offsetPixels{(normOffset.x - pivot.x) * m_reference.width * m_scale,
                                (normOffset.y - pivot.y) * m_reference.height * m_scale};
        return edgePixels + offsetPixels;
    }
    /// Visible canvas rectangle in normalised units (extends beyond 0..1 on non-reference aspects).
    constexpr Rect VisibleCanvas() const noexcept { return {ToNorm({0, 0}), ToNorm(m_window)}; }
    constexpr float Scale() const noexcept { return m_scale; }
    constexpr ReferenceResolution Reference() const noexcept { return m_reference; }
    constexpr Vec2 WindowPixels() const noexcept { return m_window; }

private:
    ReferenceResolution m_reference{1920, 1080};
    Vec2 m_window{1920, 1080};
    Vec2 m_offset{};
    float m_scale = 1.0f;
};

} // namespace macro
