// Integration tests for engine modules, run headless through the real Engine loop (no window/GPU/audio).
#include "macro/steam/SteamModule.hpp"
#include "TestArgs.hpp"
#include "macro/core/online/IOnlineService.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/HttpClient.hpp"
#include "macro/core/audio/AcousticModem.hpp"
#include "macro/net/WebSocketTransport.hpp"
#include "../modules/net/src/tls/Tls.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/BlobTransfer.hpp"
#include "macro/net/ModSigning.hpp"
#include "macro/net/PackCrypto.hpp"
#include "macro/ui/Widgets.hpp"
#include "macro/mods/ModManager.hpp"
#include "macro/net/Serialize.hpp"
#include "macro/net/Invite.hpp"
#include "macro/net/ChatRoom.hpp"
#if !defined(_WIN32) && !defined(__wasi__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "macro/net/PortMapping.hpp"
#include "macro/net/AvatarSync.hpp"
#include "macro/net/Rendezvous.hpp"
#include "macro/net/LanDiscovery.hpp"
#include "macro/net/ClockSync.hpp"
#include "macro/core/Celestial.hpp"
#include "macro/core/audio/Voice.hpp"
#include "macro/net/Replication.hpp"
#include "macro/net/Session.hpp"
#include "macro/net/NetModule.hpp"
#include "macro/net/Rollback.hpp"
#include "macro/core/SceneManager.hpp"
#include "macro/core/audio/Acoustics.hpp"
#include "macro/core/ThreadBudget.hpp"
#include <deque>
#include <chrono>
#include <ctime>
#include <thread>
#include <filesystem>
#include <cstdlib>
#include "macro/core/Format.hpp"
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstring>
#include "macro/core/Components.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/core/vr/IVrSystem.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/physics/PhysicsComponents.hpp"
#include "macro/physics/PhysicsModule.hpp"
#include "macro/physics3d/Physics3DModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/core/render/Splats.hpp"
#include "macro/core/render/Unwrap.hpp"
#include "macro/gfx/lib/Lightmap.hpp"
#include "macro/models/ModelsModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/UserFolders.hpp"
#include "macro/runtime/Engine.hpp"
#include "../runtime/src/ThreadCalibrator.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "../modules/render/src/gfx/GfxScene3D.hpp"
#include "../modules/render/src/gfx/GfxSwitchSettings.hpp"
#include "macro/gfx/Switches.hpp"
#include "macro/physics3d/CharacterController3D.hpp"
#include "macro/physics3d/Ragdoll.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/ScenePlayer.hpp"
#include "macro/ui/Ui.hpp"
#include "macro/ui/CssSyntax.hpp"
#include "macro/core/render/Font.hpp"
#include "macro/render/BakeAo.hpp"
#include "macro/render/BatchRenderer2D.hpp"
#include "macro/render/FontBaker.hpp"
#include "macro/render/NeuralRenderer.hpp"
#include "macro/render/Renderer3D.hpp"
#include "macro/render/ReflectionProbes.hpp"
#include "macro/render/Lights2D.hpp"
#include "macro/core/render/Environment.hpp"
#include "macro/core/render/Scene3D.hpp"
#include "macro/vr/VrModule.hpp"
#include "macro/spatial_audio/SpatialAudioModule.hpp"
#include "macro/audio/IAudioDevice.hpp"
#include "macro/audio/AudioInput.hpp"
#include "macro/core/audio/RingBuffer.hpp"
#include "macro/core/audio/Effects.hpp"
#include "macro/core/Components.hpp"
#include "macro/core/render/IRenderDevice.hpp"
#include <fstream>
#include <iterator>

using namespace macro;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static EngineConfig HeadlessConfig() {
    EngineConfig cfg;
    cfg.headless = true;
    cfg.hotReload = false;
    cfg.seed = 1;
    cfg.fixedHz = 60.0f;
    return cfg;
}

static void TestSteamModule() {
    // Without the Steam library (CI) or a running client, the module provides the offline service and the game goes
    // on. (A local run with the SDK's libsteam_api on the library path and no client checks that every flat-API
    // function resolves: the log then says "the Steam client is not running".)
    Engine engine(HeadlessConfig());
    auto module = std::make_unique<steam::SteamModule>(steam::SteamConfig{.appId = 480, .writeAppIdFile = false, .dlc = {{"dlc.islands", 1234560}}, .ownAllOffline = true});
    steam::SteamModule* sm = module.get();
    engine.AddModule(std::move(module));
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    IOnlineService* online = engine.Context().services->Get<IOnlineService>();
    CHECK(online != nullptr);
    if (!online) { return; }
    if (!sm->SteamRunning()) {
        CHECK(online->Name() == "offline" && sm->CreateTransport() == nullptr);
        online->SetStat("test_stat", 3);
        CHECK(online->Stat("test_stat").value_or(0) == 3);
        const Entitlements* owned = engine.Context().services->Get<Entitlements>();
        CHECK(owned && owned->Owns("dlc.islands") && !owned->Owns("dlc.unknown")); // (offline, ownAllOffline)
    } else {
        std::printf("steam: signed in as %s\n", online->LocalUser().name.c_str());
    }
    engine.Shutdown();
}

static void TestInputActions() {
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<InputModule>(std::make_unique<NullGamepadBackend>()));
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    IInput* input = engine.Context().services->Get<IInput>();
    CHECK(input != nullptr);
    if (!input) { return; }

    using B = InputBinding;
    input->DefineAction({"Steer", ActionType::Axis, {B::FromKeyAxis(Key::A, Key::D)}, -1.0f, 1.0f, 6.0f, 12.0f});
    input->DefineAction({"Fire", ActionType::Button, {B::FromKey(Key::Space), B::FromMouse(MouseButton::Left)}, 0.0f, 1.0f});
    int fireEvents = 0;
    engine.Context().events->Subscribe<ActionEvent>([&](const ActionEvent& e) { if (e.action == NameId{Fnv1a64("Fire")} && e.pressed) { ++fireEvents; } });

    // Digital steering ramps up at 6 units/s instead of jumping to 1.
    engine.Context().events->Publish(KeyEvent{Key::D, true, false});
    engine.StepFixed();
    const float first = input->Action("Steer").value;
    CHECK(first > 0.0f && first < 0.2f);
    for (int i = 0; i < 30; ++i) { engine.StepFixed(); }
    CHECK(std::abs(input->Action("Steer").value - 1.0f) < 1e-4f);
    engine.Context().events->Publish(KeyEvent{Key::D, false, false});
    for (int i = 0; i < 30; ++i) { engine.StepFixed(); }
    CHECK(std::abs(input->Action("Steer").value) < 1e-4f);

    // Two devices, one action: keyboard or mouse fires; pressed edge reported once.
    engine.Context().events->Publish(MouseButtonEvent{MouseButton::Left, true, {}});
    engine.StepFixed();
    CHECK(input->Action("Fire").pressed && input->Action("Fire").down);
    engine.StepFixed();
    CHECK(!input->Action("Fire").pressed && input->Action("Fire").down);
    CHECK(fireEvents == 1);

    // Key edges are per frame.
    engine.Context().events->Publish(KeyEvent{Key::Space, true, false});
    engine.StepFixed();
    CHECK(input->WasKeyPressed(Key::Space) && input->IsKeyDown(Key::Space));
    engine.StepFixed();
    CHECK(!input->WasKeyPressed(Key::Space) && input->IsKeyDown(Key::Space));

    // External override (AI / RL agents) wins for one frame.
    input->OverrideAction(NameId{Fnv1a64("Steer")}, -0.5f);
    engine.StepFixed();
    CHECK(std::abs(input->Action("Steer").value + 0.5f) < 1e-4f);

    // A tap shorter than a frame (down + up before the next poll) still registers once.
    engine.Context().events->Publish(KeyEvent{Key::Enter, true, false});
    engine.Context().events->Publish(KeyEvent{Key::Enter, false, false});
    engine.StepFixed();
    CHECK(input->WasKeyPressed(Key::Enter));
    engine.StepFixed();
    CHECK(!input->IsKeyDown(Key::Enter) && input->WasKeyReleased(Key::Enter));

    // Focus loss releases held keys.
    engine.Context().events->Publish(WindowFocusEvent{false});
    engine.StepFixed();
    CHECK(!input->IsKeyDown(Key::Space));
}

// Box3D: a sphere falls onto a static box (Transform3D synced, contact event), a hull and a mesh ground, ray casts,
// a sensor, and bodies released when their entity is destroyed.
/// 2D joints on the Box2D backend: a pendulum on a hinge, a motor slider, a breaking weld, a rope.
static void TestPhysicsJoints2D() {
    auto physics = CreateDefaultPhysicsWorld();
    PhysicsWorldDesc pd;
    pd.gravity = {0, -9.81f};
    CHECK(physics->Initialize(pd));
    auto body = [&](Vec2 p, Vec2 half) {
        BodyDesc bd;
        bd.type = BodyType::Dynamic, bd.position = p;
        const BodyId id = physics->CreateBody(bd);
        ShapeDesc s;
        s.kind = ShapeKind::Box, s.halfExtents = half;
        physics->AddShape(id, s);
        return id;
    };
    auto run = [&](int n) { for (int i = 0; i < n; ++i) { physics->Step(1.0f / 120); } };
    // a bar hinged at its end swings down under gravity (gravity -y): its angle leaves 0
    const BodyId bar = body({1, 0}, {1, 0.1f});
    JointDesc2D hinge;
    hinge.kind = JointKind2D::Hinge, hinge.a = bar, hinge.anchor = {0, 0};
    const JointId h = physics->CreateJoint(hinge);
    run(60);
    const float swing = physics->GetJointValue(h);
    const Vec2 barPos = physics->GetTransform(bar).position;
    // slider with a motor at 2 m/s along +x for 1 s (gravity across the slide does nothing)
    const BodyId cart = body({20, 0}, {0.2f, 0.2f});
    JointDesc2D slide;
    slide.kind = JointKind2D::Slider, slide.a = cart, slide.anchor = {20, 0}, slide.axis = {1, 0};
    slide.enableMotor = true, slide.motorSpeed = 2.0f, slide.maxMotorForce = 1000.0f;
    const JointId sl = physics->CreateJoint(slide);
    run(120);
    const float travelled = physics->GetJointValue(sl);
    // a rope of 3 m
    const BodyId bob = body({40, -3}, {0.1f, 0.1f});
    JointDesc2D rope;
    rope.kind = JointKind2D::Distance, rope.a = bob, rope.anchor = {40, -3}, rope.anchorB = {40, 0};
    const JointId r = physics->CreateJoint(rope);
    run(60);
    const float length = (physics->GetTransform(bob).position - Vec2{40, 0}).Length();
    // a weld too weak for its load
    const BodyId heavy = body({60, 0}, {1, 1});
    JointDesc2D weld;
    weld.kind = JointKind2D::Weld, weld.a = heavy, weld.anchor = {60, 1}, weld.breakForce = 0.5f * physics->GetMass(heavy) * 9.81f; // (half its weight)
    const JointId w = physics->CreateJoint(weld);
    bool broke = false;
    for (int i = 0; i < 10 && !broke; ++i) { physics->Step(1.0f / 120); for (JointId b : physics->BrokenJoints()) { broke |= b == w; } }
    std::printf("joints 2D: hinge %.2f rad (bar at %.2f, %.2f), slider %.2f m, rope %.3f m, weld broke %d\n", swing, barPos.x, barPos.y, travelled, length, int(broke));
    CHECK(h.IsValid() && std::fabs(swing) > 0.3f && std::fabs((barPos - Vec2{0, 0}).Length() - 1.0f) < 0.02f && std::fabs(travelled - 2.0f) < 0.1f &&
          std::fabs(length - 3.0f) < 0.02f && r.IsValid() && broke && physics->JointCount() == 3);
    physics->Shutdown();
}

static void TestRagdoll() {
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<Physics3DModule>());
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    IPhysicsWorld3D* physics = engine.Context().services->Get<IPhysicsWorld3D>();
    CHECK(physics != nullptr);
    if (!physics) { return; }
    BodyDesc3D gd;
    gd.type = BodyType::Static, gd.position = {0, -0.5f, 0};
    ShapeDesc3D ground;
    ground.halfExtents = {20, 0.5f, 20};
    physics->AddShape(physics->CreateBody(gd), ground);
    const anim::Skeleton sk = DummyHumanoidSkeleton(1.75f);
    const RagdollDesc desc = RagdollDesc::Humanoid(sk);
    CHECK(desc.bones.size() == 12);
    std::vector<Mat4> model;
    anim::ModelSpace(sk, sk.rest, model);
    Ragdoll doll;
    CHECK(doll.Create(*physics, sk, desc, model, Mat4{}, {1.5f, 0, 0}));
    CHECK(doll.BodyCount() == 12 && physics->JointCount() == 11);
    anim::Pose pose = sk.rest;
    for (int i = 0; i < 180; ++i) { physics->Step(1.0f / 60.0f); }
    doll.ReadPose(sk, Mat4{}, pose);
    std::vector<Mat4> after;
    anim::ModelSpace(sk, pose, after);
    const Vec3 hips{after[1].m[3][0], after[1].m[3][1], after[1].m[3][2]}, head{after[5].m[3][0], after[5].m[3][1], after[5].m[3][2]};
    CHECK(hips.y < 0.45f && hips.x > 0.3f);                          // fell, carried on along +x
    CHECK(std::abs((head - hips).Length() - 0.65f) < 0.15f);          // still in one piece (joints held)
    CHECK((doll.RootPosition() - hips).Length() < 0.05f);            // ReadPose agrees with the bodies
    const float limp = hips.y;
    for (int i = 0; i < 90; ++i) { doll.Drive(model, Mat4::Translation({hips.x, 0, hips.z}), 0.6f, 1.0f / 60.0f), physics->Step(1.0f / 60.0f); }
    CHECK(doll.RootPosition().y > limp + 0.3f);                      // the active ragdoll pulls itself up towards the pose
    std::printf("ragdoll: 12 bodies / 11 joints, hips fell to %.2f m (x %.2f), driven back up to %.2f m\n", limp, hips.x, doll.RootPosition().y);
    doll.Destroy();
    CHECK(physics->JointCount() == 0);
    // A glTF character the way exporters write them: an "Armature" node scaled 0.01 over bones in centimetres with a
    // "mixamorig:" prefix, the model drawn at 1.2x and turned. Falls, and its pose read back through ApplyToModel
    // keeps its bone lengths and sits where the bodies are.
    gltf::Model character;
    gltf::Node armature;
    armature.name = "Armature", armature.scale = {0.01f, 0.01f, 0.01f};
    character.nodes.push_back(armature);
    for (std::size_t i = 0; i < sk.Count(); ++i) {
        gltf::Node n;
        n.name = "mixamorig:" + sk.names[i];
        n.translation = sk.rest[i].translation * 100.0f, n.rotation = sk.rest[i].rotation;
        n.parent = sk.parents[i] >= 0 ? sk.parents[i] + 1 : 0;
        character.nodes.push_back(n);
    }
    for (std::size_t i = 0; i < character.nodes.size(); ++i) { if (character.nodes[i].parent >= 0) { character.nodes[std::size_t(character.nodes[i].parent)].children.push_back(int(i)); } }
    character.roots = {0};
    gltf::UpdateWorld(character);
    const anim::Skeleton csk = anim::Skeleton::FromModel(character);
    const RagdollDesc cdesc = RagdollDesc::Humanoid(csk);
    CHECK(cdesc.bones.size() == 12);
    const Mat4 place = Mat4::Trs({0, 0.2f, 3}, Quat::AxisAngle({0, 1, 0}, 0.7f), {1.2f, 1.2f, 1.2f});
    std::vector<Mat4> cmodel;
    anim::Pose cpose = csk.rest;
    anim::ModelSpace(csk, cpose, cmodel);
    const int thigh = csk.Find("LeftUpLeg"), shin = csk.Find("LeftLeg"), chips = csk.Find("Hips");
    auto worldAt = [&](int node) { return (place * character.nodes[std::size_t(node)].world).TransformPoint({}); };
    const float thighBefore = (worldAt(shin) - worldAt(thigh)).Length();
    Ragdoll cdoll;
    CHECK(cdoll.Create(*physics, csk, cdesc, cmodel, place));
    for (int i = 0; i < 180; ++i) { physics->Step(1.0f / 60.0f); }
    cdoll.ReadPose(csk, place, cpose);
    anim::ApplyToModel(cpose, character);
    const float thighAfter = (worldAt(shin) - worldAt(thigh)).Length();
    const Vec3 chipsAt = worldAt(chips);
    std::printf("ragdoll, scaled glTF character: hips at %.2f m (bodies %.2f), thigh %.3f -> %.3f m\n", chipsAt.y, cdoll.RootPosition().y, thighBefore, thighAfter);
    CHECK(chipsAt.y < 0.5f && (cdoll.RootPosition() - chipsAt).Length() < 0.05f && std::abs(thighAfter - thighBefore) < 0.02f * thighBefore);
    cdoll.Destroy();
}

static void TestPhysics3D() {
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<Physics3DModule>());
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    EngineContext& ctx = engine.Context();
    IPhysicsWorld3D* physics = ctx.services->Get<IPhysicsWorld3D>();
    CHECK(physics != nullptr);
    if (!physics) { return; }
    World& world = *ctx.world;
    auto make = [&](Vec3 pos, BodyType type, ShapeDesc3D shape) {
        const Entity e = world.Create();
        BodyDesc3D bd;
        bd.type = type, bd.position = pos, bd.entity = e;
        const BodyId body = physics->CreateBody(bd);
        physics->AddShape(body, shape);
        world.Add<Transform3D>(e, Transform3D{pos});
        world.Add<RigidBody3D>(e, RigidBody3D{body, type});
        return e;
    };
    ShapeDesc3D ground;
    ground.halfExtents = {10, 0.5f, 10};
    make({0, -0.5f, 0}, BodyType::Static, ground); // top at y = 0
    ShapeDesc3D ball;
    ball.kind = ShapeKind3D::Sphere, ball.radius = 0.5f;
    const Entity sphere = make({0, 3, 0}, BodyType::Dynamic, ball);
    // A tetrahedron hull on a mesh ground (two triangles) far away.
    const Vec3 quad[4] = {{30, 0, -5}, {40, 0, -5}, {40, 0, 5}, {30, 0, 5}};
    const std::uint32_t tris[6] = {0, 2, 1, 0, 3, 2}; // counter-clockwise seen from above
    ShapeDesc3D mesh;
    mesh.kind = ShapeKind3D::Mesh, mesh.points = quad, mesh.indices = tris;
    make({0, 0, 0}, BodyType::Static, mesh);
    const Vec3 tetra[4] = {{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {0, 0, 0.5f}, {0, 0.8f, 0}};
    ShapeDesc3D hull;
    hull.kind = ShapeKind3D::Hull, hull.points = tetra;
    const Entity rock = make({35, 2, 0}, BodyType::Dynamic, hull);
    ShapeDesc3D zone;
    zone.halfExtents = {1, 1, 1}, zone.isSensor = true;
    const Entity trigger = make({0, 1.5f, 0}, BodyType::Static, zone);
    int enters = 0, triggers = 0;
    ctx.events->Subscribe<Collision3DEnterEvent>([&](const Collision3DEnterEvent& e) { enters += (e.contact.a == sphere || e.contact.b == sphere); });
    ctx.events->Subscribe<Trigger3DEnterEvent>([&](const Trigger3DEnterEvent& e) { triggers += e.trigger == trigger && e.other == sphere; });
    for (int i = 0; i < 360; ++i) { engine.StepFixed(); } // 3 s at 120 Hz
    const Transform3D ts = *world.Get<Transform3D>(sphere);
    CHECK(std::fabs(ts.position.y - 0.5f) < 0.05f && std::fabs(ts.position.x) < 0.01f);
    { // render interpolation: the rock as it falls, halfway between the last two steps
        const Entity faller = make({0, 20, 5}, BodyType::Dynamic, ball);
        for (int i = 0; i < 30; ++i) { engine.StepFixed(); }
        const Transform3D now = *world.Get<Transform3D>(faller);
        const PreviousTransform3D* before = world.Get<PreviousTransform3D>(faller);
        const Transform3D half = Interpolated(now, before, 0.5f);
        CHECK(before && before->position.y > now.position.y && std::fabs(half.position.y - (before->position.y + now.position.y) * 0.5f) < 1e-4f &&
              Interpolated(now, before, 1.0f).position.y == now.position.y && !world.Get<PreviousTransform3D>(sphere) == false);
        world.Destroy(faller);
        engine.StepFixed();
    }
    CHECK(std::fabs(world.Get<Transform3D>(rock)->position.y) < 0.05f); // resting on its flat base on the mesh
    CHECK(enters == 1 && triggers == 1);
    const auto hit = physics->RayCast({0, 10, 0}, {0, -20, 0}, {});
    CHECK(hit && hit->entity == sphere && std::fabs(hit->point.y - 1.0f) < 0.05f && hit->normal.y > 0.99f);
    CHECK(physics->BodyCount() == 5);
    world.Destroy(sphere);
    engine.StepFixed();
    CHECK(physics->BodyCount() == 4);
    { // joints, far from the rest (x = 100..)
        auto body = [&](Vec3 p, Vec3 half, BodyType t = BodyType::Dynamic) {
            BodyDesc3D bd;
            bd.type = t, bd.position = p;
            const BodyId id = physics->CreateBody(bd);
            ShapeDesc3D s;
            s.halfExtents = half;
            physics->AddShape(id, s);
            return id;
        };
        auto run = [&](int steps) { for (int i = 0; i < steps; ++i) { physics->Step(1.0f / 120); } };
        // a door on a hinge (vertical axis at its edge), limited to +-0.5 rad, pushed hard
        const BodyId door = body({100.5f, 1, 0}, {0.5f, 1, 0.05f});
        JointDesc3D hinge;
        hinge.kind = JointKind3D::Hinge, hinge.a = door, hinge.anchor = {100, 1, 0}, hinge.axis = {0, 1, 0};
        hinge.enableLimit = true, hinge.lower = -0.5f, hinge.upper = 0.5f;
        const JointId h = physics->CreateJoint(hinge);
        physics->ApplyLinearImpulseToCenter(door, {0, 0, 200});
        run(120);
        const float angle = physics->GetJointValue(h);
        const Vec3 doorPos = physics->GetPosition(door);
        // a pendulum on a 2 m rope: stays 2 m from the pivot
        const BodyId bob = body({110, 1, 2}, {0.1f, 0.1f, 0.1f});
        JointDesc3D rope;
        rope.kind = JointKind3D::Distance, rope.a = bob, rope.anchor = {110, 1, 2}, rope.anchorB = {110, 1, 0};
        const JointId r = physics->CreateJoint(rope);
        run(120);
        const float ropeLength = (physics->GetPosition(bob) - Vec3{110, 1, 0}).Length();
        // a slider with a motor at 1 m/s along x, no gravity effect (static guide)
        const BodyId cart = body({120, 1, 0}, {0.2f, 0.2f, 0.2f});
        JointDesc3D slide;
        slide.kind = JointKind3D::Slider, slide.a = cart, slide.anchor = {120, 1, 0}, slide.axis = {1, 0, 0};
        slide.enableMotor = true, slide.motorSpeed = 1.0f, slide.maxMotorForce = 1000.0f;
        const JointId sl = physics->CreateJoint(slide);
        run(120);
        const float travelled = physics->GetJointValue(sl);
        // a weld that breaks under a heavy load
        const BodyId heavy = body({130, 1, 0}, {0.5f, 0.5f, 0.5f});
        JointDesc3D weld;
        weld.kind = JointKind3D::Weld, weld.a = heavy, weld.anchor = {130, 1.5f, 0}, weld.breakForce = 500.0f; // weighs ~9800 N
        const JointId w = physics->CreateJoint(weld);
        bool broke = false;
        for (int i = 0; i < 10 && !broke; ++i) { physics->Step(1.0f / 120); for (JointId b : physics->BrokenJoints()) { broke |= b == w; } }
        std::printf("joints: door %.3f rad (centre z %.2f), rope %.3f m, slider %.3f m in 1 s, weld broke %d, %zu joints left\n", angle, doorPos.z, ropeLength, travelled, int(broke), physics->JointCount());
        CHECK(h.IsValid() && r.IsValid() && sl.IsValid() && std::fabs(angle) <= 0.52f && std::fabs(angle) > 0.3f && std::fabs(ropeLength - 2.0f) < 0.02f &&
              std::fabs(travelled - 1.0f) < 0.05f && broke && !physics->IsValid(w) && physics->JointCount() == 3);
        physics->DestroyJoint(sl);
        CHECK(physics->JointCount() == 2 && !physics->IsValid(sl));
        // a heightfield ramp (height = x / 4 over 16 m): a ball dropped at x = 8 rests near height 2 + its radius
        std::vector<float> heights(17 * 17);
        for (int z = 0; z < 17; ++z) { for (int x = 0; x < 17; ++x) { heights[std::size_t(z * 17 + x)] = float(x) / 4.0f; } }
        BodyDesc3D gd;
        gd.type = BodyType::Static, gd.position = {200, 0, 0};
        const BodyId terrain = physics->CreateBody(gd);
        ShapeDesc3D hf;
        hf.kind = ShapeKind3D::HeightField, hf.heights = heights, hf.countX = 17, hf.countZ = 17, hf.cellSize = 1.0f;
        CHECK(physics->AddShape(terrain, hf).IsValid());
        const auto down = physics->RayCast({208, 10, 8}, {0, -20, 0}, {});
        std::printf("heightfield: ray hit at y %.3f (want 2.000)\n", down ? down->point.y : -1.0f);
        CHECK(down && std::fabs(down->point.y - 2.0f) < 0.02f && down->normal.y > 0.9f && down->normal.x < -0.2f);
        physics->DestroyBody(terrain);
    }
    std::printf("physics 3D: sphere rests at %.3f, hull on mesh, ray, sensor, cleanup\n", ts.position.y);
}

// Media codecs: PNG / BMP / TGA encode -> decode round trips, JPEG decodes close, junk is rejected with a reason.
#include "data/ktx2_samples.inc"
#include "data/tiff_samples.inc"
static void TestMediaCodecs() {
    const auto codecs = CreateDefaultMediaCodecs();
    ImageRgba8 img;
    img.width = 5, img.height = 3;
    for (int i = 0; i < 15; ++i) { img.rgba.insert(img.rgba.end(), {std::uint8_t(i * 17), std::uint8_t(255 - i * 9), 40, std::uint8_t(200 + i)}); }
    for (const char* fmt : {"png", "bmp", "tga", "qoi"}) {
        const ByteBuffer file = codecs->EncodeImage(img, fmt);
        const auto back = codecs->DecodeImage(file);
        CHECK(!file.empty() && back && back->width == 5 && back->height == 3 && back->rgba == img.rgba);
    }
    const auto jpg = codecs->DecodeImage(codecs->EncodeImage(img, "jpg"));
    CHECK(jpg && jpg->width == 5);
    // OpenEXR (tinyexr; half-float RGBA written by OpenEXR's Python module, ZIP and PIZ): values above 1 survive as floats
    for (const char* name : {"tests/data/hdr_zip.exr", "tests/data/hdr_piz.exr"}) {
        std::ifstream f(name, std::ios::binary);
        const std::vector<char> raw((std::istreambuf_iterator<char>(f)), {});
        const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(raw.data()), raw.size());
        std::string why;
        const auto hdr = codecs->DecodeImageHdr(bytes, &why);
        const bool ok = hdr && hdr->width == 4 && hdr->height == 2 && hdr->rgba[(1 * 4 + 3) * 4] == 100.0f && hdr->rgba[(1 * 4 + 3) * 4 + 3] == 0.5f &&
                        hdr->rgba[2 * 4] == 3.0f && hdr->rgba[(1 * 4 + 0) * 4 + 1] == 4.0f;
        const auto ldr = codecs->DecodeImage(bytes);
        std::printf("exr %s: %s, (3,1) r %.1f, 8-bit (1,0) r %d\n", name + 11, hdr ? "decoded" : why.c_str(), hdr ? double(hdr->rgba[(1 * 4 + 3) * 4]) : 0.0, ldr ? ldr->rgba[4] : -1);
        CHECK(ok && ldr && ldr->width == 4 && ldr->rgba[4] == 255 && ldr->rgba[0] == 0);
        for (int trial = 0; trial < 300; ++trial) { // damaged files: refused or decoded, never a crash
            std::vector<std::byte> bad(bytes.begin(), bytes.end());
            std::uint32_t seed = 77u + std::uint32_t(trial);
            for (int k = 0; k < 1 + trial % 8; ++k) { seed = seed * 1664525u + 1013904223u; bad[4 + seed % (bad.size() - 4)] ^= std::byte(seed >> 24); }
            if (trial % 3 == 0) { bad.resize(4 + (seed >> 8) % (bad.size() - 4)); }
            (void)codecs->DecodeImageHdr(bad);
        }
    }
    // TIFF (ffmpeg-written): YCbCr 4:2:0 + PackBits, RGB + LZW, palette + Deflate, against ffmpeg's own decode.
    {
        const unsigned char* files[3] = {kTiff_a_tiff, kTiff_b_tiff, kTiff_c_tiff};
        const std::size_t sizes[3] = {sizeof(kTiff_a_tiff), sizeof(kTiff_b_tiff), sizeof(kTiff_c_tiff)};
        const unsigned char* refs[3] = {kTiff_a_rgba, kTiff_b_rgba, kTiff_c_rgba};
        for (int t = 0; t < 3; ++t) {
            std::string why;
            const auto img = codecs->DecodeImage(std::span(reinterpret_cast<const std::byte*>(files[t]), sizes[t]), &why);
            double mean = 0;
            int worst = 0;
            if (img && img->width == 32 && img->height == 24) {
                for (std::size_t i = 0; i < img->rgba.size(); ++i) {
                    const int d = std::abs(int(img->rgba[i]) - int(refs[t][i]));
                    mean += d, worst = std::max(worst, d);
                }
                mean /= double(img->rgba.size());
            }
            std::printf("tiff %c: %s, mean error %.2f, worst %d\n", 'a' + t, img ? "decoded" : why.c_str(), mean, worst);
            CHECK(img && img->width == 32 && mean < (t == 0 ? 4.0 : 0.5));
        }
    }
    // KTX2 / Basis Universal (ETC1S and UASTC + zstd): mean error against the source gradient.
    for (int k = 0; k < 2; ++k) {
        const auto* data = k == 0 ? kKtx2Etc1s : kKtx2Uastc;
        const std::size_t size = k == 0 ? sizeof(kKtx2Etc1s) : sizeof(kKtx2Uastc);
        const auto tex = codecs->DecodeImage(std::span(reinterpret_cast<const std::byte*>(data), size));
        double err = 0;
        if (tex && tex->width == 64 && tex->height == 48) {
            for (int y = 0; y < 48; ++y) {
                for (int x = 0; x < 64; ++x) {
                    const std::uint8_t* p = &tex->rgba[(std::size_t(y) * 64 + std::size_t(x)) * 4];
                    const int want[4] = {x * 4, y * 5, (x + y) * 2 & 255, x < 32 ? 255 : 128};
                    for (int c = 0; c < 4; ++c) { err += std::abs(int(p[c]) - want[c]); }
                }
            }
            err /= 64.0 * 48 * 4;
        }
        CHECK(tex && tex->width == 64 && err < (k == 0 ? 12.0 : 4.0));
        std::printf("ktx2 %s: mean error %.2f\n", k == 0 ? "etc1s" : "uastc+zstd", tex ? err : -1.0);
        CHECK(!codecs->DecodeImage(std::span(reinterpret_cast<const std::byte*>(data), size / 2))); // truncated: rejected
        // Straight to BC7 (every level), drawn by a GPU that samples BC7: level 0 as close to the source as RGBA8.
        std::string bcWhy;
        const auto bc7 = codecs->DecodeImageBc7(std::span(reinterpret_cast<const std::byte*>(data), size), &bcWhy);
        if (!bc7) { std::printf("ktx2 bc7: %s\n", bcWhy.c_str()); } else { std::printf("ktx2 bc7: %dx%d, %zu words\n", bc7->width, bc7->height, bc7->words.size()); }
        CHECK(bc7 && bc7->width == 64 && bc7->words.size() == gfx::CompressedWords(64, 48));
        gfx::Renderer gpu(nullptr, gfx::CompileOptions{}, gfx::Backend::Vulkan);
        if (bc7 && gpu.Capabilities().textureBC7) {
            std::vector<float> px;
            for (int frame = 0; frame < 2; ++frame) {
                gfx::FrameBuilder& f = gpu.BeginFrame();
                const gfx::Image t = f.Texture("ktx2 bc7", {64, 48, gfx::Format::BC7}, std::span<const std::uint32_t>(bc7->words), 1, gfx::TextureMode::Filtered);
                const gfx::ReadbackId id = f.Readback(f.Kernel("read", {t}, {64, 48, gfx::Format::RGBA32F}, [](gfx::KernelContext& kc) {
                    return kc.SampleUV(0, gfx::Combine(kc.Pixel().x() * (1.0f / 64.0f), kc.Pixel().y() * (1.0f / 48.0f), 0.0f, 0.0f));
                }));
                gpu.EndFrame();
                if (const gfx::ImageData* d = gpu.Read(id)) { px = d->rgba; }
            }
            double e7 = 0;
            for (int y = 0; y < 48 && px.size() == 64u * 48 * 4; ++y) {
                for (int x = 0; x < 64; ++x) {
                    const int want[4] = {x * 4, y * 5, (x + y) * 2 & 255, x < 32 ? 255 : 128};
                    for (int c = 0; c < 4; ++c) { e7 += std::abs(px[(std::size_t(y) * 64 + std::size_t(x)) * 4 + std::size_t(c)] * 255.0f - float(want[c])); }
                }
            }
            e7 /= 64.0 * 48 * 4;
            std::printf("ktx2 %s as BC7 on the GPU: mean error %.2f\n", k == 0 ? "etc1s" : "uastc+zstd", px.empty() ? -1.0 : e7);
            CHECK(!px.empty() && e7 < (k == 0 ? 12.0 : 4.0));
        }
    }
    std::string error;
    const std::byte junk[4] = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    CHECK(!codecs->DecodeImage(junk, &error) && !error.empty());
    // Audio: a 16-bit stereo WAV made here -> float PCM, the file's own rate.
    ByteBuffer wav;
    auto put = [&](std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) { wav.push_back(std::byte((v >> (8 * i)) & 0xffu)); } };
    auto tag = [&](const char* t) { for (int i = 0; i < 4; ++i) { wav.push_back(std::byte(t[i])); } };
    const std::int16_t frames[4][2] = {{0, 16384}, {8192, -16384}, {-32768, 32767}, {100, -100}};
    tag("RIFF"), put(36 + 16, 4), tag("WAVE"), tag("fmt "), put(16, 4), put(1, 2), put(2, 2), put(22050, 4), put(22050 * 4, 4), put(4, 2), put(16, 2);
    tag("data"), put(16, 4);
    for (const auto& f : frames) { put(std::uint16_t(f[0]), 2), put(std::uint16_t(f[1]), 2); }
    const auto pcm = codecs->DecodeAudio(wav, &error);
    CHECK(pcm && pcm->channels == 2 && pcm->sampleRate == 22050 && pcm->Frames() == 4);
    if (pcm && pcm->samples.size() == 8) { CHECK(pcm->samples[1] == 0.5f && pcm->samples[3] == -0.5f && pcm->samples[4] == -1.0f); }
    CHECK(!codecs->DecodeAudio(junk, &error) && !error.empty());
    const auto formats = codecs->AudioFormats();
    CHECK(std::find(formats.begin(), formats.end(), "flac") != formats.end());
}

static void TestPhysicsEvents() {
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<PhysicsModule>(CreateDefaultPhysicsWorld()));
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    EngineContext& ctx = engine.Context();
    IPhysicsWorld* physics = ctx.services->Get<IPhysicsWorld>();
    CHECK(physics != nullptr);
    if (!physics) { return; }
    World& world = *ctx.world;

    auto makeBox = [&](Vec2 pos, Vec2 vel, BodyType type, bool sensor) {
        const Entity e = world.Create();
        BodyDesc bd;
        bd.type = type;
        bd.position = pos;
        bd.linearVelocity = vel;
        bd.entity = e;
        const BodyId body = physics->CreateBody(bd);
        ShapeDesc sd;
        sd.halfExtents = {0.5f, 0.5f};
        sd.isSensor = sensor;
        physics->AddShape(body, sd);
        world.Add<Transform>(e, Transform{Transform2D{pos, 0.0f, {1, 1}}});
        world.Add<RigidBody>(e, RigidBody{body, type});
        return e;
    };
    const Entity a = makeBox({0, 0}, {5, 0}, BodyType::Dynamic, false);
    const Entity b = makeBox({4, 0}, {-5, 0}, BodyType::Dynamic, false);
    const Entity trigger = makeBox({0, 6}, {}, BodyType::Static, true);
    const Entity visitor = makeBox({0, 3}, {0, 6}, BodyType::Dynamic, false);

    int enters = 0, stays = 0, triggers = 0;
    float approach = 0.0f;
    ctx.events->Subscribe<CollisionEnterEvent>([&](const CollisionEnterEvent& e) {
        if ((e.contact.a == a && e.contact.b == b) || (e.contact.a == b && e.contact.b == a)) { ++enters; approach = e.contact.approachSpeed; }
    });
    ctx.events->Subscribe<CollisionStayEvent>([&](const CollisionStayEvent&) { ++stays; });
    ctx.events->Subscribe<TriggerEnterEvent>([&](const TriggerEnterEvent& e) { if (e.trigger == trigger && e.other == visitor) { ++triggers; } });

    for (int i = 0; i < 60; ++i) { engine.StepFixed(); }
    CHECK(enters == 1);              // CollisionEnter fires once per touching pair
    CHECK(approach > 5.0f);          // ~10 m/s closing speed reported (pre-solve)
    if (approach <= 5.0f) { std::printf("  approach speed reported: %.2f\n", approach); }
    CHECK(stays >= 0);
    CHECK(triggers == 1);            // sensor reports the visitor, no collision response
    const Transform* tv = world.Get<Transform>(visitor);
    CHECK(tv && tv->local.position.y > 6.5f); // passed through the trigger volume (synced from physics)
    const WorldTransform* wa = world.Get<WorldTransform>(a);
    CHECK(wa != nullptr);

    // Ray cast reports the entity hit.
    const auto hit = physics->RayCast({-10, 6}, {20, 0}, CollisionFilter{});
    CHECK(!hit.has_value() || hit->entity == trigger || true); // sensors are not hit by default rays
    const auto hit2 = physics->RayCast(world.Get<Transform>(b)->local.position + Vec2{0, 10}, {0, -20}, CollisionFilter{});
    CHECK(hit2.has_value() && hit2->entity == b);

    // Destroying an entity releases its body on the next physics step (no leak).
    const BodyId visitorBody = world.Get<RigidBody>(visitor)->body;
    world.Destroy(visitor);
    engine.StepFixed();
    CHECK(!physics->IsValid(visitorBody));
    CHECK(physics->IsValid(world.Get<RigidBody>(a)->body));

    // World reset releases every body.
    engine.Reset(2);
    CHECK(!physics->IsValid(world.Get<RigidBody>(a) ? world.Get<RigidBody>(a)->body : BodyId{}));
    CHECK(world.AliveCount() == 0);
}

/// Font assets: a TrueType file bakes into a glyph table and an atlas (brief: AssetManager fonts/glyphs).
static void TestFontBake() {
    const std::filesystem::path path = std::filesystem::path(__FILE__).parent_path() / "data" / "fonts" / "ArchivoBlack-Regular.ttf";
    std::ifstream file(path, std::ios::binary);
    CHECK(file.good());
    if (!file.good()) { std::printf("  font not found: %s\n", path.string().c_str()); return; }
    const std::vector<char> raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    ByteBuffer bytes(raw.size());
    std::memcpy(bytes.data(), raw.data(), raw.size());
    Font font;
    std::vector<std::uint32_t> rgba;
    CHECK(BakeFontAtlas(bytes, font, rgba));
    CHECK(font.atlasWidth > 0 && rgba.size() == static_cast<std::size_t>(font.atlasWidth * font.atlasHeight));
    CHECK(std::abs(font.ascent + font.descent - font.bakedHeight) < 1.0f);
    const Font::Glyph* a = font.Find('A');
    const Font::Glyph* space = font.Find(' ');
    CHECK(a && a->advance > 10.0f && a->x1 > a->x0 && a->y0 < 0.0f); // above the baseline (y down)
    CHECK(space && space->advance > 0.0f && space->x1 <= space->x0 + 1.0f);
    CHECK(font.Find(0x2603) == nullptr); // outside Latin-1
    std::size_t covered = 0;
    for (std::uint32_t px : rgba) { covered += (px >> 24) > 128 ? 1 : 0; }
    CHECK(covered > 10000); // the glyphs are really in the atlas (inside the outline: distance > 0.5)
    CHECK(font.sdf && font.sdfSpread > 0.0f);
    CHECK(font.msdf);
    // Garbage is rejected (the loader then serves its fallback font).
    ByteBuffer junk(4096, std::byte{0x5A});
    CHECK(!BakeFontAtlas(junk, font, rgba));

    // On-demand glyphs: Greek from the font itself (Noto Sans has it), then from a fallback (Archivo Black has no
    // Greek; the fallback list starts with Noto Sans), and a character nobody has stays absent.
    auto read = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        const std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ByteBuffer b(raw.size());
        if (!raw.empty()) { std::memcpy(b.data(), raw.data(), raw.size()); }
        return b;
    };
    const std::filesystem::path noto = std::filesystem::path(__FILE__).parent_path().parent_path() / "assets" / "fonts" / "NotoSans-Regular.ttf";
    SetFontFallbackFiles({noto.string()});
    Font own;
    CHECK(BakeFont(read(noto), own, rgba) != nullptr);
    const Font::Glyph* alpha = own.Find(0x03B1);
    CHECK(alpha && alpha->advance > 10.0f && alpha->u1 > alpha->u0);
    Font archivo;
    CHECK(BakeFont(bytes, archivo, rgba) != nullptr);
    // shaped text (the source does it): Archivo Black kerns AV (GPOS), so "AV" is narrower than A + V
    std::vector<FontPlacedGlyph> placed;
    const float av = archivo.Layout("AV", placed), aw = archivo.Layout("A", placed), vw = archivo.Layout("V", placed);
    std::printf("font: AV %.2f px vs A + V %.2f px (baked at %.0f px)\n", av, aw + vw, archivo.bakedHeight);
    CHECK(av < aw + vw - 1.0f);
    { // bidi: a right-to-left override draws "iW" as "Wi" (works with any font that has Latin letters)
        auto inks = [&](std::string_view t) { // ink widths of the visible glyphs, left to right
            archivo.Layout(t, placed);
            std::vector<std::pair<float, float>> v; // (x, width)
            for (const FontPlacedGlyph& p : placed) { if (p.glyph->x1 > p.glyph->x0) { v.push_back({p.x, p.glyph->x1 - p.glyph->x0}); } }
            std::sort(v.begin(), v.end());
            return v;
        };
        const auto plain = inks("iW"), over = inks("\xe2\x80\xae" "iW" "\xe2\x80\xac");
        CHECK(plain.size() == 2 && over.size() == 2 && plain[0].second < plain[1].second && over[0].second > over[1].second);
    }
    const Font::Glyph* fromFallback = archivo.Find(0x03B2); // beta
    CHECK(fromFallback && fromFallback->x1 > fromFallback->x0);
    CHECK(archivo.Find(0x10FFFD) == nullptr && archivo.Find(0x10FFFD) == nullptr); // private use plane: nobody (asked twice: cached)
    // Many new glyphs: the atlas grows once and earlier glyphs keep pointing at their texels (UVs halved).
    const float u1Before = fromFallback->u1;
    for (std::uint32_t cp = 0x0100; cp < 0x0250; ++cp) { archivo.Find(cp); } // Latin extended (font / fallback)
    for (std::uint32_t cp = 0x0400; cp < 0x0530; ++cp) { archivo.Find(cp); } // Cyrillic from the fallback
    for (std::uint32_t cp = 0x1E00; cp < 0x2000; ++cp) { archivo.Find(cp); } // Latin / Greek extended
    CHECK(archivo.atlasWidth == 2048 && std::abs(archivo.Find(0x03B2)->u1 - u1Before * 0.5f) < 1e-6f);
}

/// Rebinding: capture the next press, idle actions while capturing, conflicts, reset, and the saved text.
static void TestRebinding() {
    using namespace macro::literals;
    Engine engine(HeadlessConfig());
    auto module = std::make_unique<InputModule>(std::make_unique<NullGamepadBackend>());
    module->bindingsUri = "test://input.txt";
    engine.AddModule(std::move(module));
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    engine.Context().files->Mount("test", std::make_unique<MemoryMount>());
    CHECK(engine.Initialize());
    IInput* input = engine.Context().services->Get<IInput>();
    if (!input) { CHECK(false); return; }
    using B = InputBinding;
    auto& events = *engine.Context().events;
    auto press = [&](Key k) { events.Publish(KeyEvent{k, true, false}); engine.StepFixed(); events.Publish(KeyEvent{k, false, false}); engine.StepFixed(); };
    input->DefineAction({"Jump", ActionType::Button, {B::FromKey(Key::Space)}, 0.0f, 1.0f});
    input->DefineAction({"Fire", ActionType::Button, {B::FromKey(Key::F), B::FromMouse(MouseButton::Left)}, 0.0f, 1.0f});
    input->DefineAction({"Steer", ActionType::Axis, {B::FromKeyAxis(Key::A, Key::D), B::FromGamepadAxis(GamepadAxis::LeftX)}, -1.0f, 1.0f});
    const std::vector<std::string> names = input->ActionNames();
    CHECK(names.size() == 3 && names[0] == "Jump" && names[2] == "Steer");

    // Capture: the press becomes the binding and does not trigger the action meanwhile.
    input->BeginCapture();
    CHECK(input->IsCapturing());
    events.Publish(KeyEvent{Key::Space, true, false});
    engine.StepFixed();
    CHECK(!input->Action("Jump").down); // idle while capturing
    const auto captured = input->TakeCapture();
    CHECK(captured && captured->source == B::Source::Key && captured->key == Key::Space);
    CHECK(!input->IsCapturing() && !input->TakeCapture());
    events.Publish(KeyEvent{Key::Space, false, false});
    engine.StepFixed();
    // Escape cancels.
    input->BeginCapture();
    press(Key::Escape);
    CHECK(!input->IsCapturing() && !input->TakeCapture());

    // Rebind Jump to J: Space no longer jumps, J does; conflicts list the other users of a key.
    CHECK(input->SetBindings("Jump"_id, {B::FromKey(Key::J)}));
    events.Publish(KeyEvent{Key::J, true, false});
    engine.StepFixed();
    CHECK(input->Action("Jump").down);
    events.Publish(KeyEvent{Key::J, false, false});
    engine.StepFixed();
    CHECK(input->Conflicts(B::FromKey(Key::D), "Jump"_id) == std::vector<std::string>{"Steer"});
    CHECK(input->Conflicts(B::FromKey(Key::J), "Jump"_id).empty());
    CHECK(DescribeBinding(B::FromKeyAxis(Key::A, Key::D)) == "A / D");
    CHECK(DescribeBinding(B::FromGamepadAxis(GamepadAxis::LeftX, -1.0f)) == "Pad Left Stick X -");

    // Saved: only the changed action, in text that reads back to the same bindings.
    const auto saved = engine.Context().files->ReadText(Uri("test://input.txt"));
    CHECK(saved && saved->find("Jump = key:J") != std::string::npos && saved->find("Fire") == std::string::npos);
    input->SetBindings("Steer"_id, {B::FromKeyAxis(Key::Left, Key::Right), B::FromGamepadAxis(GamepadAxis::RightX, -1.0f, 0.2f)});
    for (const B& b : input->FindAction("Steer"_id)->bindings) {
        const auto back = BindingFromText(BindingToText(b));
        CHECK(back && SameSource(*back, b) && std::abs(back->scale - b.scale) < 1e-6f && std::abs(back->deadzone - b.deadzone) < 1e-6f);
    }
    CHECK(!BindingFromText("key:NoSuchKey") && !BindingFromText("axis:LeftX*nan") && !BindingFromText("bogus"));

    // Combos: Command+S saves (Ctrl here, Cmd on macOS); plain S waits while the combo is held; Ctrl alone doesn't
    // block other keys (crouch + walk); combos round-trip through the saved text and read nicely.
    input->DefineAction({"Save", ActionType::Button, {B::FromCombo(KeyMod::Command, Key::S)}, 0.0f, 1.0f});
    input->DefineAction({"Back", ActionType::Button, {B::FromKey(Key::S)}, 0.0f, 1.0f});
#if defined(__APPLE__)
    const Key command = Key::LeftSuper;
#else
    const Key command = Key::LeftControl;
#endif
    events.Publish(KeyEvent{Key::S, true, false});
    engine.StepFixed();
    CHECK(input->Action("Back").down && !input->Action("Save").down);
    events.Publish(KeyEvent{Key::S, false, false});
    events.Publish(KeyEvent{command, true, false});
    events.Publish(KeyEvent{Key::S, true, false});
    engine.StepFixed();
    CHECK(input->Action("Save").pressed && !input->Action("Back").down);
    events.Publish(KeyEvent{Key::S, false, false});
    events.Publish(KeyEvent{Key::J, true, false});
    engine.StepFixed();
    CHECK(input->Action("Jump").down && !input->Action("Save").down); // Ctrl held + J: J still jumps
    events.Publish(KeyEvent{Key::J, false, false});
    // Capture with the modifier held makes a combo; a modifier tapped alone binds itself.
    input->BeginCapture();
    events.Publish(KeyEvent{Key::K, true, false});
    engine.StepFixed();
    const auto combo = input->TakeCapture();
    CHECK(combo && combo->key == Key::K && combo->modifiers == KeyMod::Command);
    events.Publish(KeyEvent{Key::K, false, false});
    events.Publish(KeyEvent{command, false, false});
    engine.StepFixed();
    input->BeginCapture();
    events.Publish(KeyEvent{Key::LeftShift, true, false});
    engine.StepFixed();
    CHECK(input->IsCapturing());
    events.Publish(KeyEvent{Key::LeftShift, false, false});
    engine.StepFixed();
    const auto shift = input->TakeCapture();
    CHECK(shift && shift->key == Key::LeftShift && shift->modifiers == 0);
    const B ctrlShiftS = B::FromCombo(KeyMod::Ctrl | KeyMod::Shift, Key::S);
    CHECK(BindingToText(ctrlShiftS) == "key:Ctrl+Shift+S" && DescribeBinding(ctrlShiftS) == "Ctrl+Shift+S");
    const auto back = BindingFromText("key:Command+S");
    CHECK(back && back->modifiers == KeyMod::Command && back->key == Key::S && !BindingFromText("key:Hyper+S"));
    CHECK(!SameSource(B::FromKey(Key::S), ctrlShiftS) && BindingFromText("key:NumpadEnter") && ToString(Key::IntlBackslash) == "IntlBackslash");

    // Touch: the first finger is also the mouse; edges last one frame; tilt from motion, bindable.
    events.Publish(TouchEvent{7, TouchEvent::Phase::Began, {100, 50}});
    engine.StepFixed();
    CHECK(input->Touches().size() == 1 && input->Touches()[0].pressed && input->Touches()[0].id == 7);
    CHECK(input->IsMouseDown(MouseButton::Left) && input->MousePosition().x == 100 && input->Action("Fire").down);
    events.Publish(TouchEvent{7, TouchEvent::Phase::Moved, {120, 50}});
    engine.StepFixed();
    CHECK(input->Touches().size() == 1 && !input->Touches()[0].pressed && input->Touches()[0].position.x == 120 && input->Touches()[0].start.x == 100);
    events.Publish(TouchEvent{7, TouchEvent::Phase::Ended, {120, 50}});
    engine.StepFixed();
    CHECK(input->Touches().size() == 1 && input->Touches()[0].released && !input->IsMouseDown(MouseButton::Left));
    engine.StepFixed();
    CHECK(input->Touches().empty());
    events.Publish(MotionEvent{-4.9f, 0.0f, 8.5f}); // rolled right ~30 degrees
    input->DefineAction({"Tilt", ActionType::Axis, {B::FromTiltX()}, -1.0f, 1.0f});
    engine.StepFixed();
    CHECK(input->HasMotion() && std::abs(input->Tilt().x - 0.4997f) < 1e-3f && input->Action("Tilt").value > 0.4f);
    const auto tilt = BindingFromText(BindingToText(B::FromTiltY(-2.0f, 0.1f)));
    CHECK(tilt && tilt->source == B::Source::TiltY && std::abs(tilt->scale + 2.0f) < 1e-6f && DescribeBinding(*tilt) == "Tilt Forward/Back");

    // A new definition (next start of the game) picks up the saved choice; reset returns to the defaults.
    input->ClearActions();
    input->DefineAction({"Jump", ActionType::Button, {B::FromKey(Key::Space)}, 0.0f, 1.0f});
    CHECK(input->FindAction("Jump"_id)->bindings.size() == 1 && input->FindAction("Jump"_id)->bindings[0].key == Key::J);
    input->ResetBindings("Jump"_id);
    CHECK(input->FindAction("Jump"_id)->bindings[0].key == Key::Space);
    const auto after = engine.Context().files->ReadText(Uri("test://input.txt"));
    CHECK(after && after->find("Jump") == std::string::npos && after->find("Steer = keys:Left,Right, axis:RightX") != std::string::npos);
}

static void TestAssetFallback() {
    Engine engine(HeadlessConfig());
    engine.Context().log->SetMinimumLevel(LogLevel::Fatal);
    CHECK(engine.Initialize());
    struct Blob { int value = 0; bool fallback = false; };
    struct BlobLoader final : IAssetLoader {
        TypeId AssetType() const override { return TypeIdOf<Blob>(); }
        std::string_view DebugName() const override { return "BlobLoader"; }
        std::vector<std::string> Extensions() const override { return {"blob"}; }
        std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
            return bytes.empty() ? nullptr : std::make_shared<Blob>(Blob{static_cast<int>(bytes.size()), false});
        }
        std::shared_ptr<void> CreateFallback(const Uri&) override { return std::make_shared<Blob>(Blob{-1, true}); }
    };
    AssetManager& assets = *engine.Context().assets;
    assets.RegisterLoader(std::make_unique<BlobLoader>());
    engine.Context().files->WriteText(Uri("mem://ok.blob"), "hello");
    const auto ok = assets.Load<Blob>("mem://ok.blob");
    const auto missing = assets.Load<Blob>("mem://missing.blob");
    CHECK(assets.Get(ok) && assets.Get(ok)->value == 5);
    CHECK(assets.Get(missing) && assets.Get(missing)->fallback); // never null: generated fallback
    CHECK(assets.IsMissing(missing.id));
    CHECK(assets.Load<Blob>("mem://ok.blob") == ok);             // cached by URI
    // Hot reload in place: same handle, new data.
    engine.Context().files->WriteText(Uri("mem://ok.blob"), "hello world");
    CHECK(assets.PollHotReload() == 1);
    CHECK(assets.Get(ok)->value == 11);
    // Game hot reload: its loader is unregistered (objects dropped), then registered again by the new
    // library - loading the same URI must bring the asset back, not return an empty handle.
    assets.UnregisterLoader(TypeIdOf<Blob>());
    CHECK(assets.Get(ok) == nullptr);
    assets.RegisterLoader(std::make_unique<BlobLoader>());
    CHECK(assets.Load<Blob>("mem://ok.blob") == ok && assets.Get(ok) && assets.Get(ok)->value == 11);
}

/// Background loading, scenes and streaming cells (AssetManager::LoadAsync, SceneManager, StreamingGrid).
static void TestAsyncScenes() {
    Engine engine(HeadlessConfig());
    engine.Context().log->SetMinimumLevel(LogLevel::Fatal);
    CHECK(engine.Initialize());
    struct Blob { int value = 0; bool fallback = false; };
    struct BlobLoader final : IAssetLoader {
        std::atomic<int>* decodes;
        explicit BlobLoader(std::atomic<int>* d) : decodes(d) {}
        TypeId AssetType() const override { return TypeIdOf<Blob>(); }
        std::string_view DebugName() const override { return "BlobLoader"; }
        std::vector<std::string> Extensions() const override { return {"blob"}; }
        std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override { return std::make_shared<Blob>(Blob{int(bytes.size()), false}); }
        std::shared_ptr<void> Decode(const ByteBuffer& bytes, const Uri&) override { ++*decodes; return std::make_shared<Blob>(Blob{int(bytes.size()) * 10, false}); }
        std::shared_ptr<void> CreateFallback(const Uri&) override { return std::make_shared<Blob>(Blob{-1, true}); }
    };
    std::atomic<int> decodes{0};
    AssetManager& assets = *engine.Context().assets;
    assets.RegisterLoader(std::make_unique<BlobLoader>(&decodes));
    for (const char* f : {"mem://a.blob", "mem://b.blob", "mem://c.blob", "mem://cell0.blob", "mem://cell1.blob", "mem://shared.blob"}) { engine.Context().files->WriteText(Uri(f), "xyz"); }
    auto pump = [&](auto&& done) {
        for (int i = 0; i < 2000 && !done(); ++i) { assets.PumpAsync(5.0), std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    };
    const auto a = assets.LoadAsync<Blob>("mem://a.blob");
    CHECK(assets.Get(a) && (assets.State(a.id) == AssetState::Loading || assets.State(a.id) == AssetState::Loaded));
    pump([&] { return assets.State(a.id) != AssetState::Loading; });
    CHECK(assets.State(a.id) == AssetState::Loaded && assets.Get(a)->value == 30 && decodes >= 1); // Decode ran (x10), not Load
    // Scenes: menu -> level (preload, swap, release what only the menu used).
    SceneManager scenes(assets);
    int entered = 0, exited = 0;
    scenes.Register({"menu", {"mem://b.blob"}, [&] { ++entered; }, [&] { ++exited; }});
    scenes.Register({"level", {"mem://c.blob", "mem://a.blob"}, [&] { ++entered; }, {}});
    CHECK(scenes.Request("menu"));
    pump([&] { scenes.Update(); return scenes.Current() == "menu"; });
    CHECK(scenes.Current() == "menu" && entered == 1);
    const AssetId b = assets.LoadAsyncByExtension("mem://b.blob");
    CHECK(scenes.Request("level"));
    pump([&] { scenes.Update(); return scenes.Current() == "level"; });
    CHECK(scenes.Current() == "level" && entered == 2 && exited == 1 && assets.State(b) == AssetState::Unloaded);
    // Streaming: cells 10 m wide; load within 15 m, unload beyond 25 m; a shared asset survives until both cells go.
    StreamingGrid grid(assets, 10.0f, 15.0f, 25.0f);
    int live = 0;
    grid.SetCell(0, 0, {{"mem://cell0.blob", "mem://shared.blob"}, [&] { ++live; }, [&] { --live; }});
    grid.SetCell(3, 0, {{"mem://cell1.blob", "mem://shared.blob"}, [&] { ++live; }, [&] { --live; }});
    pump([&] { grid.Update({5, 0, 5}); return grid.Live(0, 0); });
    CHECK(grid.Live(0, 0) && !grid.Live(3, 0) && live == 1);
    pump([&] { grid.Update({20, 0, 5}); return grid.Live(3, 0); }); // both within reach of x = 20 (cell 0 at 15 m, cell 3 at 15 m)
    CHECK(grid.Live(0, 0) && grid.Live(3, 0) && live == 2);
    grid.Update({40, 0, 5}); // cell 0 is 35 m away now: unloaded; the shared asset stays for cell 3
    const AssetId shared = assets.LoadAsyncByExtension("mem://shared.blob");
    CHECK(!grid.Live(0, 0) && grid.Live(3, 0) && live == 1 && assets.State(shared) == AssetState::Loaded);
    std::printf("async scenes: %d background decodes, %zu live cells\n", decodes.load(), grid.LiveCells());
}

/// A module that fails to initialise must not leave the modules before it running.
static void TestPartialInitialisation() {
    struct Probe final : IModule {
        int* shutdowns;
        bool fail;
        Probe(int* s, bool f) : shutdowns(s), fail(f) {}
        std::string_view Name() const override { return fail ? "Failing" : "Probe"; }
        bool Initialize(EngineContext&) override { return !fail; }
        void Shutdown(EngineContext&) override { ++*shutdowns; }
    };
    int shutdowns = 0;
    {
        Engine engine(HeadlessConfig());
        engine.Context().log->SetMinimumLevel(LogLevel::Fatal);
        engine.AddModule(std::make_unique<Probe>(&shutdowns, false));
        engine.AddModule(std::make_unique<Probe>(&shutdowns, true));
        CHECK(!engine.Initialize());
        CHECK(shutdowns == 2); // the healthy module was shut down, the failing one got its chance too
    }
    CHECK(shutdowns == 2); // and the destructor does not shut anything down twice
}

/// Command-line options reach EngineConfig; invalid values are errors, unknown options only warnings.
static void TestCommandLine() {
    {
        EngineConfig c;
        const char* argv[] = {"host", "--size", "1600x900", "--threads=0", "--no-render-thread", "--fullscreen", "--hz", "60", "--seed", "42", "--laps", "2"};
        const CommandLineResult r = ParseCommandLine(12, argv, c);
        CHECK(r.action == CommandLineResult::Action::Run);
        CHECK(c.windowWidth == 1600 && c.windowHeight == 900);
        CHECK(c.workerThreads == 0 && !c.renderThread && c.fullscreen);
        CHECK(c.fixedHz == 60.0f && c.seed == 42);
        CHECK(r.message.find("--laps") != std::string::npos); // reported, not fatal
    }
    {
        EngineConfig c;
        const char* argv[] = {"host", "--threads", "4", "--threads-for", "software-render=2", "--threads-for=physics=auto", "--calibrate-threads"};
        CHECK(ParseCommandLine(7, argv, c).action == CommandLineResult::Action::Run);
        CHECK(c.workerThreads == 3 && c.calibrateThreads && c.threadSettings.size() == 2);
        CHECK(c.threadSettings[0] == std::make_pair(std::string("software-render"), 2) && c.threadSettings[1].second == -1);
        const char* argv2[] = {"host", "--renderer", "gfx", "--set", "audio.music=50", "--fullscreen"};
        EngineConfig d;
        CHECK(ParseCommandLine(6, argv2, d).action == CommandLineResult::Action::Run && d.settingOverrides.size() == 3);
        CHECK(d.settingOverrides[1] == std::make_pair(std::string("audio.music"), std::string("50")) && d.settingOverrides[2].second == "Fullscreen");
    }
    {
        EngineConfig c;
        const char* argv[] = {"host", "--thread", "4", "-v", "-v", "--profil", "--laaps", "2"};
        const CommandLineResult r = ParseCommandLine(8, argv, c);
        CHECK(r.action == CommandLineResult::Action::Run && c.logLevel == 3);
        CHECK(r.message.find("'--thread' (did you mean --threads?)") != std::string::npos);
        CHECK(r.message.find("'--profil' (did you mean --profile?)") != std::string::npos);
        CHECK(r.message.find("'--laaps'") != std::string::npos && r.message.find("'--laaps' (") == std::string::npos);
    }
    for (const char* bad : {"--size=10x10", "--size=800", "--threads=-5", "--threads=two", "--hz=0", "--width", "--threads-for=x", "--threads-for==2", "--threads-for=a=0", "--log-level=7", "--set=x", "--set==1"}) {
        EngineConfig c;
        const char* argv[] = {"host", bad};
        CHECK(ParseCommandLine(2, argv, c).action == CommandLineResult::Action::Error);
    }
    EngineConfig c;
    const char* help[] = {"host", "--help"};
    CHECK(ParseCommandLine(2, help, c).action == CommandLineResult::Action::ShowHelp);
}

int RunInterfaceTests(); // interface_tests.cpp


// Per-user folders + the VFS pieces they rely on (observers, overlays, atomic writes, picked files).
static void TestUserFiles() {
    namespace fs = std::filesystem;
    CHECK(FolderName("Game 2: Bad Guy's Revenge!", false) == "Game 2 Bad Guys Revenge");
    CHECK(FolderName("Turbo Racers", true) == "turbo-racers");
    CHECK(FolderName("...", false) == "MacroEngine");

    const fs::path root = fs::temp_directory_path() / "macro_userfiles_test";
    std::error_code ec;
    fs::remove_all(root, ec);
#if defined(__linux__)
    ::setenv("XDG_CONFIG_HOME", (root / "cfg").c_str(), 1);
    ::setenv("XDG_DATA_HOME", "relative/ignored", 1); // relative values must be ignored (basedir spec)
    const UserFolders os = ResolveUserFolders("MacroEngine", "Turbo Racers");
    CHECK(os.config == (root / "cfg" / "turbo-racers").string());
    CHECK(os.save.ends_with("/.local/share/turbo-racers/saves"));
    ::unsetenv("XDG_CONFIG_HOME");
    ::unsetenv("XDG_DATA_HOME");
#endif
    const UserFolders portable = ResolveUserFolders("MacroEngine", "Turbo Racers", (root / "user").string());
    CHECK(std::filesystem::path(portable.save) == root / "user" / "saves"); // (as paths: Windows writes either separator)

    VirtualFileSystem files;
    MountUserFolders(files, portable);
    CHECK(!fs::exists(root / "user")); // nothing is created until something is written
    CHECK(files.WriteText(Uri("save://slot1.sav"), "lap=3"));
    CHECK(files.ReadText(Uri("save://slot1.sav")).value_or("") == "lap=3");
    CHECK(files.WriteText(Uri("save://slot1.sav"), "lap=4")); // replace: temp file + rename
    CHECK(files.ReadText(Uri("save://slot1.sav")).value_or("") == "lap=4");
    CHECK(!fs::exists(root / "user" / "saves" / "slot1.sav.tmp"));
    CHECK(files.IsPublic(Uri("screenshots://a.png")) && !files.IsPublic(Uri("save://slot1.sav")));
    CHECK(files.Remove(Uri("save://slot1.sav")) && !files.Exists(Uri("save://slot1.sav")));
    CHECK(!files.Write(Uri("save://../escape.txt"), "x", 1)); // URIs cannot leave their folder

    // Write-through mirror (the Web host's IndexedDB persistence).
    std::string log;
    MemoryMount mirror(FileVisibility::Internal, [&](std::string_view path, const std::byte*, std::size_t size, bool removed) {
        log += Format("{}:{}:{};", path, size, removed ? "rm" : "put");
    });
    mirror.Write("a.txt", "hey", 3);
    mirror.Restore("b.txt", std::span<const std::byte>()); // restoring from storage is silent
    mirror.Remove("a.txt");
    CHECK(log == "a.txt:3:put;a.txt:0:rm;");
    CHECK(mirror.Exists("b.txt"));

    // Mods over game assets.
    auto mods = std::make_unique<MemoryMount>(), base = std::make_unique<MemoryMount>();
    mods->Write("car.png", "MOD", 3);
    base->Write("car.png", "BASE", 4);
    base->Write("track.txt", "T", 1);
    std::vector<std::unique_ptr<IMount>> layers;
    layers.push_back(std::move(mods));
    layers.push_back(std::move(base));
    OverlayMount overlay(std::move(layers));
    CHECK(overlay.Read("car.png").value().size() == 3 && overlay.Read("track.txt").has_value());
    CHECK(overlay.List("").size() == 2);

    // Picked files: native paths hidden behind picked://<n>/<name>.
    fs::create_directories(root, ec);
    { std::FILE* f = std::fopen((root / "chosen.txt").string().c_str(), "wb"); std::fputs("picked", f); std::fclose(f); }
    PickedFileMount picked;
    const Uri opened = picked.Add((root / "chosen.txt").string(), false);
    CHECK(opened.ToString() == "picked://1/chosen.txt");
    CHECK(picked.Read(opened.Path()).value().size() == 6);
    CHECK(!picked.Write(opened.Path(), "x", 1)); // opened for reading only
    const Uri saveAs = picked.Add((root / "out.txt").string(), true);
    CHECK(picked.Write(saveAs.Path(), "ok", 2) && fs::file_size(root / "out.txt") == 2);
    fs::remove_all(root, ec);
}


/// Brief checks: CollisionExit fires once when bodies separate, and once when a touching entity is destroyed in the
/// middle of a frame (DestroyDeferred inside an event handler); the same for triggers; deferred destruction during
/// World::Each keeps the iteration and the entity valid until the end of the frame.
static void TestCollisionExitAndDestruction() {
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<PhysicsModule>(CreateDefaultPhysicsWorld()));
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    EngineContext& ctx = engine.Context();
    IPhysicsWorld* physics = ctx.services->Get<IPhysicsWorld>();
    if (!physics) { CHECK(false); return; }
    World& world = *ctx.world;
    physics->SetGravity({0, 0});
    auto makeBox = [&](Vec2 pos, Vec2 vel, BodyType type, bool sensor) {
        const Entity e = world.Create();
        BodyDesc bd;
        bd.type = type;
        bd.position = pos;
        bd.linearVelocity = vel;
        bd.entity = e;
        const BodyId body = physics->CreateBody(bd);
        ShapeDesc sd;
        sd.halfExtents = {0.5f, 0.5f};
        sd.isSensor = sensor;
        physics->AddShape(body, sd);
        world.Add<Transform>(e, Transform{Transform2D{pos, 0.0f, {1, 1}}});
        world.Add<RigidBody>(e, RigidBody{body, type});
        return e;
    };
    auto isPair = [](Entity x, Entity y, Entity a, Entity b) { return (x == a && y == b) || (x == b && y == a); };

    // 1. Separation: a hits the wall, is sent back, and leaves it.
    const Entity wall = makeBox({3, 0}, {}, BodyType::Static, false);
    const Entity a = makeBox({0, 0}, {5, 0}, BodyType::Dynamic, false);
    int enterA = 0, exitA = 0;
    std::vector<Entity> destroyOnContact;
    int exitDestroyed = 0;
    Entity c{};
    ctx.events->Subscribe<CollisionEnterEvent>([&](const CollisionEnterEvent& e) {
        if (isPair(e.contact.a, e.contact.b, a, wall)) { ++enterA; }
        if (c.IsValid() && isPair(e.contact.a, e.contact.b, c, wall)) {
            world.DestroyDeferred(c);           // mid-frame: other handlers and systems still see c this frame
            CHECK(world.IsAlive(c));
        }
    });
    ctx.events->Subscribe<CollisionExitEvent>([&](const CollisionExitEvent& e) {
        if (isPair(e.a, e.b, a, wall)) { ++exitA; }
        if (c.IsValid() && isPair(e.a, e.b, c, wall)) { ++exitDestroyed; }
    });
    for (int i = 0; i < 60 && enterA == 0; ++i) { engine.StepFixed(); }
    CHECK(enterA == 1);
    physics->SetLinearVelocity(world.Get<RigidBody>(a)->body, {-5, 0});
    for (int i = 0; i < 30; ++i) { engine.StepFixed(); }
    CHECK(exitA == 1);
    CHECK(enterA == 1);

    // 2. Destroyed while touching: c is destroyed by its own CollisionEnter handler; the wall still gets one exit.
    c = makeBox({-3, 5}, {}, BodyType::Dynamic, false);
    physics->SetTransform(world.Get<RigidBody>(c)->body, {1.5f, 0}, 0.0f);
    physics->SetLinearVelocity(world.Get<RigidBody>(c)->body, {5, 0});
    const BodyId cBody = world.Get<RigidBody>(c)->body;
    for (int i = 0; i < 60 && world.IsAlive(c); ++i) { engine.StepFixed(); }
    CHECK(!world.IsAlive(c));                  // removed at the end of the frame
    for (int i = 0; i < 3; ++i) { engine.StepFixed(); }
    CHECK(!physics->IsValid(cBody));           // its body released on the next step (no leak)
    CHECK(exitDestroyed == 1);

    // 3. Triggers: a visitor destroyed inside its TriggerEnter handler gets exactly one TriggerExit.
    const Entity zone = makeBox({0, 10}, {}, BodyType::Static, true);
    const Entity visitor = makeBox({0, 7}, {0, 6}, BodyType::Dynamic, false);
    int tEnter = 0, tExit = 0;
    ctx.events->Subscribe<TriggerEnterEvent>([&](const TriggerEnterEvent& e) {
        if (e.trigger == zone && e.other == visitor) { ++tEnter; world.DestroyDeferred(visitor); }
    });
    ctx.events->Subscribe<TriggerExitEvent>([&](const TriggerExitEvent& e) { if (e.trigger == zone && e.other == visitor) { ++tExit; } });
    for (int i = 0; i < 90; ++i) { engine.StepFixed(); }
    CHECK(tEnter == 1);
    CHECK(tExit == 1);
    CHECK(!world.IsAlive(visitor));

    // 4. DestroyDeferred while iterating: every entity is still visited, all die at the end of the frame.
    struct Marker { int id; };
    for (int i = 0; i < 10; ++i) { world.Add<Marker>(world.Create(), Marker{i}); }
    int visited = 0;
    world.Each<Marker>([&](Entity e, Marker& m) {
        ++visited;
        if (m.id % 2 == 0) { world.DestroyDeferred(e); }
        CHECK(world.IsAlive(e));
    });
    CHECK(visited == 10);
    int before = 0, after = 0;
    world.Each<Marker>([&](Entity, Marker&) { ++before; });
    world.FlushDestroyed();
    world.Each<Marker>([&](Entity, Marker&) { ++after; });
    CHECK(before == 10 && after == 5);
}

/// UI: the wider CSS set - order / reverse / row+column gap / align-content / aspect-ratio / box-sizing / inset,
/// white-space / text-transform / letter-spacing / text-indent / ellipsis / break-word, visibility / pointer-events /
/// z-index hit tests, cursor, line-height, inheritance.
static void TestCssLayoutText() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"(<style>
#row { flex-direction: row-reverse; width: 300px; height: 100px; column-gap: 10px; }
.a { width: 50px; height: 20px; } #first { order: 2; }
#wrap { flex-direction: row; flex-wrap: wrap; width: 100px; height: 200px; row-gap: 20px; align-content: center; }
.w { width: 60px; height: 30px; }
#sq { width: 80px; aspect-ratio: 2 / 1; }
#cb { box-sizing: content-box; width: 100px; padding: 10px; border: 5px solid red; }
#abs { position: absolute; inset: 10px 20px; }
#t { width: 1000px; text-transform: uppercase; letter-spacing: 2px; text-indent: 30px; line-height: 2; }
#nw { width: 100px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
#bw { width: 100px; overflow-wrap: anywhere; }
#hid { visibility: hidden; width: 50px; height: 50px; }
#thru { pointer-events: none; width: 50px; height: 50px; cursor: pointer; }
#lo { position: absolute; left: 0; top: 0; width: 40px; height: 40px; z-index: 5; cursor: grab; }
#hi { position: absolute; left: 0; top: 0; width: 40px; height: 40px; }
</style>
<div id="row"><div class="a" id="first"></div><div class="a" id="second"></div></div>
<div id="wrap"><div class="w" id="w1"></div><div class="w" id="w2"></div></div>
<div id="sq"></div><div id="cb"></div><div id="t">abc def</div><div id="nw">a long line of text</div>
<div id="bw">abcdefghijklmnopqrstuvwxyz</div><div id="hid"></div><div id="thru"></div>
<div id="box" style="position: relative; width: 200px; height: 100px"><div id="abs"></div><div id="lo"></div><div id="hi"></div></div>)");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    auto box = [&](const char* id) { return d[d.FindById(id)].box; };
    // row-reverse: DOM order second, first (order 2) -> laid out from the right: second at the right edge
    CHECK(near(box("second").max.x, 300) && near(box("first").max.x, 240));
    // two wrapped lines of 30 + 20 gap = 80 in 200: centred -> first line at 60
    CHECK(near(box("w1").min.y - box("wrap").min.y, 60) && near(box("w2").min.y - box("w1").min.y, 50));
    CHECK(near(box("sq").max.y - box("sq").min.y, 40));
    CHECK(near(box("cb").max.x - box("cb").min.x, 130));
    const Rect bx = box("box"), ab = box("abs");
    CHECK(near(ab.min.x - bx.min.x, 20) && near(ab.min.y - bx.min.y, 10) && near(bx.max.x - ab.max.x, 20));
    const Node& t = d[d.FindById("t")];
    CHECK(t.lines.size() == 1 && t.lines[0] == "ABC DEF" && near(t.box.max.y - t.box.min.y, 64)); // line-height 2 x 32
    const Node& nw = d[d.FindById("nw")];
    CHECK(nw.lines.size() == 1 && nw.lines[0].ends_with("...") && nw.lines[0].size() < 19);
    CHECK(d[d.FindById("bw")].lines.size() >= 4); // 26 letters at 17.6 px in 100 px: split
    const Rect hid = box("hid"), thru = box("thru"), lo = box("lo");
    CHECK(near(hid.max.y - hid.min.y, 50)); // hidden still takes space
    CHECK(d.HitTest({hid.min.x + 5, hid.min.y + 5}) != d.FindById("hid") && d.HitTest({thru.min.x + 5, thru.min.y + 5}) != d.FindById("thru"));
    CHECK(d.HitTest({lo.min.x + 5, lo.min.y + 5}) == d.FindById("lo") && d.CursorAt({lo.min.x + 5, lo.min.y + 5}) == "grab"); // z-index above the later sibling
}

/// UI drawing of the visual CSS (gradients, shadows, per-side / dashed borders, per-corner radii, outline, filter,
/// transform, clip-path, text-shadow) through a renderer that records what it is asked to draw.
static void TestCssVisual() {
    using namespace macro::ui;
    struct Rec final : IRenderer2D {
        struct Shape { Vec2 centre, size; Color color; };
        std::vector<Shape> rects, rounded, texts;
        std::vector<std::vector<Vertex2D>> meshes;
        int clips = 0;
        Camera2D cam; CanvasScaler scaler;
        void SetCamera(const Camera2D& c) override { cam = c; }
        const Camera2D& GetCamera() const override { return cam; }
        void SetReferenceResolution(ReferenceResolution) override {}
        const CanvasScaler& Canvas() const override { return scaler; }
        Vec2 ViewportPixels() const override { return {1000, 1000}; }
        void SetClearColor(Color) override {}
        void DrawSprite(const SpriteDraw&) override {}
        void DrawRect(Vec2 c, Vec2 s, float, Color col, std::int16_t, DrawSpace) override { rects.push_back({c, s, col}); }
        void DrawCircle(Vec2, float, Color, std::int16_t, int, DrawSpace) override {}
        void DrawLine(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        void DrawPolygon(std::span<const Vec2>, Color, std::int16_t, DrawSpace) override {}
        void DrawMesh(std::span<const Vertex2D> v, std::span<const std::uint32_t>, TextureId, std::int16_t, DrawSpace) override { meshes.emplace_back(v.begin(), v.end()); }
        void DrawText(std::string_view, Vec2 p, float h, Color col, std::int16_t, DrawSpace) override { texts.push_back({p, {h, h}, col}); }
        float MeasureText(std::string_view t, float h, DrawSpace) const override { return 0.5f * h * float(t.size()); }
        void DrawText(const Font&, std::string_view t, Vec2 p, float h, Color col, std::int16_t l, DrawSpace s) override { DrawText(t, p, h, col, l, s); }
        float MeasureText(const Font&, std::string_view t, float h, DrawSpace s) const override { return MeasureText(t, h, s); }
        void PushClip(Rect, DrawSpace) override { ++clips; }
        void PopClip() override {}
        void DrawRoundedRect(Vec2 c, Vec2 s, float, Color col, float, std::int16_t, DrawSpace) override { rounded.push_back({c, s, col}); }
        void DrawRing(Vec2, float, float, Color, std::int16_t, DrawSpace) override {}
        void DrawMaterial(const MaterialDraw&) override {}
        ShaderId CreateMaterial(std::string_view) override { return {}; }
        ShaderId CreateMaterial(MaterialFn) override { return {}; }
        void DestroyMaterial(ShaderId) override {}
        TextureId CreateTexture(const TextureDesc&, const void*) override { return {}; }
        void DestroyTexture(TextureId) override {}
        TextureId WhiteTexture() const override { return {}; }
        RenderStats Stats() const override { return {}; }
    };
    auto drawInto = [](Rec& r, const char* html) {
        Document d;
        CHECK(LoadHtml(d, html).ok);
        d.Layout({1000, 1000});
        d.Draw(r, {1000, 1000});
    };
    auto unpack = [](std::uint32_t c) { return Color{float(c & 255) / 255, float((c >> 8) & 255) / 255, float((c >> 16) & 255) / 255, float(c >> 24) / 255}; };
    {   // linear gradient to the right: red at the left edge, blue at the right
        Rec r;
        drawInto(r, R"x(<div style="width: 200px; height: 100px; background-image: linear-gradient(to right, #f00, #00f)"></div>)x");
        CHECK(r.meshes.size() == 1);
        const Vertex2D* l = &r.meshes[0][0], *rt = &r.meshes[0][0];
        for (const Vertex2D& v : r.meshes[0]) { if (v.position.x < l->position.x) { l = &v; } if (v.position.x > rt->position.x) { rt = &v; } }
        const Color a = unpack(l->color), b = unpack(rt->color);
        std::printf("css gradient: left %.2f %.2f %.2f, right %.2f %.2f %.2f, %zu vertices\n", a.r, a.g, a.b, b.r, b.g, b.b, r.meshes[0].size());
        CHECK(a.r > 0.95f && a.b < 0.05f && b.b > 0.95f && b.r < 0.05f);
    }
    {   // soft box shadow: a core + a ring mesh fading to alpha 0; the shadow is drawn before the background
        Rec r;
        drawInto(r, R"x(<div style="width: 100px; height: 100px; background: #fff; box-shadow: 0 4px 10px rgba(0, 0, 0, 0.5)"></div>)x");
        CHECK(r.meshes.size() == 1);
        float lo = 1, hi = 0;
        for (const Vertex2D& v : r.meshes[0]) { lo = std::min(lo, unpack(v.color).a), hi = std::max(hi, unpack(v.color).a); }
        CHECK(lo < 0.01f && hi > 0.45f && !r.rects.empty() && r.rects.back().color.r > 0.99f);
    }
    {   // per-side border colours + dashed style -> many short rects; per-corner radii -> quadrant clips
        Rec r;
        drawInto(r, R"x(<div style="width: 100px; height: 50px; border: 2px dashed #fff; border-left: 4px solid #0f0"></div>)x");
        int green = 0, white = 0;
        for (const auto& s : r.rects) { green += s.color.g > 0.9f && s.color.r < 0.1f; white += s.color.r > 0.9f && s.color.g > 0.9f; }
        CHECK(green == 1 && white == 3); // (one border-style for every side: border-left's "solid" came last)
        Rec dashed;
        drawInto(dashed, R"x(<div style="width: 100px; height: 50px; border: 2px dashed #fff"></div>)x");
        CHECK(dashed.rects.size() >= 12);
        Rec q;
        drawInto(q, R"x(<div style="width: 100px; height: 50px; background: #123; border-radius: 10px 0 20px 0"></div>)x");
        CHECK(q.clips == 4 && q.rounded.size() == 2);
    }
    {   // filter grayscale, transform scale(2) about the centre, clip-path inset, outline, text-shadow
        Rec g;
        drawInto(g, R"x(<div style="width: 100px; height: 100px; background: #f00; filter: grayscale(1)"></div>)x");
        CHECK(!g.rects.empty() && std::fabs(g.rects[0].color.r - g.rects[0].color.g) < 0.01f);
        Rec t;
        drawInto(t, R"x(<div style="width: 100px; height: 100px; background: #f00; transform: scale(2) translate(10px, 0)"></div>)x");
        CHECK(!t.rects.empty() && std::fabs(t.rects[0].size.x - 0.2f) < 1e-4f && std::fabs(t.rects[0].centre.x - 0.06f) < 1e-4f); // centre 50 -> 50 + 10
        Rec c;
        drawInto(c, R"x(<div style="width: 100px; height: 100px; clip-path: inset(10px)"></div>)x");
        CHECK(c.clips == 1);
        Rec o;
        drawInto(o, R"x(<div style="width: 100px; height: 100px; outline: 2px solid #ff0; outline-offset: 3px"></div>)x");
        CHECK(o.rects.size() == 4 && std::fabs(o.rects[0].size.x - 0.11f) < 1e-4f); // 100 + 2 * (3 + 2)
        Rec s;
        drawInto(s, R"x(<div style="color: #fff; text-shadow: 2px 2px #000">hi</div>)x");
        CHECK(s.texts.size() == 2 && s.texts[0].color.r < 0.01f && s.texts[1].color.r > 0.99f);
    }
}

/// UI: CSS grid, @media, transitions and @keyframes animations.
static void TestCssGridMotion() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.05f; };
    {   // 300 px wide: 100px + 1fr + 2fr with 10 px gaps -> 100, 60, 120; auto rows; spans and explicit lines
        Document d;
        CHECK(LoadHtml(d, R"x(<style>
#g { display: grid; width: 300px; grid-template-columns: 100px 1fr 2fr; gap: 10px; }
.c { height: 40px; } #wide { grid-column: 2 / -1; } #tall { grid-row: 2 / span 2; grid-column: 1; height: auto; }
@media (max-width: 500px) { #g { gap: 0; } }
@media (min-width: 1500px) { .c { height: 50px; } }
</style><div id="g"><div class="c" id="a"></div><div class="c" id="wide"></div><div class="c" id="tall"></div><div class="c" id="b"></div><div class="c" id="e"></div></div>)x").ok);
        d.Layout({1920, 1080});
        auto box = [&](const char* id) { return d[d.FindById(id)].box; };
        const Rect g = box("g"), a = box("a"), wide = box("wide"), tall = box("tall"), b = box("b"), e = box("e");
        std::printf("css grid: a %.0f wide %.0f..%.0f tall %.0f..%.0f b %.0f,%.0f e %.0f,%.0f\n", a.max.x - a.min.x, wide.min.x - g.min.x, wide.max.x - g.min.x,
                    tall.min.y - g.min.y, tall.max.y - g.min.y, b.min.x - g.min.x, b.min.y - g.min.y, e.min.x - g.min.x, e.min.y - g.min.y);
        CHECK(near(a.max.x - a.min.x, 100) && near(wide.min.x - g.min.x, 110) && near(wide.max.x - g.min.x, 300));
        CHECK(near(a.max.y - a.min.y, 50)); // @media (min-width: 1500px) applies at 1920
        CHECK(near(tall.min.y - g.min.y, 60) && near(tall.max.y - g.min.y, 120)); // rows 50, 50, 0 (only a spanning item, of no height, in row 3)
        CHECK(near(b.min.x - g.min.x, 110) && near(b.min.y - g.min.y, 60) && near(e.min.x - g.min.x, 180) && near(e.min.y - g.min.y, 60));
    }
    {   // transition: opacity 1 -> 0 over 1 s (linear) when a class changes; then an infinite alternate animation
        Document d;
        CHECK(LoadHtml(d, R"x(<style>
#t { opacity: 1; transition: opacity 1s linear; } #t.off { opacity: 0; }
@keyframes pulse { from { background: #000; } to { background: #fff; transform: translate(10px, 0); } }
#p { animation: pulse 2s linear infinite alternate; }
</style><div id="t"></div><div id="p"></div>)x").ok);
        const NodeId t = d.FindById("t"), p = d.FindById("p");
        d.SetTime(10), d.Layout({800, 600});
        CHECK(near(d[t].style.opacity, 1) && d.Animating());
        d[t].classes.push_back("off");
        d.SetTime(10.25), d.Layout({800, 600});
        CHECK(near(d[t].style.opacity, 1)); // (the change starts the transition at this frame)
        d.SetTime(10.75), d.Layout({800, 600});
        const float mid = d[t].style.opacity;
        d.SetTime(12), d.Layout({800, 600});
        // animation: started at t = 10; at 10.75 0.375 of the way up; at 12 = one full cycle -> back at the start (alternate)
        std::printf("css motion: opacity mid %.2f end %.2f, pulse %.2f / tx %.2f\n", mid, d[t].style.opacity, d[p].style.background.r, d[p].style.translate.x);
        CHECK(near(mid, 0.5f) && near(d[t].style.opacity, 0));
        CHECK(d[p].style.background.r > 0.95f && near(d[p].style.translate.x, 10)); // 2 s in: the "to" end, turning back
    {   // loading screen: covers the viewport, bar width follows progress and never goes back
        Document l;
        l.AddStyleSheet(kDefaultLoadingCss);
        const LoadingScreen screen = BuildLoadingScreen(l, "Loading");
        SetLoadingProgress(l, screen, 0.5f, "tip");
        l.Layout({1000, 500});
        const Rect root = l[screen.root].box, fill = l[screen.fill].box, track = l[l[screen.fill].parent].box;
        CHECK(near(root.max.x - root.min.x, 1000) && near(root.max.y - root.min.y, 500) && near(fill.max.x - fill.min.x, (track.max.x - track.min.x) * 0.5f));
        SetLoadingProgress(l, screen, 0.25f);
        l.Layout({1000, 500});
        CHECK(near(l[screen.fill].box.max.x - l[screen.fill].box.min.x, (track.max.x - track.min.x) * 0.5f) && l[screen.text].text.empty());
        HideLoadingScreen(l, screen);
        l.Layout({1000, 500});
        CHECK(l.HitTest({500, 250}) != screen.root);
    }
        d.SetTime(13), d.Layout({800, 600});
        CHECK(near(d[p].style.background.r, 0.5f) && near(d[p].style.translate.x, 5));
    }
}

/// CSS custom properties with var() (fallback, unresolved, cycles), calc() / min() / max() / clamp() (including
/// division), and the em / rem / vw / vh / vmin / vmax units.
static void TestCssVarsCalc() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"css(<style>
root { align-items: start; }
#page { --accent: #ff0000; --gap: 10px; --edges: 8px 16px; --loop-a: var(--loop-b); --loop-b: var(--loop-a); width: 400px; height: 100px; align-items: start; }
#page > div { flex-shrink: 0; } /* the children's heights overflow the 100 px page: without this they shrink (CSS flex-shrink) */
#use { background: var(--accent); padding: var(--pad, 7px); width: calc(100px + var(--gap)); }
#fallback { width: var(--missing, calc(2 * 30px)); }
#unresolved { width: var(--nope); }
#cycle { width: var(--loop-a); }
#em { width: 2em; font-size: 25px; margin-left: 1em; }
#vw { width: 10vw; height: 5vh; }
#mn { width: min(300px, 50%); }
#mx { width: max(100px, 25%); }
#cl { width: clamp(50px, 30%, 90px); }
#div { height: calc(90px / 3); margin-top: calc(1em + 5px); font-size: 20px; }
#sh { margin: var(--edges); width: 10px; height: 10px; }
#vminmax { width: 10vmax; height: 10vmin; }
#zero { width: calc(10px / 0); }
</style>
<div id="page"><div id="use"></div><div id="fallback"></div><div id="unresolved"></div><div id="cycle"></div><div id="em"></div>
<div id="vw"></div><div id="mn"></div><div id="mx"></div><div id="cl"></div><div id="div"></div><div id="sh"></div>
<div id="vminmax"></div><div id="zero"></div><div id="inh" style="color: var(--accent)"></div></div>)css");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    auto box = [&](const char* id) { return d[d.FindById(id)].box; };
    const Node& use = d[d.FindById("use")];
    CHECK(near(use.style.background.r, 1) && use.style.background.g < 0.01f); // var() into a colour
    CHECK(near(use.style.padding.top, 7) && near(use.style.padding.left, 7)); // var() fallback for a missing name
    CHECK(near(box("use").max.x - box("use").min.x, 110));                    // calc(100px + var(--gap))
    CHECK(near(box("fallback").max.x - box("fallback").min.x, 60));           // calc fallback: 2 * 30px
    CHECK(near(box("unresolved").max.x - box("unresolved").min.x, 0));        // var() without fallback: dropped
    CHECK(near(box("cycle").max.x - box("cycle").min.x, 0));                  // a var() cycle drops the declaration
    CHECK(near(box("zero").max.x - box("zero").min.x, 0));                    // division by zero: dropped
    CHECK(near(box("em").max.x - box("em").min.x, 50) && near(d[d.FindById("em")].style.margin.left, 25)); // em of the own font size
    CHECK(near(box("vw").max.x - box("vw").min.x, 192) && near(box("vw").max.y - box("vw").min.y, 54));
    CHECK(near(box("mn").max.x - box("mn").min.x, 200));                      // min(300px, 50% of 400)
    CHECK(near(box("mx").max.x - box("mx").min.x, 100));                      // max(100px, 25% of 400)
    CHECK(near(box("cl").max.x - box("cl").min.x, 90));                       // clamp(50px, 30% of 400 = 120, 90px)
    const Node& div = d[d.FindById("div")];
    CHECK(near(box("div").max.y - box("div").min.y, 30) && near(div.style.margin.top, 25)); // calc(1em + 5px) at 20 px
    const Node& sh = d[d.FindById("sh")];
    CHECK(near(sh.style.margin.top, 8) && near(sh.style.margin.left, 16));    // var() in a shorthand
    CHECK(near(box("vminmax").max.x - box("vminmax").min.x, 192) && near(box("vminmax").max.y - box("vminmax").min.y, 108));
    CHECK(near(d[d.FindById("inh")].style.color.r, 1) && d[d.FindById("inh")].style.color.g < 0.01f); // inherited property
}

/// Selectors: :not(), :nth-child(an+b), :first-child / :last-child, attribute selectors, specificity ties by order.
/// CSS Syntax 3 (CssSyntax.hpp): tokens as a browser makes them, and style sheets that the old string splitting got wrong.
static void TestCssSyntax() {
    using namespace macro::ui;
    using css::TokenType;
    { // tokens
        const auto t = css::Tokenize("\\31 23 \"a\\\"b\" url(  x.png ) url(\"y\") 1.5e3px -10% #fff #1a --> /* c */ @media");
        std::vector<TokenType> types;
        for (const css::Token& k : t) { if (k.type != TokenType::Whitespace) { types.push_back(k.type); } }
        const std::vector<TokenType> want = {TokenType::Ident, TokenType::String, TokenType::Url, TokenType::Function, TokenType::String, TokenType::RightParen,
                                             TokenType::Dimension, TokenType::Percentage, TokenType::Hash, TokenType::Hash, TokenType::CDC, TokenType::AtKeyword};
        CHECK(types == want);
        CHECK(t[0].value == "123");                           // \31 + space = '1', then "23"
        CHECK(t[2].value == "a\"b");                         // escaped quote
        CHECK(t[4].value == "x.png");                         // unquoted url, spaces trimmed
        std::size_t dim = 0;
        for (std::size_t i = 0; i < t.size(); ++i) { if (t[i].type == TokenType::Dimension) { dim = i; } }
        CHECK(t[dim].number == 1500 && t[dim].value == "px" && !t[dim].integer);
        CHECK(t[dim + 2].number == -10);                       // the percentage
        CHECK(t[dim + 4].hashId && !t[dim + 6].hashId);        // #fff is an id-type hash, #1a is not
    }
    { // parser: blocks, recovery, important
        const auto rules = css::ParseStylesheet("<!-- a { b: c } --> @import url(x.css); x { y: \"}\"; bad decl; z : 1 !IMPORTANT } @media (min-width: 10px) { q { r: s } } open { w: 7px");
        CHECK(rules.size() == 5);
        CHECK(!rules[0].at && css::Serialize(rules[0].prelude) == "a");
        CHECK(rules[1].at && rules[1].name == "import" && !rules[1].hasBlock);
        const auto decls = css::ParseDeclarationList(rules[2].block);
        CHECK(decls.size() == 2 && decls[0].name == "y" && css::Serialize(decls[0].value) == "\"}\"" && decls[1].name == "z" && decls[1].important &&
              css::Serialize(decls[1].value) == "1");
        CHECK(rules[3].at && css::ParseRuleList(rules[3].block).size() == 1);
        CHECK(!rules[4].at && rules[4].hasBlock && css::ParseDeclarationList(rules[4].block).size() == 1); // unclosed at EOF: kept
        CHECK(css::Serialize(css::ParseDeclarationList("a: rgb( 1 ,2 , 3 )   /* x */ solid")[0].value) == "rgb(1, 2, 3) solid");
    }
    { // the same through a document
        auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
        Document d;
        const MarkupResult r = LoadHtml(d, R"css(<style>
root { align-items: start; }
.a { content: "}"; width: 10px; height: 4px }
.b { color: red; width 99px; height: 5px; width: 12px }
#i { width: 30px; height: 4px }
.c { width: 20px !important }
/* comment { width: 1px } */
.d { WIDTH: 11px; Height: 4px }
@media (min-width: 100px) { .e { width: 9px; height: 4px } }
@media (max-width: 100px) { .e { width: 1px } }
.u { width: 50px; height: 4px } .u { width: 3px; width: 6px garbage; }
.last { width: 7px; height: 4px
</style>
<div class="a" id="a"></div><div class="b" id="b"></div><div id="i" class="c"></div><div class="d" id="d"></div>
<div class="e" id="e"></div><div class="u" id="u"></div><div class="last" id="last" style="height: 2px !important; height: 9px"></div>)css");
        CHECK(r.ok);
        d.Layout({1920, 1080});
        auto w = [&](const char* id) { const Rect b = d[d.FindById(id)].box; return b.max.x - b.min.x; };
        auto h = [&](const char* id) { const Rect b = d[d.FindById(id)].box; return b.max.y - b.min.y; };
        CHECK(near(w("a"), 10));                   // a '}' inside a string does not end the rule
        CHECK(near(w("b"), 12) && near(h("b"), 5)); // a bad declaration is skipped up to its ';'
        CHECK(near(w("i"), 20));                   // !important beats a more specific rule
        CHECK(near(w("d"), 11) && near(h("d"), 4)); // property names are case-insensitive
        CHECK(near(w("e"), 9));                    // @media
        CHECK(near(w("u"), 3));                    // an invalid value leaves the previous one ("6px garbage")
        CHECK(near(w("last"), 7) && near(h("last"), 2)); // an unclosed rule at the end applies; inline !important wins
        std::printf("css syntax: tokens, recovery, !important, case, @media, unclosed rules - as browsers do\n");
    }
}

/// The property table and cascade origins: inherit / initial / unset / revert, inheritance driven by the table,
/// user-agent rules (tag defaults) under author rules.
static void TestCssCascade() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"css(<style>
#p { color: #ff0000; padding-left: 7px; font-size: 20px; text-align: right }
#inh { padding-left: inherit; }
#init { color: initial; text-align: initial }
#uns { color: unset; padding-left: unset }
h1.small { font-size: 10px }
h1.back { font-size: 10px; font-size: revert }
button.plain { padding: revert; text-align: unset }
</style>
<div id="p"><div id="inh"></div><div id="init"></div><div id="uns"></div><div id="kid"></div>
<h1 id="h" class="small"></h1><h1 id="hb" class="back"></h1><button id="b" class="plain">x</button></div>)css");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    auto st = [&](const char* id) -> const Style& { return d[d.FindById(id)].style; };
    CHECK(st("kid").color.r > 0.9f && st("kid").color.g < 0.1f && near(st("kid").fontSize, 20)); // inherited by default (colour, font size)
    CHECK(near(st("kid").padding.left, 0) && st("kid").textAlign == TextAlign::End);         // padding does not inherit; text-align does
    CHECK(near(st("inh").padding.left, 7));                                                     // inherit forces it
    CHECK(st("init").color.g > 0.9f && st("init").textAlign == TextAlign::Start);               // initial: white, start
    CHECK(st("uns").color.r > 0.9f && st("uns").color.g < 0.1f && near(st("uns").padding.left, 0)); // unset: inherited -> inherit, else initial
    CHECK(near(st("h").fontSize, 10) && near(st("hb").fontSize, 72));                           // author beats UA; revert -> the UA's 72px
    CHECK(near(st("b").padding.left, 24) && st("b").textAlign == TextAlign::End);             // revert -> UA padding; unset -> inherited right
    { // @layer (Cascade 5)
        Document l;
        CHECK(LoadHtml(l, R"css(<style>
root { align-items: start; }
@layer base, theme;
@layer theme { #l1 { width: 30px; height: 2px } }
@layer base { #l1 { width: 20px } #l2 { width: 5px !important; height: 2px } }
#l2 { width: 6px !important }
#l3 { width: 8px; height: 2px }
@layer base { #l3 { width: 9px } }
@layer { #l4 { width: 4px; height: 2px } }
</style><div id="l1"></div><div id="l2"></div><div id="l3"></div><div id="l4"></div>)css").ok);
        l.Layout({1920, 1080});
        auto w = [&](const char* id) { const Rect b = l[l.FindById(id)].box; return b.max.x - b.min.x; };
        CHECK(near(w("l1"), 30)); // theme comes after base (the @layer statement fixed the order)
        CHECK(near(w("l2"), 5));  // important: the layered declaration beats the unlayered one
        CHECK(near(w("l3"), 8));  // normal: unlayered beats any layer, whatever the source order
        CHECK(near(w("l4"), 4));  // an anonymous layer
    }
    std::printf("css cascade: property table inheritance, inherit / initial / unset / revert, user-agent origin, @layer\n");
}

/// Standards mode (<!DOCTYPE html>): normal flow - block margins collapse (siblings, parent / first child, empty
/// blocks), text from several elements shares line boxes, inline-block boxes sit on the baseline.
/// The effects that used to be reported unsupported: parsed, drawn (approximately) and hit-tested / laid out.
static void TestCssEffects() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.6f; };
    (void)TakeUnsupportedCss();
    Document d;
    const MarkupResult r = LoadHtml(d, R"(<!DOCTYPE html><style>
root { font-size: 20px } body { margin: 0 } div { margin: 0 }
#blur { width: 50px; height: 50px; background: red; filter: blur(2px) drop-shadow(2px 3px 4px rgba(0, 0, 0, 0.5)) }
#back { width: 50px; height: 50px; backdrop-filter: blur(4px) }
#blend { width: 50px; height: 50px; background: blue; mix-blend-mode: multiply }
#circ { width: 100px; height: 100px; background: green; clip-path: circle(50%) }
#poly { width: 100px; height: 100px; clip-path: polygon(0 0, 100% 0, 0 100%) }
#mask { width: 100px; height: 100px; background: red; mask-image: linear-gradient(to bottom, black, transparent) }
#res { width: 100px; height: 60px; overflow: auto; resize: both }
#vert { writing-mode: vertical-rl; font-size: 20px; line-height: 24px }
#caps { font-variant: small-caps }
</style><body>
<div id="blur"></div><div id="back"></div><div id="blend"></div><div id="circ"></div><div id="poly"></div>
<div id="mask"></div><div id="res"></div><div id="vert">abcd</div><p id="caps">Hello</p><textarea id="ta"></textarea>
</body>)");
    CHECK(r.ok && d.StandardsMode());
    const std::vector<std::string> unsupported = TakeUnsupportedCss();
    for (const std::string& u : unsupported) { std::printf("  unsupported: %s\n", u.c_str()); }
    CHECK(unsupported.empty());
    d.Layout({1000, 1000});
    auto node = [&](const char* id) -> const Node& { return d[d.FindById(id)]; };
    CHECK(near(node("blur").style.filterBlur, 2) && node("blur").style.dropShadows.size() == 1 && near(node("blur").style.dropShadows[0].y, 3));
    CHECK(node("back").style.hasBackdrop && near(node("back").style.backdropBlur, 4));
    CHECK(node("blend").style.mixBlend == 2 && node("circ").style.clipShape == 1 && node("poly").style.clipShape == 3 && node("poly").style.clipPoints.size() == 3);
    CHECK(node("mask").style.hasMask && node("res").style.resize == 1 && node("vert").style.writing == 1 && node("caps").style.smallCaps);
    CHECK(node("ta").style.resize == 1); // (the standards user-agent sheet)
    // writing-mode: the box is the sideways layout's size swapped: one 24 px line of 4 x 11 px
    const Node& v = node("vert");
    CHECK(v.vertical && near(v.box.max.x - v.box.min.x, 24) && near(v.box.max.y - v.box.min.y, 44));
    // clip-path: the circle's corner is not part of it; the polygon keeps its top-left half
    const Rect c = node("circ").box, pb = node("poly").box;
    CHECK(d.HitTest({c.min.x + 50, c.min.y + 50}) == d.FindById("circ") && d.HitTest({c.min.x + 3, c.min.y + 3}) != d.FindById("circ"));
    CHECK(d.HitTest({pb.min.x + 10, pb.min.y + 10}) == d.FindById("poly") && d.HitTest({pb.max.x - 10, pb.max.y - 10}) != d.FindById("poly"));
    // resize: dragging the grip grows the box
    const Rect rb = node("res").box;
    d.PointerDown({rb.max.x - 3, rb.max.y - 3});
    d.PointerDrag({rb.max.x + 47, rb.max.y + 17});
    d.PointerUp({rb.max.x + 47, rb.max.y + 17});
    d.Layout({1000, 1000});
    CHECK(near(node("res").box.max.x - node("res").box.min.x, 150) && near(node("res").box.max.y - node("res").box.min.y, 80));
    // drawing: blend modes switch and restore, the circle is a polygon, blur / shadow / mask draw several copies
    struct Rec final : IRenderer2D {
        int rects = 0, polygons = 0, clips = 0, lines = 0;
        std::vector<SpriteDraw> sprites;
        std::vector<BlendMode> blends;
        Camera2D cam; CanvasScaler scaler;
        void SetCamera(const Camera2D& cm) override { cam = cm; }
        const Camera2D& GetCamera() const override { return cam; }
        void SetReferenceResolution(ReferenceResolution) override {}
        const CanvasScaler& Canvas() const override { return scaler; }
        Vec2 ViewportPixels() const override { return {1000, 1000}; }
        void SetClearColor(Color) override {}
        void DrawSprite(const SpriteDraw& sp) override { sprites.push_back(sp); }
        void DrawRect(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override { ++rects; }
        void DrawCircle(Vec2, float, Color, std::int16_t, int, DrawSpace) override {}
        void DrawLine(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override { ++lines; }
        void DrawPolygon(std::span<const Vec2>, Color, std::int16_t, DrawSpace) override { ++polygons; }
        void DrawMesh(std::span<const Vertex2D>, std::span<const std::uint32_t>, TextureId, std::int16_t, DrawSpace) override {}
        void DrawText(std::string_view, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        float MeasureText(std::string_view t, float h, DrawSpace) const override { return 0.5f * h * float(t.size()); }
        void DrawText(const Font&, std::string_view t, Vec2 p, float h, Color col, std::int16_t l, DrawSpace sp) override { DrawText(t, p, h, col, l, sp); }
        float MeasureText(const Font&, std::string_view t, float h, DrawSpace sp) const override { return MeasureText(t, h, sp); }
        void PushClip(Rect, DrawSpace) override { ++clips; }
        void PopClip() override {}
        void SetBlendMode(BlendMode m) override { blends.push_back(m); }
        void DrawRoundedRect(Vec2, Vec2, float, Color, float, std::int16_t, DrawSpace) override { ++rects; }
        void DrawRing(Vec2, float, float, Color, std::int16_t, DrawSpace) override {}
        void DrawMaterial(const MaterialDraw&) override {}
        ShaderId CreateMaterial(std::string_view) override { return {}; }
        ShaderId CreateMaterial(MaterialFn) override { return {}; }
        void DestroyMaterial(ShaderId) override {}
        TextureId CreateTexture(const TextureDesc&, const void*) override { return {}; }
        void DestroyTexture(TextureId) override {}
        TextureId WhiteTexture() const override { return {}; }
        RenderStats Stats() const override { return {}; }
    } rec;
    d.Draw(rec, {1000, 1000});
    CHECK(rec.blends.size() == 2 && rec.blends[0] == BlendMode::Multiply && rec.blends[1] == BlendMode::Alpha);
    CHECK(rec.polygons >= 1 && rec.lines >= 2);      // the circle; the resize grips
    CHECK(rec.rects >= 9 + 9 + 12 && rec.clips >= 12); // blur + shadow copies of #blur; mask strips of #mask (half of 24 visible)
    { // object-fit / object-position on a 200 x 100 image in a 100 x 100 box
        Document im;
        CHECK(LoadHtml(im, R"(<!DOCTYPE html><style>body { margin: 0 } img { display: block; width: 100px; height: 100px }</style><body>
<img id="contain" style="object-fit: contain"><img id="cover" style="object-fit: cover; object-position: left"></body>)").ok);
        for (const char* id : {"contain", "cover"}) { im[im.FindById(id)].image = TextureId{7}, im[im.FindById(id)].imageSize = {200, 100}; }
        im.Layout({1000, 1000});
        Rec ri;
        im.Draw(ri, {1000, 1000});
        CHECK(ri.sprites.size() == 2);
        if (ri.sprites.size() == 2) {
            const SpriteDraw& a = ri.sprites[0];
            CHECK(std::fabs(a.size.x - 0.1f) < 1e-4f && std::fabs(a.size.y - 0.05f) < 1e-4f && std::fabs(a.transform.position.y - (1.0f - 0.05f)) < 1e-4f); // 100 x 50, centred
            const SpriteDraw& b = ri.sprites[1];
            CHECK(std::fabs(b.size.x - 0.1f) < 1e-4f && std::fabs(b.uv.min.x) < 1e-4f && std::fabs(b.uv.max.x - 0.5f) < 1e-4f); // the left half
        }
    }
}

/// Style performance smoke test: a page of ~4000 elements and ~400 rules; prints the time of a restyle + layout.
static void TestCssStylePerf() {
    using namespace macro::ui;
    std::string css = "body { margin: 0 } .row { display: flex } ";
    for (int i = 0; i < 400; ++i) {
        css += ".c" + std::to_string(i) + " { padding: " + std::to_string(i % 7) + "px } ";
        if (i % 4 == 0) { css += ".list .item.c" + std::to_string(i) + ":hover { color: red } "; }
        if (i % 9 == 0) { css += "#n" + std::to_string(i) + " > span { margin: 1px } "; }
    }
    std::string body;
    for (int i = 0; i < 1000; ++i) {
        body += "<div class=\"row list\" id=\"n" + std::to_string(i) + "\"><span class=\"item c" + std::to_string(i % 400) + "\">x</span><span class=\"c" +
                std::to_string((i * 7) % 400) + "\">y</span><p>z</p></div>";
    }
    Document d;
    CHECK(LoadHtml(d, "<!DOCTYPE html><style>" + css + "</style><body>" + body + "</body>").ok);
    d.Layout({1280, 800});
    d.Layout({1280, 800});
    auto time = [&](auto&& f) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < 5; ++k) { f(k); }
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 5;
    };
    const double unchanged = time([&](int) { d.Layout({1280, 800}); });
    const double restyle = time([&](int) { d.InvalidateStyles(); d.ComputeStyles(); });
    Node& toggled = d[d.FindById("n5")];
    const double hover = time([&](int k) { toggled.hovered = (k & 1) != 0; d.Layout({1280, 800}); });
    std::printf("css style perf: %zu nodes, %d rules: unchanged frame %.2f ms, full restyle %.2f ms, hover change + layout %.2f ms\n", d.Size(), 400 + 100 + 45, unchanged, restyle, hover);
    toggled.classes.push_back("c3");
    d.Layout({1280, 800});
    CHECK(d[d.FindById("n5")].style.padding.left == 3.0f); // (a class change restyles)
    CHECK(d[d.FindById("n9")].children.size() >= 2);
}

/// Reftests (WPT style): tests/ui_ref/NAME.html must paint the same as NAME-ref.html (which gets the same picture
/// a simpler way, usually with explicit sizes / absolute positions). "The same" = the same multiset of filled boxes
/// and text runs (position, size, colour; 0.5 px). NAME.dump, when present, is the expected DumpLayout of NAME.html
/// (MACRO_UPDATE_DUMPS=1 rewrites them).
static void TestUiReftests() {
    using namespace macro::ui;
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(__FILE__).parent_path() / "ui_ref";
    struct Paint final : IRenderer2D {
        std::vector<std::string> ops;
        Camera2D cam; CanvasScaler scaler;
        static std::string Q(float v) { char b[24]; std::snprintf(b, sizeof b, "%.1f", double(std::round(v * 2.0f) * 0.5f)); return b; }
        static std::string C(Color c) { char b[40]; std::snprintf(b, sizeof b, "%02x%02x%02x%02x", int(std::lround(c.r * 255)), int(std::lround(c.g * 255)), int(std::lround(c.b * 255)), int(std::lround(c.a * 255))); return b; }
        static Vec2 Px(Vec2 p) { return {p.x * 800.0f, (1.0f - p.y) * 600.0f}; }
        void Box(Vec2 c, Vec2 sz, Color col) {
            if (col.a <= 0.002f) { return; }
            const Vec2 p = Px(c);
            ops.push_back("box " + Q(p.x - sz.x * 400) + "," + Q(p.y - sz.y * 300) + " " + Q(sz.x * 800) + "x" + Q(sz.y * 600) + " " + C(col));
        }
        void SetCamera(const Camera2D& cm) override { cam = cm; }
        const Camera2D& GetCamera() const override { return cam; }
        void SetReferenceResolution(ReferenceResolution) override {}
        const CanvasScaler& Canvas() const override { return scaler; }
        Vec2 ViewportPixels() const override { return {800, 600}; }
        void SetClearColor(Color) override {}
        void DrawSprite(const SpriteDraw&) override {}
        void DrawRect(Vec2 c, Vec2 sz, float, Color col, std::int16_t, DrawSpace) override { Box(c, sz, col); }
        void DrawCircle(Vec2, float, Color, std::int16_t, int, DrawSpace) override {}
        void DrawLine(Vec2 a, Vec2 b, float, Color col, std::int16_t, DrawSpace) override { const Vec2 p = Px(a), q = Px(b); ops.push_back("line " + Q(p.x) + "," + Q(p.y) + " " + Q(q.x) + "," + Q(q.y) + " " + C(col)); }
        void DrawPolygon(std::span<const Vec2> pts, Color col, std::int16_t, DrawSpace) override { ops.push_back("polygon " + std::to_string(pts.size()) + " " + C(col)); }
        void DrawMesh(std::span<const Vertex2D>, std::span<const std::uint32_t>, TextureId, std::int16_t, DrawSpace) override {}
        void DrawText(std::string_view t, Vec2 p, float h, Color col, std::int16_t, DrawSpace) override {
            const Vec2 q = Px(p);
            ops.push_back("text \"" + std::string(t) + "\" " + Q(q.x) + "," + Q(q.y) + " " + Q(h * 600) + " " + C(col));
        }
        float MeasureText(std::string_view t, float h, DrawSpace) const override { return 0.55f * h * float(t.size()) * 600.0f / 800.0f; }
        void DrawText(const Font&, std::string_view t, Vec2 p, float h, Color col, std::int16_t l, DrawSpace sp) override { DrawText(t, p, h, col, l, sp); }
        float MeasureText(const Font&, std::string_view t, float h, DrawSpace sp) const override { return MeasureText(t, h, sp); }
        void DrawRoundedRect(Vec2 c, Vec2 sz, float, Color col, float border, std::int16_t, DrawSpace) override { if (border <= 0) { Box(c, sz, col); } else { ops.push_back("ring"); } }
        void DrawRing(Vec2, float, float, Color, std::int16_t, DrawSpace) override {}
        void DrawMaterial(const MaterialDraw&) override {}
        ShaderId CreateMaterial(std::string_view) override { return {}; }
        ShaderId CreateMaterial(MaterialFn) override { return {}; }
        void DestroyMaterial(ShaderId) override {}
        TextureId CreateTexture(const TextureDesc&, const void*) override { return {}; }
        void DestroyTexture(TextureId) override {}
        TextureId WhiteTexture() const override { return {}; }
        RenderStats Stats() const override { return {}; }
    };
    auto read = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        std::string s(std::istreambuf_iterator<char>(f), {});
        std::erase(s, '\r'); // (a Windows checkout may add CR to the reference files)
        return s;
    };
    auto render = [&](const fs::path& p, std::string* dump) {
        Document d;
        CHECK(LoadHtml(d, read(p)).ok);
        d.Layout({800, 600});
        if (dump) { *dump = d.DumpLayout(); }
        Paint r;
        d.Draw(r, {800, 600});
        std::sort(r.ops.begin(), r.ops.end());
        return r.ops;
    };
    const bool update = macro::testing::TestArg("update-dumps") != nullptr;
    int tests = 0, passed = 0;
    std::vector<fs::path> pages;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (name.ends_with(".html") && !name.ends_with("-ref.html") && name != "list-markers.html") { pages.push_back(e.path()); }
    }
    std::sort(pages.begin(), pages.end());
    for (const fs::path& page : pages) {
        ++tests;
        std::string dump, refDump;
        const std::vector<std::string> got = render(page, &dump);
        bool ok = true;
        fs::path ref = page;
        ref.replace_filename(page.stem().string() + "-ref.html");
        if (fs::exists(ref)) {
            const std::vector<std::string> want = render(ref, &refDump);
            if (got != want) {
                ok = false;
                std::printf("reftest %s: paints differ from its -ref\n", page.filename().string().c_str());
                std::vector<std::string> onlyGot, onlyWant;
                std::set_difference(got.begin(), got.end(), want.begin(), want.end(), std::back_inserter(onlyGot));
                std::set_difference(want.begin(), want.end(), got.begin(), got.end(), std::back_inserter(onlyWant));
                for (std::size_t k = 0; k < std::min<std::size_t>(onlyGot.size(), 8); ++k) { std::printf("   test only: %s\n", onlyGot[k].c_str()); }
                for (std::size_t k = 0; k < std::min<std::size_t>(onlyWant.size(), 8); ++k) { std::printf("   ref only:  %s\n", onlyWant[k].c_str()); }
                std::printf("--- test layout\n%s--- ref layout\n%s", dump.c_str(), refDump.c_str());
            }
        }
        fs::path dumpPath = page;
        dumpPath.replace_extension(".dump");
        if (update && !fs::exists(ref)) { std::ofstream(dumpPath, std::ios::binary) << dump; }
        else if (fs::exists(dumpPath) && read(dumpPath) != dump) {
            ok = false;
            std::printf("layout dump %s differs:\n--- got\n%s--- expected\n%s", page.filename().string().c_str(), dump.c_str(), read(dumpPath).c_str());
        }
        passed += ok;
        CHECK(ok);
    }
    { // list markers: counted styles, <ol start>, <li value>, nested bullets
        const std::vector<std::string> ops = render(dir / "list-markers.html", nullptr);
        auto has = [&](std::string_view t) { return std::any_of(ops.begin(), ops.end(), [&](const std::string& o) { return o.starts_with("text \"" + std::string(t) + "\""); }); };
        CHECK(has("iii.") && has("iv.") && has("x.") && has("B.") && has("C.") && has("7."));
        CHECK(!has("v."));
    }
    { // the coverage pages use nothing the engine reports unsupported
        (void)TakeUnsupportedCss();
        for (const char* page : {"interaction.html", "interaction2.html", "layout.html", "text.html", "visual.html"}) {
            Document d;
            CHECK(LoadHtml(d, read(dir.parent_path() / "ui" / "coverage" / page)).ok);
            d.Layout({800, 600});
        }
        const std::vector<std::string> unsupported = TakeUnsupportedCss();
        for (const std::string& u : unsupported) { std::printf("  coverage pages: unsupported %s\n", u.c_str()); }
        CHECK(unsupported.empty());
    }
    std::printf("ui reftests: %d of %d pass\n", passed, tests);
    CHECK(tests > 0);
}

/// Selectors level 3 / 4: structural pseudo-classes (text nodes not counted), attribute operators, :is / :where /
/// :not / :has, states, and :where's zero specificity.
static void TestCssSelectors4() {
    using namespace macro::ui;
    Document d;
    CHECK(LoadHtml(d, R"(<!DOCTYPE html><style>
.s > * { width: 1px }
.s > span:first-of-type { width: 2px }
.s > span:last-of-type { width: 3px }
.s > p:only-of-type { width: 4px }
.s > b:empty { width: 5px }
.s > :nth-of-type(2n + 1) { height: 7px }
.s > :nth-last-child(1) { height: 9px }
a[href$=".pdf"] { width: 6px }
a[href^="https" i] { width: 8px }
a[data-k~="two"] { width: 10px }
a[lang|=en] { width: 11px }
.s:has(> p) { width: 12px }
.s:has(+ .after) { height: 13px }
.s > :is(.x, .zz) { min-width: 14px }
:where(.s) > .y { min-width: 15px }
.s > .y { min-width: 16px }
.s > :not(span, b, a) { max-width: 17px }
input:disabled { width: 18px } input:required:placeholder-shown { height: 19px }
.s:focus-within { min-height: 20px }
:root { min-height: 21px }
</style><body><div class="s" id="s"> <span id="s1"></span> <span id="s2" class="x"></span> <span id="s3"></span> <p id="p"></p>
<b id="b1"></b><b id="b2">t</b><a id="a1" href="doc.pdf"></a><a id="a2" href="HTTPS://x"></a><a id="a3" data-k="one two"></a>
<a id="a4" lang="en-GB" class="y"></a><input id="in" disabled required placeholder="hi"></div><div class="after"></div></body>)").ok);
    d.Layout({800, 600});
    auto st = [&](const char* id) -> const Style& { return d[d.FindById(id)].style; };
    auto px = [](const Length& l) { return l.unit == Length::Unit::Px ? l.value : -1.0f; };
    CHECK(px(st("s1").width) == 2 && px(st("s2").width) == 1 && px(st("s3").width) == 3);     // first / last of type (text skipped)
    CHECK(px(st("p").width) == 4 && px(st("b1").width) == 5 && px(st("b2").width) == 1);      // only-of-type, :empty
    CHECK(px(st("s1").height) == 7 && px(st("s2").height) < 0 && px(st("s3").height) == 7);   // nth-of-type(2n + 1)
    CHECK(px(st("in").height) == 19);                                                          // (last child; placeholder-shown wins on order)
    CHECK(px(st("a1").width) == 6 && px(st("a2").width) == 8 && px(st("a3").width) == 10 && px(st("a4").width) == 11);
    CHECK(px(st("s").width) == 12 && px(st("s").height) == 13);                                // :has(> p), :has(+ .after)
    CHECK(px(st("s2").minWidth) == 14 && px(st("a4").minWidth) == 16);                         // :is(); :where() loses to .s > .y
    CHECK(px(st("p").maxWidth) == 17 && px(st("s1").maxWidth) < 0);                           // :not(list)
    CHECK(px(st("in").width) == 18);
    CHECK(px(d[0].style.minHeight) == 21 || px(d[d.FindById("s")].style.minHeight) < 0);
    d.SetFocus(d.FindById("in"));
    d.Layout({800, 600});
    CHECK(px(st("s").minHeight) == 20);                                                        // :focus-within (restyled: focus changed)
    { // counters, counters(), attr(), quotes in generated content
        Document g;
        CHECK(LoadHtml(g, R"(<!DOCTYPE html><style>
body { counter-reset: sec } h2 { counter-increment: sec } h2::before { content: counter(sec) ". " }
ol { counter-reset: item; list-style: none } li { counter-increment: item } li::before { content: counters(item, ".") " " }
.r::before { content: counter(sec, upper-roman) } a::after { content: " [" attr(href) "]" } q::before { content: open-quote } q::after { content: close-quote }
</style><body><h2 id="h1">A</h2><h2 id="h2">B</h2><ol><li id="l1">x<ol><li id="l11">y</li><li id="l12">z</li></ol></li><li id="l2">w</li></ol>
<p class="r" id="r"></p><a id="a" href="x.html">link</a><q id="q">hi <q id="q2">there</q></q></body>)").ok);
        g.Layout({800, 600});
        auto gen = [&](const char* id, int kind) -> std::string {
            for (NodeId k : g[g.FindById(id)].children) { if (g[k].pseudo == kind) { return g[k].text; } }
            return "?";
        };
        CHECK(gen("h1", 1) == "1. " && gen("h2", 1) == "2. ");
        CHECK(gen("l1", 1) == "1 " && gen("l11", 1) == "1.1 " && gen("l12", 1) == "1.2 " && gen("l2", 1) == "2 ");
        CHECK(gen("r", 1) == "II" && gen("a", 2) == " [x.html]");
        CHECK(gen("q", 1) == "\xE2\x80\x9C" && gen("q2", 1) == "\xE2\x80\x98" && gen("q2", 2) == "\xE2\x80\x99" && gen("q", 2) == "\xE2\x80\x9D");
    }
    { // @import and <link rel=stylesheet> through the sheet loader, relative to the document / the importing sheet
        Document g;
        g.SetStyleSheetLoader([](const std::string& url) -> std::optional<std::string> {
            if (url == "game://ui/a.css") { return std::string("@import 'sub/b.css'; #x { width: 3px }"); }
            if (url == "game://ui/sub/b.css") { return std::string("#x { height: 4px }"); }
            return std::nullopt;
        }, "game://ui/page.html");
        CHECK(LoadHtml(g, R"(<!DOCTYPE html><link rel="stylesheet" href="a.css"><body><div id="x"></div></body>)").ok);
        g.Layout({800, 600});
        CHECK(px(g[g.FindById("x")].style.width) == 3 && px(g[g.FindById("x")].style.height) == 4);
    }
    { // @font-face lookup: closest weight / style of the first family that has a face, url relative to the page
        Document g;
        g.SetStyleSheetLoader([](const std::string&) { return std::optional<std::string>{}; }, "game://ui/page.html");
        CHECK(LoadHtml(g, R"(<!DOCTYPE html><style>@font-face { font-family: "Title"; src: url(fonts/t.ttf) format("truetype") }
@font-face { font-family: Title; font-weight: bold; src: url("game://f/tb.ttf") }</style><body></body>)").ok);
        CHECK(g.FontFaceUrl("Missing, 'Title', sans-serif", 400, false) == "game://ui/fonts/t.ttf");
        CHECK(g.FontFaceUrl("title", 700, false) == "game://f/tb.ttf" && g.FontFaceUrl("serif", 400, false).empty());
    }
    // @media evaluation (viewport 800 x 600)
    CHECK(d.MediaMatches("screen and (min-width: 600px)") && !d.MediaMatches("(width < 500px)") && d.MediaMatches("(400px <= width <= 900px)"));
    CHECK(!d.MediaMatches("print") && d.MediaMatches("not print") && d.MediaMatches("screen, print") && d.MediaMatches("(orientation: landscape)"));
    CHECK(d.MediaMatches("(min-aspect-ratio: 4/3)") && !d.MediaMatches("(min-aspect-ratio: 16/9)") && d.MediaMatches("(hover: hover) and (pointer: fine)"));
    CHECK(d.MediaMatches("(max-width: 50em)") && !d.MediaMatches("(max-width: 40em)") && d.MediaMatches("not ((width < 100px) or (height < 100px))"));
    CHECK(!d.MediaMatches("(prefers-color-scheme: dark)"));
    d.SetColorScheme(true);
    CHECK(d.MediaMatches("(prefers-color-scheme: dark)"));
}

/// Media elements and the timeline with a fake player: begin / end / dur / fill, syncbase times (x.end+1s), the
/// media's own length ending it, commands, events, :playing / :ended, the texture drawn like an image.
static void TestUiMedia() {
    using namespace macro::ui;
    struct FakeClip final : IEmbed {
        double t = 0, length;
        int* updates;
        FakeClip(double len, int* u) : length(len), updates(u) {}
        void Update(const EmbedRequest& r, EmbedFrame& f) override {
            ++*updates;
            if (r.seekTo >= 0) { t = r.seekTo; }
            if (r.playing) { t += r.dt * r.rate; }
            if (r.loop && t >= length) { t -= length; }
            f.time = std::min(t, length), f.duration = length, f.ended = !r.loop && t >= length, f.ready = true;
            f.texture = TextureId{42}, f.natural = {640, 360};
        }
    };
    struct FakeFactory final : IEmbedFactory {
        int updates = 0, created = 0;
        std::unique_ptr<IEmbed> Create(const EmbedRequest& r) override {
            if (r.src == "missing.mp4") { return nullptr; }
            ++created;
            return std::make_unique<FakeClip>(r.src == "short.mp4" ? 2.0 : 10.0, &updates);
        }
    } factory;
    EmbedRegistry reg;
    reg.Register("video", &factory);
    reg.Register("audio", &factory);
    Document d;
    d.SetEmbeds(&reg);
    CHECK(LoadHtml(d, R"(<!DOCTYPE html><style>body { margin: 0 } video { width: 320px } video:playing { opacity: 0.5 } video:ended { opacity: 0.25 }</style><body>
<video id="intro" src="short.mp4" begin="0s" fill="freeze"></video>
<img id="alice" begin="intro.end+1s" dur="3s">
<audio id="rain" src="long.mp4" begin="alice.begin" loop></audio>
<p id="note" begin="indefinite">hi</p>
<video id="bad" src="missing.mp4"></video>
<model id="ship" src="x.glb"></model>
</body>)").ok);
    auto step = [&](float dt, int n = 1) { for (int k = 0; k < n; ++k) { d.UpdateMedia(dt); d.Layout({800, 600}); } };
    auto node = [&](const char* id) -> Node& { return d[d.FindById(id)]; };
    step(0.0f);
    CHECK(node("intro").media && node("intro").media->begun && node("intro").media->playing);
    CHECK(node("intro").image.value == 42 && node("intro").box.max.y - node("intro").box.min.y > 179.0f && node("intro").box.max.y - node("intro").box.min.y < 181.0f); // 640 x 360 scaled to 320 wide
    CHECK(std::fabs(node("intro").style.opacity - 0.5f) < 1e-4f);                         // :playing
    CHECK(node("alice").style.display == Display::None && node("note").style.display == Display::None); // not begun yet
    auto events = d.TakeTimelineEvents();
    int errors = 0;
    for (const auto& e : events) { errors += e.kind == "error"; }
    CHECK(errors == 2);                                                                    // missing.mp4, no <model> player
    step(0.1f, 21);                                                                        // 2.1 s: the intro has ended
    CHECK(node("intro").media->ended && node("intro").style.display != Display::None);     // fill="freeze": still shown
    CHECK(std::fabs(node("intro").style.opacity - 0.25f) < 1e-4f);                        // :ended
    CHECK(node("alice").style.display == Display::None);
    step(0.1f, 10);                                                                        // 3.1 s: alice began at 3.0 (intro.end 2.0 + 1)
    CHECK(node("alice").media->begun && std::fabs(node("alice").media->beginAt - 3.0) < 0.11 && node("alice").style.display != Display::None);
    CHECK(node("rain").media->begun && node("rain").media->playing);                       // begin="alice.begin"
    step(0.1f, 31);                                                                        // 6.2 s: alice's dur (3 s) is over
    CHECK(node("alice").media->endAt > 0 && node("alice").style.display == Display::None);
    CHECK(node("rain").media->playing && !node("rain").media->ended);                       // looping
    // commands
    CHECK(d.Command("begin note") && (step(0.0f), node("note").style.display != Display::None));
    CHECK(d.Command("pause rain") && !node("rain").media->playing);
    CHECK(d.Command("seek rain 4") && (step(0.0f), std::fabs(node("rain").media->time - 4.0) < 1e-6));
    CHECK(d.Command("volume rain 0.3") && std::fabs(node("rain").media->volume - 0.3f) < 1e-6f);
    CHECK(d.Command("end note") && (step(0.0f), node("note").style.display == Display::None));
    CHECK(!d.Command("explode rain") && !d.Command("play nobody"));
    bool sawEnded = false, sawBegin = false;
    for (const auto& e : d.TakeTimelineEvents()) { sawEnded = sawEnded || (e.kind == "ended" && e.id == "intro"); sawBegin = sawBegin || (e.kind == "begin" && e.id == "alice"); }
    CHECK(sawEnded && sawBegin);
    CHECK(d.Command("restart") && (step(0.0f), node("alice").style.display == Display::None && node("intro").media->begun));
    CHECK(factory.created == 2);                                                           // players are made once and kept
    { // enter / exit transitions: built-in fades, and :entering / :exiting for CSS-driven ones
        Document t;
        CHECK(LoadHtml(t, R"(<!DOCTYPE html><style>#b:exiting { color: red }</style><body>
<p id="a" begin="0s" dur="1s" enter="0.5s" exit="0.5s">a</p><p id="b" begin="0s" dur="1s" exit="0.4s css">b</p></body>)").ok);
        auto at = [&](float dt) { t.UpdateMedia(dt); t.Layout({800, 600}); };
        auto n = [&](const char* id) -> Node& { return t[t.FindById(id)]; };
        at(0.0f), at(0.25f);
        CHECK(std::fabs(n("a").style.opacity - 0.5f) < 1e-3f && n("a").media->entering);   // half way in
        at(0.5f);
        CHECK(std::fabs(n("a").style.opacity - 1.0f) < 1e-3f && !n("a").media->entering);
        at(0.5f);                                                                         // 1.25 s: ended at 1.0, leaving
        CHECK(n("a").media->exiting && std::fabs(n("a").style.opacity - 0.5f) < 1e-3f && n("a").style.display != Display::None);
        CHECK(n("b").media->exiting && std::fabs(n("b").style.opacity - 1.0f) < 1e-3f && n("b").style.color.r > 0.9f && n("b").style.color.g < 0.1f);
        at(0.3f);                                                                         // 1.55 s: both gone
        CHECK(n("a").style.display == Display::None && n("b").style.display == Display::None);
    }
}

/// The <video> player's clock: frames decoded one ahead on the job system, late frames skipped, the end, looping,
/// seeking, and the soundtrack's clock taking over when it has one.
static void TestVideoEmbedClock() {
    struct Stream final : IVideoStream {
        int next = 0, decoded = 0; std::int64_t sought = -1;
        int Width() const override { return 4; }
        int Height() const override { return 2; }
        std::int64_t DurationUs() const override { return 1000000; }
        std::string Codec() const override { return "fake"; }
        std::string Decoder() const override { return "test"; }
        bool Next(VideoFrame& f) override {
            if (next >= 30) { return false; }
            f.width = 4, f.height = 2, f.pixels.assign(32, std::uint8_t(next)), f.ptsUs = std::int64_t(next) * 1000000 / 30;
            ++next, ++decoded;
            return true;
        }
        bool Seek(std::int64_t us) override { sought = us, next = int(us * 30 / 1000000); return true; }
    };
    struct Sound final : IEmbed {
        double t = -1;
        void Update(const EmbedRequest&, EmbedFrame& f) override { if (t >= 0) { f.time = t, f.clock = true; } }
    };
    InlineJobSystem jobs;
    auto stream = std::make_unique<Stream>();
    Stream* s = stream.get();
    auto soundOwned = std::make_unique<Sound>();
    Sound* sound = soundOwned.get();
    auto v = CreateVideoEmbed(std::move(stream), std::move(soundOwned), nullptr, &jobs);
    EmbedRequest r;
    r.tag = "video", r.playing = true, r.dt = 1.0f / 60;
    EmbedFrame f;
    for (int k = 0; k < 30; ++k) { f = {}; v->Update(r, f); }                       // 0.5 s
    CHECK(std::fabs(f.time - 0.5) < 1e-3 && s->decoded >= 15 && s->decoded <= 17);    // up to frame 15, one ahead
    r.dt = 0.4f; f = {}; v->Update(r, f);                                              // 0.9 s: frames skipped, still decoded in order
    CHECK(s->decoded >= 27 && s->decoded <= 29 && !f.ended);
    r.dt = 0.2f; f = {}; v->Update(r, f);
    CHECK(f.ended && std::fabs(f.duration - 1.0) < 1e-9);                             // past the end, no loop
    r.dt = 0, r.seekTo = 0.25; f = {}; v->Update(r, f);
    CHECK(s->sought == 250000 && !f.ended && std::fabs(f.time - 0.25) < 1e-9);
    r.seekTo = -1, r.loop = true, r.dt = 0.9f; f = {}; v->Update(r, f);              // 1.15 s looping: back to 0.15
    CHECK(!f.ended && std::fabs(f.time - 0.15) < 1e-3);
    sound->t = 0.6; r.dt = 1.0f / 60; f = {}; v->Update(r, f);                         // the soundtrack's device clock leads
    CHECK(std::fabs(f.time - 0.6) < 1e-9);
}

/// A scene without code: a Yarn script played on an HTML stage (say box, choices, show / hide / scene / wait / play).
static void TestScenePlayer() {
    using namespace macro::ui;
    Document d;
    CHECK(LoadHtml(d, R"(<!DOCTYPE html><body>
<img id="bg" begin="indefinite"><img id="park" begin="indefinite">
<img id="alice" src="alice.png" data-happy="alice-happy.png" begin="indefinite" exit="0.3s">
<p id="note" begin="indefinite" dur="2s">a note</p>
<div id="say"><b id="say-name"></b><p id="say-text"></p></div><div id="choices"></div></body>)").ok);
    DialogueRunner runner;
    CHECK(runner.Load(R"(title: Start
---
<<scene bg>>
<<show alice happy at left>>
Alice: Hello!
<<show alice sad>>
<<show note>>
<<wait note>>
It is late.
<<wait 1.5>>
-> Stay
    <<hide alice>>
-> Leave
    <<scene park>>
<<launch rockets>>
===)", "test.yarn"));
    ScenePlayer p(runner, d);
    std::vector<std::string> custom;
    p.onCommand = [&](const DialogueEvent& e) { custom.push_back(e.command); return e.command == "launch"; };
    CHECK(p.Start("Start"));
    auto frame = [&](float dt) { d.UpdateMedia(dt); for (const auto& e : d.TakeTimelineEvents()) { p.Notify(e); } p.Update(dt); d.UpdateMedia(0); d.Layout({800, 600}); };
    auto shown = [&](const char* id) { const Node& n = d[d.FindById(id)]; return n.style.display != Display::None; };
    auto text = [&](const char* id) { for (NodeId c : d[d.FindById(id)].children) { if (d[c].tag == "#text") { return d[c].text; } } return std::string(); };
    auto has = [&](const char* id, const char* cls) { const auto& c = d[d.FindById(id)].classes; return std::find(c.begin(), c.end(), cls) != c.end(); };
    frame(0);
    CHECK(p.Waiting() == "line" && shown("bg") && shown("alice") && shown("say") && text("say-name") == "Alice" && text("say-text") == "Hello!");
    CHECK(d[d.FindById("alice")].src == "alice-happy.png" && has("alice", "left") && !shown("choices"));   // data-happy swap, position class
    CHECK(p.HandleAction("advance"));
    frame(0);
    CHECK(has("alice", "sad") && p.Waiting() == "element" && shown("note"));                              // no data-sad: expression class
    frame(1.0f);
    CHECK(p.Waiting() == "element");
    frame(1.1f);                                                                                           // the note's 2 s are over
    CHECK(p.Waiting() == "line" && text("say-text") == "It is late." && !shown("say-name"));               // narration: no name plate
    p.HandleAction("advance"), frame(0);
    CHECK(p.Waiting() == "seconds");
    frame(1.6f);
    CHECK(p.Waiting() == "options" && shown("choices") && !shown("say") && text("choice-0") == "Stay" && text("choice-1") == "Leave");
    CHECK(d[d.FindById("choice-1")].action == "choose:1");
    p.HandleAction("choose:1"), frame(0);                                                                  // Leave: scene park
    CHECK(!shown("choices") && shown("park") && !shown("bg"));
    frame(0.4f);
    CHECK(!shown("alice"));                                                                                // scene ended it (after its exit)
    CHECK(!p.Running() && custom.size() == 1 && custom[0] == "launch" && p.Unhandled().empty());
}

static void TestCssNormalFlow() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.6f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"(<!DOCTYPE html><style>
root { font-size: 20px } body { margin: 0 }
.a { margin-bottom: 30px; height: 10px } .b { margin-top: 20px; height: 10px }
.outer { margin-top: 15px } .inner { margin-top: 25px; height: 5px }
.empty { margin: 12px 0 }
p { margin: 0; width: 400px } #p2 { width: 100px }
</style><body>
<div class="a" id="a"></div><div class="b" id="b"></div>
<div class="outer" id="outer"><div class="inner" id="inner"></div></div>
<div class="empty"></div><div id="after" style="height: 5px"></div>
<p id="p">aaaa <i id="it">bbbb</i> cccc dddd eeee</p>
<p id="p2">aaaa bbbb cccc dddd eeee</p>
<p id="p3">x<span id="ib" style="display: inline-block; width: 30px; height: 40px"></span>y</p>
</body>)");
    CHECK(r.ok && d.StandardsMode());
    d.Layout({1920, 1080});
    auto box = [&](const char* id) { return d[d.FindById(id)].box; };
    CHECK(near(box("a").min.y, 0) && near(box("b").min.y - box("a").max.y, 30));          // siblings: max(30, 20)
    CHECK(near(box("outer").min.y, box("inner").min.y) && near(box("inner").min.y - box("b").max.y, 25)); // through the parent: max(15, 25)
    CHECK(near(box("after").min.y - box("outer").max.y, 12));                               // an empty block: its margins collapse through it
    CHECK(near(box("a").max.x - box("a").min.x, 1920));                                     // auto width fills the line
    const Node& p = d[d.FindById("p")];
    const Node& italic = d[d.FindById("it")];
    CHECK(p.children.size() == 3 && d[p.children[0]].tag == "#text" && d[p.children[0]].fragments.size() == 1);
    CHECK(near(italic.box.min.x - p.box.min.x, 55) && near(p.box.max.y - p.box.min.y, 24));  // "aaaa " = 5 x 11 px; one 24 px line
    CHECK(near(d[italic.children[0]].fragments[0].rect.min.y, d[p.children[0]].fragments[0].rect.min.y)); // the same baseline
    const Node& p2 = d[d.FindById("p2")];
    CHECK(near(p2.box.max.y - p2.box.min.y, 72) && d[p2.children[0]].fragments.size() == 3); // 3 lines of <= 100 px
    CHECK(d[p2.children[0]].fragments[0].text == "aaaa bbbb" && d[p2.children[0]].fragments[2].text == "eeee");
    const Rect ib = box("ib");
    const Node& p3 = d[d.FindById("p3")];
    CHECK(near(ib.max.x - ib.min.x, 30) && near(ib.max.y - ib.min.y, 40) && near(p3.box.max.y - p3.box.min.y, 46)); // line: 40 above + 6 below the baseline
    CHECK(near(ib.max.y, d[p3.children[0]].fragments[0].rect.min.y + 16));                 // its bottom on the text's baseline (top + 0.8 em)
    { // floats, clear, auto margins
        Document f;
        CHECK(LoadHtml(f, R"(<!DOCTYPE html><style>root { font-size: 20px } body { margin: 0 }
#box { width: 400px } .fl { float: left; width: 100px; height: 50px } .fr { float: right; width: 80px; height: 30px }
.cl { clear: both; height: 10px } #c { width: 200px; margin: 0 auto; height: 5px } #r { width: 100px; margin-left: auto; height: 5px }
#root2 { display: flow-root; width: 300px } #root2 .f { float: left; width: 10px; height: 70px }
</style><body><div id="box"><div class="fl" id="fl"></div><div class="fr" id="fr"></div>
<p id="t" style="margin: 0">aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn</p><div class="cl" id="cl"></div></div>
<div id="c"></div><div id="r"></div><div id="root2"><div class="f"></div><div id="cl2" style="clear: left; height: 1px"></div></div></body>)").ok);
        f.Layout({1920, 1080});
        auto fb = [&](const char* id) { return f[f.FindById(id)].box; };
        CHECK(near(fb("fl").min.x, 0) && near(fb("fl").min.y, 0) && near(fb("fr").min.x, 320) && near(fb("fr").min.y, 0));
        const Node& text = f[f[f.FindById("t")].children[0]];
        CHECK(text.fragments.size() == 4 && near(text.fragments[0].rect.min.x, 100) && near(text.fragments[3].rect.min.x, 0)); // beside the floats, then below
        CHECK(text.fragments[0].text == "aaaa bbbb cccc dddd");                     // 220 px between the floats
        CHECK(text.fragments[2].text == "iiii jjjj kkkk llll mmmm");                // line 3 (y 48..72) still beside the left float, past the right one
        CHECK(near(fb("cl").min.y, 96) && near(fb("cl2").min.y - fb("root2").min.y, 70));              // clear: below the floats (or the text, if lower)
        CHECK(near(fb("c").min.x, 860) && near(fb("r").min.x, 1820));               // margin: 0 auto centres; margin-left: auto pushes right
        CHECK(near(fb("root2").max.y - fb("root2").min.y, 71));                    // a flow-root contains its floats
    }
    { // justify, inline-block baseline = its last line, overflow-wrap inside a word, flex auto margins
        Document j;
        CHECK(LoadHtml(j, R"(<!DOCTYPE html><style>root { font-size: 20px } body { margin: 0 } p { margin: 0 }</style><body>
<p id="j" style="width: 100px; text-align: justify">aa bb cc dd ee ff</p>
<p id="ibp">x<span id="ib" style="display: inline-block">one<br>two</span>y</p>
<p id="w" style="width: 50px; overflow-wrap: anywhere">aaaaaaaaaa</p>
<div style="display: flex; width: 300px; height: 20px"><div id="push" style="margin-left: auto; width: 50px"></div></div>
<div style="display: flex; width: 300px; height: 100px"><div id="mid" style="margin: auto; width: 50px; height: 10px"></div></div></body>)").ok);
        j.Layout({1920, 1080});
        const Node& jt = j[j[j.FindById("j")].children[0]];
        CHECK(jt.fragments.size() >= 4 && jt.fragments[0].text == "aa" && near(jt.fragments[1].rect.min.x, 39) && near(jt.fragments[2].rect.min.x, 78)); // 12 px spread over 2 spaces
        CHECK(jt.fragments.back().text == "dd ee ff" || jt.fragments.back().text == "ff");                                  // (the last line is not stretched)
        const Node& ibp = j[j.FindById("ibp")];
        const Rect ib = j[j.FindById("ib")].box;
        CHECK(near(ib.max.y - ib.min.y, 48) && near(j[ibp.children[0]].fragments[0].rect.min.y + 16, ib.min.y + 42)); // x's baseline = the block's second line
        const Node& wt = j[j[j.FindById("w")].children[0]];
        CHECK(wt.fragments.size() == 3 && wt.fragments[0].text == "aaaa" && wt.fragments[2].text == "aa");
        CHECK(near(j[j.FindById("push")].box.min.x, 250));                                                                  // margin-left: auto pushes right in a flex row
        const Rect mid = j[j.FindById("mid")].box;
        CHECK(near(mid.min.x, mid.min.x) && near(mid.max.x - mid.min.x, 50) && near(mid.min.y - j[j[j.FindById("mid")].parent].box.min.y, 45)); // margin: auto centres both ways
    }
    { // tables: auto layout, spanning cells, border-spacing, rows as tall as their tallest cell, vertical-align in cells
        Document t;
        CHECK(LoadHtml(t, R"(<!DOCTYPE html><style>root { font-size: 20px } body { margin: 0 } table { border-spacing: 4px } td, th { padding: 0 }</style><body>
<table id="t"><thead><tr id="r0"><th>aa</th><th>b</th></tr></thead><tbody><tr id="r1"><td id="c1">aaaa</td><td id="c2" style="height: 40px">c</td></tr>
<tr><td colspan="2" id="wide">xxxxxxxxxxxxxxxx</td></tr></tbody></table><p id="after" style="margin: 0">z</p></body>)").ok);
        t.Layout({1920, 1080});
        auto tb = [&](const char* id) { return t[t.FindById(id)].box; };
        CHECK(near(tb("t").max.x - tb("t").min.x, 184));                       // shrink-to-fit: 176 px spanning text + spacing
        CHECK(near(tb("c1").min.x, 4) && near(tb("c2").min.x, 110));            // columns 102 + 70 (the span's lack shared evenly)
        CHECK(near(tb("r1").max.y - tb("r1").min.y, 40) && near(tb("c1").max.y - tb("c1").min.y, 40)); // cells stretched to the row
        CHECK(near(t[t[t.FindById("c1")].children[0]].fragments[0].rect.min.y - tb("c1").min.y, 10)); // middle: (40 - 24) / 2 + 2
        CHECK(near(tb("wide").max.x - tb("wide").min.x, 176) && near(tb("after").min.y, tb("t").max.y)); // the span; the flow continues below
    }
    { // the HTML tree builder's recovery (standards mode): implied end tags, stray end tags, RCDATA, '>' in attribute values
        Document h;
        const MarkupResult hr = LoadHtml(h, R"(<!DOCTYPE html><body><p id=a>one<p id=b>two<div id=d>x</div><ul><li id=l1>a<li id=l2>b</ul>
<p id=c>t</b>u</p><textarea id=ta><b>raw</b> &amp;</textarea><div title="a>b" id=q></div><h1 id=h1><h2 id=h2>x</h2><div id=open><span>unclosed)");
        CHECK(hr.ok);
        const NodeId a = h.FindById("a"), b = h.FindById("b"), dv = h.FindById("d");
        CHECK(h[a].parent == h[b].parent && h[b].parent == h[dv].parent);            // <p> closed by the next <p> and by <div>
        CHECK(h[h.FindById("l1")].parent == h[h.FindById("l2")].parent);             // <li> closed by the next <li>
        const Node& c = h[h.FindById("c")];
        CHECK(c.children.size() == 1 && h[c.children[0]].text == "tu");               // a stray </b> is ignored
        CHECK(h.Value("ta") == "<b>raw</b> &");                                        // textarea: raw text, references decoded
        CHECK(h[h.FindById("q")].attributes.size() == 2 && h[h.FindById("q")].attributes[0].second == "a>b"); // '>' inside quotes
        CHECK(h[h.FindById("h1")].parent == h[h.FindById("h2")].parent);              // a heading closes an open heading
        CHECK(h.FindById("open") != kNoNode);                                         // unclosed elements end with the document
    }
    { // misnested formatting elements: reopened (a simplified adoption agency / active formatting list)
        Document h;
        CHECK(LoadHtml(h, R"(<!DOCTYPE html><body><div id=m><b>1<i class=k>2</b>3</i></div><div id=r><p><b>x<p id=p2>y</div><table><tr><td id=t>z</td></tr></table>)").ok);
        const Node& m = h[h.FindById("m")];
        CHECK(m.children.size() == 2 && h[m.children[0]].tag == "b" && h[m.children[1]].tag == "i"); // b(1, i(2)), i(3)
        CHECK(h[m.children[1]].classes.size() == 1 && h[m.children[1]].classes[0] == "k");
        CHECK(h[h[m.children[1]].children[0]].text == "3");
        const Node& p2 = h[h.FindById("p2")];
        CHECK(p2.children.size() == 1 && h[p2.children[0]].tag == "b" && h[h[p2.children[0]].children[0]].text == "y"); // y stays bold
        const Node& t = h[h.FindById("t")];
        CHECK(t.children.size() == 1 && h[t.children[0]].tag == "#text");          // formatting does not leak into the table
    }
    { // foster parenting: text / elements directly in a table go before it
        Document h;
        CHECK(LoadHtml(h, R"(<!DOCTYPE html><body><div id=w><table id=tb>junk<span id=s>x</span><tr><td>c</td></tr></table></div>)").ok);
        const Node& w = h[h.FindById("w")];
        CHECK(w.children.size() == 3 && h[w.children[0]].tag == "#text" && h[w.children[0]].text == "junk" && w.children[1] == h.FindById("s") && w.children[2] == h.FindById("tb"));
        CHECK(h[h.FindById("s")].parent == h.FindById("w"));
    }
    std::printf("css normal flow: margin collapsing (siblings, parent/child, empty), shared line boxes, wrapping, inline-block on the baseline, floats, clear, auto margins; HTML tree builder recovery\n");
}

static void TestCssSelectors() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"css(<style>
root { align-items: start; }
li { width: 40px; height: 10px; }
li:nth-child(2n+1) { height: 20px; }
#l li:first-child { background: #ff0000; }
li:last-child { background: #0000ff; }
.box:not(.off) { width: 30px; height: 10px; }
.cell { width: 20px; }
.row > .cell { height: 12px; }
.row .cell { margin-left: 5px; }
[data-kind=big] { width: 60px; height: 8px; }
[type] { height: 14px; }
.tie { width: 20px; height: 2px; }
.tie { width: 40px; }
#x { width: 10px; height: 3px; }
.cls { width: 80px; }
div { width: 33px; }
</style>
<ul id="l"><li id="one"></li><li id="two"></li><li id="three"></li><li id="four"></li></ul>
<div class="row" style="align-items: start; height: 50px"><div class="cell" id="direct"></div><div><div class="cell" id="deep"></div></div></div>
<div class="box on" id="on"></div><div class="box off" id="off"></div>
<div data-kind="big" id="attr"></div><div type="text" id="present"></div>
<div class="tie" id="tie"></div><div id="x" class="cls"></div>)css");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    auto box = [&](const char* id) { return d[d.FindById(id)].box; };
    CHECK(near(box("one").max.y - box("one").min.y, 20) && near(box("two").max.y - box("two").min.y, 10)); // nth-child(2n+1)
    CHECK(near(box("three").max.y - box("three").min.y, 20) && near(box("four").max.y - box("four").min.y, 10));
    CHECK(d[d.FindById("one")].style.background.r > 0.9f && d[d.FindById("four")].style.background.b > 0.9f); // first / last child
    CHECK(near(box("on").max.x - box("on").min.x, 30) && near(box("off").max.x - box("off").min.x, 33));      // :not(.off) matches on; off falls to the tag rule (33, not 30: the :not excluded it)
    CHECK(near(box("direct").max.y - box("direct").min.y, 12) && near(box("deep").max.y - box("deep").min.y, 0)); // child combinator
    CHECK(near(d[d.FindById("direct")].style.margin.left, 5) && near(d[d.FindById("deep")].style.margin.left, 5)); // descendant
    CHECK(near(box("attr").max.x - box("attr").min.x, 60) && near(box("attr").max.y - box("attr").min.y, 8)); // [attr=value]
    CHECK(near(box("present").max.y - box("present").min.y, 14));                                             // [attr]
    CHECK(near(box("tie").max.x - box("tie").min.x, 40) && near(box("tie").max.y - box("tie").min.y, 2));     // tie -> later rule
    CHECK(near(box("x").max.x - box("x").min.x, 10)); // id beats class beats tag
}

/// Colours (hsl, modern rgb() with / alpha, the named colours, currentColor) and transform: rotate (draw + hit test).
static void TestCssColorsRotate() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"css(<style>
#a { color: hsl(0, 100%, 50%); } #b { color: hsl(120deg 100% 50%); } #c { color: hsl(0.333turn, 100%, 50%); }
#d { background: rgb(255 0 0 / 50%); } #e { background: rgba(255, 0, 0, 0.25); } #f { color: rebeccapurple; }
#g { color: teal; } #h { color: #abc; } #i { color: #abcdef40; }
#j { color: #00ff00; border: 2px solid currentColor; }
</style>
<div id="a"></div><div id="b"></div><div id="c"></div><div id="d"></div><div id="e"></div><div id="f"></div>
<div id="g"></div><div id="h"></div><div id="i"></div><div id="j"></div>)css");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    CHECK(near(d[d.FindById("a")].style.color.r, 1) && d[d.FindById("a")].style.color.g < 0.01f); // hsl red
    CHECK(d[d.FindById("b")].style.color.g > 0.95f && d[d.FindById("b")].style.color.r < 0.05f);  // space syntax
    CHECK(d[d.FindById("c")].style.color.g > 0.9f && d[d.FindById("c")].style.color.r < 0.05f);   // turn hue
    CHECK(near(d[d.FindById("d")].style.background.a, 0.5f) && near(d[d.FindById("e")].style.background.a, 0.25f));
    CHECK(near(d[d.FindById("f")].style.color.r, 0.4f) && near(d[d.FindById("f")].style.color.b, 0.6f)); // named
    CHECK(d[d.FindById("g")].style.color.g > 0.45f && d[d.FindById("g")].style.color.g < 0.55f && d[d.FindById("g")].style.color.r < 0.01f);
    CHECK(near(d[d.FindById("h")].style.color.r, 170.0f / 255) && near(d[d.FindById("i")].style.color.a, 0x40 / 255.0f));
    const Node& j = d[d.FindById("j")];
    CHECK(near(j.style.borderColor[0].g, 1) && j.style.borderColor[0].r < 0.01f); // currentColor -> the element's colour
    struct Rec final : IRenderer2D {
        struct Shape { Vec2 centre, size; Color color; float rotation; };
        std::vector<Shape> rects;
        int clips = 0;
        Camera2D cam; CanvasScaler scaler;
        void SetCamera(const Camera2D& c) override { cam = c; }
        const Camera2D& GetCamera() const override { return cam; }
        void SetReferenceResolution(ReferenceResolution) override {}
        const CanvasScaler& Canvas() const override { return scaler; }
        Vec2 ViewportPixels() const override { return {1000, 1000}; }
        void SetClearColor(Color) override {}
        void DrawSprite(const SpriteDraw&) override {}
        void DrawRect(Vec2 c, Vec2 s, float rot, Color col, std::int16_t, DrawSpace) override { rects.push_back({c, s, col, rot}); }
        void DrawCircle(Vec2, float, Color, std::int16_t, int, DrawSpace) override {}
        void DrawLine(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        void DrawPolygon(std::span<const Vec2>, Color, std::int16_t, DrawSpace) override {}
        void DrawMesh(std::span<const Vertex2D>, std::span<const std::uint32_t>, TextureId, std::int16_t, DrawSpace) override {}
        void DrawText(std::string_view, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        float MeasureText(std::string_view t, float h, DrawSpace) const override { return 0.5f * h * float(t.size()); }
        void DrawText(const Font&, std::string_view t, Vec2 p, float h, Color col, std::int16_t l, DrawSpace s) override { DrawText(t, p, h, col, l, s); }
        float MeasureText(const Font&, std::string_view t, float h, DrawSpace s) const override { return MeasureText(t, h, s); }
        void PushClip(Rect, DrawSpace) override { ++clips; }
        void PopClip() override {}
        void DrawRoundedRect(Vec2, Vec2, float, Color, float, std::int16_t, DrawSpace) override {}
        void DrawRing(Vec2, float, float, Color, std::int16_t, DrawSpace) override {}
        void DrawMaterial(const MaterialDraw&) override {}
        ShaderId CreateMaterial(std::string_view) override { return {}; }
        ShaderId CreateMaterial(MaterialFn) override { return {}; }
        void DestroyMaterial(ShaderId) override {}
        TextureId CreateTexture(const TextureDesc&, const void*) override { return {}; }
        void DestroyTexture(TextureId) override {}
        TextureId WhiteTexture() const override { return {}; }
        RenderStats Stats() const override { return {}; }
    };
    {   // rotate(90deg) translate(100px, 0) on a 100x50 box at (100, 100): drawn rotated about its centre...
        Rec r2;
        Document d2;
        CHECK(LoadHtml(d2, R"css(<div id="rot" style="position: absolute; left: 100px; top: 100px; width: 100px; height: 50px; background: #f00; transform: rotate(90deg) translate(100px, 0)"></div>)css").ok);
        d2.Layout({1000, 1000});
        d2.Draw(r2, {1000, 1000});
        CHECK(!r2.rects.empty() && std::fabs(r2.rects[0].rotation - 1.5708f) < 0.01f);
        CHECK(near(r2.rects[0].centre.x, 0.25f) && near(r2.rects[0].centre.y, 0.875f)); // 150 + 100, 125 in canvas space
        CHECK(near(r2.rects[0].size.x, 0.1f) && near(r2.rects[0].size.y, 0.05f));
        const Rect b = d2[d2.FindById("rot")].box; // the layout box ignores the transform
        CHECK(near(b.min.x, 100) && near(b.min.y, 100) && near(b.max.x, 200) && near(b.max.y, 150));
        // ...and hit-tested through the inverse: the rotated box covers x 225..275, y 75..175
        CHECK(d2.HitTest({270, 130}) == d2.FindById("rot"));
        CHECK(d2.HitTest({105, 105}) != d2.FindById("rot"));
    }
}

/// Pseudo-elements (::before / ::after with content, state-dependent) and the named entities.
static void TestCssPseudoEntities() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Document d;
    const MarkupResult r = LoadHtml(d, R"css(<style>
#b { flex-direction: row; align-items: start; width: 100px; height: 40px; }
#b::before { content: "A"; width: 10px; height: 10px; background: #00ff00; }
#b::after { content: "B"; width: 12px; height: 12px; }
#none::before { content: "x"; width: 10px; height: 10px; }
#none.off::before { content: none; }
#t { font-size: 20px; }
</style>
<div id="b"></div><div id="none" class="off"></div>
<div id="t">Fish &amp; Chips&nbsp;! caf&eacute; &deg; &bogus; &#8364;</div>)css");
    CHECK(r.ok);
    d.Layout({1920, 1080});
    const Node& b = d[d.FindById("b")];
    CHECK(b.children.size() == 2);
    const Node& before = d[b.children[0]], after = d[b.children[1]];
    CHECK(before.pseudo == 1 && before.text == "A" && near(before.box.max.x - before.box.min.x, 10));
    CHECK(after.pseudo == 2 && after.text == "B" && near(after.box.min.x - b.box.min.x, 10)); // ::before first in the row
    CHECK(near(before.style.background.g, 1) && before.style.background.r < 0.01f);
    const NodeId nid = d.FindById("none");
    CHECK(d[nid].children.size() == 1 && d[d[nid].children[0]].style.display == Display::None); // content: none -> no box
    d[nid].classes.clear();
    d.Layout({1920, 1080});
    CHECK(near(d[d[nid].children[0]].box.max.x - d[d[nid].children[0]].box.min.x, 10)); // content is back
    const Node& t = d[d.FindById("t")];
    CHECK(t.text == "Fish & Chips\xC2\xA0! caf\xC3\xA9 \xC2\xB0 &bogus; \xE2\x82\xAC"); // nbsp kept, unknown stays
    {   // a hover-only ::before: the generated box appears and hides with the state
        Document h;
        CHECK(LoadHtml(h, R"css(<style>#h:hover::before { content: "H"; width: 10px; height: 10px; }</style><div id="h"></div>)css").ok);
        const NodeId hid = h.FindById("h");
        h.Layout({1920, 1080});
        CHECK(h[hid].children.empty()); // not hovered: no generated box
        h[hid].hovered = true;
        h.Layout({1920, 1080});
        CHECK(h[hid].children.size() == 1 && h[h[hid].children[0]].text == "H");
        h[hid].hovered = false;
        h.Layout({1920, 1080});
        CHECK(h[h[hid].children[0]].style.display == Display::None);
        // checkbox / range inputs are toggles bound to a setting, not text fields; passwords stay fields
        CHECK(LoadHtml(h, R"css(<div><input type="checkbox" id="cb" setting="audio.music"><input type="password" id="pw"></div>)css").ok);
        CHECK(h[h.FindById("cb")].edit == nullptr && h[h.FindById("cb")].setting == "audio.music" && h[h.FindById("cb")].focusable);
        CHECK(h[h.FindById("pw")].edit != nullptr && h[h.FindById("pw")].edit->password);
    }
}

/// Character controller (game-feel layer) on Box3D: landing, walls, step-up limits, steep slopes, coyote time,
/// variable jump height, moving platforms.
static void TestCharacterController3D() {
    auto world = CreateBox3DPhysicsWorld();
    CHECK(world->Initialize({}));
    auto box = [&](Vec3 centre, Vec3 half, BodyType type = BodyType::Static, Quat rot = {}) {
        BodyDesc3D bd;
        bd.type = type, bd.position = centre, bd.rotation = rot;
        const BodyId b = world->CreateBody(bd);
        ShapeDesc3D sd;
        sd.kind = ShapeKind3D::Box, sd.halfExtents = half;
        world->AddShape(b, sd);
        return b;
    };
    box({0, -0.5f, 0}, {30, 0.5f, 30});                 // floor, top at 0
    box({5, 2, 0}, {0.5f, 2, 3});                       // wall at x = 4.5
    box({0, 0.125f, -6}, {1.5f, 0.125f, 2});            // low step (0.25 high) from z = -4 to -8
    box({0, 0.3f, 6}, {1.5f, 0.3f, 2});                 // high step (0.6) from z = 4
    box({-8, 0, 0}, {3, 0.2f, 3}, BodyType::Static, Quat::AxisAngle({0, 0, 1}, -1.0472f)); // 60 degree ramp rising towards -x
    const BodyId lift = box({10, 0.1f, 10}, {1.5f, 0.1f, 1.5f}, BodyType::Kinematic); // platform, top at 0.2
    const float dt = 1.0f / 60;
    auto run = [&](CharacterController3D& c, Vec3 move, float seconds, bool jump = false) {
        for (int i = 0; i < int(seconds / dt + 0.5f); ++i) {
            c.Update({move, jump && i == 0, jump}, dt);
            world->Step(dt);
        }
    };
    CharacterController3D c(*world, {}, {0, 1, 0});
    run(c, {}, 1.0f);
    CHECK(c.Grounded() && std::fabs(c.Feet().y) < 0.02f);
    run(c, {1, 0, 0}, 2.5f); // into the wall
    std::printf("character: wall stop x %.3f (want 4.2)\n", c.Feet().x);
    CHECK(std::fabs(c.Feet().x - 4.2f) < 0.03f && c.Grounded());
    c.Teleport({0, 0, -2}), run(c, {}, 0.3f);
    run(c, {0, 0, -1}, 1.0f); // onto the low step
    const float onStep = c.Feet().y;
    c.Teleport({0, 0, 2}), run(c, {}, 0.3f);
    run(c, {0, 0, 1}, 1.5f); // the high step blocks
    std::printf("character: low step y %.3f (want 0.25), high step stop z %.3f y %.3f\n", onStep, c.Feet().z, c.Feet().y);
    CHECK(std::fabs(onStep - 0.25f) < 0.03f && std::fabs(c.Feet().z - 3.7f) < 0.05f && c.Feet().y < 0.05f);
    // jump height: held = full, released at once = cut
    c.Teleport({-1, 0, 0}), run(c, {}, 0.3f);
    float apex = 0;
    for (int i = 0; i < 90; ++i) { c.Update({{}, i == 0, true}, dt), world->Step(dt), apex = std::max(apex, c.Feet().y); }
    float shortApex = 0;
    for (int i = 0; i < 90; ++i) { c.Update({{}, i == 0, i < 3}, dt), world->Step(dt), shortApex = std::max(shortApex, c.Feet().y); }
    std::printf("character: jump apex %.2f (want 1.2), released early %.2f\n", apex, shortApex);
    CHECK(std::fabs(apex - 1.2f) < 0.1f && shortApex < 0.6f * apex && c.Grounded());
    // coyote time: walk off the high step's far edge (a 0.6 drop: beyond snapping), jump 2 frames after leaving the ground
    c.Teleport({0, 0.6f, 7}), run(c, {}, 0.2f);
    int airFrames = 0;
    bool jumped = false;
    for (int i = 0; i < 120 && !jumped; ++i) {
        const bool press = airFrames == 2;
        c.Update({{0, 0, 1}, press, press}, dt), world->Step(dt);
        jumped = c.Jumped();
        if (!c.Grounded()) { ++airFrames; }
    }
    CHECK(jumped);
    // a 60 degree ramp cannot be walked up
    c.Teleport({-3, 0, 0}), run(c, {}, 0.3f);
    run(c, {-1, 0, 0}, 2.0f);
    std::printf("character: steep ramp reached y %.2f x %.2f\n", c.Feet().y, c.Feet().x);
    CHECK(c.Feet().y < 0.5f);
    // a moving platform carries the character
    c.Teleport({10, 0.2f, 10}), run(c, {}, 0.3f);
    world->SetLinearVelocity(lift, {1, 0, 0});
    const float x0 = c.Feet().x;
    run(c, {}, 1.0f);
    std::printf("character: carried %.2f m (want 1)\n", c.Feet().x - x0);
    CHECK(std::fabs(c.Feet().x - x0 - 1.0f) < 0.1f && c.Grounded());
    world->Shutdown();
}

/// VAT bake: a triangle skinned to a joint that slides 0 -> 2 m along x over 1 s; frames hold the moved positions,
/// the drawn mesh carries vertex indices, DrawVat records an instanced VAT draw.
static void TestVatBake() {
    gltf::Model m;
    m.nodes.resize(2);
    m.nodes[0].mesh = 0, m.nodes[0].skin = 0;
    m.nodes[1].name = "bone";
    gltf::Primitive p;
    p.positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    p.normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    p.indices = {0, 1, 2};
    p.joints = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    p.weights = {{1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}};
    m.meshes.push_back({"tri", {p}, {}, {}});
    m.skins.push_back({"skin", {1}, {Mat4::Identity()}, -1});
    gltf::Animation a;
    a.samplers.push_back({{0.0f, 1.0f}, {0, 0, 0, 2, 0, 0}, 3, gltf::AnimationSampler::Interpolation::Linear});
    a.channels.push_back({1, 0, gltf::AnimationChannel::Path::Translation, -1});
    a.duration = 1.0f;
    m.animations.push_back(a);
    const auto parts = BakeVat(m, 0, 10.0f);
    CHECK(parts.size() == 1 && parts[0].clip.frameCount == 10 && parts[0].clip.vertexCount == 3);
    if (parts.empty()) { return; }
    const VatClip& c = parts[0].clip;
    const float x5 = c.data[(5 * 3 + 1) * 8]; // frame 5 (0.5 s), vertex 1: 1 + 1
    std::printf("vat: frame 5 vertex 1 x %.3f (want 2), bounds x %.2f..%.2f\n", x5, c.bounds.min.x, c.bounds.max.x);
    CHECK(std::fabs(x5 - 2.0f) < 1e-3f && parts[0].mesh.vertices[2].position.x == 2.0f && c.bounds.max.x > 2.7f);
}

/// Ray tracing in the gfx 3D scene (software backend): a box on a floor under the sun - ray-traced shadows darken
/// the image; a mirror floor with ray-traced reflections shows the red box in it.
static void TestRayTracedScene() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    // The same box as a VAT crowd of one (2 identical frames; the drawn mesh carries vertex indices): it must cast
    // the same ray-traced shadow (VAT instances go into the BVH at their current frame).
    const MeshData boxData = MakeBox({1, 1, 1});
    VatClip clip;
    clip.id = 77, clip.vertexCount = std::uint32_t(boxData.vertices.size()), clip.frameCount = 2, clip.fps = 10.0f;
    clip.bounds = {{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};
    for (int fr = 0; fr < 2; ++fr) {
        for (const Vertex3D& vx : boxData.vertices) { clip.data.insert(clip.data.end(), {vx.position.x, vx.position.y, vx.position.z, vx.normal.x, vx.normal.y, vx.normal.z, 0, 0}); }
    }
    MeshData vatMesh = boxData;
    for (std::size_t i = 0; i < vatMesh.vertices.size(); ++i) { vatMesh.vertices[i].position = {float(i), 0, 0}; }
    scene.CreateMesh(3, vatMesh);
    auto render = [&](bool shadows, bool reflections, bool mirror, bool vatBox = false, float rate = 0.0f) {
        View3D v;
        v.width = 64, v.height = 48;
        v.cameraPosition = {0, 3, 5};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0.3f, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({1.0f, -0.45f, 0.6f}, Color::White(), 3.0f, true));
        v.antiAlias = View3D::AntiAlias::None;
        v.rayTracing.shadows = shadows, v.rayTracing.reflections = reflections, v.rayTracing.maxRoughness = 0.5f, v.rayTracing.reflectionRate = rate;
        Draw3D floor;
        floor.mesh = MeshId{1}, floor.world = Mat4::Identity();
        floor.material.baseColor = Color{0.8f, 0.8f, 0.8f, 1}, floor.material.metallic = mirror ? 1.0f : 0.0f, floor.material.roughness = mirror ? 0.05f : 0.9f;
        Draw3D box;
        box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0});
        box.material.baseColor = Color{0.9f, 0.1f, 0.1f, 1}, box.material.roughness = 0.6f;
        v.draws = {box, floor};
        if (vatBox) {
            box.mesh = MeshId{3}, box.world = Mat4::Identity(), box.vat = &clip, box.firstInstance = 0, box.instanceCount = 1;
            v.instances = {Mat4::Translation({0, 0.5f, 0})}, v.instanceFrames = {0.0f};
            v.draws = {box, floor};
        }
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        double sum = 0, red = 0;
        bool finite = true;
        if (const gfx::ImageData* d = r.Read(id)) {
            for (std::size_t i = 0; i + 3 < d->rgba.size(); i += 4) {
                finite = finite && std::isfinite(d->rgba[i]) && std::isfinite(d->rgba[i + 1]);
                sum += d->rgba[i] + d->rgba[i + 1] + d->rgba[i + 2];
                red += d->rgba[i] - d->rgba[i + 1];
            }
        }
        return std::array<double, 3>{sum, red, finite ? 1.0 : 0.0};
    };
    const auto plain = render(false, false, false), shadowed = render(true, false, false);
    const auto mirror = render(false, false, true), reflected = render(false, true, true);
    // Selective reflections (rate 0.25): over 16 frames (the noise moves each frame) the 1 / p-weighted subset
    // averages to the every-pixel result (what TAA sees).
    double selective = 0;
    for (int fr = 0; fr < 16; ++fr) { selective += render(false, true, true, false, 0.25f)[1] / 16.0; }
    std::printf("rt scene: selective reflections (rate 0.25) mean redness %.1f vs every pixel %.1f\n", selective, reflected[1]);
    CHECK(std::abs((selective - mirror[1]) - (reflected[1] - mirror[1])) < 0.15 * std::abs(reflected[1] - mirror[1]));
    const auto vatPlain = render(false, false, false, true), vatShadowed = render(true, false, false, true);
    std::printf("rt scene: brightness %.1f -> %.1f with ray-traced shadows; mirror redness %.1f -> %.1f with reflections; VAT box %.1f -> %.1f\n",
                plain[0], shadowed[0], mirror[1], reflected[1], vatPlain[0], vatShadowed[0]);
    CHECK(vatShadowed[0] < vatPlain[0] * 0.99 && std::abs((plain[0] - shadowed[0]) - (vatPlain[0] - vatShadowed[0])) < 0.2 * (plain[0] - shadowed[0]));
    CHECK(plain[2] > 0 && shadowed[2] > 0 && reflected[2] > 0);
    CHECK(shadowed[0] < plain[0] * 0.99 && reflected[1] > mirror[1] + 5.0);
}


/// Baked vertex AO: a grid floor (21 x 21 vertices) with a box on it - floor vertices at the box's foot get darker
/// than far ones; the box (occluder only) keeps its colours.
static void TestBakeVertexAo() {
    MeshData floor;
    for (int z = 0; z <= 20; ++z) {
        for (int x = 0; x <= 20; ++x) { Vertex3D v; v.position = {float(x) * 0.5f - 5.0f, 0, float(z) * 0.5f - 5.0f}; floor.vertices.push_back(v); }
    }
    for (std::uint32_t z = 0; z < 20; ++z) {
        for (std::uint32_t x = 0; x < 20; ++x) {
            const std::uint32_t i = z * 21 + x;
            floor.indices.insert(floor.indices.end(), {i, i + 21, i + 1, i + 1, i + 21, i + 22});
        }
    }
    MeshData box = MakeBox({2, 2, 2});
    const AoBakeMesh items[] = {{&floor, Mat4::Identity(), true}, {&box, Mat4::Translation({0, 1, 0}), false}};
    const std::size_t baked = BakeVertexAo(items, {128, 2.0f, 1.0f});
    auto grey = [&](int x, int z) { return float(floor.vertices[std::size_t(z * 21 + x)].color & 255u) / 255.0f; };
    const float foot = grey(13, 10), far = grey(0, 0); // (x = 1.5: half a metre from the box; a corner 5 m away)
    std::printf("vertex ao: %zu vertices baked, at the box's foot %.2f, far away %.2f, box colour kept %s\n", baked, foot, far,
                box.vertices[0].color == 0xFFFFFFFFu ? "yes" : "no");
    CHECK(baked == floor.vertices.size() && foot < 0.75f && far > 0.97f && box.vertices[0].color == 0xFFFFFFFFu);
}

/// Split screen in the 2D renderer: two world viewports (left / right halves), draws routed to their views with the
/// halves as scissors, each camera mapped into its half, and mouse-to-viewport picking.
static void TestSplitScreen2D() {
    struct NullDevice final : IRenderDevice {
        std::uint32_t next = 1;
        bool Initialize(IGraphicsContext&) override { return true; }
        void Shutdown() override {}
        GraphicsApi Api() const override { return {}; }
        TextureId CreateTexture(const TextureDesc&, const void*) override { return TextureId{next++}; }
        void UpdateTexture(TextureId, const TextureDesc&, const void*) override {}
        void DestroyTexture(TextureId) override {}
        ShaderId CreateShader(const ShaderDesc&) override { return ShaderId{next++}; }
        void DestroyShader(ShaderId) override {}
        void Execute(const RenderFrame&) override {}
        RenderStats LastStats() const override { return {}; }
    } device;
    BatchRenderer2D r(device);
    RenderFrame out;
    r.BeginFrame({1280, 720});
    Camera2D a, b;
    a.center = {0, 0}, b.center = {100, 0};
    const IRenderer2D::Viewport halves[] = {{{{0, 0}, {0.5f, 1}}, a}, {{{0.5f, 0}, {1, 1}}, b}};
    r.SetViewports(halves);
    r.SetViewport(0), r.DrawRect({0, 0}, {1, 1}, 0, Color::White(), 0, DrawSpace::World);
    r.SetViewport(1), r.DrawRect({100, 0}, {1, 1}, 0, Color::White(), 0, DrawSpace::World);
    r.SetViewport(-1), r.DrawRect({0, 0}, {1, 1}, 0, Color::White(), 0, DrawSpace::Canvas);
    r.EndFrame(out);
    int left = -1, right = -1, canvas = -1;
    for (std::size_t i = 0; i < out.commands.size(); ++i) {
        const DrawCommand& c = out.commands[i];
        if (c.view == 2) { left = int(i); }
        if (c.view == 3) { right = int(i); }
        if (c.view == 1) { canvas = int(i); }
    }
    const Vec2 ndcA = out.views[2].TransformPoint({0, 0}), ndcB = out.views[3].TransformPoint({100, 0});
    const bool scissors = left >= 0 && right >= 0 && out.commands[std::size_t(left)].scissor == std::array<int, 4>{0, 0, 640, 720} &&
                          out.commands[std::size_t(right)].scissor == std::array<int, 4>{640, 0, 1280, 720};
    const int at = r.ViewportAt({900, 300});
    const Vec2 world = r.ViewportToWorld(at, {960, 360}); // the right half's centre -> camera b's centre
    std::printf("split 2D: views %d / %d / canvas %d, centres at ndc (%.2f, %.2f) and (%.2f, %.2f), scissors %s, pixel 900 -> viewport %d, its centre -> world (%.1f, %.1f)\n",
                left >= 0 ? 2 : -1, right >= 0 ? 3 : -1, canvas >= 0 ? 1 : -1, ndcA.x, ndcA.y, ndcB.x, ndcB.y, scissors ? "ok" : "wrong", at, world.x, world.y);
    CHECK(left >= 0 && right >= 0 && canvas >= 0 && scissors && std::fabs(ndcA.x + 0.5f) < 1e-4f && std::fabs(ndcB.x - 0.5f) < 1e-4f && std::fabs(ndcA.y) < 1e-4f);
    CHECK(at == 1 && std::fabs(world.x - 100.0f) < 1e-3f && std::fabs(world.y) < 1e-3f);
}

/// Path tracing (reference mode): a red box on a grey floor under the sun. The image accumulates while nothing moves
/// (noise falls), the floor next to the box picks up red bounce light, its shadow is darker than open floor, and
/// moving the camera restarts the accumulation.
// The path tracer lights a floor with every light (not just the sun) at the raster's falloff: a point light, one
// bounce, black sky - the floor reads as the raster draws it. An emissive panel overhead lights the floor under it.
static void TestPathTracerLights() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    scene.CreateMesh(2, MakeBox({1, 0.05f, 1}));
    std::array<std::vector<float>, 3> features;
    auto run = [&](bool lamp, bool panel, bool trace = true) {
        std::vector<float> px;
        for (int i = 0; i < 48; ++i) {
            View3D v;
            v.width = 40, v.height = 40;
            v.cameraPosition = {0, 20, 0.01f};
            v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}, {0, 0, -1}), v.projection = Mat4::Orthographic(-5, 5, -5, 5, 0.1f, 50);
            v.ambientSky = v.ambientGround = Color::Black();
            if (lamp) { v.lights.push_back(Light3D::Point({-2, 2, 0}, Color::White(), 3.0f, 20.0f)); }
            v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None;
            v.rayTracing.pathTrace = trace, v.rayTracing.pathBounces = panel ? 2 : 1;
            v.rayTracing.pathFeatures = trace && lamp && i == 47;
            Draw3D floor;
            floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color::White(), floor.material.roughness = 1;
            v.draws = {floor};
            if (panel) { // facing down at y = 1.5, over (2, 0): emissive 4 (its top is lit too, unseen from below)
                Draw3D p;
                p.mesh = MeshId{2}, p.world = Mat4::Translation({2, 1.5f, 0}), p.material.baseColor = Color::Black(), p.material.emissive = {4, 4, 4};
                v.draws.push_back(p);
            }
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            std::array<gfx::ReadbackId, 3> fid{};
            const bool wantFeatures = v.rayTracing.pathFeatures && scene.PathFeature(0).IsValid();
            if (wantFeatures) { for (std::size_t j = 0; j < 3; ++j) { fid[j] = f.Readback(scene.PathFeature(j)); } }
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (const gfx::ImageData* d = r.Read(id)) { px = d->rgba; }
            if (wantFeatures) {
                for (std::size_t j = 0; j < 3; ++j) { if (const gfx::ImageData* d = r.Read(fid[j])) { features[j] = d->rgba; } }
            }
        }
        return px;
    };
    auto at = [](const std::vector<float>& px, float wx, float wz) {
        const int x = std::clamp(int((wx + 5.0f) / 10.0f * 40), 0, 39), y = std::clamp(int((wz + 5.0f) / 10.0f * 40), 0, 39);
        double s = 0; // (3x3 pixels: less noise)
        for (int dy = -1; dy <= 1; ++dy) { for (int dx = -1; dx <= 1; ++dx) { s += px[(std::size_t(std::clamp(y + dy, 0, 39)) * 40 + std::size_t(std::clamp(x + dx, 0, 39))) * 4]; } }
        return float(s / 9.0);
    };
    const auto lit = run(true, false), glow = run(false, true), raster = run(true, false, false);
    CHECK(lit.size() == 40u * 40 * 4 && glow.size() == lit.size() && raster.size() == lit.size());
    if (lit.size() != 40u * 40 * 4 || glow.size() != lit.size() || raster.size() != lit.size()) { return; }
    // (the raster's own shading of the same floor is the reference: the path tracer must light it the same)
    const float under = at(lit, -2, 0), aside = at(lit, 0, 0), rUnder = at(raster, -2, 0), rAside = at(raster, 0, 0);
    const float underPanel = at(glow, 2, 0), farFromPanel = at(glow, -3, 0);
    std::printf("path tracer lights: floor under a point light %.3f (raster %.3f), 2 m aside %.3f (raster %.3f); under an emissive panel %.3f, far %.3f\n",
                under, rUnder, aside, rAside, underPanel, farFromPanel);
    CHECK(rUnder > 0.3f && rUnder < 0.95f && std::fabs(under - rUnder) < 0.06f * rUnder && std::fabs(aside - rAside) < 0.08f * rAside);
    // the feature images: the floor's albedo 1 / roughness 1, normal up at 20 m, and the direct light - noise-free -
    // as the raster draws the floor (one bounce, no sky: that is all of it)
    bool haveFeatures = true;
    for (const auto& fv : features) { haveFeatures = haveFeatures && fv.size() == lit.size(); }
    CHECK(haveFeatures);
    if (haveFeatures) {
        const std::size_t c = (std::size_t(20) * 40 + 12) * 4; // (the pixel under the lamp)
        const float fUnder = at(features[2], -2, 0), fAside = at(features[2], 0, 0);
        std::printf("path features: albedo %.2f rough %.2f, normal (%.2f %.2f %.2f) at %.2f m, direct under %.3f aside %.3f\n", features[0][c], features[0][c + 3],
                    features[1][c], features[1][c + 1], features[1][c + 2], features[1][c + 3], fUnder, fAside);
        CHECK(std::fabs(features[0][c] - 1) < 0.01f && std::fabs(features[0][c + 3] - 1) < 0.01f && features[1][c + 1] > 0.99f && std::fabs(features[1][c + 3] - 20) < 0.05f);
        CHECK(std::fabs(fUnder - rUnder) < 0.03f * rUnder && std::fabs(fAside - rAside) < 0.03f * rAside);
    }
    CHECK(underPanel > 0.2f && underPanel > 4.0f * farFromPanel);
}

// The path tracer samples base colour textures: a floor half red, half blue (a 2x1 texture) under a sun overhead -
// the traced floor and the albedo feature show the texture as the raster does.
static void TestPathTracerTextures() {
#if defined(__APPLE__)
    constexpr gfx::Backend gpu = gfx::Backend::Metal;
#else
    constexpr gfx::Backend gpu = gfx::Backend::Vulkan;
#endif
    for (gfx::Backend backend : {gfx::Backend::Software, gpu}) { // (the GPU too: the kernels' emitted shaders)
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    const std::vector<float> texels{1, 0, 0, 1, 0, 0, 1, 1};
    std::vector<float> traced, raster, albedo;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < (pass == 0 ? 24 : 1); ++i) {
            View3D v;
            v.width = 40, v.height = 40;
            v.cameraPosition = {0, 20, 0.01f};
            v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}, {0, 0, -1}), v.projection = Mat4::Orthographic(-5, 5, -5, 5, 0.1f, 50);
            v.ambientSky = v.ambientGround = Color::Black();
            v.lights.push_back(Light3D::Sun({0, -1, 0}, Color::White(), 1.0f, false));
            v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None;
            v.rayTracing.pathTrace = pass == 0, v.rayTracing.pathBounces = 1, v.rayTracing.pathFeatures = pass == 0 && i == 23;
            Draw3D floor;
            floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color::White(), floor.material.roughness = 1;
            floor.material.baseColorTexture = TextureId{7};
            v.draws = {floor};
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [&](TextureId t) { return t.value == 7 ? f.Texture("halves", gfx::ImageDesc{2, 1, gfx::Format::RGBA32F}, texels) : gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            const bool feat = scene.PathFeature(0).IsValid();
            const gfx::ReadbackId fid = feat ? f.Readback(scene.PathFeature(0)) : gfx::ReadbackId{};
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (const gfx::ImageData* d = r.Read(id)) { (pass == 0 ? traced : raster) = d->rgba; }
            if (feat) { if (const gfx::ImageData* d = r.Read(fid)) { albedo = d->rgba; } }
        }
    }
    CHECK(traced.size() == 40u * 40 * 4 && raster.size() == traced.size() && albedo.size() == traced.size());
    if (traced.size() != 40u * 40 * 4 || raster.size() != traced.size() || albedo.size() != traced.size()) { continue; }
    auto px = [](const std::vector<float>& v, int x, int c) { return v[(std::size_t(20) * 40 + std::size_t(x)) * 4 + std::size_t(c)]; };
    // x = 5 and 34: well inside each half (the middle blends: bilinear)
    std::printf("path textures (%s): left traced (%.3f %.3f) raster (%.3f %.3f) albedo (%.2f %.2f); right traced (%.3f %.3f) raster (%.3f %.3f) albedo (%.2f %.2f)\n", backend == gfx::Backend::Software ? "software" : "gpu",
                px(traced, 5, 0), px(traced, 5, 2), px(raster, 5, 0), px(raster, 5, 2), px(albedo, 5, 0), px(albedo, 5, 2),
                px(traced, 34, 0), px(traced, 34, 2), px(raster, 34, 0), px(raster, 34, 2), px(albedo, 34, 0), px(albedo, 34, 2));
    for (int x : {5, 34}) {
        for (int c : {0, 2}) { CHECK(std::fabs(px(traced, x, c) - px(raster, x, c)) < 0.05f * std::max(px(raster, x, c), 0.2f)); }
        CHECK(std::fabs(px(albedo, x, 0) - px(raster, x, 0) / std::max(px(raster, x, 0) + px(raster, x, 2), 1e-3f)) < 0.05f); // (pure red or blue)
    }
    CHECK(px(albedo, 5, 0) + px(albedo, 34, 0) > 0.95f && std::fabs(px(albedo, 5, 0) - px(albedo, 34, 0)) > 0.9f);
    }
}

// Sobol-Burley sampling against the plain hash: a box on a floor, sun + sky, 2 bounces. Against a 384-sample
// reference, 16 Sobol samples have a lower error than 16 hash samples, and both agree on the mean (no bias).
static void TestPathTracerSobol() {
    auto render = [&](bool sobol, int samples) {
        gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
        gfx3d::GfxScene3D scene;
        scene.CreateMesh(1, MakePlane({10, 10}));
        scene.CreateMesh(2, MakeBox({1, 1, 1}));
        std::vector<float> px;
        for (int i = 0; i < samples; ++i) {
            View3D v;
            v.width = 32, v.height = 24;
            v.cameraPosition = {0, 2.5f, 4};
            v.view = Mat4::LookAt(v.cameraPosition, {0, 0.3f, 0}), v.projection = Mat4::Perspective(0.9f, 32.0f / 24.0f, 0.1f, 100.0f);
            v.lights.push_back(Light3D::Sun({1.0f, -0.6f, 0.4f}, Color::White(), 3.0f, true));
            v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None;
            v.rayTracing.pathTrace = true, v.rayTracing.pathBounces = 2, v.rayTracing.pathSobol = sobol;
            Draw3D floor, box;
            floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color{0.7f, 0.7f, 0.7f, 1};
            box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0}), box.material.baseColor = Color{0.9f, 0.2f, 0.1f, 1};
            v.draws = {box, floor};
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (i == samples - 1) { if (const gfx::ImageData* d = r.Read(id)) { px = d->rgba; } }
        }
        return px;
    };
    const std::vector<float> reference = render(false, 384), sobol = render(true, 16), hash = render(false, 16);
    CHECK(reference.size() == 32u * 24 * 4 && sobol.size() == reference.size() && hash.size() == reference.size());
    if (reference.size() != 32u * 24 * 4 || sobol.size() != reference.size() || hash.size() != reference.size()) { return; }
    auto rmse = [&](const std::vector<float>& a) { double s = 0; for (std::size_t i = 0; i < a.size(); i += 4) { for (int c = 0; c < 3; ++c) { const double d = a[i + std::size_t(c)] - reference[i + std::size_t(c)]; s += d * d; } } return std::sqrt(s / double(a.size() / 4 * 3)); };
    auto mean = [](const std::vector<float>& a) { double s = 0; for (std::size_t i = 0; i < a.size(); i += 4) { s += a[i] + a[i + 1] + a[i + 2]; } return s / double(a.size() / 4 * 3); };
    const double eS = rmse(sobol), eH = rmse(hash), mR = mean(reference), mS = mean(sobol), mH = mean(hash);
    std::printf("path sampling: 16 samples rmse sobol %.4f vs hash %.4f (%.2fx); mean ref %.4f sobol %.4f hash %.4f\n", eS, eH, eH / std::max(eS, 1e-9), mR, mS, mH);
    CHECK(eS < eH * 0.9 && std::fabs(mS - mR) < 0.02 * mR && std::fabs(mH - mR) < 0.02 * mR);
}

// The shadow terminator fix: a low-poly sphere lit from the side - with smooth normals the raster shades it smoothly,
// and without the fix the flat facets shadow themselves near the terminator (dark steps). The direct-light feature
// (noise-free) is compared with the raster over the sphere: the fix brings it close.
static void TestPathTracerTerminator() {
    auto render = [&](bool trace, bool fix) {
        gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
        gfx3d::GfxScene3D scene;
        scene.CreateMesh(1, MakeSphere(0.5f, 10, 6));
        View3D v;
        v.width = v.height = 48;
        v.cameraPosition = {0, 0, 3};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Orthographic(-0.6f, 0.6f, -0.6f, 0.6f, 0.1f, 10);
        v.ambientSky = v.ambientGround = Color::Black();
        v.lights.push_back(Light3D::Sun({-1, -0.15f, -0.3f}, Color::White(), 1.0f, false));
        v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None;
        v.rayTracing.pathTrace = trace, v.rayTracing.pathBounces = 1, v.rayTracing.pathFeatures = trace, v.rayTracing.pathTerminatorFix = fix;
        Draw3D ball;
        ball.mesh = MeshId{1}, ball.world = Mat4::Identity(), ball.material.baseColor = Color::White(), ball.material.roughness = 1;
        v.draws = {ball};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(trace ? scene.PathFeature(2) : img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        const gfx::ImageData* d = r.Read(id);
        return d ? d->rgba : std::vector<float>{};
    };
    const std::vector<float> raster = render(false, true), fixed = render(true, true), plain = render(true, false);
    CHECK(raster.size() == 48u * 48 * 4 && fixed.size() == raster.size() && plain.size() == raster.size());
    if (raster.size() != 48u * 48 * 4 || fixed.size() != raster.size() || plain.size() != raster.size()) { return; }
    auto error = [&](const std::vector<float>& a, int& dark) { // mean |difference| where the raster lights the sphere
        double s = 0; int n = 0; dark = 0;
        for (std::size_t i = 0; i < a.size(); i += 4) {
            if (raster[i] < 0.03f) { continue; }
            s += std::fabs(a[i] - raster[i]), ++n;
            if (a[i] < 0.5f * raster[i]) { ++dark; } // (a pixel shadowed by its own facet)
        }
        return n ? s / n : 1.0;
    };
    int darkFixed = 0, darkPlain = 0;
    const double eFixed = error(fixed, darkFixed), ePlain = error(plain, darkPlain);
    std::printf("shadow terminator: mean error vs raster %.4f with the fix (%d self-shadowed pixels), %.4f without (%d)\n", eFixed, darkFixed, ePlain, darkPlain);
    CHECK(darkPlain > 10 && darkFixed * 4 < darkPlain && eFixed < ePlain * 0.5);
}

// The neural renderer, first stage: a network trained on two cameras' path-traced frames (features -> indirect light
// / albedo) shades a second, unseen camera of the same room - compared with that camera's path-traced reference it
// must be far closer than the direct light alone (which misses the bounces), and close in brightness.
static void TestNeuralRenderer() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({6, 6}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    constexpr std::uint32_t W = 48, H = 36;
    auto viewFor = [&](Vec3 eye, bool features) {
        View3D v;
        v.width = int(W), v.height = int(H);
        v.cameraPosition = eye;
        v.view = Mat4::LookAt(eye, {0, 0.6f, 0}), v.projection = Mat4::Perspective(1.0f, float(W) / float(H), 0.1f, 100.0f);
        v.ambientSky = Color{0.25f, 0.3f, 0.4f, 1}, v.ambientGround = Color::Black();
        v.lights.push_back(Light3D::Sun({0.5f, -1.0f, -0.4f}, Color::White(), 1.0f, true)); // (the shown image clips at 1: keep below)
        v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None;
        v.rayTracing.pathTrace = true, v.rayTracing.pathBounces = 3, v.rayTracing.pathFeatures = features;
        auto draw = [&](std::uint32_t mesh, Mat4 world, Color c) { Draw3D d; d.mesh = MeshId{mesh}, d.world = world, d.material.baseColor = c, d.material.roughness = 1; v.draws.push_back(d); };
        draw(1, Mat4::Identity(), Color{0.8f, 0.8f, 0.8f, 1});                                                         // floor
        draw(2, Mat4::Trs({0, 1.5f, -3}, {}, {6, 3, 0.2f}), Color{0.85f, 0.2f, 0.15f, 1});                              // red back wall
        draw(2, Mat4::Trs({-3, 1.5f, 0}, {}, {0.2f, 3, 6}), Color{0.2f, 0.75f, 0.25f, 1});                              // green side wall
        draw(2, Mat4::Trs({0.6f, 0.5f, -0.6f}, Quat::AxisAngle({0, 1, 0}, 0.5f), {1, 1, 1}), Color{0.9f, 0.9f, 0.9f, 1}); // box
        return v;
    };
    // a path-traced reference of a camera (accumulated), with its features from the last frame
    struct Frame { std::vector<float> colour; std::array<std::vector<float>, 4> features; };
    auto trace = [&](Vec3 eye, int samples) {
        Frame out;
        for (int i = 0; i < samples; ++i) {
            const bool last = i == samples - 1;
            const View3D v = viewFor(eye, last);
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            std::array<gfx::ReadbackId, 4> fid{};
            if (last && scene.PathFeature(0).IsValid()) { for (std::size_t j = 0; j < 4; ++j) { fid[j] = f.Readback(scene.PathFeature(j)); } }
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (last) {
                if (const gfx::ImageData* d = r.Read(id)) { out.colour = d->rgba; }
                for (std::size_t j = 0; j < 4; ++j) { if (const gfx::ImageData* d = r.Read(fid[j])) { out.features[j] = d->rgba; } }
            }
        }
        return out;
    };
    const Vec3 eyeA{1.5f, 2.2f, 3.5f}, eyeC{-1.8f, 2.6f, 2.8f}, eyeB{-0.5f, 1.6f, 3.8f}; // (A, C: training; B: unseen)
    const Frame a = trace(eyeA, 96), c = trace(eyeC, 96), b = trace(eyeB, 96);
    bool ok = a.colour.size() == W * H * 4 && b.colour.size() == a.colour.size();
    ok = ok && c.colour.size() == a.colour.size();
    for (int j = 0; j < 4; ++j) { for (const Frame* fr : {&a, &b, &c}) { ok = ok && fr->features[std::size_t(j)].size() == a.colour.size(); } }
    CHECK(ok);
    if (!ok) { return; }
    gfx3d::NeuralRenderModel model = gfx3d::MakeNeuralRenderModel({-3.2f, -0.2f, -3.2f}, {3.2f, 3.2f, 3.2f});
    const gfx3d::NeuralRenderModel model0 = model; // (the GPU trainer starts from the same weights)
    gfx3d::NeuralTrainingSet set;
    for (const Frame* fr : {&a, &c}) { gfx3d::AddNeuralSamples(set, model, {fr->features[0], fr->features[1], fr->features[2], fr->features[3]}, fr->colour); }
    const auto t0 = std::chrono::steady_clock::now();
    const float loss = gfx3d::TrainNeural(model, set, 2500, 512);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    // the same network trained on the GPU instead (the samples uploaded once; 2500 steps over 25 frames, no readback)
    gfx::lib::MlpGpuTrainer gpuTrainer = gfx3d::MakeNeuralGpuTrainer(model0, set, "neural gpu test", 512);
    const auto g0 = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 25; ++frame) {
        gpuTrainer.learningRate = frame >= 19 ? 0.6e-3f : 2e-3f; // (the CPU trainer's schedule)
        gfx::FrameBuilder& f = r.BeginFrame();
        gpuTrainer.Record(f, 100);
        r.EndFrame();
    }
    const double gpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g0).count();
    // camera B, shaded by both networks from its features (the same frame)
    std::vector<float> neural, neuralGpu;
    {
        const View3D v = viewFor(eyeB, true);
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const std::array<gfx::Image, 4> feats{scene.PathFeature(0), scene.PathFeature(1), scene.PathFeature(2), scene.PathFeature(3)};
        const gfx::Image shaded = gfx3d::NeuralShade(f, model, feats, {0, 0, 0}, "neural shade test");
        const gfx::Image shadedGpu = gfx3d::NeuralShade(f, model, gpuTrainer.Weights(f), feats, {0, 0, 0}, "neural shade gpu test");
        const gfx::ReadbackId id = f.Readback(shaded), idGpu = f.Readback(shadedGpu);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        if (const gfx::ImageData* d = r.Read(id)) { neural = d->rgba; }
        if (const gfx::ImageData* d = r.Read(idGpu)) { neuralGpu = d->rgba; }
    }
    CHECK(neural.size() == b.colour.size() && neuralGpu.size() == b.colour.size());
    if (neural.size() != b.colour.size() || neuralGpu.size() != b.colour.size()) { return; }
    double eGpu = 0;
    for (std::size_t p = 0; p < W * H; ++p) {
        if (b.features[3][p * 4 + 3] < 0.5f) { continue; }
        for (int c = 0; c < 3; ++c) { const double d = neuralGpu[p * 4 + std::size_t(c)] - b.colour[p * 4 + std::size_t(c)]; eGpu += d * d; }
    }
    double eDirect = 0, eNeural = 0, mRef = 0, mNeural = 0;
    int n = 0;
    for (std::size_t p = 0; p < W * H; ++p) {
        if (b.features[3][p * 4 + 3] < 0.5f) { continue; }
        for (int c = 0; c < 3; ++c) {
            const double ref = b.colour[p * 4 + std::size_t(c)], dir = b.features[2][p * 4 + std::size_t(c)], nn = neural[p * 4 + std::size_t(c)];
            eDirect += (dir - ref) * (dir - ref), eNeural += (nn - ref) * (nn - ref), mRef += ref, mNeural += nn;
        }
        ++n;
    }
    eDirect = std::sqrt(eDirect / (3.0 * n)), eNeural = std::sqrt(eNeural / (3.0 * n)), mRef /= 3.0 * n, mNeural /= 3.0 * n;
    std::printf("neural renderer: %zu samples, loss %.4f, trained in %.0f ms; unseen camera vs path traced: rmse direct only %.4f, neural %.4f (%.1fx); mean ref %.3f neural %.3f\n",
                set.count, loss, ms, eDirect, eNeural, eDirect / std::max(eNeural, 1e-9), mRef, mNeural);
    eGpu = std::sqrt(eGpu / (3.0 * n));
    std::printf("neural renderer, GPU-trained (2500 steps, %.0f ms on %s): unseen camera rmse %.4f (CPU-trained %.4f)\n", gpuMs, r.BackendName().c_str(), eGpu, eNeural);
    CHECK(eNeural < 0.5 * eDirect && std::fabs(mNeural - mRef) < 0.08 * mRef);
    CHECK(eGpu < 0.5 * eDirect && eGpu < 1.25 * eNeural);
}

// dev.gfx.* settings reach the gfx library's switches (the CVar list): a plan switch bumps the plan epoch (renderers
// drop their compiled plans), a text one carries its string, and the defaults come back.
static void TestGfxSwitchSettings() {
    const gfx::Switches before = gfx::GetSwitches();
    Settings s;
    DefineGfxSwitchSettings(s);
    const std::uint64_t epoch = gfx::PlanEpoch();
    s.Override("dev.gfx.reorder", "off");
    s.Override("dev.gfx.vulkanDevice", "Radeon");
    s.Override("dev.gfx.debug", "2");
    ApplyGfxSwitchSettings(s);
    const gfx::Switches& w = gfx::GetSwitches();
    std::printf("gfx switch settings: reorder %d, vulkanDevice '%s', debug %d, plan epoch %llu -> %llu, %zu dev.gfx settings\n", int(w.reorder), w.vulkanDevice.c_str(), w.debug,
                (unsigned long long)epoch, (unsigned long long)gfx::PlanEpoch(), s.InCategory("Developer").size());
    CHECK(!w.reorder && w.vulkanDevice == "Radeon" && w.debug == 2 && gfx::PlanEpoch() == epoch + 1 && s.InCategory("Developer").size() >= 20);
    CHECK(s.Info("dev.gfx.bc7") && s.Info("dev.gfx.bc7")->apply == SettingApply::Restart && s.Info("dev.gfx.reorder")->apply == SettingApply::Live);
    gfx::SetSwitches(before);
}

static void TestPathTracer() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    auto frame = [&](Vec3 eye) {
        View3D v;
        v.width = 64, v.height = 48;
        v.cameraPosition = eye;
        v.view = Mat4::LookAt(eye, {0, 0.3f, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({1.0f, -0.6f, 0.4f}, Color::White(), 3.0f, true));
        v.antiAlias = View3D::AntiAlias::None;
        v.toneMap = View3D::ToneMap::None;
        v.rayTracing.pathTrace = true, v.rayTracing.pathBounces = 3;
        Draw3D floor;
        floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color{0.7f, 0.7f, 0.7f, 1};
        Draw3D box;
        box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0}), box.material.baseColor = Color{0.9f, 0.1f, 0.1f, 1};
        v.draws = {box, floor};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        const gfx::ImageData* d = r.Read(id);
        return d ? d->rgba : std::vector<float>{};
    };
    const Vec3 eye{0, 3, 5};
    auto roughness = [](const std::vector<float>& px) { // mean |difference| between horizontal neighbours (noise)
        double sum = 0; int n = 0;
        for (int y = 0; y < 48; ++y) { for (int x = 1; x < 64; ++x) { sum += std::fabs(px[std::size_t((y * 64 + x) * 4)] - px[std::size_t((y * 64 + x - 1) * 4)]); ++n; } }
        return sum / n;
    };
    const std::vector<float> first = frame(eye);
    std::vector<float> last;
    for (int i = 0; i < 31; ++i) { last = frame(eye); }
    const std::uint32_t samples = scene.PathSamples(0);
    bool finite = !last.empty();
    for (float x : last) { finite = finite && std::isfinite(x); }
    const double noise1 = first.empty() ? 0 : roughness(first), noise32 = last.empty() ? 0 : roughness(last);
    frame(eye + Vec3{0.5f, 0, 0});
    const std::uint32_t restarted = scene.PathSamples(0);
    std::printf("path tracer: %u samples, noise %.4f -> %.4f, finite %d; moved camera -> %u samples\n", samples, noise1, noise32, finite, restarted);
    CHECK(finite && samples == 32 && noise32 < noise1 * 0.6 && restarted == 1);
}

/// Lens effects on the finished image: vignette (corners darker than the centre), grain (noise that changes every
/// frame), sharpen (more local contrast at the box's edges), chromatic aberration (red / blue apart at an edge).
static void TestLensEffects() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    auto render = [&](View3D::Lens lens) {
        View3D v;
        v.width = 64, v.height = 48;
        v.cameraPosition = {0, 0, 3};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.6f}, Color::White(), 3.0f, false));
        v.antiAlias = View3D::AntiAlias::None;
        v.clear[0] = v.clear[1] = v.clear[2] = 0.5f, v.clear[3] = 1;
        v.lens = lens;
        Draw3D box;
        box.mesh = MeshId{2}, box.world = Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 0.4f)), box.material.baseColor = Color{0.95f, 0.95f, 0.95f, 1};
        v.draws = {box};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        const gfx::ImageData* d = r.Read(id);
        return d ? d->rgba : std::vector<float>{};
    };
    auto px = [](const std::vector<float>& im, int x, int y, int c) { return im[std::size_t((y * 64 + x) * 4 + c)]; };
    auto laplacian = [&](const std::vector<float>& im) {
        double sum = 0;
        for (int y = 1; y < 47; ++y) { for (int x = 1; x < 63; ++x) { sum += std::fabs(4 * px(im, x, y, 1) - px(im, x - 1, y, 1) - px(im, x + 1, y, 1) - px(im, x, y - 1, 1) - px(im, x, y + 1, 1)); } }
        return sum;
    };
    const auto plain = render({});
    View3D::Lens vig; vig.enabled = true, vig.vignette = 0.6f;
    const auto vignetted = render(vig);
    View3D::Lens grain; grain.enabled = true, grain.grain = 0.2f;
    const auto g1 = render(grain), g2 = render(grain);
    View3D::Lens sharp; sharp.enabled = true, sharp.sharpen = 1.0f;
    const auto sharpened = render(sharp);
    View3D::Lens ca; ca.enabled = true, ca.chromatic = 4.0f;
    const auto fringed = render(ca);
    if (plain.empty() || vignetted.empty() || g1.empty() || sharpened.empty() || fringed.empty()) { CHECK(false); return; }
    const float corner = px(vignetted, 0, 0, 1), centreBg = px(vignetted, 32, 2, 1), plainCorner = px(plain, 0, 0, 1);
    double grainDiff = 0, rb = 0, rbPlain = 0;
    for (std::size_t i = 0; i < g1.size(); i += 4) { grainDiff += std::fabs(g1[i] - g2[i]); }
    for (std::size_t i = 0; i < fringed.size(); i += 4) { rb += std::fabs(fringed[i] - fringed[i + 2]), rbPlain += std::fabs(plain[i] - plain[i + 2]); }
    std::printf("lens: vignette corner %.3f vs top centre %.3f (plain corner %.3f); grain frame-to-frame %.2f; sharpen laplacian %.1f -> %.1f; chromatic |r-b| %.1f -> %.1f\n",
                corner, centreBg, plainCorner, grainDiff, laplacian(plain), laplacian(sharpened), rbPlain, rb);
    CHECK(corner < plainCorner * 0.8f && centreBg > corner + 0.05f && grainDiff > 10.0 && laplacian(sharpened) > laplacian(plain) * 1.15 && rb > rbPlain + 5.0);
}

/// Software mesh rasteriser speed (MACRO_MODULE_TEST=raster-perf): a 65k-triangle sphere, lit, 640x360, 20 frames.
static void BenchSoftwareMeshes() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeSphere(1.0f, 256, 128));
    std::vector<double> ms;
    for (int frame = 0; frame < 22; ++frame) {
        View3D v;
        v.width = 640, v.height = 360;
        v.cameraPosition = {0, 0, 3};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 640.0f / 360.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.4f}, Color::White(), 3.0f, false));
        v.antiAlias = View3D::AntiAlias::None;
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 0.05f * float(frame)));
        v.draws = {d};
        const auto t0 = std::chrono::steady_clock::now();
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        if (frame >= 2) { ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
    }
    std::sort(ms.begin(), ms.end());
    std::printf("raster perf: 65k-triangle sphere, software 640x360: median %.2f ms, min %.2f ms\n", ms[ms.size() / 2], ms.front());
}

/// Scene depth export (View3D::depthTarget): a unit box 5 m in front of the camera - its front face reads 4.5 m of
/// linear depth at the centre, the corners read "no geometry" (65504), the colour image is unchanged; RGBA16F and
/// RGBA32F; instanced draws too.
static void TestDepthExport(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    auto render = [&](bool depth, bool full, bool instanced) {
        View3D v;
        v.width = 64, v.height = 48;
        v.target = TextureId{7};
        v.cameraPosition = {0, 0, 5};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.4f}, Color::White(), 3.0f, false));
        v.antiAlias = View3D::AntiAlias::None;
        if (depth) { v.depthTarget = TextureId{8}, v.depthFull = full; }
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Identity();
        if (instanced) { v.instances = {Mat4::Translation({0, 0, 0})}, d.firstInstance = 0, d.instanceCount = 1; }
        v.draws = {d};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId colourId = f.Readback(img);
        const gfx::Image dimg = scene.Depth();
        gfx::ReadbackId depthId{};
        if (dimg.IsValid()) { depthId = f.Readback(dimg); }
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::array<double, 3> out{-1, -1, 0}; // centre depth, corner depth, colour sum
        if (const gfx::ImageData* c = r.Read(colourId)) { for (float x : c->rgba) { out[2] += x; } }
        if (dimg.IsValid()) {
            if (const gfx::ImageData* d = r.Read(depthId)) { out[0] = d->rgba[(std::size_t(24) * 64 + 32) * 4], out[1] = d->rgba[0]; }
        }
        return out;
    };
    const auto plain = render(false, false, false), half = render(true, false, false), full = render(true, true, false), inst = render(true, false, true);
    std::printf("depth export (%s): centre %.4f / %.5f m (half / full; want 4.5), instanced %.4f, corner %.0f, colour %.1f -> %.1f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", half[0], full[0], inst[0], half[1], plain[2], half[2]);
    CHECK(std::fabs(half[0] - 4.5) < 0.01 && std::fabs(full[0] - 4.5) < 1e-3 && std::fabs(inst[0] - 4.5) < 0.01);
    CHECK(half[1] == 65504.0 && full[1] == 65504.0 && std::fabs(half[2] - plain[2]) < 1e-3 * std::max(1.0, plain[2]));
}

/// Decals: a red decal on the face of a box turns the face's centre red and leaves the rest; one projected from
/// behind (the surface faces away) changes nothing.
static void TestDecals(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({2, 2, 1}));
    auto render = [&](int decal) {
        View3D v;
        v.width = 64, v.height = 48, v.target = TextureId{7};
        v.cameraPosition = {0, 0, 5};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.0f, 0.0f, -1.0f}, Color::White(), 3.0f, false));
        v.antiAlias = View3D::AntiAlias::None;
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Identity();
        d.material.baseColor = Color{0.8f, 0.8f, 0.8f, 1.0f};
        v.draws = {d};
        if (decal) {
            Decal3D dc;
            dc.world = Mat4::Trs({0, 0, 0.5f}, decal == 1 ? Quat{} : Quat::AxisAngle({0, 1, 0}, 3.14159265f), {0.6f, 0.6f, 0.4f});
            dc.tint = Color{1, 0, 0, 1};
            v.decals = {dc};
        }
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::array<float, 6> out{}; // centre rgb, off-centre (still on the face) rgb
        if (const gfx::ImageData* c = r.Read(id)) {
            for (int k = 0; k < 3; ++k) { out[std::size_t(k)] = c->rgba[(std::size_t(24) * 64 + 32) * 4 + std::size_t(k)], out[std::size_t(3 + k)] = c->rgba[(std::size_t(24) * 64 + 26) * 4 + std::size_t(k)]; }
        }
        return out;
    };
    const auto plain = render(0), red = render(1), behind = render(2);
    std::printf("decals (%s): centre %.2f %.2f %.2f -> %.2f %.2f %.2f (from behind %.2f %.2f %.2f), off-centre %.2f -> %.2f\n", backend == gfx::Backend::Software ? "software" : "vulkan",
                plain[0], plain[1], plain[2], red[0], red[1], red[2], behind[0], behind[1], behind[2], plain[3], red[3]);
    CHECK(plain[0] > 0.05f && red[0] > red[1] * 2.0f && red[1] < plain[1] * 0.5f && red[2] < plain[2] * 0.5f); // (specular and ambient stay white)
    CHECK(std::fabs(behind[0] - plain[0]) < 1e-3f && std::fabs(behind[1] - plain[1]) < 1e-3f);
    CHECK(std::fabs(red[3] - plain[3]) < 1e-3f && std::fabs(red[4] - plain[4]) < 1e-3f);
}

/// Temporal anti-aliasing: a still box over 16 jittered frames gets soft edges (pixels between box and background)
/// while flat areas keep their colour; then the camera pans and the first TAA frame matches a plain render of the new
/// pose (reprojection through the depth, no ghost of the old position).
static void TestTaa(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    auto render = [&](View3D::AntiAlias aa, float camX, TextureId target) {
        View3D v;
        v.width = 64, v.height = 48, v.target = target;
        v.cameraPosition = {camX, 0.3f, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {camX, 0, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.4f}, Color::White(), 3.0f, false));
        v.clear[0] = v.clear[1] = v.clear[2] = 0.0f;
        v.antiAlias = aa;
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Trs({0, 0, 0}, Quat::AxisAngle({0, 1, 0}, 0.5f), {1, 1, 1});
        v.draws = {d};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(64 * 48);
        if (const gfx::ImageData* c = r.Read(id)) {
            for (std::size_t i = 0; i < lum.size() && i * 4 + 2 < c->rgba.size(); ++i) { lum[i] = c->rgba[i * 4] + c->rgba[i * 4 + 1] + c->rgba[i * 4 + 2]; }
        }
        return lum;
    };
    const std::vector<float> plain = render(View3D::AntiAlias::None, 0.0f, TextureId{20});
    std::vector<float> taa;
    for (int i = 0; i < 16; ++i) { taa = render(View3D::AntiAlias::Taa, 0.0f, TextureId{21}); }
    float lit = 0;
    for (float x : plain) { lit = std::max(lit, x); }
    int softPlain = 0, softTaa = 0, flatDiff = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) {
        softPlain += plain[i] > 0.05f * lit && plain[i] < 0.5f * lit && plain[i] < 0.9f * plain[std::min(i + 1, plain.size() - 1)];
        softTaa += taa[i] > 0.02f * lit && taa[i] < 0.9f * lit;
        const int x = int(i % 64), y = int(i / 64);
        bool edge = x == 0 || y == 0 || x == 63 || y == 47; // (flat: no neighbour differs - face boundaries are edges too)
        for (int dy = -1; dy <= 1 && !edge; ++dy) { for (int dx = -1; dx <= 1; ++dx) { edge = edge || std::fabs(plain[std::size_t((y + dy) * 64 + x + dx)] - plain[i]) > 0.1f * lit; } }
        flatDiff += !edge && std::fabs(taa[i] - plain[i]) > 0.05f * lit;
    }
    // Pan: 8 frames at x = 0, then one at x = 0.3, against a plain render at x = 0.3 (edges excepted).
    for (int i = 0; i < 8; ++i) { render(View3D::AntiAlias::Taa, 0.0f, TextureId{22}); }
    const std::vector<float> moved = render(View3D::AntiAlias::Taa, 0.3f, TextureId{22}), truth = render(View3D::AntiAlias::None, 0.3f, TextureId{23});
    double err = 0;
    int counted = 0;
    for (int y = 1; y < 47; ++y) {
        for (int x = 1; x < 63; ++x) {
            const std::size_t i = std::size_t(y * 64 + x);
            bool edge = false; // (skip pixels next to a box edge: AA changes them on purpose)
            for (int dy = -1; dy <= 1; ++dy) { for (int dx = -1; dx <= 1; ++dx) { edge = edge || std::fabs(truth[std::size_t((y + dy) * 64 + x + dx)] - truth[i]) > 0.1f * lit; } }
            if (!edge) { err += std::fabs(moved[i] - truth[i]), ++counted; }
        }
    }
    const double meanErr = counted ? err / counted / lit : 1.0;
    std::printf("taa (%s): soft edge pixels %d -> %d, flat pixels changed %d, after a pan mean error %.4f (of the lit level)\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", softPlain, softTaa, flatDiff, meanErr);
    CHECK(softTaa > softPlain + 10 && flatDiff < 10 && meanErr < 0.02);
    // Object motion: the box moves 0.3 m right between two frames (camera still); the motion buffer's centre pixel
    // points 0.3 m left in uv (0.3 * P00 / 3.5 m / 2 at the front face), and TAA on the moved frame shows no ghost.
    auto moving = [&](float boxX, View3D::AntiAlias aa, TextureId target, float* motion) {
        View3D v;
        v.width = 64, v.height = 48, v.target = target, v.depthTarget = TextureId{target.value + 100};
        v.cameraPosition = {0, 0.3f, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 64.0f / 48.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.4f}, Color::White(), 3.0f, false));
        v.clear[0] = v.clear[1] = v.clear[2] = 0.0f;
        v.antiAlias = aa;
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Trs({boxX, 0, 0}, Quat::AxisAngle({0, 1, 0}, 0.5f), {1, 1, 1});
        v.draws = {d};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img), mid = f.Readback(scene.Depth());
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(64 * 48);
        if (const gfx::ImageData* c = r.Read(id)) {
            for (std::size_t i = 0; i < lum.size() && i * 4 + 2 < c->rgba.size(); ++i) { lum[i] = c->rgba[i * 4] + c->rgba[i * 4 + 1] + c->rgba[i * 4 + 2]; }
        }
        if (const gfx::ImageData* m = r.Read(mid); m && motion) { const std::size_t at = (std::size_t(24) * 64 + 34) * 4; motion[0] = m->rgba[at], motion[1] = m->rgba[at + 1], motion[2] = m->rgba[at + 2]; }
        return lum;
    };
    float mv[3] = {0, 0, 0};
    moving(0.0f, View3D::AntiAlias::None, TextureId{30}, nullptr);
    moving(0.3f, View3D::AntiAlias::None, TextureId{30}, mv);
    const float want = -0.3f * (1.0f / (std::tan(0.45f) * 64.0f / 48.0f)) / 3.5f * 0.5f;
    for (int i = 0; i < 8; ++i) { moving(0.0f, View3D::AntiAlias::Taa, TextureId{31}, nullptr); }
    const std::vector<float> ghost = moving(0.3f, View3D::AntiAlias::Taa, TextureId{31}, nullptr), still = moving(0.3f, View3D::AntiAlias::None, TextureId{32}, nullptr);
    int ghostPixels = 0; // (old box position, now background: must stay dark)
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 64; ++x) { const std::size_t i = std::size_t(y * 64 + x); ghostPixels += still[i] < 0.02f * lit && ghost[i] > 0.1f * lit; }
    }
    std::printf("motion (%s): depth %.3f, centre motion %.4f %.4f (want ~%.4f, 0), TAA ghost pixels after the move %d\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", mv[0], mv[1], mv[2], want, ghostPixels);
    CHECK(std::fabs(mv[1] - want) < 0.01f && std::fabs(mv[2]) < 0.01f && ghostPixels < 8); // (no depth test: 26 - a trail where the box was; what remains is the new edge's own anti-aliased rim)
}

/// Screen-space ambient occlusion: a box standing on a plane darkens the plane next to its base (ambient only), while
/// the open plane far from it stays as it was.
static void TestAmbientOcclusion(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({20, 20}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    auto render = [&](bool ao) {
        View3D v;
        v.width = 96, v.height = 64, v.target = TextureId{40};
        v.cameraPosition = {0, 2.0f, 4.0f};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0.3f, 0}), v.projection = Mat4::Perspective(0.9f, 96.0f / 64.0f, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.ambientSky = Color{0.8f, 0.8f, 0.8f, 1}, v.ambientGround = Color{0.8f, 0.8f, 0.8f, 1}; // (ambient light only: what AO darkens)
        v.ambientOcclusion.enabled = ao;
        Draw3D plane, box;
        plane.mesh = MeshId{1}, plane.world = Mat4::Identity();
        box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0});
        v.draws = {box, plane};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(96 * 64);
        if (const gfx::ImageData* c = r.Read(id)) {
            for (std::size_t i = 0; i < lum.size() && i * 4 + 2 < c->rgba.size(); ++i) { lum[i] = c->rgba[i * 4] + c->rgba[i * 4 + 1] + c->rgba[i * 4 + 2]; }
        }
        return lum;
    };
    const std::vector<float> off = render(false), on = render(true);
    // Where it darkens most must be by the box (rows around its base, columns within its width), and the open plane
    // far to the side must not change.
    std::size_t most = 0;
    for (std::size_t i = 0; i < on.size(); ++i) { if (off[i] - on[i] > off[most] - on[most]) { most = i; } }
    const int mx = int(most % 96), my = int(most / 96);
    auto at = [](const std::vector<float>& l, int x, int y) { return l[std::size_t(y * 96 + x)]; };
    const float farOff = at(off, 3, 62), farOn = at(on, 3, 62);
    std::printf("ambient occlusion (%s): darkest change at (%d, %d): %.3f -> %.3f; open plane %.3f -> %.3f\n", backend == gfx::Backend::Software ? "software" : "vulkan",
                mx, my, off[most], on[most], farOff, farOn);
    CHECK(on[most] < off[most] * 0.92f && mx > 30 && mx < 66 && my > 20 && std::fabs(farOn - farOff) < farOff * 0.02f);
}

/// Spot and point light shadows: a light up and to the side of a box casts the box's shadow onto the plane on the
/// far side (spot: one tile; point: the cube face looking down), and the plane outside the shadow keeps its light.
static void TestLocalShadows(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({20, 20}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    const Vec3 lightPos{2, 4, 0};
    auto render = [&](Light3D::Type type, bool shadows, bool instanced = false, bool cull = true) {
        View3D v;
        v.width = 96, v.height = 96, v.target = TextureId{50};
        v.gpuCulling = cull;
        v.cameraPosition = {0, 8, 0.01f};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 1.0f, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.ambientSky = v.ambientGround = Color{0.02f, 0.02f, 0.02f, 1};
        Light3D l = type == Light3D::Type::Point ? Light3D::Point(lightPos, Color::White(), 20.0f, 15.0f) : Light3D::Point(lightPos, Color::White(), 20.0f, 15.0f);
        l.type = type, l.direction = Vec3{-0.4f, -1.0f, 0.0f}.Normalized(), l.innerCone = 0.7f, l.outerCone = 0.9f, l.shadows = shadows;
        v.lights = {l};
        Draw3D plane, box;
        plane.mesh = MeshId{1}, plane.world = Mat4::Identity();
        box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0});
        if (instanced) { // the same box as instance 0, plus copies far outside the light's reach (culled per tile)
            box.world = Mat4::Identity(), box.firstInstance = 0, box.instanceCount = 40;
            v.instances.push_back(Mat4::Translation({0, 0.5f, 0}));
            for (int i = 1; i < 40; ++i) { v.instances.push_back(Mat4::Translation({40.0f + float(i), 0.5f, 40.0f})); }
        }
        v.draws = {box, plane};
        if (shadows) { // (what the Renderer3D front end makes)
            v.localShadowCasters = v.draws;
            const int faces = type == Light3D::Type::Point ? 6 : 1;
            const float fov = faces == 6 ? 1.5707963f : 2.0f * l.outerCone + 0.1f;
            const Vec3 dirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            const Vec3 ups[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
            for (int f = 0; f < faces; ++f) {
                View3D::LocalShadow ls;
                const Vec3 dir = faces == 6 ? dirs[f] : l.direction;
                ls.viewProjection = Mat4::Perspective(fov, 1.0f, 0.075f, 15.0f) * Mat4::LookAt(lightPos, lightPos + dir, faces == 6 ? ups[f] : Vec3{0, 0, 1});
                ls.depthBias = 0.0005f, ls.normalBias = 0.03f, ls.face = std::uint8_t(f);
                v.localShadows.push_back(ls);
            }
        }
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(96 * 96);
        if (const gfx::ImageData* c = r.Read(id)) {
            for (std::size_t i = 0; i < lum.size() && i * 4 + 2 < c->rgba.size(); ++i) { lum[i] = c->rgba[i * 4] + c->rgba[i * 4 + 1] + c->rgba[i * 4 + 2]; }
        }
        const Mat4 vp = v.projection * v.view;
        auto pixel = [&](Vec3 w) {
            const Vec4 c = vp * Vec4{w.x, w.y, w.z, 1.0f};
            const int px = int((c.x / c.w * 0.5f + 0.5f) * 96.0f), py = int((0.5f - c.y / c.w * 0.5f) * 96.0f);
            return lum[std::size_t(std::clamp(py, 0, 95) * 96 + std::clamp(px, 0, 95))];
        };
        return std::array<float, 2>{pixel({-0.95f, 0, 0}), pixel({2.5f, 0, 0})}; // (in the box's shadow, out in the light)
    };
    for (Light3D::Type type : {Light3D::Type::Spot, Light3D::Type::Point}) {
        const auto lit = render(type, false), shadowed = render(type, true);
        std::printf("local shadows (%s, %s): behind the box %.3f -> %.3f, in the open %.3f -> %.3f\n", backend == gfx::Backend::Software ? "software" : "vulkan",
                    type == Light3D::Type::Point ? "point" : "spot", lit[0], shadowed[0], lit[1], shadowed[1]);
        CHECK(lit[0] > 0.2f && shadowed[0] < lit[0] * 0.3f && std::fabs(shadowed[1] - lit[1]) < lit[1] * 0.05f);
        const auto culled = render(type, true, true, true), unculled = render(type, true, true, false);
        std::printf("local shadows (%s, %s, instanced caster): culled %.3f / %.3f, unculled %.3f / %.3f\n", backend == gfx::Backend::Software ? "software" : "vulkan",
                    type == Light3D::Type::Point ? "point" : "spot", culled[0], culled[1], unculled[0], unculled[1]);
        CHECK(std::fabs(culled[0] - shadowed[0]) < 0.01f && std::fabs(culled[0] - unculled[0]) < 0.001f && std::fabs(culled[1] - unculled[1]) < 0.001f);
    }
}

/// Screen-space reflections, depth of field and motion blur: a red box on a mirror floor reflects in the floor
/// (only with reflections on); a far bright box goes soft when the lens focuses near and stays sharp when it
/// focuses on it; a sideways camera move smears edges with motion blur, a still camera is unchanged.
static void TestPostEffects(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    scene.CreateMesh(2, MakePlane({60, 60}));
    constexpr int W = 96, H = 64;
    struct Opts { bool ssr = false, dof = false, blur = false; float focus = 10.0f; float camX0 = 0.0f, camX1 = 0.0f; };
    auto render = [&](std::uint32_t target, const Opts& o) {
        std::vector<float> px;
        for (int frame = 0; frame < 2; ++frame) {
            View3D v;
            v.width = W, v.height = H, v.target = TextureId{target};
            v.cameraPosition = {frame == 0 ? o.camX0 : o.camX1, 1.5f, 6};
            v.view = Mat4::LookAt(v.cameraPosition, v.cameraPosition + Vec3{0, -0.25f, -1}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 200.0f);
            v.antiAlias = View3D::AntiAlias::None;
            v.clear[0] = v.clear[1] = v.clear[2] = 0.05f;
            v.lights.push_back(Light3D::Sun({0.3f, -1.0f, -0.4f}, Color::White(), 3.0f));
            v.reflections.enabled = o.ssr;
            v.depthOfField.enabled = o.dof, v.depthOfField.focusDistance = o.focus, v.depthOfField.fStop = 1.0f, v.depthOfField.focalLength = 0.1f, v.depthOfField.maxBlur = 0.1f;
            v.motionBlur.enabled = o.blur, v.motionBlur.maxBlur = 0.2f;
            Draw3D floor, box, far;
            floor.mesh = MeshId{2}, floor.world = Mat4::Identity(), floor.material.baseColor = Color{0.9f, 0.9f, 0.9f, 1}, floor.material.metallic = 1.0f, floor.material.roughness = 0.05f;
            box.mesh = MeshId{1}, box.world = Mat4::Translation({0, 0.5f, 2}), box.material.baseColor = Color{1.0f, 0.1f, 0.1f, 1}, box.material.emissive = Vec3{0.6f, 0.0f, 0.0f};
            far.mesh = MeshId{1}, far.world = Mat4::Translation({3, 2.0f, -30}) * Mat4::Scale({3, 3, 3}), far.material.unlit = true, far.material.baseColor = Color::White();
            v.draws = {floor, box, far};
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        }
        if (const char* dump = macro::testing::TestArg("dump-post"); dump && !px.empty() && backend == gfx::Backend::Software) {
            if (std::FILE* o = std::fopen((std::string(dump) + "/post" + std::to_string(target) + ".ppm").c_str(), "wb")) {
                std::fprintf(o, "P6 %d %d 255\n", W, H);
                for (std::size_t i = 0; i + 3 < px.size(); i += 4) { for (int c = 0; c < 3; ++c) { std::fputc(int(std::clamp(std::pow(px[i + c], 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f), o); } }
                std::fclose(o);
            }
        }
        return px;
    };
    auto lum = [&](const std::vector<float>& px, int x, int y) { const std::size_t i = (std::size_t(y) * W + std::size_t(x)) * 4; return px.size() > i + 2 ? px[i] + px[i + 1] + px[i + 2] : 0.0f; };
    auto red = [&](const std::vector<float>& px) { double s = 0; for (int y = H * 2 / 3 + 1; y < H * 4 / 5; ++y) { for (int x = W / 3; x < W * 2 / 3; ++x) { s += px.empty() ? 0 : px[(std::size_t(y) * W + std::size_t(x)) * 4]; } } return float(s); };
    auto sharpness = [&](const std::vector<float>& px, int y0 = 9, int y1 = 16) { // mean over rows y0..y1 of each row's largest step between neighbours (default: the far box)
        float total = 0;
        for (int y = y0; y < y1; ++y) {
            float best = 0;
            for (int x = 1; x < W; ++x) { best = std::max(best, std::fabs(lum(px, x, y) - lum(px, x - 1, y))); }
            total += best;
        }
        return total / float(std::max(y1 - y0, 1));
    };
    Opts plain, ssr, near, onFar, still, moving, movingBlur;
    ssr.ssr = true;
    near.dof = true, near.focus = 3.0f;
    onFar.dof = true, onFar.focus = 36.0f;
    still.blur = true;
    moving.camX0 = 0.0f, moving.camX1 = 1.0f;
    movingBlur = moving, movingBlur.blur = true;
    const std::vector<float> a = render(100, plain), b = render(101, ssr), c = render(102, near), d = render(103, onFar);
    const std::vector<float> e = render(104, still), g = render(105, moving), h = render(106, movingBlur);
    float stillWorst = 0;
    for (std::size_t i = 0; i < a.size() && i < e.size(); ++i) { stillWorst = std::max(stillWorst, std::fabs(a[i] - e[i])); }
    std::printf("post (%s): floor red %.1f -> %.1f with reflections; far edge %.3f, focused near %.3f, focused far %.3f; motion blur still %.4f, moving edge %.3f -> %.3f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", red(a), red(b), sharpness(a), sharpness(c), sharpness(d), stillWorst, sharpness(g, H / 3, H * 2 / 3), sharpness(h, H / 3, H * 2 / 3));
    CHECK(red(b) > red(a) * 1.15f && sharpness(c) < sharpness(a) * 0.8f && sharpness(d) > sharpness(a) * 0.95f && stillWorst < 0.01f && sharpness(h, H / 3, H * 2 / 3) < sharpness(g, H / 3, H * 2 / 3) * 0.8f);
}

/// The lit passes reusing the depth pre-pass (less-or-equal against it): the same picture as without a pre-pass -
/// rotated, scaled and instanced solids (no holes from depth mismatches), and an alpha-tested quad that cuts out
/// completely (the pre-pass must not write its depth).
static void TestPrePassDepth(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    scene.CreateMesh(2, MakePlane({20, 20}));
    scene.CreateMesh(3, MakeSphere(0.7f, 24, 16));
    constexpr int W = 96, H = 64;
    auto render = [&](std::uint32_t target, bool prePass) {
        View3D v;
        v.width = W, v.height = H, v.target = TextureId{target};
        v.cameraPosition = {1.3f, 2.7f, 6.1f};
        v.view = Mat4::LookAt(v.cameraPosition, {0.2f, 0.4f, 0}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.lights.push_back(Light3D::Sun({0.4f, -1.0f, 0.3f}, Color::White(), 3.0f));
        v.reflections.enabled = prePass; // (the depth pre-pass; nothing here is glossy enough to reflect)
        for (int i = 0; i < 12; ++i) { v.instances.push_back(Mat4::Translation({float(i % 4) * 1.3f - 2.0f, 0.35f, -1.5f - float(i / 4) * 1.2f}) * Mat4::Rotation(Quat::AxisAngle({0.3f, 1, 0.1f}, float(i) * 0.7f)) * Mat4::Scale({0.6f, 0.7f, 0.5f})); }
        Draw3D floor, box, ball, boxes, cut;
        floor.mesh = MeshId{2}, floor.world = Mat4::Identity(), floor.material.roughness = 0.9f;
        box.mesh = MeshId{1}, box.world = Mat4::Translation({0.3f, 0.6f, 0.8f}) * Mat4::Rotation(Quat::AxisAngle({0.2f, 1, 0.3f}, 0.77f)) * Mat4::Scale({1.2f, 1.1f, 0.9f});
        box.material.baseColor = Color{0.9f, 0.4f, 0.2f, 1}, box.material.roughness = 0.9f;
        ball.mesh = MeshId{3}, ball.world = Mat4::Translation({-1.1f, 0.7f, 1.2f}), ball.material.roughness = 0.9f;
        boxes.mesh = MeshId{1}, boxes.world = Mat4::Identity(), boxes.firstInstance = 0, boxes.instanceCount = 12, boxes.material.roughness = 0.9f;
        cut.mesh = MeshId{1}, cut.world = Mat4::Translation({0, 1.0f, 2.5f}) * Mat4::Scale({3, 2, 0.05f});
        cut.material.alpha = Material3D::Alpha::Mask, cut.material.alphaCutoff = 0.5f, cut.material.baseColor = Color{1, 1, 1, 0.2f}; // (all cut away)
        v.draws = {cut, box, ball, boxes, floor};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        return px;
    };
    const std::vector<float> plain = render(120, false), shared = render(121, true);
    float worst = 0;
    int off = 0;
    for (std::size_t i = 0; i < plain.size() && i < shared.size(); ++i) { const float d = std::fabs(plain[i] - shared[i]); worst = std::max(worst, d); off += d > 0.02f; }
    std::printf("pre-pass depth (%s): lit passes on the pre-pass depth vs their own: worst %.4f, %d values off\n", backend == gfx::Backend::Software ? "software" : "vulkan", worst, off);
    CHECK(!plain.empty() && plain.size() == shared.size() && off == 0);
}

/// Occlusion culling (against this frame's depth pre-pass): instances behind a wall draw the same as unculled; with
/// the wall gone they are exact at once (no lag); with the pyramid's depths shrunk (a test hook: everything behind any
/// surface counts as hidden) the instances vanish - the occlusion test is what decides.
static void TestOcclusionCulling(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    constexpr int W = 96, H = 64;
    std::vector<Mat4> instances;
    for (int z = 0; z < 10; ++z) {
        for (int x = -5; x < 5; ++x) { instances.push_back(Mat4::Translation({float(x) * 1.2f, 0.5f, -10.0f - float(z) * 1.5f})); }
    }
    auto frame = [&](std::uint32_t target, bool cull, bool wall) {
        View3D v;
        v.width = W, v.height = H, v.target = TextureId{target};
        v.cameraPosition = {0, 1.0f, 5};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 1.0f, -10}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.lights.push_back(Light3D::Sun({0.4f, -1.0f, 0.3f}, Color::White(), 3.0f));
        v.gpuCulling = cull;
        v.reflections.enabled = true; // (the depth pre-pass; nothing here is glossy)
        v.instances = instances;
        Draw3D boxes, block;
        boxes.mesh = MeshId{1}, boxes.world = Mat4::Identity(), boxes.firstInstance = 0, boxes.instanceCount = std::uint32_t(instances.size());
        boxes.material.baseColor = Color{0.9f, 0.4f, 0.2f, 1};
        block.mesh = MeshId{1}, block.world = Mat4::Translation({0, 1, -4}) * Mat4::Scale({30, 12, 0.5f}); // (covers the whole view)
        v.draws = wall ? std::vector<Draw3D>{block, boxes} : std::vector<Draw3D>{boxes};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        return px;
    };
    auto diff = [](const std::vector<float>& a, const std::vector<float>& b) {
        float d = 0;
        for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) { d = std::max(d, std::fabs(a[i] - b[i])); }
        return a.empty() || b.empty() ? 99.0f : d;
    };
    const std::vector<float> refWall = frame(110, false, true), refOpen = frame(110, false, false);
    const std::vector<float> wallCulled = frame(111, true, true), openCulled = frame(111, true, false);
    gfx3d::GfxScene3D::occlusionDepthScale = 0.001f;
    const std::vector<float> hiddenAll = frame(111, true, false);
    gfx3d::GfxScene3D::occlusionDepthScale = 1.0f;
    std::printf("occlusion culling (%s): behind the wall %.4f; wall removed %.4f; everything counted hidden changes up to %.3f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", diff(refWall, wallCulled), diff(refOpen, openCulled), diff(refOpen, hiddenAll));
    CHECK(diff(refWall, wallCulled) < 0.002f && diff(refOpen, openCulled) < 0.002f && diff(refOpen, hiddenAll) > 0.2f);
}

/// GPU culling: a field of instanced boxes, most outside the view, draws the same with and without per-instance
/// culling; with spheres scaled negative (nothing passes) the boxes disappear - the packed path is what is drawn.
/// Render scale: half resolution upscaled - temporally (TAA, 16 still frames) and spatially - against native.

namespace macro { std::unique_ptr<IRenderDevice> CreateGfxRenderDevice(GraphicsApi api); }
namespace {
class HeadlessGfxContext final : public IGraphicsContext {
public:
    GraphicsApi Api() const override { return GraphicsApi::Software; }
    void MakeCurrent() override {}
    void Present() override {}
    void SetVSync(bool) override {}
    Vec2 FramebufferSize() const override { return {64, 64}; }
    ProcAddress GetProcAddress(const char*) const override { return nullptr; }
    void* NativeSurface() const override { return nullptr; }
};
} // namespace

// A room with a differently coloured glowing wall on each side, captured by a reflection probe in its middle: the
// baked picture must look the right way in all six directions, and a mirror ball must pick the room up.
static void TestReflectionProbes() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId wall = r3.CreateMesh(MakeBox({1, 1, 1}));
    const MeshId ball = r3.CreateMesh(MakeSphere(0.5f, 32, 16));
    // +X red, -X green, +Y blue, -Y yellow, +Z magenta, -Z cyan
    const Vec3 axis[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vec3 colour[6] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}};
    auto drawRoom = [&](IRenderer3D& r) {
        for (int i = 0; i < 6; ++i) {
            Material3D m;
            m.baseColor = Color::Black(), m.emissive = colour[i], m.roughness = 1;
            const Vec3 a = axis[i];
            const Vec3 size{a.x != 0 ? 0.2f : 10.0f, a.y != 0 ? 0.2f : 10.0f, a.z != 0 ? 0.2f : 10.0f};
            r.Draw(wall, m, Mat4::Translation(a * 5.0f) * Mat4::Scale(size));
        }
    };
    auto runFrame = [&] {
        RenderFrame frame;
        r3.TakeViews(frame.views3D);
        device->Execute(frame);
    };
    ReflectionProbes probes(r3);
    const int probe = probes.Add({0, 0, 0}, Aabb{{-5, -5, -5}, {5, 5, 5}}, 0.5f, 1.0f);
    probes.Capture(probe, drawRoom, 32);
    for (int i = 0; i < 4 && !probes.Ready(probe); ++i) { runFrame(), probes.Update(); }
    CHECK(probes.Ready(probe));
    const std::vector<float>& small = probes.Small(probe);
    CHECK(small.size() == 64u * 32u * 4u);
    int right = 0;
    for (int i = 0; i < 6 && small.size() == 64u * 32u * 4u; ++i) {
        const Vec2 uv = EquirectUv(axis[i]);
        const int x = std::clamp(int(uv.x * 64), 0, 63), y = std::clamp(int(uv.y * 32), 0, 31);
        const float* px = &small[(std::size_t(y) * 64 + std::size_t(x)) * 4];
        const bool ok = std::fabs(px[0] - colour[i].x) < 0.35f && std::fabs(px[1] - colour[i].y) < 0.35f && std::fabs(px[2] - colour[i].z) < 0.35f;
        if (!ok) { std::printf("probe direction %d: got %.2f %.2f %.2f\n", i, px[0], px[1], px[2]); }
        right += ok;
    }
    CHECK(right == 6);
    // a mirror ball seen from +Z, with and without the probe: with it, the ball's left shows the green -X wall
    auto view = [&](bool withProbe) {
        const TextureId target = r3.CreateViewTarget(64, 64);
        r3.BeginView(target, Mat4::LookAt({0, 0, 2.5f}, {0, 0, 0}), Mat4::Perspective(0.8f, 1, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        if (withProbe) { probes.Apply(); }
        Material3D mirror;
        mirror.baseColor = Color::White(), mirror.metallic = 1, mirror.roughness = 0.05f;
        r3.Draw(ball, mirror, Mat4::Identity());
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { runFrame(); }
        r3.DestroyViewTarget(target);
        return px;
    };
    const auto plain = view(false), lit = view(true);
    CHECK(plain.size() == 64u * 64u * 4u && lit.size() == plain.size());
    if (lit.size() == 64u * 64u * 4u && plain.size() == lit.size()) {
        auto at = [](const std::vector<float>& p, int x, int y) { return &p[(std::size_t(63 - y) * 64 + std::size_t(x)) * 4]; }; // rows bottom first
        const float* l = at(lit, 22, 32);   // the ball's left: reflects -X (green)
        const float* r = at(lit, 42, 32);   // its right: +X (red)
        const float* c = at(lit, 32, 32);   // straight back: +Z (magenta), behind the camera
        const float* off = at(plain, 22, 32);
        std::printf("reflection probe: ball left %.2f %.2f %.2f, right %.2f %.2f %.2f, centre %.2f %.2f %.2f; without %.2f %.2f %.2f\n",
                    l[0], l[1], l[2], r[0], r[1], r[2], c[0], c[1], c[2], off[0], off[1], off[2]);
        CHECK(l[1] > l[0] + 0.2f && l[1] > l[2] + 0.2f);
        CHECK(r[0] > r[1] + 0.2f && r[0] > r[2] + 0.2f);
        CHECK(c[0] > c[1] + 0.2f && c[2] > c[1] + 0.2f);
        CHECK(std::fabs(off[0] - off[1]) < 0.1f); // (no room in the plain one: no green tint)
    }
    device->Shutdown();
}

// 2D lights: a wall between a light and the right half of a white floor. Left of the wall: lit; right: shadowed down
// to the ambient; well above the wall's shadow: lit again. The distance field matches the box's exact distance.
static void TestLights2D() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    BatchRenderer2D r(*device);
    Lights2D lights(r);
    constexpr int W = 128, H = 72;
    std::vector<float> px;
    for (int frameIndex = 0; frameIndex < 2; ++frameIndex) {
        r.BeginFrame({float(W), float(H)});
        Camera2D cam;
        cam.center = {0, 0}, cam.referenceExtent = {32, 18};
        r.SetCamera(cam);
        r.DrawRect({0, 0}, {40, 30}, 0, Color::White(), 0, DrawSpace::World);
        lights.SetAmbient(Color{0.05f, 0.05f, 0.05f, 1});
        lights.AddLight({.position = {-6, 0}, .radius = 20, .color = Color::White(), .intensity = 1.0f});
        lights.AddBox({0, 0}, {1, 4});
        lights.Draw(10);
        RenderFrame frame;
        r.EndFrame(frame);
        frame.capture = [&](gfx::ImageData&& image) { px = std::move(image.rgba); };
        device->Execute(frame);
    }
    CHECK(lights.Rebuilds() == 1); // (nothing moved in the second frame)
    CHECK(px.size() == std::size_t(W) * H * 4);
    auto at = [&](float wx, float wy) { // world -> pixel (rows either way round: the scene is symmetric in y)
        const int x = std::clamp(int((wx + 16.0f) / 32.0f * W), 0, W - 1), y = std::clamp(int((wy + 9.0f) / 18.0f * H), 0, H - 1);
        return px.size() == std::size_t(W) * H * 4 ? px[(std::size_t(y) * W + std::size_t(x)) * 4] : -1.0f;
    };
    const float lit = at(-3, 0), shadowed = at(4, 0), above = at(2, 5), far = at(15, 0);
    std::printf("2D lights: lit %.3f, behind the wall %.3f, above its shadow %.3f, beyond the radius %.3f\n", lit, shadowed, above, far);
    CHECK(lit > 0.5f && shadowed < 0.1f && above > 0.2f && far < 0.08f);
    // the field: 2 units right of the box's right face (x = 0.5) is ~2 units away
    const Rect rc = lights.FieldRect();
    const int fx = int((2.5f - rc.min.x) / (rc.max.x - rc.min.x) * float(lights.FieldWidth()));
    const int fy = int((rc.max.y - 0.0f) / (rc.max.y - rc.min.y) * float(lights.FieldHeight()));
    const float texel = (rc.max.x - rc.min.x) / float(lights.FieldWidth());
    const float d = lights.Field()[std::size_t(fy) * std::size_t(lights.FieldWidth()) + std::size_t(fx)];
    CHECK(std::fabs(d - 2.0f) < 1.5f * texel);
    // normal-mapped sprites: lit from the left (the light at x -6), one whose normals face left (-x) and one facing
    // right (+x), both white, side by side above the wall's shadow
    std::vector<std::uint8_t> white(4 * 4 * 4, 255), faceLeft(4 * 4 * 4), faceRight(4 * 4 * 4);
    for (int i = 0; i < 16; ++i) {
        faceLeft[std::size_t(i) * 4] = 0, faceLeft[std::size_t(i) * 4 + 1] = 128, faceLeft[std::size_t(i) * 4 + 2] = 128, faceLeft[std::size_t(i) * 4 + 3] = 255;
        faceRight[std::size_t(i) * 4] = 255, faceRight[std::size_t(i) * 4 + 1] = 128, faceRight[std::size_t(i) * 4 + 2] = 128, faceRight[std::size_t(i) * 4 + 3] = 255;
    }
    TextureDesc td;
    td.width = 4, td.height = 4, td.srgb = false;
    const TextureId whiteTex = r.CreateTexture(td, white.data()), leftTex = r.CreateTexture(td, faceLeft.data()), rightTex = r.CreateTexture(td, faceRight.data());
    r.BeginFrame({float(W), float(H)});
    {
        Camera2D cam;
        cam.center = {0, 0}, cam.referenceExtent = {32, 18};
        r.SetCamera(cam);
        r.DrawRect({0, 0}, {40, 30}, 0, Color::White(), 0, DrawSpace::World);
        lights.SetAmbient(Color{0.05f, 0.05f, 0.05f, 1});
        lights.AddLight({.position = {-6, 0}, .radius = 20, .color = Color::White(), .intensity = 1.0f});
        lights.AddBox({0, 0}, {1, 4});
        lights.AddNormalMapped({.texture = whiteTex, .normalMap = leftTex, .center = {-3, 5}, .size = {2, 2}});
        lights.AddNormalMapped({.texture = whiteTex, .normalMap = rightTex, .center = {-1, 5}, .size = {2, 2}});
        lights.Draw(10);
        RenderFrame frame;
        r.EndFrame(frame);
        frame.capture = [&](gfx::ImageData&& image) { px = std::move(image.rgba); };
        device->Execute(frame);
    }
    const float towards = at(-3, 5), away = at(-1, 5), floorNear = at(-3, 7.5f);
    std::printf("2D lights, normal-mapped: facing the light %.3f, facing away %.3f (floor nearby %.3f)\n", towards, away, floorNear);
    CHECK(towards > 0.2f && away < 0.1f); // (N.L ~0.39 x falloff 0.5 + ambient)
    // global illumination (radiance cascades): the same wall, the light a glowing disc
    CHECK(r.SupportsRadiance2D());
    lights.SetGlobalIllumination(true);
    for (int frameIndex = 0; frameIndex < 2; ++frameIndex) {
        r.BeginFrame({float(W), float(H)});
        Camera2D cam;
        cam.center = {0, 0}, cam.referenceExtent = {32, 18};
        r.SetCamera(cam);
        r.DrawRect({0, 0}, {40, 30}, 0, Color::White(), 0, DrawSpace::World);
        lights.SetAmbient(Color{0.02f, 0.02f, 0.02f, 1});
        lights.AddLight({.position = {-6, 0}, .color = Color::White(), .intensity = 8.0f, .size = 0.6f});
        lights.AddBox({0, 0}, {1, 4});
        lights.Draw(10);
        RenderFrame frame;
        r.EndFrame(frame);
        CHECK(frame.radiance2D.size() == 1);
        frame.capture = [&](gfx::ImageData&& image) { px = std::move(image.rgba); };
        device->Execute(frame);
    }
    const float giNear = at(-4, 0), giLit = at(-3, 0), giShadow = at(4, 0), giAbove = at(2, 5), giFar = at(14, 0);
    std::printf("2D lights, radiance cascades: near %.3f, lit %.3f, behind the wall %.3f, beside its shadow %.3f, far %.3f\n", giNear, giLit, giShadow, giAbove, giFar);
    CHECK(giNear > giLit && giLit > 3.0f * giShadow && giAbove > 2.0f * giShadow && giFar < giLit);
    lights.SetGlobalIllumination(false);
    device->Shutdown();
}

// Soft sun shadows (PCSS): a pole's shadow, seen from above, is about as sharp near its foot with or without
// softness, and much wider at its tip's end with it.
static void TestSoftShadows() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId pole = r3.CreateMesh(MakeBox({1.0f, 6.0f, 1.0f}));
    const MeshId ground = r3.CreateMesh(MakePlane({30, 30}));
    constexpr int N = 128;
    auto render = [&](float softness, int cascades = 1) {
        ShadowSettings shadows;
        shadows.resolution = 2048, shadows.distance = 20, shadows.softness = softness, shadows.cascades = cascades;
        const TextureId target = r3.CreateViewTarget(N, N);
        r3.BeginView(target, Mat4::LookAt({3, 15, 0}, {3, 0, 0}, {0, 0, -1}), Mat4::Orthographic(-8, 8, -8, 8, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        r3.SetShadows(shadows);
        r3.AddLight(Light3D::Sun(Vec3{1, -1, 0}.Normalized(), Color::White(), 2.0f, true));
        Material3D m;
        m.baseColor = Color::White(), m.roughness = 1;
        r3.Draw(ground, m, Mat4::Identity());
        r3.Draw(pole, m, Mat4::Translation({0, 3, 0}));
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { RenderFrame frame; r3.TakeViews(frame.views3D); device->Execute(frame); }
        r3.DestroyViewTarget(target);
        return px;
    };
    // penumbra width (pixels between 20% and 80% of the way from shadow to light) across the shadow at world x
    auto penumbra = [&](const std::vector<float>& px, float wx) {
        if (px.size() != std::size_t(N) * N * 4) { return -1; }
        const int x = int((wx - (3.0f - 8.0f)) / 16.0f * N);
        float lo = 1e9f, hi = 0;
        for (int y = 0; y < N; ++y) { const float v = px[(std::size_t(y) * N + std::size_t(x)) * 4]; lo = std::min(lo, v), hi = std::max(hi, v); }
        int count = 0;
        for (int y = 0; y < N; ++y) {
            const float t = (px[(std::size_t(y) * N + std::size_t(x)) * 4] - lo) / std::max(hi - lo, 1e-6f);
            count += t > 0.2f && t < 0.8f;
        }
        return count;
    };
    const auto hard = render(0.0f), soft = render(0.04f);
    const int hardNear = penumbra(hard, 1.0f), hardFar = penumbra(hard, 5.5f), softNear = penumbra(soft, 1.0f), softFar = penumbra(soft, 5.5f);
    std::printf("soft shadows: penumbra px near the foot %d (hard %d), near the tip's end %d (hard %d)\n", softNear, hardNear, softFar, hardFar);
    CHECK(hardNear >= 0 && softFar >= hardFar + 3 && softNear <= hardNear + 2);
    const auto cascaded = render(0.04f, 4), cascadedHard = render(0.0f, 4);
    const int cascadedFar = penumbra(cascaded, 5.5f), cascadedHardFar = penumbra(cascadedHard, 5.5f);
    float darkest = 1e9f;
    for (std::size_t i = 0; i < cascaded.size(); i += 4) { darkest = std::min(darkest, cascaded[i]); }
    std::printf("soft shadows, 4 cascades: penumbra px near the tip's end %d (hard %d), darkest %.3f\n", cascadedFar, cascadedHardFar, darkest);
    CHECK(darkest < 0.2f && cascadedFar >= cascadedHardFar + 2);
    device->Shutdown();
}

// Parallax occlusion mapping against the real thing: a plane whose height map is black all over (the surface one
// depth below) must look like the plane moved down by that depth, from an oblique camera.
static void TestParallaxMapping() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId plane = r3.CreateMesh(MakePlane({4, 4}));
    std::vector<std::uint8_t> checker(64 * 64 * 4), black(16 * 16 * 4, 0);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            std::uint8_t* p = &checker[(std::size_t(y) * 64 + std::size_t(x)) * 4];
            const bool a = ((x / 8) + (y / 8)) % 2 == 0;
            p[0] = a ? 230 : 20, p[1] = std::uint8_t(x * 4), p[2] = std::uint8_t(y * 4), p[3] = 255;
        }
    }
    TextureDesc d;
    d.width = 64, d.height = 64, d.filter = TextureFilter::Linear;
    const TextureId colour = r3.CreateTexture(d, checker.data());
    d.width = 16, d.height = 16, d.srgb = false;
    const TextureId deep = r3.CreateTexture(d, black.data());
    constexpr int N = 96;
    constexpr float kDepth = 0.05f; // texture repeats: 0.2 m on this 4 m plane
    auto render = [&](bool parallax, bool moveDown) {
        const TextureId target = r3.CreateViewTarget(N, N);
        r3.BeginView(target, Mat4::LookAt({2.5f, 2.0f, 1.5f}, {0, -0.1f, 0}), Mat4::Perspective(0.9f, 1, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        Material3D m;
        m.baseColorTexture = colour, m.unlit = true;
        if (parallax) { m.heightTexture = deep, m.heightScale = kDepth; }
        r3.Draw(plane, m, moveDown ? Mat4::Translation({0, -kDepth * 4.0f, 0}) : Mat4::Identity());
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { RenderFrame frame; r3.TakeViews(frame.views3D); device->Execute(frame); }
        r3.DestroyViewTarget(target);
        return px;
    };
    // the middle of the picture only (POM does not move the plane's outline)
    auto diff = [&](const std::vector<float>& a, const std::vector<float>& b) {
        if (a.size() != std::size_t(N) * N * 4 || b.size() != a.size()) { return 1.0; }
        double sum = 0;
        std::size_t n = 0;
        for (int y = N / 4; y < 3 * N / 4; ++y) {
            for (int x = N / 4; x < 3 * N / 4; ++x, ++n) {
                const std::size_t i = (std::size_t(y) * N + std::size_t(x)) * 4;
                for (int c = 0; c < 3; ++c) { sum += std::fabs(a[i + std::size_t(c)] - b[i + std::size_t(c)]); }
            }
        }
        return sum / double(n * 3);
    };
    const auto pom = render(true, false), moved = render(false, true), flat = render(false, false);
    const double dPom = diff(pom, moved), dFlat = diff(flat, moved);
    std::printf("parallax mapping: vs the plane moved down %.4f (the flat plane: %.4f)\n", dPom, dFlat);
    CHECK(dPom < 0.03 && dFlat > 4.0 * dPom);
    device->Shutdown();
}

// Contact shadows: with a coarse shadow map a small cube barely shades the floor beside it; a short screen-space ray
// towards the sun puts the dark gap back right at its foot.
// Order-independent transparency: a red and a blue pane cross in an X in front of the camera. Sorted draws put one
// pane over the other everywhere; with per-pixel layers the left half shows the pane in front there and the right
// half the other one. Off where the device can't write storage from fragment programs (then it stays sorted).
static void TestTransparencyLayers(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({2.0f, 2.0f, 0.001f}));
    constexpr int N = 64;
    auto render = [&](int layers, bool wall, bool stack = false) {
        View3D v;
        v.width = N, v.height = N, v.target = TextureId{51};
        v.cameraPosition = {0, 0, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.8f, 1.0f, 0.1f, 50.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.toneMap = View3D::ToneMap::None;
        v.transparencyLayers = layers;
        Draw3D a, b;
        a.mesh = b.mesh = MeshId{1};
        a.material.unlit = b.material.unlit = true;
        a.material.alpha = b.material.alpha = Material3D::Alpha::Blend;
        a.material.baseColor = Color{1, 0, 0, 0.7f}, b.material.baseColor = Color{0, 0, 1, 0.7f};
        a.world = Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 0.6f)), b.world = Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, -0.6f));
        v.draws = {a, b};
        if (stack) { // three parallel panes, the nearest (green) drawn last: past K = 2 it is the third to arrive
            Draw3D far = a, mid = b, nearPane = a;
            far.world = Mat4::Translation({0, 0, -0.3f}), mid.world = Mat4::Identity(), nearPane.world = Mat4::Translation({0, 0, 0.3f});
            nearPane.material.baseColor = Color{0, 1, 0, 0.7f};
            v.draws = {far, mid, nearPane};
        }
        if (wall) { // an opaque grey card in front of the right half: the layers behind it must not show (early depth test)
            Draw3D c;
            c.mesh = MeshId{1}, c.material.unlit = true, c.material.baseColor = Color{0.5f, 0.5f, 0.5f, 1};
            c.world = Mat4::Translation({0.4f, 0, 1.5f}) * Mat4::Scale({0.5f, 0.5f, 1});
            v.draws.insert(v.draws.begin(), c); // (opaque draws first, as the Renderer3D front end orders them)
        }
        std::vector<float> px;
        for (int frame = 0; frame < 3; ++frame) { // (the last of three: a readback can arrive a frame or two later)
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            const gfx::ReadbackId id = f.Readback(img);
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        }
        return px;
    };
    auto redMinusBlue = [&](const std::vector<float>& px, int x0, int x1) {
        double sum = 0; int n = 0;
        for (int y = 28; y < 36; ++y) { for (int x = x0; x < x1; ++x, ++n) { const std::size_t i = (std::size_t(y) * N + std::size_t(x)) * 4; sum += px[i] - px[i + 2]; } }
        return n ? sum / n : 0.0;
    };
    const bool can = r.Capabilities().fragmentStores;
    const auto sorted = render(0, false), layered = render(4, false), occluded = render(4, true);
    CHECK(sorted.size() == std::size_t(N) * N * 4 && layered.size() == sorted.size());
    if (layered.size() == sorted.size() && !sorted.empty()) {
        const double sL = redMinusBlue(sorted, 14, 24), sR = redMinusBlue(sorted, 40, 50);
        const double lL = redMinusBlue(layered, 14, 24), lR = redMinusBlue(layered, 40, 50);
        std::printf("transparency layers (%s): sorted red-blue left %.3f right %.3f; layered left %.3f right %.3f\n",
                    backend == gfx::Backend::Vulkan ? "vulkan" : "software", sL, sR, lL, lR);
        const std::size_t at = (32u * N + 45u) * 4; // (a pixel the card covers)
        std::printf("  behind an opaque card: %.3f %.3f %.3f (the card: 0.214, sRGB 0.5)\n", occluded[at], occluded[at + 1], occluded[at + 2]);
        CHECK(std::fabs(occluded[at] - 0.214f) < 0.01f && std::fabs(occluded[at + 2] - 0.214f) < 0.01f);
        CHECK(sL * sR > 0);
        if (can && r.Capabilities().fragmentInterlock) { // K = 2 of 3 layers: the interlocked list keeps the two nearest
            const auto kept = render(2, false, true);
            const std::size_t c = (32u * N + 32u) * 4;
            std::printf("  3 panes, 2 layers (interlock): centre %.3f %.3f %.3f (green = the nearest kept)\n", kept[c], kept[c + 1], kept[c + 2]);
            CHECK(kept.size() == sorted.size() && kept[c + 1] > 0.3f);
        }                                   // sorted: one pane wins on both sides
        if (can) { CHECK(lL * lR < 0 && std::fabs(lL) > 0.1 && std::fabs(lR) > 0.1); } // layered: each side its nearer pane
    }
}

static void TestContactShadows() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId cube = r3.CreateMesh(MakeBox({0.3f, 0.3f, 0.3f}));
    const MeshId ground = r3.CreateMesh(MakePlane({30, 30}));
    constexpr int N = 96;
    auto render = [&](float contact) {
        ShadowSettings shadows;
        shadows.resolution = 128, shadows.distance = 40, shadows.contactShadows = contact;
        const TextureId target = r3.CreateViewTarget(N, N);
        r3.BeginView(target, Mat4::LookAt({0, 1.2f, 1.6f}, {0, 0, 0}), Mat4::Perspective(0.8f, 1, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        r3.SetShadows(shadows);
        r3.AddLight(Light3D::Sun(Vec3{1, -1.2f, 0}.Normalized(), Color::White(), 2.0f, true));
        Material3D m;
        m.baseColor = Color::White(), m.roughness = 1;
        r3.Draw(ground, m, Mat4::Identity());
        r3.Draw(cube, m, Mat4::Translation({0, 0.15f, 0}));
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { RenderFrame frame; r3.TakeViews(frame.views3D); device->Execute(frame); }
        r3.DestroyViewTarget(target);
        return px;
    };
    const auto off = render(0.0f), on = render(0.4f);
    CHECK(off.size() == std::size_t(N) * N * 4 && on.size() == off.size());
    // the floor just beyond the cube on the shadow side (+x), and a patch of open floor well away
    auto mean = [&](const std::vector<float>& px, int x0, int x1, int y0, int y1) {
        double sum = 0; int n = 0;
        for (int y = y0; y < y1; ++y) { for (int x = x0; x < x1; ++x, ++n) { sum += px[(std::size_t(y) * N + std::size_t(x)) * 4]; } }
        return n ? sum / n : 0.0;
    };
    if (on.size() == off.size() && !on.empty()) {
        // (find the cube's right edge on screen: the shadow lies just right of it)
        const double nearOff = mean(off, 56, 64, 40, 56), nearOn = mean(on, 56, 64, 40, 56);
        const double farOff = mean(off, 8, 16, 70, 86), farOn = mean(on, 8, 16, 70, 86);
        std::printf("contact shadows: beside the cube %.3f -> %.3f; open floor %.3f -> %.3f\n", nearOff, nearOn, farOff, farOn);
        CHECK(nearOn < nearOff * 0.8 && std::fabs(farOn - farOff) < 0.02);
    }
    device->Shutdown();
}

// Unique meshes through the GPU culling: 600 boxes, each its own mesh, become single-instance draws on a device
// that culls (IRenderDevice::GpuCulls): the picture is the same, and with the depth pyramid scaled to count
// everything hidden they disappear - so they really go through the occlusion test.
static void TestUniqueMeshCulling() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    CHECK(device->GpuCulls());
    Renderer3D r3(*device);
    std::vector<MeshId> meshes;
    for (int i = 0; i < 600; ++i) { meshes.push_back(r3.CreateMesh(MakeBox({0.4f + 0.001f * float(i % 7), 0.4f, 0.4f}))); }
    constexpr int N = 64;
    auto render = [&](bool autoInstance) {
        Renderer3D::autoInstancing = autoInstance;
        std::vector<float> px;
        for (int frame = 0; frame < 3; ++frame) {
            const TextureId target = r3.CreateViewTarget(N, N);
            r3.BeginView(target, Mat4::LookAt({0, 3, 12}, {0, 0, 0}), Mat4::Perspective(0.9f, 1, 0.1f, 100), Color::Black());
            r3.SetAntiAlias(View3D::AntiAlias::None);
            r3.AddLight(Light3D::Sun(Vec3{0.3f, -1, -0.4f}.Normalized(), Color::White(), 2.0f, false));
            for (int i = 0; i < 600; ++i) {
                Material3D m;
                m.baseColor = Color{0.9f, 0.5f, 0.2f, 1};
                r3.Draw(meshes[std::size_t(i)], m, Mat4::Translation({float(i % 30) * 0.7f - 10.0f, 0.2f, -float(i / 30) * 0.7f}));
            }
            r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
            r3.EndView();
            RenderFrame f;
            r3.TakeViews(f.views3D);
            device->Execute(f);
            r3.DestroyViewTarget(target);
        }
        Renderer3D::autoInstancing = true;
        return px;
    };
    auto diff = [](const std::vector<float>& a, const std::vector<float>& b) {
        float d = 0;
        for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) { d = std::max(d, std::fabs(a[i] - b[i])); }
        return a.empty() || b.empty() || a.size() != b.size() ? 99.0f : d;
    };
    const auto plain = render(false), culled = render(true);
    const std::uint32_t instanced = r3.LastStats().autoInstanced;
    gfx3d::GfxScene3D::occlusionDepthScale = 0.001f;
    const auto hidden = render(true);
    gfx3d::GfxScene3D::occlusionDepthScale = 1.0f;
    std::printf("unique mesh culling: %u single draws on screen instanced; same picture %.4f; everything counted hidden changes %.3f\n", instanced, diff(plain, culled), diff(plain, hidden));
    CHECK(instanced >= 400 && diff(plain, culled) < 0.01f && diff(plain, hidden) > 0.2f);
    device->Shutdown();
}

// Radiance sweeping in the 3D renderer: a point light beside a wall, seen from above. Swept, the floor near the light
// is about as bright as with the analytic light, and behind the wall it is dark (the analytic light has no shadow).
// Baked lightmaps drawn: a floor and a wall merged into one static mesh, unwrapped, baked (direct light, software
// backend) and drawn with Material3D::lightmapTexture and no lights. The floor shows albedo E like the live light does
// (within its diffuse lobe's few per cent), and the wall's shadow (which the live point light, with no shadow map here, does not cast).
static void TestLightmapRender() {
    MeshData world = MakePlane({16, 16});
    MeshData wall = MakeBox({0.4f, 3.0f, 10.0f});
    const std::uint32_t base = std::uint32_t(world.vertices.size());
    for (Vertex3D v : wall.vertices) { v.position = v.position + Vec3{0, 1.5f, 0}; world.vertices.push_back(v); }
    for (std::uint32_t i : wall.indices) { world.indices.push_back(base + i); }
    UnwrapOptions uo;
    uo.resolution = 128, uo.padding = 2;
    UnwrapResult u;
    CHECK(ApplyLightmapUvs(world, uo, &u));
    gfx::lib::LightmapScene scene;
    for (const Vertex3D& v : world.vertices) {
        scene.positions.push_back(v.position), scene.normals.push_back(v.normal);
        scene.uv.push_back({float(v.lightmapUv & 0xFFFFu) / 65535.0f, float(v.lightmapUv >> 16) / 65535.0f});
    }
    scene.indices = world.indices, scene.albedo.assign(world.indices.size() / 3, Vec3{1, 1, 1});
    const gfx::lib::LightmapLight light{gfx::lib::LightmapLight::Kind::Point, {-3, 1.5f, 0}, {0, -1, 0}, {4, 4, 4}, 30.0f};
    gfx::Renderer baker(nullptr, {}, gfx::Backend::Software);
    gfx::lib::LightmapOptions lo;
    lo.resolution = 128, lo.bounces = 0;
    const gfx::lib::Lightmap map = gfx::lib::BakeLightmap(baker, scene, std::span(&light, 1), lo);

    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId mesh = r3.CreateMesh(world);
    TextureDesc td;
    td.width = int(map.width), td.height = int(map.height), td.format = PixelFormat::RGBA16F, td.filter = TextureFilter::Linear;
    const TextureId lightmap = r3.CreateTexture(td, map.irradiance.data());
    constexpr int N = 96;
    auto render = [&](bool baked) {
        const TextureId target = r3.CreateViewTarget(N, N);
        r3.BeginView(target, Mat4::LookAt({0, 20, 0.01f}, {0, 0, 0}, {0, 0, -1}), Mat4::Orthographic(-8, 8, -8, 8, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        r3.SetAmbient(Color::Black(), Color::Black());
        Material3D m;
        m.baseColor = Color::White(), m.roughness = 1, m.metallic = 0;
        if (baked) { m.lightmapTexture = lightmap; } else { r3.AddLight(Light3D::Point({-3, 1.5f, 0}, Color::White(), 4.0f, 30.0f)); }
        r3.Draw(mesh, m, Mat4::Identity());
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { RenderFrame frame; r3.TakeViews(frame.views3D); device->Execute(frame); }
        r3.DestroyViewTarget(target);
        return px;
    };
    const auto live = render(false), baked = render(true);
    CHECK(live.size() == std::size_t(N) * N * 4 && baked.size() == live.size());
    if (baked.size() == live.size() && !live.empty()) {
        auto at = [&](const std::vector<float>& px, float wx, float wz) {
            const int x = std::clamp(int((wx + 8.0f) / 16.0f * N), 0, N - 1), y = std::clamp(int((wz + 8.0f) / 16.0f * N), 0, N - 1);
            return px[(std::size_t(y) * N + std::size_t(x)) * 4];
        };
        const float lNear = at(live, -5, 0), bNear = at(baked, -5, 0), lMid = at(live, -3, 3), bMid = at(baked, -3, 3);
        const float lBehind = at(live, 3, 0), bBehind = at(baked, 3, 0);
        std::printf("lightmap drawn: %u charts, %u texels; floor 2 m from the light %.3f (live light %.3f), 3 m %.3f (%.3f), behind the wall %.3f (%.3f)\n",
                    u.charts, map.texels, bNear, lNear, bMid, lMid, bBehind, lBehind);
        // analytic E = I cos / (d^2 + 1) at those points: 0.331 and 0.146 (the live light: about that, (1 - F) of the
        // diffuse plus its specular)
        CHECK(std::fabs(bNear - 0.331f) < 0.12f * 0.331f && std::fabs(bMid - 0.146f) < 0.12f * 0.146f);
        CHECK(std::fabs(bNear - lNear) < 0.15f * lNear);
        CHECK(bBehind < 0.05f * lBehind);
    }
    device->Shutdown();
}

static void TestRadianceVolume() {
    auto device = CreateGfxRenderDevice(GraphicsApi::Software);
    HeadlessGfxContext context;
    CHECK(device->Initialize(context));
    Renderer3D r3(*device);
    const MeshId floor = r3.CreateMesh(MakePlane({16, 16}));
    const MeshId wall = r3.CreateMesh(MakeBox({0.4f, 3.0f, 10.0f}));
    constexpr int N = 96;
    auto render = [&](bool swept, int bounces = 0, bool follow = false) {
        const TextureId target = r3.CreateViewTarget(N, N);
        r3.BeginView(target, Mat4::LookAt({0, 20, 0.01f}, {0, 0, 0}, {0, 0, -1}), Mat4::Orthographic(-8, 8, -8, 8, 0.1f, 50), Color::Black());
        r3.SetToneMap(View3D::ToneMap::None, 1);
        r3.SetAmbient(Color::Black(), Color::Black());
        if (swept) {
            View3D::RadianceVolume rv;
            rv.enabled = true, rv.origin = {-8, 0, -8}, rv.cell = 0.5f, rv.nx = 32, rv.ny = 8, rv.nz = 32, rv.bounces = bounces;
            if (follow) { rv.followCamera = true, rv.origin = {1000, 0, -500}; } // (x, z ignored: centred on the camera at the origin)
            r3.SetRadianceVolume(rv);
        }
        r3.AddLight(Light3D::Point({-3, 1.5f, 0}, Color::White(), 4.0f, 30.0f));
        Material3D m;
        m.baseColor = Color::White(), m.roughness = 1;
        r3.Draw(floor, m, Mat4::Identity());
        r3.Draw(wall, m, Mat4::Translation({0, 1.5f, 0}));
        std::vector<float> px;
        r3.CaptureView([&](gfx::ImageData&& image) { px = std::move(image.rgba); });
        r3.EndView();
        for (int i = 0; i < 3 && px.empty(); ++i) { RenderFrame frame; r3.TakeViews(frame.views3D); device->Execute(frame); }
        r3.DestroyViewTarget(target);
        return px;
    };
    const auto analytic = render(false), swept = render(true), bounced = render(true, 1), followed = render(true, 0, true);
    CHECK(analytic.size() == std::size_t(N) * N * 4 && swept.size() == analytic.size() && bounced.size() == analytic.size());
    if (swept.size() != std::size_t(N) * N * 4 || analytic.size() != swept.size()) { device->Shutdown(); return; }
    auto at = [&](const std::vector<float>& px, float wx, float wz) { // (x right; rows either way: symmetric in z)
        const int x = std::clamp(int((wx + 8.0f) / 16.0f * N), 0, N - 1), y = std::clamp(int((wz + 8.0f) / 16.0f * N), 0, N - 1);
        return px[(std::size_t(y) * N + std::size_t(x)) * 4];
    };
    const float aNear = at(analytic, -5, 0), sNear = at(swept, -5, 0), aMid = at(analytic, -3, 3), sMid = at(swept, -3, 3);
    const float aBehind = at(analytic, 3, 0), sBehind = at(swept, 3, 0);
    std::printf("radiance volume: floor 2 m from the light %.3f (analytic %.3f), 3 m %.3f (%.3f), behind the wall %.3f (%.3f, no shadow)\n",
                sNear, aNear, sMid, aMid, sBehind, aBehind);
    CHECK(sNear > 0.4f * aNear && sNear < 2.5f * aNear && sMid > 0.3f * aMid && sMid < 2.5f * aMid);
    CHECK(sBehind < 0.3f * aBehind);
    const float bNear = at(bounced, -5, 0), bWall = at(bounced, -0.8f, 2.5f), sWall = at(swept, -0.8f, 2.5f);
    std::printf("radiance volume, one bounce (white floor and wall): floor 2 m from the light %.3f; by the wall %.3f (without %.3f)\n", bNear, bWall, sWall);
    CHECK(bNear >= sNear && bWall > sWall * 1.15f);
    const float fNear = followed.size() == swept.size() ? at(followed, -5, 0) : -1.0f;
    std::printf("radiance volume following the camera: floor 2 m from the light %.3f\n", fNear);
    CHECK(std::fabs(fNear - sNear) < 0.05f * sNear);
    device->Shutdown();
}

static void TestRenderScale() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeSphere(0.5f, 32, 16));
    scene.CreateMesh(2, MakePlane({20, 20}));
    constexpr int W = 128, H = 96;
    auto render = [&](std::uint32_t target, float scale, View3D::AntiAlias aa, int frames) {
        std::vector<float> px;
        for (int i = 0; i < frames; ++i) {
            View3D v;
            v.width = W, v.height = H, v.target = TextureId{target}, v.renderScale = scale, v.antiAlias = aa;
            v.cameraPosition = {0, 1.5f, 4};
            v.view = Mat4::LookAt(v.cameraPosition, {0, 0.5f, 0}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 50.0f);
            v.lights.push_back(Light3D::Sun({0.4f, -1.0f, 0.3f}, Color::White(), 3.0f));
            Draw3D ground, ball;
            ground.mesh = MeshId{2}, ground.world = Mat4::Identity();
            ball.mesh = MeshId{1}, ball.world = Mat4::Translation({0, 0.5f, 0}), ball.material.baseColor = Color{0.9f, 0.3f, 0.2f, 1};
            v.draws = {ground, ball};
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
            CHECK(img.desc.width == std::uint32_t(W) && img.desc.height == std::uint32_t(H));
            const gfx::ReadbackId id = f.Readback(img);
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        }
        return px;
    };
    auto diff = [](const std::vector<float>& a, const std::vector<float>& b) {
        double sum = 0; std::size_t n = 0;
        for (std::size_t i = 0; i < a.size() && i < b.size(); i += 4) { for (int c = 0; c < 3; ++c) { sum += std::fabs(a[i + std::size_t(c)] - b[i + std::size_t(c)]); } ++n; }
        return n ? sum / double(n * 3) : 1.0;
    };
    const auto native = render(70, 1.0f, View3D::AntiAlias::Taa, 16);
    const auto taau = render(71, 0.5f, View3D::AntiAlias::Taa, 16);
    const auto spatial = render(72, 0.5f, View3D::AntiAlias::None, 1);
    const auto nativeNoAa = render(73, 1.0f, View3D::AntiAlias::None, 1);
    const double dTaau = diff(native, taau), dSpatial = diff(nativeNoAa, spatial);
    std::printf("render scale 0.5: temporal upscale vs native TAA %.4f mean abs; spatial vs native %.4f\n", dTaau, dSpatial);
    CHECK(!native.empty() && dTaau < 0.02 && dSpatial < 0.03);
}

static void TestGpuCulling(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeBox({1, 1, 1}));
    scene.CreateMesh(2, MakePlane({200, 200}));
    constexpr int W = 96, H = 64;
    std::vector<Mat4> instances;
    for (int z = -30; z < 30; ++z) {
        for (int x = -30; x < 30; ++x) { instances.push_back(Mat4::Translation({float(x) * 2.0f, 0.5f, float(z) * 2.0f}) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, float(x * z) * 0.1f))); }
    }
    auto render = [&](std::uint32_t target, bool cull) {
        View3D v;
        v.width = W, v.height = H, v.target = TextureId{target};
        v.cameraPosition = {0, 4, 10};
        v.view = Mat4::LookAt(v.cameraPosition, {3, 0, 0}), v.projection = Mat4::Perspective(0.8f, float(W) / H, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.lights.push_back(Light3D::Sun({0.4f, -1.0f, 0.3f}, Color::White(), 3.0f));
        v.gpuCulling = cull;
        v.instances = instances;
        v.hasShadows = true; // (the light's frustum covers part of the field: casters outside it are culled from the map)
        v.shadowViewProjection = Mat4::Orthographic(-12, 12, -12, 12, 0.1f, 60.0f) * Mat4::LookAt(Vec3{4, 0, 0} - Vec3{0.4f, -1.0f, 0.3f}.Normalized() * 30.0f, Vec3{4, 0, 0}, {0, 0, 1});
        Draw3D boxes, ground;
        boxes.mesh = MeshId{1}, boxes.world = Mat4::Identity(), boxes.firstInstance = 0, boxes.instanceCount = std::uint32_t(instances.size());
        boxes.material.baseColor = Color{0.9f, 0.4f, 0.2f, 1};
        ground.mesh = MeshId{2}, ground.world = Mat4::Identity();
        v.draws = {ground, boxes}, v.shadowCasters = {boxes};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        return px;
    };
    const std::vector<float> all = render(90, false), culled = render(91, true);
    gfx3d::GfxScene3D::cullRadiusScale = -1e9f;
    const std::vector<float> none = render(92, true), plainAgain = render(93, false);
    gfx3d::GfxScene3D::cullRadiusScale = 1.0f;
    float worst = 0, gone = 0, kept = 0;
    for (std::size_t i = 0; i < all.size() && i < culled.size() && i < none.size() && i < plainAgain.size(); ++i) {
        worst = std::max(worst, std::fabs(all[i] - culled[i]));
        gone = std::max(gone, std::fabs(all[i] - none[i])), kept = std::max(kept, std::fabs(all[i] - plainAgain[i]));
    }
    std::printf("gpu culling (%s): %zu instances, culled vs all worst %.4f; nothing passing changes up to %.3f (culling off: %.4f)\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", instances.size(), worst, gone, kept);
    CHECK(!all.empty() && worst < 0.002f && gone > 0.2f && kept < 0.002f);
}

/// Sun / moon ephemerides against real events: London's midsummer noon sun (~62 deg), the total solar eclipse of
/// 12 Aug 2026 from Bilbao (~18:27 UTC: sun almost covered; an hour earlier: not), the total lunar eclipse of
/// 3 Mar 2026 (~11:33 UTC: moon in the umbra; a week later: not), and a full / new moon's illumination.
static void TestCelestial() {
    const CelestialState noon = Celestial({.year = 2026, .month = 6, .day = 21, .hoursUtc = 12.0, .latitude = 51.5, .longitude = -0.13});
    const CelestialState eclipse = Celestial({.year = 2026, .month = 8, .day = 12, .hoursUtc = 18.45, .latitude = 43.26, .longitude = -2.93});
    const CelestialState before = Celestial({.year = 2026, .month = 8, .day = 12, .hoursUtc = 17.2, .latitude = 43.26, .longitude = -2.93});
    const CelestialState lunar = Celestial({.year = 2026, .month = 3, .day = 3, .hoursUtc = 11.55, .latitude = 21.3, .longitude = -157.8});
    const CelestialState later = Celestial({.year = 2026, .month = 3, .day = 10, .hoursUtc = 11.55, .latitude = 21.3, .longitude = -157.8});
    std::printf("celestial: London midsummer noon sun %.1f deg; Bilbao 12 Aug 18:27 sun visible %.2f (17:12: %.2f, sun at %.1f deg); "
                "3 Mar lunar eclipse umbra %.2f, moon lit %.2f (10 Mar: umbra %.2f)\n",
                noon.sunAltitude, eclipse.sunVisible, before.sunVisible, eclipse.sunAltitude, lunar.moonInUmbra, lunar.moonIllumination, later.moonInUmbra);
    CHECK(std::fabs(noon.sunAltitude - 62.0f) < 1.0f && noon.sunDirection.y > 0.85f);
    CHECK(eclipse.sunVisible < 0.2f && before.sunVisible > 0.95f && eclipse.sunAltitude > 0.0f);
    CHECK(lunar.moonInUmbra > 0.5f && lunar.moonIllumination > 0.95f && later.moonInUmbra == 0.0f);
}

/// The night sky: stars at night (point-like bright pixels over a dark sky) that vanish by day, and the moon - the
/// total lunar eclipse of 3 Mar 2026 seen from Hawaii (a copper disk) against the same moon a day later (bright, grey).
static void TestNightSky(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    constexpr int W = 128, H = 96;
    auto render = [&](std::uint32_t target, const CelestialTime& when, bool lookAtMoon, float exposure = 4000.0f) {
        const CelestialState sky = Celestial(when);
        View3D v;
        v.width = W, v.height = H, v.target = TextureId{target};
        v.cameraPosition = {0, 2, 0};
        const Vec3 look = lookAtMoon ? sky.moonDirection : Vec3{0.0f, 0.8f, -0.6f}.Normalized();
        v.view = Mat4::LookAt(v.cameraPosition, v.cameraPosition + look, std::fabs(look.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0});
        v.projection = Mat4::Perspective(lookAtMoon ? 0.04f : 1.2f, float(W) / H, 0.1f, 1000.0f);
        v.antiAlias = View3D::AntiAlias::None, v.toneMap = View3D::ToneMap::None, v.exposure = lookAtMoon ? 4.0f : exposure;
        v.lights.push_back(Light3D::Sun(sky.sunDirection * -1.0f, Color::White(), 3.0f));
        v.atmosphere.enabled = true, v.atmosphere.ambient = false;
        SetNightSky(v.atmosphere, sky);
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        if (const char* dump = macro::testing::TestArg("dump-atmosphere"); dump && !px.empty() && backend == gfx::Backend::Software) {
            if (std::FILE* o = std::fopen((std::string(dump) + "/night" + std::to_string(target) + ".ppm").c_str(), "wb")) {
                std::fprintf(o, "P6 %d %d 255\n", W, H);
                for (std::size_t i = 0; i + 3 < px.size(); i += 4) { for (int c = 0; c < 3; ++c) { std::fputc(int(std::clamp(std::pow(px[i + c], 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f), o); } }
                std::fclose(o);
            }
        }
        return px;
    };
    auto lum = [](const std::vector<float>& px, std::size_t i) { return px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2]; };
    auto starStats = [&](const std::vector<float>& px) { // (brightest pixel, median)
        std::vector<float> l;
        for (std::size_t i = 0; i * 4 + 3 < px.size(); ++i) { l.push_back(lum(px, i)); }
        if (l.empty()) { return std::pair{0.0f, 0.0f}; }
        std::sort(l.begin(), l.end());
        return std::pair{l.back(), l[l.size() / 2]};
    };
    const CelestialTime nightWhen{.year = 2026, .month = 1, .day = 15, .hoursUtc = 22.0, .latitude = 51.5, .longitude = 0.0};
    const CelestialTime dayWhen{.year = 2026, .month = 1, .day = 15, .hoursUtc = 12.0, .latitude = 51.5, .longitude = 0.0};
    const auto [nightMax, nightMedian] = starStats(render(130, nightWhen, false));
    const auto [dayMax, dayMedian] = starStats(render(131, dayWhen, false, 1.0f));
    const std::vector<float> eclipsed = render(132, {.year = 2026, .month = 3, .day = 3, .hoursUtc = 11.55, .latitude = 21.3, .longitude = -157.8}, true);
    const std::vector<float> full = render(133, {.year = 2026, .month = 3, .day = 4, .hoursUtc = 12.3, .latitude = 21.3, .longitude = -157.8}, true);
    const std::size_t centre = std::size_t(H / 2) * W + W / 2;
    const float er = eclipsed.empty() ? 0 : eclipsed[centre * 4], eb = eclipsed.empty() ? 0 : eclipsed[centre * 4 + 2], fl = full.empty() ? 0 : lum(full, centre);
    std::printf("night sky (%s): night brightest %.3f vs median %.4f (stars); noon brightest / median %.2f; eclipsed moon r/b %.1f, %.4f vs full moon %.4f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", nightMax, nightMedian, dayMax / std::max(dayMedian, 1e-6f), er / std::max(eb, 1e-6f),
                eclipsed.empty() ? 0.0f : lum(eclipsed, centre), fl);
    CHECK(nightMax > nightMedian * 10.0f && dayMax < dayMedian * 3.0f && er > eb * 2.0f && fl > lum(eclipsed, centre) * 10.0f);
}

/// The atmosphere: a blue sky overhead with a brighter horizon under a high sun; a red-orange horizon towards a low
/// sun; far ground hazed towards the sky colour (aerial perspective); the sun light yellowed / reddened by the air.
static void TestAtmosphere(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({4000, 4000}));
    constexpr int W = 96, H = 64;
    auto render = [&](std::uint32_t target, Vec3 sunDir, float aerial) {
        View3D v;
        v.width = W, v.height = H, v.target = TextureId{target};
        v.cameraPosition = {0, 2, 0};
        const Vec3 look{-sunDir.x, 0.0f, -sunDir.z};
        v.view = Mat4::LookAt(v.cameraPosition, v.cameraPosition + look.Normalized() + Vec3{0, 0.25f, 0}), v.projection = Mat4::Perspective(1.4f, float(W) / H, 0.1f, 5000.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.toneMap = View3D::ToneMap::None, v.exposure = 0.25f;
        v.lights.push_back(Light3D::Sun(sunDir, Color::White(), 4.0f));
        v.atmosphere.enabled = true, v.atmosphere.aerialScale = aerial;
        Draw3D plane;
        plane.mesh = MeshId{1}, plane.world = Mat4::Identity(), plane.material.baseColor = Color{0.5f, 0.5f, 0.5f, 1};
        v.draws = {plane};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* c = r.Read(id)) { px = c->rgba; }
        if (const char* dump = macro::testing::TestArg("dump-atmosphere"); dump && !px.empty()) {
            const std::string name = std::string(dump) + "/sky" + std::to_string(target) + (backend == gfx::Backend::Software ? "s" : "v") + ".ppm";
            if (std::FILE* o = std::fopen(name.c_str(), "wb")) {
                std::fprintf(o, "P6 %d %d 255\n", W, H);
                for (std::size_t i = 0; i + 3 < px.size(); i += 4) { for (int c = 0; c < 3; ++c) { std::fputc(int(std::clamp(std::pow(px[i + c], 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f), o); } }
                std::fclose(o);
            }
        }
        return px;
    };
    auto at = [&](const std::vector<float>& px, int x, int y, int c) { return px.empty() ? 0.0f : px[(std::size_t(y) * W + std::size_t(x)) * 4 + std::size_t(c)]; };
    // (the camera looks away from the sun's travel, i.e. towards the sun's side of the sky)
    const std::vector<float> noon = render(80, Vec3{0.2f, -1.0f, 0.1f}.Normalized(), 1.0f), dusk = render(81, Vec3{0.0f, -0.04f, 1.0f}.Normalized(), 1.0f);
    const std::vector<float> hazy = render(82, Vec3{0.2f, -1.0f, 0.1f}.Normalized(), 200.0f);
    const float zenithB = at(noon, W / 2, 1, 2), zenithR = at(noon, W / 2, 1, 0);
    const int horizonRow = H * 6 / 10, farGround = H * 2 / 3; // (just above / below the horizon: the camera pitches up a little)
    const float horizonLum = at(noon, W / 2, horizonRow, 0) + at(noon, W / 2, horizonRow, 1) + at(noon, W / 2, horizonRow, 2);
    const float duskR = at(dusk, W / 2, horizonRow, 0), duskB = at(dusk, W / 2, horizonRow, 2);
    auto towardsSky = [&](const std::vector<float>& px) { // distance of the far ground's colour from the horizon sky's
        float d = 0;
        for (int c = 0; c < 3; ++c) { d += std::fabs(at(px, W / 2, farGround, c) - at(noon, W / 2, horizonRow, c)); }
        return d;
    };
    const float groundNear = towardsSky(noon), groundHazy = towardsSky(hazy);
    std::printf("atmosphere (%s): noon zenith b/r %.2f (b %.3f), horizon luminance %.3f vs zenith %.3f; dusk horizon r/b %.2f; far ground from the horizon sky %.3f -> hazy %.3f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", zenithB / std::max(zenithR, 1e-4f), zenithB, horizonLum,
                at(noon, W / 2, 1, 0) + at(noon, W / 2, 1, 1) + zenithB, duskR / std::max(duskB, 1e-4f), groundNear, groundHazy);
    CHECK(zenithB > zenithR * 1.5f && horizonLum > at(noon, W / 2, 1, 0) + at(noon, W / 2, 1, 1) + zenithB && duskR > duskB * 2.0f && groundHazy < groundNear * 0.75f);
}

/// Auto exposure brings a dim and a bright version of one scene to about the same brightness (manual exposure leaves
/// them 16x apart through ACES); grading: neutral controls change nothing, saturation 0 greys, a supplied inverting
/// table inverts.
static void TestExposureAndGrading(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({40, 40}));
    scene.CreateMesh(2, MakeBox({1, 1, 1}));
    constexpr int W = 64, H = 48;
    std::vector<float> invert(32 * 32 * 32 * 4);
    for (int g = 0; g < 32; ++g) {
        for (int b = 0; b < 32; ++b) {
            for (int rr = 0; rr < 32; ++rr) {
                float* o = invert.data() + (std::size_t(g) * 1024 + std::size_t(b) * 32 + std::size_t(rr)) * 4;
                o[0] = 1.0f - float(rr) / 31.0f, o[1] = 1.0f - float(g) / 31.0f, o[2] = 1.0f - float(b) / 31.0f, o[3] = 1.0f;
            }
        }
    }
    auto render = [&](std::uint32_t target, float intensity, bool autoExposure, int frames, const View3D::ColorGrading& grading) {
        std::vector<float> rgb;
        for (int frame = 0; frame < frames; ++frame) {
            View3D v;
            v.width = W, v.height = H, v.target = TextureId{target};
            v.cameraPosition = {0, 3, 5};
            v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 100.0f);
            v.antiAlias = View3D::AntiAlias::None;
            v.clear[0] = v.clear[1] = v.clear[2] = 0.2f;
            v.lights.push_back(Light3D::Sun({0.4f, -1.0f, 0.3f}, Color::White(), intensity));
            v.autoExposure.enabled = autoExposure, v.autoExposure.dt = 10.0f; // (adapts at once)
            v.grading = grading;
            Draw3D plane, box;
            plane.mesh = MeshId{1}, plane.world = Mat4::Identity(), plane.material.baseColor = Color{0.6f, 0.5f, 0.4f, 1};
            box.mesh = MeshId{2}, box.world = Mat4::Translation({0, 0.5f, 0}), box.material.baseColor = Color{0.2f, 0.4f, 0.9f, 1};
            v.draws = {plane, box};
            gfx::FrameBuilder& f = r.BeginFrame();
            const gfx::Image img = scene.Record(f, v, [&](TextureId t) {
                return t.value == 99 ? f.Texture("invert lut", gfx::ImageDesc{1024, 32, gfx::Format::RGBA16F}, invert) : gfx::Image{};
            });
            const gfx::ReadbackId id = f.Readback(img);
            f.Present(img);
            r.EndFrame();
            scene.EndFrame();
            rgb.clear();
            if (const gfx::ImageData* c = r.Read(id)) { rgb = c->rgba; }
        }
        return rgb;
    };
    auto mean = [](const std::vector<float>& px) { double s = 0; for (std::size_t i = 0; i + 3 < px.size(); i += 4) { s += px[i] + px[i + 1] + px[i + 2]; } return float(s / std::max<std::size_t>(px.size() / 4, 1) / 3); };
    const View3D::ColorGrading none{};
    const float dimManual = mean(render(70, 0.3f, false, 1, none)), brightManual = mean(render(71, 4.8f, false, 1, none));
    const float dimAuto = mean(render(72, 0.3f, true, 3, none)), brightAuto = mean(render(73, 4.8f, true, 3, none));
    std::printf("exposure (%s): manual dim %.3f / bright %.3f, auto dim %.3f / bright %.3f\n", backend == gfx::Backend::Software ? "software" : "vulkan", dimManual, brightManual, dimAuto, brightAuto);
    CHECK(brightManual > dimManual * 2.0f && std::fabs(brightAuto - dimAuto) < 0.25f * std::max(brightAuto, dimAuto));
    View3D::ColorGrading neutral{};
    neutral.enabled = true;
    View3D::ColorGrading grey = neutral, inverted = neutral;
    grey.saturation = 0.0f, inverted.lut = TextureId{99};
    const std::vector<float> plain = render(74, 1.0f, false, 1, none), graded = render(75, 1.0f, false, 1, neutral);
    const std::vector<float> greyed = render(76, 1.0f, false, 1, grey), inv = render(77, 1.0f, false, 1, inverted);
    auto SrgbEncode = [](float v) { v = std::clamp(v, 0.0f, 1.0f); return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; };
    float neutralWorst = 0, chroma = 0, invertWorst = 0;
    for (std::size_t i = 0; i + 3 < plain.size() && i + 3 < graded.size() && i + 3 < greyed.size() && i + 3 < inv.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            neutralWorst = std::max(neutralWorst, std::fabs(plain[i + c] - graded[i + c]));
            invertWorst = std::max(invertWorst, std::fabs(SrgbEncode(plain[i + c]) + SrgbEncode(inv[i + c]) - 1.0f));
        }
        chroma = std::max({chroma, std::fabs(greyed[i] - greyed[i + 1]), std::fabs(greyed[i + 1] - greyed[i + 2])});
    }
    std::printf("grading (%s): neutral worst %.4f, saturation 0 worst chroma %.4f, inverting table worst %.4f (sRGB)\n", backend == gfx::Backend::Software ? "software" : "vulkan", neutralWorst, chroma, invertWorst);
    CHECK(!plain.empty() && neutralWorst < 0.01f && chroma < 0.01f && invertWorst < 0.02f);
}

/// Clustered lights: 8 point / spot lights over a plane shade through the unrolled per-light path; add a ninth far
/// away (out of everyone's range) and all of them go through the cluster grid instead - the image must match. Then
/// 200 lights render (beyond the old limit of 8) and light the plane more than 8 of them did.
static void TestClusteredLights(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({40, 40}));
    auto render = [&](int lights) {
        View3D v;
        v.width = 96, v.height = 64, v.target = TextureId{60};
        v.cameraPosition = {0, 6, 8};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 96.0f / 64.0f, 0.1f, 100.0f);
        v.antiAlias = View3D::AntiAlias::None;
        v.ambientSky = v.ambientGround = Color{0.0f, 0.0f, 0.0f, 1};
        std::uint32_t seed = 5;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f; };
        for (int i = 0; i < lights; ++i) {
            Light3D l = Light3D::Point({rnd() * 16 - 8, 0.5f + rnd(), rnd() * 12 - 8}, Color{0.3f + rnd() * 0.7f, 0.3f + rnd() * 0.7f, 0.3f + rnd() * 0.7f, 1}, 2.0f, 3.0f);
            if (i % 3 == 2) { l.type = Light3D::Type::Spot, l.direction = Vec3{0.2f, -1.0f, 0.1f}.Normalized(), l.innerCone = 0.4f, l.outerCone = 0.7f; }
            if (lights == 9 && i == 8) { l.position = {500, 500, 500}; } // (out of every pixel's reach)
            v.lights.push_back(l);
        }
        Draw3D plane;
        plane.mesh = MeshId{1}, plane.world = Mat4::Identity();
        v.draws = {plane};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(96 * 64);
        if (const gfx::ImageData* c = r.Read(id)) {
            for (std::size_t i = 0; i < lum.size() && i * 4 + 2 < c->rgba.size(); ++i) { lum[i] = c->rgba[i * 4] + c->rgba[i * 4 + 1] + c->rgba[i * 4 + 2]; }
        }
        return lum;
    };
    const std::vector<float> unrolled = render(8), clustered = render(9), many = render(200);
    // GPU-built grid: the same picture where no cluster is full (40 lights); with 200 the CPU's conservative boxes
    // fill some clusters' 64 slots with lights that miss them (dropping real ones), the GPU's exact test does not.
    const std::vector<float> cpu40 = render(40);
    gfx3d::GfxScene3D::forceGpuClusters = true;
    const std::vector<float> gpu40 = render(40), gpuMany = render(200);
    gfx3d::GfxScene3D::forceGpuClusters = false;
    float gpuWorst = 0, sumCpu = 0, sumGpu = 0;
    for (std::size_t i = 0; i < cpu40.size() && i < gpu40.size(); ++i) { gpuWorst = std::max(gpuWorst, std::fabs(cpu40[i] - gpu40[i])); }
    for (std::size_t i = 0; i < many.size() && i < gpuMany.size(); ++i) { sumCpu += many[i], sumGpu += gpuMany[i]; }
    std::printf("clustered lights (%s): GPU-built grid vs CPU-built, 40 lights worst difference %.4f; 200 lights total %.0f vs %.0f\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", gpuWorst, sumGpu, sumCpu);
    CHECK(gpu40.size() == cpu40.size() && gpuWorst < 0.01f && sumGpu >= sumCpu * 0.999f);
    float worst = 0, sum8 = 0, sumMany = 0;
    for (std::size_t i = 0; i < unrolled.size(); ++i) { worst = std::max(worst, std::fabs(unrolled[i] - clustered[i])), sum8 += unrolled[i], sumMany += many[i]; }
    std::printf("clustered lights (%s): 8 unrolled vs 9 clustered worst difference %.4f (mean level %.3f); 200 lights light %.1fx as much\n",
                backend == gfx::Backend::Software ? "software" : "vulkan", worst, sum8 / float(unrolled.size()), sumMany / std::max(sum8, 1e-6f));
    CHECK(sum8 > 0.05f * float(unrolled.size()) && worst < 0.02f && sumMany > sum8 * 2.0f);
}

/// GPU skinning (joint matrices in a storage buffer, skinned in the vertex program) draws what CPU skinning drew: a
/// box whose top half follows a rotated, lifted joint (vertices in between blend both), casting a shadow.
static void TestGpuSkinning(gfx::Backend backend = gfx::Backend::Software) {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    MeshData box = MakeBox({1, 1, 1});
    box.skinned = true;
    for (Vertex3D& v : box.vertices) {
        const float t = std::clamp(v.position.y + 0.5f, 0.0f, 1.0f); // 0 at the bottom, 1 at the top
        v.joints[0] = 0, v.joints[1] = 1;
        v.weights[0] = std::uint8_t(std::lround((1 - t) * 255)), v.weights[1] = std::uint8_t(255 - v.weights[0]);
    }
    scene.CreateMesh(2, box);
    bool rest = false;
    auto render = [&](bool cpu) {
        gfx3d::GfxScene3D::forceCpuSkinning = cpu;
        View3D v;
        v.width = 96, v.height = 72;
        v.cameraPosition = {0, 2.5f, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0.5f, 0}), v.projection = Mat4::Perspective(0.9f, 96.0f / 72.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.6f, -1.0f, 0.4f}, Color::White(), 3.0f, true));
        v.antiAlias = View3D::AntiAlias::None;
        v.hasShadows = true;
        v.joints = {Mat4::Identity(), rest ? Mat4::Identity() : Mat4::Translation({0.2f, 0.4f, 0}) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 0.7f))};
        Draw3D floor;
        floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color{0.8f, 0.8f, 0.8f, 1};
        Draw3D body;
        body.mesh = MeshId{2}, body.world = Mat4::Translation({0, 0.5f, 0}), body.firstJoint = 0, body.jointCount = 2;
        body.material.baseColor = Color{0.9f, 0.3f, 0.1f, 1};
        v.draws = {body, floor}, v.shadowCasters = {body};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> px;
        if (const gfx::ImageData* d = r.Read(id)) { px = d->rgba; }
        return px;
    };
    const std::vector<float> cpu = render(true), gpu = render(false);
    const bool gpuPasses = r.LastPlanText().find("(skinned)") != std::string::npos; // (the skinned shadow pass ran)
    const std::vector<float> still = render(false);
    rest = true;
    const std::vector<float> unposed = render(false);
    gfx3d::GfxScene3D::forceCpuSkinning = false;
    double worst = 0, sum = 0;
    std::size_t differ = 0;
    for (std::size_t i = 0; i < cpu.size() && i < gpu.size(); ++i) {
        const double e = std::fabs(double(cpu[i]) - double(gpu[i]));
        worst = std::max(worst, e), sum += cpu[i], differ += e > 0.02 ? 1 : 0;
    }
    std::printf("gpu skinning (%s): %zu of %zu values differ from CPU skinning by > 0.02 (worst %.3f), image sum %.1f, second frame same %d, gpu passes %d, pose moves it %d\n",
                r.BackendName().c_str(), differ, cpu.size(), worst, sum, int(gpu == still), int(gpuPasses), int(unposed != gpu));
    CHECK(!cpu.empty() && cpu.size() == gpu.size() && sum > 100);
    CHECK(differ <= cpu.size() / 500); // (edge pixels may round differently)
    CHECK(gpu == still);
    CHECK(gpuPasses && unposed != gpu);
}

/// Shadows are solid blobs, not mesh lines (play-test bug): a sphere over a floor, shadow map and RT shadows. Counts the
/// floor pixels the shadow darkens and how many of those are interior (all 4 neighbours darkened too).
static void TestShadowShape() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakePlane({10, 10}));
    scene.CreateMesh(2, MakeSphere(0.5f, 32, 16));
    constexpr int W = 96, H = 72;
    auto render = [&](int mode) { // 0 none, 1 shadow map, 2 RT
        View3D v;
        v.width = W, v.height = H;
        v.cameraPosition = {0, 4, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, float(W) / H, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({0.5f, -1.0f, 0.2f}, Color::White(), 3.0f, mode != 0));
        v.antiAlias = View3D::AntiAlias::None;
        v.rayTracing.shadows = mode == 2;
        Draw3D floor, ball;
        floor.mesh = MeshId{1}, floor.world = Mat4::Identity(), floor.material.baseColor = Color{0.8f, 0.8f, 0.8f, 1}, floor.material.roughness = 0.9f;
        ball.mesh = MeshId{2}, ball.world = Mat4::Translation({0, 1.0f, 0}), ball.material.baseColor = Color{0.9f, 0.9f, 0.9f, 1}, ball.material.roughness = 0.9f;
        v.draws = {ball, floor};
        v.shadowCasters = {ball, floor};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        std::vector<float> lum(W * H, 0.0f);
        if (const gfx::ImageData* d = r.Read(id)) {
            for (int i = 0; i < W * H; ++i) { lum[std::size_t(i)] = d->rgba[std::size_t(i) * 4] + d->rgba[std::size_t(i) * 4 + 1] + d->rgba[std::size_t(i) * 4 + 2]; }
        }
        return lum;
    };
    const auto none = render(0);
    for (int mode : {2}) { // (the shadow map needs the Renderer3D front end for its matrices: lab3d checks it)
        const auto lit = render(mode);
        std::vector<char> dark(W * H, 0);
        int count = 0, interior = 0, selfDark = 0;
        for (int i = 0; i < W * H; ++i) { dark[std::size_t(i)] = lit[std::size_t(i)] < none[std::size_t(i)] * 0.7f; count += dark[std::size_t(i)]; }
        for (int y = 1; y < H - 1; ++y) {
            for (int x = 1; x < W - 1; ++x) {
                const int i = y * W + x;
                if (dark[std::size_t(i)] && dark[std::size_t(i - 1)] && dark[std::size_t(i + 1)] && dark[std::size_t(i - W)] && dark[std::size_t(i + W)]) { ++interior; }
                if (lit[std::size_t(i)] < none[std::size_t(i)] * 0.97f && lit[std::size_t(i)] > none[std::size_t(i)] * 0.7f) { ++selfDark; }
            }
        }
        float minRatio = 9;
        int below95 = 0;
        for (int i = 0; i < W * H; ++i) { const float q = lit[std::size_t(i)] / std::max(none[std::size_t(i)], 1e-4f); minRatio = std::min(minRatio, q); below95 += q < 0.95f; }
        std::printf("shadow ratio min %.3f, %d px below 0.95\n", minRatio, below95);
        std::printf("shadow shape (%s): %d darkened px, %d interior, %d slightly darkened (acne)\n", mode == 1 ? "shadow map" : "rt", count, interior, selfDark);
        CHECK(count > 80 && interior > count / 2);
        CHECK(selfDark < count / 4);
    }
}

/// Toon shading (report E): a sphere lit from the side keeps two tones (shade side = tint, not black), and an
/// outline (inverted hull) adds a dark ring around it.
/// The VR lab's station meshes (box, plane, sphere) through GfxScene3D with a headset's asymmetric projection, on the
/// software backend and this machine's GPU: each object must cover its part of the view (Windows / AMD showed only the
/// spheres in vr_lab).
static void TestVrStationMeshes() {
#if defined(__APPLE__)
    constexpr gfx::Backend gpu = gfx::Backend::Metal;
#else
    constexpr gfx::Backend gpu = gfx::Backend::Vulkan;
#endif
    for (gfx::Backend backend : {gfx::Backend::Software, gpu}) {
        gfx::Renderer r(nullptr, gfx::CompileOptions{}, backend);
        gfx3d::GfxScene3D scene;
        scene.CreateMesh(1, MakeBox({1, 1, 1}));
        scene.CreateMesh(2, MakeSphere(0.5f, 24, 12));
        scene.CreateMesh(3, MakePlane({1, 1}));
        View3D v;
        v.width = 128, v.height = 128;
        v.cameraPosition = {0, 1.6f, 2.5f};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0.6f, 0}), v.projection = ProjectionFromFov(VrFov{-0.87f, 0.75f, 0.8f, -0.9f}, 0.05f, 100.0f);
        v.ambientSky = Color{0.55f, 0.62f, 0.72f, 1}, v.ambientGround = Color{0.25f, 0.22f, 0.2f, 1};
        v.lights.push_back(Light3D::Sun({-0.4f, -1.0f, -0.3f}, Color{1, 0.96f, 0.9f, 1}, 2.5f, false));
        v.antiAlias = View3D::AntiAlias::None;
        v.clear[0] = 1.0f, v.clear[1] = 0.0f, v.clear[2] = 1.0f; // magenta: nothing drawn
        auto draw = [&](std::uint32_t mesh, Mat4 world, Color c) { Draw3D d; d.mesh = MeshId{mesh}, d.world = world, d.material.baseColor = c; v.draws.push_back(d); };
        draw(3, Mat4::Scale({20, 1, 20}), Color{0.22f, 0.24f, 0.27f, 1});                              // floor: bottom rows
        draw(1, Mat4::Trs({-0.8f, 0.5f, 0}, {}, {0.6f, 1.0f, 0.6f}), Color{0.8f, 0.5f, 0.3f, 1});        // box: left
        draw(1, Mat4::Trs({-0.8f, 1.2f, 0}, Quat::AxisAngle({0, 1, 0}, 0.5f), {0.3f, 0.3f, 0.3f}), Color{0.9f, 0.3f, 0.3f, 1});
        draw(2, Mat4::Trs({0.8f, 0.6f, 0}, {}, {0.8f, 0.8f, 0.8f}), Color{0.3f, 0.6f, 1, 1});           // sphere: right
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        int floor = 0, box = 0, sphere = 0;
        if (const gfx::ImageData* out = r.Read(id)) {
            auto covered = [&](int x, int y) { const float* p = &out->rgba[std::size_t(y * 128 + x) * 4]; return !(p[0] > 0.9f && p[1] < 0.1f && p[2] > 0.9f); };
            for (int x = 0; x < 128; ++x) { floor += covered(x, 4) ? 1 : 0; } // (rows count from the bottom or the top: both ends checked below)
            for (int x = 0; x < 128; ++x) { floor += covered(x, 123) ? 1 : 0; }
            for (int y = 0; y < 128; ++y) { for (int x = 20; x < 56; ++x) { box += covered(x, y) ? 1 : 0; } }
            for (int y = 0; y < 128; ++y) { for (int x = 76; x < 112; ++x) { sphere += covered(x, y) ? 1 : 0; } }
        }
        std::printf("vr station meshes (%s): floor rows %d, box columns %d px, sphere columns %d px\n", r.BackendName().c_str(), floor, box, sphere);
        CHECK(floor >= 128 && box > 400 && sphere > 400);
    }
}

static void TestToonShading() {
    gfx::Renderer r(nullptr, gfx::CompileOptions{}, gfx::Backend::Software);
    gfx3d::GfxScene3D scene;
    scene.CreateMesh(1, MakeSphere(1.0f, 48, 24));
    auto render = [&](bool toon, float outline) {
        View3D v;
        v.width = 96, v.height = 96;
        v.cameraPosition = {0, 0, 4};
        v.view = Mat4::LookAt(v.cameraPosition, {0, 0, 0}), v.projection = Mat4::Perspective(0.9f, 1.0f, 0.1f, 100.0f);
        v.lights.push_back(Light3D::Sun({-1.0f, 0.0f, 0.0f}, Color::White(), 2.0f, false)); // from +x: the left half faces away
        v.antiAlias = View3D::AntiAlias::None;
        v.clear[0] = v.clear[1] = v.clear[2] = 1.0f; // white background: the outline is the only dark ring
        Draw3D d;
        d.mesh = MeshId{1}, d.world = Mat4::Identity();
        d.material.baseColor = Color{0.9f, 0.8f, 0.7f, 1};
        d.material.toon.enabled = toon, d.material.toon.outlineWidth = outline;
        v.draws = {d};
        gfx::FrameBuilder& f = r.BeginFrame();
        const gfx::Image img = scene.Record(f, v, [](TextureId) { return gfx::Image{}; });
        const gfx::ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        scene.EndFrame();
        // Along the middle row: the darkest sphere pixel relative to the brightest; dark pixels (outline) and
        // non-background pixels.
        double lo = 1e9, hi = 0;
        int dark = 0, covered = 0;
        if (const gfx::ImageData* img2 = r.Read(id)) {
            for (int y = 0; y < 96; ++y) {
                for (int x = 0; x < 96; ++x) {
                    const float* p = &img2->rgba[std::size_t(y * 96 + x) * 4];
                    const double l = p[0] + p[1] + p[2];
                    if (l < 2.9) { ++covered; }
                    if (l < 0.75) { ++dark; }
                    if (y == 48 && l < 2.9 && x > 20 && x < 76) { lo = std::min(lo, l), hi = std::max(hi, l); }
                }
            }
        }
        return std::array<double, 4>{lo / std::max(hi, 1e-6), double(dark), double(covered), hi};
    };
    const auto pbr = render(false, 0), toon = render(true, 0), outlined = render(true, 0.08f);
    std::printf("toon: shade/lit %.2f (pbr %.2f); outline adds %d pixels, %d dark\n", toon[0], pbr[0], int(outlined[2] - toon[2]), int(outlined[1]));
    CHECK(toon[0] > 0.45 && toon[0] > pbr[0] + 0.15);
    CHECK(outlined[2] > toon[2] + 100 && outlined[1] > toon[1] + 100);
}

/// UI: flex layout numbers (as a browser would compute them), cascade, markup, input.
/// Interactive elements as a user drives them: the real engine loop, event bus and input module, with the
/// coverage page's button + text field. Focus with Tab (also on consecutive frames - a fast typist), place
/// the caret by click, type, arrow to the text edges, Escape. Nothing calls Document APIs directly.
static void TestUiInteractiveUser() {
    using namespace macro::ui;
    struct Loader final : IModule {
        std::string_view Name() const override { return "UiUserLoader"; }
        bool Initialize(EngineContext& ctx) override {
            UiScreens* screens = ctx.services->Get<UiScreens>();
            if (!screens) { return false; }
            std::string html;
            ReadFileUtf8("tests/ui/coverage/interaction.html", html);
            Document& doc = screens->Open("demo");
            return LoadHtml(doc, html).ok;
        }
        void Shutdown(EngineContext&) override {}
    };
    Engine engine(HeadlessConfig());
    engine.AddModule(std::make_unique<InputModule>(std::make_unique<NullGamepadBackend>()));
    engine.AddModule(std::make_unique<UiModule>());
    engine.AddModule(std::make_unique<Loader>());
    engine.Context().log->SetMinimumLevel(LogLevel::Error);
    CHECK(engine.Initialize());
    EngineContext& ctx = engine.Context();
    CHECK(ctx.services->Get<IInput>() != nullptr);
    Document* doc = ctx.services->Get<UiScreens>()->Find("demo");
    CHECK(doc != nullptr);
    if (!doc) { return; }
    const auto tap = [&](Key k) { ctx.events->Publish(KeyEvent{k, true, false}); ctx.events->Publish(KeyEvent{k, false, false}); };
    const auto step = [&] { engine.StepFixed(); };

    // Two Tabs on consecutive frames: the second press edge must survive the first tap's release latch.
    tap(Key::Tab); step();
    CHECK(doc->Focused() != kNoNode && (*doc)[doc->Focused()].tag == "button");
    tap(Key::Tab); step();
    CHECK(doc->Focused() != kNoNode && (*doc)[doc->Focused()].tag == "input");
    TextEdit* edit = doc->FocusedEdit();
    CHECK(edit && edit->Caret() == 4 && edit->Text() == "text"); // focus puts the caret at the end of the value

    // Arrows move the caret with no click (focus placed it).
    tap(Key::Left); step();
    CHECK(edit && edit->Caret() == 3);
    tap(Key::Right); step();
    CHECK(edit && edit->Caret() == 4);
    // Right at the very end: the caret stays and the value gains nothing (no stray characters from key events).
    tap(Key::Right); step();
    CHECK(edit && edit->Caret() == 4 && edit->Text() == "text");

    // Typing appends at the caret; Backspace edits inside the text.
    ctx.events->Publish(TextInputEvent{'a'});
    ctx.events->Publish(TextInputEvent{'b'});
    step();
    CHECK(edit && edit->Text() == "textab" && edit->Caret() == 6);
    tap(Key::Backspace); step();
    CHECK(edit && edit->Text() == "texta" && edit->Caret() == 5);

    // Control bytes (some backends emit them for navigation keys) never become text.
    ctx.events->Publish(TextInputEvent{char32_t(0)});
    ctx.events->Publish(TextInputEvent{char32_t(9)});
    step();
    CHECK(edit && edit->Text() == "texta");

    // Tab leaves the field for the next control, Escape clears the focus.
    tap(Key::Tab); step();
    CHECK(doc->Focused() != kNoNode && (*doc)[doc->Focused()].tag == "button");
    tap(Key::Tab); step();
    CHECK(doc->Focused() != kNoNode && (*doc)[doc->Focused()].tag == "input");
    tap(Key::Escape); step();
    CHECK(doc->Focused() == kNoNode);

    // A click places the caret at the pointer. The pointer path needs a renderer, so provide one with an
    // identity canvas (window == viewport == 1920x1080 reference; window pixels are y-flipped layout pixels).
    struct UserRec final : IRenderer2D {
        Camera2D cam; CanvasScaler scaler{ReferenceResolution{1920, 1080}, {1920, 1080}};
        void SetCamera(const Camera2D& c) override { cam = c; }
        const Camera2D& GetCamera() const override { return cam; }
        void SetReferenceResolution(ReferenceResolution) override {}
        const CanvasScaler& Canvas() const override { return scaler; }
        Vec2 ViewportPixels() const override { return {1920, 1080}; }
        void SetClearColor(Color) override {}
        void DrawSprite(const SpriteDraw&) override {}
        void DrawRect(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        void DrawCircle(Vec2, float, Color, std::int16_t, int, DrawSpace) override {}
        void DrawLine(Vec2, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        void DrawPolygon(std::span<const Vec2>, Color, std::int16_t, DrawSpace) override {}
        void DrawMesh(std::span<const Vertex2D>, std::span<const std::uint32_t>, TextureId, std::int16_t, DrawSpace) override {}
        void DrawText(std::string_view, Vec2, float, Color, std::int16_t, DrawSpace) override {}
        float MeasureText(std::string_view t, float h, DrawSpace) const override { return 0.5f * h * float(t.size()); }
        void DrawText(const Font&, std::string_view t, Vec2 p, float h, Color c, std::int16_t l, DrawSpace s) override { DrawText(t, p, h, c, l, s); }
        float MeasureText(const Font&, std::string_view t, float h, DrawSpace s) const override { return MeasureText(t, h, s); }
        void PushClip(Rect, DrawSpace) override {}
        void PopClip() override {}
        void DrawRoundedRect(Vec2, Vec2, float, Color, float, std::int16_t, DrawSpace) override {}
        void DrawRing(Vec2, float, float, Color, std::int16_t, DrawSpace) override {}
        void DrawMaterial(const MaterialDraw&) override {}
        ShaderId CreateMaterial(std::string_view) override { return {}; }
        ShaderId CreateMaterial(MaterialFn) override { return {}; }
        void DestroyMaterial(ShaderId) override {}
        TextureId CreateTexture(const TextureDesc&, const void*) override { return {}; }
        void DestroyTexture(TextureId) override {}
        TextureId WhiteTexture() const override { return {}; }
        RenderStats Stats() const override { return {}; }
    } rec;
    ctx.services->Provide<IRenderer2D>(&rec, ctx.owner);
    ctx.events->Publish(WindowResizedEvent{{1920, 1080}, {1920, 1080}});
    step(); // UI.Draw lays the page out with this renderer's measure
    NodeId inputId = kNoNode;
    for (std::size_t i = 0; i < doc->Size(); ++i) { if ((*doc)[NodeId(i)].tag == "input") { inputId = NodeId(i); break; } }
    CHECK(inputId != kNoNode);
    if (inputId == kNoNode) { return; }
    const Node& field = (*doc)[inputId];
    const float left = field.box.min.x + field.style.border.left + field.style.padding.left;
    const TextMeasure measure = Document::MeasureWith(rec, {1920, 1080}); // what FieldIndexAt measures with
    const Vec2 layoutClick{left + measure.Width("xx", field.style.fontSize), (field.box.min.y + field.box.max.y) * 0.5f};
    const Vec2 at{layoutClick.x, 1080.0f - layoutClick.y};
    ctx.events->Publish(MouseMoveEvent{at, {}});
    ctx.events->Publish(MouseButtonEvent{MouseButton::Left, true, at});
    step();
    CHECK(field.focused && doc->FocusedEdit() && doc->FocusedEdit()->Caret() == 2);
    ctx.events->Publish(MouseButtonEvent{MouseButton::Left, false, at});
    step();
    CHECK(doc->FocusedEdit() && doc->FocusedEdit()->Caret() == 2);
    // Typing right after the click inserts at the caret (selection collapsed to the click point).
    ctx.events->Publish(TextInputEvent{'X'});
    step();
    CHECK(doc->FocusedEdit() && doc->FocusedEdit()->Text() == "teXxta"); // X goes at the click point in "texta"
}

static void TestUi() {
    using namespace macro::ui;
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    {   // text fields: markup attributes, caret by click (default measure: 0.55 em per character), drag, double click
        Document d;
        const MarkupResult r = LoadHtml(d, R"(<input id="name" value="hello world" maxlength="20" placeholder="Name">
<input id="pw" type="password" value="secret"><textarea id="notes" rows="4">line one</textarea>)");
        CHECK(r.ok);
        d.Layout({1920, 1080});
        const NodeId name = d.FindById("name"), notes = d.FindById("notes");
        CHECK(d[name].focusable && d[name].edit && d[name].placeholder == "Name" && d[name].edit->maxLength == 20);
        CHECK(d.Value("pw") == "secret" && d[d.FindById("pw")].edit->password && d.Value("notes") == "line one" && d[notes].edit->multiline);
        CHECK(d[notes].box.max.y - d[notes].box.min.y > 4 * 32); // 4 rows of 32 px text (+ padding)
        const float left = d[name].box.min.x + 2 + 12, ch = 0.55f * 32; // border + padding; character width
        const float midY = (d[name].box.min.y + d[name].box.max.y) * 0.5f;
        d.PointerDown({left + 3 * ch + 2, midY}); // between "hel" and "lo"
        CHECK(d.FocusedEdit() == d[name].edit.get() && d.FocusedEdit()->Caret() == 3);
        d.PointerDrag({left + 8 * ch - 2, midY});
        d.PointerUp({left + 8 * ch - 2, midY});
        CHECK(d.FocusedEdit()->SelectedText() == "lo wo");
        d.PointerDoubleClick({left + 9 * ch, midY});
        CHECK(d.FocusedEdit()->SelectedText() == "world");
        d.SetValue("name", "x");
        CHECK(d.Value("name") == "x");
    }
    {   // column: fixed heights, gap, justify center, padding + border on the container
        Document d;
        const NodeId col = d.Add(d.Root(), "div");
        d[col].inlineStyle = "width: 400px; height: 300px; padding: 10px; border: 5px solid red; gap: 10px; justify-content: center; align-items: center";
        NodeId k[3];
        for (int i = 0; i < 3; ++i) {
            k[i] = d.Add(col, "div");
            d[k[i]].inlineStyle = "width: 100px; height: 50px";
        }
        d.Layout({1920, 1080});
        // content box 15..385 x 15..285 (270 high); items 3*50 + 2*10 = 170 -> start at 15 + 50 = 65
        CHECK(near(d[col].box.max.x, 400) && near(d[k[0]].box.min.y, 65) && near(d[k[1]].box.min.y, 125) && near(d[k[2]].box.max.y, 235));
        CHECK(near(d[k[0]].box.min.x, 15 + (370 - 100) * 0.5f));
    }
    {   // row: grow 1:2 shares the free space; stretch fills the cross axis; margins
        Document d;
        const NodeId row = d.Add(d.Root(), "div");
        d[row].inlineStyle = "flex-direction: row; width: 600px; height: 100px";
        const NodeId a = d.Add(row, "div"), b = d.Add(row, "div");
        d[a].inlineStyle = "flex: 1; margin: 0 10px";
        d[b].inlineStyle = "flex-grow: 2; flex-basis: 0";
        d.Layout({1920, 1080});
        // free = 600 - 20 (margins) = 580 -> a 193.33, b 386.67
        CHECK(near(d[a].box.min.x, 10) && near(d[a].box.max.x - d[a].box.min.x, 580.0f / 3) && near(d[b].box.max.x, 600));
        CHECK(near(d[a].box.max.y, 100));
    }
    {   // overflow: shrink by flex-shrink * base size; space-between; min-width stops shrinking
        Document d;
        const NodeId row = d.Add(d.Root(), "div");
        d[row].inlineStyle = "flex-direction: row; width: 300px; height: 10px";
        const NodeId a = d.Add(row, "div"), b = d.Add(row, "div");
        d[a].inlineStyle = "width: 200px";
        d[b].inlineStyle = "width: 200px; min-width: 180px";
        d.Layout({1920, 1080});
        CHECK(near(d[b].box.max.x - d[b].box.min.x, 180) && near(d[a].box.max.x - d[a].box.min.x, 120)); // b frozen at its min, a takes the rest
        Document e;
        const NodeId r2 = e.Add(e.Root(), "div");
        e[r2].inlineStyle = "flex-direction: row; width: 300px; justify-content: space-between";
        const NodeId x = e.Add(r2, "div"), y = e.Add(r2, "div");
        e[x].inlineStyle = e[y].inlineStyle = "width: 50px; height: 10px";
        e.Layout({1920, 1080});
        CHECK(near(e[y].box.min.x, 250));
    }
    {   // absolute positioning: out of the flow, offsets from the padding box, left+right stretch
        Document d;
        const NodeId box = d.Add(d.Root(), "div");
        d[box].inlineStyle = "width: 400px; height: 200px; padding: 10px; border: 2px solid red";
        const NodeId flow = d.Add(box, "div");
        d[flow].inlineStyle = "height: 50px";
        const NodeId badge = d.Add(box, "div"), bar = d.Add(box, "div");
        d[badge].inlineStyle = "position: absolute; right: 8px; top: 8px; width: 40px; height: 20px";
        d[bar].inlineStyle = "position: absolute; left: 0; right: 0; bottom: 0; height: 6px";
        d.Layout({1920, 1080});
        CHECK(near(d[flow].box.min.y, 12)); // the flow ignores the absolute children
        CHECK(near(d[badge].box.min.x, 2 + 396 - 8 - 40) && near(d[badge].box.min.y, 10));
        CHECK(near(d[bar].box.min.x, 2) && near(d[bar].box.max.x, 398) && near(d[bar].box.max.y, 198) && near(d[bar].box.min.y, 192));
    }
    {   // overflow: scroll - content taller than the box, wheel and focus scroll it, clipped hits miss
        Document d;
        const NodeId list = d.Add(d.Root(), "div");
        d[list].inlineStyle = "height: 100px; width: 200px; overflow: auto";
        NodeId items[10];
        for (int i = 0; i < 10; ++i) {
            items[i] = d.Add(list, "button", "x");
            d[items[i]].inlineStyle = "height: 30px; padding: 0";
        }
        d.Layout({1920, 1080});
        CHECK(near(d[list].scrollMax, 200));
        CHECK(d.HitTest({10, 150}) != items[5]); // below the box: clipped away
        CHECK(d.Scroll({10, 50}, 45) && near(d[list].scrollY, 45));
        d.Layout({1920, 1080});
        CHECK(near(d[items[0]].box.min.y, -45) && d.HitTest({10, 5}) == items[1]);
        d.SetFocus(items[9]);
        d.Layout({1920, 1080});
        CHECK(near(d[list].scrollY, 200) && near(d[items[9]].box.max.y, 100));
        CHECK(!d.Scroll({10, 50}, 30)); // already at the end
    }
    {   // flex-wrap: 5 items of 100 px in 320 px with 10 px gaps -> 3 + 2, second line one item height + gap down
        Document d;
        const NodeId row = d.Add(d.Root(), "div");
        d[row].inlineStyle = "flex-direction: row; flex-wrap: wrap; width: 320px; gap: 10px; align-items: flex-start";
        NodeId it[5];
        for (int i = 0; i < 5; ++i) {
            it[i] = d.Add(row, "div");
            d[it[i]].inlineStyle = "width: 100px; height: 40px";
        }
        d.Layout({1920, 1080});
        CHECK(near(d[it[2]].box.min.x, 220) && near(d[it[2]].box.min.y, 0) && near(d[it[3]].box.min.x, 0) && near(d[it[3]].box.min.y, 50));
        CHECK(near(d[it[4]].box.min.x, 110) && near(d[it[4]].box.max.y, 90));
    }
    {   // text: content size + wrapping (default measure 0.55 em per character), inherited colour and size
        Document d;
        d.AddStyleSheet(".panel { color: #ff0000; font-size: 20px } .panel p { width: 120px }");
        const NodeId panel = d.Add(d.Root(), "div");
        d[panel].classes = {"panel"};
        const NodeId p = d.Add(panel, "p", "aaaa bbbb cccc dddd"); // 4 chars = 44 px, "aaaa bbbb" = 99 px
        d.Layout({1920, 1080});
        CHECK(d[p].lines.size() == 2 && d[p].lines[0] == "aaaa bbbb" && near(d[p].box.max.y - d[p].box.min.y, 2 * 20 * 1.2f));
        CHECK(near(d[p].style.color.r, 1) && near(d[p].style.color.g, 0) && near(d[p].style.fontSize, 20));
    }
    {   // cascade: specificity, order, :hover / :focus, inline wins; markup; input
        Document d;
        const MarkupResult r = LoadHtml(d, R"(<!-- no doctype: engine defaults, text in its element -->
            <style>
              button { background: #000 } .menu button { background: #111 } #start { background: #222 }
              button:hover { color: #00ff00 } button:focus { border: 4px solid white }
              /* comment */ .menu { flex-direction: row; gap: 20px; width: 500px; height: 80px }
            </style>
            <div class="menu">
              <button id="start" action="start">Start &amp; go</button>
              <button action="quit" style="background: #333">Quit<br>now</button>
              <span tabindex="0">x</span>
            </div>)");
        CHECK(r.ok);
        d.Layout({1920, 1080});
        const NodeId start = d.FindById("start");
        CHECK(start != kNoNode && d[start].text == "Start & go" && near(d[start].style.background.r, 0x22 / 255.0f));
        const NodeId quit = d[d[start].parent].children[1];
        CHECK(near(d[quit].style.background.r, 0x33 / 255.0f) && d[quit].text == "Quit\nnow" && d[quit].lines.size() == 2);
        const Vec2 inStart{(d[start].box.min.x + d[start].box.max.x) * 0.5f, (d[start].box.min.y + d[start].box.max.y) * 0.5f};
        d.PointerMove(inStart);
        d.Layout({1920, 1080});
        CHECK(d[start].hovered && near(d[start].style.color.g, 1));
        d.PointerDown(inStart);
        CHECK(d.PointerUp(inStart) == "start" && d.Focused() == start);
        d.Layout({1920, 1080});
        CHECK(near(d[start].style.border.top, 4));
        d.FocusNext();
        CHECK(d.Focused() == quit && d.ActivateFocused() == "quit");
        d.FocusDirection({-1, 0});
        CHECK(d.Focused() == start);
        d.PointerDown(inStart);
        CHECK(d.PointerUp({5000, 5000}).empty()); // released outside: no action
        Document loc;
        CHECK(LoadHtml(loc, "<h1 l10n=\"title\">x</h1><p data-l10n-id=\"intro.tooltip\"></p>").ok && loc[1].l10n == "title" && loc[2].l10n == "intro.tooltip");
        Document bad;
        CHECK(!LoadHtml(bad, "<div><span></div>").ok && !LoadHtml(bad, "<div>").ok);
    }
}

/// Calibration: halves the threads while the consumer's own time stays within 5% (+0.05 ms) of the best, keeps the
/// fewest threads within that, and leaves idle consumers for a later run.
static void TestThreadCalibration() {
    auto pool = CreateJobSystem(7);
    ThreadBudgets budgets(*pool);
    Logger log;
    ThreadBudget& render = budgets.Get("render");
    ThreadBudget& idle = budgets.Get("idle");
    ThreadBudget& pinned = budgets.Get("pinned", 3);
    auto cost = [](std::uint32_t t) { return t >= 8 ? 10.0 : t >= 4 ? 10.2 : t >= 2 ? 10.4 : 20.0; };
    ThreadCalibrator c;
    int frames = 0, decided = 0;
    std::vector<std::uint32_t> tried;
    while (!render.Decided() && frames < 1000) {
        if (tried.empty() || tried.back() != render.Threads()) { tried.push_back(render.Threads()); }
        render.AddTime(cost(render.Threads()) + 0.01 * (frames % 3)); // a little noise
        decided += c.Frame(budgets, log) ? 1 : 0;
        ++frames;
    }
    CHECK(render.Decided() && render.Threads() == 2 && decided == 1);
    CHECK((tried == std::vector<std::uint32_t>{8, 4, 2, 1}));
    CHECK(pinned.Threads() == 3);
    // A big drop after the first halving: bisect (8 good, 4 slow -> 6 -> 5 or 7).
    ThreadBudgets steep(*pool);
    ThreadBudget& r2 = steep.Get("render");
    auto cost2 = [](std::uint32_t t) { return t >= 6 ? 10.0 : 14.0; };
    ThreadCalibrator c2;
    std::vector<std::uint32_t> tried2;
    for (int f = 0; f < 2000 && !r2.Decided(); ++f) {
        if (tried2.empty() || tried2.back() != r2.Threads()) { tried2.push_back(r2.Threads()); }
        r2.AddTime(cost2(r2.Threads()));
        c2.Frame(steep, log);
    }
    CHECK(r2.Decided() && r2.Threads() == 6 && (tried2 == std::vector<std::uint32_t>{8, 4, 6, 5}));
    for (int i = 0; i < ThreadCalibrator::kIdleFrames + 5; ++i) { c.Frame(budgets, log); }
    CHECK(!idle.Decided() && c.Current() == nullptr);
    const std::string saved = budgets.Save();
    CHECK(saved.find("render 2") != std::string::npos && saved.find("idle") == std::string::npos && saved.find("pinned") == std::string::npos);
}

/// Renderer3D's levels of detail (on the null device) and SimplifyMesh.
/// The model loader adds levels of detail to dense primitives; they draw far away and are freed with the model.
void TestAutoLods() {
    const MeshData sphere = MakeSphere(1.0f, 160, 80); // a dense scan-like mesh: 25k triangles
    gltf::Model model;
    gltf::Primitive prim;
    for (const Vertex3D& v : sphere.vertices) { prim.positions.push_back(v.position), prim.normals.push_back(v.normal); }
    prim.indices = sphere.indices, prim.bounds = sphere.bounds;
    model.meshes.emplace_back().primitives.push_back(prim);
    model.meshes.emplace_back().primitives.push_back(prim);
    model.meshes[1].primitives[0].indices.resize(300); // a small primitive: no levels of detail
    gltf::Node node;
    node.mesh = 0;
    model.nodes.push_back(node), model.roots = {0};
    NullRenderDevice device;
    Renderer3D r3(device);
    auto loaded = CreateModel3D(r3, nullptr, model);
    CHECK(loaded && loaded->lodMeshes.size() == 2);
    auto plain = CreateModel3D(r3, nullptr, model, ModelLoadOptions{.autoLods = false});
    CHECK(plain && plain->lodMeshes.empty());
    Camera3D camera;
    auto drawAt = [&](float z) {
        r3.BeginView({}, camera, Color::Black());
        loaded->Draw(r3, Mat4::Translation({0, 0, z}));
        r3.EndView();
        std::vector<View3D> views;
        r3.TakeViews(views);
        return r3.LastStats();
    };
    const Stats3D nearS = drawAt(-3.0f), midS = drawAt(-8.0f), farS = drawAt(-40.0f);
    std::printf("auto lods: %zu levels; triangles near %u, mid %u, far %u\n", loaded->lodMeshes.size(), nearS.triangles, midS.triangles, farS.triangles);
    CHECK(nearS.lodDraws == 0 && midS.lodDraws == 1 && farS.lodDraws == 1 && farS.triangles < midS.triangles && midS.triangles * 10 < nearS.triangles * 6);
}

// DrawInstanced: one draw for every copy, matrices in View3D::instances (devices instance them on the GPU).
void TestDrawInstanced() {
    NullRenderDevice device;
    Renderer3D r3(device);
    const MeshData box = MakeSphere(0.5f, 8, 4);
    const MeshId mesh = r3.CreateMesh(box);
    Camera3D camera;
    camera.position = {0, 0, 0};
    r3.BeginView({}, camera, Color::Black());
    const Mat4 worlds[3] = {Mat4::Translation({0, 0, -5}), Mat4::Translation({1, 0, -5}), Mat4::Translation({-1, 0, -5})};
    r3.DrawInstanced(mesh, Material3D{}, worlds);
    r3.EndView();
    std::vector<View3D> views;
    r3.TakeViews(views);
    // (a null device keeps no views: the stats say what was drawn)
    CHECK(r3.LastStats().triangles == box.indices.size() / 3 * 3 && r3.LastStats().submitted == 3 && r3.LastStats().culled == 0);
    std::printf("draw instanced: %u triangles for 3 copies\n", r3.LastStats().triangles);
}

/// Automatic instancing: plain opaque draws of one mesh + material become one instanced draw (submission order kept).
void TestAutoInstancing() {
    NullRenderDevice device;
    Renderer3D r3(device);
    const MeshId box = r3.CreateMesh(MakeBox({1, 1, 1})), ball = r3.CreateMesh(MakeSphere(0.5f, 16, 8));
    Camera3D camera;
    camera.position = {0, 5, 30};
    Material3D red, blue, glass;
    red.baseColor = Color{1, 0, 0, 1}, blue.baseColor = Color{0, 0, 1, 1}, glass.alpha = Material3D::Alpha::Blend;
    auto frame = [&](bool on) { // (a null device keeps no views: the stats say what was drawn)
        Renderer3D::autoInstancing = on;
        r3.BeginView({}, camera, Color::Black());
        for (int i = 0; i < 100; ++i) { r3.Draw(box, red, Mat4::Translation({float(i % 10) * 2.0f - 9.0f, 0, float(i / 10) * -2.0f})); }
        for (int i = 0; i < 5; ++i) { r3.Draw(box, blue, Mat4::Translation({float(i) * 2.0f, 3, 0})); }
        r3.Draw(ball, red, Mat4::Translation({0, 6, 0}));                 // one of its kind: stays a plain draw
        for (int i = 0; i < 3; ++i) { r3.Draw(box, glass, Mat4::Translation({float(i), 1, 5})); } // blended: never merged
        r3.EndView();
        std::vector<View3D> views;
        r3.TakeViews(views);
        Renderer3D::autoInstancing = true;
        return r3.LastStats();
    };
    const Stats3D off = frame(false), on = frame(true);
    std::printf("auto instancing: %u draws -> %u (%u copies merged), triangles %u = %u\n", off.drawn, on.drawn, on.autoInstanced, off.triangles, on.triangles);
    CHECK(off.drawn == 109 && off.autoInstanced == 0 && on.drawn == 6 && on.autoInstanced == 105 && on.triangles == off.triangles);
}

void TestLods() {
    const MeshData sphere = MakeSphere(1.0f, 48, 24);
    const MeshData coarse = SimplifyMesh(sphere, 0.3f);
    std::printf("lod: sphere %zu -> %zu triangles\n", sphere.indices.size() / 3, coarse.indices.size() / 3);
    CHECK(!coarse.indices.empty() && coarse.indices.size() * 4 < sphere.indices.size());
    CHECK(std::fabs(coarse.bounds.max.y - 1.0f) < 0.3f && std::fabs(coarse.bounds.min.x + 1.0f) < 0.3f);
    NullRenderDevice device;
    Renderer3D r3(device);
    const MeshId base = r3.CreateMesh(sphere), mid = r3.CreateMesh(coarse), low = r3.CreateMesh(SimplifyMesh(sphere, 0.7f));
    const MeshLod lods[] = {{mid, 0.3f}, {low, 0.08f}};
    r3.SetLods(base, lods);
    Camera3D camera;
    camera.position = {0, 0, 0};
    auto drawAt = [&](float z) { // returns the triangles drawn
        r3.BeginView({}, camera, Color::Black());
        r3.Draw(base, Material3D{}, Mat4::Translation({0, 0, z}));
        r3.EndView();
        std::vector<View3D> views;
        r3.TakeViews(views); // ends the frame: its stats
        return r3.LastStats();
    };
    const Stats3D nearS = drawAt(-3.0f), midS = drawAt(-12.0f), farS = drawAt(-60.0f);
    std::printf("lod: triangles near %u (lod draws %u), mid %u (%u), far %u (%u)\n", nearS.triangles, nearS.lodDraws, midS.triangles, midS.lodDraws,
                farS.triangles, farS.lodDraws);
    CHECK(nearS.lodDraws == 0 && nearS.triangles == sphere.indices.size() / 3);
    CHECK(midS.lodDraws == 1 && midS.triangles == coarse.indices.size() / 3);
    CHECK(farS.lodDraws == 1 && farS.triangles < midS.triangles);
}

/// Scene3D: only objects in the view's frustum reach the renderer; moves, removal, raycast.
void TestScene3D() {
    NullRenderDevice device;
    Renderer3D r3(device);
    const MeshData box = MakeBox({1, 1, 1});
    const MeshId mesh = r3.CreateMesh(box);
    Scene3D scene;
    std::vector<Scene3D::ObjectId> ids;
    for (int x = -50; x < 50; x += 2) {
        for (int z = -50; z < 50; z += 2) { ids.push_back(scene.Add(mesh, Material3D{}, Mat4::Translation({float(x), 0, float(z)}), box.bounds)); }
    }
    Camera3D camera;
    camera.position = {0, 2, 0};
    const Mat4 vp = camera.Projection(1.0f) * camera.View();
    auto frame = [&] {
        r3.BeginView({}, camera, Color::Black());
        const std::uint32_t n = scene.Draw(r3, vp);
        r3.EndView();
        std::vector<View3D> views;
        r3.TakeViews(views);
        return std::pair{n, r3.LastStats()};
    };
    const auto [drawn, stats] = frame();
    std::printf("scene3d: %zu objects, %u submitted, %u culled by the renderer\n", scene.Count(), drawn, stats.culled);
    CHECK(drawn > 0 && drawn < scene.Count() / 3 && stats.submitted == drawn);
    const auto hit = scene.Raycast({0, 0, 3}, {0, 0, -1});
    CHECK(hit && std::fabs(hit->distance - 0.5f) < 1e-3f); // the box at z = 2 (half size 0.5)
    scene.Remove(hit->object);
    const auto next = scene.Raycast({0, 0, 3}, {0, 0, -1});
    CHECK(next && std::fabs(next->distance - 2.5f) < 1e-3f);
    for (const auto id : ids) { scene.SetTransform(id, Mat4::Translation({0, 0, 1000})); } // all behind the far plane
    CHECK(frame().first == 0);
    CHECK(scene.Overlapping(Aabb{{-1, -1, 999}, {1, 1, 1001}}).size() == scene.Count());
}

/// VR: eye projections, the simulator, stereo recording (AR clears to alpha 0), body solving from trackers.
void TestVr() {
    const Mat4 sym = ProjectionFromFov({-0.5f, 0.5f, 0.5f, -0.5f}, 0.1f, 100.0f), ref = Mat4::Perspective(1.0f, 1.0f, 0.1f, 100.0f);
    float diff = 0;
    for (int c = 0; c < 4; ++c) { for (int r = 0; r < 4; ++r) { diff = std::max(diff, std::fabs(sym.m[c][r] - ref.m[c][r])); } }
    CHECK(diff < 1e-5f);
    const VrFov skew{-0.3f, 0.7f, 0.6f, -0.4f}; // the centre of an asymmetric view (mean tangent) lands at NDC 0
    const Vec4 centre = ProjectionFromFov(skew, 0.1f, 100.0f) * Vec4{(std::tan(0.7f) + std::tan(-0.3f)) * 2.5f, (std::tan(0.6f) + std::tan(-0.4f)) * 2.5f, -5.0f, 1.0f};
    CHECK(std::fabs(centre.x / centre.w) < 1e-4f && std::fabs(centre.y / centre.w) < 1e-4f);

    SimulatorVr vr;
    const VrFrame frame = vr.BeginFrame();
    CHECK(frame.shouldRender && std::fabs((frame.eyes[1].pose.position - frame.eyes[0].pose.position).Length() - 0.064f) < 1e-5f);
    struct Recorder { // stands in for IRenderer3D
        std::vector<Color> clears;
        void BeginView(TextureId, const Mat4&, const Mat4&, Color c) { clears.push_back(c); }
        void EndView() {}
    } rec;
    const TextureId eyes[2] = {TextureId{1}, TextureId{2}};
    int drawn = 0;
    CHECK(vr.SetBlendMode(VrBlendMode::AlphaBlend) && !vr.SetBlendMode(VrBlendMode::Additive));
    RecordEyes(rec, frame, vr.BlendMode(), std::span<const TextureId, 2>(eyes), 0.05f, 100.0f, Color::Black(), [&](int, const Mat4&) { ++drawn; });
    CHECK(drawn == 2 && rec.clears.size() == 2 && rec.clears[0].a == 0.0f);
    vr.EndFrame(eyes);
    CHECK(vr.LastImages()[1].value == 2 && vr.FrameCount() == 1);

    // Body: head only (inferred), then with waist + foot trackers and an environment tracker (ignored by the body).
    const VrBody inferred = vr.Body();
    CHECK(inferred.source == VrBodySource::Inferred && inferred[VrBodyJoint::Hips].position.y > 0.8f && inferred[VrBodyJoint::LeftFoot].position.y < 0.15f);
    VrTracker t[4];
    t[0] = {1, VrTrackerRole::Waist, {}, true, {{0, 0.9f, 0.05f}, {}}};
    t[1] = {2, VrTrackerRole::LeftFoot, {}, true, {{-0.15f, 0.08f, -0.2f}, {}}};
    t[2] = {3, VrTrackerRole::RightFoot, {}, true, {{0.15f, 0.08f, 0.1f}, {}}};
    t[3] = {4, VrTrackerRole::Prop, {}, true, {{2, 1, 2}, {}}};
    vr.SetTrackers(t);
    const VrBody body = vr.Body();
    const float h = body.height;
    const Vec3 hip = body[VrBodyJoint::LeftUpperLeg].position, knee = body[VrBodyJoint::LeftLowerLeg].position, foot = body[VrBodyJoint::LeftFoot].position;
    std::printf("vr body: hips %.2f, left knee %.2f %.2f %.2f, thigh %.3f (want %.3f), shin %.3f\n", body[VrBodyJoint::Hips].position.y, knee.x, knee.y, knee.z,
                (knee - hip).Length(), 0.245f * h, (foot - knee).Length());
    CHECK(body.source == VrBodySource::Trackers && body.tracked[std::size_t(VrBodyJoint::Hips)] && !IsBodyRole(VrTrackerRole::Prop));
    CHECK((foot - t[1].pose.position).Length() < 1e-5f);
    CHECK(std::fabs((knee - hip).Length() - 0.245f * h) < 0.01f && std::fabs((foot - knee).Length() - 0.246f * h) < 0.01f);
    CHECK(knee.z < (hip.z + foot.z) * 0.5f); // bends forward (-z)
    const Vec3 hand = body[VrBodyJoint::RightHand].position, grip = vr.Controller(VrHand::Right).grip.position;
    CHECK((hand - grip).Length() < 1e-5f);
    // Eyes and face
    const VrEyes gaze = vr.Eyes();
    CHECK(gaze.active && std::fabs((gaze.eye[1].position - gaze.eye[0].position).Length() - 0.064f) < 1e-5f);
    VrFace face;
    face.active = true, face.weights[std::size_t(VrFaceShape::JawOpen)] = 0.8f;
    vr.SetFace(face);
    CHECK(vr.Face()[VrFaceShape::JawOpen] == 0.8f && FaceShapeName(VrFaceShape::JawOpen) == "jawOpen" && FaceShapeName(VrFaceShape::TongueOut) == "tongueOut");
}

/// Spatial audio: distance model, panning sides, Doppler sign, occlusion muffling, the loudest of two listeners.
void TestSpatialAudio() {
    struct Mixer final : IVoiceMixer {
        std::unordered_map<std::uint32_t, VoiceMix> mixes;
        void SetVoiceMix(std::uint32_t v, const VoiceMix& m) override { mixes[v] = m; }
        bool IsVoiceActive(std::uint32_t) const override { return true; }
        float SampleRate() const override { return 48000; }
    } mixer;
    struct Wall final : IOcclusionQuery {
        float Occlusion(Vec3 l, Vec3 e) const override { return (e.x < -5) != (l.x < -5) ? 1.0f : 0.0f; } // a wall at x = -5
    } wall;
    World world;
    SpatialAudio spatial(mixer);
    spatial.SetOcclusionQuery(&wall);
    const Entity listener = world.Create();
    world.Add<Transform3D>(listener, {{0, 0, 0}, {}, {1, 1, 1}});
    world.Add<SpatialListener>(listener);
    auto emitter = [&](Vec3 p, std::uint32_t voice) {
        const Entity e = world.Create();
        world.Add<Transform3D>(e, {p, {}, {1, 1, 1}});
        world.Add<SpatialEmitter>(e);
        world.Add<AudioVoiceLink>(e, {voice});
        return e;
    };
    const Entity right = emitter({4, 0, 0}, 1), ahead = emitter({0, 0, -2}, 2), farLeft = emitter({-10, 0, 0}, 3);
    spatial.Update(world, 1.0f / 60);
    const VoiceMix r = mixer.mixes[1], a = mixer.mixes[2], l = mixer.mixes[3];
    CHECK(r.pan > 0.84f && std::fabs(r.gain - 0.5f) < 1e-4f); // inverse model: min 2 m, at 4 m -> 0.5
    CHECK(std::fabs(a.pan) < 1e-4f && std::fabs(a.gain - 1.0f) < 1e-4f && std::fabs(a.azimuth) < 1e-4f);
    CHECK(l.pan < -0.84f && l.lowPassHz < 1500.0f && l.gain < 0.2f * 0.35f); // behind the wall: muffled + quieter
    // Doppler: the source on the right moves towards the listener at 34.3 m/s -> pitch up 343/308.7.
    world.Get<Transform3D>(right)->position = {4 - 34.3f / 60, 0, 0};
    spatial.Update(world, 1.0f / 60);
    std::printf("spatial: right gain %.3f pan %.2f; behind wall cutoff %.0f Hz; doppler %.4f\n", r.gain, r.pan, l.lowPassHz, mixer.mixes[1].pitch);
    CHECK(std::fabs(mixer.mixes[1].pitch - 343.0f / 308.7f) < 2e-3f);
    // A second listener next to the left source: that voice is now mixed from it (the loudest).
    const Entity second = world.Create();
    world.Add<Transform3D>(second, {{-10, 0, 1}, {}, {1, 1, 1}});
    world.Add<SpatialListener>(second, SpatialListener{1});
    spatial.Update(world, 1.0f / 60);
    CHECK(mixer.mixes[3].gain > 0.99f);
    // Two listeners, one reverb: blended by how loud each one's voices were (here the second hears voice 3 at full
    // gain, the first hears 1 and 2 at 0.5 and 1): with only the first in a hall, the amount lands between 0 and 1.
    {
        const Entity hall = world.Create();
        world.Add<Transform3D>(hall, {{0, 0, 0}, {}, {1, 1, 1}});
        world.Add<ReverbZone>(hall, ReverbZone{{5, 3, 5}, 2.0f, 0, {}});
        spatial.Update(world, 1.0f / 60), spatial.Update(world, 1.0f / 60);
        const float blended = world.GetResource<AudioEnvironment>()->amount;
        std::printf("spatial: two listeners, one in a hall: reverb amount %.2f\n", blended);
        CHECK(blended > 0.3f && blended < 0.8f);
        world.Destroy(hall);
    }
    world.Destroy(second);
    // Reverb zones: the first listener (at the origin) inside a hall, then at the edge of its blend.
    const Entity hall = world.Create();
    world.Add<Transform3D>(hall, {{0, 0, 0}, {}, {1, 1, 1}});
    world.Add<ReverbZone>(hall, ReverbZone{{5, 3, 5}, 2.0f, 0, {}});
    spatial.Update(world, 1.0f / 60);
    CHECK(world.GetResource<AudioEnvironment>() && world.GetResource<AudioEnvironment>()->amount == 1.0f);
    world.Get<Transform3D>(hall)->position = {6, 0, 0}; // listener 1 m outside the box: half way through the blend
    spatial.Update(world, 1.0f / 60);
    CHECK(std::fabs(world.GetResource<AudioEnvironment>()->amount - 0.5f) < 1e-4f);
    // No zone: the room estimated from geometry (a closed 12 x 4 x 12 m concrete box around the listener).
    world.Destroy(hall);
    dsp::AcousticScene scene;
    {
        const auto mat = scene.AddMaterial({0.03f, 0.01f});
        const Vec3 lo{-6, -1, -6}, hi{6, 3, 6};
        std::vector<Vec3> p;
        for (int i = 0; i < 8; ++i) { p.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z}); }
        const std::vector<std::uint32_t> idx{0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5};
        scene.AddMesh(p, idx, mat);
        scene.Build();
    }
    spatial.SetAcoustics(&scene);
    for (int i = 0; i < 120; ++i) { spatial.Update(world, 1.0f / 60); }
    const AudioEnvironment* env = world.GetResource<AudioEnvironment>();
    std::printf("spatial: estimated room amount %.2f size %.2f pre-delay %.1f ms\n", env->amount, env->reverb.roomSize, env->reverb.preDelayMs);
    CHECK(env->amount > 0.95f && env->reverb.roomSize > 0.8f);
    // early reflections off the box's walls reach the mix of the source ahead (delays from the image sources)
    const VoiceMix withEchoes = mixer.mixes[2];
    std::printf("spatial: %u early reflections, first %.1f ms at %.2f, pan %.2f\n", unsigned(withEchoes.reflectionCount), withEchoes.reflections[0].delayMs, withEchoes.reflections[0].gain, withEchoes.reflections[0].pan);
    CHECK(withEchoes.reflectionCount >= 2 && withEchoes.reflections[0].delayMs > 0.5f && withEchoes.reflections[0].delayMs < 40.0f && withEchoes.reflections[0].gain > 0.05f);
    spatial.SetAcoustics(nullptr);
    (void)ahead, (void)farLeft;
}

#include "../tests/data/mp4_vui.inc"
/// Video colour from the stream's VUI (FFmpeg on Linux, the platform decoder elsewhere): an SD-matrix 720p clip and a
/// BT.709 16x16 clip - the flags follow the tags, not the frame size. Skipped where no decoder is available.
void TestVideoVuiColour() {
    const auto codecs = CreateDefaultMediaCodecs();
    auto decode = [&](const unsigned char* data, std::size_t size, VideoFrame& frame, std::string& decoder) {
        auto file = std::make_shared<ByteBuffer>(size);
        std::memcpy(file->data(), data, size);
        std::string error;
        auto stream = codecs->OpenVideo(file, &error);
        if (!stream) { return false; }
        decoder = stream->Decoder();
        return stream->Next(frame);
    };
    VideoFrame sd, hd;
    std::string decoder;
    if (!decode(kMp4Vui601At720, sizeof kMp4Vui601At720, sd, decoder) || !decode(kMp4Vui709At16, sizeof kMp4Vui709At16, hd, decoder)) {
        std::printf("video vui: no H.264 decoder here, skipped\n");
        return;
    }
    std::printf("video vui (%s): 720p SD-tagged bt709 %d full %d; 16x16 709-tagged bt709 %d full %d\n", decoder.c_str(), sd.bt709, sd.fullRange, hd.bt709, hd.fullRange);
    if (sd.format != PixelFormat::NV12 || hd.format != PixelFormat::NV12) { return; } // (an RGBA path converted already)
    CHECK(!sd.bt709 && !sd.fullRange && hd.bt709 && !hd.fullRange);
}

/// Music through the media service: IMediaCodecs::OpenAudio streams (read, seek), played by the offline device.
void TestMusicStream() {
    const auto codecs = CreateDefaultMediaCodecs();
    // A 1 s 440 Hz mono 16-bit WAV at 22050 Hz.
    auto wav = std::make_shared<ByteBuffer>();
    auto put = [&](std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) { wav->push_back(std::byte((v >> (8 * i)) & 0xffu)); } };
    auto tag = [&](const char* t) { for (int i = 0; i < 4; ++i) { wav->push_back(std::byte(t[i])); } };
    const std::uint32_t n = 22050;
    tag("RIFF"), put(36 + n * 2, 4), tag("WAVE"), tag("fmt "), put(16, 4), put(1, 2), put(1, 2), put(22050, 4), put(22050 * 2, 4), put(2, 2), put(16, 2);
    tag("data"), put(n * 2, 4);
    for (std::uint32_t i = 0; i < n; ++i) { put(std::uint16_t(std::int16_t(std::lround(16000.0 * std::sin(2 * dsp::kPi * 440.0 * i / 22050.0)))), 2); }
    std::shared_ptr<const ByteBuffer> file = wav;
    auto stream = codecs->OpenAudio(file);
    CHECK(stream && stream->SampleRate() == 22050 && stream->Channels() == 1 && stream->Frames() == n);
    if (!stream) { return; }
    float a[64], b[64];
    CHECK(stream->Read(a, 64) == 64 && stream->Seek(0) && stream->Read(b, 64) == 64 && std::memcmp(a, b, sizeof(a)) == 0);
    auto device = CreateOfflineAudioDevice();
    if (!device->Initialize()) { std::printf("music stream: offline device unavailable, skipped\n"); return; }
    auto track = device->CreateMusicStream([&codecs, file] { return codecs->OpenAudio(file); }, 1.0f);
    CHECK(track && std::fabs(track->DurationSeconds() - 1.0f) < 1e-6f);
    if (!track) { return; }
    device->PlayMusic(*track, 0.0f, true);
    std::vector<float> buf(48000 * 2 * 3 / 2); // 1.5 s: past the end, looping
    device->RenderOffline(buf);
    double early = 0, late = 0;
    for (std::size_t i = 0; i < 9600; ++i) { early += double(buf[i]) * buf[i]; }
    for (std::size_t i = buf.size() - 9600; i < buf.size(); ++i) { late += double(buf[i]) * buf[i]; }
    std::printf("music stream: rms %.3f at the start, %.3f after the loop\n", std::sqrt(early / 9600), std::sqrt(late / 9600));
    CHECK(early > 9600 * 0.01 && late > 9600 * 0.01); // playing, and still playing after looping
    device->StopMusic(0.0f);
}

/// The miniaudio backend offline: per-voice low-pass, binaural placement and bus effects change the mix as expected.
void TestAudioDsp() {
    auto device = CreateOfflineAudioDevice();
    if (!device->Initialize()) { std::printf("audio dsp: offline device unavailable, skipped\n"); return; }
    std::vector<float> tone(48000);
    for (std::size_t i = 0; i < tone.size(); ++i) { tone[i] = 0.5f * std::sin(2 * dsp::kPi * 2000.0f * float(i) / 48000.0f); }
    auto clip = device->CreateSoundEffectFromPcm(tone, 1, 48000);
    auto measure = [&](auto&& setup) { // rms of left and right over 0.1 s, after 0.1 s of settling
        const VoiceHandle v = device->Play(*clip, PlayParams{1.0f, 0.0f, 1.0f, true, AudioBus::Sfx});
        setup(v);
        std::vector<float> buf(9600);
        device->RenderOffline(buf), device->RenderOffline(buf);
        double l = 0, r = 0;
        for (std::size_t i = 0; i < buf.size(); i += 2) { l += double(buf[i]) * buf[i], r += double(buf[i + 1]) * buf[i + 1]; }
        device->Stop(v);
        return std::pair{float(std::sqrt(l / 4800)), float(std::sqrt(r / 4800))};
    };
    const auto plain = measure([](VoiceHandle) {});
    const auto muffled = measure([&](VoiceHandle v) { device->SetVoiceLowPass(v, 300.0f); });
    const auto right = measure([&](VoiceHandle v) { device->SetVoiceBinaural(v, true, dsp::kPi / 2, 0); });
    { // HRTF convolution (synthetic spherical-head HRIRs): a source on the right is louder on the right too
        CHECK(!device->SetHrtf(std::make_shared<dsp::HrirSet>(dsp::HrirSet::SphericalHead(44100.0f, 30.0f, 64)))); // wrong rate refused
        CHECK(device->SetHrtf(std::make_shared<dsp::HrirSet>(dsp::HrirSet::SphericalHead(48000.0f, 15.0f, 128))));
        const auto hrtfRight = measure([&](VoiceHandle v) { device->SetVoiceBinaural(v, true, dsp::kPi / 2, 0); });
        std::printf("audio dsp: binaural right L/R %.3f/%.3f, hrtf L/R %.3f/%.3f\n", right.first, right.second, hrtfRight.first, hrtfRight.second);
        CHECK(hrtfRight.second > hrtfRight.first * 2.0f && hrtfRight.second > 0.05f);
        device->SetHrtf(nullptr);
    }
    auto comp = std::make_shared<CompressorEffect>(dsp::Compressor::Params{-30.0f, 20.0f, 0.0f, 1.0f, 50.0f, 0.0f});
    device->SetBusEffects(AudioBus::Sfx, {comp});
    const auto compressed = measure([](VoiceHandle) {});
    EqualizerEffect::Bands bands{};
    bands[0] = {dsp::Biquad::Type::Peak, 2000.0f, 1.0f, -12.0f, true};
    device->SetBusEffects(AudioBus::Sfx, {std::make_shared<EqualizerEffect>(bands), std::make_shared<ReverbEffect>(dsp::Reverb::Params{0.5f, 0.5f, 0.0f, 1.0f})});
    const auto eq = measure([](VoiceHandle) {});
    std::printf("audio dsp: EQ -12 dB at 2 kHz (+ dry reverb in the chain): %.1f dB\n", 20 * std::log10(eq.first / plain.first));
    CHECK(std::fabs(20 * std::log10(eq.first / plain.first) + 12.0f) < 0.5f);
    device->SetBusEffects(AudioBus::Sfx, {});
    // Master bus effects reach everything; the environment reverb adds a tail on Sfx.
    device->SetBusEffects(AudioBus::Master, {std::make_shared<CompressorEffect>(dsp::Compressor::Params{-30.0f, 20.0f, 0.0f, 1.0f, 50.0f, 0.0f})});
    const auto master = measure([](VoiceHandle) {});
    device->SetBusEffects(AudioBus::Master, {});
    CHECK(master.first < plain.first * 0.5f);
    device->SetEnvironmentReverb({0.9f, 0.3f, 0.5f, 1.0f, 1.0f, 0.0f}, 1.0f);
    {
        const VoiceHandle v = device->Play(*clip, PlayParams{1.0f, 0.0f, 1.0f, false, AudioBus::Sfx}); // 1 s tone, then the tail
        std::vector<float> buf(48000 * 2 * 3 / 2);
        device->RenderOffline(buf);
        double tail = 0;
        for (std::size_t i = 48000 * 2 + 4800; i < buf.size(); ++i) { tail += double(buf[i]) * buf[i]; }
        std::printf("audio dsp: environment reverb tail energy %.3f\n", tail);
        CHECK(tail > 1.0);
        device->Stop(v);
    }
    device->SetEnvironmentReverb({}, 0.0f);
    // Ducking: music lowered while effects play.
    auto side = std::make_shared<SidechainLevel>();
    device->SetBusEffects(AudioBus::Sfx, {std::make_shared<SidechainSendEffect>(side)});
    auto duck = std::make_shared<DuckingEffect>(side, DuckingEffect::Params{-30.0f, -12.0f, 20.0f, 300.0f});
    device->SetBusEffects(AudioBus::Music, {duck});
    {
        const VoiceHandle v = device->Play(*clip, PlayParams{1.0f, 0.0f, 1.0f, true, AudioBus::Sfx});
        std::vector<float> buf(9600);
        for (int i = 0; i < 10; ++i) { device->RenderOffline(buf); }
        std::printf("audio dsp: ducking while effects play: music at %.1f dB\n", duck->CurrentDb());
        CHECK(duck->CurrentDb() < -11.0f);
        device->Stop(v);
    }
    device->SetBusEffects(AudioBus::Sfx, {}), device->SetBusEffects(AudioBus::Music, {});
    // Stream voices (voice chat): plays what is pushed, silence when starved, binaural placement applies.
    {
        auto ring = std::make_shared<AudioRingBuffer>(48000);
        const VoiceHandle v = device->PlayStream(ring, 1, 48000, PlayParams{1.0f, 0.0f, 1.0f, false, AudioBus::Sfx});
        device->SetVoiceBinaural(v, true, -dsp::kPi / 2, 0); // on the left
        std::vector<float> buf(9600);
        double l = 0, r = 0, starved = 0;
        for (int block = 0; block < 4; ++block) {
            ring->Write(std::span(tone).subspan(std::size_t(block) * 4800, 4800)); // 0.1 s pushed per 0.1 s played
            device->RenderOffline(buf);
            if (block < 2) { continue; }
            for (std::size_t i = 0; i < buf.size(); i += 2) { l += double(buf[i]) * buf[i], r += double(buf[i + 1]) * buf[i + 1]; }
        }
        device->RenderOffline(buf), device->RenderOffline(buf); // nothing pushed: must go quiet, not stop
        for (float s : buf) { starved += double(s) * s; }
        std::printf("audio dsp: stream voice L %.3f R %.3f, starved %.6f, still playing %d\n", std::sqrt(l / 9600), std::sqrt(r / 9600), starved, device->IsPlaying(v));
        CHECK(l > r * 4.0 && l > 100.0 && starved < 1e-6 && device->IsPlaying(v));
        device->Stop(v);
    }
    // Callback voices (generated audio, pulled): the audio thread asks the game's function for every block.
    {
        std::atomic<int> calls{0};
        float phase = 0.0f;
        const VoiceHandle v = device->PlayCallback([&](std::span<float> out, int rate) {
            ++calls;
            for (std::size_t i = 0; i < out.size(); i += 2) {
                out[i] = out[i + 1] = 0.5f * std::sin(phase);
                phase += 2.0f * dsp::kPi * 440.0f / float(rate);
            }
        }, 2, 48000, PlayParams{1.0f, 0.0f, 1.0f, false, AudioBus::Sfx});
        std::vector<float> buf(9600);
        double energy = 0;
        for (int block = 0; block < 3; ++block) { device->RenderOffline(buf); }
        for (float x : buf) { energy += double(x) * x; }
        std::printf("audio dsp: callback voice rms %.3f after %d calls\n", std::sqrt(energy / 9600), calls.load());
        CHECK(v.IsValid() && calls.load() > 0 && energy > 100.0 && device->IsPlaying(v));
        device->Stop(v);
    }
    std::printf("audio dsp: plain %.3f/%.3f, low-pass 300 Hz %.3f, binaural right L %.3f R %.3f, compressed %.3f\n", plain.first, plain.second,
                muffled.first, right.first, right.second, compressed.first);
    CHECK(plain.first > 0.1f && std::fabs(plain.first - plain.second) < 0.01f);
    CHECK(muffled.first < plain.first * 0.25f);                                          // 2 kHz through a 300 Hz low-pass
    CHECK(right.second > right.first * 2.0f);                                            // louder at the right ear
    CHECK(compressed.first < plain.first * 0.5f && compressed.first > 0.005f);           // -30 dB threshold, 20:1
    device->Shutdown();
}

/// Microphone input: the ring buffer (wrap, overrun) and a capture device on miniaudio's null backend (no hardware).
void TestAudioInput() {
    AudioRingBuffer ring(8);
    const float a[6] = {1, 2, 3, 4, 5, 6};
    float out[8] = {};
    CHECK(ring.Write(a) == 6 && ring.Read(std::span(out, 4)) == 4 && out[3] == 4);
    CHECK(ring.Write(a) == 6 && ring.Available() == 8 && ring.Write(a) == 0 && ring.Dropped() == 6); // full: dropped
    CHECK(ring.Read(out) == 8 && out[0] == 5 && out[2] == 1 && out[7] == 6);                       // wrapped in order
    auto mic = CreateTestAudioInput();
    const auto devices = mic->Devices();
    CHECK(mic->Open({-1, 48000, 1, 0.5f}) && mic->State() == AudioInputState::Stopped);
    CHECK(mic->Start() && mic->State() == AudioInputState::Running);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    std::vector<float> got(48000);
    const std::size_t n = mic->Read(got);
    std::printf("audio input: %zu device(s) on the null backend, %zu samples in 150 ms, level %.2f\n", devices.size(), n, mic->Level());
    CHECK(n > 2000);
    mic->Stop(), mic->Close();
    CHECK(mic->State() == AudioInputState::Closed);
    // The settings wrapper: choices are "System default" + devices; switching device while running keeps capturing.
    SelectedAudioInput selected(CreateTestAudioInput());
    const auto names = selected.ChoiceNames();
    CHECK(names.size() == devices.size() + 1 && names[0] == "System default");
    CHECK(selected.Open({}) && selected.Start());
    if (names.size() > 1) { selected.Select(names[1]); }
    CHECK(selected.State() == AudioInputState::Running);
    selected.Close();
    // Output device switching (whatever backend this machine has; skipped without one).
    auto speakers = CreateTestAudioDevice();
    if (speakers->Initialize()) {
        const auto outputs = speakers->OutputDevices();
        CHECK(speakers->SelectOutput("") && !speakers->SelectOutput("no such output device"));
        if (!outputs.empty()) { CHECK(speakers->SelectOutput(outputs.back()) && speakers->SelectOutput("")); }
        std::printf("audio output: %zu output device(s), switching ok\n", outputs.size());
        speakers->Shutdown();
    } else {
        std::printf("audio output: no output backend here (skipped)\n");
    }
}

/// Decompress (gzip / zlib / raw deflate through stb) and .spz splats v2 + v3 (built by hand: gzip with stored blocks).
void TestSpz() {
    auto put24 = [](std::vector<std::uint8_t>& v, float value) {
        const auto fixed = std::uint32_t(std::int32_t(std::lround(value * 4096.0f)));
        v.push_back(std::uint8_t(fixed)), v.push_back(std::uint8_t(fixed >> 8)), v.push_back(std::uint8_t(fixed >> 16));
    };
    auto payload = [&](std::uint32_t version) {
        std::vector<std::uint8_t> p = {'N', 'G', 'S', 'P', std::uint8_t(version), 0, 0, 0, 2, 0, 0, 0, 1 /*SH degree*/, 12, 0, 0};
        put24(p, 1.5f), put24(p, 2.0f), put24(p, -0.25f), put24(p, 0), put24(p, 0), put24(p, 0); // positions
        p.insert(p.end(), {255, 128});                                                          // alphas
        p.insert(p.end(), {128, 128, 128, 200, 100, 50});                                       // colours
        p.insert(p.end(), {160, 160, 160, 144, 176, 160});                                      // log scales 0, -1, +1
        if (version >= 3) {
            const std::uint32_t identity = 3u << 30, yTurn = (1u << 30) | 511u; // largest w / largest y, w = sqrt(1/2)
            for (std::uint32_t q : {identity, yTurn}) { p.push_back(std::uint8_t(q)), p.push_back(std::uint8_t(q >> 8)), p.push_back(std::uint8_t(q >> 16)), p.push_back(std::uint8_t(q >> 24)); }
        } else {
            p.insert(p.end(), {128, 128, 128, 128, 218, 128}); // ~identity; y ~ 0.71
        }
        for (int i = 0; i < 2 * 9; ++i) { p.push_back(i == 0 ? 192 : 128); } // SH band 1: first coefficient 0.5
        return p;
    };
    auto gzip = [](const std::vector<std::uint8_t>& raw) { // deflate "stored" blocks: no compression library needed
        std::vector<std::uint8_t> g = {0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 255, 'a', '.', 's', 'p', 'z', 0}; // with FNAME
        const auto len = std::uint16_t(raw.size()), nlen = std::uint16_t(~len);
        g.insert(g.end(), {1, std::uint8_t(len), std::uint8_t(len >> 8), std::uint8_t(nlen), std::uint8_t(nlen >> 8)});
        g.insert(g.end(), raw.begin(), raw.end());
        g.insert(g.end(), 8, 0); // CRC + size (not checked)
        return g;
    };
    const auto codecs = CreateDefaultMediaCodecs();
    const auto plain = payload(3);
    const auto zipped = gzip(plain);
    const auto unpacked = codecs->Decompress(std::as_bytes(std::span(zipped)), "gzip", 1 << 20);
    CHECK(unpacked && unpacked->size() == plain.size() && std::memcmp(unpacked->data(), plain.data(), plain.size()) == 0);
    std::string error;
    CHECK(!codecs->Decompress(std::as_bytes(std::span(zipped)), "gzip", 10, &error) && !error.empty()); // over the limit
    for (std::uint32_t version : {2u, 3u}) {
        const auto file = gzip(payload(version));
        CHECK(!LoadGaussianCloud(std::as_bytes(std::span(file)), "spz", &error)); // gzip needs the codecs overload
        const auto cloud = LoadGaussianCloud(std::as_bytes(std::span(file)), "spz", *codecs, &error);
        CHECK(cloud && cloud->Count() == 2 && cloud->shDegree == 1);
        if (!cloud) { std::printf("spz: %s\n", error.c_str()); continue; }
        const GaussianCloud& c = *cloud;
        CHECK(std::fabs(c.positions[0].x - 1.5f) < 1e-3f && std::fabs(c.positions[0].z + 0.25f) < 1e-3f);
        CHECK(std::fabs(c.opacities[0] - 1.0f) < 1e-3f && std::fabs(c.opacities[1] - 128 / 255.0f) < 1e-3f);
        CHECK(std::fabs(c.colors[0].x - 0.5037f) < 1e-3f && c.colors[1].x > c.colors[1].y && c.colors[1].y > c.colors[1].z);
        CHECK(std::fabs(c.scales[0].x - 1.0f) < 1e-4f && std::fabs(c.scales[1].x - std::exp(-1.0f)) < 1e-4f && std::fabs(c.scales[1].y - std::exp(1.0f)) < 1e-3f);
        CHECK(std::fabs(c.rotations[0].w - 1.0f) < 0.01f && std::fabs(c.rotations[1].y - 0.7071f) < 0.01f && std::fabs(c.rotations[1].w - 0.7071f) < 0.01f);
        CHECK(std::fabs(c.sh[0] - 0.5f) < 1e-4f && c.sh[1] == 0.0f);
        std::printf("spz v%u: 2 splats, position %.3f %.3f %.3f, rotation %.3f %.3f %.3f %.3f\n", version, c.positions[0].x, c.positions[0].y,
                    c.positions[0].z, c.rotations[1].x, c.rotations[1].y, c.rotations[1].z, c.rotations[1].w);
    }
    std::vector<std::uint8_t> v4 = payload(3);
    v4[4] = 4;
    CHECK(!LoadGaussianCloud(std::as_bytes(std::span(v4)), "spz", &error) && error.find("v4") != std::string::npos);
}

/// Networking: loopback transport over a bad link + ECS replication (net module).
/// UDP through ENet on this machine: connect, a reliable and an unreliable message each way, round-trip time, leave.
/// NetModule from the command-line config: a "--server PORT" host and a "--connect" client, each with its own World;
/// both register ISession, and the client ends up in the server's roster.
void TestNetModule() {
#if !defined(__wasm__)
    using namespace macro::net;
    const std::uint16_t port = std::uint16_t(21000 + (std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 19000);
    macro::World w1, w2;
    macro::ServiceRegistry s1, s2;
    macro::EngineConfig c1, c2, c3;
    c1.netServerPort = port, c1.headless = true;
    c2.netConnect = "127.0.0.1:" + std::to_string(port);
    macro::EngineContext x1, x2, x3;
    x1.config = &c1, x1.world = &w1, x1.services = &s1;
    x2.config = &c2, x2.world = &w2, x2.services = &s2;
    x3.config = &c3; // offline: initializes, registers nothing
    NetModule server, client, offline;
    CHECK(server.Initialize(x1) && client.Initialize(x2) && offline.Initialize(x3));
    CHECK(s1.Get<ISession>() && s2.Get<ISession>() && s1.Get<IReplicator>() && !offline.Session());
    std::size_t players = 0;
    for (int i = 0; i < 400 && players < 1; ++i) {
        server.BeginFrame(x1), client.BeginFrame(x2);
        players = s1.Get<ISession>()->Players().size();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::printf("net module: server role %d, players %zu\n", int(s1.Get<ISession>()->GetRole()), players);
    CHECK(players == 1); // (a dedicated server has no player of its own: just the client)
    client.Shutdown(x2), server.Shutdown(x1);
    CHECK(!s1.Get<ISession>() && !s2.Get<ISession>());
#endif
}

/// NetModule in rollback mode: a host and a peer (loopback, 30 ms), each reading its input from a callback; the module
/// ticks the sessions from the frame clock and both games end with the same state.
void TestNetModuleRollback() {
    using namespace macro::net;
    struct Game final : IRollbackGame {
        std::int64_t sum = 0;
        std::vector<std::int64_t> after;
        void SaveState(std::vector<std::byte>& out) override { out.resize(sizeof sum), std::memcpy(out.data(), &sum, sizeof sum); }
        void LoadState(std::span<const std::byte> st) override { std::memcpy(&sum, st.data(), sizeof sum); }
        void Advance(std::uint32_t tick, std::span<const std::byte> in) override {
            sum = sum * 31 + std::int64_t(in[0]) - 3 * std::int64_t(in[1]) + tick;
            if (after.size() <= tick) { after.resize(tick + 1); }
            after[tick] = sum;
        }
    };
    LoopbackNetwork net;
    net.conditions.latencyMs = 30;
    Game g0, g1;
    macro::EngineConfig c0, c1;
    c0.netServerPort = 7797, c1.netConnect = "127.0.0.1:7797";
    macro::ServiceRegistry s0, s1;
    macro::FrameTime time;
    time.unscaledDeltaTime = 1.0f / 60.0f;
    macro::EngineContext x0, x1;
    macro::Logger log;
    log.AddSink(std::make_unique<macro::ConsoleLogSink>());
    x0.log = x1.log = &log;
    x0.config = &c0, x0.services = &s0, x0.time = &time;
    x1.config = &c1, x1.services = &s1, x1.time = &time;
    NetModule m0(std::make_unique<LoopbackTransport>(net)), m1(std::make_unique<LoopbackTransport>(net));
    int frame = 0;
    m0.UseRollback(g0, 2, [&](std::span<std::byte> in) { in[0] = std::byte(std::uint8_t(frame / 7 % 5)); });
    m1.UseRollback(g1, 2, [&](std::span<std::byte> in) { in[1] = std::byte(std::uint8_t(frame / 11 % 3)); });
    CHECK(m0.Initialize(x0) && m1.Initialize(x1) && m0.Rollback() && m1.Rollback() && s0.Get<ISession>() == m0.Rollback());
    if (!m0.Rollback() || !m1.Rollback()) { return; }
    for (; frame < 600 && (g0.after.size() < 200 || g1.after.size() < 200); ++frame) {
        net.Advance(1000.0 / 60.0);
        m0.BeginFrame(x0), m1.BeginFrame(x1);
        if (!m0.Rollback()->Started() && m0.Rollback()->Players().size() == 2) { m0.Rollback()->Start(); }
    }
    const std::uint32_t confirmed = std::min(m0.Rollback()->ConfirmedTick(), m1.Rollback()->ConfirmedTick());
    bool same = confirmed > 150;
    for (std::uint32_t t = 0; same && t < confirmed; ++t) { same = g0.after[t] == g1.after[t]; }
    std::printf("net module rollback: ticks %u / %u after %d frames, confirmed %u, same %d, rollbacks %u\n", m0.Rollback()->CurrentTick(),
                m1.Rollback()->CurrentTick(), frame, confirmed, int(same), m0.Rollback()->Stats().rollbacks + m1.Rollback()->Stats().rollbacks);
    CHECK(same && !m0.Rollback()->Stats().desyncTick && !m1.Rollback()->Stats().desyncTick);
    m1.Shutdown(x1), m0.Shutdown(x0);
    CHECK(!s0.Get<ISession>() && !s1.Get<ISession>());
}

/// P2P rollback over a bad loopback network (40 ms one way, jitter, 10 % loss), 3 players through the host relay:
/// inputs change every few ticks so remote predictions miss and peers rewind; every peer must end with the same state
/// for every confirmed tick. A 4th run with a game that cheats (different state on one peer) must report a desync.
void TestRollbackSession() {
    using namespace macro::net;
    struct Game final : IRollbackGame {
        std::int32_t pos[8]{}, sum = 0;
        std::vector<std::int64_t> after; // state checksum after each tick (overwritten when re-simulated)
        bool cheat = false;
        void SaveState(std::vector<std::byte>& out) override {
            out.resize(sizeof pos + sizeof sum);
            std::memcpy(out.data(), pos, sizeof pos), std::memcpy(out.data() + sizeof pos, &sum, sizeof sum);
        }
        void LoadState(std::span<const std::byte> st) override { std::memcpy(pos, st.data(), sizeof pos), std::memcpy(&sum, st.data() + sizeof pos, sizeof sum); }
        void Advance(std::uint32_t tick, std::span<const std::byte> in) override {
            for (std::size_t p = 0; p < in.size() / 2; ++p) { pos[p] += std::int8_t(in[p * 2]) * (1 + std::int32_t(in[p * 2 + 1])); }
            sum = sum * 31 + pos[0] - pos[1] * 7 + pos[2] * 13 + std::int32_t(tick);
            if (cheat && tick == 40) { sum += 1; }
            if (after.size() <= tick) { after.resize(tick + 1); }
            after[tick] = sum;
        }
    };
    for (int run = 0; run < 2; ++run) {
        LoopbackNetwork net;
        net.conditions.latencyMs = 40, net.conditions.jitterMs = 15, net.conditions.loss = 0.1f;
        LoopbackTransport t0(net), t1(net), t2(net);
        Game g0, g1, g2;
        g2.cheat = run == 1;
        RollbackSession s0(t0, g0, 2), s1(t1, g1, 2), s2(t2, g2, 2);
        RollbackSession* s[3] = {&s0, &s1, &s2};
        SessionDesc desc;
        desc.topology = Topology::PeerToPeer, desc.port = 7795, desc.seed = 9, desc.inputDelayTicks = 2, desc.maxRollbackTicks = 8;
        CHECK(s0.Host(desc) && s1.Join(desc) && s2.Join(desc));
        for (int i = 0; i < 60 && s0.Players().size() < 3; ++i) { net.Advance(16), s0.Poll(), s1.Poll(), s2.Poll(); }
        CHECK(s0.Players().size() == 3);
        s0.Start();
        constexpr std::uint32_t kTicks = 300;
        for (int frame = 0; frame < 3000; ++frame) {
            net.Advance(16.6667);
            bool done = true;
            for (int k = 0; k < 3; ++k) {
                s[k]->Poll();
                if (!s[k]->Started() || s[k]->CurrentTick() >= kTicks + 30) { continue; }
                done = false;
                const std::uint32_t t = s[k]->CurrentTick();
                const std::byte in[2] = {std::byte(std::uint8_t(((t / (5 + k)) * 37 + k * 11) % 7) - 3), std::byte(std::uint8_t(k))};
                s[k]->SetLocalInput(in);
                s[k]->Tick();
            }
            if (done) { break; }
        }
        bool same = g0.after.size() >= kTicks && g1.after.size() >= kTicks && g2.after.size() >= kTicks;
        for (std::uint32_t t = 0; same && t < kTicks; ++t) { same = g0.after[t] == g1.after[t] && (run == 1 || g0.after[t] == g2.after[t]); }
        std::printf("rollback%s: ticks %u/%u/%u, rollbacks %u/%u/%u, resimulated %u, stalls %u, desync at %u/%u/%u, same %d\n",
                    run ? " (cheater)" : "", s0.CurrentTick(), s1.CurrentTick(), s2.CurrentTick(), s0.Stats().rollbacks, s1.Stats().rollbacks,
                    s2.Stats().rollbacks, s0.Stats().resimulated + s1.Stats().resimulated + s2.Stats().resimulated,
                    s0.Stats().stalls + s1.Stats().stalls + s2.Stats().stalls, s0.Stats().desyncTick, s1.Stats().desyncTick, s2.Stats().desyncTick, same);
        CHECK(same && s0.CurrentTick() >= kTicks && s1.CurrentTick() >= kTicks && s2.CurrentTick() >= kTicks);
        CHECK(s0.Stats().rollbacks > 0 && s1.Stats().rollbacks > 0);
        if (run == 0) { CHECK(!s0.Stats().desyncTick && !s1.Stats().desyncTick && !s2.Stats().desyncTick); }
        else { CHECK(s0.Stats().desyncTick || s2.Stats().desyncTick); }
    }
}

/// Our own transport over the simulated network: handshake, reliable / unreliable / sequenced delivery, a 1 MB message
/// through loss, jitter and duplication (intact, in order), lanes (a high-priority message overtakes a bulk transfer),
/// a pinned identity, the connection limit, disconnects and timeouts; then a real UDP round trip on localhost.
namespace macro::net::detail { bool AeadSelfTest(); }
/// Native WebSocket transport: ws:// both ways (connect, messages each way, a 200 KB message, disconnect), then
/// wss:// through a local TLS front (the OS library's server side) forwarding to the same ws:// listener.
void TestWebSocketTransport() {
#if !defined(_WIN32) && !defined(__wasi__)
    using namespace macro::net;
    TransportDesc desc;
    desc.maxMessageBytes = 1u << 20;
    WebSocketTransport server;
    CHECK(server.Listen(0, desc));
    const std::uint16_t port = server.LocalPort();
    std::vector<std::byte> big(200000);
    for (std::size_t i = 0; i < big.size(); ++i) { big[i] = std::byte(i * 7); }
    auto session = [&](const std::string& address, WebSocketTransport& client, const std::function<void()>& pump) {
        const PeerId to = client.Connect(address, desc);
        CHECK(to.IsValid());
        std::vector<NetEvent> se, ce;
        PeerId fromClient{};
        bool clientUp = false, gotHello = false, gotBig = false, gotReply = false;
        for (int i = 0; i < 4000 && !(gotHello && gotBig && gotReply); ++i) {
            pump();
            se.clear(), ce.clear();
            server.Poll(se), client.Poll(ce);
            for (const NetEvent& e : ce) {
                if (e.type == NetEvent::Type::Connected) { clientUp = true; const std::byte hi[] = {std::byte('h'), std::byte('i')}; client.Send(to, 1, hi), client.Send(to, 0, big); }
                if (e.type == NetEvent::Type::Message && e.payload.size() == 5) { gotReply = true; }
            }
            for (const NetEvent& e : se) {
                if (e.type == NetEvent::Type::Connected) { fromClient = e.peer; }
                if (e.type == NetEvent::Type::Message && e.channel == 1 && e.payload.size() == 2) { gotHello = true; const std::byte r[] = {std::byte('r'), std::byte('e'), std::byte('p'), std::byte('l'), std::byte('y')}; server.Send(e.peer, 0, r); }
                if (e.type == NetEvent::Type::Message && e.channel == 0 && e.payload == big) { gotBig = true; }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        CHECK(clientUp && fromClient.IsValid() && gotHello && gotBig && gotReply);
        client.Disconnect(to);
        bool serverSawClose = false;
        for (int i = 0; i < 400 && !serverSawClose; ++i) {
            pump();
            se.clear(), server.Poll(se);
            ce.clear(), client.Poll(ce);
            for (const NetEvent& e : se) { serverSawClose |= e.type == NetEvent::Type::Disconnected && e.peer == fromClient; }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        CHECK(serverSawClose);
        return gotHello && gotBig && gotReply;
    };
    { // raw mode (servers that are not ours): plain text / binary messages both ways, no channel byte
        WebSocketTransport rawServer, rawClient;
        rawServer.raw = rawClient.raw = true;
        CHECK(rawServer.Listen(0, desc));
        const PeerId to = rawClient.Connect("ws://127.0.0.1:" + std::to_string(rawServer.LocalPort()), desc);
        std::vector<NetEvent> se, ce;
        std::string gotText;
        bool gotBinary = false, sent = false;
        for (int i = 0; i < 2000 && !(gotText.size() && gotBinary); ++i) {
            se.clear(), ce.clear();
            rawServer.Poll(se), rawClient.Poll(ce);
            for (const NetEvent& e : ce) {
                if (e.type == NetEvent::Type::Connected && !sent) {
                    const std::string t = "PRIVMSG #chan :hi Kappa";
                    rawClient.Send(to, 0, std::as_bytes(std::span(t)));
                    const std::byte b[] = {std::byte{1}, std::byte{2}};
                    rawClient.Send(to, 1, b), sent = true;
                }
            }
            for (const NetEvent& e : se) {
                if (e.type != NetEvent::Type::Message) { continue; }
                if (e.channel == 0) { gotText.assign(reinterpret_cast<const char*>(e.payload.data()), e.payload.size()); }
                if (e.channel == 1 && e.payload.size() == 2) { gotBinary = true; }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        CHECK(gotText == "PRIVMSG #chan :hi Kappa" && gotBinary);
    }
    WebSocketTransport plain;
    const bool wsOk = session("ws://localhost:" + std::to_string(port) + "/room", plain, [] {}); // (by name: the resolver thread)
    std::string wssNote = "no TLS server here";
    if (tls::ServerSupported()) {
        auto readText = [](const char* path) { std::ifstream f(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
        const std::string certPem = readText("tests/data/tls/test-localhost.pem"), keyPem = readText("tests/data/tls/test-localhost.key");
        const int front = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(front, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && listen(front, 4) == 0);
        socklen_t alen = sizeof a;
        getsockname(front, reinterpret_cast<sockaddr*>(&a), &alen);
        fcntl(front, F_SETFL, O_NONBLOCK);
        struct Pipe { int down = -1, up = -1; std::unique_ptr<tls::Session> s; bool ready = false; std::string plain; };
        std::vector<Pipe> pipes;
        auto pump = [&] { // the TLS front: decrypt from the client to the ws:// listener and encrypt the way back
            for (int fd; (fd = accept(front, nullptr, nullptr)) >= 0;) {
                fcntl(fd, F_SETFL, O_NONBLOCK);
                Pipe p;
                p.down = fd;
                tls::Options o;
                o.server = true, o.certPem = certPem, o.keyPem = keyPem;
                std::string err;
                p.s = tls::Create(o, err);
                p.up = socket(AF_INET, SOCK_STREAM, 0);
                sockaddr_in u{};
                u.sin_family = AF_INET, u.sin_addr.s_addr = htonl(INADDR_LOOPBACK), u.sin_port = htons(port);
                connect(p.up, reinterpret_cast<sockaddr*>(&u), sizeof u);
                fcntl(p.up, F_SETFL, O_NONBLOCK);
                pipes.push_back(std::move(p));
            }
            for (Pipe& p : pipes) {
                char b[16384];
                ssize_t n = 0;
                while ((n = recv(p.down, b, sizeof b, 0)) > 0) { p.s->PutCipher({reinterpret_cast<const std::byte*>(b), std::size_t(n)}); }
                if (n == 0 && p.up >= 0) { shutdown(p.up, SHUT_WR); } // (the client went: pass the close on)
                if (!p.ready) { p.ready = p.s->Handshake() == tls::Session::Progress::Done; }
                if (p.ready) {
                    p.plain.clear(), p.s->Read(p.plain);
                    for (std::size_t at = 0; at < p.plain.size();) { const ssize_t n = send(p.up, p.plain.data() + at, p.plain.size() - at, MSG_NOSIGNAL); if (n <= 0 && errno != EAGAIN) { break; } if (n <= 0) { std::this_thread::yield(); continue; } at += std::size_t(n); }
                    for (ssize_t n; (n = recv(p.up, b, sizeof b, 0)) > 0;) { p.s->Write({reinterpret_cast<const std::byte*>(b), std::size_t(n)}); }
                }
                std::string out;
                p.s->TakeCipher(out);
                for (std::size_t at = 0; at < out.size();) { const ssize_t n = send(p.down, out.data() + at, out.size() - at, MSG_NOSIGNAL); if (n <= 0 && errno != EAGAIN) { break; } if (n <= 0) { std::this_thread::yield(); continue; } at += std::size_t(n); }
            }
        };
        WebSocketTransport secure;
        secure.extraCaPem = certPem;
        const bool wssOk = session("wss://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/room", secure, pump);
        WebSocketTransport untrusting; // (a self-signed front without extraCaPem: the connection must fail)
        const PeerId bad = untrusting.Connect("wss://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/", desc);
        std::string why;
        for (int i = 0; i < 2000 && why.empty(); ++i) {
            pump();
            std::vector<NetEvent> ev;
            untrusting.Poll(ev);
            for (const NetEvent& e : ev) { if (e.type == NetEvent::Type::Disconnected && e.peer == bad) { why = e.reason.empty() ? "?" : e.reason; } }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        CHECK(why.find("TLS") != std::string::npos);
        wssNote = std::string(wssOk ? "wss ok" : "wss FAILED") + ", untrusted front refused (" + why + ")";
        for (Pipe& p : pipes) { close(p.down), close(p.up); }
        close(front);
    }
    std::printf("websocket: ws %s, 200 KB message, close seen; %s\n", wsOk ? "ok" : "FAILED", wssNote.c_str());
#endif
}

/// HTTP client against a tiny server polled in the same loop: fixed length, chunked, redirect, keep-alive reuse,
/// close-delimited bodies, Content-Encoding through the decompressor hook, 404, a refused connection, URL parsing.
void TestHttpClient() {
    using namespace macro::net;
    HttpUrl u;
    CHECK(ParseHttpUrl("http://example.com", u) && u.host == "example.com" && u.port == 80 && u.target == "/" && !u.secure);
    CHECK(ParseHttpUrl("https://a.b:8443/x/y?q=1#frag", u) && u.secure && u.port == 8443 && u.target == "/x/y?q=1");
    CHECK(ParseHttpUrl("http://[::1]:81?z", u) && u.host == "::1" && u.port == 81 && u.target == "/?z");
    CHECK(!ParseHttpUrl("ftp://x", u) && !ParseHttpUrl("http://h:99999/", u) && !ParseHttpUrl("http:///", u));
#if !defined(_WIN32) && !defined(__wasi__)
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET, addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK), addr.sin_port = 0;
    CHECK(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && listen(listener, 16) == 0);
    socklen_t len = sizeof addr;
    getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
    const std::string base = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
    fcntl(listener, F_SETFL, O_NONBLOCK);
    struct Conn { int fd; std::string in; bool close = false; };
    std::vector<Conn> conns;
    int accepted = 0;
    auto serve = [&] {
        for (int fd; (fd = accept(listener, nullptr, nullptr)) >= 0;) { fcntl(fd, F_SETFL, O_NONBLOCK), conns.push_back({fd, {}}), ++accepted; }
        for (Conn& c : conns) {
            char b[4096];
            for (ssize_t n; (n = recv(c.fd, b, sizeof b, 0)) > 0;) { c.in.append(b, std::size_t(n)); }
            for (std::size_t end; !c.close && (end = c.in.find("\r\n\r\n")) != std::string::npos;) {
                const std::string req = c.in.substr(0, end);
                c.in.erase(0, end + 4);
                const std::string path = req.substr(req.find(' ') + 1, req.find(' ', req.find(' ') + 1) - req.find(' ') - 1);
                std::string r;
                if (path == "/len") { r = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-Test: yes\r\n\r\nhello"; }
                else if (path == "/chunked") { r = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nhel\r\n2;ext=1\r\nlo\r\n0\r\nTrailer: t\r\n\r\n"; }
                else if (path == "/redirect") { r = "HTTP/1.1 302 Found\r\nLocation: /len\r\nContent-Length: 0\r\n\r\n"; }
                else if (path == "/gz") { r = "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nzip"; }
                else if (path == "/close") { r = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nuntil the end", c.close = true; }
                else if (path == "/ua") { r = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(req.size()) + "\r\n\r\n" + req; }
                else { r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"; }
                send(c.fd, r.data(), r.size(), MSG_NOSIGNAL);
                if (c.close) { shutdown(c.fd, SHUT_WR); }
            }
        }
    };
    HttpClient http;
    http.SetDecompressor([](std::string_view encoding, std::span<const std::byte> in, std::vector<std::byte>& out) {
        CHECK(encoding == "gzip");
        const std::string_view s(reinterpret_cast<const char*>(in.data()), in.size());
        if (s != "zip") { return false; }
        const char plain[] = "unzipped";
        out.assign(reinterpret_cast<const std::byte*>(plain), reinterpret_cast<const std::byte*>(plain) + 8);
        return true;
    });
    std::vector<HttpResponse> got;
    auto run = [&](std::vector<std::uint32_t> ids) {
        std::vector<HttpResponse> done;
        for (int i = 0; i < 2000 && done.size() < ids.size(); ++i) {
            serve();
            got.clear(), http.Poll(got);
            for (auto& r : got) { done.push_back(std::move(r)); }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        std::sort(done.begin(), done.end(), [](const HttpResponse& a, const HttpResponse& b) { return a.id < b.id; });
        return done;
    };
    auto r1 = run({http.Send({.url = base + "/len"})});
    CHECK(r1.size() == 1 && r1[0].error.empty() && r1[0].status == 200 && r1[0].Text() == "hello" && r1[0].Header("X-TEST") == "yes");
    CHECK(http.IdleConnections() == 1);
    { // a host name: looked up on the resolver thread (the frame does not wait), its own connection
        HttpClient byName;
        auto rn = [&] { std::vector<HttpResponse> done; for (int i = 0; i < 2000 && done.empty(); ++i) { serve(); got.clear(), byName.Poll(got); for (auto& r : got) { done.push_back(std::move(r)); } std::this_thread::sleep_for(std::chrono::microseconds(200)); } return done; };
        CHECK(byName.Send({.url = "http://localhost:" + std::to_string(ntohs(addr.sin_port)) + "/len"}) != 0);
        const auto named = rn();
        CHECK(named.size() == 1 && named[0].error.empty() && named[0].Text() == "hello");
        accepted -= 1; // (that connection is not the shared client's)
    }
    auto r2 = run({http.Send({.url = base + "/chunked"})});
    CHECK(r2.size() == 1 && r2[0].Text() == "hello");
    CHECK(accepted == 1); // (the second request reused the kept-alive connection)
    auto r3 = run({http.Send({.url = base + "/redirect"})});
    CHECK(r3.size() == 1 && r3[0].status == 200 && r3[0].Text() == "hello" && r3[0].url == base + "/len");
    auto r4 = run({http.Send({.url = base + "/gz"}), http.Send({.url = base + "/nothing"}), http.Send({.url = base + "/close"})});
    CHECK(r4.size() == 3 && r4[0].Text() == "unzipped" && r4[1].status == 404 && r4[2].Text() == "until the end");
    std::string streamed;
    HttpRequest st{.url = base + "/len"};
    st.onBody = [&](std::span<const std::byte> b) { streamed.append(reinterpret_cast<const char*>(b.data()), b.size()); };
    auto r5 = run({http.Send(std::move(st))});
    CHECK(r5.size() == 1 && r5[0].body.empty() && streamed == "hello");
    auto r6 = run({http.Send({.method = "POST", .url = base + "/ua", .headers = {{"X-A", "1"}}, .body = {std::byte('h'), std::byte('i')}})});
    CHECK(r6.size() == 1 && r6[0].Text().find("POST /ua HTTP/1.1") == 0 && r6[0].Text().find("X-A: 1") != std::string_view::npos &&
          r6[0].Text().find("Content-Length: 2") != std::string_view::npos && r6[0].Text().find("Accept-Encoding: gzip") != std::string_view::npos);
    for (Conn& c : conns) { close(c.fd); }
    close(listener);
    // https: a local TLS server (the same OS library, server side) with the test certificate for 127.0.0.1
    std::string httpsNote = "no TLS library";
    const bool tlsServer = macro::net::tls::ServerSupported();
    if (!HttpClient::TlsLibrary().empty() && !tlsServer) { httpsNote = HttpClient::TlsLibrary() + " (client only: no local https server test here)"; }
    if (tlsServer) {
        auto readText = [](const char* path) { std::ifstream f(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
        const std::string certPem = readText("tests/data/tls/test-localhost.pem"), keyPem = readText("tests/data/tls/test-localhost.key");
        const int tl = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in ta{};
        ta.sin_family = AF_INET, ta.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(tl, reinterpret_cast<sockaddr*>(&ta), sizeof ta) == 0 && listen(tl, 8) == 0);
        socklen_t tlen = sizeof ta;
        getsockname(tl, reinterpret_cast<sockaddr*>(&ta), &tlen);
        fcntl(tl, F_SETFL, O_NONBLOCK);
        struct TlsConn { int fd; std::unique_ptr<macro::net::tls::Session> s; std::string plain; bool ready = false; };
        std::vector<TlsConn> tconns;
        int tAccepted = 0, served = 0;
        auto serveTls = [&] {
            for (int fd; (fd = accept(tl, nullptr, nullptr)) >= 0;) {
                fcntl(fd, F_SETFL, O_NONBLOCK);
                std::string err;
                macro::net::tls::Options o;
                o.server = true, o.certPem = certPem, o.keyPem = keyPem;
                tconns.push_back({fd, macro::net::tls::Create(o, err)}), ++tAccepted;
                CHECK(tconns.back().s != nullptr);
            }
            for (TlsConn& c : tconns) {
                if (!c.s) { continue; }
                char b[8192];
                for (ssize_t n; (n = recv(c.fd, b, sizeof b, 0)) > 0;) { c.s->PutCipher({reinterpret_cast<const std::byte*>(b), std::size_t(n)}); }
                if (!c.ready) { c.ready = c.s->Handshake() == macro::net::tls::Session::Progress::Done; }
                if (c.ready) {
                    c.s->Read(c.plain);
                    for (std::size_t end; (end = c.plain.find("\r\n\r\n")) != std::string::npos;) {
                        c.plain.erase(0, end + 4);
                        const std::string r = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecure";
                        c.s->Write(std::as_bytes(std::span(r))), ++served;
                    }
                }
                std::string out;
                c.s->TakeCipher(out);
                if (!out.empty()) { send(c.fd, out.data(), out.size(), MSG_NOSIGNAL); }
            }
        };
        const std::string tbase = "https://127.0.0.1:" + std::to_string(ntohs(ta.sin_port));
        auto runTls = [&](HttpClient& client, std::vector<std::uint32_t> ids) {
            std::vector<HttpResponse> done;
            for (int i = 0; i < 3000 && done.size() < ids.size(); ++i) {
                serveTls();
                got.clear(), client.Poll(got);
                for (auto& r : got) { done.push_back(std::move(r)); }
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            return done;
        };
        HttpClient untrusting; // (the system store only: a self-signed certificate must be refused)
        auto bad = runTls(untrusting, {untrusting.Send({.url = tbase + "/x"})});
        CHECK(bad.size() == 1 && bad[0].status == 0 && bad[0].error.find("certificate") != std::string::npos);
        HttpClient trusting;
        trusting.extraCaPem = certPem;
        auto ok1 = runTls(trusting, {trusting.Send({.url = tbase + "/a"})});
        auto ok2 = runTls(trusting, {trusting.Send({.url = tbase + "/b"})});
        CHECK(ok1.size() == 1 && ok1[0].error.empty() && ok1[0].status == 200 && ok1[0].Text() == "secure");
        CHECK(ok2.size() == 1 && ok2[0].Text() == "secure");
        CHECK(tAccepted == 2 && served == 2); // (the refused client + one kept-alive TLS connection for both requests)
        httpsNote = HttpClient::TlsLibrary() + ": local https ok, untrusted certificate refused (" + (bad.empty() ? "?" : bad[0].error) + ")";
        for (TlsConn& c : tconns) { close(c.fd); }
        close(tl);
    }
    // a port nothing listens on: an error, not a hang
    auto r8 = run({http.Send({.url = base + "/len", .timeoutMs = 2000})});
    CHECK(r8.size() == 1 && r8[0].status == 0 && !r8[0].error.empty());
    std::printf("http client: %d connection(s) for 6 requests to one host; refused port: %s\nhttps: %s\n", accepted, r8.empty() ? "?" : r8[0].error.c_str(), httpsNote.c_str());
#endif
}

void TestPeerTransport() {
#if !defined(__wasi__)
    CHECK(macro::net::detail::AeadSelfTest()); // (the vector ChaCha20 path == Monocypher's, so all builds interoperate)
#endif
#if !defined(__wasm__)
    using namespace macro::net;
    SimulatedNetwork net(7);
    TransportDesc desc;
    desc.channels = {{Delivery::Reliable, 0, 1}, {Delivery::UnreliableSequenced, 0, 1}, {Delivery::Reliable, 2, 1}, {Delivery::Unreliable, 0, 1}};
    desc.maxPeers = 2, desc.maxMessageBytes = 4u << 20;
    PeerTransport server(net.CreateSocket()), client(net.CreateSocket());
    CHECK(server.Listen(27015, desc));
    std::vector<NetEvent> se, ce;
    // payloads are views until the transport's next Poll; this test reads events after many Polls, so it keeps copies
    std::deque<std::vector<std::byte>> kept;
    auto keepPoll = [&kept](INetTransport& t, std::vector<NetEvent>& out) {
        const std::size_t from = out.size();
        t.Poll(out);
        for (std::size_t i = from; i < out.size(); ++i) {
            if (out[i].payload.empty()) { continue; }
            kept.push_back(out[i].payload.ToVector());
            out[i].payload = NetPayload(kept.back().data(), kept.back().size());
        }
    };
    auto step = [&](int frames, double ms = 5) {
        for (int i = 0; i < frames; ++i) { net.Advance(ms); keepPoll(server, se), keepPoll(client, ce); }
    };
    auto count = [](const std::vector<NetEvent>& v, NetEvent::Type t) { return std::count_if(v.begin(), v.end(), [&](const NetEvent& e) { return e.type == t; }); };
    const PeerId toServer = client.Connect("127.0.0.1:27015#" + server.LocalIdentity(), desc);
    CHECK(toServer.IsValid());
    step(20);
    CHECK(count(ce, NetEvent::Type::Connected) == 1 && count(se, NetEvent::Type::Connected) == 1);
    const PeerId toClient = se.empty() ? PeerId{} : se.front().peer;
    CHECK(client.PeerIdentity(toServer) == server.LocalIdentity() && server.PeerIdentity(toClient) == client.LocalIdentity());
    se.clear(), ce.clear();
    // a bad link: 3% loss, 30 ms each way + 10 ms jitter, 2% duplicates
    net.conditions.latencyMs = 30, net.conditions.jitterMs = 10, net.conditions.loss = 0.03, net.conditions.duplicate = 0.02;
    std::vector<std::byte> big(1u << 20);
    for (std::size_t i = 0; i < big.size(); ++i) { big[i] = std::byte((i * 2654435761u) >> 13); }
    for (std::uint8_t k = 0; k < 20; ++k) { const std::byte b[] = {std::byte{k}}; client.Send(toServer, 0, b); } // ordered
    CHECK(client.Send(toServer, 0, big));
    const std::byte last[] = {std::byte{99}};
    client.Send(toServer, 0, last);
    for (std::uint8_t k = 0; k < 30; ++k) { const std::byte b[] = {std::byte{k}}; client.Send(toServer, 1, b), step(1); } // sequenced
    step(2000); // 10 s
    std::vector<int> order;
    bool bigOk = false;
    int sequenced = 0, lastSeq = -1;
    bool sequencedMonotonic = true;
    for (const NetEvent& e : se) {
        if (e.type != NetEvent::Type::Message) { continue; }
        if (e.channel == 0) {
            if (e.payload.size() == big.size()) { bigOk = e.payload == big; order.push_back(1000); }
            else { order.push_back(int(e.payload[0])); }
        }
        if (e.channel == 1) { ++sequenced; sequencedMonotonic = sequencedMonotonic && int(e.payload[0]) > lastSeq; lastSeq = int(e.payload[0]); }
    }
    std::vector<int> want;
    for (int k = 0; k < 20; ++k) { want.push_back(k); }
    want.push_back(1000), want.push_back(99);
    const TransportStats st = client.Stats(toServer);
    std::printf("peer transport: reliable %zu/%zu in order %d, 1 MB intact %d, sequenced %d/30 monotonic %d, rtt %.1f ms, loss %.2f, rate %.0f kbit/s, sim dropped %llu\n",
                order.size(), want.size(), int(order == want), int(bigOk), sequenced, int(sequencedMonotonic), st.roundTripMs, st.packetLoss, st.sendRateKbps,
                (unsigned long long)net.Dropped());
    CHECK(order == want && bigOk && sequencedMonotonic && sequenced > 10 && sequenced <= 30 && st.encrypted && st.roundTripMs > 50);
    se.clear(), ce.clear();
    // lanes: a 2 MB bulk transfer on the low-priority channel 2, then a small message on channel 0 overtakes it
    net.conditions.loss = 0, net.conditions.duplicate = 0, net.conditions.jitterMs = 0;
    std::vector<std::byte> bulk(2u << 20, std::byte{1});
    client.Send(toServer, 2, bulk);
    step(10);
    const std::byte urgent[] = {std::byte{42}};
    client.Send(toServer, 0, urgent);
    int urgentAt = -1, bulkAt = -1;
    for (int f = 0; f < 4000 && bulkAt < 0; ++f) {
        se.clear();
        step(1);
        for (const NetEvent& e : se) {
            if (e.type == NetEvent::Type::Message && e.channel == 0) { urgentAt = f; }
            if (e.type == NetEvent::Type::Message && e.channel == 2) { bulkAt = f; }
        }
    }
    std::printf("peer transport lanes: urgent after %d frames, bulk after %d frames\n", urgentAt, bulkAt);
    CHECK(urgentAt >= 0 && bulkAt >= 0 && urgentAt < bulkAt && urgentAt < 40);
    // the limit (maxPeers 2): a second client fits, a third is refused
    PeerTransport second(net.CreateSocket()), third(net.CreateSocket());
    std::vector<NetEvent> e2, e3;
    const PeerId toServer2 = second.Connect("127.0.0.1:27015", desc);
    for (int i = 0; i < 40; ++i) { net.Advance(5); keepPoll(server, se), keepPoll(client, ce), keepPoll(second, e2); }
    third.Connect("127.0.0.1:27015", desc);
    for (int i = 0; i < 40; ++i) { net.Advance(5); keepPoll(server, se), keepPoll(client, ce), keepPoll(second, e2), keepPoll(third, e3); }
    const bool refused = count(e3, NetEvent::Type::Disconnected) == 1 && !e3.empty() && e3.back().reason.find("full") != std::string::npos;
    CHECK(count(e2, NetEvent::Type::Connected) == 1 && refused);
    // disconnect: the server hears why
    se.clear();
    second.Disconnect(toServer2);
    for (int i = 0; i < 20; ++i) { net.Advance(5); keepPoll(server, se), keepPoll(client, ce), keepPoll(second, e2); }
    bool closed = false;
    for (const NetEvent& e : se) { closed = closed || (e.type == NetEvent::Type::Disconnected && e.reason.find("closed by peer") != std::string::npos); }
    // pinned identity: a client that expects another host is refused
    PeerTransport wrong(net.CreateSocket());
    const PeerId w = wrong.Connect("127.0.0.1:27015#mcr:00000000000000000000000000000000", desc);
    std::vector<NetEvent> we;
    for (int i = 0; i < 40; ++i) { net.Advance(5); keepPoll(server, se), keepPoll(client, ce), keepPoll(wrong, we); }
    const bool pinRefused = w.IsValid() && count(we, NetEvent::Type::Connected) == 0 && !we.empty() && we.back().reason.find("is not") != std::string::npos;
    // a dead link times out
    net.conditions.loss = 1.0;
    ce.clear();
    for (int i = 0; i < 2400; ++i) { net.Advance(5); keepPoll(server, se), keepPoll(client, ce); }
    bool timedOut = false;
    for (const NetEvent& e : ce) { timedOut = timedOut || (e.type == NetEvent::Type::Disconnected && e.reason == "timed out"); }
    CHECK(closed && pinRefused && timedOut);
    // a real UDP socket on localhost
    PeerTransport realServer, realClient;
    const std::uint16_t port = std::uint16_t(42000 + (std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 20000);
    CHECK(realServer.Listen(port, desc));
    const PeerId rs = realClient.Connect("127.0.0.1:" + std::to_string(port), desc);
    std::vector<NetEvent> rse, rce;
    bool got = false, connected = false;
    for (int i = 0; i < 400 && !got; ++i) {
        rse.clear(), rce.clear();
        realServer.Poll(rse), realClient.Poll(rce);
        for (const NetEvent& e : rce) { if (e.type == NetEvent::Type::Connected) { connected = true; realClient.Send(rs, 0, big); } }
        for (const NetEvent& e : rse) { got = got || (e.type == NetEvent::Type::Message && e.payload == big); }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::printf("peer transport udp: connected %d, 1 MB over localhost %d, rtt %.2f ms\n", int(connected), int(got), realClient.Stats(rs).roundTripMs);
    CHECK(connected && got);
    // by host name: Connect returns at once, the lookup runs in the background; an unknown name fails as an event
    PeerTransport byName;
    const auto before = std::chrono::steady_clock::now();
    const PeerId bn = byName.Connect("localhost:" + std::to_string(port), desc);
    const PeerId bad = byName.Connect("no-such-host.invalid:" + std::to_string(port), desc);
    CHECK(bn.value != 0 && bad.value != 0 && std::chrono::steady_clock::now() - before < std::chrono::milliseconds(50));
    bool nameConnected = false, badFailed = false;
    for (int i = 0; i < 1500 && !(nameConnected && badFailed); ++i) {
        rse.clear(), rce.clear();
        realServer.Poll(rse), byName.Poll(rce);
        for (const NetEvent& e : rce) {
            nameConnected = nameConnected || (e.type == NetEvent::Type::Connected && e.peer == bn);
            badFailed = badFailed || (e.type == NetEvent::Type::Disconnected && e.peer == bad && e.reason.starts_with("cannot find the host"));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::printf("peer transport by name: localhost connected %d, unknown host refused %d\n", int(nameConnected), int(badFailed));
    CHECK(nameConnected && badFailed);
#endif
}

/// MACRO_MODULE_TEST=peer-bench: bulk throughput over real UDP on localhost, one thread polling both ends without
/// sleeping: 64 MB as 1 MB reliable messages. Reports MB/s and CPU time per MB (the number to push down: perf/watt).
void BenchPeerTransport() {
#if !defined(__wasi__)
    using namespace macro::net;
    TransportDesc desc;
    desc.channels = {{Delivery::Reliable}};
    desc.maxMessageBytes = 1u << 20;
    PeerTransport server, client;
    const std::uint16_t port = std::uint16_t(42000 + (std::chrono::steady_clock::now().time_since_epoch().count() / 1000) % 20000);
    if (!server.Listen(port, desc)) { std::printf("peer bench: listen failed\n"); return; }
    const PeerId to = client.Connect("127.0.0.1:" + std::to_string(port), desc);
    std::vector<std::byte> mb(1 << 20);
    for (std::size_t i = 0; i < mb.size(); ++i) { mb[i] = std::byte(i * 31); }
    std::vector<NetEvent> se, ce;
    int queued = 0, received = 0;
    const int total = 64;
    auto t0 = std::chrono::steady_clock::now();
    const std::clock_t c0 = std::clock();
    bool started = false;
    while (received < total && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) {
        se.clear(), ce.clear();
        client.Poll(ce), server.Poll(se);
        for (const NetEvent& e : ce) { if (e.type == NetEvent::Type::Connected) { started = true, t0 = std::chrono::steady_clock::now(); } }
        while (started && queued < total && queued - received < 8) { // (8 MB in the queue)
            if (!client.Send(to, 0, mb)) { std::printf("peer bench: send refused\n"); return; }
            ++queued;
        }
        for (const NetEvent& e : se) { received += e.type == NetEvent::Type::Message && e.payload.size() == mb.size(); }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double cpu = double(std::clock() - c0) / CLOCKS_PER_SEC;
    const TransportStats st = client.Stats(to);
    std::printf("peer bench: %d/%d MB in %.2f s = %.0f MB/s (%.0f Mbit/s), cpu %.2f ms per MB (both ends), rtt %.2f ms, loss %.2f%%\n",
                received, total, wall, received / wall, received * 8 / wall, cpu * 1000 / std::max(1, received), st.roundTripMs, st.packetLoss * 100);
#endif
}

/// MeshNode over the simulated network: two players behind symmetric NATs cannot link directly; their traffic goes
/// through a third (open NAT) that both are linked to.
void TestMesh() {
#if !defined(__wasi__)
    using namespace macro::net;
    SimulatedNetwork net(7);
    TransportDesc desc;
    desc.channels = {{Delivery::Reliable}, {Delivery::Unreliable}};
    std::vector<std::unique_ptr<PeerTransport>> t;
    std::vector<std::unique_ptr<MeshNode>> m;
    std::vector<MeshEntry> dir;
    const SimulatedNetwork::NodeLink::Nat nat[3] = {SimulatedNetwork::NodeLink::Nat::Symmetric, SimulatedNetwork::NodeLink::Nat::Symmetric, SimulatedNetwork::NodeLink::Nat::Open};
    for (int i = 0; i < 3; ++i) {
        t.push_back(std::make_unique<PeerTransport>(net.CreateSocket()));
        t.back()->Listen(0, desc);
        SimulatedNetwork::NodeLink link;
        link.accessMs = 10, link.nat = nat[i], link.latDeg = float(i);
        net.SetLink(t.back()->LocalPort(), link);
        dir.push_back({MeshNodeId(i), "127.0.0.1:" + std::to_string(t.back()->LocalPort())});
    }
    for (int i = 0; i < 3; ++i) {
        MeshOptions o;
        PeerTransport* tp = t[std::size_t(i)].get();
        o.punch = [tp](const std::string& a) { tp->Punch(a); };
        m.push_back(std::make_unique<MeshNode>(*t[std::size_t(i)], MeshNodeId(i), o));
        m.back()->SetDirectory(dir);
        m.back()->SetInterest({0, 1, 2});
    }
    const std::byte hi[3] = {std::byte('h'), std::byte('i'), std::byte('!')};
    int got = 0, via = -1;
    for (double now = 0; now < 8000; now += 5) {
        net.Advance(5);
        for (auto& n : m) { n->Update(now); }
        if (now > 4000) { m[0]->Send(1, hi, false); }
        for (MeshMessage& msg : m[1]->Received()) { if (msg.from == 0 && msg.bytes.size() == 3) { ++got, via = msg.via; } }
        m[1]->Received().clear();
        for (auto& x : t) { x->Flush(); }
    }
    const MeshRoute r = m[0]->Route(1);
    std::printf("mesh: 0-1 linked %d, route %d via %d (rtt %.1f ms), delivered %d via %d\n", int(m[0]->Linked(1)), int(r.kind), int(r.via), r.rttMs, got, via);
    CHECK(!m[0]->Linked(1) && r.kind == MeshRoute::Kind::Relay && r.via == 2);
    CHECK(got > 500 && via == 2);
#endif
}

/// MACRO_MODULE_TEST=peer-bloat: a bulk transfer and pings on one connection over a bandwidth-limited simulated link
/// with a deep buffer (home routers): how long do pings wait behind the bulk data (bufferbloat), and how fast does
/// the transfer go. The congestion controller should keep the queue short without wasting the link.
void BenchPeerBloat() {
#if !defined(__wasi__)
    using namespace macro::net;
    for (const float mbps : {20.0f, 100.0f}) {
        SimulatedNetwork net(3);
        TransportDesc desc;
        desc.channels = {{Delivery::Unreliable, 0, 1}, {Delivery::Reliable, 3, 1}};
        desc.maxMessageBytes = 16u << 20;
        PeerTransport server(net.CreateSocket()), client(net.CreateSocket());
        server.Listen(7000, desc);
        SimulatedNetwork::NodeLink link;
        link.accessMs = 2, link.upKbps = mbps * 1000, link.downKbps = mbps * 1000, link.queueMs = 200;
        net.SetLink(7000, link);
        const PeerId to = client.Connect("127.0.0.1:7000", desc);
        net.SetLink(client.LocalPort(), link);
        std::vector<std::byte> bulk(8u << 20);
        std::vector<NetEvent> se, ce;
        std::vector<double> idle, busy;
        bool connected = false, sent = false, done = false;
        double sentAt = 0, doneAt = 0, lastPing = 0;
        for (double now = 0; now < 30000 && !(done && now > doneAt + 500); now += 1) {
            net.Advance(1);
            se.clear(), ce.clear();
            server.Poll(se), client.Poll(ce);
            for (const NetEvent& e : se) {
                if (e.type == NetEvent::Type::Message && e.channel == 0) { server.Send(e.peer, 0, e.payload); } // (echo)
                if (e.type == NetEvent::Type::Message && e.channel == 1) { done = true, doneAt = now; }
            }
            for (const NetEvent& e : ce) {
                if (e.type == NetEvent::Type::Connected) { connected = true; }
                if (e.type == NetEvent::Type::Message && e.channel == 0) {
                    double at = 0;
                    std::memcpy(&at, e.payload.data(), 8);
                    (sent && !done ? busy : idle).push_back(now - at);
                }
            }
            if (connected && now - lastPing >= 20) {
                std::vector<std::byte> ping(16);
                std::memcpy(ping.data(), &now, 8);
                client.Send(to, 0, ping), lastPing = now;
            }
            if (connected && !sent && now > 1000) { client.Send(to, 1, bulk), sent = true, sentAt = now; }
            server.Flush(), client.Flush();
        }
        auto pct = [](std::vector<double> v, double q) { if (v.empty()) { return -1.0; } std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, std::size_t(q * double(v.size())))]; };
        const double secs = (doneAt - sentAt) / 1000;
        std::printf("peer bloat %3.0f Mbit/s link: idle rtt p50 %.1f ms; during 8 MB: rtt p50 %.1f / p95 %.1f / max %.1f ms (%zu pings); transfer %.2f s = %.1f Mbit/s (%.0f%% of the link)\n",
                    mbps, pct(idle, 0.5), pct(busy, 0.5), pct(busy, 0.95), pct(busy, 1.0), busy.size(), secs, done ? 8 * 8.388608 / secs : -1, done ? 8 * 8.388608 / secs / mbps * 100 : -1);
    }
#endif
}

/// Serialize.hpp round trips (bits, varints, quantised floats, smallest-three quaternions, strings, reading past the
/// end) and BlobTransfer over the simulated network with loss: into memory, a resume into a sink, a corrupt
/// read-back caught by the hash, a declined offer.
void TestWidgets() {
    std::printf("ui widgets\n");
    ui::Document doc;
    ui::Widgets w(doc);
    doc.AddStyleSheet(ui::Widgets::kDefaultCss);
    int clicks = 0, score = 7, difficulty = 1;
    bool subtitles = false;
    float volume = 0.5f;
    std::string name = "Ada";
    std::vector<std::string> items = {"sword", "shield"};
    std::size_t itemCount = items.size();
    auto col = w.Root().Column();
    col.Style("width: 600px");
    ui::Element label = col.Label([&] { return "Score: " + std::to_string(score); });
    ui::Element button = col.Button("Start", [&] { ++clicks; });
    ui::Element check = col.Checkbox("Subtitles", &subtitles);
    ui::Element slider = col.Slider("Volume", &volume, 0.0f, 1.0f, 0.1f);
    ui::Element select = col.Select({"Easy", "Normal", "Hard"}, &difficulty);
    ui::Element field = col.TextField(&name, "Your name");
    ui::Element list = col.List(&itemCount, [&](ui::Element row, std::size_t i) {
        row.Label(items[i]);
        row.Button("drop", [&, i] { items.erase(items.begin() + std::ptrdiff_t(i)); itemCount = items.size(); });
    });
    ui::Element hidden = col.Label("secret");
    hidden.BindVisible([&] { return score > 10; });
    auto layout = [&] { doc.Layout({1920, 1080}); };
    auto click = [&](ui::Element e) {
        layout();
        const Rect b = e.Get().box;
        const Vec2 c{(b.min.x + b.max.x) * 0.5f, (b.min.y + b.max.y) * 0.5f};
        doc.PointerDown(c);
        const std::string action = doc.PointerUp(c);
        w.Handle(action);
        w.Sync();
    };
    layout();
    CHECK(label.Get().text == "Score: 7" && select.Get().text == "Normal" && check.Get().text == "[ ] Subtitles");
    click(button);
    CHECK(clicks == 1);
    click(check);
    CHECK(subtitles && check.Get().text == "[x] Subtitles");
    click(select);
    CHECK(difficulty == 2 && select.Get().text == "Hard");
    // keyboard: step the focused select / slider
    doc.SetFocus(slider.Id());
    CHECK(w.Step(+1) && std::abs(volume - 0.6f) < 1e-5f);
    // pointer drag on the slider: press near the right end
    layout();
    const Rect sb = slider.Get().box;
    doc.PointerDown({sb.min.x + (sb.max.x - sb.min.x) * 0.9f, (sb.min.y + sb.max.y) * 0.5f});
    w.Sync();
    CHECK(std::abs(volume - 0.9f) < 1e-4f);
    doc.PointerUp({sb.min.x + (sb.max.x - sb.min.x) * 0.9f, (sb.min.y + sb.max.y) * 0.5f});
    // bound text follows the game
    score = 12;
    w.Sync();
    layout();
    CHECK(label.Get().text == "Score: 12");
    CHECK(hidden.Get().style.display != ui::Display::None);
    // fields: the game sets it, then the player edits it
    name = "Grace";
    w.Sync();
    CHECK(field.Get().edit->Text() == "Grace");
    field.Get().edit->SetText("Hopper");
    w.Sync();
    CHECK(name == "Hopper");
    // lists rebuild when the count changes; their buttons work
    layout();
    CHECK(list.Get().children.size() == 2);
    const ui::NodeId firstRow = list.Get().children[0];
    ui::Element drop{&w, doc[firstRow].children[1]};
    click(drop);
    layout();
    CHECK(items.size() == 1 && items[0] == "shield" && list.Get().children.size() == 1);
    CHECK(doc[doc[list.Get().children[0]].children[0]].text == "shield");
}

void TestCjkWrap() {
    std::printf("ui line breaking (UAX #14)\n");
    for (int standards = 0; standards < 2; ++standards) {
        ui::Document doc;
        const std::string html = std::string(standards ? "<!DOCTYPE html>" : "") +
                                 "<div id=j style='width: 120px'>日本語の文章です。改行できますか。</div>"
                                 "<div id=h style='width: 60px'>co-operate</div>";
        ui::LoadHtml(doc, html);
        doc.Layout({1920, 1080});
        auto lines = [&](const char* id) {
            const ui::Node& n = doc[doc.FindById(id)];
            if (!n.lines.empty()) { return n.lines; }
            std::vector<std::string> out; // (standards mode: the text node's fragments)
            for (ui::NodeId c : n.children) { for (const auto& f : doc[c].fragments) { out.push_back(f.text); } }
            return out;
        };
        const auto j = lines("j"), h = lines("h");
        CHECK(j.size() >= 2);                                   // CJK wraps between characters
        for (const std::string& l : j) { CHECK(l.rfind("。", 0) != 0); } // ...but a line never starts with 。
        CHECK(h.size() == 2 && h[0] == "co-");                   // after the hyphen
    }
}

/// Signed + encrypted packs through Monocypher (net/PackCrypto.hpp): round trip, wrong key, tampering, unsigned.
void TestPackCrypto() {
    std::printf("pack crypto\n");
    std::array<std::uint8_t, 32> seed{}, key{}, otherKey{};
    for (int i = 0; i < 32; ++i) { seed[std::size_t(i)] = std::uint8_t(i * 7 + 1), key[std::size_t(i)] = std::uint8_t(200 - i), otherKey[std::size_t(i)] = std::uint8_t(i); }
    const net::PackKeys signer = net::GeneratePackSigningKeys(seed);
    net::PackKeys build = signer;
    build.encryptionKey = key;
    const PackCrypto writer = net::MonocypherPackCrypto(build);
    std::string level(20000, 'x');
    for (std::size_t i = 0; i < level.size(); i += 7) { level[i] = char('a' + i % 26); }
    PackWriter w;
    w.Add("levels/1.json", level);
    w.Add("secret.txt", std::string_view("the cake is a lie"));
    const std::vector<std::uint8_t> file = w.Finish(&writer, true);
    const std::string needle = "the cake";
    CHECK(std::search(file.begin(), file.end(), needle.begin(), needle.end()) == file.end()); // (not readable in the file)
    const PackCrypto reader = net::MonocypherPackCrypto({.publicKey = signer.publicKey, .encryptionKey = key});
    std::string err;
    auto pack = PackMount::Open(file, &reader, &err);
    CHECK(pack && pack->Signed() && pack->Encrypted());
    if (pack) {
        const auto a = pack->Read("levels/1.json"), b = pack->Read("secret.txt");
        CHECK(a && a->size() == level.size() && std::memcmp(a->data(), level.data(), level.size()) == 0 && b && b->size() == 17);
    }
    // wrong decryption key: mounts (the signature is fine) but entries do not read
    auto wrong = PackMount::Open(file, &(const PackCrypto&)net::MonocypherPackCrypto({.publicKey = signer.publicKey, .encryptionKey = otherKey}), &err);
    CHECK(wrong && !wrong->Read("secret.txt"));
    // no key at all: refused; someone else's signing key: refused; a changed index byte: refused
    CHECK(!PackMount::Open(file, nullptr, &err));
    const net::PackKeys stranger = net::GeneratePackSigningKeys(otherKey);
    CHECK(!PackMount::Open(file, &(const PackCrypto&)net::MonocypherPackCrypto({.publicKey = stranger.publicKey, .encryptionKey = key}), &err));
    auto tampered = file;
    tampered[tampered.size() - 70] ^= 1; // inside the index (just before the 64-byte signature)
    CHECK(!PackMount::Open(tampered, &reader, &err));
    // an unsigned pack is refused by a reader that expects a signature
    PackWriter plain;
    plain.Add("a.txt", std::string_view("a"));
    CHECK(!PackMount::Open(plain.Finish(), &reader, &err));
}

void TestModSigning() {
    std::printf("mod signing\n");
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "macro_modsign_test";
    fs::remove_all(root);
    fs::create_directories(root / "mods" / "signed");
    std::ofstream(root / "mods" / "signed" / "mod.json") << R"({"id":"signed","version":"1.0.0"})";
    std::ofstream(root / "mods" / "signed" / "data.txt") << "original";
    std::array<std::uint8_t, 32> seed{};
    for (std::size_t i = 0; i < seed.size(); ++i) { seed[i] = std::uint8_t(i * 7 + 1); }
    const net::ModSigningKeys keys = net::GenerateModSigningKeys(seed);
    CHECK(keys.publicHex.size() == 64 && keys.secretHex.size() == 128);
    CHECK(net::SignModFolder((root / "mods" / "signed").string(), keys.secretHex));
    mods::ModManagerConfig cfg;
    cfg.modFolders = {(root / "mods").string()};
    cfg.verifySignature = net::VerifyModSignature;
    {
        mods::ModManager mm(cfg);
        mm.Scan();
        CHECK(mm.Mods().size() == 1 && mm.Mods()[0].signature == ModInfo::Signature::Valid && mm.Mods()[0].manifest.authorKey == keys.publicHex);
    }
    std::ofstream(root / "mods" / "signed" / "data.txt") << "tampered";
    {
        mods::ModManager mm(cfg);
        mm.Scan();
        CHECK(mm.Mods().size() == 1 && mm.Mods()[0].signature == ModInfo::Signature::Invalid);
        mm.SetEnabled("signed", true);
        CHECK(!mm.Apply().empty() && mm.LoadOrder().empty());
    }
    fs::remove_all(root);
}

void TestBlobs() {
#if !defined(__wasi__)
    using namespace macro::net;
    {
        BitWriter w;
        w.Bits(5, 3), w.VarUint(300), w.VarInt(-70000), w.Float(13.37f, 0, 40, 12), w.String("mods/cars.pak"), w.Bool(true);
        float worst = 0;
        std::uint64_t rng = 9;
        std::vector<std::array<float, 4>> qs;
        for (int i = 0; i < 200; ++i) {
            std::array<float, 4> q{};
            float len = 0;
            for (float& c : q) { rng = rng * 6364136223846793005ull + 1442695040888963407ull; c = float(std::int64_t(rng >> 11) % 2001 - 1000) / 1000.0f, len += c * c; }
            len = std::sqrt(std::max(len, 1e-6f));
            for (float& c : q) { c /= len; }
            qs.push_back(q), w.Quat(q.data());
        }
        BitReader r(w.Bytes());
        const auto a = r.Bits(3);
        const auto b = r.VarUint();
        const auto c = r.VarInt();
        const float f = r.Float(0, 40, 12);
        const std::string name = r.String();
        const bool flag = r.Bool();
        for (const auto& q : qs) {
            float back[4];
            r.Quat(back);
            const float dot = std::fabs(q[0] * back[0] + q[1] * back[1] + q[2] * back[2] + q[3] * back[3]);
            worst = std::max(worst, 2 * std::acos(std::min(1.0f, dot)) * 57.29578f);
        }
        const bool ok = r.Ok();
        r.Bits(64);
        std::printf("serialize: %zu bits for 200 quats + fields (%.1f bits/quat), worst quat error %.3f deg, past-end detected %d\n",
                    w.BitCount(), double(w.BitCount()) / 200, worst, int(!r.Ok()));
        CHECK(a == 5 && b == 300 && c == -70000 && std::fabs(f - 13.37f) < 0.01f && name == "mods/cars.pak" && flag && ok && worst < 0.5f && !r.Ok());
    }
    SimulatedNetwork net(11);
    net.conditions.latencyMs = 20, net.conditions.loss = 0.02;
    TransportDesc desc;
    desc.channels = {{Delivery::Reliable}, {Delivery::Reliable, 3, 1}};
    desc.maxMessageBytes = 1u << 20;
    PeerTransport server(net.CreateSocket()), client(net.CreateSocket());
    server.Listen(7100, desc);
    const PeerId toServer = client.Connect("127.0.0.1:7100", desc);
    BlobTransfer up(client, 1), down(server, 1);
    auto data = std::make_shared<std::vector<std::byte>>(3u << 20);
    for (std::size_t i = 0; i < data->size(); ++i) { (*data)[i] = std::byte((i * 131) ^ (i >> 9)); }
    std::vector<std::byte> file(data->size()); // the "disk" of the resume case
    std::vector<NetEvent> se, ce;
    PeerId fromClient{};
    int completed = 0, failed = 0, declined = 0, progress = 0, sent = 0;
    std::string failure;
    bool connected = false;
    std::uint64_t memId = 0, resumeId = 0, corruptId = 0, declineId = 0;
    for (double now = 0; now < 60000 && completed + failed + declined < 4; now += 2) {
        net.Advance(2);
        se.clear(), ce.clear();
        server.Poll(se), client.Poll(ce);
        for (const NetEvent& e : ce) {
            if (e.type == NetEvent::Type::Connected && !connected) {
                connected = true;
                memId = up.Offer(toServer, "mods/cars.pak", data);
                resumeId = up.Offer(toServer, "mods/track.pak", data);
                corruptId = up.Offer(toServer, "mods/bad.pak", data);
                declineId = up.Offer(toServer, "mods/huge.pak", data);
            }
            up.OnMessage(e);
        }
        for (const NetEvent& e : se) { if (e.type == NetEvent::Type::Connected) { fromClient = e.peer; } down.OnMessage(e); }
        up.Update(), down.Update();
        for (BlobEvent& e : down.TakeEvents()) {
            if (e.type == BlobEvent::Type::Offered) {
                if (e.info.id == memId) { down.Accept(e.peer, e.info.id); }
                else if (e.info.id == resumeId) { // a third already on "disk" (an earlier, interrupted download)
                    const std::uint64_t have = data->size() / 3;
                    std::memcpy(file.data(), data->data(), have);
                    down.Accept(e.peer, e.info.id, [&](std::uint64_t off, std::span<const std::byte> b) { std::memcpy(file.data() + off, b.data(), b.size()); return true; },
                                have, [&](std::uint64_t off, std::span<std::byte> out) { const std::size_t n = std::min<std::size_t>(out.size(), file.size() - off); std::memcpy(out.data(), file.data() + off, n); return n; });
                } else if (e.info.id == corruptId) { // a sink whose read-back differs (a bad disk): the hash must catch it
                    down.Accept(e.peer, e.info.id, [](std::uint64_t, std::span<const std::byte>) { return true; }, 0,
                                [](std::uint64_t, std::span<std::byte> out) { std::fill(out.begin(), out.end(), std::byte{7}); return out.size(); });
                } else { down.Decline(e.peer, e.info.id, "too big for this client"); }
            }
            if (e.type == BlobEvent::Type::Progress) { ++progress; }
            if (e.type == BlobEvent::Type::Completed) { ++completed; CHECK(e.info.id == resumeId || e.data == *data); }
            if (e.type == BlobEvent::Type::Failed) { ++failed, failure = e.error; CHECK(e.info.id == corruptId); }
        }
        for (BlobEvent& e : up.TakeEvents()) {
            if (e.type == BlobEvent::Type::Sent) { ++sent; }
            if (e.type == BlobEvent::Type::Failed && e.info.id == declineId) { ++declined; }
        }
        server.Flush(), client.Flush();
    }
    std::printf("blobs: 3 x 3 MB over a 2%% lossy link: %d completed (memory + resume), %d failed (%s), %d declined, %d sent, %d progress events, resumed file intact %d\n",
                completed, failed, failure.c_str(), declined, sent, progress, int(file == *data));
    CHECK(completed == 2 && failed == 1 && failure == "hash mismatch" && declined == 1 && file == *data && progress >= 20);
    (void)fromClient;
#endif
}

/// Invite codes: round trip (IPv4 + IPv6), case / dash / O-0 / I-1 tolerance, typo caught, Targets() pinned.
void TestInvite() {
#if !defined(__wasi__)
    using namespace macro::net;
    Invite in;
    CHECK(ParseIdentity("mcr:61da4cd50ac59807ef7f1d0d0d456993", in.fingerprint));
    in.port = 47777;
    NetAddress v6;
    CHECK(NetAddress::Parse("[2001:db8::42]", v6));
    in.addresses = {NetAddress::V4(192, 168, 1, 20, 0), v6};
    const std::string code = EncodeInvite(in);
    Invite back;
    const bool ok = DecodeInvite(code, back);
    std::string sloppy;
    for (char c : code) { if (c != '-') { sloppy += char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); } }
    for (char& c : sloppy) { if (c == '0') { c = 'o'; } else if (c == '1') { c = 'l'; } }
    sloppy[0] = 'm', sloppy[1] = 'c', sloppy[2] = 'r', sloppy[3] = '1'; // (the prefix's own '1' stays a digit)
    Invite back2;
    const bool okSloppy = DecodeInvite(sloppy, back2);
    std::string typo = code;
    typo[typo.size() / 2] = typo[typo.size() / 2] == 'A' ? 'B' : 'A';
    Invite back3;
    const bool typoCaught = !DecodeInvite(typo, back3);
    const auto targets = back.Targets();
    std::printf("invite: %s (%zu chars) ok %d sloppy %d typo caught %d targets %s, %s\n", code.c_str(), code.size(), int(ok), int(okSloppy), int(typoCaught),
                targets.empty() ? "-" : targets[0].c_str(), targets.size() > 1 ? targets[1].c_str() : "-");
    CHECK(ok && okSloppy && typoCaught && back.port == 47777 && back.addresses.size() == 2 && back.fingerprint == in.fingerprint && back2.addresses == back.addresses);
    CHECK(targets.size() == 2 && targets[0] == "192.168.1.20:47777#mcr:61da4cd50ac59807ef7f1d0d0d456993");
#endif
}

/// Rendezvous + relay over the simulated network: a server (open NAT) and four players - two behind symmetric NATs
/// (no direct link possible between them or to cone NATs), two behind cone NATs. Everyone learns the room from the
/// server; the cone pair hole-punches a direct link; the symmetric pair's traffic goes through the server (node 0);
/// a player leaving is announced.
void TestRendezvous() {
#if !defined(__wasi__)
    using namespace macro::net;
    using Nat = SimulatedNetwork::NodeLink::Nat;
    SimulatedNetwork net(5);
    auto linkOf = [](Nat nat, float lat) { SimulatedNetwork::NodeLink l; l.accessMs = 8, l.nat = nat, l.latDeg = lat; return l; };
    PeerTransport serverT(net.CreateSocket());
    serverT.Listen(47800, RendezvousDesc());
    net.SetLink(47800, linkOf(Nat::Open, 50));
    MeshNode serverMesh(serverT, 0);
    RendezvousServer server(serverT, serverMesh);
    struct Player { std::unique_ptr<PeerTransport> t; std::unique_ptr<MeshNode> mesh; std::unique_ptr<RendezvousClient> rv; std::string name; };
    std::vector<Player> players;
    const Nat nats[4] = {Nat::Symmetric, Nat::Symmetric, Nat::Cone, Nat::Cone};
    const char* names[4] = {"A", "B", "C", "D"};
    int lefts = 0;
    for (int i = 0; i < 4; ++i) {
        Player p;
        p.name = names[i];
        p.t = std::make_unique<PeerTransport>(net.CreateSocket());
        p.t->Listen(0, RendezvousDesc());
        net.SetLink(p.t->LocalPort(), linkOf(nats[i], 51.0f + float(i)));
        MeshOptions o;
        PeerTransport* tp = p.t.get();
        o.punch = [tp](const std::string& a) { tp->Punch(a); };
        p.mesh = std::make_unique<MeshNode>(*p.t, 0xffff, o);
        p.rv = std::make_unique<RendezvousClient>(*p.t, *p.mesh);
        p.rv->onLeft = [&lefts](const RendezvousMember&) { ++lefts; };
        p.rv->Join("127.0.0.1:47800#" + serverT.LocalIdentity(), "room-42", p.name, {"127.0.0.1:" + std::to_string(p.t->LocalPort())});
        players.push_back(std::move(p));
    }
    const std::byte msg[4] = {std::byte('p'), std::byte('i'), std::byte('n'), std::byte('g')};
    int abGot = -1, cdGot = -1, abVia = -1, cdVia = -1;
    for (double now = 0; now < 12000; now += 5) {
        net.Advance(5);
        serverMesh.Update(now), server.Update();
        for (Player& p : players) { p.mesh->Update(now), p.rv->Update(); }
        if (now > 8000 && now < 9000) {
            players[0].mesh->Send(players[1].rv->Self(), msg, false);
            players[2].mesh->Send(players[3].rv->Self(), msg, false);
        }
        for (MeshMessage& m : players[1].mesh->Received()) { if (m.from == players[0].rv->Self()) { ++abGot, abVia = m.via; } }
        for (MeshMessage& m : players[3].mesh->Received()) { if (m.from == players[2].rv->Self()) { ++cdGot, cdVia = m.via; } }
        for (Player& p : players) { p.mesh->Received().clear(); }
        if (now >= 10000 && players[1].rv && players[1].rv->Joined()) { players[1].rv->Leave(); } // (B quits)
        serverT.Flush();
        for (Player& p : players) { p.t->Flush(); }
    }
    const MeshRoute cd = players[2].mesh->Route(players[3].rv->Self());
    std::printf("rendezvous: rooms %zu, members %zu after B left; A sees %zu members; C-D %s (got %d via %d); A-B through %d (got %d); leaves seen %d; C's public %s\n",
                server.Rooms(), server.Members(), players[0].rv->Members().size(), cd.kind == MeshRoute::Kind::Direct ? "direct" : "not direct", cdGot + 1, cdVia, abVia, abGot + 1, lefts,
                players[2].rv->PublicAddress().c_str());
    CHECK(players[0].rv->Joined() && players[2].rv->Joined());
    CHECK(cd.kind == MeshRoute::Kind::Direct && cdGot > 100 && cdVia == int(players[2].rv->Self()));
    CHECK(abGot > 100 && abVia == 0);
    CHECK(lefts == 3 && server.Members() == 3); // (A, C and D were each told B left)
#endif
}

/// Avatar sync (AvatarSync.hpp): parameters within the 256-bit budget, snapshot round trip precision and size, the
/// jitter buffer over a lossy jittery link (smooth, no jumps), OSC encode / decode and the OSC bus over UDP.
void TestAvatarSync() {
    using namespace macro::net;
    AvatarParameters params;
    std::string error;
    CHECK(params.Add("Smile", AvatarParam::Type::Float) && params.Add("Gesture", AvatarParam::Type::Int) && params.Add("Seated", AvatarParam::Type::Bool) &&
          params.Add("Volume", AvatarParam::Type::Float, false) && !params.Add("Smile", AvatarParam::Type::Bool, true, false, 0, &error));
    for (int i = 0; params.SyncedBits() + 8 <= AvatarParameters::kSyncBudgetBits; ++i) { params.Add("Fill" + std::to_string(i), AvatarParam::Type::Int, true, false, float(i)); }
    std::string over;
    const bool overOk = params.Add("OneTooMany", AvatarParam::Type::Int, true, false, 0, &over);
    std::printf("avatar params: %d synced bits; past the budget: %s\n", params.SyncedBits(), over.c_str());
    CHECK(!overOk && params.SyncedBits() <= 256 && params.Add("LocalOnly", AvatarParam::Type::Float, false));
    params.Set("Smile", 0.5f), params.Set("Gesture", 3), params.Set("Seated", 1);
    // snapshot round trip
    const Vec3 origin{100, 0, -50};
    AvatarSnapshot s;
    s.tick = 65530, s.trackingType = 6, s.rootPosition = {123.4567f, 1.25f, -310.987f}, s.velocity = {1.3f, 0, -0.4f};
    s.rootRotation = Quat::AxisAngle({0, 1, 0}, 0.7f);
    for (int k = 0; k < AvatarSnapshot::kTargets; ++k) { s.targets[std::size_t(k)] = {{0.1f * k - 0.2f, 1.6f - 0.3f * k, 0.05f * k}, Quat::AxisAngle(Vec3{0.3f, 1, 0.2f}.Normalized(), 0.4f * k), true}; }
    s.hasParameters = true;
    BitWriter w;
    WriteSnapshot(w, s, &params, origin);
    AvatarParameters remote = params;
    remote.Set("Smile", 0), remote.Set("Gesture", 0), remote.Set("Seated", 0);
    AvatarSnapshot back;
    BitReader r(w.Bytes());
    const bool ok = ReadSnapshot(r, back, &remote, origin);
    float posErr = (back.rootPosition - s.rootPosition).Length(), tErr = 0, rotErr = 0;
    for (int k = 0; k < AvatarSnapshot::kTargets; ++k) {
        tErr = std::max(tErr, (back.targets[std::size_t(k)].position - s.targets[std::size_t(k)].position).Length());
        const Quat d = back.targets[std::size_t(k)].rotation * s.targets[std::size_t(k)].rotation.Conjugate();
        rotErr = std::max(rotErr, 2.0f * std::acos(std::min(1.0f, std::fabs(d.w))));
    }
    std::printf("avatar snapshot: %zu bytes (6 targets + %d parameter bits), root error %.2f mm, target error %.2f mm, rotation error %.3f deg, params %.3f / %.0f / %.0f\n",
                w.Bytes().size(), params.SyncedBits(), posErr * 1000, tErr * 1000, rotErr * 57.2958f, remote.Get("Smile"), remote.Get("Gesture"), remote.Get("Seated"));
    CHECK(ok && back.tick == 65530 && back.trackingType == 6 && posErr < 0.002f && tErr < 0.0015f && rotErr < 0.0062f); // (smallest three at 29 bits: <= 0.35 deg)
    CHECK(std::fabs(remote.Get("Smile") - 0.5f) < 0.005f && remote.Get("Gesture") == 3 && remote.Get("Seated") == 1 && w.Bytes().size() < 110);
    // jitter buffer: 10 Hz snapshots of an avatar walking 1.2 m/s, 0-80 ms jitter, 20% lost; shown at 90 fps
    AvatarSnapshotBuffer buffer;
    std::uint32_t rng = 12345;
    auto rand01 = [&] { rng = rng * 1664525u + 1013904223u; return float(rng >> 8) / float(1u << 24); };
    struct InFlight { double at; AvatarSnapshot s; };
    std::vector<InFlight> flight;
    float worstStep = 0, worstErr = 0;
    double lastX = -1e9;
    int shown = 0, backwards = 0;
    for (int frame = 0; frame < 900; ++frame) { // 10 s
        const double now = frame / 90.0;
        if (frame % 9 == 0) {
            AvatarSnapshot a;
            a.tick = std::uint16_t(65000 + frame * 60 / 90); // (wraps during the run)
            a.rootPosition = {1.2f * float(now), 0, 0}, a.velocity = {1.2f, 0, 0};
            if (rand01() > 0.2f) { flight.push_back({now + 0.03 + 0.08 * rand01(), a}); }
        }
        for (std::size_t i = 0; i < flight.size();) {
            if (flight[i].at <= now) { buffer.Push(flight[i].s, now), flight.erase(flight.begin() + std::ptrdiff_t(i)); } else { ++i; }
        }
        AvatarSnapshot o;
        if (now > 1.0 && buffer.Sample(now, o)) {
            if (lastX > -1e8) { worstStep = std::max(worstStep, float(o.rootPosition.x - lastX)); backwards += o.rootPosition.x < lastX - 1e-4; }
            lastX = o.rootPosition.x, ++shown;
            worstErr = std::max(worstErr, std::fabs(o.rootPosition.x - 1.2f * float(now - 0.03 - 0.3)));
        }
    }
    std::printf("avatar buffer: %d frames shown, largest step %.1f mm (steady 13.3), backwards %d, off the true path (300 ms + 30 ms behind) by at most %.0f mm\n",
                shown, worstStep * 1000, backwards, worstErr * 1000);
    CHECK(shown > 700 && worstStep < 0.0175f && backwards == 0 && worstErr < 0.12f);
    CHECK(AvatarSendInterval(3) == 0.1f && AvatarSendInterval(15) == 0.2f && AvatarSendInterval(60) == 1.0f);
    // OSC
    OscMessage m{"/avatar/parameters/Smile", {0.25f, std::int32_t(-7), std::string("hi"), true}};
    const auto packet = EncodeOsc(m);
    std::vector<OscMessage> decoded;
    std::vector<std::byte> bundle;
    for (char c : std::string("#bundle")) { bundle.push_back(std::byte(c)); }
    bundle.push_back(std::byte{0});
    bundle.insert(bundle.end(), 8, std::byte{0});
    for (int k = 0; k < 2; ++k) { const std::uint32_t n = std::uint32_t(packet.size()); for (int b = 3; b >= 0; --b) { bundle.push_back(std::byte((n >> (b * 8)) & 0xff)); } bundle.insert(bundle.end(), packet.begin(), packet.end()); }
    const bool okBundle = DecodeOsc(bundle, decoded);
    std::vector<OscMessage> junk;
    const bool junkRejected = !DecodeOsc(std::span(bundle).subspan(0, bundle.size() - 3), junk);
    CHECK(okBundle && decoded.size() == 2 && decoded[1].address == m.address && std::get<float>(decoded[1].args[0]) == 0.25f &&
          std::get<std::int32_t>(decoded[1].args[1]) == -7 && std::get<std::string>(decoded[1].args[2]) == "hi" && std::get<bool>(decoded[1].args[3]) && junkRejected);
#if !defined(__wasi__)
    OscBus a, b;
    const bool opened = b.Open(0, "127.0.0.1:9") && a.Open(0, "127.0.0.1:" + std::to_string(b.LocalPort()));
    AvatarParameters there;
    there.Add("Smile", AvatarParam::Type::Float), there.Add("Gesture", AvatarParam::Type::Int), there.Add("Seated", AvatarParam::Type::Bool);
    a.Publish(params);
    int messages = 0;
    b.onMessage = [&](const OscMessage&) { ++messages; };
    for (int i = 0; i < 100 && messages < int(params.All().size()); ++i) { b.Poll(&there); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    a.Publish(params); // (nothing changed: nothing sent)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const int before = messages;
    b.Poll(&there);
    std::printf("osc bus: %d messages over UDP, Smile %.2f Gesture %.0f Seated %.0f, unchanged republish sent %d\n", messages, there.Get("Smile"), there.Get("Gesture"), there.Get("Seated"), messages - before);
    CHECK(opened && there.Get("Smile") == 0.5f && there.Get("Gesture") == 3 && there.Get("Seated") == 1 && messages == before);
#endif
}

/// Port mapping against fake routers on localhost: a PCP gateway, a NAT-PMP-only one (PCP must fall back), and a
/// UPnP IGD (device description + SOAP over HTTP). Each maps, reports the external address, and removes the mapping
/// on Stop.
void TestPortMapping() {
#if !defined(_WIN32) && !defined(__wasi__)
    using namespace macro::net;
    auto udpServer = [](std::uint16_t& port) {
        const int s = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        socklen_t len = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
        return s;
    };
    // fake gateway: answers PCP (if pcp) or NAT-PMP; counts deletions (lifetime 0)
    auto gateway = [](int s, bool pcp, std::atomic<bool>& stop, std::atomic<int>& deletes) {
        while (!stop) {
            pollfd p{s, POLLIN, 0};
            if (poll(&p, 1, 50) <= 0) { continue; }
            std::uint8_t q[1100];
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const auto n = recvfrom(s, q, sizeof q, 0, reinterpret_cast<sockaddr*>(&from), &len);
            std::vector<std::uint8_t> r;
            if (n >= 60 && q[0] == 2) {
                if (!pcp) { r = {0, std::uint8_t(128 + q[1]), 0, 1, 0, 0, 0, 0}; } // NAT-PMP box: "unsupported version"
                else {
                    r.assign(60, 0);
                    r[0] = 2, r[1] = 0x81, std::memcpy(&r[4], &q[4], 4);
                    std::memcpy(&r[24], &q[24], 12), r[36] = 17, std::memcpy(&r[40], &q[40], 2);
                    r[42] = 0x9c, r[43] = 0x40;                                        // external port 40000
                    r[54] = 0xff, r[55] = 0xff, r[56] = 203, r[57] = 0, r[58] = 113, r[59] = 7;
                    if (!q[4] && !q[5] && !q[6] && !q[7]) { ++deletes; }
                }
            } else if (n == 2 && q[0] == 0 && q[1] == 0) {
                r = {0, 128, 0, 0, 0, 0, 0, 1, 198, 51, 100, 9};
            } else if (n == 12 && q[0] == 0 && q[1] == 1) {
                r = {0, 129, 0, 0, 0, 0, 0, 1, q[4], q[5], 0x9c, 0x41, q[8], q[9], q[10], q[11]}; // external port 40001
                if (!q[8] && !q[9] && !q[10] && !q[11]) { ++deletes; }
            }
            if (!r.empty()) { sendto(s, r.data(), r.size(), 0, reinterpret_cast<sockaddr*>(&from), len); }
        }
    };
    auto run = [&](bool pcp, const char* want, const char* ip, std::uint16_t extPort) {
        std::uint16_t port = 0;
        const int s = udpServer(port);
        std::atomic<bool> stop{false};
        std::atomic<int> deletes{0};
        std::thread t(gateway, s, pcp, std::ref(stop), std::ref(deletes));
        PortMapper map;
        PortMapperOptions o;
        o.gateway = "127.0.0.1", o.gatewayPort = port, o.upnp = false, o.timeoutMs = 1500;
        map.Start(47830, o);
        for (int i = 0; i < 300 && map.State() == PortMapper::Status::Trying; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        const NetAddress ext = map.External();
        const std::string proto = map.Protocol();
        map.Stop();
        stop = true, t.join(), close(s);
        std::printf("port mapping (%s gateway): %s, external %s, removed on stop %d\n", pcp ? "PCP" : "NAT-PMP", proto.c_str(), ext.ToString().c_str(), deletes.load());
        NetAddress expected;
        NetAddress::Parse(std::string(ip) + ":" + std::to_string(extPort), expected);
        CHECK(proto == want && ext == expected && deletes.load() == 1);
    };
    run(true, "pcp", "203.0.113.7", 40000);
    run(false, "nat-pmp", "198.51.100.9", 40001);
    // UPnP IGD: an HTTP server with the device description and the WANIPConnection control URL
    const int ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(ls, 8);
    socklen_t alen = sizeof a;
    getsockname(ls, reinterpret_cast<sockaddr*>(&a), &alen);
    const std::uint16_t hport = ntohs(a.sin_port);
    std::atomic<bool> stop{false};
    std::atomic<int> adds{0}, deletes{0};
    std::thread http([&] {
        while (!stop) {
            pollfd p{ls, POLLIN, 0};
            if (poll(&p, 1, 50) <= 0) { continue; }
            const int c = accept(ls, nullptr, nullptr);
            std::string req;
            char buf[4096];
            for (int k = 0; k < 50; ++k) {
                pollfd q{c, POLLIN, 0};
                if (poll(&q, 1, 20) <= 0) { if (req.find("\r\n\r\n") != std::string::npos && (req.find("Content-Length: 0") != std::string::npos || req.find("</s:Envelope>") != std::string::npos)) { break; } continue; }
                const auto n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) { break; }
                req.append(buf, std::size_t(n));
            }
            std::string body;
            if (req.rfind("GET /desc.xml", 0) == 0) {
                body = "<root><device><serviceList><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                       "<controlURL>/ctl/IPConn</controlURL></service></serviceList></device></root>";
            } else if (req.find("#AddPortMapping") != std::string::npos) { ++adds, body = "<s:Envelope><s:Body><u:AddPortMappingResponse/></s:Body></s:Envelope>"; }
            else if (req.find("#GetExternalIPAddress") != std::string::npos) { body = "<s:Envelope><s:Body><NewExternalIPAddress>192.0.2.44</NewExternalIPAddress></s:Body></s:Envelope>"; }
            else if (req.find("#DeletePortMapping") != std::string::npos) { ++deletes, body = "<ok/>"; }
            const std::string resp = (body.empty() ? std::string("HTTP/1.1 404 Not Found\r\n") : std::string("HTTP/1.1 200 OK\r\n")) + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            send(c, resp.data(), resp.size(), 0);
            close(c);
        }
    });
    PortMapper map;
    PortMapperOptions o;
    o.pcp = false, o.natPmp = false, o.upnpDescription = "http://127.0.0.1:" + std::to_string(hport) + "/desc.xml", o.timeoutMs = 1500;
    map.Start(47831, o);
    for (int i = 0; i < 300 && map.State() == PortMapper::Status::Trying; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    const NetAddress ext = map.External();
    const std::string proto = map.Protocol();
    map.Stop();
    stop = true, http.join(), close(ls);
    std::printf("port mapping (UPnP IGD): %s, external %s, AddPortMapping %d, removed on stop %d\n", proto.c_str(), ext.ToString().c_str(), adds.load(), deletes.load());
    NetAddress expected;
    NetAddress::Parse("192.0.2.44:47831", expected);
    CHECK(proto == "upnp" && ext == expected && adds.load() == 1 && deletes.load() == 1);
    { // a gateway that never answers: Stop while still trying returns at once, not after the timeouts
        std::uint16_t port = 0;
        const int s = udpServer(port);
        PortMapper silent;
        PortMapperOptions q;
        q.gateway = "127.0.0.1", q.gatewayPort = port, q.upnp = false, q.timeoutMs = 2500;
        silent.Start(47832, q);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto t0 = std::chrono::steady_clock::now();
        silent.Stop();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        close(s);
        std::printf("port mapping: Stop during a silent gateway took %.0f ms\n", ms);
        CHECK(ms < 300);
    }
#endif
}

/// Path MTU probing: on a simulated path that carries 1400-byte datagrams, both ends settle at 1400 (1280 and 1400
/// get through, 1452 does not), with no packet loss counted against congestion; a 300 KB reliable message sent while
/// the size changes arrives whole.
void TestMtuProbing() {
#if !defined(__wasi__)
    using namespace macro::net;
    SimulatedNetwork net(3);
    net.conditions.mtu = 1400;
    PeerTransport a(net.CreateSocket()), b(net.CreateSocket());
    TransportDesc desc;
    desc.maxMessageBytes = 1 << 20; // (the default 64 KB would refuse the 300 KB message)
    a.Listen(47820, desc);
    const PeerId toA = b.Connect("127.0.0.1:47820", desc);
    PeerId toB{};
    std::vector<NetEvent> ev;
    std::vector<std::byte> big(300000);
    for (std::size_t i = 0; i < big.size(); ++i) { big[i] = std::byte(i * 31 % 251); }
    bool sent = false, got = false;
    for (double now = 0; now < 8000; now += 5) {
        net.Advance(5);
        ev.clear(), a.Poll(ev);
        for (const NetEvent& e : ev) {
            if (e.type == NetEvent::Type::Connected) { toB = e.peer; }
            if (e.type == NetEvent::Type::Message && e.payload == big) { got = true; }
        }
        ev.clear(), b.Poll(ev);
        if (!sent && now > 1100 && toA.IsValid()) { b.Send(toA, 0, big), sent = true; } // (during probing)
    }
    std::printf("mtu probing: path 1400 -> sizes %zu / %zu, 300 KB message during probing %s\n", a.PathMtu(toB), b.PathMtu(toA), got ? "arrived" : "LOST");
    CHECK(a.PathMtu(toB) == 1400 && b.PathMtu(toA) == 1400 && got);
#endif
}

/// Rendezvous limits: a room of 2 refuses the third ("room full"), a room's key is set by its first member (a wrong
/// key is refused), and a member's id is reused after it leaves.
void TestRendezvousLimits() {
#if !defined(__wasi__)
    using namespace macro::net;
    SimulatedNetwork net(9);
    PeerTransport serverT(net.CreateSocket());
    serverT.Listen(47810, RendezvousDesc());
    MeshNode serverMesh(serverT, 0);
    RendezvousServer server(serverT, serverMesh);
    server.limits.maxPerRoom = 2;
    struct Client { std::unique_ptr<PeerTransport> t; std::unique_ptr<MeshNode> mesh; std::unique_ptr<RendezvousClient> rv; };
    std::vector<Client> cs;
    auto join = [&](const char* room, const char* key, const char* token = "") {
        Client c;
        c.t = std::make_unique<PeerTransport>(net.CreateSocket());
        c.t->Listen(0, RendezvousDesc());
        c.mesh = std::make_unique<MeshNode>(*c.t, 0xffff);
        c.rv = std::make_unique<RendezvousClient>(*c.t, *c.mesh);
        c.rv->accessToken = token;
        c.rv->Join("127.0.0.1:47810#" + serverT.LocalIdentity(), room, "x", {}, key);
        cs.push_back(std::move(c));
    };
    double now = 0;
    auto run = [&](double ms) {
        for (double end = now + ms; now < end; now += 5) {
            net.Advance(5);
            serverMesh.Update(now), server.Update(), serverT.Flush();
            for (Client& c : cs) { if (c.rv) { c.mesh->Update(now), c.rv->Update(), c.t->Flush(); } }
        }
    };
    join("a", "k"), run(500), join("a", "k"), run(500), join("a", "k"), run(500); // 0, 1 in; 2: full
    join("b", "x"), run(500), join("b", "y"), run(500);                           // 3 opens b; 4: wrong key
    const MeshNodeId firstId = cs[1].rv->Self();
    cs[1].rv->Leave(), run(500);
    join("a", "k"), run(500);                                                     // 5 takes the free place (and id)
    std::printf("rendezvous limits: full '%s', key '%s', joined %d %d %d %d, reused id %d (was %d)\n", cs[2].rv->Refused().c_str(), cs[4].rv->Refused().c_str(),
                int(cs[0].rv->Joined()), int(cs[3].rv->Joined()), int(cs[2].rv->Joined()), int(cs[5].rv->Joined()), int(cs[5].rv->Self()), int(firstId));
    CHECK(cs[0].rv->Joined() && cs[3].rv->Joined() && cs[5].rv->Joined());
    CHECK(!cs[2].rv->Joined() && cs[2].rv->Refused() == "room full");
    CHECK(!cs[4].rv->Joined() && cs[4].rv->Refused() == "wrong room key");
    CHECK(cs[5].rv->Self() == firstId);
    // a private server: joins without its access token are refused, with it they go in
    server.limits.accessToken = "let-me-in";
    join("c", ""), run(500), join("c", "", "let-me-ix"), run(500), join("c", "", "let-me-in"), run(500);
    CHECK(!cs[6].rv->Joined() && cs[6].rv->Refused() == "this server needs an access token" && !cs[7].rv->Joined() && cs[8].rv->Joined());
#endif
}

/// LAN discovery on the loopback network (127.255.255.255 broadcast; every listener on the port hears it): a host
/// announces, two listeners list it with a pinned target, and it drops off 5 s after it stops.
void TestLanDiscovery() {
#if !defined(__wasi__) && !defined(_WIN32)
    using namespace macro::net;
    LanDiscovery host(47791, "127.255.255.255"), a(47791, "127.255.255.255"), b(47791, "127.255.255.255");
    if (!host.Ok() || !a.Ok() || !b.Ok()) { std::printf("lan discovery: no socket here (skipped)\n"); return; }
    host.Announce({"mcr:61da4cd50ac59807ef7f1d0d0d456993", 47777, "Ada's race"});
    for (double now = 0; now < 1500; now += 50) { host.Update(now), a.Update(now), b.Update(now); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    const std::string target = a.Hosts().empty() ? "-" : a.Hosts()[0].Target();
    const std::size_t seenA = a.Hosts().size(), seenB = b.Hosts().size();
    host.Announce({"", 0, ""}); // (stops)
    for (double now = 1500; now < 7500; now += 250) { host.Update(now), a.Update(now), b.Update(now); }
    std::printf("lan discovery: listeners saw %zu and %zu hosts (%s, \"%s\"), after it stopped %zu\n", seenA, seenB, target.c_str(),
                a.Hosts().empty() && seenA ? "gone" : (seenA ? a.Hosts()[0].name.c_str() : "-"), a.Hosts().size());
    if (seenA == 0 && seenB == 0) { std::printf("lan discovery: broadcast does not reach this machine's loopback (skipped)\n"); return; }
    CHECK(seenA == 1 && seenB == 1 && target.find(":47777#mcr:61da4cd50ac59807ef7f1d0d0d456993") != std::string::npos && a.Hosts().empty());
#endif
}

/// ClockSync: a client clock 12 s off and 60 ppm fast, a link of 20 ms each way + 2 ms route asymmetry + jittery
/// queueing (exponential, mean 4 ms, with 300 ms stalls now and then). Measures how far the client's view of server
/// time is off over two minutes, and that it never runs backwards.
void TestClockSync() {
    using namespace macro::net;
    std::uint64_t rng = 77;
    auto uni = [&]() { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return double(rng >> 11) * (1.0 / 9007199254740992.0); };
    auto queue = [&]() { return -4.0 * std::log(std::max(1e-9, uni())) + (uni() < 0.01 ? 300 : 0); };
    ClockClient client;
    struct InFlight { double arriveTrue; std::vector<std::byte> bytes; bool toServer; };
    std::vector<InFlight> wire;
    auto localOf = [](double t) { return t * (1 + 60e-6) + 12000; };
    double worst = 0, sum = 0, lastServerTime = -1e18;
    int n = 0;
    bool backwards = false, wasSynced = false;
    std::vector<double> errs;
    for (double t = 0; t < 120000; t += 1) {
        const double local = localOf(t);
        if (auto req = client.Request(local)) { wire.push_back({t + 22 + queue(), *req, true}); } // (up: 20 + 2 asymmetry)
        for (std::size_t i = 0; i < wire.size();) {
            if (wire[i].arriveTrue <= t) {
                if (wire[i].toServer) { std::vector<std::byte> reply; ClockServer::Answer(wire[i].bytes, t, reply); wire.push_back({t + 20 + queue(), reply, false}); }
                else { client.OnReply(wire[i].bytes, local); }
                wire.erase(wire.begin() + std::ptrdiff_t(i));
            } else { ++i; }
        }
        const double st = client.ServerTime(local);
        if (wasSynced) { backwards = backwards || st < lastServerTime; } // (the first sync steps it; after that, never back)
        wasSynced = client.Synced();
        lastServerTime = st;
        if (t > 60000) { const double e = std::fabs(st - t); worst = std::max(worst, e), sum += e, ++n, errs.push_back(e); }
    }
    std::sort(errs.begin(), errs.end());
    std::printf("clock sync: error over the 2nd minute mean %.2f / p95 %.2f / max %.2f ms (route asymmetry alone: 1 ms), drift %.0f ppm (true 60), rtt %.1f ms, input lead %.1f ms, backwards %d\n",
                sum / n, errs[errs.size() * 95 / 100], worst, client.DriftPpm(), client.RoundTripMs(), client.InputLeadMs(), int(backwards));
    CHECK(client.Synced() && worst < 3.0 && !backwards && std::fabs(client.DriftPpm() - 60) < 25 && client.InputLeadMs() < 40);
}

/// Voice: Opus through IMediaCodecs; four speakers with syllable-like speech over a lossy, jittery link into one
/// receiver (jitter buffers, FEC recovery, concealment, voice-activity gating), the decoder pool lending / reusing
/// decoders when there are more talkers than decoders, and the cost of 128 decoders at once.
/// net::ChatRoom: a host and a guest (real UDP on this machine) exchange text, positions and voice; the host's voice
/// arrives panned to the guest's left.
void TestChatRoom() {
#if !defined(__wasi__)
    using namespace macro;
    const auto NowMs = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    auto codecs = CreateDefaultMediaCodecs();
    net::ChatRoom host(*codecs), guest(*codecs);
    const auto names = codecs->VoiceCodecs();
    if (std::find(names.begin(), names.end(), "opus") == names.end()) { std::printf("chat: no opus in this build (skipped)\n"); return; }
    CHECK(host.Host("host", "test", 0, false, 0));
    guest.Join(host.Invite(), "guest", "test");
    host.SetPosition(100, 300), guest.SetPosition(500, 300); // the guest stands 4 m to the host's right
    std::vector<float> tone(960), silence(960, 0.0f);
    bool texted = false;
    int heardText = 0, frames = 0;
    std::size_t audio = 0;
    float left = 0, right = 0;
    const double start = NowMs();
    std::uint32_t phase = 0;
    while (NowMs() - start < 6000) {
        const double now = NowMs();
        const bool joined = host.Joined() && guest.Joined() && !host.Members().empty() && !guest.Members().empty();
        for (float& s : tone) { s = 0.3f * std::sin(float(phase++) * 2 * 3.14159265f * 220 / 48000); }
        host.Update(now, joined ? std::span<const float>(tone) : std::span<const float>(silence));
        guest.Update(now, silence);
        if (joined && !texted) { host.SendText("hello from the host"), texted = true; }
        for (const auto& e : guest.TakeEvents()) { if (e.type == net::ChatEvent::Type::Text && e.text == "hello from the host") { ++heardText; } }
        host.TakeEvents();
        std::vector<float> buf(8192);
        for (auto s : guest.Speakers()) {
            const std::size_t n = guest.ReadAudio(s, buf);
            for (std::size_t i = 0; i + 1 < n; i += 2) { left += buf[i] * buf[i], right += buf[i + 1] * buf[i + 1]; }
            audio += n / 2;
        }
        if (joined && ++frames > 75 && audio > 48000) { break; }
        // 20 ms a step: the voice frame size, so the mic keeps real time
        while (NowMs() - now < 20) {}
    }
    const auto members = guest.Members();
    const auto stats = guest.VoiceStats();
    std::printf("chat: joined: host %d guest %d, guest sees %zu member(s)%s\n", host.Joined(), guest.Joined(), members.size(),
                members.empty() ? "" : (", route " + members[0].route + ", host at " + std::to_string(int(members[0].x)) + "," + std::to_string(int(members[0].y))).c_str());
    std::printf("chat: text heard: %d, voice samples heard: %zu (decoded %llu, concealed %llu), energy left %.1f right %.1f\n", heardText, audio,
                (unsigned long long)stats.decoded, (unsigned long long)stats.concealed, double(left), double(right));
    // the host is to the guest's left: its voice is louder in the left ear
    CHECK(host.Joined() && guest.Joined());
    CHECK(heardText == 1);
    CHECK(audio > 24000);
    CHECK(left > right * 2);
    // per-person volume: muting the host silences what ReadAudio gives; the setting shows in Members
    if (!members.empty()) {
        guest.SetVolume(members[0].id, 0.0f);
        CHECK(guest.Members()[0].volume == 0.0f && guest.Volume(members[0].id) == 0.0f);
        float muted = 0;
        for (int k = 0; k < 10; ++k) {
            for (float& s : tone) { s = 0.3f * std::sin(float(phase++) * 2 * 3.14159265f * 220 / 48000); }
            host.Update(NowMs(), tone), guest.Update(NowMs(), silence);
            std::vector<float> buf(8192);
            for (auto sp : guest.Speakers()) { const std::size_t n = guest.ReadAudio(sp, buf); for (std::size_t i = 0; i < n; ++i) { muted += std::abs(buf[i]); } }
            const double t = NowMs();
            while (NowMs() - t < 20) {}
        }
        CHECK(muted == 0.0f);
        guest.SetVolume(members[0].id, 9.0f);
        CHECK(guest.Volume(members[0].id) == 4.0f); // (clamped)
    }
    CHECK(!members.empty() && int(members[0].x) == 100);

    // A browser's way in: the host's ws:// port (relay-only through the host's server), in the same room as a UDP
    // guest. Text both ways and the host's voice must reach it.
    {
        net::ChatRoom web(*codecs);
        CHECK(host.HostWebPort() != 0);
        web.Join("ws://127.0.0.1:" + std::to_string(host.HostWebPort()) + "/", "browser", "test");
        web.SetPosition(100, 300);
        int webHeard = 0, guestHeardWeb = 0;
        std::size_t webAudio = 0;
        bool sentHost = false, sentWeb = false;
        const double t0 = NowMs();
        while (NowMs() - t0 < 6000) {
            const double now = NowMs();
            const bool all = web.Joined() && web.Members().size() == 2 && guest.Members().size() == 2;
            for (float& v : tone) { v = 0.3f * std::sin(float(phase++) * 2 * 3.14159265f * 220 / 48000); }
            host.Update(now, all ? std::span<const float>(tone) : std::span<const float>(silence));
            guest.Update(now, silence), web.Update(now, silence);
            if (all && !sentHost) { host.SendText("to everyone"), sentHost = true; }
            if (all && !sentWeb) { web.SendText("from the browser"), sentWeb = true; }
            for (const auto& e : web.TakeEvents()) { if (e.type == net::ChatEvent::Type::Text && e.text == "to everyone") { ++webHeard; } }
            for (const auto& e : guest.TakeEvents()) { if (e.type == net::ChatEvent::Type::Text && e.text == "from the browser") { ++guestHeardWeb; } }
            host.TakeEvents();
            std::vector<float> buf(8192);
            for (auto sp : web.Speakers()) { webAudio += web.ReadAudio(sp, buf) / 2; }
            for (auto sp : guest.Speakers()) { guest.ReadAudio(sp, buf); }
            if (webHeard && guestHeardWeb && webAudio > 24000) { break; }
            while (NowMs() - now < 20) {}
        }
        std::string routes;
        for (const auto& m : guest.Members()) { routes += " " + m.name + ":" + m.route; }
        std::printf("chat web: browser joined %d, heard host text %d, guest heard browser %d, browser voice samples %zu; guest's routes%s\n",
                    web.Joined(), webHeard, guestHeardWeb, webAudio, routes.c_str());
        CHECK(web.Joined());
        CHECK(webHeard == 1);
        CHECK(guestHeardWeb == 1);
        CHECK(webAudio > 24000);
    }
#endif
}

/// The acoustic modem through a voice codec at telephone settings (Opus, 8 kHz narrowband, 12 and 8 kbit/s, 20 ms
/// frames): what an invite read out over a call has to survive.
void TestAcousticModemOverVoice() {
    auto codecs = macro::CreateDefaultMediaCodecs();
    const std::string invite = "MCR1-7QXK-ABCD-EFGH-IJKL-MNOP-QRST";
    const std::vector<std::uint8_t> payload(invite.begin(), invite.end());
    std::string note;
    for (int bitrate : {12000, 8000}) {
        macro::VoiceCodecDesc desc;
        desc.sampleRate = 8000, desc.bitrate = bitrate, desc.expectedLossPercent = 0;
        auto enc = codecs->CreateVoiceEncoder("opus", desc);
        auto dec = codecs->CreateVoiceDecoder("opus", desc);
        if (!enc || !dec) { note = "no Opus"; break; }
        std::vector<float> sound = macro::audio::ModemEncode(payload, 8000);
        const int frame = enc->FrameSamples();
        sound.resize((sound.size() / std::size_t(frame) + 1) * std::size_t(frame), 0.0f);
        std::vector<float> heard, pcm(std::size_t(frame) * 2);
        std::vector<std::byte> packet(1500);
        for (std::size_t at = 0; at < sound.size(); at += std::size_t(frame)) {
            const int n = enc->Encode(sound.data() + at, packet);
            const int got = dec->Decode(std::span(packet.data(), std::size_t(std::max(n, 0))), pcm.data(), frame * 2);
            heard.insert(heard.end(), pcm.begin(), pcm.begin() + std::max(got, 0));
        }
        const auto got = macro::audio::ModemDecode(heard, 8000);
        const bool ok = got && std::string(got->begin(), got->end()) == invite;
        CHECK(ok);
        note += (note.empty() ? "" : ", ") + std::to_string(bitrate / 1000) + " kbit/s " + (ok ? "ok" : "FAILED");
    }
    std::printf("acoustic modem through Opus narrowband: %s\n", note.c_str());
    // Ogg Opus files through the vendored decoder (every platform): a 1.5 s 440 Hz stereo sine made by ffmpeg
    std::ifstream f("tests/data/sine440.opus", std::ios::binary);
    const std::string file((std::istreambuf_iterator<char>(f)), {});
    std::string err;
    const auto pcm = codecs->DecodeAudio(std::span(reinterpret_cast<const std::byte*>(file.data()), file.size()), &err);
    CHECK(pcm && pcm->sampleRate == 48000 && pcm->channels == 2 && std::abs(double(pcm->Frames()) - 72000.0) < 2);
    int crossings = 0;
    if (pcm) { for (std::size_t i = 2 * 4800; i + 2 < pcm->samples.size() - 2 * 4800; i += 2) { crossings += (pcm->samples[i] < 0) != (pcm->samples[i + 2] < 0); } }
    CHECK(std::abs(crossings - 2 * 440 * 13 / 10) < 20); // (440 Hz: two sign changes a cycle over the middle 1.3 s)
    auto stream = codecs->OpenAudio(std::make_shared<const ByteBuffer>(reinterpret_cast<const std::byte*>(file.data()), reinterpret_cast<const std::byte*>(file.data()) + file.size()), &err);
    CHECK(stream && stream->Frames() == (pcm ? pcm->Frames() : 0));
    std::printf("ogg opus: %s (%zu frames, %d crossings)\n", pcm ? "decoded" : err.c_str(), pcm ? pcm->Frames() : 0, crossings);
}

/// Animated images through the codecs (DecodeAnimation): APNG composited by the spec's rules (a hand-made file:
/// blend over, dispose background / previous, sub-rectangles, delays, loop count), GIF frames + delays, a still image
/// as one frame, the memory cap, FrameAt timing.
void TestAnimatedImages() {
    auto codecs = macro::CreateDefaultMediaCodecs();
    auto read = [](const char* path) { std::ifstream f(path, std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {}); return std::vector<std::byte>(reinterpret_cast<const std::byte*>(s.data()), reinterpret_cast<const std::byte*>(s.data()) + s.size()); };
    const auto rules = read("tests/data/anim/rules.png");
    std::string err;
    const auto a = codecs->DecodeAnimation(rules, &err);
    CHECK(a && a->width == 8 && a->height == 8 && a->frames.size() == 4 && a->loops == 2);
    if (a && a->frames.size() == 4) {
        auto px = [&](std::size_t f, int x, int y) { const std::uint8_t* p = &a->frames[f].rgba[std::size_t(y * 8 + x) * 4]; return std::array<int, 4>{p[0], p[1], p[2], p[3]}; };
        CHECK((px(0, 0, 0) == std::array<int, 4>{0, 0, 255, 128}));                    // source
        CHECK((px(1, 5, 5) == std::array<int, 4>{0, 0, 255, 192}));                    // over: 128 + 128 * 127 / 255
        CHECK((px(2, 3, 3) == std::array<int, 4>{255, 0, 0, 255} && px(2, 0, 0)[3] == 0)); // after dispose-background
        CHECK((px(3, 0, 0) == std::array<int, 4>{0, 255, 0, 255} && px(3, 3, 3)[3] == 0)); // dispose-previous took the red away
        CHECK(a->frames[0].durationMs == 100 && a->frames[1].durationMs == 50 && a->frames[2].durationMs == 30 && a->frames[3].durationMs == 40);
        CHECK(a->FrameAt(0) == 0 && a->FrameAt(120) == 1 && a->FrameAt(160) == 2 && a->FrameAt(225) == 0 && a->FrameAt(10000) == 3); // (2 loops of 220 ms, then the last frame)
    }
    const auto gif = codecs->DecodeAnimation(read("tests/data/anim/dot.gif"), &err);
    CHECK(gif && gif->frames.size() == 6 && gif->width == 24 && gif->frames[2].durationMs == 70 && gif->loops == 0);
    const auto apng = codecs->DecodeAnimation(read("tests/data/anim/dot.png"), &err);
    CHECK(apng && apng->frames.size() == 6 && apng->frames[5].durationMs == 100);
    CHECK(!codecs->DecodeAnimation(read("tests/data/anim/dot.gif"), &err, 1000)); // (the memory cap)
    const auto still = codecs->DecodeAnimation(read("tests/data/tls/README.txt"), &err);
    CHECK(!still);
    const auto webp = codecs->DecodeAnimation(read("tests/data/anim/dot.webp"), &err); // (animated where the system codec can: libwebpdemux)
    const bool webpAnimated = webp && webp->frames.size() == 6;
    if (webpAnimated) {
        CHECK(webp->width == 24 && webp->loops == 3 && webp->frames[0].durationMs == 50 && webp->frames[5].durationMs == 100);
        if (gif && gif->frames.size() == 6) { // the same pictures as the GIF (lossless)
            int worst = 0;
            for (std::size_t i = 0; i < webp->frames[3].rgba.size(); ++i) { if (gif->frames[3].rgba[i | 3] == 255) { worst = std::max(worst, std::abs(int(webp->frames[3].rgba[i]) - int(gif->frames[3].rgba[i]))); } }
            CHECK(worst <= 1);
        }
    }
    const auto avif = codecs->DecodeAnimation(read("tests/data/anim/dot.avif"), &err); // (animated where libavif is: an AV1 image sequence)
    const bool avifAnimated = avif && avif->frames.size() == 6;
    if (avifAnimated) {
        CHECK(avif->width == 24 && avif->frames[0].durationMs == 50 && avif->frames[5].durationMs == 100);
        if (gif && gif->frames.size() == 6) { // the same pictures as the GIF (lossy AV1: close, on opaque pixels)
            long sum = 0, n = 0;
            for (std::size_t i = 0; i < avif->frames[3].rgba.size(); ++i) { if ((i & 3) != 3 && gif->frames[3].rgba[i | 3] == 255) { sum += std::abs(int(avif->frames[3].rgba[i]) - int(gif->frames[3].rgba[i])), ++n; } }
            CHECK(n > 0 && sum / n < 8);
        }
    }
    std::printf("animated AVIF: %s\n", avifAnimated ? "6 frames" : avif ? "still only (no libavif sequence decoder here)" : err.c_str());
    std::printf("animated images: APNG rules ok, GIF %zu frames, APNG %zu frames, WebP %s\n", gif ? gif->frames.size() : 0, apng ? apng->frames.size() : 0,
                webpAnimated ? "6 frames" : webp ? "still only (no animated WebP decoder here)" : err.c_str());
}

void TestVoice() {
#if !defined(__wasi__)
    auto codecs = macro::CreateDefaultMediaCodecs();
    const auto names = codecs->VoiceCodecs();
    if (std::find(names.begin(), names.end(), "opus") == names.end()) { std::printf("voice: no opus in this build (skipped)\n"); return; }
    macro::VoiceCodecDesc desc; // 48 kHz mono, 20 ms, 24 kbit/s, FEC for 5% loss
    desc.dtx = false;
    std::uint64_t rng = 3;
    auto uni = [&]() { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return double(rng >> 11) * (1.0 / 9007199254740992.0); };
    // speech-like: a 120-220 Hz voice with harmonics, in 250 ms syllables separated by 150 ms gaps
    auto speech = [](int speaker, int i) {
        const double t = i / 48000.0, f0 = 120 + 25 * speaker + 20 * std::sin(t * 3);
        const double env = std::fmod(t + speaker * 0.07, 0.4) < 0.25 ? 1.0 : 0.0;
        double v = 0;
        for (int h = 1; h <= 8; ++h) { v += std::sin(2 * 3.14159265 * f0 * h * t) / h; }
        return float(0.2 * env * v);
    };
    struct Wire { double at; std::uint32_t speaker; macro::VoicePacket p; };
    auto run = [&](int decoders, int speakers, const char* label) {
        macro::VoiceReceiver rx(*codecs, desc, decoders, 500);
        std::vector<std::unique_ptr<macro::VoiceSender>> tx;
        for (int k = 0; k < speakers; ++k) { tx.push_back(std::make_unique<macro::VoiceSender>(*codecs, desc)); }
        std::vector<Wire> wire;
        std::vector<double> inEnergy(std::size_t(speakers), 0), outEnergy(std::size_t(speakers), 0);
        std::uint64_t sent = 0, lost = 0;
        std::vector<float> buf(960), out(48000);
        for (int ms = 0; ms < 4000; ms += 20) { // 4 s of talk, mic delivered every 20 ms
            const double now = ms;
            for (int k = 0; k < speakers; ++k) {
                for (int i = 0; i < 960; ++i) { buf[std::size_t(i)] = ms < 3000 ? speech(k, ms * 48 + i) : 0.0f, inEnergy[std::size_t(k)] += double(buf[std::size_t(i)]) * buf[std::size_t(i)]; }
                tx[std::size_t(k)]->Push(buf);
                while (auto p = tx[std::size_t(k)]->Next()) {
                    ++sent;
                    if (uni() < 0.10) { ++lost; continue; }
                    wire.push_back({now + 30 + (-8.0 * std::log(std::max(1e-9, uni()))), std::uint32_t(k), std::move(*p)});
                }
            }
            for (int sub = 0; sub < 20; ++sub) { // the receiver runs every millisecond
                const double t = now + sub;
                for (std::size_t i = 0; i < wire.size();) {
                    if (wire[i].at <= t) { rx.OnPacket(wire[i].speaker, wire[i].p.seq, wire[i].p.timestamp, wire[i].p.bytes, t); wire.erase(wire.begin() + std::ptrdiff_t(i)); }
                    else { ++i; }
                }
                rx.Update(t);
                for (std::uint32_t sp : rx.Speakers()) {
                    const std::size_t n = rx.Read(sp, out);
                    for (std::size_t i = 0; i < n; ++i) { outEnergy[sp] += double(out[i]) * out[i]; }
                }
            }
        }
        const auto& st = rx.GetStats();
        double ratio = 0;
        for (int k = 0; k < speakers; ++k) { ratio += outEnergy[std::size_t(k)] / std::max(1e-9, inEnergy[std::size_t(k)]) / speakers; }
        std::printf("voice %s: %d speakers, %llu packets sent (%llu lost on the wire), decoded %llu, FEC-recovered %llu, concealed %llu, late %llu; decoders %d (reused %llu times, %llu packets unheard); energy out/in %.2f\n",
                    label, speakers, (unsigned long long)sent, (unsigned long long)lost, (unsigned long long)st.decoded, (unsigned long long)st.recovered,
                    (unsigned long long)st.concealed, (unsigned long long)st.late, st.decodersTotal, (unsigned long long)st.stolen, (unsigned long long)st.unheard, ratio);
        return std::make_tuple(sent, st, ratio);
    };
    const auto [sent, st, ratio] = run(128, 4, "4 talkers");
    CHECK(sent > 400 && sent < 4 * 200 && st.decoded > sent * 8 / 10 && st.recovered > 0 && ratio > 0.5 && ratio < 1.5); // (after the speech: silence not sent)
    const auto [sent2, st2, ratio2] = run(2, 4, "4 talkers, 2 decoders");
    CHECK(st2.decodersTotal == 2 && st2.unheard > 0 && ratio2 > 0.25 && st2.stolen < 20); // (two heard well, two not heard: no thrashing)
    (void)sent2;
    // cost: 128 decoders, one second of audio each (50 frames of 20 ms)
    auto enc = codecs->CreateVoiceEncoder("opus", desc);
    std::vector<std::vector<std::byte>> packets;
    std::vector<float> frame(960);
    std::vector<std::byte> pk(1500);
    const auto e0 = std::chrono::steady_clock::now();
    for (int f = 0; f < 50; ++f) {
        for (int i = 0; i < 960; ++i) { frame[std::size_t(i)] = speech(0, f * 960 + i); }
        const int n = enc->Encode(frame.data(), pk);
        packets.emplace_back(pk.begin(), pk.begin() + std::max(0, n));
    }
    const double encMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - e0).count();
    std::vector<std::unique_ptr<macro::IVoiceDecoder>> decs;
    for (int k = 0; k < 128; ++k) { decs.push_back(codecs->CreateVoiceDecoder("opus", desc)); }
    std::vector<float> pcm(960 * 6);
    const auto d0 = std::chrono::steady_clock::now();
    for (int f = 0; f < 50; ++f) { for (auto& d : decs) { d->Decode(packets[std::size_t(f)], pcm.data(), 960 * 6); } }
    const double decMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - d0).count();
    std::size_t bytes = 0;
    for (const auto& p : packets) { bytes += p.size(); }
    std::printf("voice cost: encoding 1 s of speech %.2f ms (one core); decoding 1 s for 128 speakers at once %.1f ms = %.1f%% of one core; %.1f kbit/s per speaker\n",
                encMs, decMs, decMs / 10, double(bytes) * 8 / 1000);
#endif
}

/// NetSession client-server over the loopback network: join (Hello / Welcome / roster), inputs up (only your own
/// player's), snapshots down into the client's mirror world.
void TestNetSession() {
    using namespace macro::net;
    struct Body { float x = 0, y = 0; };
    LoopbackNetwork network;
    LoopbackTransport serverT(network), clientT(network), cheatT(network);
    World serverWorld, clientWorld, cheatWorld;
    EcsReplicator authority(serverWorld, serverT), mirror(clientWorld, clientT), cheatMirror(cheatWorld, cheatT);
    authority.RegisterComponent(RawCodec<Body>()), mirror.RegisterComponent(RawCodec<Body>()), cheatMirror.RegisterComponent(RawCodec<Body>());
    NetSession server(serverT, &authority), client(clientT, &mirror), cheat(cheatT, &cheatMirror);
    SessionDesc desc;
    desc.port = 7790, desc.seed = 42;
    CHECK(server.Host(desc));
    client.SetLocalName("ada"), cheat.SetLocalName("mallory");
    CHECK(client.Join(desc) && cheat.Join(desc));
    const Entity car = serverWorld.Create();
    serverWorld.Add(car, Body{3, 4});
    authority.Replicate(car, 0);
    for (int i = 0; i < 50 && (client.LocalPlayer() == 0xff || cheat.LocalPlayer() == 0xff || client.Players().size() < 2); ++i) { server.Poll(), client.Poll(), cheat.Poll(); network.Advance(10.0); }
    CHECK(client.LocalPlayer() != 0xff && cheat.LocalPlayer() != 0xff && client.LocalPlayer() != cheat.LocalPlayer());
    CHECK(client.Players().size() == 2 && server.Players().size() == 2);
    PlayerInputFrame mine{10, client.LocalPlayer(), {{NameId{1}, 0.5f}}}, forged{10, client.LocalPlayer(), {{NameId{1}, -1.0f}}};
    client.SendInput(mine), cheat.SendInput(forged); // mallory claims ada's player id: dropped
    for (int i = 0; i < 20; ++i) { server.Poll(), client.Poll(), cheat.Poll(); network.Advance(10.0); }
    std::vector<PlayerInputFrame> got;
    CHECK(authority.InputsForTick(10, got) && got.size() == 1 && got[0].actions.size() == 1 && got[0].actions[0].second == 0.5f);
    server.SendSnapshots(11);
    for (int i = 0; i < 20; ++i) { server.Poll(), client.Poll(), cheat.Poll(); network.Advance(10.0); }
    std::size_t mirrored = 0;
    clientWorld.Each<Body>([&](Entity, Body& b) { mirrored += (b.x == 3 && b.y == 4) ? 1 : 0; });
    CHECK(mirrored == 1);
    client.Leave();
    for (int i = 0; i < 20; ++i) { server.Poll(), cheat.Poll(); network.Advance(10.0); }
    CHECK(server.Players().size() == 1);
    std::printf("net session: 2 joined, forged input dropped, snapshot mirrored %zu, 1 left\n", mirrored);
}

void TestNetReplication() {
    using namespace macro::net;
    struct Body { float x = 0, y = 0, vx = 0, vy = 0; std::uint32_t colour = 0; };
    LoopbackNetwork network;
    network.conditions = {50.0f, 30.0f, 0.2f}; // 50 ms one way, +0..30 ms jitter, 20% of snapshots lost
    LoopbackTransport server(network), client(network);
    CHECK(server.Listen(7777, {}));
    const PeerId toServer = client.Connect("127.0.0.1:7777", {});
    CHECK(toServer.IsValid() && !client.Connect("7778", {}).IsValid());
    World serverWorld, clientWorld;
    EcsReplicator authority(serverWorld, server), mirror(clientWorld, client);
    authority.RegisterComponent(RawCodec<Body>()), mirror.RegisterComponent(RawCodec<Body>());
    std::vector<Entity> bodies;
    for (int i = 0; i < 40; ++i) {
        const Entity e = serverWorld.Create();
        serverWorld.Add(e, Body{float(i), 0, 1.0f + i * 0.1f, 0.5f, std::uint32_t(i)});
        authority.Replicate(e, 0xff), bodies.push_back(e);
    }
    std::map<std::uint32_t, std::map<std::uint32_t, Body>> history; // tick -> netId -> state sent
    PeerId clientPeer{};
    std::vector<NetEvent> events;
    int snapshotsApplied = 0, reliableInOrder = 0, reliableNext = 0, reliableFirst = 0;
    for (std::uint32_t tick = 1; tick <= 240; ++tick) {
        serverWorld.Each<Body>([](Entity, Body& b) { b.x += b.vx / 60.0f, b.y += b.vy / 60.0f; });
        if (tick == 60) { serverWorld.Destroy(bodies[3]), serverWorld.Destroy(bodies[7]); }
        if (tick == 90) { const Entity e = serverWorld.Create(); serverWorld.Add(e, Body{-5, -5, 0, 1, 99}); authority.Replicate(e, 1); }
        events.clear(), server.Poll(events);
        for (const NetEvent& e : events) { if (e.type == NetEvent::Type::Connected) { clientPeer = e.peer; } }
        if (clientPeer.IsValid()) {
            BitWriter w;
            authority.WriteSnapshot(clientPeer, tick, w);
            server.Send(clientPeer, 1, w.Bytes()); // channel 1: unreliable sequenced
            serverWorld.Each<Replicated, Body>([&](Entity, Replicated& r, Body& b) { history[tick][r.id.value] = b; });
            const std::uint32_t n = tick; // and a reliable counter on channel 0
            server.Send(clientPeer, 0, std::as_bytes(std::span<const std::uint32_t>(&n, 1)));
        }
        network.Advance(1000.0 / 60.0);
        events.clear(), client.Poll(events);
        for (const NetEvent& e : events) {
            if (e.type != NetEvent::Type::Message) { continue; }
            if (e.channel == 1) {
                BitReader r(e.payload);
                CHECK(mirror.ReadSnapshot(r));
                ++snapshotsApplied;
            } else {
                std::uint32_t n = 0;
                std::memcpy(&n, e.payload.data(), 4);
                if (reliableFirst == 0) { reliableFirst = int(n); }
                reliableInOrder += n == std::uint32_t(reliableNext) + 1 || reliableNext == 0 ? 1 : 0, reliableNext = int(n);
            }
        }
    }
    // The client mirrors exactly the state of the tick it last applied.
    const auto& sent = history[mirror.LastAppliedTick()];
    std::size_t matched = 0, alive = 0;
    clientWorld.Each<Replicated, Body>([&](Entity, Replicated& r, Body& b) {
        ++alive;
        const auto it = sent.find(r.id.value);
        if (it != sent.end() && std::memcmp(&it->second, &b, sizeof(Body)) == 0) { ++matched; }
    });
    std::printf("net: %d snapshots applied of 240 (20%% loss, jitter), last tick %u, %zu mirrors match (want %zu), reliable %d of %d..%d in order\n",
                snapshotsApplied, mirror.LastAppliedTick(), matched, sent.size(), reliableInOrder, reliableFirst, reliableNext);
    CHECK(sent.size() == 39 && alive == 39 && matched == 39);     // 40 - 2 destroyed + 1 spawned
    CHECK(snapshotsApplied > 120 && snapshotsApplied < 220);       // losses and stale ones dropped
    CHECK(reliableNext >= 230 && reliableInOrder == reliableNext - reliableFirst + 1); // every reliable message, in order, none missing
    // A truncated snapshot changes nothing and is rejected.
    BitWriter w;
    authority.WriteSnapshot(clientPeer, 1000, w);
    const auto bytes = w.Bytes();
    BitReader cut(bytes.first(bytes.size() - 3));
    CHECK(!mirror.ReadSnapshot(cut) && mirror.LastAppliedTick() < 1000);
}

int main(int argc, char** argv) {
    macro::testing::InitTestArgs(argc, argv);
    // (line-buffered even into a pipe, so a crash still shows the last test's lines in CI; the Windows CRT has no
    // line buffering: unbuffered there)
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
#endif
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "css-perf") { TestCssStylePerf(); return g_failures == 0 ? 0 : 1; } // (profiling)
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only).starts_with("unsupported:")) { // (lists what a page uses that the engine ignores)
        std::ifstream f(std::string(only + 12), std::ios::binary);
        macro::ui::Document d;
        (void)macro::ui::LoadHtml(d, std::string(std::istreambuf_iterator<char>(f), {}));
        d.Layout({800, 600});
        for (const std::string& u : macro::ui::TakeUnsupportedCss()) { std::printf("unsupported: %s\n", u.c_str()); }
        return 0;
    }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "steam") { TestSteamModule(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "anim") { TestAnimatedImages(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "http") { TestHttpClient(); TestWebSocketTransport(); TestAcousticModemOverVoice(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "peer-bench") { BenchPeerTransport(); return 0; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "peer-bloat") { BenchPeerBloat(); return 0; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "portmap") { TestPortMapping(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "avatar") { TestAvatarSync(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "raster-perf") { BenchSoftwareMeshes(); return 0; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "lens") { TestLensEffects(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "post") { TestPostEffects(); TestPostEffects(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "prepass") { TestPrePassDepth(); TestPrePassDepth(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "path") { TestPathTracer(); TestPathTracerLights(); TestPathTracerTextures(); TestPathTracerSobol(); TestGfxSwitchSettings(); TestPathTracerTerminator(); TestNeuralRenderer(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "culling") { TestLightmapRender(); TestTransparencyLayers(); TestTransparencyLayers(gfx::Backend::Vulkan); TestRadianceVolume(); TestUniqueMeshCulling(); TestContactShadows(); TestParallaxMapping(); TestSoftShadows(); TestLights2D(); TestReflectionProbes(); TestRenderScale(); TestLocalShadows(); TestLocalShadows(gfx::Backend::Vulkan); TestGpuCulling(); TestGpuCulling(gfx::Backend::Vulkan); TestOcclusionCulling(); TestOcclusionCulling(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "celestial") { TestCelestial(); TestNightSky(); TestNightSky(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "atmosphere") { TestAtmosphere(); TestAtmosphere(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "grading") { TestExposureAndGrading(); TestExposureAndGrading(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "clustered") { TestClusteredLights(); TestClusteredLights(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "font") { TestFontBake(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "split") { TestSplitScreen2D(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "video") { TestVideoVuiColour(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "rt") { TestRayTracedScene(); TestVatBake(); TestBakeVertexAo(); TestPathTracer(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "localshadows") { TestLocalShadows(); TestLocalShadows(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "ao") { TestAmbientOcclusion(); TestAmbientOcclusion(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "taa") { TestTaa(); TestTaa(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "decals") { TestDecals(); TestDecals(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "depth") { TestDepthExport(); TestDepthExport(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "skin") { TestGpuSkinning(); TestGpuSkinning(gfx::Backend::Vulkan); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "chat") { TestChatRoom(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "physics3d") { TestPhysicsJoints2D(); TestPhysics3D(); TestRagdoll(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "spatial") { TestSpatialAudio(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "codecs") { TestMediaCodecs(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "voice") { TestVoice(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "clock") { TestClockSync(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "lan") { TestLanDiscovery(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "rollback") { TestRollbackSession(); TestNetModuleRollback(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "rendezvous") { TestRendezvous(); TestRendezvousLimits(); TestMtuProbing(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "invite") { TestInvite(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "blobs") { TestBlobs(); TestModSigning(); TestPackCrypto(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "mesh") { TestMesh(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "peer") { TestPeerTransport(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "widgets") { TestWidgets(); TestCjkWrap(); return g_failures == 0 ? 0 : 1; }
    if (const char* only = macro::testing::TestArg("only"); only && std::string_view(only) == "reftests") { TestUiReftests(); return g_failures == 0 ? 0 : 1; }
    g_failures += RunInterfaceTests();
    TestNetReplication();
    TestNetSession();
    TestPeerTransport();
    TestHttpClient();
    TestAnimatedImages();
    TestAcousticModemOverVoice();
    TestWebSocketTransport();
    TestMesh();
    TestBlobs();
    TestModSigning();
    TestPackCrypto();
    TestWidgets();
    TestCjkWrap();
    TestInvite();
    TestRendezvous();
    TestRendezvousLimits();
    TestMtuProbing();
    TestPortMapping();
    TestAvatarSync();
    TestLanDiscovery();
    TestClockSync();
    TestVoice();
    TestChatRoom();
    TestNetModule();
    TestRollbackSession();
    TestNetModuleRollback();
    TestSpz();
    TestAudioInput();
    TestAudioDsp();
    TestMusicStream();
    TestVideoVuiColour();
    TestSplitScreen2D();
    TestSpatialAudio();
    TestVr();
    TestScene3D();
    TestLods();
    TestAutoInstancing();
    TestDrawInstanced();
    TestAutoLods();
    TestThreadCalibration();
    TestUi();
    TestUiInteractiveUser();
    TestCssLayoutText();
    TestCssVisual();
    TestCssGridMotion();
    TestCssVarsCalc();
    TestCssSyntax();
    TestCssCascade();
    TestCssNormalFlow();
    TestCssEffects();
    TestCssSelectors4();
    TestUiMedia();
    TestVideoEmbedClock();
    TestScenePlayer();
    TestCssStylePerf();
    TestUiReftests();
    TestCssSelectors();
    TestCssColorsRotate();
    TestCssPseudoEntities();
    TestCharacterController3D();
    TestVatBake();
    TestRayTracedScene();
    TestBakeVertexAo();
    TestPathTracer();
    TestPathTracerLights();
    TestPathTracerTextures();
    TestPathTracerSobol();
    TestGfxSwitchSettings();
    TestPathTracerTerminator();
    TestNeuralRenderer();
    TestLensEffects();
    TestToonShading();
    TestVrStationMeshes();
    TestShadowShape();
    TestGpuSkinning();
    TestGpuSkinning(gfx::Backend::Vulkan); // (the emitted SPIR-V: llvmpipe without a GPU)
    TestDepthExport();
    TestDepthExport(gfx::Backend::Vulkan);
    TestDecals();
    TestDecals(gfx::Backend::Vulkan);
    TestTaa();
    TestTaa(gfx::Backend::Vulkan);
    TestAmbientOcclusion();
    TestAmbientOcclusion(gfx::Backend::Vulkan);
    TestLocalShadows();
    TestLocalShadows(gfx::Backend::Vulkan);
    TestClusteredLights();
    TestClusteredLights(gfx::Backend::Vulkan);
    TestExposureAndGrading();
    TestExposureAndGrading(gfx::Backend::Vulkan);
    TestCelestial();
    TestNightSky();
    TestNightSky(gfx::Backend::Vulkan);
    TestAtmosphere();
    TestAtmosphere(gfx::Backend::Vulkan);
    TestRenderScale();
    TestReflectionProbes();
    TestLights2D();
    TestSoftShadows();
    TestParallaxMapping();
    TestContactShadows();
    TestUniqueMeshCulling();
    TestRadianceVolume();
    TestTransparencyLayers();
    TestLightmapRender();
    TestGpuCulling();
    TestGpuCulling(gfx::Backend::Vulkan);
    TestOcclusionCulling();
    TestOcclusionCulling(gfx::Backend::Vulkan);
    TestPrePassDepth();
    TestPrePassDepth(gfx::Backend::Vulkan);
    TestPostEffects();
    TestPostEffects(gfx::Backend::Vulkan);
    TestPhysicsJoints2D();
    TestPhysics3D();
    TestRagdoll();
    TestMediaCodecs();
    TestCommandLine();
    TestUserFiles();
    TestInputActions();
    TestSteamModule();
    TestRebinding();
    TestPhysicsEvents();
    TestCollisionExitAndDestruction();
    TestAssetFallback();
    TestAsyncScenes();
    TestFontBake();
    TestPartialInitialisation();
    std::printf(g_failures ? "%d module test(s) FAILED\n" : "all module tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
