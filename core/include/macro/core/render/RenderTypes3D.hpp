#pragma once
// 3D frame data (plain structs a frame carries to the device). The recording API is Render3D.hpp.
#include <cstdint>
#include <functional>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/PbrExtensions.hpp"
#include "macro/core/render/FogSettings.hpp"
#include "macro/core/render/ParticleSettings.hpp"
#include "macro/core/render/SoftBody.hpp"
#include "macro/core/render/FluidSettings.hpp"
#include "macro/core/render/RenderIds.hpp"
#include "macro/core/gfx/Image.hpp" // gfx::ImageData (View3D::capture)

namespace macro {

/// The 3D vertex (64 bytes). Joints index the draw's joint matrices; weights are 0..255 (sum 255) - 4 influences.
struct Vertex3D {
    Vec3 position{};
    Vec3 normal{0, 1, 0};
    Vec4 tangent{1, 0, 0, 1};      ///< xyz + handedness (w = +-1) for normal maps
    Vec2 uv{};
    std::uint32_t color = 0xFFFFFFFFu; ///< RGBA8 vertex colour (multiplies the material)
    std::uint8_t joints[4] = {0, 0, 0, 0};
    std::uint8_t weights[4] = {255, 0, 0, 0};
    /// Lightmap UV (Unwrap / ApplyLightmapUvs): x in the low 16 bits, y in the high, unorm (0..65535 = 0..1); read
    /// where the material has a lightmapTexture (gfx renderer).
    std::uint32_t lightmapUv = 0;
};
static_assert(sizeof(Vertex3D) == 64, "Vertex3D is a GPU layout");

struct MeshData {
    std::vector<Vertex3D> vertices;
    std::vector<std::uint32_t> indices; ///< triangle list, counter-clockwise front faces (or lines / points, below)
    bool skinned = false;               ///< joints / weights are used (the vertex shader skins)
    /// What the indices make: triangles, line segments (2 each) or points; lines and points are 1 pixel wide, unlit.
    enum class Topology : std::uint8_t { Triangles, Lines, Points };
    Topology topology = Topology::Triangles;
    Aabb bounds;                        ///< filled by FinishMesh if empty
};

/// Anime / toon shading (gfx renderer; the GL one draws these materials lit): a two-tone ramp on half-Lambert lighting
/// instead of PBR (lilToon-style, MIT, docs/research/reports/E_skin_sss.md). Colours are linear multipliers.
struct ToonShading {
    bool enabled = false;
    Vec3 shadeTint{0.82f, 0.64f, 0.66f};      ///< shadow side = albedo * light * tint (warm pink suits skin)
    float border = 0.5f, blur = 0.04f;         ///< where light turns to shade on half-Lambert (0..1), and how softly
    Vec3 rimColor{0.10f, 0.09f, 0.09f};        ///< added at grazing angles (0: none)
    float rimPower = 5.0f;
    Vec3 terminatorColor{0.20f, 0.05f, 0.03f}; ///< warm band where light meets shade: the faked subsurface glow
    float outlineWidth = 0.0f;                 ///< metres along the normal; 0 = no outline (inverted hull: one more draw)
    Color outlineColor{0.18f, 0.11f, 0.11f, 1.0f};
    bool hull = false;                         ///< (renderer-internal: marks the outline copy of a draw)
};

/// Textures of the PBR extensions (glTF KHR_materials_*), each multiplying its factor in Material3D::pbr; the channel
/// each one reads follows glTF: clearcoat .r, clearcoatRoughness .g, sheenColor .rgb, sheenRoughness .a, specular .a,
/// specularColor .rgb, transmission .r, thickness .g. Drawn by the gfx renderer.
struct PbrTextureSet {
    TextureId clearcoat{}, clearcoatRoughness{}, clearcoatNormal{}, sheenColor{}, sheenRoughness{}, specular{}, specularColor{}, transmission{}, thickness{};
};

struct Material3D {
    enum class Alpha : std::uint8_t { Opaque, Mask, Blend };
    Color baseColor = Color::White();
    float metallic = 0.0f, roughness = 0.6f;
    Vec3 emissive{};
    float normalScale = 1.0f, occlusionStrength = 1.0f;
    TextureId baseColorTexture{}, metallicRoughnessTexture{}, normalTexture{}, occlusionTexture{}, emissiveTexture{};
    Alpha alpha = Alpha::Opaque;
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    bool unlit = false;         ///< base colour only (UI in 3D, skyboxes, stylised art)
    bool castsShadows = true;
    /// Clearcoat, sheen, specular / ior, transmission, volume, diffuse transmission (glTF KHR_materials_*):
    /// drawn by the gfx renderer (the GL one ignores them).
    PbrExtensions pbr;
    PbrTextureSet pbrTextures;
    ToonShading toon; ///< anime shading; replaces PBR lighting (and the PBR extensions) when enabled
    /// Parallax occlusion mapping (gfx renderer): a height map (red channel; white = the surface, black = deepest)
    /// read along the view ray, so bricks and cobbles look carved in at grazing angles. heightScale: the depth of
    /// black, in texture repeats (0.02-0.08 typical). Not with alpha-masked materials (the height is ignored there).
    TextureId heightTexture{};
    float heightScale = 0.04f;
    /// A baked lightmap (gfx renderer): irradiance per texel (gfx::lib::BakeLightmap, linear RGB, e.g. RGBA16F),
    /// looked up at the vertices' lightmapUv. It replaces the ambient / environment light on the diffuse side (the
    /// surface shows albedo * E, as it would under the same lights live); lights still drawn add on top, so leave the
    /// baked ones out of the scene.
    TextureId lightmapTexture{};
};

struct Light3D {
    enum class Type : std::uint8_t { Directional, Point, Spot };
    Type type = Type::Directional;
    Vec3 position{}, direction{0, -1, 0}; ///< direction the light travels (directional, spot)
    Color color = Color::White();
    float intensity = 1.0f;               ///< multiplies colour (directional: lux-like; point: at 1 m)
    float range = 10.0f;                  ///< point / spot: fades to zero here
    float innerCone = 0.3f, outerCone = 0.5f; ///< spot: half-angles in radians
    /// Casts shadows. Directional: the sun map (the first such light). Spot / point (gfx renderer): a tile of the
    /// local shadow atlas (spot: one perspective map; point: six cube faces) - up to 16 tiles a view, in light order.
    bool shadows = false;

    static Light3D Sun(Vec3 direction, Color color, float intensity, bool shadows = true) {
        Light3D l;
        l.type = Type::Directional, l.direction = direction.Normalized(), l.color = color, l.intensity = intensity, l.shadows = shadows;
        return l;
    }
    static Light3D Point(Vec3 position, Color color, float intensity, float range) {
        Light3D l;
        l.type = Type::Point, l.position = position, l.color = color, l.intensity = intensity, l.range = range;
        return l;
    }
};

struct Camera3D {
    Vec3 position{0, 1.6f, 5.0f};
    Quat rotation{};             ///< identity looks down -Z
    float fovY = 1.0f;           ///< radians (vertical)
    float zNear = 0.1f, zFar = 500.0f;
    bool orthographic = false;
    float orthoHeight = 10.0f;   ///< visible height in metres when orthographic

    Mat4 View() const noexcept { return (Mat4::Translation(position) * Mat4::Rotation(rotation)).Inverse(); }
    Mat4 Projection(float aspect) const noexcept {
        if (orthographic) {
            const float h = orthoHeight * 0.5f, w = h * aspect;
            return Mat4::Orthographic(-w, w, -h, h, zNear, zFar);
        }
        return Mat4::Perspective(fovY, aspect, zNear, zFar);
    }
    static Camera3D LookAt(Vec3 eye, Vec3 target, float fovY = 1.0f);
};

struct ShadowSettings {
    int resolution = 2048;   ///< shadow map size (0 = no shadows)
    float distance = 40.0f;  ///< shadows cover the view frustum up to here
    float bias = 0.02f;      ///< depth bias in metres, at least ~1.5 shadow texels (raise if surfaces shadow themselves - "acne";
                             ///< too high and shadows detach from their casters' feet)
    float normalBias = 0.02f; ///< metres the shadow lookup moves along the surface normal (GL and gfx)
    /// Cascaded shadow maps (gfx renderer; GL keeps one map): 2-4 maps of resolution / 2 each, split along the view
    /// (practical split, mostly logarithmic) - sharp shadows near the camera and still out to `distance`, for the
    /// memory of one map. 1 = one map over the whole distance.
    int cascades = 1;
    int localResolution = 512; ///< spot / point light shadow tiles (a 4 x 4 atlas of them)
    /// Soft sun shadows (gfx renderer; PCSS): the sun's apparent radius as a slope (tan of the angle): shadows are
    /// sharp at the caster's foot and widen with distance from it. 0 = the fixed 3x3 filter; ~0.005 = the real sun;
    /// 0.02-0.05 = overcast-soft. Costs a blocker search + a 4x4 filter (25 lookups instead of 9) where it is on.
    float softness = 0.0f;
    /// Contact shadows (gfx renderer): a short ray towards the sun through the screen's depth, this many metres
    /// long, darkens the small gaps the shadow map is too coarse for (feet on the floor, cups on tables, wrinkles).
    /// 0 = off; 0.2-0.5 typical. Needs a perspective view; turns the shared depth pre-pass on.
    float contactShadows = 0.0f;
};

/// Vertex animation (crowds): a skinned clip baked to positions + normals per frame per vertex (8 floats: px py pz nx,
/// ny nz 0 0), played back by the vertex program from a GPU buffer - thousands of animated characters for the cost
/// of instancing. models::BakeVat makes them; the mesh drawn with it stores each vertex's index in position.x.
struct VatClip {
    std::uint64_t id = 0;             ///< unique per clip (the GPU buffer is uploaded once per id)
    std::uint32_t vertexCount = 0, frameCount = 0; ///< at most 65535 vertices, 255 frames
    float fps = 30.0f;
    Aabb bounds;                      ///< over every frame (culling)
    std::vector<float> data;          ///< frameCount * vertexCount * 8
};

/// Compute ray tracing in the lit pass (gfx renderer; no RT cores needed): the view's triangles go into a BVH and
/// each pixel traces what it needs - a shadow ray to the sun (exact, sharp, no shadow-map acne or limits), and on
/// glossy surfaces a reflection ray (hit surfaces shaded with their base colour, the sun and the sky). Reflections
/// are traced only where they show: below maxRoughness, and - with fovea > 0 - near the centre of the view.
struct RayTracingSettings {
    bool shadows = false, reflections = false;
    /// Shadows: the shadow map still renders and rays go only where it is unsure - its filter saw both lit and
    /// shadowed texels (edges, penumbrae), or the point is outside its area. Exact edges for a fraction of the
    /// rays; casters thinner than a shadow-map texel can be missed away from edges. false: a ray for every pixel.
    bool hybridShadows = true;
    float maxRoughness = 0.4f;          ///< reflection rays fade out towards this roughness
    float fovea = 0.0f;                 ///< 0: everywhere; else the radius (fraction of the half screen) traced, fading out
    float foveaX = 0.0f, foveaY = 0.0f; ///< the fovea's centre in normalised device coordinates (eye tracking: the gaze)
    /// Selective reflections: 0 = every pixel that shows a reflection traces one. Above 0, a pixel traces with a
    /// probability from its benefit (how much the reflection shows: glossiness x Fresnel) times this rate, picked by a
    /// blue-noise pattern that moves every frame, and weights its result by 1 / probability - TAA averages the
    /// pixels that traced over frames (unbiased; noisy without TAA). Low-benefit pixels trace rarely, mirrors always.
    float reflectionRate = 0.0f;
    /// Path tracing (reference renders, bake previews): the view's lighting traced instead of shaded - diffuse
    /// bounces on base colours, the sun through shadow rays, the sky for rays that escape - and accumulated while
    /// the camera, the sun and the BVH stay the same (any change starts again). Slow by design; compare with it.
    bool pathTrace = false;
    int pathBounces = 3;
    int pathMaxSamples = 4096; ///< stop tracing once this many frames are in (the image is then just shown)
    std::uint32_t maxTriangles = 150000; ///< nearest draws first; farther ones are left out of the BVH
    int rebuildFrames = 10;             ///< a changed scene rebuilds the BVH at most this often (moving objects lag)
    /// With pathTrace: per-pixel feature images from a noise-free ray through each pixel's centre (neural renderer
    /// training data, denoiser guides) - 0: albedo rgb, roughness; 1: world normal xyz, hit distance (0: sky);
    /// 2: direct light from every light (shadowed, the raster's falloff and BRDF) + emission, metallic; 3: world position, 1 (0: sky).
    /// Read them with GfxScene3D::PathFeature in the same frame. At most 16 lights are summed.
    bool pathFeatures = false;
    bool pathSobol = true;          ///< path tracing: Sobol-Burley samples (false: a plain hash - comparisons)
    bool pathTerminatorFix = true;  ///< path tracing: Hanika's shadow terminator offset on smooth low-poly surfaces
};

/// A projected decal (gfx renderer): a picture pressed onto whatever opaque surface lies inside a box - bullet
/// holes, posters, puddles, graffiti, footprints, blood, signage. `world` maps the unit box [-0.5, 0.5]^3 into the
/// world; the picture spans the box's x (left to right) and y (bottom to top) and is projected along its z, so z is
/// how deep it reaches. Surfaces turned away from the projection fade out (`angleFade`: the cosine where the fade
/// starts; 1 = only head-on), and so do the box's near and far z ends. The colour replaces the base colour by the
/// picture's alpha * tint alpha; `roughness` >= 0 replaces the surface's too (wet patches, stickers).
struct Decal3D {
    Mat4 world{};
    TextureId texture{};          ///< RGBA (sRGB colour); none: the tint alone
    Color tint = Color{1, 1, 1, 1};
    float angleFade = 0.3f;
    float roughness = -1.0f;
};

/// One mesh draw after culling (device-facing).
struct Draw3D {
    MeshId mesh{};
    Material3D material{};
    Mat4 world{};
    std::uint32_t firstJoint = 0, jointCount = 0; ///< into View3D::joints (0 = not skinned)
    /// DrawInstanced: this many copies, their world matrices View3D::instances[firstInstance ..] (`world` unused).
    std::uint32_t firstInstance = 0, instanceCount = 0;
    /// DrawVat: the clip the vertices come from (each instance's frame offset in View3D::instanceFrames).
    const VatClip* vat = nullptr;
};

/// Everything a device needs to render one 3D view.
/// A Gaussian splat cloud placed in a view (IRenderer3D::DrawSplats).
struct SplatDraw3D {
    SplatsId splats{};
    Mat4 world{};
    float opacity = 1.0f;
};

/// A local reflection probe (gfx renderer): what the scene looked like from `position`, baked like a sky
/// (BakeEnvironment's reflection atlas, `levels` roughness levels). Surfaces inside the box reflect it box-projected
/// (parallax-corrected: the reflection lines up with the room's walls) and take their ambient light from it, fading
/// to the global environment over `blend` metres inside the box's faces. ReflectionProbes (render module) captures them.
struct ReflectionProbe3D {
    Vec3 boxMin{}, boxMax{}, position{};
    float blend = 1.0f;
    TextureId reflections{};
    int levels = 0;
    float intensity = 1.0f;
};

struct View3D {
    TextureId target{};           ///< a texture made with TextureDesc::renderTarget
    /// The image stays after the frame, for 3D materials to sample in later frames (impostor bakes). Every view's
    /// target can be sampled by the 3D views after it in the same frame.
    bool keepTarget = false;
    int width = 0, height = 0;    ///< the target's size
    float clear[4] = {0.1f, 0.12f, 0.15f, 1.0f};
    Mat4 view{}, projection{};    ///< depth 0..1
    Vec3 cameraPosition{};
    Color ambientSky = Color{0.35f, 0.4f, 0.5f, 1.0f}, ambientGround = Color{0.15f, 0.13f, 0.12f, 1.0f};
    std::vector<Light3D> lights;  ///< first directional light with shadows gets the shadow map; up to 8 lights shade
    ShadowSettings shadows{};
    /// Post anti-aliasing of the view (gfx renderer): SMAA by default, FXAA for low-end devices, None for pixel art.
    /// Taa: temporal - the projection is jittered by a sub-pixel offset each frame and the image accumulates over
    /// frames (reprojected through the scene depth by the camera's motion, history clamped to each pixel's
    /// neighbourhood); smooths edges, shimmering and ray-traced noise. Costs the depth export pass (scene depth).
    /// Perspective cameras only (orthographic views fall back to SMAA).
    enum class AntiAlias : std::uint8_t { None, Smaa, Fxaa, Taa };
    AntiAlias antiAlias = AntiAlias::Smaa;
    /// Bloom post effect (gfx renderer; off by default): bright pixels bleed light (effects/Bloom.cpp).
    bool bloom = false;
    /// Tone mapping (gfx renderer): the view is shaded in scene-referred linear light (RGBA16F, values above 1 kept),
    /// transparents, fog, particles and bloom are added in that space, then one pass maps it to the display with
    /// `exposure` (a multiplier) - before anti-aliasing. Unlit materials and the clear colour are pre-inverted so they
    /// still come out as given with ACES. None: clamp only (the old SDR look for unlit-heavy scenes).
    enum class ToneMap : std::uint8_t { Aces, None };
    ToneMap toneMap = ToneMap::Aces;
    float exposure = 1.0f;
    /// Auto exposure (gfx renderer; off by default), like an eye or a camera adapting: the scene's log-average
    /// luminance (last frame's, reduced on the GPU to one value) sets a correction on top of `exposure` so the average
    /// lands on `key` (mid-grey). The correction stays within [minScale, maxScale] and moves towards its target at
    /// `speedUp` / `speedDown` (per second; brightening / darkening) over `dt` seconds a frame. At the key the
    /// correction is 1, so unlit materials and the clear colour (pre-inverted with `exposure`) still come out as given;
    /// elsewhere they adapt with the scene. The bloom threshold follows `exposure` only.
    struct AutoExposure {
        bool enabled = false;
        float key = 0.18f, minScale = 1.0f / 16.0f, maxScale = 16.0f, speedUp = 3.0f, speedDown = 1.0f, dt = 1.0f / 60.0f;
    } autoExposure;
    /// Colour grading (gfx renderer; off by default), after the tone map in display space through a 3D lookup table:
    /// `lut` when set (a strip texture N*N wide, N high: N slices of blue side by side, red across, green down; sRGB in
    /// and out - the common game-engine layout), else one baked from the controls here: white balance (temperature:
    /// + warmer; tint: + magenta), lift / gamma / gain per channel, contrast (around mid-grey, in sRGB) and saturation.
    /// `strength` blends between the ungraded (0) and graded (1) result.
    struct ColorGrading {
        bool enabled = false;
        float temperature = 0.0f, tint = 0.0f, contrast = 1.0f, saturation = 1.0f, strength = 1.0f;
        float lift[3] = {0, 0, 0}, gamma[3] = {1, 1, 1}, gain[3] = {1, 1, 1};
        TextureId lut{};
    } grading;
    /// Screen-space reflections (gfx renderer; off by default; perspective views): glossy surfaces (roughness below
    /// `maxRoughness`) march their reflection ray through the scene depth (`steps` growing steps up to `maxDistance`
    /// metres; a hit within `thickness` metres behind the depth) and take last frame's scene colour there (reprojected
    /// with the motion buffer). Misses, rays towards the camera and the screen's edges fall back to the ambient sky.
    /// Ray-traced reflections, when on, take precedence. Costs the depth pre-pass.
    struct ScreenSpaceReflections {
        bool enabled = false;
        float maxDistance = 30.0f, maxRoughness = 0.5f, thickness = 0.4f;
        int steps = 24;
    } reflections;
    /// Depth of field (gfx renderer; off by default; perspective views): a thin lens focused at `focusDistance`
    /// metres with focal length `focalLength` metres at `fStop`, on a 24 mm high sensor; blur circles (in scene
    /// light, so highlights bloom into bokeh discs) up to `maxBlur` of the view's height. Gathered at full resolution
    /// (24 taps; TAA smooths the rest). Costs the depth pre-pass.
    struct DepthOfField {
        bool enabled = false;
        float focusDistance = 10.0f, focalLength = 0.05f, fStop = 2.8f, maxBlur = 0.02f;
    } depthOfField;
    /// Motion blur (gfx renderer; off by default): each pixel averages the scene along its motion vector (camera and
    /// objects) over `shutter` of a frame (0.5 = a 180 degree shutter), at most `maxBlur` of the view's width, with
    /// `samples` taps; background does not smear over sharp foreground. Costs the depth pre-pass.
    struct MotionBlur {
        bool enabled = false;
        float shutter = 0.5f, maxBlur = 0.05f;
        int samples = 8;
    } motionBlur;
    /// Camera / lens look, one pass on the finished (display) image after anti-aliasing: vignette (darker corners),
    /// chromatic aberration (red and blue fringes towards the edges, in pixels at the corner), film grain (noise that
    /// changes every frame, stronger in the darks), sharpen (contrast-adaptive: edges crisper, flat areas left alone -
    /// TAA / FXAA softness back). Each 0 = off.
    struct Lens {
        bool enabled = false;
        float vignette = 0.0f, vignetteRadius = 0.75f; ///< strength 0..1; where the darkening starts (fraction of the half diagonal)
        float chromatic = 0.0f;  ///< pixels of red / blue shift at the corners
        float grain = 0.0f;      ///< 0..1 (0.05 = subtle film)
        float sharpen = 0.0f;    ///< 0..1
    } lens;
    /// GPU culling (gfx renderer; on by default): opaque instanced draws (up to 65535 instances each) are frustum
    /// culled per instance on the GPU - a compute step tests each instance's bounding sphere and packs the visible
    /// ones; the lit pass draws only those (the CPU still culls whole draws). With a depth pre-pass (TAA, AO, SSR, DoF,
    /// motion blur, depth output) they are also occlusion culled against it.
    bool gpuCulling = true;
    /// Physically based sky and aerial perspective (gfx renderer; off by default; perspective views): Earth-like
    /// Rayleigh + Mie scattering and ozone, single scattering plus a ground bounce, lit by the
    /// first directional light (its colour x intensity is the sun's illuminance). Replaces the clear colour with the
    /// sky (and a sun disk `sunDiskScale` times the size of the real one), adds aerial perspective to surfaces (haze
    /// towards the horizon colour; distances scaled by `aerialScale`, as game worlds are small) and, with `ambient`,
    /// sets the ambient sky / ground colours from the sky. `altitude`: metres above sea level of the world's y = 0.
    /// The sun light itself is dimmed by the air between it and the viewer (yellow at noon, red at sunset). The sky
    /// table is baked on the CPU, only when the sun's height or these settings change.
    struct Atmosphere {
        bool enabled = false, ambient = true;
        float aerialScale = 1.0f, sunDiskScale = 2.0f, altitude = 0.0f, rayleigh = 1.0f, mie = 1.0f;
        /// Night sky (with SetNightSky from macro/core/Celestial.hpp): the bright-star catalogue turned by sidereal time
        /// (`equatorialToWorld`, row-major), reddened / dimmed by the air towards the horizon and faded in as the sun
        /// sets; the moon's disk lit by the sun from the side (phases follow), reddened in Earth's shadow
        /// (`moonInUmbra`), drawn over the sun (eclipses). Brightness: artistic (`starBrightness` 1: visible with
        /// auto exposure at night).
        bool nightSky = false;
        Vec3 moonDirection{0, -1, 0};
        float moonAngularRadius = 0.0045f, moonInUmbra = 0.0f, moonScale = 1.0f, starBrightness = 1.0f;
        float equatorialToWorld[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    } atmosphere;
    /// Image-based sky and lighting (gfx renderer; SkyManager in Environment.hpp fills it): an equirectangular
    /// background drawn behind everything, diffuse light from its irradiance (9 spherical-harmonic coefficients,
    /// RGB) and glossy reflections from a prefiltered copy (`levels` equirect levels of rising roughness stacked in
    /// one RGBA16F texture: level 0 on top, width halving). `rotation` turns it about +Y (radians). While `blend` > 0
    /// the next sky shows through by that amount (a crossfade; the irradiance given is already the mix). Wins over
    /// the atmosphere's background when both are on.
    struct Environment {
        bool enabled = false;
        TextureId background{}, reflections{}, nextBackground{}, nextReflections{};
        int levels = 0;
        float irradiance[9][3] = {};
        float intensity = 1.0f, rotation = 0.0f, blend = 0.0f;
        bool drawBackground = true, lighting = true;
    } environment;
    /// Screen-space ambient occlusion (gfx renderer; off by default): creases and contact areas lose ambient (sky)
    /// light. From the scene depth (a pre-pass when this is on) at half resolution, 8 samples within `radius` metres,
    /// a depth-aware blur; noise rotates per frame so TAA averages it. Only the ambient term darkens.
    struct AmbientOcclusion { bool enabled = false; float radius = 0.5f, intensity = 1.0f; } ambientOcclusion;
    /// Scene depth as an output (gfx renderer): linear eye-space depth in metres (distance along the view axis) of the
    /// opaque draws, into this render target too - for SSAO, DOF, soft particles, fog, AI vision or depth-map export.
    /// RGBA16F (half precision: fine to ~100 m) or RGBA32F with depthFull: r = depth (no geometry: 65504), g, b =
    /// screen motion to last frame's position in uv units (x right, y down; objects, skinning, VAT and the camera -
    /// a draw's last-frame matrix is the one drawn with the same mesh at the same place in the order), a = the depth
    /// it had last frame (TAA's disocclusion test).
    /// Costs one more raster of the opaque draws after the lit passes (masked cut-outs count as solid). TAA uses it.
    TextureId depthTarget{};
    bool depthFull = false;
    FogSettings fog;              ///< volumetric height fog (gfx renderer; off by default)
    RayTracingSettings rayTracing; ///< compute ray-traced shadows / reflections (gfx renderer; off by default)
    struct Particles { std::uint64_t id; ParticleSettings settings; Mat4 emitter; float dt; };
    std::vector<Particles> particles; ///< IRenderer3D::DrawParticles (gfx renderer)
    struct SoftBody {
        std::uint64_t id;
        const XpbdBody* body; ///< the caller's, alive until the frame ends
        XpbdSettings settings;
        std::vector<std::pair<std::uint32_t, Vec3>> pins;
        std::vector<XpbdCollider> colliders;
        float dt;
        Color colour;
    };
    std::vector<SoftBody> softBodies; ///< IRenderer3D::DrawSoftBody (gfx renderer)
    std::vector<Mat4> instances;      ///< world matrices of instanced draws (Draw3D::firstInstance)
    /// Decals (IRenderer3D::DrawDecal; gfx renderer): the first 16 shade the opaque passes, using up to 4 textures.
    std::vector<Decal3D> decals;
    struct Fluid { std::uint64_t id; FluidSettings settings; std::vector<Vec3> start; float dt; Color colour; };
    std::vector<std::uint64_t> simulationResets; ///< IRenderer3D::ResetSimulation ids (first view of the frame)
    std::vector<Fluid> fluids;        ///< IRenderer3D::DrawFluid (gfx renderer)
    Mat4 shadowViewProjection{};  ///< filled by the front end when a light casts shadows
    float shadowDepthBias = 0.0f; ///< shadows.bias in shadow-map depth units (front end)
    /// Cascades (shadows.cascades > 1; front end): each one's light view-projection, depth bias (depth units) and
    /// normal offset (metres, ~1.5 of its texels). shadowViewProjection still covers the whole distance (GL, culling).
    struct ShadowCascade { Mat4 viewProjection{}; float depthBias = 0.0f, normalBias = 0.0f; float depthRange = 0.0f, extent = 0.0f; }; ///< (range, extent: metres its depth and width span)
    std::vector<ShadowCascade> shadowCascades;
    /// Spot / point light shadows (front end; gfx renderer): atlas tiles in order, a point light's six faces together
    /// (+x, -x, +y, -y, +z, -z). `light` indexes `lights` (one of the first 8: the ones that shade).
    struct LocalShadow { Mat4 viewProjection{}; float depthBias = 0.0f, normalBias = 0.0f; std::uint8_t light = 0, face = 0; };
    std::vector<LocalShadow> localShadows;
    std::vector<Draw3D> localShadowCasters; ///< casters within the shadowed local lights' ranges
    bool hasShadows = false;
    std::vector<Draw3D> draws;    ///< opaque + masked first (front to back), then blended (back to front)
    std::vector<Draw3D> shadowCasters;
    /// Ray tracing on: every draw, on screen or not (rays hit what is behind the camera and off screen too); the
    /// BVH takes the nearest of them up to RayTracingSettings::maxTriangles.
    std::vector<Draw3D> rtDraws;
    std::vector<Mat4> joints;     ///< skinning matrices of all draws
    std::vector<float> instanceFrames; ///< parallel to `instances`: a VAT instance's clip position in frames (0 otherwise)
    std::vector<SplatDraw3D> splats; ///< Gaussian splat clouds, far to near; drawn after the meshes (depth test, no write)
    /// Render at this fraction of the target's size and upscale (gfx renderer): with Taa, a temporal upscale (each
    /// frame's jittered low-resolution samples accumulate into a full-resolution history); otherwise a bilinear +
    /// contrast-adaptive sharpen upscale. 1 = native. (Post effects run at the render size, before the upscale.)
    float renderScale = 1.0f;
    /// Local reflection probes, up to 4 shade a view (the first four).
    std::vector<ReflectionProbe3D> probes;
    /// Readback (gfx renderer): the view's finished image (RGBA, linear when toneMap is None; rows bottom first, as
    /// gfx::ImageData) when the GPU is done, some frames later. Probe capture uses it.
    std::function<void(gfx::ImageData&&)> capture;
    float shadowDepthRange = 0.0f, shadowExtent = 0.0f; ///< metres the (single) sun shadow map's depth and width span (front end)
    /// Radiance sweeping (gfx renderer; gfx::lib::RadianceSweep): point and spot lights carried through a voxel grid
    /// instead of shaded one by one - any number of lights at the grid's fixed cost, soft shadows from what the
    /// opaque draws' bounding boxes fill, no noise. Diffuse only (their highlights are not drawn); the sun stays
    /// analytic. The grid sits at `origin` (its minimum corner), `cell` metres per cell, ny * nz <= 1024.
    struct RadianceVolume {
        bool enabled = false;
        Vec3 origin{};
        float cell = 0.5f;
        int nx = 64, ny = 16, nz = 64;
        float intensity = 1.0f;
        float lightRadius = 0.0f; ///< metres each light is spread over (0: 1.5 cells)
        int bounces = 1;          ///< 0-2: light the lit surfaces give back (their base colour), one more sweep each
        /// The grid centred on the camera in x and z (snapped to whole cells, so it does not crawl), `origin.y` kept:
        /// lighting near the player wherever they go, at the grid's fixed size.
        bool followCamera = false;
    } radiance;
    /// Order-independent transparency (gfx, where fragment programs can write storage - Vulkan, Metal, software): each
    /// pixel keeps up to this many transparent layers (2-8), sorted and blended by depth after the transparent draws,
    /// so a mesh that overlaps itself (a tangled tube, foliage, hair) blends right. 0 = draws sorted back to front by
    /// their centres (the default; also the fallback where the device has no fragment stores - WebGPU, OpenGL).
    int transparencyLayers = 0;
};

} // namespace macro
