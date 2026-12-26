#pragma once
// 3D rendering: plain data that a frame carries to the device, like the 2D pipeline's RenderFrame.
//
// A 3D *view* renders a camera's picture of meshes and lights into a texture (colour + its own depth buffer); the
// 2D pipeline then draws that texture - full screen for a 3D game, or as a window in a 2D game ("a 3D iframe").
// 2D-only games therefore pay nothing for depth buffers.
//
//   IRenderer3D& r3 = ...;                                  // a service of the render module
//   MeshId cube = r3.CreateMesh(MakeBox({1, 1, 1}));
//   r3.BeginView(target, camera, Color::FromHex(0x101820FF));
//   r3.AddLight(Light3D::Sun({-0.4f, -1, -0.3f}, Color::White(), 3.0f));
//   r3.Draw(cube, material, Mat4::Translation({0, 0.5f, 0}));
//   r3.EndView();                                            // culled, sorted, handed to the device
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes.hpp"
#include "macro/core/render/RenderTypes3D.hpp"
#include "macro/core/render/Splats.hpp"

namespace macro {

/// Bounds, and tangents when every tangent is the default (from UVs, per-vertex averaged).
void FinishMesh(MeshData& mesh, bool computeTangents = true);
/// Unit shapes for tests, tools and greyboxing (centred on the origin).
MeshData MakeBox(Vec3 size);
MeshData MakeSphere(float radius, int segments = 32, int rings = 16);
MeshData MakePlane(Vec2 size, Vec2 uvRepeat = {1, 1});
/// A coarser copy for a level of detail: vertices snapped to a grid of `cellSize` merge into one (the first one
/// keeps its normal, UV and skin), triangles that collapse are dropped. Bounds and tangents are recomputed.
MeshData SimplifyMesh(const MeshData& mesh, float cellSize);

/// A level of detail: drawn instead of the base mesh while the mesh covers less than `screenHeight` of the view's
/// height (bounding sphere diameter / view height, 0..1).
struct MeshLod {
    MeshId mesh{};
    float screenHeight = 0.0f;
};

/// Impostors: far copies of a mesh drawn as one textured quad that turns to face the camera - forests and crowds at a
/// distance for a few triangles each. The mesh is rendered from `angles` directions around its up axis (a ring of
/// views, lit by `sun` + the ambient colours: the light is baked in) into textures of `size` pixels; beyond
/// `distance` metres a draw shows the view nearest to the camera's direction. (Octahedral all-around views and
/// relighting from baked normals: later.)
struct ImpostorSettings {
    int angles = 16, size = 128;
    float distance = 60.0f;
    Vec3 sunDirection{-0.4f, -1.0f, -0.3f};  ///< the direction the light travels
    Color sun{1.0f, 0.96f, 0.88f, 1.0f};
    float sunIntensity = 2.5f;
    Color ambientSky{0.62f, 0.7f, 0.8f, 1.0f}, ambientGround{0.23f, 0.2f, 0.17f, 1.0f};
};

struct Stats3D {
    std::uint32_t submitted = 0, culled = 0, drawn = 0, shadowCasters = 0, triangles = 0;
    std::uint32_t lodDraws = 0; ///< draws that used a level of detail instead of the base mesh
    std::uint32_t splatClouds = 0, splats = 0; ///< Gaussian splat clouds drawn and their splats (before per-splat culling)
    std::uint32_t autoInstanced = 0; ///< plain draws merged into instanced draws (same mesh + material)
};

/// Records 3D views (the render module provides it as a service; also usable directly with a BatchRenderer2D).
class IRenderer3D {
public:
    virtual ~IRenderer3D() = default;
    virtual MeshId CreateMesh(const MeshData& mesh) = 0;
    virtual void DestroyMesh(MeshId mesh) = 0;
    /// Replaces a mesh's vertices (same count, same indices): morph targets, CPU deformation. Bounds are kept.
    virtual void UpdateMeshVertices(MeshId mesh, std::span<const Vertex3D> vertices) { (void)mesh, (void)vertices; }
    /// A texture to render a view into (and to draw in 2D afterwards).
    virtual TextureId CreateViewTarget(int width, int height) = 0;
    virtual void DestroyViewTarget(TextureId target) = 0;
    /// Material textures (base colour, normal maps, ...): pass desc.mipmaps and desc.wrap as the material needs.
    virtual TextureId CreateTexture(const TextureDesc& desc, const void* pixels) = 0;
    virtual void DestroyTexture(TextureId texture) = 0;

    virtual void BeginView(TextureId target, const Camera3D& camera, Color clear) = 0;
    /// A view from explicit matrices: XR eyes (asymmetric frusta from the headset), mirrors, custom projections.
    /// `projection` maps depth to 0..1 like Camera3D's. Stereo = two views (one target per eye, or one shared
    /// target drawn twice side by side by the caller).
    virtual void BeginView(TextureId target, const Mat4& view, const Mat4& projection, Color clear) = 0;
    virtual void SetAmbient(Color sky, Color ground) = 0;
    virtual void SetShadows(const ShadowSettings& settings) = 0;
    virtual void AddLight(const Light3D& light) = 0;
    /// Culled against the view (and kept for the shadow map if it can cast into it). `joints`: skinning matrices.
    virtual void Draw(MeshId mesh, const Material3D& material, const Mat4& world, std::span<const Mat4> joints = {}) = 0;
    /// Levels of detail for `mesh`, most detailed first (screenHeight decreasing); Draw(mesh) then picks one per
    /// view. Empty clears them. The levels stay owned by the caller (destroy them as any mesh).
    virtual void SetLods(MeshId mesh, std::span<const MeshLod> lods) = 0;
    /// Bakes an impostor of `mesh` drawn with `material` (on the next BeginView: call it any time) and uses it for that
    /// mesh's draws farther than settings.distance from then on (Draw and DrawInstanced). Renderers without view
    /// targets ignore it.
    virtual void SetImpostor(MeshId mesh, const Material3D& material, const ImpostorSettings& settings = {}) { (void)mesh, (void)material, (void)settings; }
    /// Gaussian splats (Splats.hpp): upload a cloud once, then place it in views like a mesh. Invalid id when the
    /// device cannot draw them (gfx: TODO).
    virtual SplatsId CreateSplats(const GaussianCloud& cloud) = 0;
    virtual void DestroySplats(SplatsId splats) = 0;
    virtual void DrawSplats(SplatsId splats, const Mat4& world, float opacity = 1.0f) = 0;
    virtual void EndView() = 0;
    virtual Stats3D LastStats() const = 0;
    virtual bool Supported() const = 0; ///< the device draws 3D
    /// The same mesh many times (forests, crowds, EXT_mesh_gpu_instancing): one transform per copy. Devices that
    /// instance on the GPU override it; the default draws each copy.
    virtual void DrawInstanced(MeshId mesh, const Material3D& material, std::span<const Mat4> worlds) {
        for (const Mat4& w : worlds) { Draw(mesh, material, w); }
    }
    /// A vertex-animated crowd (VatClip, models::BakeVat): copy i plays the clip `times[i]` seconds in (looping; empty =
    /// all at 0). Renderers without VAT playback draw nothing.
    virtual void DrawVat(MeshId mesh, const Material3D& material, const VatClip& clip, std::span<const Mat4> worlds, std::span<const float> times = {}) {
        (void)mesh, (void)material, (void)clip, (void)worlds, (void)times;
    }
    /// A liquid simulated on the GPU (PBF, FluidSettings.hpp): `start` (e.g. FluidBlock-style positions) is used on
    /// the first frame of `id` only; drawn as soft sprites. Renderers without GPU liquids draw nothing.
    virtual void DrawFluid(std::uint64_t id, const FluidSettings& settings, std::span<const Vec3> start, float dt, Color colour) {
        (void)id, (void)settings, (void)start, (void)dt, (void)colour;
    }
    /// Restarts GPU soft body / liquid / particle emitter `id` at its next draw: fresh start positions, solver state and
    /// particles (cloth or liquid toggled off and on, a level reset).
    virtual void ResetSimulation(std::uint64_t id) { (void)id; }
    /// Anti-aliasing of the following views (renderers without post AA ignore it).
    virtual void SetAntiAlias(View3D::AntiAlias mode) { (void)mode; }
    virtual void SetBloom(bool on) { (void)on; }
    /// Screen-space ambient occlusion (View3D::AmbientOcclusion) and the tone map / exposure (gfx renderer).
    virtual void SetAmbientOcclusion(const View3D::AmbientOcclusion& ao) { (void)ao; }
    virtual void SetToneMap(View3D::ToneMap toneMap, float exposure = 1.0f) { (void)toneMap, (void)exposure; }
    /// Auto exposure and colour grading for the following frames (gfx renderer; View3D::autoExposure / grading).
    virtual void SetAutoExposure(const View3D::AutoExposure& autoExposure) { (void)autoExposure; }
    virtual void SetColorGrading(const View3D::ColorGrading& grading) { (void)grading; }
    virtual void SetAtmosphere(const View3D::Atmosphere& atmosphere) { (void)atmosphere; }
    /// Image-based sky + lighting for this view (gfx renderer; others keep the ambient colours: SkyManager sets both).
    virtual void SetEnvironment(const View3D::Environment& environment) { (void)environment; }
    /// Screen-space reflections, depth of field and motion blur (gfx renderer; View3D::reflections / depthOfField /
    /// motionBlur).
    virtual void SetPostEffects(const View3D::ScreenSpaceReflections& reflections, const View3D::DepthOfField& depthOfField, const View3D::MotionBlur& motionBlur) {
        (void)reflections, (void)depthOfField, (void)motionBlur;
    }
    /// Vignette, chromatic aberration, film grain and sharpening on the finished image (gfx renderer; View3D::lens).
    virtual void SetLens(const View3D::Lens& lens) { (void)lens; }
    /// This view's linear depth (metres along the view axis) into `target` too, a render target of the view's size
    /// (View3D::depthTarget: RGBA16F, or RGBA32F with `full`); renderers without it ignore it.
    virtual void SetDepthOutput(TextureId target, bool full = false) { (void)target, (void)full; }
    /// Volumetric height fog (FogSettings.hpp); renderers without it ignore it.
    virtual void SetFog(const FogSettings& fog) { (void)fog; }
    /// Compute ray-traced shadows / reflections (RayTracingSettings); renderers without it ignore it.
    virtual void SetRayTracing(const RayTracingSettings& rt) { (void)rt; }
    /// A decal on the opaque surfaces inside its box (Decal3D; at most 16 a view, 4 distinct textures). Renderers
    /// without decals draw nothing.
    virtual void DrawDecal(const Decal3D& decal) { (void)decal; }
    /// GPU particles in this view: emitter `id` (any number, kept between frames: its particles live on) at `emitter`,
    /// stepped by `dt` once per frame however many views draw it. Renderers without GPU particles draw nothing.
    virtual void DrawParticles(std::uint64_t id, const ParticleSettings& settings, const Mat4& emitter, float dt) { (void)id, (void)settings, (void)emitter, (void)dt; }
    /// Cloth or hair simulated on the GPU (XPBD, SoftBody.hpp): body `id` keeps its state between frames; `pins` place
    /// its pinned particles this frame, `colliders` push it out (character capsules, props). Stepped once per frame.
    /// `body` must stay alive until the frame ends. Renderers without GPU soft bodies draw nothing.
    virtual void DrawSoftBody(std::uint64_t id, const XpbdBody& body, const XpbdSettings& settings, std::span<const std::pair<std::uint32_t, Vec3>> pins,
                              std::span<const XpbdCollider> colliders, float dt, Color colour) {
        (void)id, (void)body, (void)settings, (void)pins, (void)colliders, (void)dt, (void)colour;
    }
    /// Accessibility colour-vision filter over the whole frame (Accessibility.hpp; a final pass on the gfx and GL
    /// renderers, 2D and UI included): `vision` 0 off, 1 protan, 2 deutan, 3 tritan, 4 achromat; `simulate` shows what
    /// such a viewer sees (for designers) instead of correcting.
    virtual void SetColorVisionFilter(std::uint8_t vision, float severity, bool simulate) { (void)vision, (void)severity, (void)simulate; }
    /// Render scale for every view from now on (View3D::renderScale): 0.25..1; the render module's "render.scale" and
    /// dynamic resolution set it.
    virtual void SetRenderScale(float scale) { (void)scale; }
    /// The local reflection probes for the view being recorded (View3D::probes; gfx renderer).
    virtual void SetReflectionProbes(std::span<const ReflectionProbe3D> probes) { (void)probes; }
    /// Read the view being recorded back when the GPU is done (View3D::capture; gfx renderer, else never called).
    virtual void CaptureView(std::function<void(gfx::ImageData&&)> done) { (void)done; }
    /// Radiance sweeping for this view (View3D::RadianceVolume): local lights through a voxel grid (gfx renderer).
    virtual void SetRadianceVolume(const View3D::RadianceVolume& volume) { (void)volume; }
    /// Order-independent transparency for this view (View3D::transparencyLayers; 0 = sorted draws).
    virtual void SetTransparencyLayers(int layers) { (void)layers; }
    /// CreateTexture takes PixelFormat::BC7 here (model loaders then upload KTX2 / Basis textures as BC7).
    virtual bool SupportsBC7() const { return false; }
};

} // namespace macro
