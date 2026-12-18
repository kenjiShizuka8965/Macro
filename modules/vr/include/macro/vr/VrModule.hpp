#pragma once
// VR module: provides the IVrSystem service. Backends: SimulatorVr (desktop: a head you move from code or the
// keyboard/mouse, no headset; for development and tests); OpenXR next (TODO). Add it only to apps with VR scenes.

#include <memory>
#include <vector>

#include "macro/core/Module.hpp"
#include "macro/core/vr/IVrSystem.hpp"

namespace macro {

/// The desktop simulator: a standing head (1.7 m) with a 64 mm eye distance and a symmetric 90 degree view per eye;
/// controllers held in front. Supports Opaque and AlphaBlend (the "passthrough" is whatever the app composites
/// behind the eyes on the desktop mirror).
class SimulatorVr final : public IVrSystem {
public:
    std::string_view BackendName() const override { return "simulator"; }
    VrSystemInfo Info() const override { return {"simulator", "Simulated headset", 0, 90.0f, true, true, true, false, true, true}; }
    /// Gaze straight ahead from between the eyes unless set; the face is neutral unless set.
    VrEyes Eyes() const override;
    VrFace Face() const override { return m_face; }
    void SetEyes(const VrEyes& eyes) { m_eyes = eyes; }
    void SetFace(const VrFace& face) { m_face = face; }
    VrControllerModel ControllerModel(VrHand) const override { return {"/interaction_profiles/khr/simple_controller", {}}; }
    bool Available() const override { return true; }
    std::array<int, 2> RecommendedEyeSize() const override { return {m_eyeWidth, m_eyeHeight}; }
    bool Supports(VrBlendMode mode) const override { return mode != VrBlendMode::Additive; }
    bool SetBlendMode(VrBlendMode mode) override;
    VrBlendMode BlendMode() const override { return m_mode; }
    VrFrame BeginFrame() override;
    void EndFrame(std::span<const TextureId> eyeImages) override;
    bool SetInsetLayer(const VrInsetLayer&) override { return true; } ///< (the app mirrors it on the desktop)
    VrController Controller(VrHand hand) const override;
    VrHandSkeleton HandSkeleton(VrHand hand) const override { return m_hands[hand == VrHand::Left ? 0 : 1]; }
    std::span<const VrTracker> Trackers() const override { return m_trackers; }
    /// SolveBody from the head, the controllers and the body trackers (height: SetUserHeight).
    VrBody Body() const override;

    /// Simulated trackers (body or environment), replacing the previous set.
    void SetTrackers(std::span<const VrTracker> trackers) { m_trackers.assign(trackers.begin(), trackers.end()); }
    void SetHandSkeleton(VrHand hand, const VrHandSkeleton& skeleton) { m_hands[hand == VrHand::Left ? 0 : 1] = skeleton; }
    void SetUserHeight(float metres) { m_height = metres; }
    void SetHeadPose(const VrPose& head) { m_head = head; }
    void SetEyeDistance(float metres) { m_ipd = metres; }
    void SetEyeSize(int width, int height) { m_eyeWidth = width, m_eyeHeight = height; }
    void SetController(VrHand hand, const VrController& state) { m_controllers[hand == VrHand::Left ? 0 : 1] = state; }
    /// The images the app submitted last (a desktop mirror draws them side by side).
    std::array<TextureId, 2> LastImages() const { return m_last; }
    std::uint64_t FrameCount() const { return m_frames; }

private:
    std::array<VrEye, 2> EyesNow() const;
    VrPose m_head{{0, 1.7f, 0}, {}};
    float m_ipd = 0.064f;
    int m_eyeWidth = 1440, m_eyeHeight = 1584; // Quest 3-like per-eye size
    VrBlendMode m_mode = VrBlendMode::Opaque;
    std::array<VrController, 2> m_controllers{};
    std::array<VrHandSkeleton, 2> m_hands{};
    std::vector<VrTracker> m_trackers;
    float m_height = 1.75f;
    VrEyes m_eyes{};
    VrFace m_face{};
    std::array<TextureId, 2> m_last{};
    std::uint64_t m_frames = 0;
    double m_seconds = 0;
};

class VrModule final : public IModule {
public:
    explicit VrModule(std::unique_ptr<IVrSystem> system = std::make_unique<SimulatorVr>()) : m_system(std::move(system)) {}
    std::string_view Name() const override { return "VR"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    void EndFrame(EngineContext& ctx) override;
    IVrSystem& System() { return *m_system; }

private:
    std::unique_ptr<IVrSystem> m_system;
};

} // namespace macro
