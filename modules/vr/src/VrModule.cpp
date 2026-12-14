#include "macro/vr/VrModule.hpp"

#include "macro/core/Log.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/render/IRenderHooks.hpp"

namespace macro {

// ---- SimulatorVr ---------------------------------------------------------------------------------------------

bool SimulatorVr::SetBlendMode(VrBlendMode mode) {
    if (!Supports(mode)) { return false; }
    m_mode = mode;
    return true;
}

VrFrame SimulatorVr::BeginFrame() {
    VrFrame f;
    f.shouldRender = true;
    f.head = m_head;
    f.predictedSeconds = m_seconds;
    f.eyes = EyesNow();
    return f;
}

std::array<VrEye, 2> SimulatorVr::EyesNow() const {
    std::array<VrEye, 2> out{};
    const float tanHalf = float(m_eyeWidth) / float(std::max(m_eyeHeight, 1)); // 90 degrees vertical, square pixels
    const VrFov fov{-std::atan(tanHalf), std::atan(tanHalf), 0.7853982f, -0.7853982f};
    for (int eye = 0; eye < 2; ++eye) { // eyes sit half the eye distance either side of the head, along its x axis
        const Vec3 offset = m_head.orientation.Rotate({(eye == 0 ? -0.5f : 0.5f) * m_ipd, 0, 0});
        out[std::size_t(eye)] = {{m_head.position + offset, m_head.orientation}, fov};
    }
    return out;
}

void SimulatorVr::EndFrame(std::span<const TextureId> eyeImages) {
    m_last = {};
    for (std::size_t i = 0; i < eyeImages.size() && i < 2; ++i) { m_last[i] = eyeImages[i]; }
    ++m_frames, m_seconds += 1.0 / 90.0; // a 90 Hz headset
}

VrController SimulatorVr::Controller(VrHand hand) const {
    VrController c = m_controllers[hand == VrHand::Left ? 0 : 1];
    if (!c.active) { // held 40 cm in front, 20 cm either side, 30 cm below the head
        c.grip.position = m_head.position + m_head.orientation.Rotate({hand == VrHand::Left ? -0.2f : 0.2f, -0.3f, -0.4f});
        c.grip.orientation = m_head.orientation, c.aim = c.grip, c.active = true;
    }
    return c;
}

VrBody SimulatorVr::Body() const {
    const VrController l = Controller(VrHand::Left), r = Controller(VrHand::Right);
    return SolveBody(m_head, &l.grip, &r.grip, m_trackers, m_height);
}

VrEyes SimulatorVr::Eyes() const {
    if (m_eyes.active) { return m_eyes; }
    VrEyes e;
    e.active = true, e.gaze = m_head;
    const auto eyes = EyesNow();
    e.eye = {eyes[0].pose, eyes[1].pose};
    e.pupilMillimetres = {3.5f, 3.5f};
    return e;
}

// ---- VrModule ------------------------------------------------------------------------------------------------

bool VrModule::Initialize(EngineContext& ctx) {
    ctx.services->Provide<IVrSystem>(m_system.get(), ctx.owner);
    ctx.log->Info("VR", "Backend: {} ({})", m_system->BackendName(), m_system->Available() ? "headset ready" : "no headset");
    return true;
}

void VrModule::Shutdown(EngineContext& ctx) { ctx.services->Revoke<IVrSystem>(); }

void VrModule::EndFrame(EngineContext& ctx) {
    // Runs before the render module's EndFrame (modules end in reverse order), so the hook joins this frame.
    if (auto* hooks = ctx.services->Get<IRenderHooks>()) {
        IVrSystem* system = m_system.get();
        hooks->BeforeExecute([system](IRenderDevice& device) { system->BeforeRenderThread(device); });
        hooks->AfterExecute([system](IRenderDevice& device) { system->OnRenderThread(device); });
    }
}

} // namespace macro
