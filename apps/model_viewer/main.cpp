// model_viewer: shows a glTF model with the engine's 3D renderer - orbit camera, sun with shadows, animation.
//   model_viewer path/to/model.glb [--animation N] [engine options]   (also .gltf / .obj / .stl / .ply / .usda / .usdz / .fbx)
//   model_viewer path/to/folder         every .gltf / .glb under it: PageDown / PageUp step through them
// Mouse: left-drag orbits, wheel zooms. Keys: Space pauses the animation, N next animation, S shadows, F frames the model, A anti-aliasing (SMAA / FXAA / off), V material variant, X particles, B cloth, J liquid.
// M steps through the morph targets (blendshapes): each at weight 1 in turn, name logged; --morph NAME=W sets one
// (repeatable; e.g. --morph Blink=1). --no-shadows starts with shadows off. --vr: in a headset through OpenXR (Vulkan with --renderer gfx; or OpenGL on Windows with --renderer gl); --vr-sim: the
// desktop VR simulator (the window mirrors the left eye).
#include <charconv>
#include <cctype>
#include <cmath>
#include <optional>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>

#include "macro/core/Utf8Path.hpp"
#include "macro/core/Assets.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/MeshFormats.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/render/Model3D.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/render/Splats.hpp"
#include "macro/core/anim/AnimGraph.hpp"
#include "macro/core/anim/Procedural.hpp"
#include "macro/core/anim/Social.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/models/ModelsModule.hpp"
#include "macro/core/vr/IVrSystem.hpp"
#include "macro/vr/OpenXrVr.hpp"
#include "macro/vr/VrModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/PauseMenu.hpp"
#include "macro/ui/UiModule.hpp"

using namespace macro;

namespace {

bool g_startFog = false; // --fog: start with the volumetric fog on (H toggles)

class ViewerModule final : public IModule {
public:
    ViewerModule(std::string file, int animation, bool shadows, float yaw, float pitch)
        : m_file(std::move(file)), m_animation(animation), m_yaw(yaw), m_pitch(pitch), m_shadows(shadows) {}
    std::string_view Name() const override { return "Model viewer"; }

    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_r3 = ctx.services->Get<IRenderer3D>();
        m_input = ctx.services->Get<IInput>();
        m_services = ctx.services; // the VR service (--vr / --vr-sim) comes from a module added after this one
        if (!m_r2 || !m_r3) { return false; }
        if (!m_r3->Supported()) { ctx.log->Warn("Viewer", "this renderer has no 3D yet: try --renderer gl"); }
        m_ctx = ctx;
        // A folder: every .gltf / .glb under it, stepped through with PageDown / PageUp (the Khronos sample models:
        // each variant - glTF, -Binary, -Draco, -KTX-BasisU, -Meshopt, -Quantized ... - is its own entry).
        if (std::error_code ec; std::filesystem::is_directory(PathFromUtf8(m_file), ec)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(PathFromUtf8(m_file), std::filesystem::directory_options::skip_permission_denied, ec)) {
                const std::string ext = Utf8FromPath(entry.path().extension());
                if (entry.is_regular_file(ec) && (ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".stl" || ext == ".ply" || ext == ".usda" || ext == ".usdc" || ext == ".usd" || ext == ".usdz" || ext == ".fbx")) { m_playlist.push_back(Utf8FromPath(entry.path())); }
            }
            std::sort(m_playlist.begin(), m_playlist.end());
            if (m_playlist.empty()) { ctx.log->Error("Viewer", "no .gltf / .glb / .obj / .stl / .ply / .usda / .usdz / .fbx under {}", LinkPath(m_file)); return false; }
            ctx.log->Info("Viewer", "{} models under {}: PageDown next, PageUp previous, Home first", m_playlist.size(), LinkPath(m_file));
            m_file = m_playlist[0];
        }
        // The model's folder becomes view:// so its .bin and textures load beside it.
        const std::filesystem::path path = PathFromUtf8(m_file);
        ctx.files->Mount("view", std::make_unique<DirectoryMount>(path.parent_path().empty() ? "." : Utf8FromPath(path.parent_path())));
        std::string ext = Utf8FromPath(path.extension());
        if (!ext.empty()) { ext.erase(0, 1); }
        std::string raw;
        if (ext == "ply") { ReadFileUtf8(m_file, raw); } // a PLY is splats or a mesh / point cloud: the header says which
        if ((ext == "ply" && meshfmt::IsSplatPly(std::as_bytes(std::span(raw)))) || ext == "splat" || ext == "spz") { // Gaussian splats
            if (raw.empty()) { ReadFileUtf8(m_file, raw); }
            const std::vector<char> bytes(raw.begin(), raw.end());
            std::string error;
            const IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>();
            const auto cloud = codecs ? LoadGaussianCloud(std::as_bytes(std::span(bytes)), ext, *codecs, &error) : LoadGaussianCloud(std::as_bytes(std::span(bytes)), ext, &error);
            if (!cloud) { ctx.log->Error("Viewer", "{}: {}", m_file, error); return false; }
            m_splats = m_r3->CreateSplats(*cloud);
            if (!m_splats.IsValid()) { ctx.log->Warn("Viewer", "this renderer cannot draw Gaussian splats yet: try --renderer gl"); }
            // Bounds after the orientation fix, from the core (2..98%) so far background splats don't shrink the view.
            m_splatBounds = cloud->coreBounds;
            ctx.log->Info("Viewer", "loaded {}: {} splats, spherical harmonics degree {}  (U: flip up axis)", m_file, cloud->Count(), cloud->shDegree); // ("loaded": CI usage runs wait for it)
        } else {
            LoadModel(ctx);
        }
        m_assets = ctx.assets;
        m_ground = m_r3->CreateMesh(MakePlane({1, 1}));
        m_cube = m_r3->CreateMesh(MakeBox({1, 1, 1}));
        EngineContext c = ctx;
        ctx.scheduler->Add("Viewer.Draw", Phase::Render, [this, c](World&, const FrameTime& t) { Frame(c, t); }, ctx.owner, -100);
        return true;
    }
    void Shutdown(EngineContext&) override {
        if (m_r3) {
            m_r3->DestroyMesh(m_ground);
            m_r3->DestroyMesh(m_cube);
            if (m_splats.IsValid()) { m_r3->DestroySplats(m_splats); }
            if (m_target.IsValid()) { m_r3->DestroyViewTarget(m_target); }
            for (TextureId e : m_eyes) {
                if (e.IsValid()) { m_r3->DestroyViewTarget(e); }
            }
        }
    }

private:
    /// Loads m_file (its folder mounted as view://) and logs what came in.
    void LoadModel(const EngineContext& ctx) {
        const std::filesystem::path path = PathFromUtf8(m_file);
        ctx.files->Unmount("view");
        ctx.files->Mount("view", std::make_unique<DirectoryMount>(path.parent_path().empty() ? "." : Utf8FromPath(path.parent_path())));
        m_model = ctx.assets->Load<Model3D>("view://" + Utf8FromPath(path.filename()));
        const std::string which = m_playlist.empty() ? std::string() : Format("{}/{} ", m_index + 1, m_playlist.size());
        // One line saying what was loaded (CI usage scenarios check for it: a run without a model is no test).
        if (const Model3D* model = ctx.assets->State(m_model.id) == AssetState::Loaded ? ctx.assets->Get(m_model) : nullptr) {
            std::size_t primitives = 0;
            for (const auto& mesh : model->meshes) { primitives += mesh.size(); }
            ctx.log->Info("Viewer", "{}loaded {}: {} meshes ({} primitives), {} materials, {} textures, {} animations", which, LinkPath(m_file), model->meshes.size(), primitives,
                          model->materials.size(), model->textures.size(), model->data.animations.size());
        } else {
            ctx.log->Error("Viewer", "{}could not load {}", which, LinkPath(m_file));
        }
        m_framed = false;
    }

    void Frame(const EngineContext& ctx, const FrameTime& t) {
        if (!m_playlist.empty() && m_input) { // folder mode: step through the models
            const int step = m_input->WasKeyPressed(Key::PageDown) ? 1 : m_input->WasKeyPressed(Key::PageUp) ? -1 : 0;
            if (step != 0 || m_input->WasKeyPressed(Key::Home)) {
                if (m_model.id != kInvalidAsset) { m_assets->Release(m_model.id); }
                m_index = step == 0 ? 0 : (m_index + step + int(m_playlist.size())) % int(m_playlist.size());
                m_file = m_playlist[std::size_t(m_index)];
                LoadModel(m_ctx);
            }
            m_r2->DrawText(Format("{}/{}  {}   PageDown / PageUp: next / previous", m_index + 1, m_playlist.size(), m_file), {0.01f, 0.97f}, 0.022f, Color::White(), 10);
        }
        Model3D* model = m_splats.IsValid() ? nullptr : m_assets->Get(m_model);
        if (!model && !m_splats.IsValid()) { return; }
        Aabb bounds = model ? model->bounds : m_splatBounds.Transformed(SplatOrientation());
        if (model && m_animDemo) { // human size, standing on y = 0 at the origin
            const float height = std::max(model->bounds.max.y - model->bounds.min.y, 1e-3f), s = 1.75f / height;
            m_animWorld = Mat4::Scale({s, s, s}) * Mat4::Translation({-model->bounds.Center().x, -model->bounds.min.y, -model->bounds.Center().z});
            bounds = model->bounds.Transformed(m_animWorld);
            bounds.Add(Aabb{{-1.2f, 0, -1.2f}, {1.2f, 1.8f, 1.2f}}); // and the test props
        }
        const Vec2 window = m_input ? m_input->WindowSize() : Vec2{1280, 720};
        const int w = std::max(int(window.x), 64), h = std::max(int(window.y), 64);
        if (!m_target.IsValid() || w != m_targetW || h != m_targetH) { // follow the window size
            if (m_target.IsValid()) { m_r3->DestroyViewTarget(m_target); }
            m_target = m_r3->CreateViewTarget(w, h);
            m_targetW = w, m_targetH = h;
        }
        if (!m_framed) { Frame(bounds), m_framed = true; }
        if (m_input) {
            if (m_input->IsMouseDown(MouseButton::Left)) {
                const Vec2 d = m_input->MouseDelta();
                m_yaw -= d.x * 0.008f;
                m_pitch = std::clamp(m_pitch + d.y * 0.008f, -1.5f, 1.5f);
            }
            m_distance *= std::pow(0.9f, m_input->MouseWheel().y);
            if (m_input->WasKeyPressed(Key::Space)) { m_paused = !m_paused; }
            if (m_input->WasKeyPressed(Key::U)) { m_flip = !m_flip; } // splats: COLMAP captures are y-down
            if (model && m_input->WasKeyPressed(Key::N) && !model->data.animations.empty()) {
                m_animation = (m_animation + 1) % int(model->data.animations.size());
                ctx.log->Info("Viewer", "animation {}: {}", m_animation, model->data.animations[std::size_t(m_animation)].name);
            }
            if (model && m_input->WasKeyPressed(Key::M) && !m_morphNames.empty()) {
                if (m_morphStep >= 0) { model->SetMorphWeight(m_morphNames[std::size_t(m_morphStep)], 0.0f); }
                m_morphStep = m_morphStep + 1 >= int(m_morphNames.size()) ? -1 : m_morphStep + 1;
                if (m_morphStep >= 0) {
                    model->SetMorphWeight(m_morphNames[std::size_t(m_morphStep)], 1.0f);
                    ctx.log->Info("Viewer", "morph {}/{}: {}", m_morphStep + 1, m_morphNames.size(), m_morphNames[std::size_t(m_morphStep)]);
                } else {
                    ctx.log->Info("Viewer", "morphs off");
                }
            }
            if (m_input->WasKeyPressed(Key::F)) { Frame(bounds); }
            if (m_input->WasKeyPressed(Key::S)) { m_shadows = !m_shadows; }
            if (m_input->WasKeyPressed(Key::X)) { m_particles = !m_particles; }
            if (m_input->WasKeyPressed(Key::B)) { m_cloth = !m_cloth; }
            if (!m_animDemo && m_input->WasKeyPressed(Key::J)) { m_liquid = !m_liquid; }
            if (m_input->WasKeyPressed(Key::H)) { // H: volumetric height fog (gfx)
                m_fog = !m_fog;
                if (ctx.log) { ctx.log->Info("Viewer", "fog: {}", m_fog ? "on" : "off"); }
            }
            if (m_input->WasKeyPressed(Key::A)) { // anti-aliasing (gfx): SMAA -> FXAA -> off
                m_aa = m_aa == View3D::AntiAlias::Smaa ? View3D::AntiAlias::Taa : m_aa == View3D::AntiAlias::Taa ? View3D::AntiAlias::Fxaa : m_aa == View3D::AntiAlias::Fxaa ? View3D::AntiAlias::None : View3D::AntiAlias::Smaa;
                if (ctx.log) { ctx.log->Info("Viewer", "anti-aliasing: {}", m_aa == View3D::AntiAlias::Smaa ? "SMAA" : m_aa == View3D::AntiAlias::Taa ? "TAA" : m_aa == View3D::AntiAlias::Fxaa ? "FXAA" : "off"); }
            }
            if (model && m_input->WasKeyPressed(Key::V) && !model->data.variants.empty()) { // KHR_materials_variants
                m_variant = m_variant + 1 >= int(model->data.variants.size()) ? -1 : m_variant + 1;
                model->SetVariant(m_variant);
                if (ctx.log) { ctx.log->Info("Viewer", "material variant: {}", m_variant < 0 ? std::string("default") : model->data.variants[std::size_t(m_variant)]); }
            }
            if (m_input->WasKeyPressed(Key::I) && ctx.settings) { // mouse vertical: Auto (inverted on trackpads) / Off / On
                const double next = std::fmod(ctx.settings->Get("input.invert_y") + 1.0, 3.0);
                ctx.settings->Set("input.invert_y", next);
                ctx.log->Info("Viewer", "invert vertical: {}", ctx.settings->GetChoice("input.invert_y"));
            }
        }
        if (model && !model->isFallback && !m_morphListed) { // once loaded: list the blendshapes and apply --morph
            m_morphListed = true;
            m_morphNames = model->MorphTargetNames();
            if (!m_morphNames.empty()) {
                std::string list;
                for (std::size_t i = 0; i < m_morphNames.size() && i < 12; ++i) { list += (i ? ", " : "") + m_morphNames[i]; }
                ctx.log->Info("Viewer", "{} morph targets (M steps through them): {}{}", m_morphNames.size(), list, m_morphNames.size() > 12 ? ", ..." : "");
            }
            for (const auto& [name, weight] : m_morphs) {
                if (!model->SetMorphWeight(name, weight)) { ctx.log->Warn("Viewer", "--morph: no target named '{}'", name); }
            }
        }
        if (!m_paused) { m_time += t.unscaledDeltaTime; }
        m_dt = t.unscaledDeltaTime;
        if (model && m_animDemo) {
            AnimDemo(ctx, *model, t.unscaledDeltaTime);
        } else if (model && !model->data.animations.empty()) {
            model->Animate(std::clamp(m_animation, 0, int(model->data.animations.size()) - 1), m_time);
        }

        const Vec3 eye = m_center + Vec3{std::sin(m_yaw) * std::cos(m_pitch), std::sin(m_pitch), std::cos(m_yaw) * std::cos(m_pitch)} * m_distance;
        Camera3D camera = Camera3D::LookAt(eye, m_center, 0.8f);
        camera.zNear = m_distance * 0.002f, camera.zFar = m_distance * 100.0f; // close-ups (eyes) are not cut by the near plane
        // The scene: lights, the model and a ground under it, placed by `world` (identity on the desktop).
        auto drawScene = [&](const Mat4& world, float shadowDistance) {
            m_r3->SetAmbient(Color::FromHex(0x8FA3B8FF), Color::FromHex(0x3A332CFF));
            ShadowSettings shadows;
            shadows.distance = shadowDistance;
            shadows.cascades = 4; // (gfx: sharp near the camera, still out to the distance)
            m_r3->SetShadows(shadows);
            m_r3->SetAntiAlias(m_aa);
            if (m_fog) { // scaled to the model: thick near the ground, thin above
                FogSettings fog;
                const float size = std::max((bounds.max - bounds.min).Length(), 1e-3f);
                fog.enabled = true, fog.density = 2.0f / (size * 4.0f), fog.heightFalloff = 3.0f / size, fog.baseHeight = bounds.min.y;
                fog.maxDistance = m_distance * 4.0f;
                m_r3->SetFog(fog);
            }
            m_r3->AddLight(Light3D::Sun({-0.5f, -1.0f, -0.35f}, Color::FromHex(0xFFF4E0FF), 2.5f, m_shadows));
            if (model) { model->Draw(*m_r3, m_animDemo ? world * m_animWorld : world); }
            if (m_cloth) { // B: a cloth sheet held at two corners above the model, falling onto its bounding sphere
                const Vec3 centre = bounds.Center();
                const float size = std::max((bounds.max - bounds.min).Length(), 1e-3f);
                if (m_clothBody.positions.empty()) {
                    m_clothBody = XpbdBody::Cloth(24, 24, size / 23.0f * 0.8f);
                    const Vec3 origin{centre.x - size * 0.4f, bounds.max.y + size * 0.05f, centre.z - size * 0.4f};
                    for (Vec3& p : m_clothBody.positions) { p = world.TransformPoint(p + origin); }
                }
                const std::pair<std::uint32_t, Vec3> pins[] = {{0u, m_clothBody.positions[0]}, {23u, m_clothBody.positions[23]}};
                const XpbdCollider ball{XpbdCollider::Shape::Sphere, world.TransformPoint(centre), {}, size * 0.35f};
                XpbdSettings cs;
                cs.groundY = world.TransformPoint(bounds.min).y;
                m_r3->DrawSoftBody(2, m_clothBody, cs, pins, std::span(&ball, 1), m_dt, Color::FromHex(0x3F7FBFFF));
            }
            if (m_liquid) { // J: a dam break in a box beside the model (gfx renderer)
                const float size = std::max((bounds.max - bounds.min).Length(), 1e-3f);
                FluidSettings water;
                water.radius = size * 0.04f;
                const Vec3 base = world.TransformPoint({bounds.max.x + size * 0.1f, bounds.min.y, bounds.min.z});
                water.boxMin = base, water.boxMax = base + Vec3{size * 0.6f, size * 0.6f, size * 0.3f};
                const std::vector<Vec3> start = m_liquidStarted ? std::vector<Vec3>{} : FluidBlock(water, water.boxMin, water.boxMin + Vec3{size * 0.2f, size * 0.3f, size * 0.3f});
                m_liquidStarted = true;
                m_r3->DrawFluid(3, water, start, m_dt, Color::FromHex(0x3A8FE0E0));
            }
            if (m_particles) { // X: a spark fountain on top of the model (gfx renderer)
                ParticleSettings sparks;
                sparks.maxParticles = 20000, sparks.spawnPerSecond = 6000.0f, sparks.velocity = {0, 4, 0}, sparks.spread = 1.5f;
                sparks.groundY = bounds.min.y, sparks.lifetimeMin = 1.5f, sparks.lifetimeMax = 3.0f, sparks.sizeStart = 0.02f, sparks.sizeEnd = 0.005f;
                const float scale = std::max((bounds.max - bounds.min).Length(), 1e-3f);
                sparks.velocity = sparks.velocity * scale * 0.5f, sparks.spread *= scale * 0.5f, sparks.sizeStart *= scale, sparks.sizeEnd *= scale;
                m_r3->DrawParticles(1, sparks, world * Mat4::Translation({(bounds.min.x + bounds.max.x) * 0.5f, bounds.max.y, (bounds.min.z + bounds.max.z) * 0.5f}), m_dt);
            }
            if (m_animDemo) { DrawProps(world); }
            if (m_splats.IsValid()) { m_r3->DrawSplats(m_splats, world * SplatOrientation()); }
            Material3D ground;
            ground.baseColor = Color::FromHex(0x5C6670FF), ground.roughness = 0.9f;
            if (m_splats.IsValid()) { return; } // captured scenes bring their own ground
            const float size = m_radius * 6.0f;
            m_r3->Draw(m_ground, ground, world * Mat4::Trs({m_center.x, m_floor, m_center.z}, {}, {size, 1, size}));
        };
        TextureId shown = m_target;
        if (!m_vr && m_services) { m_vr = m_services->Get<IVrSystem>(); }
        if (m_vr && m_vr->Available()) {
            // VR: the model stands 1.2 m in front of the user's starting spot, 1 m across, on the floor.
            const std::array<int, 2> size = m_vr->RecommendedEyeSize();
            if (!m_eyes[0].IsValid()) {
                for (TextureId& e : m_eyes) { e = m_r3->CreateViewTarget(size[0], size[1]); }
            }
            VrInput(ctx, t.unscaledDeltaTime);
            if (m_vr->BackendName() == "simulator" && m_input) { // no headset: drag looks around, arrows walk, PageUp/PageDown up/down
                if (m_input->IsMouseDown(MouseButton::Left)) {
                    const Vec2 d = m_input->MouseDelta();
                    m_simYaw -= d.x * 0.006f, m_simPitch = std::clamp(m_simPitch - d.y * 0.006f, -1.4f, 1.4f);
                }
                const Quat look = Quat::AxisAngle({0, 1, 0}, m_simYaw) * Quat::AxisAngle({1, 0, 0}, m_simPitch);
                const Vec3 forward = Quat::AxisAngle({0, 1, 0}, m_simYaw).Rotate({0, 0, -1}), right{-forward.z, 0, forward.x};
                auto key = [&](Key k) { return m_input->IsKeyDown(k) ? 1.0f : 0.0f; };
                const float step = 1.5f * t.unscaledDeltaTime;
                m_simPos += (forward * (key(Key::Up) - key(Key::Down)) + right * (key(Key::Right) - key(Key::Left))) * step;
                m_simPos.y = std::clamp(m_simPos.y + (key(Key::PageUp) - key(Key::PageDown)) * step, 0.3f, 2.5f);
                static_cast<SimulatorVr*>(m_vr)->SetHeadPose({m_simPos, look});
            }
            const float scale = 0.5f / m_radius;
            const Mat4 world = Mat4::Translation({0, 0, -1.2f}) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, m_vrYaw)) * Mat4::Scale({scale, scale, scale}) *
                               Mat4::Translation({-m_center.x, -m_floor, -m_center.z});
            const VrFrame frame = m_vr->BeginFrame();
            if (frame.shouldRender) {
                RecordEyes(*m_r3, frame, m_vr->BlendMode(), std::span<const TextureId, 2>(m_eyes), 0.05f, 100.0f, Color::FromHex(0x1B2633FF),
                           [&](int, const Mat4&) { drawScene(world, 6.0f), DrawVrDebug(); });
                m_vr->EndFrame(m_eyes);
            } else {
                m_vr->EndFrame({});
            }
            shown = m_eyes[0]; // the desktop mirrors the left eye
        } else {
            m_r3->BeginView(m_target, camera, Color::FromHex(0x1B2633FF));
            drawScene(Mat4::Identity(), m_distance * 4.0f);
            m_r3->EndView();
        }
        // Show the view full screen through the 2D pipeline (canvas space).
        SpriteDraw sprite;
        sprite.texture = shown;
        sprite.space = DrawSpace::Canvas;
        sprite.transform.position = {0.5f, 0.5f};
        sprite.size = {1.0f, 1.0f};
        sprite.layer = -30000;
        m_r2->DrawSprite(sprite);
        const Stats3D s = m_r3->LastStats();
        if (m_animDemo) {
            auto on = [](bool b) { return b ? "on" : "off"; };
            m_r2->DrawText(Format("--anim  [Up/Down] speed {:.1f} m/s  [K] step {}  [L] wall {}  [G] look at camera {}", m_animSpeed, on(m_step), on(m_wall), on(m_lookAtCamera)),
                           {0.01f, 0.07f}, 0.022f, Color{0.7f, 1, 0.8f, 1}, 30000, DrawSpace::Canvas);
            m_r2->DrawText(Format("[J] sit {}  [C] cross legs {}  [P] procedural {}  [O] door {}  [T] shove  lean {:.0f}%", on(m_sitting), on(m_crossLegs), on(m_procedural), on(m_doorDemo), m_lean.Weight() * 100.0f),
                           {0.01f, 0.105f}, 0.022f, Color{0.7f, 1, 0.8f, 1}, 30000, DrawSpace::Canvas);
            if (m_proc) {
                const anim::HumanoidRig& r = m_proc->rig;
                m_r2->DrawText(Format("rig: hips {} legs {} arms {} head {} eyes {}   blink {:.1f}  eye yaw {:.2f} head yaw {:.2f}", r.hips >= 0, r.HasLegs(), r.HasArms(),
                                      r.head >= 0, r.eye[0] >= 0, m_proc->gaze.Blink(), m_proc->gaze.EyeYaw(), m_proc->gaze.HeadYaw()),
                               {0.01f, 0.14f}, 0.02f, Color::White().WithAlpha(0.7f), 30000, DrawSpace::Canvas);
            }
        }
        m_r2->DrawText(Format("{} draws ({} lod), {} culled, {} triangles, {} splats   drag: orbit  wheel: zoom  N: animation  S: shadows  Space: pause", s.drawn, s.lodDraws, s.culled, s.triangles, s.splats),
                       {0.01f, 0.03f}, 0.022f, Color::White().WithAlpha(0.8f), 30000, DrawSpace::Canvas);
    }
    /// VR test overlay: controllers (box; red = trigger, green = squeeze), their aim rays, tracked hand joints, the eye
    /// gaze point, and the solved body's joints. Left stick turns the model; A on the right controller toggles
    /// passthrough where supported.
    void DrawVrDebug() {
        auto cube = [&](Vec3 p, Quat q, Vec3 size, Color c) {
            Material3D m;
            m.baseColor = c, m.roughness = 0.6f;
            m_r3->Draw(m_cube, m, Mat4::Trs(p, q, size));
        };
        for (VrHand hand : {VrHand::Left, VrHand::Right}) {
            const VrController c = m_vr->Controller(hand);
            if (c.active) {
                cube(c.grip.position, c.grip.orientation, {0.04f, 0.04f, 0.1f}, Color{0.6f + 0.4f * c.trigger, 0.6f + 0.4f * c.squeeze - 0.6f * c.trigger, 0.6f, 1});
                const Vec3 forward = c.aim.orientation.Rotate({0, 0, -1});
                cube(c.aim.position + forward * 0.5f, c.aim.orientation, {0.003f, 0.003f, 1.0f}, Color{0.3f, 0.8f, 1.0f, 1});
            }
            const VrHandSkeleton s = m_vr->HandSkeleton(hand);
            if (s.active) {
                for (std::size_t j = 0; j < kVrHandJoints; ++j) {
                    const float r = std::max(s.radii[j], 0.004f);
                    cube(s.joints[j].position, s.joints[j].orientation, {r * 1.6f, r * 1.6f, r * 1.6f}, Color{1, 0.85f, 0.6f, 1});
                }
            }
        }
        const VrEyes eyes = m_vr->Eyes();
        if (eyes.active) { cube(eyes.gaze.position + eyes.gaze.orientation.Rotate({0, 0, -2}), {}, {0.03f, 0.03f, 0.03f}, Color{1, 1, 0, 1}); }
        for (const VrTracker& t : m_vr->Trackers()) { // orange body trackers, purple room (environment) trackers
            cube(t.pose.position, t.pose.orientation, {0.07f, 0.03f, 0.07f}, IsBodyRole(t.role) ? Color{1, 0.5f, 0.1f, t.active ? 1.0f : 0.4f} : Color{0.7f, 0.3f, 1, 1});
        }
        const VrBody body = m_vr->Body();
        for (std::size_t j = 0; j < kVrBodyJoints; ++j) {
            if (j == std::size_t(VrBodyJoint::Head)) { continue; } // would fill the view
            cube(body.joints[j].position, body.joints[j].orientation, {0.05f, 0.05f, 0.05f}, body.tracked[j] ? Color{0.2f, 1, 0.3f, 1} : Color{0.6f, 0.6f, 0.9f, 1});
        }
    }
    void VrInput(const EngineContext& ctx, float dt) {
        const VrController left = m_vr->Controller(VrHand::Left), right = m_vr->Controller(VrHand::Right);
        if (left.active) { m_vrYaw += left.stick.x * dt * 1.5f; }
        const bool a = right.active && (right.buttons & kVrButtonA);
        if (a && !m_vrA) {
            const VrBlendMode next = m_vr->BlendMode() == VrBlendMode::Opaque ? VrBlendMode::AlphaBlend : VrBlendMode::Opaque;
            ctx.log->Info("Viewer", "passthrough {}", m_vr->SetBlendMode(next) ? (next == VrBlendMode::Opaque ? "off" : "on") : "not supported by this headset/runtime");
        }
        m_vrA = a;
        if (!m_vrLogged) {
            m_vrLogged = true;
            const VrSystemInfo info = m_vr->Info();
            ctx.log->Info("Viewer", "VR: {} on {} (hands {}, body {}, eyes {}, passthrough {}); controllers: {} / {}", info.system, info.runtime, info.handTracking, info.bodyTracking,
                          info.eyeTracking, info.passthrough, m_vr->ControllerModel(VrHand::Left).profile, m_vr->ControllerModel(VrHand::Right).profile);
        }
        if (m_vr->Trackers().size() != m_vrTrackersLogged) { // log the tracker set whenever it changes
            m_vrTrackersLogged = m_vr->Trackers().size();
            std::string names;
            for (const VrTracker& t : m_vr->Trackers()) { names += std::string(names.empty() ? "" : ", ") + t.name.data(); }
            ctx.log->Info("Viewer", "VR trackers: {} ({})", m_vrTrackersLogged, names.empty() ? "none" : names);
        }
    }
    /// The procedural-animation test scene's world (as the probe answers it): floor y = 0, a 0.15 m step for x > 0,
    /// a wall at x = -0.55, a chair seat behind the character.
    struct DemoLevel final : anim::IAnimationProbe {
        bool step = true, wall = true;
        std::optional<anim::ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
            std::optional<anim::ProbeHit> best;
            auto consider = [&](float t, Vec3 n) { if (t >= 0 && t <= max && (!best || t < best->distance)) { best = anim::ProbeHit{o + d * t, n, t}; } };
            if (d.y < -1e-4f) { // floors (step top when above it)
                const float h0 = 0.0f;
                consider((o.y - h0) / -d.y, {0, 1, 0});
                if (step) {
                    const float t = (o.y - 0.15f) / -d.y;
                    const Vec3 p = o + d * t;
                    if (p.x > 0 && p.x < 1.0f && std::fabs(p.z) < 1.0f) { consider(t, {0, 1, 0}); }
                }
            }
            if (wall && d.x < -1e-4f) {
                const float t = (o.x + 0.55f) / -d.x;
                const Vec3 p = o + d * t;
                if (p.y > 0 && p.y < 2.0f && std::fabs(p.z) < 1.2f) { consider(t, {1, 0, 0}); }
            }
            return best;
        }
    } m_level;
    void DrawProps(const Mat4& world) {
        Material3D prop;
        prop.baseColor = Color::FromHex(0x8A7F72FF), prop.roughness = 0.8f;
        if (m_level.step) { m_r3->Draw(m_cube, prop, world * Mat4::Trs({0.5f, 0.075f, 0}, {}, {1.0f, 0.15f, 2.0f})); }
        if (m_level.wall) { m_r3->Draw(m_cube, prop, world * Mat4::Trs({-0.6f, 1.0f, 0}, {}, {0.1f, 2.0f, 2.4f})); }
        if (m_doorDemo) { // the door panel, swung about its hinge
            prop.baseColor = Color::FromHex(0x9C7A55FF);
            const Quat swing = Quat::AxisAngle({0, 1, 0}, m_doorAngle);
            const Vec3 centre = Vec3{-0.5f, 0, 0.35f} + swing.Rotate({0.45f, 0, 0}) + Vec3{0, 1.0f, 0};
            m_r3->Draw(m_cube, prop, world * Mat4::Trs(centre, swing, {0.9f, 2.0f, 0.04f}));
        }
        if (m_sitting) {
            prop.baseColor = Color::FromHex(0x6B4F3AFF);
            const float h = m_proc ? m_proc->body.KneeHeight() : 0.45f, d = m_proc ? m_proc->body.thigh : 0.45f; // sized to the character
            m_r3->Draw(m_cube, prop, world * Mat4::Trs({0, h * 0.5f, -0.25f * d}, {}, {1.1f * d, h, d})); // chair seat block
        }
    }
    /// --anim: locomotion graph (idle / walk / run by speed when the clips exist) + the procedural rig on the level.
    void AnimDemo(const EngineContext& ctx, Model3D& model, float dt) {
        if (!m_animator) {
            using namespace anim;
            Skeleton skeleton = Skeleton::FromModel(model.data);
            auto find = [&](std::initializer_list<const char*> words) -> NodePtr {
                for (const gltf::Animation& a : model.data.animations) {
                    std::string n = a.name;
                    for (char& c : n) { c = char(std::tolower(static_cast<unsigned char>(c))); }
                    for (const char* w : words) { if (n.find(w) != std::string::npos) { return std::make_shared<ClipNode>(&a); } }
                }
                return nullptr;
            };
            NodePtr idle = find({"idle", "survey", "stand"}), walk = find({"walk"}), run = find({"run", "jog"});
            NodePtr root;
            if (walk || run) {
                std::vector<BlendSpace1D::Point> points;
                if (idle) { points.push_back({0.0f, idle}); }
                if (walk) { points.push_back({1.4f, walk}); }
                if (run) { points.push_back({4.0f, run}); }
                // Line the cycles up on the left foot's contact (else walk + run blend a planted and a lifted foot).
                const HumanoidRig rig = HumanoidRig::Detect(skeleton);
                if (rig.foot[0] >= 0 && walk && run) {
                    auto clipOf = [&](const NodePtr& n) { return static_cast<ClipNode*>(n.get()); };
                    const float walkPhase = FootContactPhase(*clipOf(walk)->Clip(), skeleton, rig.foot[0]);
                    const float runPhase = FootContactPhase(*clipOf(run)->Clip(), skeleton, rig.foot[0]);
                    clipOf(run)->SetPhaseOffset(runPhase - walkPhase);
                    ctx.log->Info("Viewer", "--anim: left foot down at {:.2f} (walk) / {:.2f} (run) of the cycle: run shifted to match", walkPhase, runPhase);
                }
                root = std::make_shared<BlendSpace1D>("speed", points);
                ctx.log->Info("Viewer", "--anim: locomotion blend space ({} clips by speed)", points.size());
            } else {
                root = model.data.animations.empty() ? NodePtr{} : std::make_shared<ClipNode>(&model.data.animations[std::size_t(std::max(m_animation, 0))]);
            }
            m_animator = std::make_unique<Animator>(skeleton, root);
            m_proc = std::make_unique<ProceduralRig>(skeleton);
            m_proc->layers = {&m_lean, &m_bump}; // (Social.hpp: settles back against the wall when still; T shoves)
            const HumanoidRig& r = m_proc->rig;
            ctx.log->Info("Viewer", "--anim rig: hips {} spine {} head {} eyes {}/{} legs {} arms {}", r.hips, r.spine, r.head, r.eye[0], r.eye[1], r.HasLegs(), r.HasArms());
        }
        if (m_input) {
            if (m_input->WasKeyPressed(Key::Up)) { m_animSpeed = std::min(m_animSpeed + 0.5f, 5.0f); }
            if (m_input->WasKeyPressed(Key::Down)) { m_animSpeed = std::max(m_animSpeed - 0.5f, 0.0f); }
            if (m_input->WasKeyPressed(Key::K)) { m_step = !m_step; }
            if (m_input->WasKeyPressed(Key::L)) { m_wall = !m_wall; }
            if (m_input->WasKeyPressed(Key::G)) { m_lookAtCamera = !m_lookAtCamera; }
            if (m_input->WasKeyPressed(Key::J)) { m_sitting = !m_sitting; }
            if (m_input->WasKeyPressed(Key::C)) { m_crossLegs = !m_crossLegs; }
            if (m_input->WasKeyPressed(Key::P)) { m_procedural = !m_procedural; }
            if (m_input->WasKeyPressed(Key::O)) { m_doorDemo = !m_doorDemo, m_doorAngle = 0; }
            m_bumpNow = m_input->WasKeyPressed(Key::T);
        }
        m_level.step = m_step, m_level.wall = m_wall;
        m_animator->params.SetFloat("speed", m_sitting ? 0.0f : m_animSpeed);
        m_animator->Update(m_paused || m_sitting ? 0.0f : dt); // seated: hold the pose (one-clip models would keep walking)
        anim::ApplyToModel(m_animator->pose, model.data);
        if (model.data.animations.empty() && m_proc) { // no clips: stand relaxed instead of in the T-pose
            gltf::UpdateWorld(model.data);
            anim::PoseEditor relax(model.data, m_animWorld);
            anim::RelaxBindPose(relax, m_proc->rig, {0, 0, 1});
        }
        if (!m_procedural) { return; }
        anim::ProceduralRig& p = *m_proc;
        const Vec3 forward{0, 0, 1}; // glTF characters face +z
        const Vec3 eye = m_center + Vec3{std::sin(m_yaw) * std::cos(m_pitch), std::sin(m_pitch), std::cos(m_yaw) * std::cos(m_pitch)} * m_distance;
        p.gaze.target = m_lookAtCamera ? std::optional<Vec3>(eye) : std::nullopt;
        p.sit.seated = m_sitting;
        // A chair that fits this character: as high as its knees, the front edge under its thighs (measured body).
        const float seatH = p.body.KneeHeight(), depth = p.body.thigh;
        p.sit.seat = {{0, seatH, -0.25f * depth}, forward, {0, 0, depth}, {}};
        p.sit.cross = m_crossLegs ? anim::Sit::Cross::LeftOverRight : anim::Sit::Cross::None;
        p.breathing.exertion = std::clamp(m_animSpeed / 4.0f, 0.0f, 1.0f);
        // Door demo: a door 0.35 m ahead; once the hand holds the handle the "game" swings it open, then closes it.
        p.door.door = {{-0.5f, 0, 0.35f}, {1, 0, 0}, 0.9f, 1.0f, m_doorAngle, 1.1f};
        p.door.active = m_doorDemo;
        if (m_doorDemo && p.door.phase == anim::DoorInteraction::Phase::Holding) { m_doorAngle = std::max(m_doorAngle - dt * 0.7f, -1.2f); } // pushed: swings away
        if (m_doorDemo && p.door.phase == anim::DoorInteraction::Phase::Released && (m_doorRest += dt) > 2.0f) { // again
            m_doorAngle = 0, m_doorRest = 0, p.door.active = false, p.door.phase = anim::DoorInteraction::Phase::Idle;
        }
        if (m_bumpNow && p.rig.chest >= 0) { // a shove from the front-left at 1.5 m/s: the upper body gives and springs back
            const anim::PoseEditor at(model.data, m_animWorld);
            m_bump.Bump(at, p.rig, at.Position(p.rig.chest) + Vec3{0.2f, 0, 0.3f}, {0, 0, -1.5f});
        }
        p.Update(model.data, m_animWorld, &m_level, forward, m_animSpeed > 0.3f && !m_sitting, m_paused ? 0.0f : dt);
    }
    Mat4 SplatOrientation() const { return m_flip ? Mat4::Rotation(Quat::AxisAngle({1, 0, 0}, 3.14159265f)) : Mat4::Identity(); }
    void Frame(const Aabb& bounds) {
        const Aabb b = bounds.Empty() ? Aabb{{-1, -1, -1}, {1, 1, 1}} : bounds;
        m_center = b.Center();
        m_radius = std::max(b.Extent().Length(), 0.01f);
        m_distance = m_radius * 2.6f;
        // A hair below the model: flat models (MorphPrimitivesTest's base) would z-fight a ground at min.y.
        m_floor = b.min.y - m_radius * 0.004f;
    }

    std::string m_file;
    std::vector<std::string> m_playlist; ///< folder mode
    int m_index = 0;
    EngineContext m_ctx{};
    int m_animation = 0;
    float m_yaw = 0.6f, m_pitch = 0.35f;
    IRenderer2D* m_r2 = nullptr;
    IRenderer3D* m_r3 = nullptr;
    IInput* m_input = nullptr;
    IVrSystem* m_vr = nullptr;
    ServiceRegistry* m_services = nullptr;
    std::unique_ptr<anim::Animator> m_animator;
    std::unique_ptr<anim::ProceduralRig> m_proc;
    anim::LeanOnWall m_lean;
    anim::BumpReaction m_bump;
    bool m_bumpNow = false;
    Mat4 m_animWorld{};
    float m_animSpeed = 0.0f, m_doorAngle = 0.0f, m_doorRest = 0.0f;
    bool m_doorDemo = false;
    bool m_animDemo = false, m_step = true, m_wall = true, m_lookAtCamera = true, m_sitting = false, m_crossLegs = false, m_procedural = true;
public:
    void EnableAnimDemo() { m_animDemo = true; }
    void SetMorph(std::string name, float weight) { m_morphs.emplace_back(std::move(name), weight); }
    std::vector<std::pair<std::string, float>> m_morphs; ///< --morph overrides
    std::vector<std::string> m_morphNames;
    int m_morphStep = -1; ///< M: the target shown at weight 1 (-1 = none)
    bool m_morphListed = false;
private:
    SplatsId m_splats;
    MeshId m_cube;
    float m_vrYaw = 0, m_simYaw = 0, m_simPitch = 0;
    Vec3 m_simPos{0, 1.7f, 0};
    bool m_vrA = false, m_vrLogged = false;
    std::size_t m_vrTrackersLogged = ~std::size_t(0);
    Aabb m_splatBounds;
    bool m_flip = true;
    TextureId m_eyes[2]{};
    AssetManager* m_assets = nullptr;
    Model3DHandle m_model;
    MeshId m_ground;
    TextureId m_target;
    int m_targetW = 0, m_targetH = 0;
    Vec3 m_center{};
    float m_radius = 1, m_distance = 3, m_floor = 0, m_time = 0;
    bool m_framed = false, m_paused = false, m_shadows = true;
    View3D::AntiAlias m_aa = View3D::AntiAlias::Smaa;
    bool m_fog = g_startFog;
    bool m_particles = false, m_cloth = false, m_liquid = false, m_liquidStarted = false;
    XpbdBody m_clothBody;
    float m_dt = 0.0f;
    int m_variant = -1;
};

} // namespace

int main(int argc, char** argv) {
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Model viewer";
    std::string file;
    int animation = 0;
    bool shadows = true;
    int vr = 0; // 1 = OpenXR, 2 = simulator
    bool animDemo = false;
    std::vector<std::pair<std::string, float>> morphs;
    float yaw = 0.6f, pitch = 0.35f;
    bool noShadows = false;
    CommandLine cli("model_viewer", "Shows a glTF / glb model (PBR, skinning, morph targets, animations; .vrm.glb avatars too).");
    cli.Positional("MODEL.glb|.gltf|.obj|.stl|.ply|.usda|.usdz|.fbx", "the model to show", file, true)
        .Option("--animation", "N", "the animation to play (0 = the first)", animation, 0, 1000)
        .Flag("--anim", "the animation-graph demo (blend trees, layers) on the model's clips", animDemo)
        .Option("--morph", "NAME=WEIGHT", "set a morph target (blendshape) weight; repeatable", [&](std::string_view m) {
            const auto eq = m.find('=');
            float w = 1.0f;
            if (eq != std::string_view::npos) {
                const std::string_view t = m.substr(eq + 1);
                if (std::from_chars(t.data(), t.data() + t.size(), w).ec != std::errc()) { return false; }
            }
            morphs.emplace_back(std::string(m.substr(0, eq)), w);
            return true;
        })
        .Flag("--no-shadows", "draw without the shadow map", noShadows)
        .Flag("--fog", "start with volumetric fog on", g_startFog)
        .Option("--yaw", "RAD", "starting orbit angle around the model (radians)", yaw, -100.0f, 100.0f)
        .Option("--pitch", "RAD", "starting orbit height (radians)", pitch, -1.5f, 1.5f)
        .Flag("--vr", "view it in a headset (OpenXR)", [&] { vr = 1; })
        .Flag("--vr-sim", "the VR desktop simulator", [&] { vr = 2; })
        .Example("DamagedHelmet.glb", "a model, orbiting")
        .Example("Fox.glb --animation 2", "play its third animation")
        .Example("Avatar.vrm.glb --morph Blink=1 --renderer gfx", "a blendshape set, drawn with gfx (Vulkan / Metal)");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    shadows = !noShadows;
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<ModelsModule>()); // glTF loading (needs the render module's IRenderer3D)
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ui::PauseMenuModule>()); // Esc: Resume / Settings / Controls / Quit
    auto viewer = std::make_unique<ViewerModule>(file, animation, shadows, yaw, pitch);
    if (animDemo) { viewer->EnableAnimDemo(); }
    for (auto& [name, weight] : morphs) { viewer->SetMorph(name, weight); }
    engine.AddModule(std::move(viewer));
    if (vr == 1) { // OpenXR: SteamVR, Meta's runtime... (--renderer gl: Windows OpenGL; --renderer gfx: Vulkan)
        // Before engine.Initialize: with Vulkan the runtime picks the GPU and extensions the renderer then uses.
        auto xr = std::make_unique<OpenXrVr>(config.renderer == "gfx" ? OpenXrVr::Graphics::Vulkan : OpenXrVr::Graphics::OpenGL);
        if (!xr->Available()) { std::fprintf(stderr, "VR: %s (continuing on the desktop)\n", std::string(xr->LastError()).c_str()); }
        else { engine.AddModule(std::make_unique<VrModule>(std::move(xr))); }
    } else if (vr == 2) {
        engine.AddModule(std::make_unique<VrModule>()); // the desktop simulator
    }
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode(); // (a failed TAS script: 1)
}
