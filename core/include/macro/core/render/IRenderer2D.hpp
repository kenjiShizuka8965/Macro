#pragma once
// High-level 2D renderer used by games and by the sprite render system. Backend-agnostic:
// it only knows IRenderDevice. Draw calls are recorded, sorted by (space, layer, texture) and
// batched into as few device draws as possible.
#include "macro/core/NonCopyable.hpp"
#include <span>
#include <string_view>
#include "macro/core/Units.hpp"
#include "macro/core/render/Camera2D.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro {

struct Font;

/// Coordinate space of a draw: world (metres, through Camera2D) or canvas (normalised reference canvas).
enum class DrawSpace : std::uint8_t { World, Canvas };

/// A quad drawn with a custom material (see ShaderDesc): e.g. a whole procedural race track.
struct MaterialDraw {
    ShaderId material{};
    TextureId texture0{}, texture1{};
    Vec2 center{};
    Vec2 size{1, 1};
    float rotation = 0.0f;
    Color color = Color::White();
    float params[4] = {0, 0, 0, 0}; ///< vParams in the material
    std::int16_t layer = 0;
    DrawSpace space = DrawSpace::World;
    TextureId texture2{}; ///< a third input (Texture(2, uv) in the material): lit sprites' light table, ...
    Rect uv{{0, 0}, {1, 1}}; ///< what Uv() runs over (rows top-down): a sprite's cell in an atlas
};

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

class IRenderer2D : public NonCopyable {
public:
    virtual ~IRenderer2D() = default;

    virtual void SetCamera(const Camera2D& camera) = 0;
    /// Split screen: world viewports, each its own camera shown in `area` (fractions of the window, origin bottom-left:
    /// the left half is {{0, 0}, {0.5, 1}}); up to kMaxViewports2D. World draws go to the viewport chosen with
    /// SetViewport (-1 = the main camera over the whole window, the default); canvas draws are not affected (a HUD
    /// per player: canvas draws placed inside the player's area). An empty span ends split screen.
    struct Viewport { Rect area{{0, 0}, {1, 1}}; Camera2D camera{}; };
    virtual void SetViewports(std::span<const Viewport> viewports) { (void)viewports; }
    virtual void SetViewport(int index) { (void)index; }
    /// Which viewport a window pixel (origin bottom-left) falls in (-1: none / no split), and the world point under it.
    virtual int ViewportAt(Vec2 pixel) const { (void)pixel; return -1; }
    virtual Vec2 ViewportToWorld(int viewport, Vec2 pixel) const { (void)viewport; return GetCamera().ScreenToWorld(pixel, ViewportPixels()); }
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
    /// Width of `text` drawn at `height` (same units as DrawText), e.g. to centre it: x = centre - width / 2.
    virtual float MeasureText(std::string_view text, float height, DrawSpace space = DrawSpace::Canvas) const = 0;
    /// Text in a font asset (macro/render/Font.hpp). `position` is the top-left of the line; `height` is the line
    /// height (ascent + descent). UTF-8; Latin-1 glyphs. A fallback font draws with the debug font.
    virtual void DrawText(const Font& font, std::string_view text, Vec2 position, float height, Color color, std::int16_t layer = 100,
                          DrawSpace space = DrawSpace::Canvas) = 0;
    virtual float MeasureText(const Font& font, std::string_view text, float height, DrawSpace space = DrawSpace::Canvas) const = 0;

    /// Ring (annulus) of the given line width.
    /// Clipping: draws until the matching PopClip only show inside `rect` (in `space`; nested clips intersect).
    /// Scrolling lists, panels, minimaps. A clip splits batches, so keep their number small per frame.
    virtual void PushClip(Rect rect, DrawSpace space = DrawSpace::Canvas) { (void)rect, (void)space; }
    virtual void PopClip() {}
    /// Blending of the draws that follow (sprites, shapes, text; materials keep theirs): Alpha by default. UI
    /// mix-blend-mode uses Additive / Multiply around an element's subtree. Renderers without it ignore the call.
    virtual void SetBlendMode(BlendMode mode) { (void)mode; }
    /// Rectangle with round corners (`radius` in the units of `space`'s y axis, so corners stay circular on the
    /// canvas); `border` > 0 draws only an outline that wide (same units). Anti-aliased distance field.
    virtual void DrawRoundedRect(Vec2 center, Vec2 size, float radius, Color color, float border = 0.0f, std::int16_t layer = 0,
                                 DrawSpace space = DrawSpace::World) {
        (void)radius, (void)border;
        DrawRect(center, size, 0.0f, color, layer, space);
    }
    virtual void DrawRing(Vec2 center, float radius, float width, Color color, std::int16_t layer = 0, DrawSpace space = DrawSpace::World) = 0;
    virtual void DrawMaterial(const MaterialDraw& draw) = 0;

    // ---- resources (handles are valid immediately; the GPU work happens on the render thread)
    /// Compiles a material: GLSL defining `vec4 Material()` (inputs: vLocal, vUv, vWorld, vColor,
    /// vParams, uTexture0, uTexture1, uTime). Compile errors are logged.
    virtual ShaderId CreateMaterial(std::string_view glslMaterial) = 0;
    /// A material written in C++ ops (macro/render/Material.hpp): runs on every device (gfx and OpenGL).
    virtual ShaderId CreateMaterial(MaterialFn program) = 0;
    virtual void DestroyMaterial(ShaderId material) = 0;
    /// Data or image texture owned by the caller (RGBA16F takes float[4] per texel).
    virtual TextureId CreateTexture(const TextureDesc& desc, const void* pixels) = 0;
    virtual void DestroyTexture(TextureId texture) = 0;
    /// New pixels for a texture made by CreateTexture (same size and format): video frames, live images. Default: none.
    virtual void UpdateTexture(TextureId texture, const TextureDesc& desc, const void* pixels) { (void)texture, (void)desc, (void)pixels; }

    /// White 1x1 texture (for untextured geometry).
    virtual TextureId WhiteTexture() const = 0;
    virtual RenderStats Stats() const = 0;
    /// 2D radiance cascades (Radiance2DJob): whether the device computes them (gfx), and a job for this frame.
    virtual bool SupportsRadiance2D() const { return false; }
    virtual void ComputeRadiance2D(const Radiance2DJob& job) { (void)job; }
};

} // namespace macro
