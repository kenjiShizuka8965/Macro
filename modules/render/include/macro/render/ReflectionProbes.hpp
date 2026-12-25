#pragma once
// Local reflection probes: capture what the scene looks like from a point (six 90-degree views through the 3D
// renderer, read back), bake it like a sky (BakeEnvironment's prefiltered reflection atlas) and hand the probes to
// each view, where surfaces inside a probe's box reflect it box-projected and take their ambient light from it
// (View3D::probes; gfx renderer). Capture again when the room changes (a door opens, lights switch).
//
//   ReflectionProbes probes(r3);
//   const int hall = probes.Add({0, 1.5f, 0}, {{-10, 0, -8}, {10, 5, 8}});
//   probes.Capture(hall, [&](IRenderer3D& r) { DrawStaticScene(r); });  // between frames, or in your Render phase
//   ... each frame: probes.Update();  r3.BeginView(...);  probes.Apply();  ... draws ...  r3.EndView();
#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "macro/core/SpinLock.hpp"
#include "macro/core/render/Render3D.hpp"

namespace macro {

/// Destroy it before the renderer it was made with (it frees its textures there).
class ReflectionProbes {
public:
    explicit ReflectionProbes(IRenderer3D& renderer) : m_renderer(renderer) {}
    ~ReflectionProbes();
    ReflectionProbes(const ReflectionProbes&) = delete;
    ReflectionProbes& operator=(const ReflectionProbes&) = delete;

    /// A probe captured at `position`, shading what is inside `box` (fading over `blend` metres at its faces).
    int Add(Vec3 position, const Aabb& box, float blend = 1.0f, float intensity = 1.0f);
    /// Records the six capture views now (each draws through `drawScene`); the probe is ready some frames later.
    /// Faces are `faceSize` pixels square; the captured light is linear (no tone mapping).
    void Capture(int probe, const std::function<void(IRenderer3D&)>& drawScene, int faceSize = 128);
    /// Bakes captures that have arrived (CPU: the atlas, then one texture upload). Call once a frame.
    void Update();
    /// The ready probes, for the view being recorded (between BeginView and EndView).
    void Apply();
    bool Ready(int probe) const;
    std::size_t Count() const { return m_probes.size(); }
    /// The probe's baked equirect picture (64 x 32 linear RGBA), for tests and debug views.
    const std::vector<float>& Small(int probe) const;

private:
    struct Pending {
        int faceSize = 0;
        std::array<std::vector<float>, 6> faces;
        int arrived = 0;
        std::array<TextureId, 6> targets{};
    };
    struct Probe {
        ReflectionProbe3D data;
        std::shared_ptr<Pending> pending;
        std::vector<float> small;
        bool ready = false;
    };
    IRenderer3D& m_renderer;
    std::vector<Probe> m_probes;
    std::vector<ReflectionProbe3D> m_applied;
    mutable SpinLock m_lock; ///< (readbacks may arrive on the render thread)
};

} // namespace macro
