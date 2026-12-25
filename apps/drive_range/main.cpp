// drive_range: the engine's vehicle, soft-ground and rope models together, with no physics engine underneath.
//   - a sedan (core/physics/Vehicle.hpp: ray-cast wheels, Pacejka tyres, gearbox, diff) on its own tiny rigid body
//   - a snow field (core/physics/SoftGround.hpp) the wheels press ruts into: fresh snow drags, packed ruts slip
//   - a curtain of ropes (core/physics/Rope.hpp) hanging from a gantry, pushed aside by the car
//   - a chase camera (core/CameraRigs.hpp ThirdPersonRig) that swings behind the car
// Keys: W / S or arrows throttle / brake (S at a standstill reverses), A / D steer, Space handbrake, T traction
// control, R reset,
// right mouse drag looks around (the camera swings back behind the car when you let go).
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "macro/core/CameraRigs.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/physics/Rope.hpp"
#include "macro/core/physics/SoftGround.hpp"
#include "macro/core/physics/Vehicle.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/render/Shapes.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/PauseMenu.hpp"
#include "macro/ui/UiModule.hpp"

using namespace macro;

namespace {

Material3D Mat(std::uint32_t hex, float metallic = 0.0f, float roughness = 0.6f) {
    Material3D m;
    m.baseColor = Color::FromHex(hex), m.metallic = metallic, m.roughness = roughness;
    return m;
}

constexpr float kStep = 1.0f / 120.0f;           // fixed physics step (the tyres are stiff)
constexpr Vec2 kSnowOrigin{-30.0f, -90.0f};      // snow field corner (x, z): 60 x 60 m ahead of the start
constexpr int kSnowCells = 120;                  // 0.5 m cells
constexpr float kSnowCell = 0.5f, kSnowLayer = 0.3f;
constexpr Vec3 kStart{0.0f, 0.8f, 0.0f};
constexpr float kGantryZ = -18.0f;               // the rope curtain, between the start and the snow

class DriveModule final : public IModule {
public:
    std::string_view Name() const override { return "DriveRange"; }

    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>(), m_r3 = ctx.services->Get<IRenderer3D>(), m_input = ctx.services->Get<IInput>();
        if (!m_r2 || !m_r3) { return false; }
        m_box = m_r3->CreateMesh(shapes::RoundedBox({1, 1, 1}, 0.08f, 2));
        m_wheel = m_r3->CreateMesh(shapes::Transformed(shapes::Cylinder({.radiusTop = 0.5f, .radiusBottom = 0.5f, .height = 1.0f, .segments = 20}),
                                                       Mat4::Trs({}, Quat::AxisAngle({0, 0, 1}, 1.5707963f), {1, 1, 1}))); // axle along x
        m_sphere = m_r3->CreateMesh(shapes::UvSphere(0.5f, 12, 8));
        m_ground = m_r3->CreateMesh(shapes::Plane({1, 1}, 1, 1, {1, 1}));
        m_snow = std::make_unique<ground::SoftGround>(kSnowCells + 1, kSnowCells + 1, kSnowCell, kSnowOrigin, -kSnowLayer, kSnowLayer, ground::Material::Snow());
        m_snowMesh = m_r3->CreateMesh(SnowMesh());
        for (int i = 0; i < 14; ++i) { // the curtain: 14 ropes across a 7 m gantry, hanging to just above the ground
            const float x = -3.25f + float(i) * 0.5f;
            rope::Rope rope = rope::Rope::Between({x, 3.0f, kGantryZ}, {x, 0.35f, kGantryZ}, 10, 0.6f, 1.0f);
            rope.settings.bendCompliance = 2.0f, rope.settings.radius = 0.05f, rope.settings.groundY = 0.0f;
            rope.Pin(0, {x, 3.0f, kGantryZ});
            m_ropes.push_back(std::move(rope));
        }
        Reset();
        auto* c = &ctx;
        ctx.scheduler->Add("Drive.Update", Phase::Update, [this, c](World&, const FrameTime& t) { Update(std::min(t.unscaledDeltaTime, 0.1f)); }, ctx.owner, 0);
        ctx.scheduler->Add("Drive.Draw", Phase::Render, [this](World&, const FrameTime&) { Draw(); }, ctx.owner, 0);
        (void)c;
        return true;
    }
    void Shutdown(EngineContext&) override {}

private:
    void Reset() {
        m_car = std::make_unique<vehicle::Vehicle>(vehicle::VehicleDesc::Sedan());
        m_body = {};
        m_body.mass = m_car->Desc().mass, m_body.inertia = m_car->Desc().inertia;
        m_body.state.position = kStart;
    }

    /// Height of whatever is under (x, z): the snow surface on the field, else the flat ground at 0.
    bool InSnow(float x, float z) const {
        return x >= kSnowOrigin.x && z >= kSnowOrigin.y && x <= kSnowOrigin.x + kSnowCells * kSnowCell && z <= kSnowOrigin.y + kSnowCells * kSnowCell;
    }

    MeshData SnowMesh() const {
        std::vector<float> heights(std::size_t(kSnowCells + 1) * std::size_t(kSnowCells + 1));
        for (int z = 0; z <= kSnowCells; ++z) {
            for (int x = 0; x <= kSnowCells; ++x) { heights[std::size_t(z) * std::size_t(kSnowCells + 1) + std::size_t(x)] = m_snow->CellHeight(x, z); }
        }
        MeshData mesh = shapes::Heightfield(heights, kSnowCells + 1, {kSnowCells * kSnowCell, kSnowCells * kSnowCell}, {12, 12});
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) { // packed snow (ruts) turns grey-blue: easier to read than shade alone
            const int x = int(i % std::size_t(kSnowCells + 1)), z = int(i / std::size_t(kSnowCells + 1));
            const float k = std::clamp(m_snow->CellCompaction(x, z) * 1.6f, 0.0f, 1.0f);
            const auto ch = [&](float packed) { return std::uint32_t(std::lround(255.0f * (1.0f + (packed - 1.0f) * k))); };
            mesh.vertices[i].color = ch(0.62f) | (ch(0.68f) << 8) | (ch(0.80f) << 16) | 0xFF000000u;
        }
        return mesh;
    }

    void Physics() {
        vehicle::Controls in;
        if (m_input) {
            const bool up = m_input->IsKeyDown(Key::W) || m_input->IsKeyDown(Key::Up);
            const bool down = m_input->IsKeyDown(Key::S) || m_input->IsKeyDown(Key::Down);
            const float steer = float(m_input->IsKeyDown(Key::D) || m_input->IsKeyDown(Key::Right)) - float(m_input->IsKeyDown(Key::A) || m_input->IsKeyDown(Key::Left));
            // S brakes; held at (near) standstill it selects reverse, and then W brakes instead
            if (down && std::abs(m_car->Speed()) < 0.5f) { m_reverse = true; }
            if (up && std::abs(m_car->Speed()) < 0.5f) { m_reverse = false; }
            in.reverse = m_reverse;
            in.throttle = (m_reverse ? down : up) ? 1.0f : 0.0f;
            // traction control (T toggles): ease the throttle while a driven wheel spins past the tyre's peak slip
            float slip = 0.0f;
            for (std::size_t i = 0; i < m_car->Wheels().size(); ++i) {
                const vehicle::WheelDesc& d = m_car->Desc().wheels[i];
                if (d.driven) { slip = std::max(slip, std::abs(m_car->Wheels()[i].angularVelocity * d.tyre.radius) - std::abs(m_car->Speed())); }
            }
            const float allowed = std::max(1.5f, 0.12f * std::abs(m_car->Speed())); // m/s of wheel surface over road speed
            m_tcCut = m_traction ? std::clamp(m_tcCut + (slip > allowed ? 6.0f : -3.0f) * kStep, 0.0f, 0.85f) : 0.0f;
            in.throttle *= 1.0f - m_tcCut;
            in.brake = (m_reverse ? up : down) ? 1.0f : 0.0f;
            in.steer = steer;
            in.handbrake = m_input->IsKeyDown(Key::Space);
        }
        const auto ray = [this](Vec3 from, Vec3 dir, float length, vehicle::Ground& hit) {
            if (InSnow(from.x, from.z)) {
                Vec3 normal;
                float distance = 0.0f, grip = 1.0f;
                if (!m_snow->Raycast(from, dir, length, distance, normal, grip)) { return false; }
                hit.distance = distance, hit.normal = normal, hit.grip = grip / 1.05f; // (relative to the tyre's asphalt mu)
                return true;
            }
            if (dir.y >= -1e-4f) { return false; }
            const float t = -from.y / dir.y;
            if (t < 0.0f || t > length) { return false; }
            hit.distance = t, hit.normal = {0, 1, 0}, hit.grip = 1.0f;
            return true;
        };
        const vehicle::Vehicle::Output out = m_car->Step(m_body.state, in, kStep, ray);
        m_body.Step(out, kStep);
        // ruts: every loaded wheel on the field presses the snow
        for (const vehicle::WheelState& w : m_car->Wheels()) {
            if (w.contact && InSnow(w.contactPoint.x, w.contactPoint.z)) { m_snow->Touch(w.contactPoint, 0.3f, w.load); }
        }
        // the rope curtain: the car is two spheres (front and back) the ropes slide over
        const Vec3 fwd = m_body.state.rotation.Rotate({0, 0, -1});
        const rope::Collider car[1] = {{rope::Collider::Shape::Capsule, m_body.state.position + fwd * 1.6f, m_body.state.position - fwd * 1.6f, 1.0f}};
        for (rope::Rope& r : m_ropes) { r.Step(kStep, std::span(car, 1)); }
    }

    void Update(float dt) {
        if (m_input && m_input->WasKeyPressed(Key::R)) { Reset(); }
        if (m_input && m_input->WasKeyPressed(Key::T)) { m_traction = !m_traction; }
        m_accumulator = std::min(m_accumulator + dt, 0.25f);
        while (m_accumulator >= kStep) { Physics(), m_accumulator -= kStep; }
        if (const auto dirty = m_snow->TakeDirty(); dirty.x1 >= dirty.x0) { // (whole mesh: 14.6k vertices, only when changed)
            const MeshData mesh = SnowMesh();
            m_r3->UpdateMeshVertices(m_snowMesh, mesh.vertices);
        }
        // chase camera: the rig's yaw eases behind the car unless the player is looking around
        const Vec3 fwd = m_body.state.rotation.Rotate({0, 0, -1});
        const float carYaw = std::atan2(-fwd.x, -fwd.z);
        if (m_input && m_input->IsMouseDown(MouseButton::Right)) {
            const Vec2 d = m_input->MouseDelta();
            m_rig.Look(-d.x * 0.004f, -d.y * 0.004f);
            m_looking = 1.0f;
        } else {
            m_looking = std::max(0.0f, m_looking - dt);
            if (m_looking <= 0.0f) { m_rig.yaw = cam::SmoothDampAngle(m_rig.yaw, carYaw, m_yawVel, 0.35f, dt); }
        }
        m_rig.distance = 6.5f, m_rig.pivotOffset = {0, 1.2f, 0}, m_rig.shoulder = 0.0f, m_rig.fov = 1.0f;
        m_pose = m_rig.Update(m_body.state.position, dt);
    }

    void Draw() {
        const Vec2 window = m_input ? m_input->WindowSize() : Vec2{1280, 720};
        const int w = std::max(int(window.x), 64), h = std::max(int(window.y), 64);
        if (!m_target.IsValid() || w != m_tw || h != m_th) {
            if (m_target.IsValid()) { m_r3->DestroyViewTarget(m_target); }
            m_target = m_r3->CreateViewTarget(w, h), m_tw = w, m_th = h;
        }
        const Vec3 look = m_pose.rotation.Rotate({0, 0, -1});
        Camera3D cam = Camera3D::LookAt(m_pose.position, m_pose.position + look, m_pose.fovY);
        cam.zNear = 0.05f, cam.zFar = 500.0f;
        m_r3->BeginView(m_target, cam, Color::FromHex(0xA9C4DEFF));
        m_r3->SetAmbient(Color::FromHex(0xB4C6DAFF), Color::FromHex(0x4A443CFF));
        ShadowSettings sh;
        sh.distance = 60.0f, sh.cascades = 3;
        m_r3->SetShadows(sh);
        m_r3->AddLight(Light3D::Sun({-0.55f, -0.6f, 0.45f}, Color::FromHex(0xFFF2DEFF), 1.8f, true)); // low sun: ruts cast shade
        { // the ground around the snow field (not under it: ruts go below 0)
            const float x0 = kSnowOrigin.x, x1 = kSnowOrigin.x + kSnowCells * kSnowCell, z0 = kSnowOrigin.y, z1 = kSnowOrigin.y + kSnowCells * kSnowCell;
            const float e = 200.0f;
            const Material3D dirt = Mat(0x6B6355FF, 0.0f, 0.95f);
            auto quad = [&](float ax, float az, float bx, float bz) { m_r3->Draw(m_ground, dirt, Mat4::Trs({(ax + bx) * 0.5f, 0.0f, (az + bz) * 0.5f}, {}, {bx - ax, 1, bz - az})); };
            quad(-e, -e, e, z0), quad(-e, z1, e, e), quad(-e, z0, x0, z1), quad(x1, z0, e, z1);
        }
        const float half = kSnowCells * kSnowCell * 0.5f;
        m_r3->Draw(m_snowMesh, Mat(0xE2E7EEFF, 0.0f, 0.75f), Mat4::Translation({kSnowOrigin.x + half, 0.0f, kSnowOrigin.y + half}));
        // the car: body, cabin, wheels (spin + steer from the model)
        const Quat rot = m_body.state.rotation;
        const Vec3 pos = m_body.state.position;
        auto local = [&](Vec3 p) { return pos + rot.Rotate(p); };
        m_r3->Draw(m_box, Mat(0xB8332EFF, 0.3f, 0.35f), Mat4::Trs(local({0, 0.05f, 0}), rot, {1.8f, 0.55f, 4.4f}));
        m_r3->Draw(m_box, Mat(0x22262CFF, 0.1f, 0.2f), Mat4::Trs(local({0, 0.5f, 0.25f}), rot, {1.55f, 0.5f, 2.2f}));
        const auto& descs = m_car->Desc().wheels;
        for (std::size_t i = 0; i < descs.size() && i < m_car->Wheels().size(); ++i) {
            const vehicle::WheelDesc& d = descs[i];
            const vehicle::WheelState& s = m_car->Wheels()[i];
            const float drop = d.restLength - s.compression;
            const Vec3 centre = local(d.mount + Vec3{0, -drop + 0.0f, 0});
            const Quat wr = rot * Quat::AxisAngle({0, 1, 0}, -s.steer) * Quat::AxisAngle({1, 0, 0}, -s.spin);
            const float radius = d.tyre.radius;
            m_r3->Draw(m_wheel, Mat(0x1A1A1AFF, 0.0f, 0.9f), Mat4::Trs(centre, wr, {0.24f, radius * 2.0f, radius * 2.0f}));
        }
        // gantry + ropes (each segment a thin box from point to point)
        m_r3->Draw(m_box, Mat(0x8A8F96FF, 0.8f, 0.4f), Mat4::Trs({0, 3.05f, kGantryZ}, {}, {8.0f, 0.15f, 0.15f}));
        for (const float x : {-4.0f, 4.0f}) { m_r3->Draw(m_box, Mat(0x8A8F96FF, 0.8f, 0.4f), Mat4::Trs({x, 1.5f, kGantryZ}, {}, {0.15f, 3.1f, 0.15f})); }
        for (std::size_t r = 0; r < m_ropes.size(); ++r) {
            const auto pts = m_ropes[r].Points();
            const Material3D m = Mat(r % 2 ? 0x2F7FD0FF : 0xE0B020FF, 0.0f, 0.8f);
            for (std::size_t i = 1; i < pts.size(); ++i) {
                const Vec3 a = pts[i - 1], b = pts[i], d = b - a;
                const float len = d.Length();
                if (len < 1e-4f) { continue; }
                m_r3->Draw(m_box, m, Mat4::Trs((a + b) * 0.5f, cam::LookRotation(d), {0.09f, 0.09f, len}));
            }
        }
        m_r3->EndView();
        SpriteDraw s;
        s.texture = m_target, s.space = DrawSpace::Canvas, s.transform.position = {0.5f, 0.5f}, s.size = {1, 1}, s.layer = -30000;
        m_r2->DrawSprite(s);
        auto text = [&](const std::string& t, float y, Color c = Color::White()) { m_r2->DrawText(t, {0.01f, y}, 0.026f, c, 30000, DrawSpace::Canvas); };
        m_r2->DrawRect({0.5f, 0.045f}, {1.0f, 0.09f}, 0.0f, Color{0, 0, 0, 0.45f}, 29000, DrawSpace::Canvas); // (readable over snow)
        const int gear = m_car->Gear();
        text(Format("{} km/h   gear {}   {} rpm{}{}", int(std::abs(m_car->Speed()) * 3.6f + 0.5f), gear < 0 ? std::string("R") : gear == 0 ? std::string("N") : std::to_string(gear),
                    int(m_car->Rpm()), InSnow(pos.x, pos.z) ? "   (snow)" : "", m_traction ? (m_tcCut > 0.05f ? "   TC active" : "   TC on") : "   TC off"), 0.03f);
        text("W/S throttle / brake (S stopped = reverse)  A/D steer  Space handbrake  T traction control  R reset  RMB look  Esc menu", 0.065f, Color{0.85f, 0.9f, 1, 1});
    }

    IRenderer2D* m_r2 = nullptr;
    IRenderer3D* m_r3 = nullptr;
    IInput* m_input = nullptr;
    MeshId m_box{}, m_wheel{}, m_sphere{}, m_ground{}, m_snowMesh{};
    TextureId m_target{};
    int m_tw = 0, m_th = 0;
    std::unique_ptr<vehicle::Vehicle> m_car;
    vehicle::RigidBody m_body;
    std::unique_ptr<ground::SoftGround> m_snow;
    std::vector<rope::Rope> m_ropes;
    cam::ThirdPersonRig m_rig;
    cam::Pose m_pose;
    float m_accumulator = 0.0f, m_yawVel = 0.0f, m_looking = 0.0f;
    bool m_reverse = false, m_traction = true;
    float m_tcCut = 0.0f; ///< traction control's throttle cut (0..0.85)
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "DriveRange";
    CommandLine cli("drive_range", "A car on a snow field with a rope curtain: the engine's vehicle, soft-ground and rope models together.");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ui::PauseMenuModule>());
    engine.AddModule(std::make_unique<DriveModule>());
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
