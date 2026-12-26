#pragma once
// 3D views (Render3D.hpp) on gfx: each View3D becomes mesh passes (FrameBuilder::RasterMeshes) - a shadow map pass,
// then lit passes, one per run of draws that share textures and pipeline state - so it runs on every gfx backend
// (software, Vulkan, WebGPU, Metal). Shading matches the OpenGL device (GLScene3D): metal-rough GGX, hemisphere
// ambient, up to 8 lights, 3x3 PCF sun shadows, ACES. Skinning runs on the CPU here (joint matrices exceed what a
// draw record holds).
#include <array>
#include <string>
#include <map>
#include <memory>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>
#include <span>
#include <cstring>

#include "macro/core/render/RenderTypes.hpp"
#include "macro/gfx/Frame.hpp"
#include "Atmosphere.hpp"
#include "macro/gfx/sim/Fluid.hpp"
#include "macro/gfx/sim/Particles.hpp"
#include "macro/gfx/sim/Nedo.hpp"
#include "macro/gfx/lib/RayTracing.hpp"
#include "macro/gfx/sim/Xpbd.hpp"

namespace macro::gfx3d {

class GfxScene3D {
public:
    using TextureLookup = std::function<gfx::Image(TextureId)>;

    void SetLayerKind(std::uint8_t kind) { m_layerKind = kind; } ///< NedoSettings::layers (chosen at boot by lib::Autotune)
    /// The display's brightest value in units of SDR white (gfx::DisplayOutput::headroom; 1 = SDR): the tone map's peak.
    void SetDisplayHeadroom(float headroom) { m_headroom = std::max(headroom, 1.0f); }
    void CreateMesh(std::uint32_t id, const MeshData& mesh);
    void UpdateVertices(std::uint32_t id, std::span<const Vertex3D> vertices);
    void DestroyMesh(std::uint32_t id);
    /// Records `view` into `f` and returns its colour image (linear RGBA16F, rows top-down like textures, so the 2D
    /// pipeline can draw it as one). `texture` maps material textures to frame images.
    gfx::Image Record(gfx::FrameBuilder& f, const View3D& view, const TextureLookup& texture);
    gfx::Image RecordScene(gfx::FrameBuilder& f, const View3D& view, const TextureLookup& texture); ///< at the view's own size (Record: + render scale)
    /// Call after EndFrame: per-frame vertex arrays (skinned meshes) may be reused.
    void EndFrame() { m_frameVertices.clear(), m_frameWordsUsed = 0, m_recordPoolUsed = 0, m_skinned.clear(), ++m_frameCount; }
    std::uint32_t Passes() const noexcept { return m_passes; }
    /// The last Record's linear depth image (View3D::depthTarget set), else invalid.
    gfx::Image Depth() const noexcept { return m_depth; }

private:
    struct Mesh {
        std::vector<float> vertices; ///< kVertexFloats per vertex (triangles through `indices` when it is not empty)
        std::vector<Vertex3D> source; ///< skinned meshes: the bind pose, skinned per draw on the CPU
        std::vector<std::uint32_t> indices;
        bool skinned = false;
        gfx::Topology topology = gfx::Topology::Triangles;
        std::uint64_t version = 1;
        std::array<float, 4> bounds{}; ///< bounding sphere in mesh space: centre xyz, radius (GPU culling)
        std::array<float, 6> box{};    ///< bounding box in mesh space: min xyz, max xyz (radiance sweeping's occupancy)
        /// Skinned meshes, skinned on the GPU: the vertices plus joints (4) and weights (4) - kSkinVertexFloats each,
        /// uploaded once; per frame only the view's joint matrices change. maxJoint: the highest joint index used.
        std::vector<float> skinVertices;
        std::uint32_t maxJoint = 0;
    };
    /// Can this draw skin on the GPU (plain draw of a skinned triangle mesh whose joints are all in the draw's range)?
    bool GpuSkinned(const Mesh& mesh, const Draw3D& draw, const View3D& view) const;
    static void BuildSkinVertices(Mesh& m);
public:
    static inline bool forceCpuSkinning = false;       ///< tests: skin every mesh on the CPU (to compare with the GPU path)
    static inline float cullRadiusScale = 1.0f;        ///< tests: scales the GPU culling spheres (negative: cull every instance)
    static inline float occlusionDepthScale = 1.0f;    ///< tests: scales the occlusion depth pyramid (small: everything behind any surface counts as hidden)
    static inline bool forceGpuClusters = false;    ///< tests: build the clustered-light grid on the GPU whatever the light count
    static constexpr std::size_t kGpuClusterLights = 256; ///< clustered lights from which the grid is built on the GPU
    /// 512+ instances with GPU culling add a depth pre-pass for occlusion culling (tests / A-B: true turns it off).
    static inline bool disableOcclusionPrePass = false;
    static inline float prePassPushScale = 1.0f; ///< tests: scales the pre-pass depth push (0 = none)
    static constexpr std::size_t kOcclusionInstances = 512; ///< instances from which GPU culling adds a depth pre-pass (occlusion + shared depth)
private:
    std::span<const float> Vertices(const Mesh& mesh, const Draw3D& draw, const View3D& view);
    std::unordered_map<std::uint32_t, Mesh> m_meshes;
    struct ParticleEmitter { gfx::ParticleState state; std::uint64_t frame = ~0ull; };
    struct SoftBodyState { gfx::XpbdState xpbd; gfx::NedoState nedo; gfx::NedoWeights nedoWeights; const void* nedoSource = nullptr; std::uint64_t frame = ~0ull; std::vector<float> vertices, record; std::vector<std::uint32_t> indices; };
    std::unordered_map<std::uint64_t, SoftBodyState> m_softBodies; ///< DrawSoftBody bodies by id
    struct FluidBody { gfx::FluidState state; std::uint64_t frame = ~0ull; };
    std::unordered_map<std::uint64_t, FluidBody> m_fluids; ///< DrawFluid liquids by id
    gfx::Image DrawSoftBodyMesh(gfx::FrameBuilder& f, SoftBodyState& st, const XpbdBody& body, gfx::StorageBuffer particles, gfx::Image target,
                                const std::string& depth, const Mat4& viewProjection, Color colour, std::uint64_t id);
    std::uint8_t m_layerKind = 0;
    float m_headroom = 1.0f;
    gfx::Image m_depth;
    std::unordered_map<std::uint64_t, std::uint32_t> m_simGeneration; ///< bumped by ResetSimulation: new storage names
    std::unordered_map<std::uint64_t, ParticleEmitter> m_particles; ///< DrawParticles emitters by id
    std::vector<std::vector<float>> m_frameVertices; ///< alive until EndFrame
    /// Storage-buffer data made during Record (f.Storage reads it when the frame runs, after Record returns): alive
    /// until EndFrame. (A deque-like list of vectors: their data never moves.)
    /// Pooled: EndFrame only rewinds m_frameWordsUsed, so next frame's KeepWords reuse the vectors' capacity (no
    /// allocation per frame in a steady scene).
    std::vector<std::unique_ptr<std::vector<std::uint32_t>>> m_frameWords;
    std::size_t m_frameWordsUsed = 0;
    /// Draw records (80 floats each) of this frame's passes, pooled the same way (FrameRecords()).
    std::vector<std::unique_ptr<std::vector<std::array<float, 80>>>> m_recordPool;
    std::size_t m_recordPoolUsed = 0;
    std::vector<std::array<float, 80>>& FrameRecords() {
        if (m_recordPoolUsed == m_recordPool.size()) { m_recordPool.push_back(std::make_unique<std::vector<std::array<float, 80>>>()); }
        auto& r = *m_recordPool[m_recordPoolUsed++];
        r.clear();
        return r;
    }
    /// Colour grading tables baked from View3D::ColorGrading, per render target: (controls hash, RGBA texels) - kept
    /// (texture data must outlive the frame; rebaked only when the controls change).
    std::map<std::uint32_t, std::pair<std::uint64_t, std::vector<float>>> m_gradingLuts;
    std::map<std::uint32_t, AtmosphereBake> m_atmospheres;
 ///< per render target (View3D::atmosphere; texture data outlives the frame)
    template <typename T>
    std::span<const std::uint32_t> KeepWords(const std::vector<T>& v) {
        if (m_frameWordsUsed == m_frameWords.size()) { m_frameWords.push_back(std::make_unique<std::vector<std::uint32_t>>()); }
        auto& w = m_frameWords[m_frameWordsUsed++];
        w->resize(v.size() * sizeof(T) / 4);
        if (!v.empty()) { std::memcpy(w->data(), v.data(), v.size() * sizeof(T)); }
        return std::span<const std::uint32_t>(*w);
    }
    struct Skinned { const Mesh* mesh; const Mat4* joints; std::size_t slot; };
    std::vector<Skinned> m_skinned;                  ///< this frame's skinned meshes (shadow + lit pass share one)
    std::vector<Vec3> m_skinPos, m_skinNrm, m_skinTan; ///< scratch: skinned source vertices
    std::uint64_t m_frame = 0;      ///< (counts recorded views)
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> m_radianceWords;
    /// Radiance sweeping: the cells each placed mesh fills (triangle-exact), by (mesh, version, world, grid) - static
    /// scenery is voxelised once; cleared when it grows past a bound (moving objects add an entry per pose).
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_radianceVoxels; ///< radiance sweeping: per view target, this frame's grid input (kept until the frame is sent)
    struct RtCache { std::uint64_t hash = 0, version = 0, builtFrame = 0; gfx::RtScene scene; std::vector<std::uint32_t> info, emissive; std::vector<TextureId> textures; }; // (emissive: 12 words a triangle - emission, texture; uv0, uv1; uv2)
    RtCache m_rt; ///< the ray-traced view's BVH (RayTracingSettings)
    struct PathState { std::uint64_t hash = 0; std::uint32_t samples = 0; std::vector<std::uint32_t> lights; }; // (lights: the frame's light buffer - Storage keeps no copy)
    std::map<std::uint32_t, PathState> m_paths; ///< per render target: path-traced accumulation (RayTracingSettings::pathTrace)
    std::array<gfx::Image, 4> m_pathFeatures{}; ///< this frame's RayTracingSettings::pathFeatures images (invalid: none)
public:
    /// This frame's path-tracer feature image `i` (0 albedo + roughness, 1 normal + distance, 2 direct light + metallic,
    /// 3 world position + 1 (0: sky);
    /// RayTracingSettings::pathFeatures); invalid when none were made. Valid until the frame ends.
    gfx::Image PathFeature(std::size_t i) const { return i < m_pathFeatures.size() ? m_pathFeatures[i] : gfx::Image{}; }
    /// Frames accumulated in a target's path-traced image (0: none yet / restarted).
    std::uint32_t PathSamples(std::uint32_t target) const { const auto it = m_paths.find(target); return it == m_paths.end() ? 0 : it->second.samples; }
private:
    std::uint64_t m_frameCount = 0; ///< frames (EndFrame): particles step once per frame
    std::unordered_map<std::string, std::unique_ptr<gfx::KernelGraph>> m_litPrograms; ///< lit fragment programs by shape (GfxScene3D.cpp LitProgramKey)
    struct ShadowCache {
        std::uint64_t key = 0, frame = 0;
        bool valid = false;
    };
    std::unordered_map<std::uint64_t, ShadowCache> m_shadowCache; ///< per view target << 3 | cascade (0: the single map): what its stored shadow map shows
    struct TaaState { Mat4 previousViewProjection{}; std::uint32_t frames = 0, width = 0, height = 0; };
    std::unordered_map<std::uint32_t, TaaState> m_taau; ///< temporal upscale state per view target (full resolution)
    bool m_upscaleTemporal = false;  ///< RecordScene: leave the TAA resolve to Record's temporal upscale
    std::array<float, 2> m_lastJitter{0, 0}; ///< RecordScene's projection jitter (NDC) this frame
    /// Last frame's motion inputs per view target: draw world matrices (by mesh + its occurrence in the draw order),
    /// view-projection, instance matrices, joints, VAT instance frames.
    struct MotionState {
        std::unordered_map<std::uint64_t, Mat4> worlds;
        Mat4 viewProjection{};
        std::vector<Mat4> instances, joints;
        std::vector<float> instanceFrames;
        std::uint32_t frames = 0;
    };
    std::unordered_map<std::uint32_t, MotionState> m_motion;
    std::unordered_map<std::uint32_t, TaaState> m_taa; ///< per view target: temporal anti-aliasing history
    std::uint32_t m_passes = 0;
};

} // namespace macro::gfx3d
