#pragma once
// Skies and image-based lighting.
//
// BakeEnvironment turns an equirectangular HDR picture (linear RGBA floats) into what the renderer draws with: the
// background, a prefiltered reflection atlas (roughness 0..1 in `levels` stacked levels) and the irradiance as 9
// spherical-harmonic coefficients. SkyManager keeps named skies (HDR / LDR pictures, six-face cubemaps, gradients, the
// physical atmosphere), shows one, crossfades between them, turns and dims them, and hands the current one to a
// view (IRenderer3D::SetEnvironment / SetAtmosphere, plus SetAmbient for renderers without image lighting).
//
//   SkyManager sky(r3);
//   sky.AddFile("studio", files.ReadBytes(Uri("game://sky/studio.hdr")).value(), *codecs);
//   sky.AddGradient("dusk", Color::FromHex(0x1B2A4AFF), Color::FromHex(0xF29E6DFF), Color::FromHex(0x2A2522FF));
//   sky.Show("studio");
//   ... each frame:  sky.Update(dt);  r3.BeginView(...);  sky.Apply();  ... draws ...  r3.EndView();
//   sky.Show("dusk", 2.0f);  // a two-second crossfade
//
// Directions: u = 0.5 + atan2(x, -z) / 2pi (the middle of the picture faces -Z), v = acos(y) / pi (top row = up).
#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/Render3D.hpp"

namespace macro {

struct ImageRgba8;
class IMediaCodecs;

struct EnvironmentBake {
    int width = 0, height = 0;
    std::vector<float> background; ///< RGBA, linear (the picture, at most `maxBackgroundWidth` wide)
    int atlasWidth = 0, atlasHeight = 0, levels = 0;
    std::vector<float> atlas;      ///< RGBA; level i: (atlasWidth >> i) x (atlasWidth >> (i + 1)), stacked from the top
    int smallWidth = 0, smallHeight = 0;
    std::vector<float> small;      ///< a 64 x 32 copy (spherical harmonics projection, quick lookups)
};

/// Bakes an equirectangular picture (linear RGBA floats, rows top to bottom, width = 2 x height ideally).
EnvironmentBake BakeEnvironment(std::span<const float> rgba, int width, int height, int maxBackgroundWidth = 4096);
/// Irradiance (cosine-convolved, divided by pi: the diffuse light a white surface reflects) as 9 RGB spherical-
/// harmonic coefficients, with the sky turned by `yaw` radians about +Y.
std::array<Vec3, 9> ProjectIrradiance(const EnvironmentBake& bake, float yaw = 0.0f);
/// Evaluates 9 coefficients in direction `n` (unit).
Vec3 EvaluateSh(const std::array<Vec3, 9>& sh, Vec3 n);
/// The equirect texel coordinate (0..1) of a direction, and back.
Vec2 EquirectUv(Vec3 direction);
Vec3 EquirectDirection(Vec2 uv);

/// Six square faces (+X, -X, +Y, -Y, +Z, -Z; each `faceSize` square, linear RGBA, the usual cubemap orientation as in
/// OpenGL / Vulkan) to an equirectangular picture `width` wide.
std::vector<float> EquirectFromCubemap(const std::array<std::span<const float>, 6>& faces, int faceSize, int width);
/// A three-colour gradient sky (zenith, horizon, ground; colours sRGB, made linear) `width` x width / 2, with an
/// optional sun disk in `sunDirection` (towards the sun; zero = none).
std::vector<float> GradientSky(Color zenith, Color horizon, Color ground, int width = 256, Vec3 sunDirection = {}, float sunIntensity = 20.0f);
/// 8-bit sRGB pixels to linear floats.
std::vector<float> LinearFromSrgb(const ImageRgba8& image);

/// Destroy it before the renderer it was made with (its destructor frees its textures there): reset it in your
/// module's Shutdown.
class SkyManager {
public:
    explicit SkyManager(IRenderer3D& renderer) : m_renderer(renderer) {}
    ~SkyManager();
    SkyManager(const SkyManager&) = delete;
    SkyManager& operator=(const SkyManager&) = delete;

    bool AddEquirect(const std::string& name, std::span<const float> rgba, int width, int height);
    bool AddImage(const std::string& name, const ImageRgba8& image); ///< an 8-bit equirect picture (sRGB)
    /// A picture file through the media codecs: Radiance .hdr (and other HDR formats the platform reads) stay HDR.
    bool AddFile(const std::string& name, std::span<const std::byte> file, const IMediaCodecs& codecs, std::string* error = nullptr);
    bool AddCubemap(const std::string& name, const std::array<std::span<const float>, 6>& faces, int faceSize);
    void AddGradient(const std::string& name, Color zenith, Color horizon, Color ground, Vec3 sunDirection = {});
    /// The physical sky (View3D::Atmosphere): no picture; lighting from the atmosphere's own ambient.
    void AddAtmosphere(const std::string& name, const View3D::Atmosphere& atmosphere);
    void Remove(const std::string& name);
    std::vector<std::string> Names() const;

    /// Shows a sky, crossfading over `fadeSeconds` (pictures fade; a switch to or from the atmosphere is immediate).
    bool Show(const std::string& name, float fadeSeconds = 0.0f);
    const std::string& Current() const { return m_current; }
    void SetRotation(float yawRadians) { m_rotation = yawRadians, m_shDirty = true; }
    float Rotation() const { return m_rotation; }
    void SetIntensity(float intensity) { m_intensity = intensity; }
    void SetBackgroundVisible(bool on) { m_background = on; }
    void Update(float dt);
    /// Sends the current sky to the view being recorded (call between BeginView and EndView).
    void Apply();
    /// The current irradiance (crossfade included) in a direction: e.g. for lighting particles or probes by hand.
    Vec3 Irradiance(Vec3 n) const { return EvaluateSh(m_sh, n); }

private:
    struct Sky {
        std::string name;
        bool atmosphere = false;
        View3D::Atmosphere atmosphereSettings;
        EnvironmentBake bake;
        TextureId background{}, reflections{};
        std::array<Vec3, 9> sh{};
        float shRotation = 1e9f;
    };
    Sky* Find(const std::string& name);
    void Upload(Sky& sky);
    void Release(Sky& sky);
    void RefreshSh(Sky& sky);

    IRenderer3D& m_renderer;
    std::vector<Sky> m_skies;
    std::string m_current, m_previous;
    float m_fade = 0.0f, m_fadeTime = 0.0f; ///< progress (0..1) of the crossfade from m_previous to m_current
    float m_rotation = 0.0f, m_intensity = 1.0f;
    bool m_background = true, m_shDirty = true;
    std::array<Vec3, 9> m_sh{};
};

} // namespace macro
