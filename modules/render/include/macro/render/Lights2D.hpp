#pragma once
// 2D lights with soft shadows, on any 2D renderer (gfx devices and OpenGL alike: it is one material draw).
//
//   Lights2D lights(renderer);
//   // each frame, after the world sprites and before the UI:
//   lights.SetAmbient(Color{0.08f, 0.08f, 0.12f, 1});
//   lights.AddLight({.position = torch, .radius = 6, .color = Color{1, 0.8f, 0.5f, 1}, .intensity = 1.5f});
//   lights.AddBox(wall.center, wall.size);       // occluders: boxes, circles, polygons
//   lights.Draw(10);                              // multiplies everything drawn below layer 10 by the light
//
// How: the occluders are rasterised on the CPU into a small mask covering the camera's view (padded by the largest
// light radius, ~256 texels on its long side) and turned into a distance field (exact Euclidean, two 1D passes);
// it is only rebuilt when the occluders or the view move. One full-view quad then evaluates every light per pixel:
// falloff (1 - d / radius)^2 times a soft shadow found by sphere tracing the distance field towards the light
// (the closest miss along the way gives the penumbra), plus ambient, and multiplies the frame below it (Multiply
// blend). Pixels inside an occluder are lit without shadow (walls catch the light on their faces).
// Normal-mapped sprites (AddNormalMapped): drawn by Draw just after the light, lit by it per pixel with their
// normal map (N.L towards each light, lifted `height` above the plane) and its shadows, not multiplied again.
// The field and the light table travel in one RGBA8 texture (3 header rows, then the field): one texture input.
// Limits: kMaxLights per frame (the brightest nearest the view are kept); the OpenGL device is LDR, so light
// above 1 does not brighten past the sprite's own colour there.
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/render/IRenderer2D.hpp"

namespace macro {

struct Light2D {
    Vec2 position{};
    float radius = 5.0f;          ///< world units; no light beyond it
    Color color = Color::White(); ///< linear
    float intensity = 1.0f;
    bool shadows = true;
    float softness = 8.0f;        ///< penumbra sharpness: higher = harder edges (up to 64)
    float height = 0.0f;          ///< above the plane, for normal-mapped sprites (0: radius / 4)
    float size = 0.3f;            ///< global illumination: the glowing disc's radius (world); its radiance = colour x intensity
};

/// A sprite lit per pixel through its normal map (RGB = x right, y up, z out of the screen, like OpenGL maps).
struct NormalMappedSprite2D {
    TextureId texture{}, normalMap{};
    Rect uv{{0, 0}, {1, 1}}; ///< the cell in both textures (rows top-down)
    Vec2 center{}, size{1, 1};
    float rotation = 0.0f;
    Color tint = Color::White();
};

/// Destroy it before the renderer it was made with (it frees its textures there).
class Lights2D {
public:
    static constexpr int kMaxLights = 16;
    /// fieldSize: texels on the distance field's long side; steps: sphere-tracing steps per light and pixel (the
    /// cost: lights x steps texture reads per pixel; 8 is fine for small, sparse occluders).
    explicit Lights2D(IRenderer2D& renderer, int fieldSize = 256, int steps = 16) : m_renderer(renderer), m_fieldSize(fieldSize), m_steps(steps) {}
    ~Lights2D();
    Lights2D(const Lights2D&) = delete;
    Lights2D& operator=(const Lights2D&) = delete;

    void SetAmbient(Color ambient) { m_ambient = ambient; }
    /// Global illumination (2D radiance cascades, on devices that compute them - gfx; elsewhere the direct lights):
    /// each light is a glowing disc of Light2D::size, every occluder blocks and shades, light falls off and
    /// softens the way area lights do, with no per-light cost. Normal-mapped sprites stay on the direct lights.
    void SetGlobalIllumination(bool on) { m_gi = on; }
    bool GlobalIllumination() const { return m_gi && m_renderer.SupportsRadiance2D(); }
    void AddLight(const Light2D& light) { m_lights.push_back(light); }
    void AddBox(Vec2 center, Vec2 size, float rotation = 0.0f);
    void AddCircle(Vec2 center, float radius);
    void AddPolygon(std::span<const Vec2> points); ///< convex or not, any winding
    void AddNormalMapped(const NormalMappedSprite2D& sprite) { m_lit.push_back(sprite); }

    /// Draws the light over everything below `layer` (in world space) and clears this frame's lights and occluders.
    void Draw(std::int16_t layer = 0);

    /// The distance field of the last Draw (world units, rows top first), its size and world rectangle: tests, debug.
    const std::vector<float>& Field() const { return m_field; }
    int FieldWidth() const { return m_width; }
    int FieldHeight() const { return m_height; }
    Rect FieldRect() const { return m_rect; }
    int Rebuilds() const { return m_rebuilds; }

private:
    struct Occluder { enum class Kind : std::uint8_t { Box, Circle, Polygon } kind; Vec2 center, size; float rotation; std::uint32_t first, count; };
    void BuildField(Rect rect, float texel);
    ShaderId Material(int lights, bool sprite);
    void DrawGlobalIllumination(std::int16_t layer, Vec2 viewCentre, Vec2 viewExtent, float fieldTexel);

    IRenderer2D& m_renderer;
    int m_fieldSize, m_steps;
    Color m_ambient{0.1f, 0.1f, 0.1f, 1};
    std::vector<Light2D> m_lights;
    std::vector<Occluder> m_occluders;
    std::vector<Vec2> m_points;
    std::vector<NormalMappedSprite2D> m_lit;
    std::vector<std::uint8_t> m_texels; ///< the packed texture: header rows + field
    std::uint64_t m_lastHash = 0;
    std::vector<float> m_field;
    std::vector<std::uint8_t> m_field8;
    int m_width = 0, m_height = 0;
    Rect m_rect{};
    float m_maxDistance = 1.0f;
    int m_rebuilds = 0;
    TextureId m_texture{};
    int m_texW = 0, m_texH = 0;
    ShaderId m_materials[2][kMaxLights + 1]{}; ///< [overlay, sprite][light count]
    bool m_gi = false;
    ShaderId m_giMaterial{};
    TextureId m_giField{}, m_giEmission{}, m_giOutput{};
    int m_giW = 0, m_giH = 0, m_giOutW = 0, m_giOutH = 0;
    std::vector<float> m_emission;
};

} // namespace macro
