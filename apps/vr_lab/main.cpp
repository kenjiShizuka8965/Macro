// VR lab: one place to test everything the VR path exposes (docs/testing/vr-psvr2-steamvr.md).
//   vr_lab --vr --renderer gfx     a headset through OpenXR on Vulkan (SteamVR, Meta, Monado...)
//   vr_lab --vr --renderer gl      the same on OpenGL (Windows)
//   vr_lab --vr-sim                the desktop simulator (drag to look, arrows walk, PageUp/PageDown height)
// Stations around the start spot (you face -z): ahead a resolution chart and a grey ramp; to the right depth
// markers at 0.5-8 m; to the left a spinning cube and a fast pendulum (judder); behind a table of grabbable cubes.
// Controllers: the MIT models from assets/vr/controllers (by interaction profile), trigger / squeeze bars, a stick
// dot, button lights, and the aim ray. Squeeze near a cube grabs it. Left stick (menu: Move): walk or teleport, sideways snap turn 30 degrees. Right A:
// passthrough. Hands, eye gaze, trackers and body joints are drawn when the runtime gives them. Everything the
// runtime reports, and every change (focus, recentre, profile, tracking lost), is logged.
// Eye tracking: a gaze ray and dot; the depth spheres and grey-ramp tiles you look at light up red.
// The menu (a panel above the left controller, and text in the desktop window): right stick up / down picks a row,
// right trigger or the stick sideways changes it, right B hides the panel; keys 1-9 change rows 1-9. Rows: foveated
// rendering (off / layered: a sharp window around the gaze over low-resolution eyes, composited by the runtime /
// inset only: just the gaze window), fovea size, periphery resolution, the RT reflections' fovea, RT reflections,
// RT shadows, shadow map, gaze ray, gaze latency compensation. Every change is logged.
// --vr-scale F sets the eye resolution against the runtime's recommendation (default: capped at 2048 px a side).
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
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
#include "macro/core/vr/ControllerAnimator.hpp"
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
#include "macro/core/Format.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/anim/BodyIk.hpp"
#include "macro/core/Profiler.hpp"
#include "macro/core/vr/AimStabilizer.hpp"
#include "macro/core/vr/GazeTest.hpp"
#include "macro/core/vr/GazeTracker.hpp"
#include <algorithm>

using namespace macro;

extern "C" int macro_easy_font_print(float x, float y, char* text, unsigned char color[4], void* vertex_buffer, int vbuf_size); // (render module, stb_easy_font)

namespace {

bool g_rayTracing = true; ///< the renderer traces rays (gfx; not --renderer gl / software)
bool g_glRenderer = false; ///< --renderer gl: foveation is off (its GL compositor path shows stale layers: needs fixing)
float g_handPitch = -40.0f; ///< --hand-pitch: the avatar hands' tilt from a handshake grip (menu: Hand angle)
std::string g_avatar; ///< --avatar: a humanoid glTF driven by the headset and controllers
float g_aimPitch = 0.0f; ///< --aim-pitch: degrees the aim ray tilts down
float g_eyeScale = 0.0f; ///< --vr-scale (0: auto, at most 2048 px a side - PSVR2's panel is 2000 x 2040)

Material3D Mat(Color c, float roughness = 0.6f) {
    Material3D m;
    m.baseColor = c, m.roughness = roughness;
    return m;
}

/// The bundled controller models by interaction profile (assets/vr/controllers, the WebXR input profiles
/// project's models, MIT). The first row whose `in` appears in the runtime's interaction profile wins;
/// empty `in` (the last row) is the fallback for unknown profiles. sony/playstation_vr2_sense_controller:
/// runtimes usually report oculus/touch_controller for the PSVR2 Sense, and no PSVR2 model ships upstream
/// - the generic model shows it (see assets/vr/controllers/README.md).
struct ProfileModel {
    std::string_view in;
    std::string_view folder;
};
constexpr ProfileModel kProfileModels[] = {
    {"/interaction_profiles/valve/index_controller", "valve-index"},
    {"/interaction_profiles/htc/vive_controller", "htc-vive"},
    {"/interaction_profiles/oculus/touch_controller", "oculus-touch-v3"},
    {"/interaction_profiles/meta/touch_controller_plus", "meta-quest-touch-plus"},
    {"/interaction_profiles/meta/touch_pro_controller", "meta-quest-touch-pro"},
    {"/interaction_profiles/bytedance/pico4_controller", "pico-4"},
    {"/interaction_profiles/microsoft/motion_controller", "samsung-odyssey"},
    {"/interaction_profiles/sony/playstation_vr2_sense_controller", "generic-trigger-squeeze-thumbstick"},
    {"", "generic-trigger-squeeze-thumbstick"}, // fallback: any profile without a model of its own
};
constexpr std::size_t kFallbackProfileModel = std::size(kProfileModels) - 1;

class VrLab final : public IModule {
public:
    std::string_view Name() const override { return "VR lab"; }

    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_r3 = ctx.services->Get<IRenderer3D>();
        m_input = ctx.services->Get<IInput>();
        m_services = ctx.services, m_assets = ctx.assets, m_log = ctx.log, m_files = ctx.files;
        if (!m_r2 || !m_r3) { return false; }
        m_cube = m_r3->CreateMesh(MakeBox({1, 1, 1}));
        m_ball = m_r3->CreateMesh(MakeSphere(0.5f, 24, 12));
        m_floor = m_r3->CreateMesh(MakePlane({1, 1}));
        ctx.files->Mount("ctl", std::make_unique<DirectoryMount>("assets/vr/controllers"));
        for (const ProfileModel& row : kProfileModels) { // one load per folder and side (rows share folders)
            const auto seen = [&folders = m_modelFolders](std::string_view folder) {
                return std::find(folders.begin(), folders.end(), folder) != folders.end();
            };
            if (seen(row.folder)) { continue; }
            if (!ctx.files->Exists(Uri(std::string("ctl://") + std::string(row.folder) + "/left.glb"))) { continue; } // htc-vive ships its profile only
            m_modelFolders.push_back(std::string(row.folder));
            for (const char* side : {"left", "right"}) {
                m_models.push_back(ctx.assets->LoadAsync<Model3D>(std::string("ctl://") + std::string(row.folder) + "/" + side + ".glb"));
            }
        }
        if (!g_avatar.empty()) {
            const std::filesystem::path path = PathFromUtf8(g_avatar);
            ctx.files->Mount("avatar", std::make_unique<DirectoryMount>(path.parent_path().empty() ? "." : Utf8FromPath(path.parent_path())));
            m_avatar = ctx.assets->LoadAsync<Model3D>("avatar://" + Utf8FromPath(path.filename()));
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
        m_r3->Draw(m_floor, Mat(Color{0.22f, 0.24f, 0.27f, 1}, m_rt.reflections ? 0.15f : 0.9f), m_world * Mat4::Scale({20, 1, 20}));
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
        for (int g = 0; g < 8; ++g) {
            const float v = float(g) / 7.0f;
            const Vec3 p{-0.35f + 0.1f * float(g), 1.15f, -1.5f};
            Box(p, {0.09f, 0.09f, 0.01f}, Gazed(p, 0.05f) ? Color{1, 0.15f, 0.1f, 1} : Color{v, v, v, 1});
        }
        // Right: depth markers at 0.5, 1, 2, 4, 8 m (stereo and scale), with a 1 m cube and a door at 3 m
        for (float d : {0.5f, 1.0f, 2.0f, 4.0f, 8.0f}) {
            const Vec3 p{d, 1.5f, -0.3f};
            m_r3->Draw(m_ball, Mat(Gazed(p, 0.05f) ? Color{1, 0.15f, 0.1f, 1} : Color{0.3f, 0.6f, 1, 1}), m_world * Mat4::Trs(p, {}, {0.1f, 0.1f, 0.1f}));
        }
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

    /// Whether the gaze (eye tracking) points at a station object at `p` (stage space before the snap turn) of radius r.
    bool Gazed(Vec3 p, float r) const {
        if (!m_gaze.active) { return false; }
        const Vec3 at = m_world.TransformPoint(p) - m_gaze.gaze.position, dir = m_gazeDir;
        const float along = Dot(at, dir);
        return along > 0 && (at - dir * along).Length() < r + along * 0.035f; // (+ ~2 degrees: the tracker's accuracy)
    }

    /// The folder the hand's controller model comes from (kProfileModels: the first row whose `in` appears
    /// in the runtime's interaction profile, else the fallback row).
    std::string_view ControllerFolder(VrHand hand) const {
        const std::string_view profile = m_vr->ControllerModel(hand).profile;
        for (std::size_t i = 0; i < kFallbackProfileModel; ++i) {
            if (profile.find(kProfileModels[i].in) != std::string_view::npos) { return kProfileModels[i].folder; }
        }
        return kProfileModels[kFallbackProfileModel].folder;
    }

    /// The hand's controller model, posed by the animator in DrawControllers (mutable: the animator writes
    /// the nodes' TRS into the model's data). Falls back to the generic model when the profile's own folder
    /// has none (htc-vive ships its profile only).
    Model3D* ControllerModel(VrHand hand) {
        const std::string_view folder = ControllerFolder(hand);
        if (Model3D* model = LoadedModel(folder, hand)) { return model; }
        const std::string_view fallback = kProfileModels[kFallbackProfileModel].folder;
        return folder == fallback ? nullptr : LoadedModel(fallback, hand);
    }

    Model3D* LoadedModel(std::string_view folder, VrHand hand) {
        for (std::size_t i = 0; i < m_modelFolders.size(); ++i) {
            if (m_modelFolders[i] != folder) { continue; }
            const auto& h = m_models[i * 2 + (hand == VrHand::Right ? 1 : 0)];
            if (m_assets->State(h.id) == AssetState::Loaded) { return m_assets->Get(h); }
        }
        return nullptr;
    }

    /// Re-parses the hand's animator when the controller's model folder changed (a controller swap); the
    /// profile.json sits next to the model. No profile.json: the parts keep the bind pose.
    void UpdateControllerAnimator(VrHand hand, const gltf::Model& model) {
        const std::size_t h = hand == VrHand::Right ? 1 : 0;
        const std::string folder(ControllerFolder(hand));
        if (folder == m_animatorFolder[h]) { return; }
        m_animatorFolder[h] = folder;
        m_animators[h] = ControllerAnimator{};
        const auto bytes = m_files->ReadBytes(Uri("ctl://" + folder + "/profile.json"));
        if (!bytes) { return; }
        const Json profile = Json::Parse(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
        std::string error;
        if (!m_animators[h].Parse(profile, model, hand, &error)) { m_log->Info("VrLab", "{} animator: {}", h ? "right" : "left", error); }
    }

    void DrawControllers() {
        for (VrHand hand : {VrHand::Left, VrHand::Right}) {
            const VrController c = m_vr->Controller(hand);
            if (!c.active) { continue; }
            if (Model3D* model = ControllerModel(hand)) {
                UpdateControllerAnimator(hand, model->data);
                ControllerAnimator& animator = m_animators[hand == VrHand::Right ? 1 : 0];
                if (animator.Parsed()) { animator.Animate(model->data, c); }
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
            // the aim ray, held still through trigger pulls (the wrist kicks it up as the click lands); while held,
            // a dim ray shows the live pose it ignores
            AimStabilizer& stabilizer = m_aim[hand == VrHand::Right ? 1 : 0];
            stabilizer.settings().pitchOffsetDeg = g_aimPitch;
            const Quat ray = m_stabilize ? stabilizer.Update(m_time, c.aim.orientation, c.trigger) : c.aim.orientation;
            Box(c.aim.position + ray.Rotate({0, 0, -1}) * 1.0f, {0.002f, 0.002f, 2.0f}, Color{0.3f, 0.8f, 1.0f, 1}, ray);
            if (m_stabilize && stabilizer.Holding()) {
                Box(c.aim.position + c.aim.orientation.Rotate({0, 0, -1}) * 0.5f, {0.001f, 0.001f, 1.0f}, Color{0.3f, 0.3f, 0.35f, 1}, c.aim.orientation);
            }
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
        if (m_gaze.active && m_gazeRay) { // a thin ray from below the eyes (so it does not fill the view) and a dot 2 m out
            const Vec3 dir = m_gazeDir;
            m_r3->Draw(m_ball, Mat(Color{1, 1, 0, 1}), Mat4::Trs(m_gaze.gaze.position + dir * 2.0f, {}, {0.03f, 0.03f, 0.03f}));
            const Vec3 from = m_gaze.gaze.position + Vec3{0, -0.025f, 0} + dir * 0.45f, to = m_gaze.gaze.position + dir * 2.0f; // (starts just below the line of sight)
            for (int i = 0; i <= 16; ++i) { // a dotted line
                const Vec3 p = from + (to - from) * (float(i) / 16.0f);
                m_r3->Draw(m_ball, Mat(Color{1, 1, 0.2f, 1}), Mat4::Trs(p, {}, {0.006f, 0.006f, 0.006f}));
            }
        }
        for (const VrTracker& t : m_vr->Trackers()) {
            Box(t.pose.position, {0.07f, 0.03f, 0.07f}, IsBodyRole(t.role) ? Color{1, 0.5f, 0.1f, t.active ? 1.0f : 0.4f} : Color{0.7f, 0.3f, 1, 1}, t.pose.orientation);
        }
        const VrBody body = m_vr->Body();
        for (std::size_t j = 0; j < kVrBodyJoints; ++j) {
            if (j == std::size_t(VrBodyJoint::Head) || !body.tracked[j]) { continue; }
            Box(body.joints[j].position, {0.05f, 0.05f, 0.05f}, Color{0.2f, 1, 0.3f, 1}, body.joints[j].orientation);
        }
    }

    /// Where the head is in the world (the rig moves and turns the stage in it).
    Vec3 HeadInWorld() const { return m_rig.TransformPoint(m_head.position); }

    /// Left stick (menu row "Move"): sideways snap-turns 30 degrees about the head in every mode. Walk: forward / back
    /// along where the head looks, 1.5 m/s at full tilt. Teleport: push forward to aim an arc from the left controller,
    /// let go to land on the floor where it ends (the head's spot moves there).
    void Locomotion(const EngineContext& ctx, const VrController& left, float dt) {
        const bool aiming = m_locomotion == 2 && left.active && left.stick.y > 0.6f;
        const int turn = left.active && !aiming && !m_teleportAiming ? (left.stick.x > 0.7f ? 1 : left.stick.x < -0.7f ? -1 : 0) : 0;
        if (turn != 0 && m_lastTurn == 0) {
            const Vec3 head = HeadInWorld();
            m_yaw -= float(turn) * 0.5235988f;
            const Quat q = Quat::AxisAngle({0, 1, 0}, m_yaw); // keep the head where it is: turn about it, not the stage centre
            m_move = head - q.Rotate(m_head.position), m_move.y = 0;
            ctx.log->Info("VrLab", "snap turn {}", turn > 0 ? "right" : "left");
        }
        m_lastTurn = turn;
        if (m_locomotion == 1 && left.active && std::abs(left.stick.y) > 0.15f) {
            Vec3 f = m_rigTurn.Rotate(m_head.orientation.Rotate({0, 0, -1}));
            f.y = 0;
            if (f.Length() > 1e-3f) {
                const float tilt = (std::abs(left.stick.y) - 0.15f) / 0.85f * (left.stick.y > 0 ? 1.0f : -1.0f);
                m_move = m_move + f.Normalized() * (tilt * 1.5f * dt);
            }
        }
        if (aiming) { // the arc: 7 m/s along the aim ray, falling at 9.8 m/s^2, until it reaches the floor (or 1.5 s)
            const Vec3 o = m_rig.TransformPoint(left.aim.position), v0 = m_rigTurn.Rotate(left.aim.orientation.Rotate({0, 0, -1})) * 7.0f;
            m_arc.clear(), m_teleportValid = false;
            Vec3 p = o;
            for (int i = 1; i <= 75; ++i) {
                const float t = float(i) * 0.02f;
                const Vec3 next = o + v0 * t + Vec3{0, -4.9f * t * t, 0};
                if (next.y <= 0) {
                    const float k = p.y / std::max(p.y - next.y, 1e-6f);
                    m_teleportTarget = p + (next - p) * k, m_teleportTarget.y = 0;
                    m_teleportValid = std::abs(m_teleportTarget.x) < 10 && std::abs(m_teleportTarget.z) < 10; // on the floor
                    m_arc.push_back(m_teleportTarget);
                    break;
                }
                m_arc.push_back(next), p = next;
            }
        } else if (m_teleportAiming) { // released: jump
            if (m_teleportValid) {
                const Vec3 head = HeadInWorld();
                m_move = m_move + Vec3{m_teleportTarget.x - head.x, 0, m_teleportTarget.z - head.z};
                ctx.log->Info("VrLab", "teleport to ({:.1f}, {:.1f})", m_teleportTarget.x, m_teleportTarget.z);
            }
            m_arc.clear(), m_teleportValid = false;
        }
        m_teleportAiming = aiming;
    }

    /// The teleport arc and its landing ring (world space: drawn through m_world = the inverse rig).
    void DrawLocomotion() {
        if (m_arc.empty()) { return; }
        const Color c = m_teleportValid ? Color{0.3f, 0.8f, 1, 1} : Color{1, 0.3f, 0.2f, 1};
        for (const Vec3& p : m_arc) { Box(p, {0.012f, 0.012f, 0.012f}, c); }
        if (m_teleportValid) {
            for (int i = 0; i < 16; ++i) {
                const float a = float(i) * 0.3926991f;
                Box(m_teleportTarget + Vec3{std::cos(a) * 0.3f, 0.01f, std::sin(a) * 0.3f}, {0.04f, 0.01f, 0.04f}, c);
            }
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
        const float dt = float(std::clamp(m_time - m_lastInputTime, 0.0, 0.1));
        m_lastInputTime = m_time;
        Locomotion(ctx, left, dt);
        const bool a = right.active && (right.buttons & kVrButtonA);
        if (a && !m_aDown) {
            const VrBlendMode next = m_vr->BlendMode() == VrBlendMode::Opaque ? VrBlendMode::AlphaBlend : VrBlendMode::Opaque;
            ctx.log->Info("VrLab", "passthrough {}", m_vr->SetBlendMode(next) ? (next == VrBlendMode::Opaque ? "off" : "on") : "not supported by this headset/runtime");
        }
        m_aDown = a;
        // The options menu (the panel above the left controller, and the desktop window): right stick up / down picks
        // a row, right trigger (or the stick pushed right / left) changes it; right B shows / hides the panel. Keyboard:
        // 1-9 change rows 1-9 directly.
        auto edge = [&](bool now, bool& was) { const bool e = now && !was; was = now; return e; };
        if (edge(right.active && (right.buttons & kVrButtonB), m_bDown[1])) { m_panel = !m_panel; }
        const int vertical = right.active ? (right.stick.y > 0.7f ? -1 : right.stick.y < -0.7f ? 1 : 0) : 0;
        if (vertical != 0 && m_lastVertical == 0) { m_row = (m_row + vertical + kRows) % kRows; }
        m_lastVertical = vertical;
        const int sideways = right.active ? (right.stick.x > 0.7f ? 1 : right.stick.x < -0.7f ? -1 : 0) : 0;
        int change = 0;
        if (sideways != 0 && m_lastSideways == 0) { change = sideways; }
        m_lastSideways = sideways;
        if (edge(right.active && right.trigger > 0.75f, m_triggerDown)) { change = 1; }
        if (change != 0) { Change(ctx, m_row, change); }
        for (int r = 0; r < kRows && m_input; ++r) { // keys 1-9, then 0 for row 10
            if (m_input->WasKeyPressed(r < 9 ? Key(int(Key::Num1) + r) : Key::Num0)) { m_row = r, Change(ctx, r, 1); }
        }
        if (m_input && m_input->WasKeyPressed(Key::G)) { m_row = 10, Change(ctx, 10, 1); }
        if (m_input && m_input->WasKeyPressed(Key::Minus)) { m_row = 11, Change(ctx, 11, 1); }  // the aim ray: the stick's rows, on keys too (TAS)
        if (m_input && m_input->WasKeyPressed(Key::Equals)) { m_row = 12, Change(ctx, 12, 1); }  // the avatar mode
    }

    static constexpr int kRows = 15;
    /// Row r of the menu: its label and current value.
    std::string RowText(int r) const {
        static const char* const kFov[] = {"off", "layered (sharp inset over low-res eyes)", "inset only (just the gaze window)"};
        static const char* const kRt[] = {"off (traced everywhere)", "screen centre", "gaze"};
        const char* rt = g_rayTracing ? "" : " (needs gfx)";
        switch (r) {
            case 0: return g_glRenderer ? std::string("Foveated rendering: needs --renderer gfx (the GL path shows stale layers)") : Format("Foveated rendering: {}", kFov[m_foveation]);
            case 1: return Format("Fovea size: {} degrees across", int(m_foveaDegrees[m_foveaSize] * 2));
            case 2: return Format("Periphery resolution: {:.0f}%", m_peripheryScales[m_periphery] * 100);
            case 3: return Format("RT reflections fovea: {}{}", kRt[m_fovea], rt);
            case 4: return Format("RT reflections: {}{}", m_rt.reflections ? "on" : "off", rt);
            case 5: return Format("RT shadows: {}{}", m_rt.shadows ? "on" : "off", rt);
            case 6: return Format("Shadow map: {}", m_shadowMap ? "on" : "off");
            case 7: return Format("Gaze ray: {}", m_gazeRay ? "on" : "off");
            case 10: return m_gazeTest.Running() ? Format("Gaze test: running, {:.0f} s left (change to stop)", GazeTest::kDuration - (m_time - m_testStart))
                                                 : m_gazeTestScore.empty() ? std::string("Gaze test: start (1 minute: stare, snap, follow; key G)") : "Gaze test: " + m_gazeTestScore;
            case 12: {
                if (g_avatar.empty()) { return "Avatar: none (start with --avatar FILE.glb)"; }
                static const char* const kAvatar[] = {"off", "your body + a copy facing you", "only the copy facing you"};
                std::string hands;
                if (m_bodyIk.Bound()) {
                    static const char* const kState[] = {"tracked", "predicted", "held", "resting"};
                    hands = Format(" (hands: {} / {}{})", kState[int(m_bodyIk.State(0))], kState[int(m_bodyIk.State(1))],
                                   m_bodyIk.BehindBack(0) || m_bodyIk.BehindBack(1) ? ", behind the back" : m_bodyIk.AtHip(0) || m_bodyIk.AtHip(1) ? ", at the hip" : "");
                }
                return Format("Avatar: {}{}", kAvatar[m_avatarMode], hands);
            }
            case 13: return Format("Move (left stick): {}", m_locomotion == 0 ? "snap turn only" : m_locomotion == 1 ? "walk (forward / back), sideways snap-turns" : "teleport (push forward, aim, let go), sideways snap-turns");
            case 14: return Format("Hand angle: {:+.0f} degrees from a handshake grip", m_bodyIk.settings.gripPitch * 57.29578f);
            case 11: return Format("Aim ray: {}", m_stabilize ? "held still through trigger pulls" : "raw controller pose");
            case 9: return Format("Gaze filter: {}", m_smoothing == 0 ? "off (raw samples)" : m_smoothing == 1 ? "fixations steadied" : "fixations steadied + saccade landing predicted");
            default: return Format("Gaze latency compensation: {}{}", m_gazeComp ? "on" : "off", m_gaze.sampleAgeMs > 0 ? Format(" (sample {:.0f} ms old)", m_gaze.sampleAgeMs) : std::string());
        }
    }
    void Change(const EngineContext& ctx, int r, int d) {
        auto cycle = [&](int& v, int n) { v = (v + d + n) % n; };
        switch (r) {
            case 0: if (!g_glRenderer) { cycle(m_foveation, 3); } break;
            case 1: cycle(m_foveaSize, 4); break;
            case 2: cycle(m_periphery, 3); break;
            case 3: cycle(m_fovea, 3); if (m_fovea != 0) { m_rt.reflections = true; } break;
            case 4: m_rt.reflections = !m_rt.reflections; break;
            case 5: m_rt.shadows = !m_rt.shadows; break;
            case 6: m_shadowMap = !m_shadowMap; break;
            case 7: m_gazeRay = !m_gazeRay; break;
            case 9: cycle(m_smoothing, 3); m_tracker.Reset(); break;
            case 11: m_stabilize = !m_stabilize; break;
            case 13: cycle(m_locomotion, 3); m_arc.clear(), m_teleportAiming = false; break;
            case 14: { // -70..+20 in 10 degree steps (the stick sideways goes both ways)
                float deg = std::round(m_bodyIk.settings.gripPitch * 57.29578f / 10.0f) * 10.0f + float(d) * 10.0f;
                if (deg > 20.5f) { deg = -70.0f; } else if (deg < -70.5f) { deg = 20.0f; }
                m_bodyIk.settings.gripPitch = deg * 0.0174533f;
                ctx.log->Info("VrLab", "hand angle {:+.0f} degrees", deg);
                break;
            }
            case 12: cycle(m_avatarMode, 3); break;
            case 10:
                if (m_gazeTest.Running()) { m_gazeTest.Stop(); break; }
                if (!m_gaze.active) { ctx.log->Warn("VrLab", "gaze test: no eye tracking"); break; }
                m_gazeTest.Start(m_head.position, m_head.orientation), m_testStart = m_time, m_testClock = m_gaze.sampleTime > 0 ? m_gaze.sampleTime - m_time : 0, m_testClockBest = m_testClock;
                break;
            default: m_gazeComp = !m_gazeComp, m_vr->SetGazeCompensation(m_gazeComp); break;
        }
        ctx.log->Info("VrLab", "{}", RowText(r));
    }

    /// Text as small boxes (stb_easy_font's quads), one instanced draw per colour: `place` maps the text's pixels
    /// (x right, y down) to the world.
    void Text3D(std::string_view text, float x, float y, const Mat4& place, Color colour, std::vector<Mat4>& out) {
        static thread_local std::vector<float> quads(4 * 4 * 2000);
        std::string t(text);
        unsigned char c[4] = {255, 255, 255, 255};
        const int n = macro_easy_font_print(x, y, t.data(), c, quads.data(), int(quads.size() * sizeof(float)));
        (void)colour;
        for (int q = 0; q < n; ++q) {
            const float* v = &quads[std::size_t(q) * 16]; // 4 vertices of (x, y, z, rgba)
            const float x0 = v[0], y0 = v[1], x1 = v[8], y1 = v[9];
            out.push_back(place * Mat4::Trs({(x0 + x1) * 0.5f, -(y0 + y1) * 0.5f, 0}, {}, {std::max(x1 - x0, 0.3f), std::max(y1 - y0, 0.3f), 0.4f}));
        }
    }
    void DrawPanel() {
        const VrController left = m_vr->Controller(VrHand::Left);
        if (!m_panel || !left.active) { return; }
        // 1 text pixel = 1.1 mm; the panel floats 12 cm above the grip, tilted to face the user
        const Mat4 place = left.grip.Matrix() * Mat4::Trs({-0.05f, 0.12f, -0.02f}, Quat::AxisAngle({1, 0, 0}, -0.6f), {0.0011f, 0.0011f, 0.0011f});
        std::vector<Mat4> white, yellow;
        Text3D("VR lab  (right stick: pick / change, trigger: change, B: hide)", 0, -12, place, Color::White(), white);
        for (int r = 0; r < kRows; ++r) { Text3D((r == m_row ? "> " : "  ") + RowText(r), 0, float(r) * 10.0f, place, Color::White(), r == m_row ? yellow : white); }
        Material3D m;
        m.unlit = true, m.castsShadows = false;
        m.baseColor = Color{0.95f, 0.95f, 0.95f, 1};
        if (!white.empty()) { m_r3->DrawInstanced(m_cube, m, white); }
        m.baseColor = Color{1, 0.85f, 0.2f, 1};
        if (!yellow.empty()) { m_r3->DrawInstanced(m_cube, m, yellow); }
        Material3D back;
        back.unlit = true, back.castsShadows = false, back.baseColor = Color{0.05f, 0.06f, 0.08f, 1};
        m_r3->Draw(m_cube, back, place * Mat4::Trs({185, -55, -1.5f}, {}, {390, 160, 1}));
    }

    /// Lights for one eye, and the ray tracing with the fovea at the gaze (projected into this eye) or the middle.
    void Lighting(const Mat4& viewProjection) {
        m_r3->SetAmbient(Color{0.55f, 0.62f, 0.72f, 1}, Color{0.25f, 0.22f, 0.2f, 1});
        if (m_shadowMap) { ShadowSettings sh; sh.distance = 12.0f; m_r3->SetShadows(sh); }
        m_r3->AddLight(Light3D::Sun({-0.4f, -1.0f, -0.3f}, Color{1, 0.96f, 0.9f, 1}, 2.5f, m_shadowMap || m_rt.shadows));
        RayTracingSettings rt = m_rt;
        if (m_periphery3D) { rt.shadows = rt.reflections = false; } // (the low-res surround while foveated: the inset traces)
        rt.fovea = m_fovea == 0 ? 0.0f : 0.35f, rt.foveaX = rt.foveaY = 0.0f;
        if (m_fovea == 2 && m_gaze.active) {
            const Vec3 p = m_gaze.gaze.position + m_gazeDir * 10.0f;
            const Vec4 clip = viewProjection * Vec4{p.x, p.y, p.z, 1};
            if (clip.w > 1e-4f) { rt.foveaX = std::clamp(clip.x / clip.w, -1.0f, 1.0f), rt.foveaY = std::clamp(clip.y / clip.w, -1.0f, 1.0f); }
        }
        m_r3->SetRayTracing(rt);
    }

    /// The eye (and inset) render targets for the current settings: made again when a size changes.
    void FitTargets() {
        const bool fov = m_foveation != 0;
        std::array<int, 2> base = m_fullEye;
        if (fov) { for (int& v : base) { v = std::max(64, int(float(v) * m_peripheryScales[m_periphery] + 0.5f)); } }
        if (base != m_eyeSize) {
            for (TextureId& e : m_eyes) { if (e.IsValid()) { m_r3->DestroyViewTarget(e); } e = m_r3->CreateViewTarget(base[0], base[1]); }
            m_eyeSize = base;
            m_vr->SetEyeImageSize(base);
        }
        // the inset: the full eye's pixel density over the fovea's angle (from the eye's horizontal field of view)
        const float span = std::tan(m_eyeFov.right) - std::tan(m_eyeFov.left), half = std::tan(m_foveaDegrees[m_foveaSize] * 0.0174533f);
        const int side = std::max(64, int(float(m_fullEye[0]) * 2.0f * half / std::max(span, 0.1f) + 0.5f));
        const std::array<int, 2> inset{fov ? side : 0, fov ? side : 0};
        if (inset != m_insetSize) {
            for (TextureId& e : m_insets) { if (e.IsValid()) { m_r3->DestroyViewTarget(e), e = {}; } if (fov) { e = m_r3->CreateViewTarget(side, side); } }
            m_insetSize = inset;
        }
    }

    /// The fovea's window for one eye: centred on the gaze (or ahead), kept inside the eye's field of view.
    /// The inset's camera for one eye: the eye's position turned (shortest arc) from the eye's forward to the gaze.
    VrPose InsetPose(const VrEye& eye) const {
        const Vec3 forward = eye.pose.orientation.Rotate({0, 0, -1});
        Vec3 dir = m_gaze.active ? m_gazeDir : forward;
        if (Dot(dir, forward) < 0.2f) { dir = forward; } // (behind or far outside the view: keep it ahead)
        const Vec3 axis = Cross(forward, dir);
        const float s = axis.Length(), c = Dot(forward, dir);
        const Quat turn = s > 1e-6f ? Quat::AxisAngle(axis * (1.0f / s), std::atan2(s, c)) : Quat{};
        return {eye.pose.position, turn * eye.pose.orientation};
    }

    VrFov InsetFov(const VrEye& eye) const {
        float ax = 0, ay = 0;
        if (m_gaze.active) {
            const Vec3 d = eye.pose.View().TransformDirection(m_gazeDir);
            if (d.z < -0.1f) { ax = std::atan2(d.x, -d.z), ay = std::atan2(d.y, -d.z); }
        } else {
            ax = (eye.fov.left + eye.fov.right) * 0.5f, ay = (eye.fov.up + eye.fov.down) * 0.5f;
        }
        const float h = m_foveaDegrees[m_foveaSize] * 0.0174533f;
        ax = std::clamp(ax, eye.fov.left + h, eye.fov.right - h), ay = std::clamp(ay, eye.fov.down + h, eye.fov.up - h);
        return {ax - h, ax + h, ay + h, ay - h};
    }

    void DrawWorld(const Mat4& viewProjection) {
        Lighting(viewProjection);
        m_world = m_rig.Inverse(); // (the stations turn with snap turn: the world is drawn through the inverse rig turn)
        DrawStations(m_time);
        DrawLocomotion();
        m_world = Mat4::Identity();
        DrawControllers();
        DrawTracking();
        DrawPanel();
        DrawGazeTest();
        DrawAvatar();
    }

    /// The gaze test's dot (white, red while the filter sees a saccade) and its instruction above.
    void DrawGazeTest() {
        if (!m_gazeTest.Running()) { return; }
        const double t = m_time - m_testStart;
        const Vec3 p = m_gazeTest.Target(t);
        Material3D m;
        m.unlit = true, m.castsShadows = false;
        m.baseColor = m_tracker.InSaccade() ? Color{1, 0.3f, 0.2f, 1} : Color::White();
        m_r3->Draw(m_ball, m, Mat4::Trs(p, {}, {0.025f, 0.025f, 0.025f})); // 0.7 degrees at 2 m
        m.baseColor = Color{0, 0, 0, 1};
        m_r3->Draw(m_ball, m, Mat4::Trs(p + (m_head.position - p).Normalized() * 0.013f, {}, {0.006f, 0.006f, 0.006f})); // a centre to aim at
        const Vec3 f = m_head.orientation.Rotate({0, 0, -1});
        const Quat facing = Quat::AxisAngle({0, 1, 0}, std::atan2(-f.x, -f.z));
        const Mat4 place = Mat4::Trs(m_head.position + facing.Rotate({0, 0.45f, -kTextDistance}), facing, {0.0016f, 0.0016f, 0.0016f});
        std::vector<Mat4> text;
        const std::string_view say = GazeTest::Instruction(GazeTest::PhaseAt(t));
        Text3D(say, -float(say.size()) * 2.6f, 0, place, Color::White(), text);
        m.baseColor = Color{0.9f, 0.9f, 0.9f, 1};
        if (!text.empty()) { m_r3->DrawInstanced(m_cube, m, text); }
    }
    static constexpr float kTextDistance = 2.0f;

    /// The avatar (--avatar): body IK from the headset and controllers, drawn around the user (head hidden) and as a
    /// copy 1.2 m ahead facing the user. Posed once per frame (the first eye's draw), drawn in both eyes.
    void DrawAvatar() {
        if (m_avatarMode == 0 || !m_avatar.IsValid() || m_assets->State(m_avatar.id) != AssetState::Loaded) { return; }
        Model3D& model = *m_assets->Get(m_avatar);
        if (!m_avatarBound) {
            if (m_head.position.y < 0.5f) { return; } // wait for the headset: the avatar is scaled to the user's eye height
            m_avatarSkeleton = anim::Skeleton::FromModel(model.data);
            m_avatarRig = anim::HumanoidRig::Detect(m_avatarSkeleton);
            anim::ApplyToModel(m_avatarSkeleton.rest, model.data);
            gltf::UpdateWorld(model.data);
            Vec3 facing;
            {
                anim::PoseEditor probe(model.data, Mat4::Identity());
                facing = anim::BodyIk::RestFacing(probe, m_avatarRig); // glTF characters face +z, VRM 0.x ones -z
            }
            const Mat4 turn = Mat4::Rotation(anim::FromTo(facing, {0, 0, -1})); // the IK wants -z
            float eyeY = 0;
            if (m_avatarRig.head >= 0) { eyeY = model.data.nodes[std::size_t(m_avatarRig.head)].world.TransformPoint({0, 0, 0}).y; }
            const float scale = eyeY > 0.1f ? m_head.position.y / (eyeY + 0.08f * eyeY / 1.6f) : 1.0f;
            m_avatarWorld = turn * Mat4::Scale({scale, scale, scale});
            anim::PoseEditor pose(model.data, m_avatarWorld);
            if (!m_handPitchSet) { m_bodyIk.settings.gripPitch = g_handPitch * 0.0174533f, m_handPitchSet = true; }
            m_bodyIk.Bind(pose, m_avatarRig);
            m_avatarBound = true;
            m_log->Info("VrLab", "avatar: {} bones, rig {} (arms {}, legs {}), faces ({:.2f}, {:.2f}, {:.2f}) at rest, scaled x{:.2f} to your eye height", m_avatarSkeleton.Count(),
                          m_bodyIk.Bound() ? "ok" : "not humanoid", m_avatarRig.HasArms(), m_avatarRig.HasLegs(), facing.x, facing.y, facing.z, scale);
        }
        if (!m_bodyIk.Bound()) { return; }
        if (m_avatarPosedFrame != m_frames) {
            m_avatarPosedFrame = m_frames;
            anim::ApplyToModel(m_avatarSkeleton.rest, model.data);
            gltf::UpdateWorld(model.data);
            anim::PoseEditor pose(model.data, m_avatarWorld);
            anim::BodyIk::Input in;
            in.head = {m_head.position, m_head.orientation};
            in.dt = std::clamp(float(m_time - m_avatarTime), 1e-3f, 0.1f), m_avatarTime = m_time;
            for (VrHand hand : {VrHand::Left, VrHand::Right}) {
                const VrController c = m_vr->Controller(hand);
                const std::size_t i = hand == VrHand::Right ? 1 : 0;
                in.tracked[i] = c.active, in.hands[i] = {c.grip.position, c.grip.orientation};
            }
            m_bodyIk.Update(pose, m_avatarRig, in);
        }
        const Vec3 c{0, 0, -1.2f}; // the copy: turned to face the user around a point 1.2 m ahead
        model.Draw(*m_r3, Mat4::Translation(c) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 3.14159265f)) * Mat4::Translation(-c) * m_avatarWorld);
        if (m_avatarMode == 1 && m_avatarRig.head >= 0) { // first person: the same body, head shrunk away
            gltf::Node& head = model.data.nodes[std::size_t(m_avatarRig.head)];
            const Vec3 keep = head.scale;
            head.scale = {1e-3f, 1e-3f, 1e-3f};
            gltf::UpdateWorld(model.data);
            model.Draw(*m_r3, m_avatarWorld);
            head.scale = keep;
            gltf::UpdateWorld(model.data);
        }
    }

    /// The finished test: scores in the log and the menu, every sample in exports://gaze-test-<time>.csv.
    void FinishGazeTest(const EngineContext& ctx) {
        const GazeTest::Result r = m_gazeTest.Score();
        auto line = [&](const char* name, const GazeTest::Scores& s) {
            ctx.log->Info("VrLab", "gaze test {}: accuracy {:.2f} deg, jitter {:.3f} deg s2s / {:.3f} deg sd; snaps {}/{} landed, median {:.0f} ms, settled error {:.2f} deg; pursuit error {:.2f} deg, lag {:.0f} ms",
                          name, s.accuracy, s.precisionS2S, s.precisionSd, s.snapsLanded, GazeTest::kJumps, s.snapLatencyMs, s.snapAccuracy, s.pursuitError, s.pursuitLagMs);
        };
        ctx.log->Info("VrLab", "gaze test: {} samples, {:.0f} / s, {} saccades seen in {} jumps", r.samples, r.rate, r.saccades, GazeTest::kJumps);
        line("raw", r.raw), line("filtered", r.filtered);
        m_gazeTestScore = Format("jitter {:.2f} -> {:.2f} deg, snap {:.0f} -> {:.0f} ms, lag {:.0f} -> {:.0f} ms (raw -> filtered)", r.raw.precisionS2S, r.filtered.precisionS2S,
                                 r.raw.snapLatencyMs, r.filtered.snapLatencyMs, r.raw.pursuitLagMs, r.filtered.pursuitLagMs);
        std::string csv = "time,phase,target_x,target_y,target_z,origin_x,origin_y,origin_z,raw_x,raw_y,raw_z,filtered_x,filtered_y,filtered_z,saccade,error_raw,error_filtered\n";
        for (const GazeTest::Sample& s : m_gazeTest.Samples()) {
            const Vec3 tg = m_gazeTest.Target(s.time);
            csv += Format("{:.5f},{},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},{:.5f},{},{:.3f},{:.3f}\n", s.time, int(GazeTest::PhaseAt(s.time)),
                          tg.x, tg.y, tg.z, s.origin.x, s.origin.y, s.origin.z, s.raw.x, s.raw.y, s.raw.z, s.filtered.x, s.filtered.y, s.filtered.z, s.saccade ? 1 : 0,
                          m_gazeTest.Error(s, false), m_gazeTest.Error(s, true));
        }
        char stamp[40] = "gaze-test";
        const std::time_t now = std::time(nullptr);
        if (const std::tm* tm = std::localtime(&now)) { std::strftime(stamp, sizeof(stamp), "gaze-test-%Y%m%d-%H%M%S", tm); }
        const Uri uri(std::string("exports://") + stamp + ".csv");
        if (ctx.files && ctx.files->Write(uri, csv.data(), csv.size())) {
            const std::string path = ctx.files->NativePath(uri);
            ctx.log->Info("VrLab", "gaze test samples saved to {}", path.empty() ? uri.ToString() : path);
        } else {
            ctx.log->Warn("VrLab", "gaze test: could not write {}", uri.ToString());
        }
    }

    void RenderEyes(const VrFrame& frame) {
        m_eyeFov = frame.eyes[0].fov;
        FitTargets();
        Color clear{0.11f, 0.15f, 0.2f, 1};
        if (m_vr->BlendMode() != VrBlendMode::Opaque) { clear.a = 0; }
        const bool insetOnly = m_foveation == 2;
        VrInsetLayer inset;
        for (int e = 0; e < 2; ++e) {
            const VrEye& eye = frame.eyes[std::size_t(e)];
            const Mat4 view = eye.pose.View();
            if (!insetOnly) { // the eye (low resolution while foveated: no ray tracing there, the inset traces)
                const Mat4 projection = ProjectionFromFov(eye.fov, 0.05f, 100.0f);
                m_periphery3D = m_foveation != 0;
                m_r3->BeginView(m_eyes[std::size_t(e)], view, projection, clear);
                DrawWorld(projection * view);
                m_r3->EndView();
            }
            if (m_foveation != 0) { // the gaze window at full density: its own camera along the gaze, a square of +-h
                const float h = m_foveaDegrees[m_foveaSize] * 0.0174533f;
                inset.pose[std::size_t(e)] = InsetPose(eye), inset.posed = true;
                inset.fov[std::size_t(e)] = {-h, h, h, -h};
                m_insetCentre = InsetFov(eye); // (the desktop mirror's placement: the window's centre on the eye's image)
                const Mat4 insetView = inset.pose[std::size_t(e)].View();
                const Mat4 projection = ProjectionFromFov(inset.fov[std::size_t(e)], 0.05f, 100.0f);
                m_periphery3D = false;
                m_r3->BeginView(m_insets[std::size_t(e)], insetView, projection, clear);
                DrawWorld(projection * insetView);
                m_r3->EndView();
                inset.images[std::size_t(e)] = m_insets[std::size_t(e)];
            }
        }
        m_insetFov = m_insetCentre;
        if (m_foveation != 0) {
            inset.size = m_insetSize, inset.insetOnly = insetOnly;
            if (!m_vr->SetInsetLayer(inset) && !m_warnedInset) { m_log->Warn("VrLab", "this VR backend has no inset layers"), m_warnedInset = true; }
        }
        m_vr->EndFrame(insetOnly ? std::span<const TextureId>{} : std::span<const TextureId>(m_eyes));
    }

    /// The desktop window: the left eye, with the inset where the headset shows it, and the menu as text.
    void Mirror() {
        SpriteDraw sprite;
        sprite.space = DrawSpace::Canvas, sprite.layer = -30000;
        if (m_foveation != 2 && m_eyes[0].IsValid()) {
            sprite.texture = m_eyes[0], sprite.transform.position = {0.5f, 0.5f}, sprite.size = {1.0f, 1.0f};
            m_r2->DrawSprite(sprite);
        }
        if (m_foveation != 0 && m_insets[0].IsValid()) {
            const VrFov& f = m_eyeFov;
            const float l = std::tan(f.left), r = std::tan(f.right), u = std::tan(f.up), d = std::tan(f.down);
            const float u0 = (std::tan(m_insetFov.left) - l) / (r - l), u1 = (std::tan(m_insetFov.right) - l) / (r - l);
            const float v0 = (std::tan(m_insetFov.down) - d) / (u - d), v1 = (std::tan(m_insetFov.up) - d) / (u - d);
            sprite.texture = m_insets[0], sprite.layer = -29990;
            sprite.transform.position = {(u0 + u1) * 0.5f, (v0 + v1) * 0.5f}, sprite.size = {u1 - u0, v1 - v0};
            m_r2->DrawSprite(sprite);
        }
        for (int r = 0; r < kRows; ++r) {
            m_r2->DrawText((r == m_row ? "> " : "  ") + RowText(r), {0.01f, 0.97f - 0.03f * float(r)}, 0.022f, r == m_row ? Color{1, 0.85f, 0.2f, 1} : Color::White(), 10);
        }
    }

    void Frame(const EngineContext& ctx, const FrameTime& t) {
        m_time += t.unscaledDeltaTime;
        m_fpsTime += float(t.unscaledDeltaTime), ++m_fpsFrames;
        if (!m_vr && m_services) { m_vr = m_services->Get<IVrSystem>(); }
        if (!m_vr || !m_vr->Available()) {
            if (!m_warned) { ctx.log->Warn("VrLab", "no VR system: start with --vr (headset) or --vr-sim (desktop simulator)"), m_warned = true; }
            return;
        }
        if (!m_started) {
            m_started = true;
            const VrSystemInfo info = m_vr->Info();
            std::array<int, 2> size = m_vr->RecommendedEyeSize();
            const float scale = g_eyeScale > 0 ? g_eyeScale : std::min(1.0f, 2048.0f / float(std::max({size[0], size[1], 1})));
            const std::array<int, 2> recommended = size;
            for (int& v : size) { v = std::max(64, int(float(v) * scale + 0.5f)); }
            ctx.log->Info("VrLab", "eye resolution {}x{} ({:.2f} x the runtime's {}x{}{}); menu above the left controller: right stick picks / changes, "
                          "trigger changes, B hides it; keys 1-9 change rows", size[0], size[1], scale, recommended[0], recommended[1],
                          g_eyeScale > 0 ? "" : ", capped at 2048: --vr-scale 1 for full");
            ctx.log->Info("VrLab", "VR: {} on {}; eye {}x{}; hands {}, body {}, eyes {}, passthrough {}", info.system, info.runtime, size[0], size[1], info.handTracking,
                          info.bodyTracking, info.eyeTracking, info.passthrough);
            m_fullEye = size; // (targets: FitTargets, from the first frame)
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
        m_rig = Mat4::Translation(m_move) * Mat4::Rotation(m_rigTurn); // (Move row: walk / teleport / snap turn)
        const VrFrame frame = m_vr->BeginFrame();
        if (frame.focused != m_focused) { ctx.log->Info("VrLab", "focus {}", frame.focused ? "back (input on)" : "lost (a system menu is open: input off)"); }
        m_focused = frame.focused;
        if (frame.recentered) { ctx.log->Info("VrLab", "recentred ({} so far)", ++m_recentres); }
        if (frame.shouldRender != m_rendering) { ctx.log->Info("VrLab", "rendering {}", frame.shouldRender ? "on" : "off (headset off or app hidden)"); }
        m_rendering = frame.shouldRender;
        const VrEyes eyes = m_vr->Eyes();
        if (eyes.active != m_gaze.active) { ctx.log->Info("VrLab", "eye tracking {}", eyes.active ? "on (gaze ray + red highlight on what you look at)" : "off / lost"); }
        m_gaze = eyes;
        m_head = frame.eyes[0].pose;
        m_head.position = (frame.eyes[0].pose.position + frame.eyes[1].pose.position) * 0.5f;
        // the gaze: every eye sample since the last frame (a sampler thread polls the tracker faster than frames come),
        // each with the head pose of its moment, through the gaze tracker (fixations steadied, saccade landings predicted)
        if (eyes.active) {
            std::array<VrGazeSample, 128> samples;
            std::size_t n = m_vr->TakeGazeSamples(samples);
            if (n == 0 && (eyes.sampleTime <= 0 || eyes.sampleTime != m_lastSample)) { // no sampler: the frame's sample
                samples[0] = {eyes.sampleTime > 0 ? eyes.sampleTime : m_time, eyes.gaze.position, eyes.gaze.orientation.Rotate({0, 0, -1})}, n = 1;
                m_lastSample = eyes.sampleTime;
            }
            GazeTracker::Settings& gs = m_tracker.settings();
            gs.smooth = m_smoothing != 0, gs.predict = m_smoothing == 2;
            for (std::size_t i = 0; i < n; ++i) {
                m_tracker.Add(samples[i].time, samples[i].direction);
                if (m_gazeTest.Running()) { // the sample's time on the app clock (offset taken at the start), from the test's start
                    // The freshest sample bounds the clock offset (a sample is never newer than its arrival): keep the
                    // largest seen, and correct every sample by it at the end. One offset taken at the start was off
                    // by 150 ms in a run (a stale first sample), which read as 150 ms more lag.
                    m_testClockBest = std::max(m_testClockBest, samples[i].time - m_time);
                    m_gazeTest.Add({samples[i].time - m_testClock - m_testStart, samples[i].origin, samples[i].direction, m_tracker.Direction(), m_tracker.InSaccade()});
                    if (!m_gazeTest.Running()) {
                        m_gazeTest.ShiftTimes(m_testClock - m_testClockBest);
                        FinishGazeTest(ctx);
                    }
                }
            }
            m_freshSamples += n;
            m_gazeDir = m_tracker.Direction();
        } else {
            m_tracker.Reset();
        }
        if (frame.focused) { Input(ctx); }
        if (frame.shouldRender) {
            RenderEyes(frame);
        } else {
            m_vr->EndFrame({});
        }
        Mirror();
        if ((m_frames++ % 600) == 0 && m_frames > 1) { // every ~10 s: the 3D stats (frame-time drift shows in SteamVR's graph)
            const Stats3D s = m_r3->LastStats();
            const float fps = m_fpsFrames > 0 ? float(m_fpsFrames) / std::max(m_fpsTime, 1e-3f) : 0.0f;
            ctx.log->Info("VrLab", "drawn {} objects; {:.1f} s running; {:.1f} fps (app); head at y {:.2f} m{}", s.drawn, m_time, fps, frame.eyes[0].pose.position.y,
                          m_gaze.active ? Format("; gaze ({:.2f}, {:.2f}, {:.2f})", m_gazeDir.x, m_gazeDir.y, m_gazeDir.z) : std::string());
            if (m_freshSamples > 0) {
                ctx.log->Info("VrLab", "eye samples: {:.0f} / s (age {:.0f} ms), saccades so far {}", float(m_freshSamples) / std::max(m_fpsTime, 1e-3f), m_gaze.sampleAgeMs, m_tracker.Saccades());
            }
            if (ctx.profiler) { // where the frame goes (the app should run at the headset's rate: 90 / 120 Hz)
                const FrameProfiler::Summary sum = ctx.profiler->Summarize(300);
                std::string top;
                int shown = 0;
                for (const FrameProfiler::Row& row : sum.rows) {
                    if (row.kind == FrameProfiler::Kind::Value || shown >= 6) { continue; }
                    top += Format("{}{} {:.2f}", shown ? ", " : "", row.name, row.average), ++shown;
                }
                ctx.log->Info("VrLab", "frame {:.2f} ms (p99 {:.2f}), main thread {:.2f} ms; most: {}", sum.averageMs, sum.p99Ms, sum.cpuAverageMs, top);
            }
            m_fpsFrames = 0, m_fpsTime = 0, m_freshSamples = 0;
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
    std::vector<Model3DHandle> m_models;      ///< per folder in m_modelFolders, left then right
    std::vector<std::string> m_modelFolders;  ///< the kProfileModels folders that ship a model
    std::array<ControllerAnimator, 2> m_animators; ///< per hand, bound to the models' node data
    std::array<std::string, 2> m_animatorFolder;   ///< the model folder each animator was parsed for
    VirtualFileSystem* m_files = nullptr;    std::array<TextureId, 2> m_eyes{};
    std::vector<Grabbable> m_grabbables;
    Mat4 m_rig = Mat4::Identity(), m_world = Mat4::Identity();
    Quat m_rigTurn{};
    Vec3 m_move{}, m_teleportTarget{};  ///< the rig's offset in the world (walk / teleport); where the arc lands
    std::vector<Vec3> m_arc;            ///< the teleport arc while aiming (world space)
    int m_locomotion = 1;               ///< Move row: 0 snap turn only, 1 walk, 2 teleport
    bool m_teleportAiming = false, m_teleportValid = false, m_handPitchSet = false;
    double m_lastInputTime = 0;
    float m_yaw = 0, m_simYaw = 0, m_simPitch = 0;
    Vec3 m_simPos{0, 1.6f, 0};
    double m_time = 0;
    std::uint64_t m_frames = 0;
    int m_lastTurn = 0, m_recentres = 0;
    std::array<bool, 2> m_wasActive{}, m_holding{};
    std::array<std::string, 2> m_profile{};
    RayTracingSettings m_rt;
    VrEyes m_gaze{};
    int m_fovea = 0; ///< RT reflections fovea: 0 off, 1 screen centre, 2 gaze
    int m_foveation = 0, m_foveaSize = 1, m_periphery = 1; ///< foveated rendering: 0 off, 1 layered, 2 inset only
    const float m_foveaDegrees[4] = {10, 15, 20, 30};      ///< half-angles
    const float m_peripheryScales[3] = {0.25f, 0.35f, 0.5f};
    std::array<TextureId, 2> m_insets{};
    std::array<int, 2> m_fullEye{1024, 1024}, m_eyeSize{}, m_insetSize{};
    VrFov m_eyeFov{}, m_insetFov{}, m_insetCentre{};
    bool m_periphery3D = false; ///< drawing the foveated surround (no ray tracing)
    GazeTracker m_tracker;
    GazeTest m_gazeTest;
    std::array<AimStabilizer, 2> m_aim{};
    Model3DHandle m_avatar;
    anim::Skeleton m_avatarSkeleton;
    anim::HumanoidRig m_avatarRig;
    anim::BodyIk m_bodyIk;
    Mat4 m_avatarWorld;
    std::uint64_t m_avatarPosedFrame = ~0ull;
    double m_avatarTime = 0;
    int m_avatarMode = 1; ///< 0 off, 1 body + copy, 2 copy only
    bool m_avatarBound = false;
    bool m_stabilize = true;
    double m_testStart = 0, m_testClock = 0, m_testClockBest = 0; ///< app time at the start; eye-sample clock minus app clock (at the start, best seen)
    std::string m_gazeTestScore;
    VrPose m_head{};
    Vec3 m_gazeDir{0, 0, -1};
    double m_lastSample = 0;
    std::uint64_t m_freshSamples = 0; ///< unique eye samples (the log shows their rate)
    int m_smoothing = 2; ///< gaze smoothing: 0 off, 1 light, 2 strong
    int m_row = 0, m_lastVertical = 0, m_lastSideways = 0;
    bool m_panel = true, m_triggerDown = false, m_gazeComp = true, m_warnedInset = false;
    bool m_shadowMap = false, m_gazeRay = true;
    std::array<bool, 2> m_bDown{}, m_stickDown{};
    std::uint64_t m_fpsFrames = 0;
    float m_fpsTime = 0;
    bool m_started = false, m_warned = false, m_focused = true, m_rendering = false, m_aDown = false;
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "VR lab";
    int vr = 0; // 1 = OpenXR, 2 = simulator
    CommandLine cli("vr_lab", "Test stations for VR headsets (docs/testing/vr-psvr2-steamvr.md). The menu floats above the left controller:\n"
                              "right stick picks / changes a row, trigger changes it, B hides it; keys 1-9 change rows from the desktop.");
    cli.Flag("--vr", "a headset through OpenXR (Vulkan with --renderer gfx, else OpenGL)", [&] { vr = 1; })
        .Flag("--vr-sim", "the desktop simulator (the default): drag to look, arrows walk", [&] { vr = 2; })
        .Option("--vr-scale", "F", "eye resolution x the runtime's recommendation, 0.25..2 (default: capped at 2048 px)", g_eyeScale, 0.25f, 2.0f)
        .Option("--avatar", "FILE", "a humanoid glTF / glb to drive with body IK (menu: Avatar)", g_avatar)
        .Option("--hand-pitch", "DEG", "tip the avatar's hands from a handshake grip by DEG (-90..45, default -40; menu: Hand angle)", g_handPitch, -90.0f, 45.0f)
        .Option("--aim-pitch", "DEG", "tilt the controller aim ray down by DEG (-30..30
        .Example("--vr-sim", "the stations on the desktop: drag to look, arrows walk")
        .Example("--vr --renderer gfx", "in a headset over OpenXR with the gfx renderer (foveated rendering)")
        .Example("--vr --avatar Avatar.vrm.glb --hand-pitch -30", "with a body driven by the headset and controllers"); for aim poses that point high)", g_aimPitch, -30.0f, 30.0f);
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    g_rayTracing = config.renderer != "gl" && config.renderer != "software";
    g_glRenderer = config.renderer == "gl";
    bool vsyncAsked = false;
    for (int i = 1; i < argc; ++i) { vsyncAsked = vsyncAsked || std::string_view(argv[i]) == "--vsync"; }
    if (vr == 1 && !vsyncAsked) { config.vsync = false; } // the headset paces the frames: the desktop mirror's vsync (60 Hz) held the app near 55 fps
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
