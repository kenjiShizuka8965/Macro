// lab3d: manual test scenes for the 3D features (checklist: TESTING.md, "lab3d").
//   F1  physics sandbox   third-person capsule (CharacterController3D): steps, ramps, a ledge, a moving platform,
//                         boxes to push; B cloth, J liquid, T a ragdoll dummy (Y punches it, U makes it pull itself up); --character FILE.glb walks a glTF character instead of the
//                         capsule, its skirt / hair / sleeves swinging (SpringBones)
//   F2  rendering gallery material spheres, an instanced forest, a VAT crowd (400 swaying figures), sparks;
//                         H fog, A anti-aliasing, K shadows
//   F3  audio room        walk through a hall, a corridor and a small room with two sound sources; G ray-traced
//                         acoustics (occlusion through walls + reverb from the room) on / off, B binaural
//   F5  shapes and skies  every procedural shape (shapes::) in a row of materials under image-based skies
//                         (SkyManager): N next sky (crossfade), R turn the sky, --sky FILE.hdr adds your own
// Camera: right mouse drag (or arrows) to look, WASD to move, Shift faster. Space jumps (physics). R resets.
#include <chrono>
#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "macro/core/CameraRigs.hpp"
#include "macro/core/Celestial.hpp"
#include "macro/core/anim/Pose.hpp"
#include "macro/core/audio/Wav.hpp"
#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/core/Assets.hpp"
#include "macro/core/Components.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/SpringBones.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/audio/Acoustics.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/gfx/sim/Nedo.hpp"
#include <fstream>
#include <iterator>
#include "macro/core/render/Model3D.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/render/Environment.hpp"
#include "macro/core/render/Shapes.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/models/ModelsModule.hpp"
#include "macro/physics3d/CharacterController3D.hpp"
#include "macro/physics3d/IPhysicsWorld3D.hpp"
#include "macro/physics3d/Ragdoll.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/render/BakeLightmap.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/PauseMenu.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/spatial_audio/SpatialAudioModule.hpp"
#include "macro/core/ui/Imui.hpp"

using namespace macro;

namespace {

constexpr int kRate = 48000;
std::vector<std::byte> Wav(const std::vector<float>& samples) { return audio::EncodeWav16(samples, kRate); } // 16-bit mono, in memory
/// 2 s loops: a buzzy machine hum (110 Hz saw + noise) and a bell-like chime pattern.
std::vector<float> MakeHum() {
    std::vector<float> s(kRate * 2);
    std::uint32_t n = 1;
    float lp = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const float t = float(i) / kRate, saw = 2.0f * (t * 110.0f - std::floor(t * 110.0f)) - 1.0f;
        n = n * 1664525u + 1013904223u;
        lp += (float(n >> 8) / float(1u << 24) - 0.5f - lp) * 0.3f;
        s[i] = 0.35f * saw + 0.25f * std::sin(t * 55.0f * 6.2831853f) + 0.4f * lp;
    }
    return s;
}
std::vector<float> MakeChime() {
    std::vector<float> s(kRate * 2, 0.0f);
    const float notes[4] = {659.3f, 784.0f, 987.8f, 784.0f};
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < kRate / 2; ++i) {
            const float t = float(i) / kRate, env = std::exp(-t * 6.0f);
            s[std::size_t(k * kRate / 2 + i)] = 0.5f * env * (std::sin(t * notes[k] * 6.2831853f) + 0.3f * std::sin(t * notes[k] * 2.0f * 6.2831853f));
        }
    }
    return s;
}

bool g_parity = false; ///< --parity: draw only what every renderer supports (render_validate compares them)

/// A tube "figure" (8 x 8 vertices, three stacked bones) swaying left and right: the VAT crowd's source animation.
gltf::Model SwayingFigure() {
    gltf::Model m;
    m.nodes.resize(4);
    m.nodes[0].mesh = 0, m.nodes[0].skin = 0;
    m.nodes[1].name = "b0", m.nodes[1].children = {2};
    m.nodes[2].name = "b1", m.nodes[2].parent = 1, m.nodes[2].translation = {0, 0.6f, 0}, m.nodes[2].children = {3};
    m.nodes[3].name = "b2", m.nodes[3].parent = 2, m.nodes[3].translation = {0, 0.6f, 0};
    gltf::Primitive p;
    const int rings = 8, around = 8;
    for (int r = 0; r < rings; ++r) {
        const float y = 1.6f * float(r) / float(rings - 1), radius = 0.18f * (1.0f - 0.4f * y / 1.6f) + (r == rings - 1 ? -0.1f : 0.0f);
        for (int a = 0; a < around; ++a) {
            const float ang = 6.2831853f * float(a) / around;
            p.positions.push_back({std::cos(ang) * radius, y, std::sin(ang) * radius});
            p.normals.push_back({std::cos(ang), 0, std::sin(ang)});
            const float f = y / 0.6f;
            const int j0 = std::min(int(f), 2), j1 = std::min(j0 + 1, 2);
            const float w1 = j0 == j1 ? 0.0f : f - float(j0);
            p.joints.push_back({std::uint16_t(j0), std::uint16_t(j1), 0, 0});
            p.weights.push_back({1.0f - w1, w1, 0, 0});
        }
    }
    for (int r = 0; r + 1 < rings; ++r) {
        for (int a = 0; a < around; ++a) {
            const std::uint32_t i0 = std::uint32_t(r * around + a), i1 = std::uint32_t(r * around + (a + 1) % around);
            p.indices.insert(p.indices.end(), {i0, i0 + around, i1, i1, i0 + around, i1 + around});
        }
    }
    m.meshes.push_back({"figure", {p}, {}, {}});
    m.skins.push_back({"skin", {1, 2, 3}, {Mat4::Identity(), Mat4::Translation({0, -0.6f, 0}), Mat4::Translation({0, -1.2f, 0})}, -1});
    gltf::Animation a;
    const Quat l = Quat::AxisAngle({0, 0, 1}, 0.35f), c{}, r = Quat::AxisAngle({0, 0, 1}, -0.35f);
    a.samplers.push_back({{0.0f, 0.5f, 1.0f}, {l.x, l.y, l.z, l.w, r.x, r.y, r.z, r.w, l.x, l.y, l.z, l.w}, 4, gltf::AnimationSampler::Interpolation::Linear});
    a.samplers.push_back({{0.0f, 0.5f, 1.0f}, {c.x, c.y, c.z, c.w, l.x, l.y, l.z, l.w, c.x, c.y, c.z, c.w}, 4, gltf::AnimationSampler::Interpolation::Linear});
    a.channels.push_back({2, 0, gltf::AnimationChannel::Path::Rotation, -1});
    a.channels.push_back({3, 1, gltf::AnimationChannel::Path::Rotation, -1});
    a.duration = 1.0f;
    m.animations.push_back(a);
    return m;
}

Material3D Mat(std::uint32_t hex, float metallic = 0.0f, float roughness = 0.6f) {
    Material3D m;
    m.baseColor = Color::FromHex(hex), m.metallic = metallic, m.roughness = roughness;
    return m;
}

int g_startCloth = 0; // --cloth xpbd|nedo|both (bits 1, 2)

class LabModule final : public IModule {
public:
    LabModule(int scene, std::string character, std::string skyFile = {}) : m_scene(scene), m_characterFile(std::move(character)), m_skyFile(std::move(skyFile)) {}
    std::string_view Name() const override { return "Lab3D"; }

    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>(), m_r3 = ctx.services->Get<IRenderer3D>(), m_input = ctx.services->Get<IInput>();
        m_spatial = ctx.services->Get<ISpatialAudio>();
        if (!m_r2 || !m_r3) { return false; }
        m_log = ctx.log, m_profiler = ctx.profiler;
        if (ctx.events) { ctx.events->Subscribe<TextInputEvent>([this](const TextInputEvent& e) { m_typed.push_back(e.codepoint); }); } // (the F4 panel's text field)
        m_box = m_r3->CreateMesh(MakeBox({1, 1, 1}));
        m_sphere = m_r3->CreateMesh(MakeSphere(0.5f, 32, 16));
        m_plane = m_r3->CreateMesh(MakePlane({1, 1}, {1, 1}));
        BuildShapesAndSkies(ctx);
        // physics world (stepped here at 60 Hz)
        m_world = CreateBox3DPhysicsWorld();
        m_world->Initialize({});
        BuildPhysics();
        // the VAT crowd
        m_vat = BakeVat(SwayingFigure(), 0, 30.0f);
        for (VatPart& part : m_vat) { m_vatMeshes.push_back(m_r3->CreateMesh(part.mesh)); }
        // the character (optional)
        if (!m_characterFile.empty()) {
            const auto path = PathFromUtf8(m_characterFile);
            ctx.files->Mount("char", std::make_unique<DirectoryMount>(path.parent_path().empty() ? "." : Utf8FromPath(path.parent_path())));
            m_model = ctx.assets->LoadAsync<Model3D>("char://" + Utf8FromPath(path.filename()));
        }
        // audio room
        if (m_spatial) {
            ctx.files->Mount("lab", std::make_unique<MemoryMount>());
            auto write = [&](const char* uri, const std::vector<float>& pcm) { const auto b = Wav(pcm); ctx.files->Write(Uri(uri), b.data(), b.size()); };
            write("lab://hum.wav", MakeHum()), write("lab://chime.wav", MakeChime());
            m_humClip = ctx.assets->Load<SoundClip>("lab://hum.wav"), m_chimeClip = ctx.assets->Load<SoundClip>("lab://chime.wav");
            BuildAudioRoom();
        }
        // NeDO weights (assets/nedo, from the released checkpoint; tools/nedo/convert.py)
        for (const char* path : {"assets/nedo/nedo-2026-12-08.bin", "../assets/nedo/nedo-2026-12-08.bin", "../../assets/nedo/nedo-2026-12-08.bin"}) {
            std::ifstream in(path, std::ios::binary);
            if (!in) { continue; }
            const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
            gfx::NedoWeights w;
            std::string error;
            if (w.Parse(std::as_bytes(std::span(bytes)), &error)) { m_nedo = std::make_shared<const std::vector<float>>(std::move(w.data)); }
            else { ctx.log->Warn("Lab3D", "{}: {}", path, error); }
            break;
        }
        m_cloth = (g_startCloth & 1) != 0, m_nedoCloth = (g_startCloth & 2) != 0 && m_nedo;
        if (!m_nedo) { ctx.log->Warn("Lab3D", "NeDO weights not found (assets/nedo/nedo-2026-12-08.bin; run from the repository root): N disabled"); }
        m_assets = ctx.assets;
        EngineContext c = ctx;
        ctx.scheduler->Add("Lab3D.Update", Phase::Update, [this, c](World& w, const FrameTime& t) { Update(c, w, std::min(t.unscaledDeltaTime, 0.1f)); }, ctx.owner, 0);
        ctx.scheduler->Add("Lab3D.Draw", Phase::Render, [this](World&, const FrameTime&) { Draw(); }, ctx.owner, 0);
        SetScene(*ctx.world, m_scene);
        return true;
    }
    void Shutdown(EngineContext&) override {
        m_sky.reset(); // (its textures go while the renderer is still there)
        m_dummy.Destroy(), m_charDoll.Destroy(); // (their bodies first, while the world is there)
        if (m_world) { m_world->Shutdown(); }
    }

private:
    struct Prop { BodyId body; Vec3 size; Material3D material; bool sphere = false; };
    struct Wall { Vec3 centre, size; Material3D material; };

    BodyId AddBox(Vec3 centre, Vec3 size, BodyType type, const Material3D& m, Quat rot = {}) {
        BodyDesc3D bd;
        bd.type = type, bd.position = centre, bd.rotation = rot;
        const BodyId b = m_world->CreateBody(bd);
        ShapeDesc3D sd;
        sd.kind = ShapeKind3D::Box, sd.halfExtents = size * 0.5f, sd.density = 300.0f;
        m_world->AddShape(b, sd);
        m_props.push_back({b, size, m});
        return b;
    }

    void BuildPhysics() {
        AddBox({0, -0.5f, 0}, {60, 1, 60}, BodyType::Static, Mat(0x3E4A3DFF));
        // steps: 0.2 (climb), 0.35 (climb, the limit), 0.6 (blocks)
        AddBox({4, 0.1f, -4}, {2, 0.2f, 2}, BodyType::Static, Mat(0x7A8C99FF));
        AddBox({6, 0.175f, -4}, {2, 0.35f, 2}, BodyType::Static, Mat(0x8FA3B3FF));
        AddBox({8, 0.3f, -4}, {2, 0.6f, 2}, BodyType::Static, Mat(0xA9BCCCFF));
        // ramps: 25 degrees (walkable) and 60 degrees (slides you off)
        AddBox({-5, 0.6f, -6}, {6, 0.2f, 3}, BodyType::Static, Mat(0x6E8B5AFF), Quat::AxisAngle({0, 0, 1}, 0.436f));
        AddBox({-5, 1.2f, 2}, {3, 0.2f, 3}, BodyType::Static, Mat(0xB0574BFF), Quat::AxisAngle({0, 0, 1}, 1.047f));
        // a 1.5 m ledge (coyote time: jump just after walking off) and a wall
        AddBox({0, 0.75f, 8}, {4, 1.5f, 4}, BodyType::Static, Mat(0x9C8A6EFF));
        AddBox({12, 1.5f, 0}, {0.5f, 3, 10}, BodyType::Static, Mat(0x5B5F66FF));
        // pushable crates (a stack) and a moving platform
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3 - y; ++x) { m_crates.push_back(AddBox({-2.0f + float(x) * 0.62f + float(y) * 0.31f, 0.3f + float(y) * 0.6f, -10}, {0.6f, 0.6f, 0.6f}, BodyType::Dynamic, Mat(0xC88A3AFF))); }
        }
        m_platform = AddBox({4, 0.15f, 6}, {2.5f, 0.3f, 2.5f}, BodyType::Kinematic, Mat(0x3A7BC8FF));
        CharacterDesc3D d;
        m_character = std::make_unique<CharacterController3D>(*m_world, d, Vec3{0, 0.5f, 0});
    }

    void BuildAudioRoom() {
        // A 14 x 4 x 10 m hall (x -7..7, z -10..0), a 2 m wide corridor going +z from its middle (z 0..10), and a small
        // 4 x 3 x 4 m room at the end (z 10..14) - walls 0.3 m thick, a doorway into each.
        const Material3D wall = Mat(0xB8B2A6FF), floor = Mat(0x55504AFF);
        auto add = [&](Vec3 lo, Vec3 hi, const Material3D& m) { m_walls.push_back({(lo + hi) * 0.5f, hi - lo, m}); };
        add({-7, -0.3f, -10}, {7, 0, 0}, floor), add({-1, -0.3f, 0}, {1, 0, 10}, floor), add({-2, -0.3f, 10}, {2, 0, 14}, floor);
        add({-7, 4, -10}, {7, 4.3f, 0}, wall), add({-1, 3, 0}, {1, 3.3f, 10}, wall), add({-2, 3, 10}, {2, 3.3f, 14}, wall);
        add({-7.3f, 0, -10}, {-7, 4, 0}, wall), add({7, 0, -10}, {7.3f, 4, 0}, wall), add({-7, 0, -10.3f}, {7, 4, -10}, wall);
        add({-7, 0, 0}, {-1, 4, 0.3f}, wall), add({1, 0, 0}, {7, 4, 0.3f}, wall), add({-1, 3, 0}, {1, 4, 0.3f}, wall); // hall's front wall + doorway
        add({-1.3f, 0, 0.3f}, {-1, 3, 10}, wall), add({1, 0, 0.3f}, {1.3f, 3, 10}, wall);                              // corridor sides
        add({-2, 0, 10}, {-1, 3, 10.3f}, wall), add({1, 0, 10}, {2, 3, 10.3f}, wall);                                    // small room's doorway wall
        add({-2.3f, 0, 10}, {-2, 3, 14}, wall), add({2, 0, 10}, {2.3f, 3, 14}, wall), add({-2, 0, 14}, {2, 3, 14.3f}, wall);
        const auto concrete = m_acoustics.AddMaterial({0.02f, 0.01f});
        for (const Wall& w : m_walls) {
            const Vec3 lo = w.centre - w.size * 0.5f, hi = w.centre + w.size * 0.5f;
            std::vector<Vec3> p;
            for (int i = 0; i < 8; ++i) { p.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z}); }
            const std::vector<std::uint32_t> idx{0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5};
            m_acoustics.AddMesh(p, idx, concrete);
        }
        m_acoustics.Build();
    }

    void SetScene(World& w, int scene) {
        m_scene = scene;
        m_yaw = 0, m_pitch = -0.15f;
        if (scene == 3) { m_eye = {0, 1.7f, -5}; } else if (scene == 2) { m_eye = {0, 2.0f, 9}; } else if (scene == 4) { m_eye = {0, 2.2f, 9}, m_pitch = -0.12f; }
        // audio entities only in the audio room
        for (Entity e : m_audioEntities) { w.Destroy(e); }
        m_audioEntities.clear();
        if (m_spatial) {
            m_spatial->SetAcoustics(scene == 3 && m_acousticsOn ? &m_acoustics : nullptr);
            if (scene == 3) {
                m_listener = w.Create();
                w.Add<Transform3D>(m_listener);
                SpatialListener l;
                l.binaural = m_binaural;
                w.Add<SpatialListener>(m_listener, l);
                m_audioEntities.push_back(m_listener);
                auto source = [&](Vec3 at, SoundHandle clip, float volume) {
                    const Entity e = w.Create();
                    w.Add<Transform3D>(e, {at, {}, {1, 1, 1}});
                    AudioEmitter em;
                    em.clip = clip, em.volume = volume, em.loop = true, em.playing = true;
                    w.Add<AudioEmitter>(e, em);
                    SpatialEmitter se;
                    se.minDistance = 1.0f, se.maxDistance = 30.0f;
                    w.Add<SpatialEmitter>(e, se);
                    m_audioEntities.push_back(e);
                };
                source({4, 1.2f, -6}, m_humClip, 0.7f);  // a machine in the hall's far corner
                source({0, 1.5f, 12}, m_chimeClip, 0.8f); // a chime in the small room
            }
        }
    }

    void Update(const EngineContext& ctx, World& w, float dt) {
        m_dt = dt, m_time += dt;
        if (!m_input) { return; }
        if (m_input->WasKeyPressed(Key::F4)) { m_panel = !m_panel; }
        if (m_panel) { Panel(dt); }
        if (m_panel && (m_ui.WantMouse() || m_ui.WantKeyboard())) { return; } // the panel has the input this step
        if (m_input->WasKeyPressed(Key::F1)) { SetScene(w, 1); }
        if (m_input->WasKeyPressed(Key::F2)) { SetScene(w, 2); }
        if (m_input->WasKeyPressed(Key::F3)) { SetScene(w, 3); }
        if (m_input->WasKeyPressed(Key::F5)) { SetScene(w, 4); }
        if (m_sky) {
            if (m_scene == 4 && m_input->WasKeyPressed(Key::N)) { NextSky(); }
            if (m_scene == 4 && m_input->WasKeyPressed(Key::R)) { m_skyTurning = !m_skyTurning; }
            if (m_skyTurning) { m_sky->SetRotation(m_sky->Rotation() + dt * 0.3f); }
            m_sky->Update(dt);
        }
        // look: right mouse drag or arrows
        if (m_input->IsMouseDown(MouseButton::Right)) { const Vec2 d = m_input->MouseDelta(); m_yaw -= d.x * 0.005f, m_pitch -= d.y * 0.005f; }
        m_yaw += (float(m_input->IsKeyDown(Key::Left)) - float(m_input->IsKeyDown(Key::Right))) * dt * 1.8f;
        m_pitch += (float(m_input->IsKeyDown(Key::Up)) - float(m_input->IsKeyDown(Key::Down))) * dt * 1.2f;
        m_pitch = std::clamp(m_pitch, -1.4f, 1.4f);
        const Vec3 forward{-std::sin(m_yaw), 0, -std::cos(m_yaw)}, right{std::cos(m_yaw), 0, -std::sin(m_yaw)};
        Vec3 wish = forward * (float(m_input->IsKeyDown(Key::W)) - float(m_input->IsKeyDown(Key::S))) + right * (float(m_input->IsKeyDown(Key::D)) - float(m_input->IsKeyDown(Key::A)));
        if (const float l = wish.Length(); l > 1) { wish = wish * (1 / l); }
        if (m_scene == 1) {
            if (m_input->WasKeyPressed(Key::B)) { m_cloth = !m_cloth, m_clothBody = {}, m_r3->ResetSimulation(2); }
            if (m_input->WasKeyPressed(Key::N) && m_nedo) { m_nedoCloth = !m_nedoCloth, m_nedoBody = {}, m_r3->ResetSimulation(5); }
            if (m_input->WasKeyPressed(Key::J)) { m_liquid = !m_liquid, m_liquidStarted = false, m_r3->ResetSimulation(3); }
            if (m_input->WasKeyPressed(Key::R)) { m_character->Teleport({0, 0.5f, 0}), m_springs.Reset(); }
            const Model3D* charModel = m_model.IsValid() && m_assets && m_assets->State(m_model.id) == AssetState::Loaded ? m_assets->Get(m_model) : nullptr;
            if (charModel && m_charWorldKnown && m_input->WasKeyPressed(Key::T)) { // with --character: the character itself goes limp (T again: up)
                auto& data = const_cast<Model3D*>(charModel)->data; // (the lab owns this asset alone)
                if (!m_charDoll.Active()) {
                    if (m_charSkeleton.Count() == 0) { m_charSkeleton = anim::Skeleton::FromModel(data); }
                    m_charPose.resize(data.nodes.size());
                    for (std::size_t i = 0; i < data.nodes.size(); ++i) { m_charPose[i] = {data.nodes[i].translation, data.nodes[i].rotation, data.nodes[i].scale}; }
                    m_charStanding = m_charPose;
                    std::vector<Mat4> modelSpace;
                    anim::ModelSpace(m_charSkeleton, m_charPose, modelSpace);
                    const RagdollDesc desc = RagdollDesc::Humanoid(m_charSkeleton);
                    if (desc.bones.empty()) { m_log->Warn("Lab3D", "ragdoll: no humanoid bones found in the character (Hips / Head ...)"); }
                    else if (m_charDoll.Create(*m_world, m_charSkeleton, desc, modelSpace, m_charWorld, m_character->Velocity())) {
                        m_log->Info("Lab3D", "ragdoll: the character, {} bodies", m_charDoll.BodyCount());
                    }
                } else {
                    const Vec3 root = m_charDoll.RootPosition();
                    m_charDoll.Destroy();
                    anim::ApplyToModel(m_charStanding, data);
                    m_character->Teleport({root.x, root.y + 0.3f, root.z}), m_springs.Reset();
                }
            } else if (m_input->WasKeyPressed(Key::T)) { // a ragdoll dummy tossed out 4 m ahead (a little to the side), falling forwards
                if (m_dummySkeleton.Count() == 0) { m_dummySkeleton = DummyHumanoidSkeleton(1.75f); }
                std::vector<Mat4> modelSpace;
                anim::ModelSpace(m_dummySkeleton, m_dummySkeleton.rest, modelSpace);
                const Vec3 fwd{-std::sin(m_facing), 0, -std::cos(m_facing)};
                const Mat4 place = Mat4::Trs(m_character->Feet() + fwd * 4.0f + Vec3{fwd.z, 0.3f, -fwd.x} * 1.2f + Vec3{0, 0.3f, 0}, Quat::AxisAngle({0, 1, 0}, m_facing + 3.14159265f), {1, 1, 1});
                m_dummy.Create(*m_world, m_dummySkeleton, RagdollDesc::Humanoid(m_dummySkeleton), modelSpace, place, fwd * 2.5f);
                m_dummyPlace = place, m_dummyDrive = false;
            }
            if (m_charDoll.Active() && m_input->WasKeyPressed(Key::Y)) { // the limp character: a shove from behind the camera
                const Vec3 fwd{-std::sin(m_facing), 0, -std::cos(m_facing)};
                m_charDoll.ApplyImpulse(m_charSkeleton.Find("Hips"), fwd * 150.0f + Vec3{0, 60.0f, 0});
            } else if (m_dummy.Active() && m_input->WasKeyPressed(Key::Y)) { // a punch to the chest, away from you
                const Vec3 fwd{-std::sin(m_facing), 0, -std::cos(m_facing)};
                m_dummy.ApplyImpulse(m_dummySkeleton.Find("Spine2"), fwd * 120.0f + Vec3{0, 40.0f, 0});
            }
            if (m_dummy.Active() && m_input->WasKeyPressed(Key::U)) { m_dummyDrive = !m_dummyDrive; } // active ragdoll: pull towards standing
            CharacterInput3D in;
            in.move = wish * (m_input->IsKeyDown(Key::LeftShift) ? 1.0f : 0.6f);
            in.jumpPressed = m_input->WasKeyPressed(Key::Space), in.jumpHeld = m_input->IsKeyDown(Key::Space);
            // fixed 60 Hz steps
            m_accumulator += dt;
            int steps = 0;
            while (m_accumulator >= 1.0f / 60 && steps < 4) {
                const float x = 4 + 3 * std::sin(m_time * 0.5f);
                m_world->SetLinearVelocity(m_platform, {1.5f * std::cos(m_time * 0.5f), 0, 0});
                (void)x;
                if (!m_charDoll.Active()) { m_character->Update(in, 1.0f / 60); } // (limp: the controller waits)
                in.jumpPressed = false;
                if (m_dummy.Active() && m_dummyDrive) {
                    std::vector<Mat4> standing;
                    anim::ModelSpace(m_dummySkeleton, m_dummySkeleton.rest, standing);
                    const Vec3 root = m_dummy.RootPosition();
                    m_dummy.Drive(standing, Mat4::Trs({root.x, 0.05f, root.z}, RotationOf(m_dummyPlace), {1, 1, 1}), 0.25f, 1.0f / 60);
                }
                m_world->Step(1.0f / 60);
                m_accumulator -= 1.0f / 60, ++steps;
            }
            if (steps == 4) { m_accumulator = 0; } // drop a backlog (a slow frame) instead of running fast afterwards
            if (wish.Length() > 0.1f) { m_facing = std::atan2(-wish.x, -wish.z); }
        } else {
            const float speed = m_input->IsKeyDown(Key::LeftShift) ? 8.0f : 3.0f;
            Vec3 move = wish * (speed * dt);
            if (m_scene == 3) { // walls stop you (a radius-0.3 point against the wall boxes)
                const Vec3 next = m_eye + move;
                for (const Wall& wl : m_walls) {
                    const Vec3 lo = wl.centre - wl.size * 0.5f - Vec3{0.3f, 0, 0.3f}, hi = wl.centre + wl.size * 0.5f + Vec3{0.3f, 0, 0.3f};
                    if (next.x > lo.x && next.x < hi.x && next.z > lo.z && next.z < hi.z && m_eye.y > lo.y && m_eye.y < hi.y) { move = {}; break; }
                }
            }
            m_eye = m_eye + move;
            if (m_scene == 2) {
                if (m_input->WasKeyPressed(Key::H)) { m_fog = !m_fog; }
                if (m_input->WasKeyPressed(Key::K)) { m_shadows = !m_shadows; }
                if (m_input->WasKeyPressed(Key::Num3)) { m_softShadows = !m_softShadows; }
                if (m_input->WasKeyPressed(Key::Num4)) { m_sweptLights = !m_sweptLights; }
                if (m_input->WasKeyPressed(Key::Num6)) { // a small room: off -> live light -> baked lightmap (bounces, soft colour bleed)
                    m_bakedRoom = (m_bakedRoom + 1) % 3;
                    if (m_bakedRoom == 1) { m_eye = kRoomAt + Vec3{2.0f, 1.4f, 3.2f}, m_yaw = 0.558f, m_pitch = -0.12f; } // (look into it)
                    m_log->Info("Lab3D", "room: {}", m_bakedRoom == 0 ? "off" : m_bakedRoom == 1 ? "live light" : "baked lightmap");
                }
                if (m_input->WasKeyPressed(Key::Num5)) { // a see-through knot: off -> sorted draws -> per-pixel layers (OIT)
                    m_knot = (m_knot + 1) % 3;
                    m_log->Info("Lab3D", "transparent knot: {}", m_knot == 0 ? "off" : m_knot == 1 ? "sorted draws" : "per-pixel layers (8)");
                }
                if (m_input->WasKeyPressed(Key::T)) { m_rt.shadows = !m_rt.shadows; }
                if (m_input->WasKeyPressed(Key::P)) { m_ao = !m_ao, m_log->Info("Lab3D", "ambient occlusion {}", m_ao ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::O)) { m_rt.hybridShadows = !m_rt.hybridShadows; }
                if (m_input->WasKeyPressed(Key::X)) { m_autoExposure = !m_autoExposure, m_log->Info("Lab3D", "auto exposure {}", m_autoExposure ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::V)) { m_ssr = !m_ssr, m_log->Info("Lab3D", "screen-space reflections {}", m_ssr ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::L)) { m_dof = !m_dof, m_log->Info("Lab3D", "depth of field {}", m_dof ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::M)) { m_motionBlur = !m_motionBlur, m_log->Info("Lab3D", "motion blur {}", m_motionBlur ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::Period)) { m_hour = std::fmod(m_hour + 0.5, 24.0), m_log->Info("Lab3D", "sky time {:.1f} UTC", m_hour); }
                if (m_input->WasKeyPressed(Key::Comma)) { m_hour = std::fmod(m_hour + 23.5, 24.0), m_log->Info("Lab3D", "sky time {:.1f} UTC", m_hour); }
                if (m_input->WasKeyPressed(Key::C)) { m_atmosphere = !m_atmosphere, m_log->Info("Lab3D", "atmosphere {}", m_atmosphere ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::Z)) { m_grading = !m_grading, m_log->Info("Lab3D", "colour grading {}", m_grading ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::Y)) { m_rt.reflections = !m_rt.reflections; }
                if (m_input->WasKeyPressed(Key::U)) { m_rt.fovea = m_rt.fovea == 0.0f ? 0.5f : m_rt.fovea == 0.5f ? 0.25f : 0.0f; }
                if (m_input->WasKeyPressed(Key::A) && m_input->IsKeyDown(Key::LeftControl)) {}
                if (m_input->WasKeyPressed(Key::G) && ctx.settings) { // bloom (the render.bloom setting)
                    const bool on = ctx.settings->Get("render.bloom") == 0.0;
                    ctx.settings->Set("render.bloom", on ? 1.0 : 0.0);
                    m_log->Info("Lab3D", "bloom {}", on ? "on" : "off");
                }
                m_bloom = ctx.settings && ctx.settings->Get("render.bloom") != 0.0;
                if (m_input->WasKeyPressed(Key::Num2)) { m_split = !m_split, m_log->Info("Lab3D", "split screen {}", m_split ? "on" : "off"); }
                if (m_input->WasKeyPressed(Key::Num1)) {
                    m_aa = m_aa == View3D::AntiAlias::Smaa ? View3D::AntiAlias::Taa : m_aa == View3D::AntiAlias::Taa ? View3D::AntiAlias::Fxaa : m_aa == View3D::AntiAlias::Fxaa ? View3D::AntiAlias::None : View3D::AntiAlias::Smaa;
                }
            }
            if (m_scene == 3 && m_spatial) {
                if (m_input->WasKeyPressed(Key::G)) {
                    m_acousticsOn = !m_acousticsOn;
                    m_spatial->SetAcoustics(m_acousticsOn ? &m_acoustics : nullptr);
                }
                if (m_input->WasKeyPressed(Key::B)) {
                    m_binaural = !m_binaural;
                    if (auto* l = w.Get<SpatialListener>(m_listener)) { l->binaural = m_binaural; }
                }
                if (auto* t = w.Get<Transform3D>(m_listener)) { t->position = m_eye, t->rotation = Quat::AxisAngle({0, 1, 0}, m_yaw); }
                if (m_roomFrames++ % 30 == 0) { m_room = m_acoustics.EstimateRoom(m_eye, 256); } // (HUD only: twice a second)
            }
        }
        (void)ctx;
    }

    /// F4: the scene's switches as an immediate-mode panel (imui) - the same state the keys flip.
    void Panel(float dt) {
        m_ui.BeginFrame(imui::InputFrom(*m_input, m_typed, dt));
        m_typed.clear();
        if (m_ui.Begin("Lab 3D (F4)", {16, 16}, {330, 430})) {
            m_ui.TextColored(m_ui.style.textDim, Format("scene {}  {:.0f} fps", m_scene, m_dt > 0 ? 1.0f / m_dt : 0.0f));
            if (m_ui.CollapsingHeader("Lighting")) {
                m_ui.Checkbox("shadows (K)", &m_shadows), m_ui.SameLine(), m_ui.Checkbox("soft+contact (3)", &m_softShadows), m_ui.SameLine(), m_ui.Checkbox("256 swept lights (4)", &m_sweptLights), m_ui.SameLine(), m_ui.Checkbox("fog (H)", &m_fog);
                m_ui.Checkbox("ambient occlusion (P)", &m_ao);
                m_ui.Checkbox("sky + eclipse (C)", &m_atmosphere);
                float hour = float(m_hour);
                if (m_ui.SliderFloat("UTC hour", &hour, 0.0f, 24.0f)) { m_hour = hour; }
                m_ui.Tooltip("12 Aug 2026 over Bilbao: totality at 18:27");
            }
            if (m_ui.CollapsingHeader("Ray tracing")) {
                m_ui.Checkbox("RT shadows (T)", &m_rt.shadows), m_ui.SameLine(), m_ui.Checkbox("hybrid (O)", &m_rt.hybridShadows);
                m_ui.Checkbox("RT reflections (Y)", &m_rt.reflections);
                m_ui.SliderFloat("selective rate", &m_rt.reflectionRate, 0.0f, 1.0f);
                m_ui.Tooltip("0: every pixel; above 0 a blue-noise subset weighted 1/p (needs TAA)");
                m_ui.SliderFloat("fovea", &m_rt.fovea, 0.0f, 1.0f);
                m_ui.Checkbox("path trace (reference)", &m_rt.pathTrace);
                m_ui.Checkbox("forest impostors (35 m+)", &m_impostors);
                m_ui.Tooltip("the whole view path traced and accumulated while nothing moves (slow)");
                m_ui.SliderInt("bounces", &m_rt.pathBounces, 1, 6);
            }
            if (m_ui.CollapsingHeader("Camera")) {
                m_ui.Checkbox("auto exposure (X)", &m_autoExposure), m_ui.SameLine(), m_ui.Checkbox("grading (Z)", &m_grading);
                m_ui.Checkbox("SSR (V)", &m_ssr), m_ui.SameLine(), m_ui.Checkbox("DoF (L)", &m_dof), m_ui.SameLine(), m_ui.Checkbox("blur (M)", &m_motionBlur);
                static const std::string_view aa[] = {"none", "FXAA", "SMAA", "TAA"};
                int a = m_aa == View3D::AntiAlias::Fxaa ? 1 : m_aa == View3D::AntiAlias::Smaa ? 2 : m_aa == View3D::AntiAlias::Taa ? 3 : 0;
                m_ui.Checkbox("lens effects", &m_lens.enabled);
                m_ui.SliderFloat("vignette", &m_lens.vignette, 0.0f, 1.0f), m_ui.SliderFloat("chromatic px", &m_lens.chromatic, 0.0f, 8.0f);
                m_ui.SliderFloat("grain", &m_lens.grain, 0.0f, 0.3f), m_ui.SliderFloat("sharpen", &m_lens.sharpen, 0.0f, 1.0f);
                if (m_ui.Combo("anti-aliasing", &a, aa)) { m_aa = a == 1 ? View3D::AntiAlias::Fxaa : a == 2 ? View3D::AntiAlias::Smaa : a == 3 ? View3D::AntiAlias::Taa : View3D::AntiAlias::None; }
            }
            if (m_profiler && m_ui.CollapsingHeader("Profiler", false)) { imui::ProfilerPanel(m_ui, *m_profiler); }
            if (m_ui.CollapsingHeader("Notes", false)) {
                m_ui.InputText("note", m_note, 200);
                if (m_ui.Button("log it")) { m_log->Info("Lab3D", "note: {}", m_note); }
            }
        }
        m_ui.End();
        m_ui.EndFrame();
    }

    /// One 3D view of the current scene into `target` (split screen: once per player).
    void RenderView(TextureId target, const Camera3D& camera) {
        m_r3->BeginView(target, camera, Color::FromHex(m_scene == 3 ? 0x101114FF : 0x8DB4D8FF));
        if (m_scene == 2 && m_sweptLights) { m_r3->SetAmbient(Color::FromHex(0x10141CFF), Color::FromHex(0x080706FF)); }
        else { m_r3->SetAmbient(Color::FromHex(0x9FB4CCFF), Color::FromHex(0x3A332CFF)); }
        ShadowSettings sh;
        sh.distance = 40.0f;
        sh.cascades = g_parity ? 1 : 4; // (gfx; the renderer comparison keeps one map like GL)
        sh.softness = m_softShadows ? 0.01f : 0.0f, sh.contactShadows = m_softShadows ? 0.3f : 0.0f; // (key 3: soft + contact shadows)
        if (m_scene == 2 && m_sweptLights) { // key 4: 256 coloured lights drifting over the gallery floor, through a radiance-sweep grid
            View3D::RadianceVolume rv;
            rv.enabled = true, rv.origin = {-16, 0, -12}, rv.cell = 0.5f, rv.nx = 64, rv.ny = 8, rv.nz = 48, rv.followCamera = true; // (32 x 24 m around you)
            m_r3->SetRadianceVolume(rv);
            for (int i = 0; i < 256; ++i) {
                const float a = float(i) * 2.399963f + m_time * (0.15f + 0.002f * float(i % 37)), radius = 2.0f + float(i % 16) * 0.8f;
                const Color c = Color::FromHex(i % 4 == 0 ? 0xFF8A3DFF : i % 4 == 1 ? 0x3D9BFFFF : i % 4 == 2 ? 0x7DFF6BFF : 0xFF5FD2FF);
                m_r3->AddLight(Light3D::Point({std::cos(a) * radius * 1.2f, 0.4f + 0.3f * float(i % 3), -1.0f + std::sin(a) * radius * 0.6f}, c, 1.2f, 6.0f));
            }
        }
        m_r3->SetShadows(sh);
        m_r3->SetAntiAlias(m_aa);
        m_r3->SetBloom(m_bloom);
        m_r3->SetAmbientOcclusion({.enabled = m_ao});
        m_r3->SetAutoExposure({.enabled = m_autoExposure, .dt = std::min(m_dt, 0.1f)});
        View3D::ColorGrading grade; // (a warm, punchy look)
        grade.enabled = m_grading, grade.temperature = 0.6f, grade.contrast = 1.12f, grade.saturation = 1.15f, grade.lift[2] = 0.02f;
        m_r3->SetColorGrading(grade);
        if (!m_atmosphere || m_scene != 2) { m_r3->SetAtmosphere({.enabled = m_atmosphere, .aerialScale = 20.0f}); }
        View3D::DepthOfField dof;
        dof.enabled = m_dof, dof.focusDistance = 8.0f, dof.fStop = 2.0f;
        View3D::ScreenSpaceReflections ssr;
        ssr.enabled = m_ssr;
        View3D::MotionBlur blur;
        blur.enabled = m_motionBlur;
        m_r3->SetPostEffects(ssr, dof, blur);
        m_r3->SetLens(m_lens);
        if (m_scene == 1) { DrawPhysics(); }
        else if (m_scene == 2) { DrawGallery(); }
        else if (m_scene == 4) { DrawShapes(); }
        else { DrawAudioRoom(); }
        m_r3->EndView();
    }

    void Draw() {
        const Vec2 window = m_input ? m_input->WindowSize() : Vec2{1280, 720};
        const bool split = m_split && m_scene == 2; // (key 2 in the gallery: two players, two cameras)
        const int w = std::max(int(window.x) / (split ? 2 : 1), 64), h = std::max(int(window.y), 64);
        if (!m_target.IsValid() || w != m_tw || h != m_th) {
            if (m_target.IsValid()) { m_r3->DestroyViewTarget(m_target); }
            if (m_target2.IsValid()) { m_r3->DestroyViewTarget(m_target2), m_target2 = {}; }
            m_target = m_r3->CreateViewTarget(w, h), m_tw = w, m_th = h;
        }
        if (split && !m_target2.IsValid()) { m_target2 = m_r3->CreateViewTarget(w, h); }
        Vec3 eye = m_eye, look{-std::sin(m_yaw) * std::cos(m_pitch), std::sin(m_pitch), -std::cos(m_yaw) * std::cos(m_pitch)};
        if (m_scene == 1) { // third person behind the character
            const Vec3 feet = m_character->Feet() + Vec3{0, 1.2f, 0};
            eye = feet - look * 5.0f;
            look = feet - eye;
        }
        Camera3D camera = Camera3D::LookAt(eye, eye + look, float(w) / float(h) > 1.2f ? 1.0f : 1.2f);
        camera.zNear = 0.05f, camera.zFar = 300.0f;
        m_simDt = m_dt;
        RenderView(m_target, camera);
        SpriteDraw s;
        s.texture = m_target, s.space = DrawSpace::Canvas, s.transform.position = {split ? 0.25f : 0.5f, 0.5f}, s.size = {split ? 0.5f : 1.0f, 1}, s.layer = -30000;
        m_r2->DrawSprite(s);
        if (split) { // player 2: a camera circling the gallery (its own culling, shadows and post effects)
            const float a = float(m_time) * 0.15f;
            const Vec3 eye2{std::sin(a) * 14.0f, 4.0f, -4.0f + std::cos(a) * 14.0f};
            Camera3D camera2 = Camera3D::LookAt(eye2, {0, 1.0f, -4.0f}, 1.2f);
            camera2.zNear = 0.05f, camera2.zFar = 300.0f;
            m_simDt = 0.0f; // (simulations step once a frame: in the first view)
            RenderView(m_target2, camera2);
            s.texture = m_target2, s.transform.position = {0.75f, 0.5f};
            m_r2->DrawSprite(s);
            m_r2->DrawRect({0.5f, 0.5f}, {0.003f, 1.0f}, 0.0f, Color{0, 0, 0, 1}, -29000, DrawSpace::Canvas); // the divider
            m_r2->DrawText("P1", {0.01f, 0.97f}, 0.03f, Color{1, 0.9f, 0.3f, 1}, 30000, DrawSpace::Canvas); // per-player HUD
            m_r2->DrawText("P2", {0.51f, 0.97f}, 0.03f, Color{0.4f, 0.8f, 1, 1}, 30000, DrawSpace::Canvas);
        }
        Hud();
    }

    void DrawBoxAt(Vec3 c, Vec3 size, const Material3D& m, Quat rot = {}) { m_r3->Draw(m_box, m, Mat4::Trs(c, rot, size)); }

    void DrawPhysics() {
        m_r3->AddLight(Light3D::Sun({-0.5f, -1.0f, -0.35f}, Color::FromHex(0xFFF4E0FF), 2.5f, true));
        for (const Prop& p : m_props) { DrawBoxAt(m_world->GetPosition(p.body), p.size, p.material, m_world->GetRotation(p.body)); }
        for (const Ragdoll::Part& part : m_dummy.Parts()) { // the ragdoll dummy: a box along each capsule, spheres at its ends
            const Vec3 pos = m_world->GetPosition(part.body);
            const Quat rot = m_world->GetRotation(part.body);
            const Vec3 a = pos + rot.Rotate(part.capsuleA), b = pos + rot.Rotate(part.capsuleB);
            const Material3D skin = Mat(m_dummyDrive ? 0x6FB7E8FF : 0xD9A066FF, 0.0f, 0.5f);
            const float d = part.radius * 2.0f;
            m_r3->Draw(m_sphere, skin, Mat4::Trs(a, {}, {d, d, d}));
            m_r3->Draw(m_sphere, skin, Mat4::Trs(b, {}, {d, d, d}));
            if ((b - a).Length() > 1e-3f) { DrawBoxAt((a + b) * 0.5f, {d * 0.9f, d * 0.9f, (b - a).Length()}, skin, cam::LookRotation(b - a)); }
        }
        const Vec3 feet = m_character->Feet();
        const Quat facing = Quat::AxisAngle({0, 1, 0}, m_facing);
        const Model3D* model = m_model.IsValid() && m_assets && m_assets->State(m_model.id) == AssetState::Loaded ? m_assets->Get(m_model) : nullptr; // (loading in the background: the capsule meanwhile)
        if (model) { // the glTF character, scaled to 1.7 m, its bone chains swinging
            auto* mutableModel = const_cast<Model3D*>(model); // (the lab owns this asset alone)
            if (!m_springsReady) { m_springs.Setup(mutableModel->data), m_springsReady = true, m_log->Info("Lab3D", "spring bones: {} bones, {} colliders", m_springs.BoneCount(), m_springs.ColliderCount()); }
            const float height = std::max(model->bounds.max.y - model->bounds.min.y, 1e-3f), s = 1.7f / height;
            const Quat modelFacing = Quat::AxisAngle({0, 1, 0}, m_facing + 3.14159265f); // glTF models face +Z; the lab's heading is -Z
            if (!m_centreKnown) { // stand the character on its hips (the bounds' centre includes hair / skirt at the back)
                m_centre = model->bounds.Center(), m_centreKnown = true;
                for (const gltf::Node& n : model->data.nodes) {
                    std::string lower = n.name;
                    for (char& c : lower) { c = char(std::tolower(static_cast<unsigned char>(c))); }
                    if (lower.find("hips") != std::string::npos || lower.find("pelvis") != std::string::npos) { m_centre = n.world.TransformPoint({}); break; }
                }
            }
            Mat4 world = Mat4::Trs(feet, modelFacing, {s, s, s}) * Mat4::Translation({-m_centre.x, -model->bounds.min.y, -m_centre.z});
            if (m_charDoll.Active()) { // limp: the bodies pose it, in the frame it fell in
                world = m_charWorld;
                m_charDoll.ReadPose(m_charSkeleton, world, m_charPose);
                anim::ApplyToModel(m_charPose, mutableModel->data);
            } else {
                m_charWorld = world, m_charWorldKnown = true;
                gltf::UpdateWorld(mutableModel->data);
                m_springs.Update(mutableModel->data, std::min(m_dt, 1.0f / 30), world);
            }
            if (m_input->WasKeyPressed(Key::I)) { // toon shading + outline on every material (report E)
                m_toon = !m_toon;
                for (Material3D& m : mutableModel->materials) { m.toon.enabled = m_toon, m.toon.outlineWidth = 0.003f / s; }
                m_log->Info("Lab3D", "toon shading {}", m_toon ? "on" : "off");
            }
            model->Draw(*m_r3, world);
        } else { // a capsule (sphere + cylinder-ish box)
            const Material3D body = Mat(m_character->Grounded() ? 0xE8C547FF : 0xE87A47FF, 0.0f, 0.4f);
            m_r3->Draw(m_sphere, body, Mat4::Trs(feet + Vec3{0, 0.3f, 0}, {}, {0.6f, 0.6f, 0.6f}));
            m_r3->Draw(m_sphere, body, Mat4::Trs(feet + Vec3{0, 1.5f, 0}, {}, {0.6f, 0.6f, 0.6f}));
            DrawBoxAt(feet + Vec3{0, 0.9f, 0}, {0.55f, 1.2f, 0.55f}, body, facing);
            DrawBoxAt(feet + Vec3{0, 1.55f, 0} + facing.Rotate({0, 0, -0.3f}), {0.15f, 0.1f, 0.15f}, Mat(0x202020FF), facing); // nose: facing
        }
        if (m_cloth) { // a sheet pinned at two corners over the crate stack; the character's capsule pushes it
            if (m_clothBody.positions.empty()) {
                m_clothBody = XpbdBody::Cloth(24, 24, 0.12f);
                for (Vec3& p : m_clothBody.positions) { p = p + Vec3{-2.8f, 3.0f, -11.4f}; }
            }
            const std::pair<std::uint32_t, Vec3> pins[] = {{0u, m_clothBody.positions[0]}, {23u, m_clothBody.positions[23]}};
            // The character's capsule and one sphere per crate, where the physics has them now (push the stack over:
            // the sheet falls with it)
            std::vector<XpbdCollider> colliders = {{XpbdCollider::Shape::Capsule, feet + Vec3{0, 0.3f, 0}, feet + Vec3{0, 1.5f, 0}, 0.35f}};
            for (BodyId c : m_crates) { colliders.push_back({XpbdCollider::Shape::Sphere, m_world->GetPosition(c), {}, 0.4f}); }
            XpbdSettings cs;
            cs.groundY = 0.0f;
            m_r3->DrawSoftBody(2, m_clothBody, cs, pins, colliders, m_dt, Color::FromHex(0x3F7FBFFF));
        }
        if (m_nedoCloth) { // the same sheet over a ball, solved by NeDO (the learned optimiser) - compare with B (XPBD)
            if (m_nedoBody.positions.empty()) {
                m_nedoBody = XpbdBody::Cloth(24, 24, 0.06f);
                for (Vec3& p : m_nedoBody.positions) { p = p + Vec3{2.3f, 2.0f, -10.7f}; }
            }
            const std::pair<std::uint32_t, Vec3> pins[] = {{0u, m_nedoBody.positions[0]}, {23u, m_nedoBody.positions[23]}};
            const XpbdCollider colliders[] = {{XpbdCollider::Shape::Capsule, feet + Vec3{0, 0.3f, 0}, feet + Vec3{0, 1.5f, 0}, 0.35f},
                                              {XpbdCollider::Shape::Sphere, {3.0f, 1.0f, -10}, {}, 0.5f}};
            XpbdSettings cs;
            cs.groundY = 0.0f, cs.neuralWeights = m_nedo;
            m_r3->DrawSoftBody(5, m_nedoBody, cs, pins, colliders, m_dt, Color::FromHex(0xBF5F3FFF));
            m_r3->Draw(m_sphere, Mat(0x808890FF), Mat4::Trs({3.0f, 1.0f, -10}, {}, {0.98f, 0.98f, 0.98f}));
        }
        if (m_liquid) {
            FluidSettings water;
            water.radius = 0.08f, water.boxMin = {-10, 0, -10}, water.boxMax = {-6, 3, -6};
            const std::vector<Vec3> start = m_liquidStarted ? std::vector<Vec3>{} : FluidBlock(water, water.boxMin, water.boxMin + Vec3{1.5f, 2.0f, 4.0f});
            m_liquidStarted = true;
            m_r3->DrawFluid(3, water, start, m_dt, Color::FromHex(0x3A8FE0E0));
            DrawBoxAt({-8, 0.02f, -8}, {4, 0.04f, 4}, Mat(0x2A3440FF));
        }
    }

    void DrawGallery() {
        if (m_atmosphere) { // the sky of 12 Aug 2026 over Bilbao (a total solar eclipse at ~18:27 UTC): , and . step the hour
            const CelestialState sky = Celestial({.year = 2026, .month = 8, .day = 12, .hoursUtc = m_hour, .latitude = 43.26, .longitude = -2.93});
            const float up = std::clamp(sky.sunAltitude / 2.0f + 0.5f, 0.0f, 1.0f); // (fades out through sunset)
            m_r3->AddLight(Light3D::Sun(sky.sunDirection * -1.0f, Color::FromHex(0xFFFFFFFF), 3.0f * sky.sunVisible * up, m_shadows && up > 0.0f));
            View3D::Atmosphere a{.enabled = true, .aerialScale = 20.0f};
            SetNightSky(a, sky);
            m_r3->SetAtmosphere(a);
        } else {
            m_r3->AddLight(Light3D::Sun({-0.4f, -0.8f, -0.45f}, Color::FromHex(0xFFF1DDFF), m_sweptLights ? 0.08f : 3.0f, m_shadows)); // (key 4: night, the swept lights)
        }
        m_r3->SetRayTracing(m_rt);
        Material3D mirror = Mat(0xE0E4E8FF, 1.0f, 0.03f); // a mirror wall behind the spheres (reflections: Y)
        DrawBoxAt({0, 2.5f, -7}, {14, 5, 0.2f}, mirror);
        m_r3->SetTransparencyLayers(m_knot == 2 ? 8 : 0);
        if (m_bakedRoom > 0) { DrawRoom(); }
        if (m_knot > 0) { // key 5: a trefoil knot of overlapping see-through beads - it passes through itself, so draws
            // sorted by their centres blend in the wrong order where it crosses; per-pixel layers sort every pixel
            constexpr int kBeads = 220;
            const Vec3 centre{2.0f, 2.4f, -3.0f};
            for (int i = 0; i < kBeads; ++i) {
                const float t = float(i) / float(kBeads) * 6.2831853f;
                const Vec3 p{std::sin(t) + 2.0f * std::sin(2.0f * t), std::cos(t) - 2.0f * std::cos(2.0f * t), -std::sin(3.0f * t)};
                static const std::uint32_t kHues[3] = {0xE8404099u, 0x40C0E899u, 0xF0D04099u};
                Material3D glass = Mat(kHues[(i / 12) % 3], 0.0f, 0.15f);
                glass.alpha = Material3D::Alpha::Blend;
                m_r3->Draw(m_sphere, glass, Mat4::Trs(centre + p * 0.7f, {}, {0.34f, 0.34f, 0.34f}));
            }
        }
        if (!m_brickColour.IsValid()) { // bricks made in code: 4 rows of 2 per repeat, rounded, with deep mortar
            constexpr int S = 128;
            std::vector<std::uint8_t> colour(S * S * 4), height(S * S * 4);
            for (int y = 0; y < S; ++y) {
                for (int x = 0; x < S; ++x) {
                    const int row = y / (S / 4), shift = (row % 2) * (S / 4);
                    const float bx = float((x + shift) % (S / 2)) / float(S / 2), by = float(y % (S / 4)) / float(S / 4);
                    const float edge = std::min({bx, 1.0f - bx, by * 0.5f, (1.0f - by) * 0.5f}) * 12.0f; // (distance to the mortar)
                    const float h = std::clamp(edge, 0.0f, 1.0f);
                    const float rough = 0.9f + 0.1f * std::sin(float(x * 7 + y * 13 + row * 31));
                    std::uint8_t* c = &colour[(std::size_t(y) * S + std::size_t(x)) * 4];
                    std::uint8_t* d = &height[(std::size_t(y) * S + std::size_t(x)) * 4];
                    c[0] = std::uint8_t(h > 0.05f ? 160 * rough : 90), c[1] = std::uint8_t(h > 0.05f ? 70 * rough : 85), c[2] = std::uint8_t(h > 0.05f ? 50 * rough : 80), c[3] = 255;
                    d[0] = d[1] = d[2] = std::uint8_t(h * std::sqrt(std::max(0.0f, 2.0f * h - h * h)) * 255), d[3] = 255; // (rounded tops)
                }
            }
            TextureDesc td;
            td.width = S, td.height = S, td.filter = TextureFilter::Linear, td.wrap = TextureWrap::Repeat, td.mipmaps = true;
            m_brickColour = m_r3->CreateTexture(td, colour.data());
            td.srgb = false;
            m_brickHeight = m_r3->CreateTexture(td, height.data());
            m_brickPlane = m_r3->CreateMesh(MakePlane({1, 1}, {3, 3}));
            std::vector<std::uint8_t> normals(S * S * 4); // (from the height's slopes: the bricks' rounded edges catch the light)
            auto at = [&](int x, int y) { return float(height[(std::size_t((y + S) % S) * S + std::size_t((x + S) % S)) * 4]) / 255.0f; };
            for (int y = 0; y < S; ++y) {
                for (int x = 0; x < S; ++x) {
                    const Vec3 nrm = Vec3{(at(x - 1, y) - at(x + 1, y)) * 6.0f, (at(x, y + 1) - at(x, y - 1)) * 6.0f, 1.0f}.Normalized();
                    std::uint8_t* q = &normals[(std::size_t(y) * S + std::size_t(x)) * 4];
                    q[0] = std::uint8_t((nrm.x * 0.5f + 0.5f) * 255), q[1] = std::uint8_t((nrm.y * 0.5f + 0.5f) * 255), q[2] = std::uint8_t((nrm.z * 0.5f + 0.5f) * 255), q[3] = 255;
                }
            }
            m_brickNormal = m_r3->CreateTexture(td, normals.data());
        }
        Material3D bricks = Mat(0xFFFFFFFF, 0.0f, 0.85f);
        bricks.baseColorTexture = m_brickColour, bricks.normalTexture = m_brickNormal, bricks.heightTexture = m_brickHeight, bricks.heightScale = 0.06f;
        m_r3->Draw(m_brickPlane, bricks, Mat4::Trs({0, 0.01f, 6.8f}, {}, {3, 1, 3})); // a 3 m patch on the ground, just ahead of the start (gfx: parallax)
        if (m_fog) {
            FogSettings fog;
            fog.enabled = true, fog.density = 0.06f, fog.heightFalloff = 0.35f, fog.maxDistance = 120.0f;
            m_r3->SetFog(fog);
        }
        DrawBoxAt({0, -0.5f, 0}, {200, 1, 200}, Mat(0x4B5A44FF));
        // material grid: metallic across, roughness down
        for (int i = 0; i < 6; ++i) {
            for (int j = 0; j < 4; ++j) {
                Material3D m = Mat(j < 2 ? 0xD4AF37FF : 0xB03030FF, float(i) / 5.0f, 0.05f + float(j % 2 ? 0.45f : 0.1f) + float(j / 2) * 0.35f);
                m_r3->Draw(m_sphere, m, Mat4::Trs({-5.0f + float(i) * 2.0f, 0.6f + float(j) * 1.3f, -4}, {}, {1.1f, 1.1f, 1.1f}));
            }
        }
        // instanced forest: 900 trunks + crowns, one draw each
        if (m_forest.empty()) {
            std::uint32_t seed = 3;
            auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
            for (int i = 0; i < 900; ++i) {
                const Vec3 p{-60.0f + rnd() * 120.0f, 0, -80.0f + rnd() * 60.0f};
                const float s = 0.7f + rnd() * 0.8f;
                m_forest.push_back(Mat4::Trs(p + Vec3{0, 1.5f * s, 0}, {}, {0.3f * s, 3.0f * s, 0.3f * s}));
                m_crowns.push_back(Mat4::Trs(p + Vec3{0, 3.5f * s, 0}, Quat::AxisAngle({0, 1, 0}, rnd() * 3.0f), {2.0f * s, 2.2f * s, 2.0f * s}));
            }
            std::uint32_t s2 = 9;
            auto r2 = [&] { s2 = s2 * 1664525u + 1013904223u; return float(s2 >> 8) / float(1u << 24); };
            for (int i = 0; i < 400; ++i) { // the crowd: 20 x 20, each at its own point of the sway
                m_crowd.push_back(Mat4::Trs({-12.0f + float(i % 20) * 1.2f + r2() * 0.3f, 0, 4.0f + float(i / 20) * 1.2f + r2() * 0.3f}, Quat::AxisAngle({0, 1, 0}, r2() * 6.28f), {1, 1, 1}));
                m_crowdTimes.push_back(r2());
            }
        }
        if (m_impostors) { // one tree mesh (trunk + crown, vertex colours) so far trees become one impostor quad each
            if (!m_tree.IsValid()) {
                MeshData tree = MakeBox({0.3f, 3.0f, 0.3f});
                for (Vertex3D& v : tree.vertices) { v.position.y += 1.5f, v.color = 0xFF2B4A6Bu; } // (ABGR: 0x6B4A2B)
                MeshData crown = MakeSphere(0.5f, 16, 8);
                const std::uint32_t base = std::uint32_t(tree.vertices.size());
                for (Vertex3D v : crown.vertices) { v.position = Vec3{v.position.x * 2.0f, v.position.y * 2.2f + 3.5f, v.position.z * 2.0f}, v.color = 0xFF2F6B2Fu; tree.vertices.push_back(v); }
                for (std::uint32_t i : crown.indices) { tree.indices.push_back(base + i); }
                tree.bounds = {};
                m_tree = m_r3->CreateMesh(tree);
                ImpostorSettings imp;
                imp.distance = 35.0f;
                m_r3->SetImpostor(m_tree, Mat(0xFFFFFFFF, 0.0f, 0.8f), imp);
                for (std::size_t i = 0; i < m_forest.size(); ++i) { // feet + scale from the trunk matrices
                    const Vec3 t = m_forest[i].Translation();
                    const float sc = m_forest[i].TransformDirection({0, 1, 0}).Length() / 3.0f;
                    m_trees.push_back(Mat4::Trs({t.x, 0, t.z}, Quat::AxisAngle({0, 1, 0}, float(i) * 2.4f), {sc, sc, sc}));
                }
            }
            m_r3->DrawInstanced(m_tree, Mat(0xFFFFFFFF, 0.0f, 0.8f), m_trees);
        } else {
            m_r3->DrawInstanced(m_box, Mat(0x6B4A2BFF), m_forest);
            m_r3->DrawInstanced(m_sphere, Mat(0x2F6B2FFF, 0.0f, 0.8f), m_crowns);
        }
        std::vector<float> times(m_crowdTimes);
        for (float& t : times) { t += m_time; }
        if (!g_parity) { // (gfx-only features: the OpenGL renderer has no VAT crowds or GPU particles)
            for (std::size_t i = 0; i < m_vat.size(); ++i) { m_r3->DrawVat(m_vatMeshes[i], Mat(0x6A8FD8FF, 0.0f, 0.5f), m_vat[i].clip, m_crowd, times); }
            ParticleSettings sparks;
            sparks.maxParticles = 20000, sparks.spawnPerSecond = 5000.0f, sparks.velocity = {0, 6, 0}, sparks.spread = 2.0f;
            sparks.groundY = 0.0f, sparks.lifetimeMin = 1.5f, sparks.lifetimeMax = 3.0f, sparks.sizeStart = 0.05f, sparks.sizeEnd = 0.01f;
            m_r3->DrawParticles(1, sparks, Mat4::Translation({8, 0.2f, -2}), m_simDt);
            // Decals on the ground (boxes turned so their z points up: projected down): a wet patch (roughness only
            // darkened), a row of painted target rings, and a sign on the back wall.
            if (!m_decalTexture.IsValid()) {
                std::vector<std::uint8_t> px(64 * 64 * 4);
                for (int y = 0; y < 64; ++y) {
                    for (int x = 0; x < 64; ++x) {
                        const float dx = (float(x) + 0.5f) / 32.0f - 1.0f, dy = (float(y) + 0.5f) / 32.0f - 1.0f, r = std::sqrt(dx * dx + dy * dy);
                        const bool ring = (r > 0.75f && r < 0.95f) || (r > 0.35f && r < 0.5f) || r < 0.12f;
                        std::uint8_t* o = &px[std::size_t(y * 64 + x) * 4];
                        o[0] = 230, o[1] = x < 32 ? 60 : 200, o[2] = 40, o[3] = ring ? 255 : 0;
                    }
                }
                TextureDesc desc;
                desc.width = 64, desc.height = 64, desc.filter = TextureFilter::Linear;
                m_decalTexture = m_r3->CreateTexture(desc, px.data());
            }
            const Quat down = Quat::AxisAngle({1, 0, 0}, -1.5707963f);
            Decal3D wet;
            wet.world = Mat4::Trs({1.5f, 0, 1.0f}, down, {5.0f, 3.0f, 1.0f}), wet.tint = Color{0.18f, 0.2f, 0.24f, 0.6f}, wet.roughness = 0.08f;
            m_r3->DrawDecal(wet);
            for (int i = 0; i < 3; ++i) {
                Decal3D ring;
                ring.world = Mat4::Trs({-4.0f + float(i) * 2.2f, 0, 2.5f}, down * Quat::AxisAngle({0, 0, 1}, float(i) * 0.7f), {1.6f, 1.6f, 1.0f});
                ring.texture = m_decalTexture;
                m_r3->DrawDecal(ring);
            }
        }
        Light3D sparkLight = Light3D::Point({8, 1.0f, -2}, Color::FromHex(0xFFB347FF), 8.0f, 8.0f);
        sparkLight.shadows = !g_parity; // (gfx: the crowd near the sparks casts point-light shadows)
        m_r3->AddLight(sparkLight);
    }

    /// Scene 4: the procedural shapes, and the skies they are lit by.
    void BuildShapesAndSkies(EngineContext& ctx) {
        const Vec2 star[] = {{0, 0.6f}, {0.15f, 0.2f}, {0.57f, 0.19f}, {0.24f, -0.07f}, {0.35f, -0.5f}, {0, -0.25f}, {-0.35f, -0.5f}, {-0.24f, -0.07f}, {-0.57f, 0.19f}, {-0.15f, 0.2f}};
        const Vec2 vase[] = {{0.0f, -0.6f}, {0.3f, -0.6f}, {0.42f, -0.3f}, {0.35f, 0.1f}, {0.18f, 0.35f}, {0.22f, 0.6f}};
        std::vector<float> hills(33 * 33);
        for (int z = 0; z < 33; ++z) { for (int x = 0; x < 33; ++x) { hills[std::size_t(z * 33 + x)] = 0.12f * std::sin(float(x) * 0.5f) * std::cos(float(z) * 0.4f); } }
        const MeshData list[] = {shapes::Box({1, 1, 1}, 2), shapes::RoundedBox({1, 1, 1}, 0.2f, 6), shapes::UvSphere(0.55f), shapes::IcoSphere(0.55f, 3),
                                 shapes::CubeSphere(0.55f, 12), shapes::Cylinder({.radiusTop = 0.4f, .radiusBottom = 0.5f, .height = 1.1f}), shapes::Cone(0.5f, 1.1f),
                                 shapes::Capsule({.radius = 0.35f, .height = 1.2f}), shapes::Torus({.radius = 0.42f, .tube = 0.16f}),
                                 shapes::Transformed(shapes::Disc(0.55f, 48, 0.25f), Mat4::Rotation(Quat::AxisAngle({1, 0, 0}, 1.5707963f))),
                                 shapes::Lathe(vase, 40), shapes::Transformed(shapes::Extrude(star, 0.25f), Mat4::Translation({0, -0.12f, 0}))};
        for (const MeshData& m : list) { m_shapes.push_back(m_r3->CreateMesh(m)); }
        m_terrain = m_r3->CreateMesh(shapes::Heightfield(hills, 33, {30, 12}, {6, 3}));
        m_sky = std::make_unique<SkyManager>(*m_r3);
        m_sky->AddGradient("day", Color::FromHex(0x3F6FB5FF), Color::FromHex(0xCFE3F2FF), Color::FromHex(0x55504AFF), Vec3{-0.4f, 0.55f, -0.7f});
        m_sky->AddGradient("dusk", Color::FromHex(0x1C2140FF), Color::FromHex(0xF0915AFF), Color::FromHex(0x2A2320FF), Vec3{0.8f, 0.06f, -0.6f});
        { // a studio: a dark room with three softboxes, as a six-face cubemap
            const int n = 64;
            std::array<std::vector<float>, 6> faces;
            for (int f = 0; f < 6; ++f) {
                faces[std::size_t(f)].assign(std::size_t(n * n * 4), 0.0f);
                for (int y = 0; y < n; ++y) {
                    for (int x = 0; x < n; ++x) {
                        float* p = &faces[std::size_t(f)][std::size_t((y * n + x) * 4)];
                        const bool box = (f == 0 || f == 1 || f == 2) && std::abs(x - n / 2) < n / 5 && std::abs(y - n / 2) < n / 4;
                        const float v = box ? (f == 2 ? 6.0f : 3.0f) : 0.03f + 0.02f * float(y) / float(n);
                        p[0] = v, p[1] = v * (f == 1 ? 0.85f : 1.0f), p[2] = v * (f == 0 ? 0.9f : 1.0f), p[3] = 1;
                    }
                }
            }
            m_sky->AddCubemap("studio", {faces[0], faces[1], faces[2], faces[3], faces[4], faces[5]}, n);
        }
        m_sky->AddAtmosphere("physical", {.enabled = true, .aerialScale = 20.0f});
        if (!m_skyFile.empty()) {
            std::string raw, error;
            const IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>();
            if (codecs && ReadFileUtf8(m_skyFile, raw) && m_sky->AddFile("file", std::as_bytes(std::span(raw)), *codecs, &error)) { m_skyNames.insert(m_skyNames.begin(), "file"); }
            else if (m_log) { m_log->Error("Lab", "sky {}: {}", m_skyFile, error.empty() ? "cannot read it" : error); }
        }
        m_sky->Show(m_skyNames.front());
    }
    void NextSky() {
        m_skyIndex = (m_skyIndex + 1) % m_skyNames.size();
        m_sky->Show(m_skyNames[m_skyIndex], 1.5f);
        if (m_log) { m_log->Info("Lab", "sky: {}", m_skyNames[m_skyIndex]); } // (TAS scripts wait on these)
    }
    void DrawShapes() {
        const bool physical = m_sky->Current() == "physical";
        m_sky->Apply();
        const Vec3 sun = m_sky->Current() == "dusk" ? Vec3{-0.8f, -0.06f, 0.6f} : Vec3{0.4f, -0.55f, 0.7f};
        m_r3->AddLight(Light3D::Sun(physical ? Vec3{-0.4f, -0.6f, -0.5f} : sun, Color::FromHex(0xFFF4E6FF), m_sky->Current() == "studio" ? 0.5f : 2.5f, m_shadows));
        const std::uint32_t colours[] = {0xD9D9D9FF, 0xE0A040FF, 0xC0C8D0FF, 0x5090E0FF, 0x60C070FF, 0xE06050FF};
        for (std::size_t i = 0; i < m_shapes.size(); ++i) {
            const int column = int(i % 6), row = int(i / 6);
            const float metal = (i % 3 == 1) ? 1.0f : 0.0f, rough = 0.15f + 0.3f * float(i % 4);
            Material3D m = Mat(colours[i % 6], metal, rough);
            m.doubleSided = true; // (the disc and the star's caps are seen from both sides as they turn)
            m_r3->Draw(m_shapes[i], m, Mat4::Translation({float(column) * 1.6f - 4.0f, 0.75f + float(row) * 1.6f, float(row) * -1.2f}) *
                                                                          Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, m_time * 0.4f + float(i))));
        }
        m_r3->Draw(m_terrain, Mat(0x6E7F5CFF, 0.0f, 0.9f), Mat4::Translation({0, -0.1f, -2}));
    }

    void DrawAudioRoom() {
        Light3D main = Light3D::Point({0, 3.5f, -5}, Color::FromHex(0xFFE8C8FF), 25.0f, 20.0f);
        main.shadows = true; // (gfx: six cube-face tiles of the local shadow atlas)
        m_r3->AddLight(main);
        m_r3->AddLight(Light3D::Point({0, 2.6f, 5}, Color::FromHex(0xC8D8FFFF), 8.0f, 8.0f));
        m_r3->AddLight(Light3D::Point({0, 2.6f, 12}, Color::FromHex(0xFFD0E0FF), 10.0f, 8.0f));
        for (const Wall& w : m_walls) { DrawBoxAt(w.centre, w.size, w.material); }
        Material3D glow = Mat(0xFF8040FF);
        glow.emissive = {3.0f, 1.2f, 0.4f};
        m_r3->Draw(m_sphere, glow, Mat4::Trs({4, 1.2f, -6}, {}, {0.5f, 0.5f, 0.5f}));
        glow.emissive = {0.6f, 1.6f, 3.0f};
        m_r3->Draw(m_sphere, glow, Mat4::Trs({0, 1.5f, 12}, {}, {0.4f, 0.4f, 0.4f}));
    }

    void Hud() {
        auto text = [&](const std::string& s, float y, Color c = Color::White()) { m_r2->DrawText(s, {0.01f, y}, 0.024f, c, 30000, DrawSpace::Canvas); };
        const Stats3D st = m_r3->LastStats();
        if (m_panel) { imui::Render(m_ui, *m_r2); }
        text(Format("F1 physics  F2 gallery  F3 audio room  F4 panel  F5 shapes & skies   |  scene {}   draws {}  tris {}", m_scene, st.drawn, st.triangles), 0.03f, Color{0.8f, 0.9f, 1, 1});
        if (m_scene == 1) {
            const Vec3 f = m_character->Feet(), v = m_character->Velocity();
            text("WASD move (Shift run)  Space jump (hold = higher)  RMB/arrows look  B cloth (XPBD)  N cloth (NeDO)  J liquid  T ragdoll (Y punch, U stand up)  R reset", 0.065f);
            text(Format("feet ({:.2f}, {:.2f}, {:.2f})  speed {:.1f} m/s  {}  ground normal y {:.2f}", f.x, f.y, f.z, std::sqrt(v.x * v.x + v.z * v.z),
                        m_character->Grounded() ? "GROUNDED" : "airborne", m_character->GroundNormal().y), 0.1f);
            if (m_springsReady) { text(Format("spring bones: {} in chains, {} colliders", m_springs.BoneCount(), m_springs.ColliderCount()), 0.135f); }
        } else if (m_scene == 2) {
            text(Format("H fog {}   P AO {}   X exposure   Z grade   C sky   V ssr   L dof   M blur   1 anti-aliasing {}   K shadows {}   (crowd: 400 VAT instances; forest: 1800 instanced)", m_fog ? "on" : "off", m_ao ? "on" : "off",
                        m_aa == View3D::AntiAlias::Smaa ? "SMAA" : m_aa == View3D::AntiAlias::Taa ? "TAA" : m_aa == View3D::AntiAlias::Fxaa ? "FXAA" : "off", m_shadows ? "on" : "off"), 0.065f);
            text(Format("ray tracing (gfx): T shadows {}{}   Y reflections {}   U fovea {}   (BVH: nearest {}k triangles)", m_rt.shadows ? "on" : "off", m_rt.shadows ? (m_rt.hybridShadows ? " (O: hybrid)" : " (O: every pixel)") : "",
                        m_rt.reflections ? "on" : "off", m_rt.fovea == 0.0f ? "whole view" : Format("{:.2f}", m_rt.fovea), m_rt.maxTriangles / 1000), 0.1f);
        } else if (m_scene == 4) {
            text(Format("N next sky ({})   R turn the sky {}   K shadows {}   ({} procedural shapes + a heightfield)", m_sky->Current(), m_skyTurning ? "on" : "off", m_shadows ? "on" : "off", m_shapes.size()), 0.065f);
        } else {
            text(Format("G ray-traced acoustics {}   B binaural {}   (headphones)", m_acousticsOn ? "ON" : "off", m_binaural ? "on" : "off"), 0.065f);
            text(Format("room at you: enclosure {:.2f}  mean free path {:.1f} m  RT60 {:.2f} s", m_room.enclosure, m_room.meanFreePath, m_room.rt60), 0.1f);
        }
    }

    IRenderer2D* m_r2 = nullptr;
    IRenderer3D* m_r3 = nullptr;
    IInput* m_input = nullptr;
    ISpatialAudio* m_spatial = nullptr;
    AssetManager* m_assets = nullptr;
    Logger* m_log = nullptr;
    bool m_bloom = false; ///< render.bloom (key G in the gallery)
    bool m_ao = false;    ///< screen-space ambient occlusion (key P)
    bool m_autoExposure = false; ///< auto exposure (key X)
    bool m_grading = false;      ///< colour grading (key Z)
    bool m_atmosphere = false;   ///< physically based sky + aerial perspective (key C)
    double m_hour = 18.45;       ///< the sky's UTC hour on 12 Aug 2026 over Bilbao (keys , and .)
    bool m_ssr = false, m_dof = false, m_motionBlur = false; ///< screen-space reflections (V), depth of field (L), motion blur (M)
    int m_scene = 1;
    std::string m_characterFile;
    TextureId m_target{}, m_target2{}; ///< the view(s): two in split screen
    bool m_split = false;               ///< key 2 in the gallery
    float m_simDt = 0;                  ///< simulation step for this view (0 in the second split-screen view)
    int m_tw = 0, m_th = 0;
    MeshId m_box{}, m_sphere{}, m_plane{};
    std::vector<MeshId> m_shapes; ///< scene 4
    MeshId m_terrain{};
    std::unique_ptr<SkyManager> m_sky;
    std::vector<std::string> m_skyNames{"day", "dusk", "studio", "physical"};
    std::size_t m_skyIndex = 0;
    bool m_skyTurning = false;
    std::string m_skyFile;
    std::unique_ptr<IPhysicsWorld3D> m_world;
    std::vector<Prop> m_props;
    std::vector<BodyId> m_crates; ///< the stack the cloth drapes over: one sphere collider each, followed every frame
    BodyId m_platform{};
    std::unique_ptr<CharacterController3D> m_character;
    float m_accumulator = 0, m_facing = 0, m_dt = 1.0f / 60, m_time = 0;
    float m_yaw = 0, m_pitch = -0.15f;
    Vec3 m_eye{0, 2, 8};
    int m_knot = 0; ///< key 5: the see-through knot (0 off, 1 sorted draws, 2 per-pixel layers)
    // key 6: a small room open at the front and right (white floor and roof, red and green walls, two blocks) lit by
    // one lamp - live (direct light + the sky's ambient), or baked (shadows and three bounces in the lightmap).
    int m_bakedRoom = 0;
    struct RoomPart { MeshData data; MeshId mesh{}, bakedMesh{}; Vec3 albedo; Mat4 world; };
    std::vector<RoomPart> m_roomParts;
    TextureId m_roomLightmap{};
    const Vec3 kRoomAt{-12.0f, 0.02f, 1.0f};
    Light3D RoomLamp() const {
        Light3D l = Light3D::Point(kRoomAt + Vec3{0.3f, 1.7f, 0.4f}, Color::FromHex(0xFFE8C8FF), 3.0f, 6.0f);
        l.shadows = true; // (live: its own shadows, as the bake has)
        return l;
    }
    void DrawRoom() {
        if (m_roomParts.empty()) {
            auto part = [&](MeshData d, Vec3 albedo, Vec3 at) { m_roomParts.push_back({std::move(d), {}, {}, albedo, Mat4::Translation(kRoomAt + at)}); };
            part(MakeBox({3.0f, 0.04f, 3.0f}), {0.8f, 0.8f, 0.8f}, {0, 0, 0});
            part(MakeBox({3.0f, 2.2f, 0.1f}), {0.8f, 0.15f, 0.12f}, {0, 1.1f, -1.5f});
            part(MakeBox({0.1f, 2.2f, 3.0f}), {0.15f, 0.7f, 0.2f}, {-1.5f, 1.1f, 0});
            part(MakeBox({0.6f, 0.9f, 0.6f}), {0.8f, 0.8f, 0.8f}, {0.5f, 0.45f, -0.6f});
            part(MakeBox({0.5f, 0.5f, 0.5f}), {0.8f, 0.8f, 0.8f}, {-0.6f, 0.25f, 0.5f});
            part(MakeBox({3.0f, 0.1f, 3.0f}), {0.8f, 0.8f, 0.8f}, {0, 2.25f, 0}); // a roof: the sun stays out, the lamp lights it
            for (RoomPart& p : m_roomParts) { p.mesh = m_r3->CreateMesh(p.data); }
        }
        if (m_bakedRoom == 2 && !m_roomLightmap.IsValid()) { // baked once, the first time it is shown
            std::vector<LightmapBakeMesh> bake;
            for (RoomPart& p : m_roomParts) { bake.push_back({&p.data, p.world, p.albedo}); }
            const Light3D lamp = RoomLamp();
            LightmapBakeSettings s;
            s.resolution = 256, s.bounces = 3, s.rays = 96;
            const auto t0 = std::chrono::steady_clock::now();
            const LightmapBakeResult r = BakeSceneLightmap(bake, std::span(&lamp, 1), s);
            m_log->Info("Lab3D", "room baked: {} charts, {} texels in {} ms", r.charts, r.texels,
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            TextureDesc td;
            td.width = int(r.width), td.height = int(r.height), td.format = PixelFormat::RGBA16F, td.filter = TextureFilter::Linear;
            m_roomLightmap = m_r3->CreateTexture(td, r.rgba.data());
            for (RoomPart& p : m_roomParts) { p.bakedMesh = m_r3->CreateMesh(p.data); }
        }
        if (m_bakedRoom == 1) { m_r3->AddLight(RoomLamp()); }
        for (const RoomPart& p : m_roomParts) {
            Material3D m = Mat(0xFFFFFFFFu, 0.0f, 0.9f);
            m.baseColor = Color{p.albedo.x, p.albedo.y, p.albedo.z, 1.0f}; // (linear)
            if (m_bakedRoom == 2) { m.lightmapTexture = m_roomLightmap; }
            m_r3->Draw(m_bakedRoom == 2 ? p.bakedMesh : p.mesh, m, p.world);
        }
    }
    bool m_cloth = false, m_liquid = false, m_liquidStarted = false, m_fog = false, m_shadows = true, m_softShadows = false, m_sweptLights = false; ///< (soft: key 3, PCSS on gfx)
    XpbdBody m_clothBody, m_nedoBody;
    std::shared_ptr<const std::vector<float>> m_nedo;
    bool m_nedoCloth = false, m_toon = false;
    std::uint32_t m_roomFrames = 0;
    Vec3 m_centre{};
    bool m_centreKnown = false;
    View3D::AntiAlias m_aa = View3D::AntiAlias::Smaa;
    RayTracingSettings m_rt;
    imui::Context m_ui;            ///< the F4 panel
    FrameProfiler* m_profiler = nullptr; ///< (its Profiler section)
    View3D::Lens m_lens{false, 0.35f, 0.75f, 2.0f, 0.04f, 0.3f}; ///< (F4 panel: off until ticked)
    bool m_panel = false;
    std::vector<char32_t> m_typed; ///< typed since the last panel frame
    std::string m_note;
    TextureId m_decalTexture{};
    TextureId m_brickColour{}, m_brickHeight{}, m_brickNormal{};
    MeshId m_brickPlane{}; ///< the parallax-mapped brick patch in the gallery
    std::vector<VatPart> m_vat;
    std::vector<MeshId> m_vatMeshes;
    std::vector<Mat4> m_forest, m_crowns, m_crowd, m_trees;
    MeshId m_tree{};          ///< the forest as one mesh with an impostor (F4 panel)
    bool m_impostors = false;
    std::vector<float> m_crowdTimes;
    Model3DHandle m_model{};
    SpringBones m_springs;
    anim::Skeleton m_dummySkeleton; ///< T: a ragdoll dummy (Y punch, U active ragdoll)
    Ragdoll m_dummy;
    Ragdoll m_charDoll;               ///< --character, T: the character itself as a ragdoll
    anim::Skeleton m_charSkeleton;
    anim::Pose m_charPose, m_charStanding;
    Mat4 m_charWorld{};
    bool m_charWorldKnown = false;
    Mat4 m_dummyPlace{};
    bool m_dummyDrive = false;
    bool m_springsReady = false;
    std::vector<Wall> m_walls;
    dsp::AcousticScene m_acoustics;
    dsp::AcousticScene::Room m_room{};
    bool m_acousticsOn = true, m_binaural = true;
    SoundHandle m_humClip{}, m_chimeClip{};
    Entity m_listener{};
    std::vector<Entity> m_audioEntities;
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Lab3D";
    int scene = 0, cloth = -1;
    std::string character, skyFile;
    CommandLine cli("lab3d", "3D test scenes: physics (Box3D), a lit gallery (PBR, shadows, ray-traced reflections, cloth) and spatial audio.\n"
                             "In the window: F1 / F2 / F3 switch scenes; the keys of each scene are listed on screen.");
    cli.Choice("--scene", {"physics", "gallery", "audio", "shapes"}, "the scene to start in (default physics; F1-F3, F5 at run time)", scene)
        .Option("--sky", "FILE", "an equirectangular sky picture (.hdr / .png / .jpg ...) for the shapes scene", skyFile)
        .Option("--character", "FILE.glb", "a skinned glTF character to drop into the scene", character)
        .Flag("--parity", "only what every renderer draws (no VAT crowd / GPU particles): for renderer comparisons", g_parity)
        .Choice("--cloth", {"xpbd", "nedo", "both"}, "start the gallery's cloth on: xpbd (solver), nedo (neural), both (default: off; key B)", cloth)
        .Example("--scene gallery", "the PBR gallery")
        .Example("--scene gallery --character model.glb --renderer gfx", "a character in the gallery on Vulkan / Metal")
        .Example("--scene physics --frames 600 --bench physics.json --no-vsync", "a 600-frame physics benchmark");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    ++scene;                                         // (the scenes are numbered 1-3)
    if (cloth >= 0) { g_startCloth = cloth + 1; } // bits: 1 xpbd, 2 nedo
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<ModelsModule>());
    engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
    engine.AddModule(std::make_unique<SpatialAudioModule>());
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ui::PauseMenuModule>()); // Esc: Resume / Settings / Controls / Quit
    engine.AddModule(std::make_unique<LabModule>(scene, std::move(character), std::move(skyFile)));
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
