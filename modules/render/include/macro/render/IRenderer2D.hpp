#pragma once
// High-level 2D renderer used by games and by the sprite render system. Backend-agnostic:
// it only knows IRenderDevice. Draw calls are recorded, sorted by (space, layer, texture) and
// batched into as few device draws as possible.
#include <span>
#include <string_view>
#include "macro/core/Units.hpp"
#include "macro/render/Camera2D.hpp"
#include "macro/render/RenderTypes.hpp"

namespace macro {

/// Coordinate space of a draw: world (metres, through Camera2D) or canvas (normalised reference canvas).
enum class DrawSpace : std::uint8_t { World, Canvas };

struct SpriteDraw {
    TextureId texture{};
    Rect uv{{0, 0}, {1, 1}};
    Transform2D transform{};
    Vec2 size{1, 1};        ///< world metres (World) or canvas units (Canvas)
    Vec2 pivot{0.5f, 0.5f}; ///< 0,0 = bottom-left of the sprite
    Color tint = Color::White();
    std::int16_t layer = 0;
    DrawSpace space = DrawSpace::World;
};

class IRenderer2D {
public:
    virtual ~IRenderer2D() = default;

    virtual void SetCamera(const Camera2D& camera) = 0;
    virtual const Camera2D& GetCamera() const = 0;
    virtual void SetReferenceResolution(ReferenceResolution ref) = 0;
    virtual const CanvasScaler& Canvas() const = 0;
    virtual Vec2 ViewportPixels() const = 0;
    virtual void SetClearColor(Color color) = 0;

    virtual void DrawSprite(const SpriteDraw& sprite) = 0;
    virtual void DrawRect(Vec2 center, Vec2 size, float rotation, Color color, std::int16_t layer = 0, DrawSpace space = DrawSpace::World) = 0;
    virtual void DrawCircle(Vec2 center, float radius, Color color, std::int16_t layer = 0, int segments = 24, DrawSpace space = DrawSpace::World) = 0;
    virtual void DrawLine(Vec2 a, Vec2 b, float thickness, Color color, std::int16_t layer = 0, DrawSpace space = DrawSpace::World) = 0;
    /// Convex polygon (triangle fan).
    virtual void DrawPolygon(std::span<const Vec2> points, Color color, std::int16_t layer = 0, DrawSpace space = DrawSpace::World) = 0;
    /// Arbitrary triangle list, e.g. a pre-built track mesh. Indices are relative to `vertices`.
    virtual void DrawMesh(std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices, TextureId texture,
                          std::int16_t layer = 0, DrawSpace space = DrawSpace::World) = 0;
    /// Built-in debug font. `height` in the units of `space`.
    virtual void DrawText(std::string_view text, Vec2 position, float height, Color color, std::int16_t layer = 100,
                          DrawSpace space = DrawSpace::Canvas) = 0;

    /// White 1x1 texture (for untextured geometry).
    virtual TextureId WhiteTexture() const = 0;
    virtual RenderStats Stats() const = 0;
};

} // namespace macro
