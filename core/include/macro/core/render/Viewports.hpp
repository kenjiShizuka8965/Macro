#pragma once
// Split-screen: several cameras drawn into regions of one window. DESIGNED INTERFACE (the layout
// helper below is implemented and tested; IViewports is not implemented yet).
//
// The render pipeline already records frames as data with a list of views (RenderFrame::views). Split
// screen generalises that: each view gets a viewport rectangle, a camera and its own canvas, and the
// recorder emits the world draws once per view (culled per camera) plus that player's HUD in the
// view's canvas. The device sets glViewport/glScissor per view - no new GPU features are needed. The
// same mechanism gives a VR headset its two eye views (one view per eye, later with a 3D camera).
#include <array>
#include <cstdint>
#include <span>
#include "macro/core/Math.hpp"
#include "macro/core/NonCopyable.hpp"
#include "macro/core/render/Camera2D.hpp"

namespace macro {

/// A region of the window, in normalised coordinates (0,0 bottom-left .. 1,1 top-right).
struct ViewDesc {
    Rect region{{0.0f, 0.0f}, {1.0f, 1.0f}};
    Camera2D camera{};
    std::uint8_t player = 0; ///< whose HUD and audio listener belong to this view
};

enum class SplitLayout : std::uint8_t {
    Vertical,  ///< two players side by side (left | right)
    Horizontal ///< two players stacked (top / bottom)
};

/// Regions for 1-4 players: 1 = full window; 2 = halves (layout chooses the split); 3-4 = quadrants
/// (player order: top-left, top-right, bottom-left, bottom-right; with 3, the last quadrant is free).
constexpr std::array<Rect, 4> SplitScreenRegions(int players, SplitLayout layout = SplitLayout::Vertical) noexcept {
    std::array<Rect, 4> r{};
    if (players <= 1) {
        r[0] = {{0.0f, 0.0f}, {1.0f, 1.0f}};
    } else if (players == 2) {
        if (layout == SplitLayout::Vertical) {
            r[0] = {{0.0f, 0.0f}, {0.5f, 1.0f}};
            r[1] = {{0.5f, 0.0f}, {1.0f, 1.0f}};
        } else {
            r[0] = {{0.0f, 0.5f}, {1.0f, 1.0f}};
            r[1] = {{0.0f, 0.0f}, {1.0f, 0.5f}};
        }
    } else {
        r[0] = {{0.0f, 0.5f}, {0.5f, 1.0f}};
        r[1] = {{0.5f, 0.5f}, {1.0f, 1.0f}};
        r[2] = {{0.0f, 0.0f}, {0.5f, 0.5f}};
        r[3] = {{0.5f, 0.0f}, {1.0f, 0.5f}};
    }
    return r;
}

class IViewports : public NonCopyable {
public:
    virtual ~IViewports() = default;
    /// Replaces the views for the next frames (1..4; more for editor/debug views later).
    virtual void SetViews(std::span<const ViewDesc> views) = 0;
    virtual std::span<const ViewDesc> Views() const = 0;
    /// Which view a window pixel falls into (mouse input in split-screen), or -1.
    virtual int ViewAt(Vec2 windowPixels) const = 0;
};

// ---- Planned backend (declared for the design; not implemented yet) -------------------------------
/// Part of RenderModule: records world draws once per view and sets viewport + scissor per view.
class SplitScreenViewports final : public IViewports {
public:
    void SetViews(std::span<const ViewDesc> views) override;
    std::span<const ViewDesc> Views() const override;
    int ViewAt(Vec2 windowPixels) const override;
private:
    std::array<ViewDesc, 4> m_views{};
    int m_count = 1;
};
} // namespace macro
