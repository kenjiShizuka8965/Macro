#pragma once
#include <algorithm>
// IRenderer3D implementation: records views (culling, shadow-map fitting, sorting) as View3D data that the render
// module hands to the device with the frame. Recording never touches the GPU.
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "macro/core/render/IRenderDevice.hpp"
#include "macro/core/render/Render3D.hpp"

namespace macro {

class Renderer3D final : public IRenderer3D {
public:
    explicit Renderer3D(IRenderDevice& device) : m_device(device) {}

    MeshId CreateMesh(const MeshData& mesh) override;
    void UpdateMeshVertices(MeshId mesh, std::span<const Vertex3D> vertices) override { m_device.UpdateMeshVertices(mesh, vertices); }
    void DestroyMesh(MeshId mesh) override;
    TextureId CreateViewTarget(int width, int height) override;
    void DestroyViewTarget(TextureId target) override;
    TextureId CreateTexture(const TextureDesc& desc, const void* pixels) override { return m_device.CreateTexture(desc, pixels); }
    void DestroyTexture(TextureId texture) override { m_device.DestroyTexture(texture); }

    void BeginView(TextureId target, const Camera3D& camera, Color clear) override;
    void BeginView(TextureId target, const Mat4& view, const Mat4& projection, Color clear) override;
    void SetAmbient(Color sky, Color ground) override;
    void SetShadows(const ShadowSettings& settings) override;
    void SetAntiAlias(View3D::AntiAlias mode) override;
    void SetBloom(bool on) override;
    void SetAmbientOcclusion(const View3D::AmbientOcclusion& ao) override { m_view.ambientOcclusion = ao; }
    void SetToneMap(View3D::ToneMap toneMap, float exposure) override { m_view.toneMap = toneMap, m_view.exposure = exposure; }
    void SetAutoExposure(const View3D::AutoExposure& autoExposure) override { m_view.autoExposure = autoExposure; }
    void SetColorGrading(const View3D::ColorGrading& grading) override { m_view.grading = grading; }
    void SetAtmosphere(const View3D::Atmosphere& atmosphere) override { m_view.atmosphere = atmosphere; }
    void SetEnvironment(const View3D::Environment& environment) override { m_view.environment = environment; }
    void SetPostEffects(const View3D::ScreenSpaceReflections& reflections, const View3D::DepthOfField& depthOfField, const View3D::MotionBlur& motionBlur) override {
        m_view.reflections = reflections, m_view.depthOfField = depthOfField, m_view.motionBlur = motionBlur;
    }
    void SetLens(const View3D::Lens& lens) override { m_view.lens = lens; }
    /// Merge opaque plain draws of one mesh + material into instanced draws (EndView). Tests / A-B: false.
    static inline bool autoInstancing = true;
    void SetRenderScale(float scale) override { m_renderScale = std::clamp(scale, 0.25f, 1.0f); }
    float RenderScale() const { return m_renderScale; }
    void SetReflectionProbes(std::span<const ReflectionProbe3D> probes) override { m_view.probes.assign(probes.begin(), probes.end()); }
    void CaptureView(std::function<void(gfx::ImageData&&)> done) override { m_view.capture = std::move(done); }
    void SetRadianceVolume(const View3D::RadianceVolume& volume) override { m_view.radiance = volume; }
    void SetTransparencyLayers(int layers) override { m_view.transparencyLayers = layers; }
    bool SupportsBC7() const override { return m_device.SupportsBC7(); }
    void SetDepthOutput(TextureId target, bool full = false) override { m_view.depthTarget = target, m_view.depthFull = full; }
    void SetFog(const FogSettings& fog) override;
    void SetRayTracing(const RayTracingSettings& rt) override { m_view.rayTracing = rt; }
    void SetColorVisionFilter(std::uint8_t vision, float severity, bool simulate) override { m_device.SetColorVisionFilter(vision, severity, simulate); }
    void DrawFluid(std::uint64_t id, const FluidSettings& settings, std::span<const Vec3> start, float dt, Color colour) override;
    void ResetSimulation(std::uint64_t id) override { m_fluidsStarted.erase(id), m_resets.push_back(id); }
    void DrawInstanced(MeshId mesh, const Material3D& material, std::span<const Mat4> worlds) override;
    void DrawVat(MeshId mesh, const Material3D& material, const VatClip& clip, std::span<const Mat4> worlds, std::span<const float> times = {}) override;
    void DrawParticles(std::uint64_t id, const ParticleSettings& settings, const Mat4& emitter, float dt) override;
    void DrawDecal(const Decal3D& decal) override { m_view.decals.push_back(decal); }
    void DrawSoftBody(std::uint64_t id, const XpbdBody& body, const XpbdSettings& settings, std::span<const std::pair<std::uint32_t, Vec3>> pins,
                      std::span<const XpbdCollider> colliders, float dt, Color colour) override;
    void AddLight(const Light3D& light) override;
    void Draw(MeshId mesh, const Material3D& material, const Mat4& world, std::span<const Mat4> joints = {}) override;
    void SetLods(MeshId mesh, std::span<const MeshLod> lods) override;
    void SetImpostor(MeshId mesh, const Material3D& material, const ImpostorSettings& settings = {}) override;
    SplatsId CreateSplats(const GaussianCloud& cloud) override;
    void DestroySplats(SplatsId splats) override;
    void DrawSplats(SplatsId splats, const Mat4& world, float opacity = 1.0f) override;
    void EndView() override;
    Stats3D LastStats() const override { return m_lastStats; }
    bool Supported() const override { return m_device.Supports3D(); }

    /// The views recorded since the last call (the render module moves them into the frame).
    void TakeViews(std::vector<View3D>& out);

private:
    struct Candidate {
        Draw3D draw;
        Aabb bounds;
        float depth = 0;  ///< view-space distance (sorting)
        bool visible = false;
        bool skinned = false;
    };
    struct MeshInfo {
        Aabb bounds;
        std::uint32_t triangles = 0;
        bool skinned = false;
        std::vector<MeshLod> lods;
        int impostor = -1; ///< index into m_impostors
    };
    struct Impostor {
        MeshId mesh;
        Material3D material;
        ImpostorSettings settings;
        std::vector<TextureId> views; ///< one per angle (render targets)
        Aabb bounds;
        bool baked = false;  ///< usable (its views have been rendered at least once)
        int bakesLeft = 3;   ///< rendered again on this many frames (a target made this frame may not draw until the next)
    };
    bool m_bakedThisFrame = false; ///< (TakeViews = a frame boundary)
    std::vector<Impostor> m_impostors;
    std::vector<Mat4> m_impostorNear;              ///< DrawInstanced scratch: near copies
    std::vector<std::vector<Mat4>> m_impostorFar;  ///< DrawInstanced scratch: far copies by view
    MeshId m_impostorQuad{};
    void BakeImpostors(); ///< pending bakes (BeginView runs them first)
    void DrawInstancedNear(MeshId mesh, const Material3D& material, std::span<const Mat4> worlds); ///< DrawInstanced without impostors
    /// The impostor view (angle index) facing the camera for a copy at `world`, and the quad's world matrix; false: draw the mesh.
    bool ImpostorFor(const Impostor& imp, const Mat4& world, int& view, Mat4& quad) const;
    IRenderDevice& m_device;
    float m_renderScale = 1.0f;
    std::unordered_map<std::uint32_t, MeshInfo> m_meshes;
    std::unordered_map<std::uint32_t, Vec2> m_targets; ///< view target sizes
    struct SplatInfo { Aabb bounds; std::uint32_t count = 0; };
    std::unordered_map<std::uint32_t, SplatInfo> m_splats;
    struct SplatCandidate { SplatDraw3D draw; float depth = 0; };
    std::vector<SplatCandidate> m_splatCandidates;
    std::vector<View3D> m_views;
    View3D m_view;
    std::vector<std::uint64_t> m_resets; ///< ResetSimulation ids for the next view
    std::unordered_set<std::uint64_t> m_fluidsStarted; ///< DrawFluid ids whose start positions were passed on
    Frustum m_frustum;
    std::vector<Candidate> m_candidates;
    bool m_open = false;
    Stats3D m_stats, m_lastStats;
};

} // namespace macro
