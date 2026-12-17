// VR lab: one place to test everything the VR path exposes (docs/testing/vr-psvr2-steamvr.md).
//   vr_lab --vr --renderer gfx     a headset through OpenXR on Vulkan (SteamVR, Meta, Monado...)
//   vr_lab --vr --renderer gl      the same on OpenGL (Windows)
//   vr_lab --vr-sim                the desktop simulator (drag to look, arrows walk, PageUp/PageDown height)
// Stations around the start spot (you face -z): ahead a resolution chart and a grey ramp; to the right depth
// markers at 0.5-8 m; to the left a spinning cube and a fast pendulum (judder); behind a table of grabbable cubes.
// Controllers: the MIT models from assets/vr/controllers (by interaction profile), trigger / squeeze bars, a stick
// dot, button lights, and the aim ray. Squeeze near a cube grabs it. Left stick: snap turn 30 degrees. Right A:
// passthrough. Hands, eye gaze, trackers and body joints are drawn when the runtime gives them. Everything the
// runtime reports, and every change (focus, recentre, profile, tracking lost), is logged.
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>
#include "macro/core/Assets.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/render/Model3D.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/vr/IVrSystem.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/models/ModelsModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/PauseMenu.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/vr/OpenXrVr.hpp"
#include "macro/vr/VrModule.hpp"

using namespace macro;

namespace {

Material3D Mat(Color c, float roughness = 0.6f) {
    Material3D m;
    m.baseColor = c, m.roughness = roughness;
    return m;
}

class VrLab final : public IModule {
public:
    std::string_view Name() const override { return "VR lab"; }

    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_r3 = ctx.services->Get<IRenderer3D>();
        m_input = ctx.services->Get<IInput>();
        m_services = ctx.services, m_assets = ctx.assets, m_log = ctx.log;
        if (!m_r2 || !m_r3) { return false; }
        m_cube = m_r3->CreateMesh(MakeBox({1, 1, 1}));
        m_ball = m_r3->CreateMesh(MakeSphere(0.5f, 24, 12));
        m_floor = m_r3->CreateMesh(MakePlane({1, 1}));
        ctx.files->Mount("ctl", std::make_unique<DirectoryMount>("assets/vr/controllers"));
        for (const char* profile : {"generic-trigger-squeeze-thumbstick", "oculus-touch-v3"}) {
            for (const char* side : {"left", "right"}) {
                m_models.push_back(ctx.assets->LoadAsync<Model3D>(std::string("ctl://") + profile + "/" + side + ".glb"));
            }
        }
        for (int i = 0; i < 6; ++i) { m_grabbables.push_back({{-0.3f + 0.12f * float(i % 3), 0.85f, 1.0f + 0.12f * float(i / 3)}, {}, -1}); }
        EngineContext c = ctx;
        ctx.scheduler->Add("VrLab.Frame", Phase::Render, [this, c](World&, const FrameTime& t) { Frame(c, t); }, ctx.owner, -100);
        return true;
    }

    void Shutdown(EngineContext&) override {
        if (m_r3) { m_r3->DestroyMesh(m_cube), m_r3->DestroyMesh(m_ball), m_r3->DestroyMesh(m_floor); }
    }

private:
    struct Grabbable { Vec3 position; Quat orientation; int heldBy; Mat4 offset{}; };

    /// (m_world: the stations' transform - the inverse snap turn - or identity for stage-space things like controllers)
    void Box(Vec3 p, Vec3 size, Color c, Quat q = {}) { m_r3->Draw(m_cube, Mat(c), m_world * Mat4::Trs(p, q, size)); }

    // The test stations (stage space, metres; the player starts at the origin facing -z).
    void DrawStations(double time) {
        m_r3->Draw(m_floor, Mat(Color{0.22f, 0.24f, 0.27f, 1}, 0.9f), m_world * Mat4::Scale({20, 1, 20}));
        for (int i = -5; i <= 5; ++i) { // 1 m grid, the 2 x 2 m play square brighter
            const Color line = std::abs(i) <= 1 ? Color{0.9f, 0.8f, 0.3f, 1} : Color{0.4f, 0.45f, 0.5f, 1};
            Box({float(i), 0.002f, 0}, {0.01f, 0.002f, 10}, line), Box({0, 0.002f, float(i)}, {10, 0.002f, 0.01f}, line);
        }
        // Ahead (-z 1.5 m): a resolution chart - pairs of bars 4, 2, 1 and 0.5 cm wide - and an 8-step grey ramp
        float x = -0.6f;
        for (float w : {0.04f, 0.02f, 0.01f, 0.005f}) {
            for (int b = 0; b < 6; ++b) { Box({x + w * float(b) * 2, 1.5f, -1.5f}, {w, 0.25f, 0.005f}, b % 2 ? Color{0.05f, 0.05f, 0.05f, 1} : Color{0.95f, 0.95f, 0.95f, 1}); }
            x += w * 14 + 0.05f;
        }
        for (int g = 0; g < 8; ++g) { const float v = float(g) / 7.0f; Box({-0.35f + 0.1f * float(g), 1.15f, -1.5f}, {0.09f, 0.09f, 0.01f}, Color{v, v, v, 1}); }
        // Right: depth markers at 0.5, 1, 2, 4, 8 m (stereo and scale), with a 1 m cube and a door at 3 m
        for (float d : {0.5f, 1.0f, 2.0f, 4.0f, 8.0f}) { m_r3->Draw(m_ball, Mat(Color{0.3f, 0.6f, 1, 1}), m_world * Mat4::Trs({d, 1.5f, -0.3f}, {}, {0.1f, 0.1f, 0.1f})); }
        Box({3.0f, 0.5f, 1.5f}, {1, 1, 1}, Color{0.8f, 0.5f, 0.3f, 1});
        Box({3.0f, 1.0f, -1.5f}, {0.9f, 2.0f, 0.05f}, Color{0.5f, 0.35f, 0.25f, 1});
        // Left: a spinning cube and a fast pendulum (judder, frame pacing)
        const float t = float(time);
        Box({-1.5f, 1.4f, -0.5f}, {0.3f, 0.3f, 0.3f}, Color{0.9f, 0.3f, 0.3f, 1}, Quat::AxisAngle(Vec3{0.3f, 1, 0.2f}.Normalized(), t * 2.0f));
        const float swing = std::sin(t * 3.0f) * 1.0f;
        const Vec3 pivot{-1.5f, 2.2f, 0.6f}, bob = pivot + Vec3{std::sin(swing), -std::cos(swing), 0} * 1.0f;
        Box((pivot + bob) * 0.5f, {0.01f, 1.0f, 0.01f}, Color{0.8f, 0.8f, 0.8f, 1}, Quat::AxisAngle({0, 0, 1}, swing));
        m_r3->Draw(m_ball, Mat(Color{1, 0.85f, 0.2f, 1}), m_world * Mat4::Trs(bob, {}, {0.12f, 0.12f, 0.12f}));
        // Behind (+z): a table with grabbable cubes
        Box({0, 0.375f, 1.1f}, {0.8f, 0.75f, 0.5f}, Color{0.45f, 0.35f, 0.25f, 1});
        for (const Grabbable& g : m_grabbables) { Box(g.position, {0.08f, 0.08f, 0.08f}, g.heldBy >= 0 ? Color{0.3f, 1, 0.4f, 1} : Color{0.3f, 0.7f, 1, 1}, g.orientation); }
    }

    const Model3D* ControllerModel(VrHand hand) const {
        const std::string_view profile = m_vr->ControllerModel(hand).profile;
        const std::size_t set = profile.find("oculus") != std::string_view::npos || profile.find("meta") != std::string_view::npos ? 2 : 0;
        const auto& h = m_models[set + (hand == VrHand::Right ? 1 : 0)];
        return m_assets->State(h.id) == AssetState::Loaded ? m_assets->Get(h) : nullptr;
    }

    void DrawControllers() {
        for (VrHand hand : {VrHand::Left, VrHand::Right}) {
            const VrController c = m_vr->Controller(hand);
            if (!c.active) { continue; }
            if (const Model3D* model = ControllerModel(hand)) {
                model->Draw(*m_r3, c.grip.Matrix());
            } else {
                Box(c.grip.position, {0.04f, 0.04f, 0.1f}, Color{0.6f, 0.6f, 0.6f, 1}, c.grip.orientation);
            }
            const Mat4 g = c.grip.Matrix();
            auto at = [&](Vec3 local) { return g.TransformPoint(local); };
            const float side = hand == VrHand::Left ? -1.0f : 1.0f;
            // value bars beside the controller: trigger (red), squeeze (green); a stick dot; button lights
            Box(at({side * 0.06f, 0.02f, 0.02f - 0.03f * c.trigger}), {0.008f, 0.008f, 0.005f + 0.06f * c.trigger}, Color{1, 0.2f, 0.2f, 1}, c.grip.orientation);
            Box(at({side * 0.075f, 0.02f, 0.02f - 0.03f * c.squeeze}), {0.008f, 0.008f, 0.005f + 0.06f * c.squeeze}, Color{0.2f, 1, 0.2f, 1}, c.grip.orientation);
            Box(at({c.stick.x * 0.02f, 0.06f, -c.stick.y * 0.02f}), {0.008f, 0.008f, 0.008f}, Color{1, 1, 0.3f, 1}, c.grip.orientation);
            const std::uint32_t bits[] = {kVrButtonA, kVrButtonB, kVrButtonStick, kVrButtonMenu};
            for (int b = 0; b < 4; ++b) {
                const bool on = (c.buttons & bits[b]) != 0;
                Box(at({-0.015f + 0.01f * float(b), 0.075f, 0.03f}), {0.007f, 0.007f, 0.007f}, on ? Color{1, 1, 1, 1} : Color{0.15f, 0.15f, 0.2f, 1}, c.grip.orientation);
            }
            const Vec3 forward = c.aim.orientation.Rotate({0, 0, -1});
            Box(c.aim.position + forward * 1.0f, {0.002f, 0.002f, 2.0f}, Color{0.3f, 0.8f, 1.0f, 1}, c.aim.orientation);
        }
    }

    void DrawTracking() {
        for (VrHand hand : {VrHand::Left, VrHand::Right}) {
            const VrHandSkeleton s = m_vr->HandSkeleton(hand);
            if (!s.active) { continue; }
            for (std::size_t j = 0; j < kVrHandJoints; ++j) {
                const float r = std::max(s.radii[j], 0.004f) * 1.6f;
                Box(s.joints[j].position, {r, r, r}, Color{1, 0.85f, 0.6f, 1}, s.joints[j].orientation);
            }
        }
        const VrEyes eyes = m_vr->Eyes();
        if (eyes.active) { m_r3->Draw(m_ball, Mat(Color{1, 1, 0, 1}), Mat4::Trs(eyes.gaze.position + eyes.gaze.orientation.Rotate({0, 0, -2}), {}, {0.04f, 0.04f, 0.04f})); }
        for (const VrTracker& t : m_vr->Trackers()) {
            Box(t.pose.position, {0.07f, 0.03f, 0.07f}, IsBodyRole(t.role) ? Color{1, 0.5f, 0.1f, t.active ? 1.0f : 0.4f} : Color{0.7f, 0.3f, 1, 1}, t.pose.orientation);
        }
        const VrBody body = m_vr->Body();
        for (std::size_t j = 0; j < kVrBodyJoints; ++j) {
            if (j == std::size_t(VrBodyJoint::Head) || !body.tracked[j]) { continue; }
            Box(body.joints[j].position, {0.05f, 0.05f, 0.05f}, Color{0.2f, 1, 0.3f, 1}, body.joints[j].orientation);
        }
    }

    void Input(const EngineContext& ctx) {
        for (int h = 0; h < 2; ++h) {
            const VrHand hand = h ? VrHand::Right : VrHand::Left;
            const VrController c = m_vr->Controller(hand);
            if (c.active != m_wasActive[h]) { ctx.log->Info("VrLab", "{} controller {}", h ? "right" : "left", c.active ? "tracked" : "lost"); }
            m_wasActive[h] = c.active;
            const std::string profile(m_vr->ControllerModel(hand).profile);
            if (profile != m_profile[h]) { ctx.log->Info("VrLab", "{} interaction profile: {}", h ? "right" : "left", profile.empty() ? "(none)" : profile); }
            m_profile[h] = profile;
            // grab: squeeze within 10 cm of a free cube; release below 0.3
            const Mat4 world = m_rig * c.grip.Matrix();
            const Vec3 hold = world.TransformPoint({});
            for (Grabbable& g : m_grabbables) {
                if (g.heldBy == h && (!c.active || c.squeeze < 0.3f)) { g.heldBy = -1; }
                if (g.heldBy < 0 && c.active && c.squeeze > 0.6f && !m_holding[h] && (g.position - hold).Length() < 0.1f) {
                    g.heldBy = h, g.offset = world.Inverse() * Mat4::Trs(g.position, g.orientation, {1, 1, 1});
                }
                if (g.heldBy == h) {
                    const Mat4 m = world * g.offset;
                    g.position = m.TransformPoint({});
                    g.orientation = m_rigTurn * c.grip.orientation; // (approximate: the grab keeps position exactly)
                }
            }
            m_holding[h] = false;
            for (const Grabbable& g : m_grabbables) { m_holding[h] = m_holding[h] || g.heldBy == h; }
        }
        const VrController left = m_vr->Controller(VrHand::Left), right = m_vr->Controller(VrHand::Right);
        const int turn = left.active ? (left.stick.x > 0.7f ? 1 : left.stick.x < -0.7f ? -1 : 0) : 0; // snap turn
        if (turn != 0 && m_lastTurn == 0) {
            m_yaw -= float(turn) * 0.5235988f;
            ctx.log->Info("VrLab", "snap turn {}", turn > 0 ? "right" : "left");
        }
        m_lastTurn = turn;
        const bool a = right.active && (right.buttons & kVrButtonA);
        if (a && !m_aDown) {
            const VrBlendMode next = m_vr->BlendMode() == VrBlendMode::Opaque ? VrBlendMode::AlphaBlend : VrBlendMode::Opaque;
            ctx.log->Info("VrLab", "passthrough {}", m_vr->SetBlendMode(next) ? (next == VrBlendMode::Opaque ? "off" : "on") : "not supported by this headset/runtime");
        }
        m_aDown = a;
    }

    void Frame(const EngineContext& ctx, const FrameTime& t) {
        m_time += t.unscaledDeltaTime;
        if (!m_vr && m_services) { m_vr = m_services->Get<IVrSystem>(); }
        if (!m_vr || !m_vr->Available()) {
            if (!m_warned) { ctx.log->Warn("VrLab", "no VR system: start with --vr (headset) or --vr-sim (desktop simulator)"), m_warned = true; }
            return;
        }
        if (!m_started) {
            m_started = true;
            const VrSystemInfo info = m_vr->Info();
            const std::array<int, 2> size = m_vr->RecommendedEyeSize();
            ctx.log->Info("VrLab", "VR: {} on {}; eye {}x{}; hands {}, body {}, eyes {}, passthrough {}", info.system, info.runtime, size[0], size[1], info.handTracking,
                          info.bodyTracking, info.eyeTracking, info.passthrough);
            for (TextureId& e : m_eyes) { e = m_r3->CreateViewTarget(size[0], size[1]); }
        }
        if (m_vr->BackendName() == "simulator" && m_input) {
            if (m_input->IsMouseDown(MouseButton::Left)) {
                const Vec2 d = m_input->MouseDelta();
                m_simYaw -= d.x * 0.006f, m_simPitch = std::clamp(m_simPitch - d.y * 0.006f, -1.4f, 1.4f);
            }
            const Vec3 forward = Quat::AxisAngle({0, 1, 0}, m_simYaw).Rotate({0, 0, -1}), rightDir{-forward.z, 0, forward.x};
            auto key = [&](Key k) { return m_input->IsKeyDown(k) ? 1.0f : 0.0f; };
            const float step = 1.5f * t.unscaledDeltaTime;
            m_simPos += (forward * (key(Key::Up) - key(Key::Down)) + rightDir * (key(Key::Right) - key(Key::Left))) * step;
            m_simPos.y = std::clamp(m_simPos.y + (key(Key::PageUp) - key(Key::PageDown)) * step, 0.3f, 2.5f);
            static_cast<SimulatorVr*>(m_vr)->SetHeadPose({m_simPos, Quat::AxisAngle({0, 1, 0}, m_simYaw) * Quat::AxisAngle({1, 0, 0}, m_simPitch)});
        }
        m_rigTurn = Quat::AxisAngle({0, 1, 0}, m_yaw);
        m_rig = Mat4::Rotation(m_rigTurn);
        const VrFrame frame = m_vr->BeginFrame();
        if (frame.focused != m_focused) { ctx.log->Info("VrLab", "focus {}", frame.focused ? "back (input on)" : "lost (a system menu is open: input off)"); }
        m_focused = frame.focused;
        if (frame.recentered) { ctx.log->Info("VrLab", "recentred ({} so far)", ++m_recentres); }
        if (frame.shouldRender != m_rendering) { ctx.log->Info("VrLab", "rendering {}", frame.shouldRender ? "on" : "off (headset off or app hidden)"); }
        m_rendering = frame.shouldRender;
        if (frame.focused) { Input(ctx); }
        if (frame.shouldRender) {
            // (the stations turn with snap turn: the world is drawn through the inverse rig turn)
            const Mat4 worldTurn = m_rig.Inverse();
            RecordEyes(*m_r3, frame, m_vr->BlendMode(), std::span<const TextureId, 2>(m_eyes), 0.05f, 100.0f, Color{0.11f, 0.15f, 0.2f, 1}, [&](int, const Mat4&) {
                m_world = worldTurn;
                DrawStations(m_time);
                m_world = Mat4::Identity();
                DrawControllers();
                DrawTracking();
            });
            m_vr->EndFrame(m_eyes);
        } else {
            m_vr->EndFrame({});
        }
        SpriteDraw sprite; // the desktop window mirrors the left eye
        sprite.texture = m_eyes[0], sprite.space = DrawSpace::Canvas, sprite.transform.position = {0.5f, 0.5f}, sprite.size = {1.0f, 1.0f}, sprite.layer = -30000;
        m_r2->DrawSprite(sprite);
        if ((m_frames++ % 600) == 0 && m_frames > 1) { // every ~10 s: the 3D stats (frame-time drift shows in SteamVR's graph)
            const Stats3D s = m_r3->LastStats();
            ctx.log->Info("VrLab", "drawn {} objects; {:.1f} s running", s.drawn, m_time);
        }
    }

    IRenderer2D* m_r2 = nullptr;
    IRenderer3D* m_r3 = nullptr;
    IInput* m_input = nullptr;
    IVrSystem* m_vr = nullptr;
    ServiceRegistry* m_services = nullptr;
    AssetManager* m_assets = nullptr;
    Logger* m_log = nullptr;
    MeshId m_cube{}, m_ball{}, m_floor{};
    std::vector<Model3DHandle> m_models; ///< generic left/right, touch left/right
    std::array<TextureId, 2> m_eyes{};
    std::vector<Grabbable> m_grabbables;
    Mat4 m_rig = Mat4::Identity(), m_world = Mat4::Identity();
    Quat m_rigTurn{};
    float m_yaw = 0, m_simYaw = 0, m_simPitch = 0;
    Vec3 m_simPos{0, 1.6f, 0};
    double m_time = 0;
    std::uint64_t m_frames = 0;
    int m_lastTurn = 0, m_recentres = 0;
    std::array<bool, 2> m_wasActive{}, m_holding{};
    std::array<std::string, 2> m_profile{};
    bool m_started = false, m_warned = false, m_focused = true, m_rendering = false, m_aDown = false;
};

} // namespace

int main(int argc, char** argv) {
    EngineConfig config;
    config.appName = "VR lab";
    int vr = 0; // 1 = OpenXR, 2 = simulator
    std::vector<char*> rest = {argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--vr") { vr = 1; } else if (a == "--vr-sim") { vr = 2; } else { rest.push_back(argv[i]); }
    }
    const CommandLineResult cli = ParseCommandLine(static_cast<int>(rest.size()), rest.data(), config);
    if (cli.action == CommandLineResult::Action::Error) { std::fprintf(stderr, "vr_lab: %s\n", cli.message.c_str()); return 2; }
    if (cli.action != CommandLineResult::Action::Run) { std::printf("%s", cli.message.c_str()); return 0; }
    if (vr == 0) { vr = 2, std::fprintf(stderr, "VR lab: no --vr given, using the desktop simulator (--vr-sim)\n"); }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<ModelsModule>());
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ui::PauseMenuModule>());
    engine.AddModule(std::make_unique<VrLab>());
    if (vr == 1) { // before engine.Initialize: with Vulkan the runtime picks the GPU and extensions the renderer uses
        auto xr = std::make_unique<OpenXrVr>(config.renderer == "gl" ? OpenXrVr::Graphics::OpenGL : OpenXrVr::Graphics::Vulkan);
        if (!xr->Available()) { std::fprintf(stderr, "VR: %s (continuing with the simulator)\n", std::string(xr->LastError()).c_str()), vr = 2; }
        else { engine.AddModule(std::make_unique<VrModule>(std::move(xr))); }
    }
    if (vr == 2) { engine.AddModule(std::make_unique<VrModule>()); }
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
