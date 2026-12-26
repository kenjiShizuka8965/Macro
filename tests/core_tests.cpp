// Minimal self-contained test runner for the core module (no external framework).
#include <algorithm>
#include "TestArgs.hpp"
#include <cstdio>
#include "macro/core/Bvh.hpp"
#include "macro/core/EntityIndex.hpp"
#include "macro/core/SpringBones.hpp"
#include "macro/core/anim/AnimGraph.hpp"
#include "macro/core/anim/AnimGraphFile.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/simd/VecMath.hpp"
#include "macro/core/simd/Fft.hpp"
#include "macro/core/simd/Gemm.hpp"
#include "macro/core/Gguf.hpp"
#include "macro/core/simd/Convert.hpp"
#include "macro/core/audio/Hrtf.hpp"
#include "macro/core/audio/Acoustics.hpp"
#include "macro/core/audio/Vbap.hpp"
#include "macro/core/render/Morph.hpp"
#include "macro/core/render/Unwrap.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/FramePacer.hpp"
#include "macro/core/HandlePool.hpp"
#include "macro/core/OneEuroFilter.hpp"
#include "macro/core/vr/AimStabilizer.hpp"
#include "macro/core/vr/GazeTest.hpp"
#include "macro/core/vr/GazeTracker.hpp"
#include "macro/core/Timers.hpp"
#include "macro/core/EventQueue.hpp"
#include "macro/core/StateMachine.hpp"
#include "macro/core/anim/BodyIk.hpp"
#include "macro/core/anim/Procedural.hpp"
#include "macro/core/anim/Locomotion.hpp"
#include "macro/core/anim/Contacts.hpp"
#include "macro/core/anim/AvatarState.hpp"
#include "macro/core/anim/Social.hpp"
#include "macro/core/audio/Viseme.hpp"
#include "macro/core/anim/Retarget.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/render/Splats.hpp"
#include "macro/core/render/RenderTypes3D.hpp"
#include "macro/core/Components.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/JobSystem.hpp"
#include <filesystem>
#include <fstream>
#include "macro/core/Localisation.hpp"
#include "macro/core/Subtitles.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Dialogue.hpp"
#include "macro/core/Gltf.hpp"
#include "macro/core/MeshFormats.hpp"
#include "macro/core/Usd.hpp"
#include "macro/core/Fbx.hpp"
#include "macro/core/render/Shapes.hpp"
#include "macro/core/render/Environment.hpp"
#include "macro/core/Projectiles.hpp"
#include "macro/core/media/ImageOps.hpp"
#include "macro/core/media/SpriteSheet.hpp"
#include "macro/core/Tilemap.hpp"
#include "macro/core/ai/Pathfinding.hpp"
#include "macro/core/ai/Navigation.hpp"
#include "macro/core/ai/NavMesh.hpp"
#include "macro/core/ai/Steering.hpp"
#include "macro/core/ai/Behaviour.hpp"
#include "macro/core/CameraRigs.hpp"
#include "macro/core/Sequencer.hpp"
#include "macro/core/physics/Vehicle.hpp"
#include "macro/core/physics/Aero.hpp"
#include "macro/core/physics/Rope.hpp"
#include "macro/core/physics/SoftGround.hpp"
#include "macro/core/Pack.hpp"
#include "macro/core/Accessibility.hpp"
#include "macro/core/audio/Shockwaves.hpp"
#include "macro/core/world/EnvironmentField.hpp"
#include "macro/core/CrashReport.hpp"
#include "macro/core/SaveGame.hpp"
#if !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/core/vr/ControllerAnimator.hpp"
#include "macro/core/mods/IModSystem.hpp"        // (interfaces for later systems: compiled here so they stay valid)
#include "macro/core/online/IOnlineService.hpp"
#include "macro/core/online/OfflineOnlineService.hpp"
#include "macro/core/render/ILightmapBaker.hpp"
#include "macro/core/world/IVoxelWorld.hpp"
#include "meshoptimizer.h"
#include "macro/core/Tas.hpp"
#include "macro/core/TextEdit.hpp"
#include "macro/core/Clipboard.hpp"
#include <cstring>
#include "macro/core/Replay.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/ThreadBudget.hpp"
#include "macro/core/Tween.hpp"
#include <bit>
#include <atomic>
#include <numeric>
#include "macro/core/FileSystem.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/core/Random.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Units.hpp"
#include "macro/core/Profiler.hpp"
#include "macro/core/ui/Imui.hpp"
#include "macro/core/Svg.hpp"
#include "macro/core/Reflect.hpp"
#include "macro/core/SceneFile.hpp"
#include "macro/core/Undo.hpp"
#include "macro/core/text/LineBreak.hpp"
#include "macro/core/text/Bidi.hpp"
#include "macro/core/QrCode.hpp"
#include "macro/core/audio/AcousticModem.hpp"
#include "macro/core/text/OpenType.hpp"
#include "macro/core/text/Msdf.hpp"
#include "macro/core/input/ActionMap.hpp"
#include <thread>

using namespace macro;
using namespace macro::literals;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

// ---- compile-time checks ------------------------------------------------------------------
constexpr ReferenceResolution kRef{1920, 1080};
using Ui = Canvas<kRef>;
static_assert(Ui::Point(960_px, 50_pct) == Vec2{0.5f, 0.5f});
static_assert(Ui::Size(1920_px, 100_pct) == Vec2{1.0f, 1.0f});
static_assert(Ui::Width(0.25_n) == 0.25f);
static_assert(TypeIdOf<Transform>() != TypeIdOf<Parent>());
static_assert(TypeIdOf<Transform>() == TypeIdOf<Transform>());
static_assert(Component<Transform> && Component<Name>);
static_assert("jump"_id == "jump"_id && !("jump"_id == "fire"_id));
static_assert([] { Random r(42); Random s(42); return r.NextU32() == s.NextU32(); }());

struct Velocity { Vec2 v; };
struct Hit { int damage; };

// Frame-time profiler: frame intervals, waits not counted as work, sums per name, percentiles, JSON.
static void TestProfiler() {
    FrameProfiler p;
    for (int i = 0; i < 10; ++i) {
        p.BeginFrame();
        p.Add("work", FrameProfiler::Kind::Cpu, 1.0);
        p.Add("work", FrameProfiler::Kind::Cpu, 2.0);               // same name twice: summed
        p.Add("watts", FrameProfiler::Kind::Value, 5.0 + i);        // a value: the newest wins
        p.Add("vsync", FrameProfiler::Kind::Wait, 1000.0);          // more than the frame took: work clamps to 0
        p.EndFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(i == 9 ? 30 : 2)); // (Windows sleeps in ~15.6 ms ticks)
    }
    p.BeginFrame(); // closes frame 9 (the slow one)
    const auto s = p.Summarize(100);
    CHECK(s.frames == 10);
    CHECK(s.maxMs >= 25.0 && s.p999Ms == s.maxMs && s.p50Ms < 20.0);
    CHECK(s.cpuAverageMs == 0.0);
    bool sawWork = false, sawWatts = false;
    for (const auto& r : s.rows) {
        if (r.name == "work") { sawWork = true; CHECK(r.average == 3.0); }
        if (r.name == "watts") { sawWatts = true; CHECK(r.average == 9.5 && r.kind == FrameProfiler::Kind::Value); }
    }
    CHECK(sawWork && sawWatts && s.rows.back().kind == FrameProfiler::Kind::Value);
    const std::string json = p.ToJson(100, "test \"quoted\"");
    CHECK(json.find("\"format\":\"macro-profile-1\"") != std::string::npos && json.find("test \\\"quoted\\\"") != std::string::npos);
    std::printf("profiler: 10 frames, max %.1f ms, json %zu bytes\n", s.maxMs, json.size());

    // Budgets as data: averages and peaks, frame/cpu/named rows, asset lines skipped, errors reported.
    std::vector<std::string> errors;
    const auto budgets = ParseBudgets("# comment\nwork = 2.5\npeak frame = 10\nwatts=20 # W\nasset .png = 64 MB\nbroken\nx = abc\n", &errors);
    CHECK(budgets.size() == 3 && errors.size() == 2 && budgets[1].peak && budgets[1].name == "frame" && budgets[2].limit == 20);
    p.SetBudgets(budgets);
    const auto b = p.Summarize(100);
    CHECK(b.overruns.size() == 2); // work 3 > 2.5, peak frame >= 19 > 10; watts 9.5 <= 20
    for (const auto& r : b.rows) {
        if (r.name == "work") { CHECK(r.overBudget && r.budget == 2.5); }
        if (r.name == "watts") { CHECK(!r.overBudget && r.budget == 20); }
    }
    CHECK(p.ToJson(100, "b").find("\"budgets\":[[\"work\",2.5,0]") != std::string::npos);
}

// Subtitles: reading time, modes, caption merging, oldest lines give way, expiry.
static void TestSubtitles() {
    Subtitles sub;
    CHECK(Subtitles::ReadingTime("Hi") == 2.0f && Subtitles::ReadingTime(std::string(500, 'x')) == 8.0f);
    sub.Caption("[crash]"); // Dialogue mode: no sounds
    CHECK(sub.Visible().empty());
    sub.mode = Subtitles::Mode::DialogueAndSounds;
    sub.Say("Go go go!", "Coach", 1.0f);
    sub.Caption("[crash]");
    sub.Update(0.5);
    sub.Caption("[crash]"); // extends, not duplicated
    CHECK(sub.Visible().size() == 2 && sub.Visible()[0].speaker == "Coach");
    sub.Update(0.6); // 1.1 s: the dialogue (1 s) is gone, the caption (0.5 + 2 s) stays
    CHECK(sub.Visible().size() == 1 && sub.Visible()[0].sound);
    for (int i = 0; i < 5; ++i) { sub.Say("line " + std::to_string(i)); }
    CHECK(sub.Visible().size() == 3 && sub.Visible().back().text == "line 4");
    sub.mode = Subtitles::Mode::Off;
    sub.Say("hidden");
    CHECK(sub.Visible().back().text == "line 4");
    sub.Update(10);
    CHECK(sub.Visible().empty());
}

// JSON reader: values, escapes (incl. surrogate pairs), errors with positions, depth limit, round trip.
static void TestJson() {
    std::string error;
    const Json j = Json::Parse(R"({"a": [1, 2.5e1, -0.5], "s": "x\"\u00e9\ud83d\ude00", "t": true, "n": null, "o": {"k": "v"}})", &error);
    CHECK(error.empty() && j["a"].Size() == 3 && j["a"][1].Number() == 25.0 && j["a"][2].Number() == -0.5);
    CHECK(j["s"].String() == "x\"\xC3\xA9\xF0\x9F\x98\x80" && j["t"].Bool() && j["n"].IsNull() && j["o"]["k"].String() == "v");
    CHECK(j["missing"]["deeper"][3].Number(7) == 7 && !j.Has("missing"));
    CHECK(Json::Parse(j.Dump()).Dump() == j.Dump());
    for (const char* bad : {"{", "[1,]", "{\"a\" 1}", "01", "\"\\q\"", "tru", "1 2", "\"\\ud800\""}) {
        CHECK(Json::Parse(bad, &error).IsNull() && !error.empty());
    }
    Json::Parse("{\n  \"a\": x}", &error);
    CHECK(error.starts_with("line 2, column 8"));
    CHECK(Json::Parse(std::string(10000, '['), &error).IsNull() && error.find("deeply") != std::string::npos);
}

// glTF: a hand-built file (data URI buffer): hierarchy, sparse accessor, skin, animation; the same as GLB.
/// LinkPath: paths a terminal can click whole.
static void TestLinkPath() {
    CHECK(LinkPath("/home/a/b.png") == "/home/a/b.png");
    CHECK(LinkPath("C:\\Program Files\\Game\\shot 1.png") == "file:///C:/Program%20Files/Game/shot%201.png");
    CHECK(LinkPath("/Users/x/My Pictures/a.png") == "file:///Users/x/My%20Pictures/a.png");
    CHECK(LinkPath("/m/Unicode\xe2\x9d\xa4.glb") == "file:///m/Unicode%E2%9D%A4.glb");
}

/// TAS scripts: parsing (relative ticks, quotes, errors) and playback (holds, taps, waits that stop script time).
static void TestTas() {
    const char* text = "seed 9\n@2 hold move.x -0.5   # comment\n+3 tap jump\n+0 key Space tap\n+1 release move.x\n"
                       "+0 wait log \"ready\" 10\n+2 expect log \"ready\"\n+1 expect log \"never\"\n+1 quit\n";
    std::string error;
    auto script = ParseTas(text, &error);
    CHECK(script && script->hasSeed && script->seed == 9 && script->commands.size() == 8);
    if (!script) { std::printf("tas: %s\n", error.c_str()); return; }
    CHECK(script->commands[1].tick == 5 && script->commands[3].tick == 6 && script->commands[0].value == -0.5f);
    TasPlayer p(std::move(*script));
    std::vector<TasPlayer::Frame> frames;
    for (int i = 0; i < 12; ++i) {
        if (i == 9) { p.OnLog("[Game] ready to go"); } // the wait started at tick 6: 3 ticks later
        frames.push_back(p.Step());
    }
    CHECK(frames[1].actions.empty() && frames[2].actions.size() == 1 && frames[2].actions[0].second == -0.5f); // held from tick 2
    CHECK(frames[5].actions.size() == 2 && frames[5].keys.size() == 1);   // tick 5: held + tap jump + Space
    CHECK(frames[6].actions.empty());                                       // released at tick 6
    // waited ticks 6..9: expect at 9+2 = 11 passes, "never" at 12 fails, quit at 13
    for (int i = 0; i < 4; ++i) { frames.push_back(p.Step()); }
    CHECK(p.Finished() && p.Failures().size() == 1 && p.Failures()[0].find("never") != std::string::npos);
    CHECK(!ParseTas("@1 jump\n", &error) && error.find("line 1") == 0);
    { auto crlf = ParseTas("@0 expect nolog \"a b\"\r\n@1 expect log \"c\"\r\n", &error); CHECK(crlf && crlf->commands.size() == 2 && crlf->commands[0].name == "a b"); } // (Windows line ends)
    { // real-time waits ("2s"): fail once that much time passed, however many ticks
        auto t = ParseTas("@0 wait log \"x\" 2s\n", &error);
        CHECK(t && t->commands[0].timeoutSeconds == 2.0);
        TasPlayer w(std::move(*t));
        for (int i = 0; i < 100; ++i) { w.Step(0.01 * i); } // 1 s
        CHECK(w.Failures().empty() && !w.Finished());
        w.Step(2.5);
        CHECK(w.Failures().size() == 1 && w.Finished());
    }
    CHECK(!ParseTas("@5 tap a\n@3 tap b\n", &error) && error.find("backwards") != std::string::npos);
    {   // clicks: canvas/CSS pixels, validated
        auto t = ParseTas("@10 click 320.5 180\n", &error);
        CHECK(t && t->commands.size() == 1 && t->commands[0].kind == TasCommand::Kind::Click);
        CHECK(t && t->commands[0].x == 320.5f && t->commands[0].y == 180.0f);
        CHECK(!ParseTas("@1 click 10\n", &error) && error.find("line 1") == 0);
        CHECK(!ParseTas("@1 click -3 0\n", &error) && error.find("line 1") == 0);
        auto drag = ParseTas("@1 mouse 10 20 down\n+1 mouse 30 20 move\n+1 mouse 30 20 up\n", &error); // drags
        CHECK(drag && drag->commands.size() == 3 && drag->commands[0].kind == TasCommand::Kind::Mouse && drag->commands[1].keyState == -1);
        if (drag) {
            TasPlayer pl(*drag);
            const auto f1 = pl.Step(), f2 = pl.Step();
            CHECK(f2.clicks.size() == 1 && f2.clicks[0].state == 1 && f2.clicks[0].at.x == 10.0f);
            (void)f1;
        }
        CHECK(!ParseTas("@1 mouse 1 2 sideways\n", &error));
    }
    std::printf("tas: parse + playback ok (%zu failure as expected)\n", p.Failures().size());
}

/// KHR_texture_transform (baked into the UVs) and KHR_lights_punctual (Model::lights, Node::light).
static void TestGltfExtensions() {
    const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const float uv[6] = {0, 0, 1, 0, 0, 1};
    std::vector<std::uint8_t> buf(60);
    std::memcpy(buf.data(), pos, 36), std::memcpy(buf.data() + 36, uv, 24);
    static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b64;
    for (std::size_t i = 0; i < buf.size(); i += 3) { // 60 bytes: no padding
        const std::uint32_t v = (std::uint32_t(buf[i]) << 16) | (std::uint32_t(buf[i + 1]) << 8) | buf[i + 2];
        b64 += kB64[(v >> 18) & 63], b64 += kB64[(v >> 12) & 63], b64 += kB64[(v >> 6) & 63], b64 += kB64[v & 63];
    }
    const std::string text = R"({"asset":{"version":"2.0"},"extensionsRequired":["KHR_texture_transform","KHR_lights_punctual"],
 "extensions":{"KHR_lights_punctual":{"lights":[{"type":"spot","color":[1,0.5,0],"intensity":20,"spot":{"outerConeAngle":0.5}}]}},
 "scene":0,"scenes":[{"nodes":[0,1]}],
 "nodes":[{"mesh":0},{"translation":[0,2,0],"extensions":{"KHR_lights_punctual":{"light":0}}}],
 "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"offset":[0.5,0],"rotation":1.5707963,"scale":[2,2]}}}}}],
 "textures":[{"source":0}],"images":[{"uri":"t.png"}],
 "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"material":0}]}],
 "buffers":[{"byteLength":60,"uri":"data:application/octet-stream;base64,)" + b64 + R"("}],
 "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24}],
 "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}]})";
    gltf::Model m;
    std::string error;
    const bool ok = gltf::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, [](std::string_view) { return std::optional<ByteBuffer>(ByteBuffer(4)); }, m, &error);
    CHECK(ok && error.empty());
    if (!ok) { std::printf("gltf extensions: %s\n", error.c_str()); return; }
    // uv' = T * R * S * uv, R counter-clockwise as the spec's sample shader (mat3(c, s, 0, -s, c, 0, 0, 0, 1)):
    // (1, 0) -> scale (2, 0) -> rotate 90 degrees (0, 2) -> offset (0.5, 2); (0, 1) -> (0, 2) -> (-2, 0) -> (-1.5, 0)
    const auto& t = m.meshes[0].primitives[0].uv0;
    CHECK(t.size() == 3 && std::fabs(t[0].x - 0.5f) < 1e-5f && std::fabs(t[0].y) < 1e-5f);
    CHECK(t.size() == 3 && std::fabs(t[1].x - 0.5f) < 1e-5f && std::fabs(t[1].y - 2.0f) < 1e-5f);
    CHECK(t.size() == 3 && std::fabs(t[2].x + 1.5f) < 1e-5f && std::fabs(t[2].y) < 1e-5f);
    CHECK(m.lights.size() == 1 && m.lights[0].type == gltf::Light::Type::Spot && m.lights[0].intensity == 20.0f && m.lights[0].outerCone == 0.5f);
    CHECK(m.nodes.size() == 2 && m.nodes[1].light == 0 && m.nodes[0].light == -1);
    { // EXT_texture_avif: the extension's image is preferred, the core source kept as the fallback; XMP is metadata only
        std::string av = text;
        av.replace(av.find(R"("textures":[{"source":0}],"images":[{"uri":"t.png"}])"), 52,
                   R"("textures":[{"source":0,"extensions":{"EXT_texture_avif":{"source":1}}}],"images":[{"uri":"t.png"},{"uri":"t.avif"}])");
        av.replace(av.find(R"("extensionsRequired":[)"), 22, R"("extensionsUsed":["KHR_xmp_json_ld"],"extensionsRequired":["EXT_texture_avif",)");
        gltf::Model ma;
        CHECK(gltf::Load({reinterpret_cast<const std::byte*>(av.data()), av.size()}, [](std::string_view) { return std::optional<ByteBuffer>(ByteBuffer(4)); }, ma, &error));
        CHECK(ma.textures.size() == 1 && ma.textures[0].image == 1 && ma.textures[0].fallbackImage == 0 && ma.warnings.empty());
    }
    { // KHR_materials_pbrSpecularGlossiness -> metallic-roughness: a dielectric stays one, a gold specular turns metal
        const gltf::SpecGlossToMetalRough d = gltf::ConvertSpecGloss({0.5f, 0.5f, 0.5f}, {0.04f, 0.04f, 0.04f}, 0.25f);
        CHECK(d.metallic < 0.01f && std::fabs(d.baseColor.x - 0.5f) < 0.02f && std::fabs(d.roughness - 0.75f) < 1e-6f);
        const gltf::SpecGlossToMetalRough g = gltf::ConvertSpecGloss({0, 0, 0}, {1.0f, 0.766f, 0.336f}, 1.0f);
        CHECK(g.metallic > 0.99f && std::fabs(g.baseColor.y - 0.766f) < 0.02f && g.roughness == 0.0f);
    }
    { // the PBR extensions' textures are read (pbr_textures.gltf: clearcoat + sheen maps, a spec-gloss texture)
        std::string pt;
        CHECK(ReadFileUtf8("tests/data/gltf/pbr_textures.gltf", pt));
        gltf::Model mp;
        CHECK(gltf::Load({reinterpret_cast<const std::byte*>(pt.data()), pt.size()}, {}, mp, &error) && mp.materials.size() == 2);
        if (mp.materials.size() == 2) {
            CHECK(mp.materials[0].extTextures.clearcoat.texture == 0 && mp.materials[0].extTextures.clearcoatRoughness.texture == 0 && mp.materials[0].extTextures.sheenColor.texture == 1);
            CHECK(mp.materials[1].specularGlossiness && mp.materials[1].specularGlossinessTexture.texture == 2 && mp.materials[1].baseColorTexture.texture == 3);
            CHECK(mp.warnings.empty());
        }
    }
    // KHR_materials_variants: a second material picked by variant "red".
    std::string var = text;
    var.replace(var.find(R"("material":0}]}])"), 16, R"("material":0,"extensions":{"KHR_materials_variants":{"mappings":[{"material":1,"variants":[0]}]}}}]}])");
    var.replace(var.find(R"("materials":[)"), 13, R"("materials":[{"name":"red"},)");
    var.replace(var.find(R"("scene":0)"), 9, R"("scene":0,"extensionsUsed":["KHR_materials_variants"])");
    var.replace(var.find(R"("extensions":{"KHR_lights_punctual")"), 14, R"("extensions":{"KHR_materials_variants":{"variants":[{"name":"red"}]},)");
    gltf::Model mv;
    CHECK(gltf::Load({reinterpret_cast<const std::byte*>(var.data()), var.size()}, [](std::string_view) { return std::optional<ByteBuffer>(ByteBuffer(4)); }, mv, &error));
    CHECK(mv.variants.size() == 1 && mv.variants[0] == "red" && mv.meshes[0].primitives[0].variants.size() == 1 && mv.meshes[0].primitives[0].variants[0].second == 1);
    // KHR_animation_pointer: the light's intensity and the material's roughness animated by one sampler whose keys
    // reuse the position floats (times = floats 2..3 = {0, 1}, values = floats 3..4 = {1, 0}): 0.5 at t = 0.5.
    {
        std::string an = text;
        an.replace(an.find(R"("scene":0)"), 9, R"("scene":0,"animations":[{"samplers":[{"input":2,"output":3}],"channels":[{"sampler":0,"target":{"path":"pointer","extensions":{"KHR_animation_pointer":{"pointer":"/extensions/KHR_lights_punctual/lights/0/intensity"}}}},{"sampler":0,"target":{"path":"pointer","extensions":{"KHR_animation_pointer":{"pointer":"/materials/0/pbrMetallicRoughness/roughnessFactor"}}}}]}])");
        const std::string last = R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}]})";
        an.replace(an.find(last), last.size(), R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":0,"byteOffset":8,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},{"bufferView":0,"byteOffset":12,"componentType":5126,"count":2,"type":"SCALAR"}]})");
        gltf::Model ma;
        CHECK(gltf::Load({reinterpret_cast<const std::byte*>(an.data()), an.size()}, [](std::string_view) { return std::optional<ByteBuffer>(ByteBuffer(4)); }, ma, &error));
        CHECK(ma.animations.size() == 1 && ma.animations[0].channels.size() == 2);
        if (ma.animations.size() == 1) {
            gltf::Animate(ma, ma.animations[0], 0.5f, false);
            CHECK(std::fabs(ma.lights[0].intensity - 0.5f) < 1e-5f && std::fabs(ma.materials[0].roughness - 0.5f) < 1e-5f);
        }
    }
    // Line strips become line lists (mode 3: 3 points -> 2 segments).
    {
        std::string ln = text;
        ln.replace(ln.find(R"("material":0})"), 13, R"("material":0,"mode":3})");
        gltf::Model ml;
        CHECK(gltf::Load({reinterpret_cast<const std::byte*>(ln.data()), ln.size()}, [](std::string_view) { return std::optional<ByteBuffer>(ByteBuffer(4)); }, ml, &error));
        CHECK(!ml.meshes.empty() && ml.meshes[0].primitives.size() == 1 && ml.meshes[0].primitives[0].topology == gltf::Primitive::Topology::Lines &&
              ml.meshes[0].primitives[0].indices == std::vector<std::uint32_t>({0, 1, 1, 2}));
    }
    std::printf("gltf extensions: texture transform baked, %zu light\n", m.lights.size());
}

/// EXT_meshopt_compression: positions (ATTRIBUTES) and indices (TRIANGLES) encoded here, decoded by the loader; the
/// fallback buffer has no data at all (as gltfpack writes it), so any read of it would fail the load.
static void TestMeshFormats() {
    auto span = [](const std::string& t) { return std::span<const std::byte>(reinterpret_cast<const std::byte*>(t.data()), t.size()); };
    std::string error;
    { // OBJ + MTL: a quad (fanned) and a triangle in two materials, shared corners welded per (v, vt, vn)
        const std::string obj = "# test\nmtllib m.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\n"
                                "o quad\nusemtl red\nf 1/1/1 2/2/1 3/3/1 4/4/1\ng tri\nusemtl glass\nf -4/-4/-1 -3/-3/-1 -1/-1/-1\nusemtl red\nf 1 2 3\n";
        const std::string mtl = "newmtl red\nKd 1 0 0\nNs 0\nmap_Kd -s 1 1 1 tex/red.png\nnewmtl glass\nKd 0.5 0.5 0.5\nd 0.25\nPm 1\n";
        gltf::Model m;
        const bool ok = meshfmt::Load(span(obj), "a.OBJ", [&](std::string_view rel) -> std::optional<ByteBuffer> {
            if (rel == "m.mtl") { return ByteBuffer(reinterpret_cast<const std::byte*>(mtl.data()), reinterpret_cast<const std::byte*>(mtl.data()) + mtl.size()); }
            if (rel == "tex/red.png") { return ByteBuffer(8); }
            return std::nullopt;
        }, m, &error);
        CHECK(ok && m.meshes.size() == 1 && m.roots.size() == 1 && m.materials.size() == 2);
        if (!ok) { std::printf("obj: %s\n", error.c_str()); return; }
        const auto& prims = m.meshes[0].primitives; // (the material-less primitive has no faces: dropped)
        CHECK(prims.size() == 2 && prims[0].material == 0 && prims[1].material == 1);
        CHECK(prims[0].indices.size() == 9 && prims[0].positions.size() == 7); // 4 quad corners + 3 without uv / normal
        CHECK(prims[0].uv0.size() == 7 && std::fabs(prims[0].uv0[2].y) < 1e-6f && std::fabs(prims[0].uv0[0].y - 1.0f) < 1e-6f); // v flipped
        CHECK(prims[1].indices.size() == 3 && prims[1].positions[2].y == 1.0f && prims[1].positions[2].x == 0.0f);
        CHECK(m.materials[0].baseColor.x == 1.0f && m.materials[0].roughness == 1.0f && m.materials[0].metallic == 0.0f && m.materials[0].baseColorTexture.texture == 0);
        CHECK(m.images.size() == 1 && m.images[0].uri == "tex/red.png" && m.images[0].bytes.size() == 8);
        CHECK(m.materials[1].alphaMode == gltf::Material::Alpha::Blend && m.materials[1].baseColor.w == 0.25f && m.materials[1].metallic == 1.0f);
        CHECK(m.warnings.empty());
        gltf::Model bad;
        CHECK(!meshfmt::Load(span("v 0 0 0\nf 1 2 3\n"), "b.obj", {}, bad, &error) && error.find("out of range") != std::string::npos);
    }
    { // STL: ASCII, and binary whose header starts with "solid" (decided by the size)
        const std::string ascii = "solid t\n facet normal 0 0 0\n  outer loop\n   vertex 0 0 0\n   vertex 2 0 0\n   vertex 0 2 0\n  endloop\n endfacet\nendsolid t\n";
        gltf::Model a;
        CHECK(meshfmt::Load(span(ascii), "t.stl", {}, a, &error) && a.meshes[0].primitives[0].indices.size() == 3);
        CHECK(a.meshes[0].primitives[0].normals[0].z == 1.0f && a.meshes[0].primitives[0].bounds.max.x == 2.0f);
        std::string bin(84 + 2 * 50, '\0');
        bin.replace(0, 5, "solid");
        bin[80] = 2;
        for (int f = 0; f < 2; ++f) {
            const float v[12] = {0, 0, 1, 0, 0, float(f), 1, 0, float(f), 0, 1, float(f)};
            std::memcpy(bin.data() + 84 + f * 50, v, sizeof v);
        }
        gltf::Model b;
        CHECK(meshfmt::Load(span(bin), "t.stl", {}, b, &error) && b.meshes[0].primitives[0].indices.size() == 6 && b.meshes[0].primitives[0].positions[5].z == 1.0f);
    }
    { // PLY: binary little endian with colours and a quad, then big endian ASCII-free header variants, then a point cloud
        std::string ply = "ply\r\nformat binary_little_endian 1.0\ncomment x\nelement vertex 4\nproperty float x\nproperty float y\nproperty float z\n"
                          "property uchar red\nproperty uchar green\nproperty uchar blue\nelement face 1\nproperty list uchar uint vertex_indices\n"
                          "property int flags\nend_header\n";
        for (int i = 0; i < 4; ++i) {
            const float p[3] = {float(i & 1), float(i >> 1), 0};
            ply.append(reinterpret_cast<const char*>(p), 12);
            ply += char(i == 0 ? 255 : 0), ply += char(0), ply += char(51);
        }
        ply += char(4);
        for (std::uint32_t i : {0u, 1u, 3u, 2u}) { ply.append(reinterpret_cast<const char*>(&i), 4); }
        ply.append(4, '\0');
        gltf::Model m;
        CHECK(meshfmt::Load(span(ply), "c.ply", {}, m, &error));
        const auto& p = m.meshes.empty() ? gltf::Primitive{} : m.meshes[0].primitives[0];
        CHECK(p.positions.size() == 4 && p.indices.size() == 6 && p.colors.size() == 4 && p.colors[0].x == 1.0f && std::fabs(p.colors[1].z - 0.2f) < 1e-6f);
        const std::string cloud = "ply\nformat ascii 1.0\nelement vertex 2\nproperty double x\nproperty double y\nproperty double z\nend_header\n1 2 3\n-1 -2 -3\n";
        gltf::Model c;
        CHECK(meshfmt::Load(span(cloud), "p.ply", {}, c, &error) && c.meshes[0].primitives[0].topology == gltf::Primitive::Topology::Points);
        gltf::Model t;
        CHECK(!meshfmt::Load(span(ply.substr(0, ply.size() - 6)), "c.ply", {}, t, &error)); // truncated body
    }
}

static void TestUsd() {
    std::string text;
    CHECK(ReadFileUtf8("tests/data/meshes/scene.usda", text)); // (the tests run from the repository root)
    if (text.empty()) { return; }
    const ByteBuffer albedo(16, std::byte{7});
    auto check = [&](const gltf::Model& m, const char* what) {
        CHECK(m.meshes.size() == 2 && m.materials.size() == 2 && m.textures.size() == 1);
        if (m.meshes.size() != 2 || m.materials.size() != 2) { std::printf("usd (%s): %zu meshes, %zu materials\n", what, m.meshes.size(), m.materials.size()); return; }
        const gltf::Mesh& box = m.meshes[0];
        CHECK(box.primitives.size() == 2 && box.primitives[0].material == 0 && box.primitives[1].material == 1);
        CHECK(box.primitives[0].indices.size() == 30 && box.primitives[1].indices.size() == 6);
        CHECK(box.primitives[0].positions.size() == 20 && box.primitives[0].normals.size() == 20 && box.primitives[0].uv0.size() == 20); // 5 faces x 4 corners
        CHECK(std::fabs(box.primitives[1].normals[0].z - 1.0f) < 1e-6f && box.primitives[1].uv0[0].y == 1.0f); // the top face; t flipped
        CHECK(m.materials[0].baseColorTexture.texture == 0 && m.materials[0].roughness == 0.75f && m.images[0].bytes.size() == 16);
        CHECK(m.materials[1].metallic == 1.0f && std::fabs(m.materials[1].baseColor.y - 0.766f) < 1e-6f);
        const gltf::Primitive& flag = m.meshes[1].primitives[0];
        CHECK(flag.indices.size() == 3 && flag.indices[1] == 2 && flag.colors.size() == 3 && flag.colors[0].x == 1.0f); // left-handed: wound back
        // stage (Z up -> Y up) * World (T(0,0,1) Rz(90) S(2)) * Flag (T(0,0,2), the first time sample): flag origin at z = 1 + 2 * 2 = 5 -> y = 5
        const int flagNode = int(std::find_if(m.nodes.begin(), m.nodes.end(), [](const gltf::Node& n) { return n.name == "Flag"; }) - m.nodes.begin());
        CHECK(flagNode < int(m.nodes.size()));
        if (flagNode < int(m.nodes.size())) {
            const Vec3 o = m.nodes[std::size_t(flagNode)].world.Translation();
            CHECK(std::fabs(o.x) < 1e-5f && std::fabs(o.y - 5.0f) < 1e-5f && std::fabs(o.z) < 1e-5f);
            const Vec3 x = m.nodes[std::size_t(flagNode)].world.TransformPoint({1, 0, 0}) - o; // +X turned to +Y by Rz(90), scaled 2; Y stays Y... in Z-up terms
            CHECK(std::fabs(x.x) < 1e-5f && std::fabs(x.y) < 1e-5f && std::fabs(x.z + 2.0f) < 1e-5f); // Z-up +Y -> Y-up -Z
        }
        CHECK(std::none_of(m.nodes.begin(), m.nodes.end(), [](const gltf::Node& n) { return n.name == "Hidden"; }));
        // the flag's translate.timeSamples (0 -> 24 frames: z 2 -> 3) became a one-second clip
        CHECK(m.animations.size() == 1 && m.animations[0].channels.size() == 3 && std::fabs(m.animations[0].duration - 1.0f) < 1e-5f);
        if (!m.animations.empty() && flagNode < int(m.nodes.size())) {
            gltf::Model posed = m;
            gltf::Animate(posed, posed.animations[0], 1.0f, false);
            gltf::UpdateWorld(posed);
            CHECK(std::fabs(posed.nodes[std::size_t(flagNode)].world.Translation().y - 7.0f) < 1e-4f); // 1 + 2 x 3
        }
    };
    std::string error;
    gltf::Model a;
    const bool ok = usd::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, "scene.usda", [&](std::string_view rel) -> std::optional<ByteBuffer> {
        return rel == "textures/albedo.png" ? std::optional<ByteBuffer>(albedo) : std::nullopt;
    }, a, &error);
    CHECK(ok);
    if (!ok) { std::printf("usd: %s\n", error.c_str()); return; }
    check(a, "usda");
    // The same stage in a USDZ (stored zip: the layer first, then its texture in a subfolder).
    std::string zip, central;
    auto put16 = [](std::string& s, std::uint32_t v) { s += char(v & 0xff), s += char(v >> 8 & 0xff); };
    auto put32 = [&](std::string& s, std::uint32_t v) { put16(s, v & 0xffff), put16(s, v >> 16); };
    auto add = [&](const std::string& name, const std::string& data) {
        const auto offset = std::uint32_t(zip.size());
        put32(zip, 0x04034b50), put16(zip, 20), put16(zip, 0), put16(zip, 0), put32(zip, 0), put32(zip, 0), put32(zip, std::uint32_t(data.size())), put32(zip, std::uint32_t(data.size()));
        put16(zip, std::uint16_t(name.size())), put16(zip, 0), zip += name, zip += data;
        put32(central, 0x02014b50), put16(central, 20), put16(central, 20), put16(central, 0), put16(central, 0), put32(central, 0), put32(central, 0);
        put32(central, std::uint32_t(data.size())), put32(central, std::uint32_t(data.size())), put16(central, std::uint16_t(name.size()));
        put16(central, 0), put16(central, 0), put16(central, 0), put16(central, 0), put32(central, 0), put32(central, offset), central += name;
    };
    add("scene.usda", text);
    add("textures/albedo.png", std::string(16, char(7)));
    const auto cdAt = std::uint32_t(zip.size());
    zip += central;
    put32(zip, 0x06054b50), put16(zip, 0), put16(zip, 0), put16(zip, 2), put16(zip, 2), put32(zip, std::uint32_t(central.size())), put32(zip, cdAt), put16(zip, 0);
    gltf::Model z;
    CHECK(usd::Load({reinterpret_cast<const std::byte*>(zip.data()), zip.size()}, "scene.usdz", {}, z, &error));
    check(z, "usdz");
    // The same stage as a binary crate file (made from scene.usda by OpenUSD's own writer).
    std::string crate;
    CHECK(ReadFileUtf8("tests/data/meshes/scene.usdc", crate));
    gltf::Model c;
    const bool crateOk = usd::Load(std::as_bytes(std::span(crate)), "scene.usdc", [&](std::string_view rel) -> std::optional<ByteBuffer> {
        return rel == "textures/albedo.png" ? std::optional<ByteBuffer>(albedo) : std::nullopt;
    }, c, &error);
    CHECK(crateOk);
    if (crateOk) { check(c, "usdc"); } else { std::printf("usdc: %s\n", error.c_str()); }
    gltf::Model bad;
    CHECK(!usd::Load({reinterpret_cast<const std::byte*>("PXR-USDC\0\0"), 10}, "a.usd", {}, bad, &error) && error.find("USDC") != std::string::npos);
    { // a bigger crate (compressed int and float arrays, a quaternion op) reads exactly like its text twin
        std::string ta, tc;
        CHECK(ReadFileUtf8("tests/data/meshes/torus.usda", ta) && ReadFileUtf8("tests/data/meshes/torus.usdc", tc));
        gltf::Model a2, c2;
        CHECK(usd::Load(std::as_bytes(std::span(ta)), "torus.usda", {}, a2, &error) && usd::Load(std::as_bytes(std::span(tc)), "torus.usdc", {}, c2, &error));
        const bool same = a2.meshes.size() == 1 && c2.meshes.size() == 1 && a2.meshes[0].primitives[0].positions.size() == c2.meshes[0].primitives[0].positions.size() &&
                          a2.meshes[0].primitives[0].indices == c2.meshes[0].primitives[0].indices && a2.meshes[0].primitives[0].indices.size() == 24 * 12 * 6;
        CHECK(same);
        if (same) {
            float worst = 0.0f;
            for (std::size_t i = 0; i < a2.meshes[0].primitives[0].positions.size(); ++i) { worst = std::max(worst, (a2.meshes[0].primitives[0].positions[i] - c2.meshes[0].primitives[0].positions[i]).Length()); }
            CHECK(worst < 1e-5f && a2.nodes.size() == c2.nodes.size());
            const Mat4 wa = a2.nodes.back().world, wc = c2.nodes.back().world;
            for (int k = 0; k < 16; ++k) { CHECK(std::fabs((&wa.m[0][0])[k] - (&wc.m[0][0])[k]) < 1e-5f); }
            CHECK(std::fabs(wc.Translation().y - 1.0f) < 1e-5f && std::fabs(wc.TransformDirection({1, 0, 0}).z + 1.0f) < 1e-4f); // orient: 90 degrees about +Y
        }
    }
    { // implicit shapes, a light and a camera
        std::string g;
        CHECK(ReadFileUtf8("tests/data/meshes/gprims.usda", g));
        gltf::Model gm;
        CHECK(usd::Load(std::as_bytes(std::span(g)), "gprims.usda", {}, gm, &error) && gm.meshes.size() == 4 && gm.lights.size() == 1 && gm.cameras.size() == 1);
        if (gm.meshes.size() == 4) {
            CHECK(std::fabs(gm.meshes[0].primitives[0].bounds.max.x - 0.5f) < 1e-5f && gm.meshes[0].primitives[0].colors.size() == gm.meshes[0].primitives[0].positions.size());
            CHECK(std::fabs(gm.meshes[2].primitives[0].bounds.max.y - 1.0f) < 1e-5f && std::fabs(gm.meshes[2].primitives[0].bounds.max.x - 0.25f) < 1e-3f); // Y axis
            CHECK(std::fabs(gm.meshes[3].primitives[0].bounds.max.z - 0.75f) < 1e-4f); // capsule along Z: height + 2 radius
        }
        if (gm.lights.size() == 1 && gm.cameras.size() == 1) {
            CHECK(gm.lights[0].type == gltf::Light::Type::Spot && std::fabs(gm.lights[0].outerCone - 0.5235988f) < 1e-5f);
            CHECK(std::fabs(gm.cameras[0].yfov - 2.0f * std::atan(24.0f / 70.0f)) < 1e-5f && gm.cameras[0].zfar == 500.0f);
        }
    }
    // Composition: references (external with defaultPrim / explicit path, internal), a sublayer, variant selections;
    // the expected result is what OpenUSD itself composes (comments in tests/data/usd_compose).
    for (const char* ext : {"usda", "usdc"}) {
        std::string room;
        CHECK(ReadFileUtf8(std::string("tests/data/usd_compose/room.") + ext, room));
        gltf::Model r;
        const bool ok = usd::Load(std::as_bytes(std::span(room)), std::string("room.") + ext, [](std::string_view rel) -> std::optional<ByteBuffer> {
            std::string raw;
            if (!ReadFileUtf8("tests/data/usd_compose/" + std::string(rel), raw)) { return std::nullopt; }
            return ByteBuffer(reinterpret_cast<const std::byte*>(raw.data()), reinterpret_cast<const std::byte*>(raw.data()) + raw.size());
        }, r, &error);
        CHECK(ok);
        if (!ok) { std::printf("usd compose (%s): %s\n", ext, error.c_str()); continue; }
        struct Seen { std::string parent; Vec3 at; Vec4 colour; };
        std::vector<Seen> seen;
        for (const gltf::Node& n : r.nodes) {
            if (n.mesh < 0) { continue; }
            const gltf::Primitive& pr = r.meshes[std::size_t(n.mesh)].primitives[0];
            seen.push_back({n.parent >= 0 ? r.nodes[std::size_t(n.parent)].name : "", n.world.Translation(), pr.colors.empty() ? Vec4{} : pr.colors[0]});
        }
        auto find = [&](const char* parent, Vec3 at) { return std::find_if(seen.begin(), seen.end(), [&](const Seen& x) { return x.parent == parent && (x.at - at).Length() < 1e-4f; }); };
        const auto a = find("ChairA", {-2, 0, 0}), b = find("ChairB", {2, 0, 0}), knob = find("ChairB", {2, 1, 0}), c = find("ChairC", {0, 0, 3});
        CHECK(seen.size() == 4 && a != seen.end() && b != seen.end() && knob != seen.end() && c != seen.end());
        if (a != seen.end() && b != seen.end() && c != seen.end()) { CHECK(a->colour.x == 1.0f && b->colour.z == 1.0f && b->colour.x == 0.0f && c->colour.x == 1.0f); }
        CHECK(r.lights.size() == 1 && std::any_of(r.nodes.begin(), r.nodes.end(), [](const gltf::Node& n) { return n.name == "Sun" && n.light == 0; }));
        if (seen.size() != 4) { std::printf("  compose %s:\n", ext); for (const Seen& x : seen) { std::printf("  %s (%.1f %.1f %.1f) colour %.1f %.1f %.1f\n", x.parent.c_str(), x.colour.x, x.colour.y, x.colour.z, x.at.x, x.at.y, x.at.z); } for (auto& w : r.warnings) { std::printf("  w %s\n", w.c_str()); } }
    }
    // UsdSkel: a two-joint arm; OpenUSD skins point 5 (0.5, 2, 0) to (-1, 1.5, 0) at frame 24 (the arm turned 90 degrees).
    for (const char* ext : {"usda", "usdc"}) {
        std::string sk;
        CHECK(ReadFileUtf8(std::string("tests/data/meshes/skel.") + ext, sk));
        gltf::Model m;
        const bool ok = usd::Load(std::as_bytes(std::span(sk)), std::string("skel.") + ext, {}, m, &error);
        CHECK(ok && m.skins.size() == 1 && m.skins[0].joints.size() == 2 && m.animations.size() == 1);
        if (!ok || m.skins.size() != 1 || m.animations.empty()) { std::printf("usd skel (%s): %s\n", ext, error.c_str()); continue; }
        gltf::Animate(m, m.animations[0], 1.0f, false);
        gltf::UpdateWorld(m);
        int meshNode = -1;
        for (std::size_t i = 0; i < m.nodes.size(); ++i) { if (m.nodes[i].skin == 0) { meshNode = int(i); } }
        CHECK(meshNode >= 0);
        if (meshNode < 0) { continue; }
        const gltf::Node& mn = m.nodes[std::size_t(meshNode)];
        std::vector<Mat4> mats;
        gltf::SkinMatrices(m, 0, mn.world, mats);
        const gltf::Primitive& pr = m.meshes[std::size_t(mn.mesh)].primitives[0];
        bool found = false;
        for (std::size_t v = 0; v < pr.positions.size(); ++v) {
            if ((pr.positions[v] - Vec3{0.5f, 2, 0}).Length() > 1e-5f) { continue; }
            Vec3 skinned{};
            for (int k = 0; k < 4; ++k) { skinned += mats[pr.joints[v][std::size_t(k)]].TransformPoint(pr.positions[v]) * (&pr.weights[v].x)[k]; }
            const Vec3 world = mn.world.TransformPoint(skinned);
            CHECK((world - Vec3{-1, 1.5f, 0}).Length() < 1e-4f);
            if ((world - Vec3{-1, 1.5f, 0}).Length() >= 1e-4f) { std::printf("usd skel (%s): point at %.3f %.3f %.3f\n", ext, world.x, world.y, world.z); }
            found = true;
        }
        CHECK(found);
    }
    // Inherits + specializes, a point instancer (two prototypes, one nested), a blend shape animated by SkelAnimation.
    for (const char* ext : {"usda", "usdc"}) {
        std::string src;
        CHECK(ReadFileUtf8(std::string("tests/data/meshes/arcs.") + ext, src));
        gltf::Model m;
        const bool ok = usd::Load(std::as_bytes(std::span(src)), std::string("arcs.") + ext, {}, m, &error);
        CHECK(ok);
        if (!ok) { std::printf("usd arcs (%s): %s\n", ext, error.c_str()); continue; }
        auto node = [&](const char* name) { return std::find_if(m.nodes.begin(), m.nodes.end(), [&](const gltf::Node& n) { return n.name == name && (n.mesh >= 0 || !n.instances.empty()); }); };
        const auto bulb = node("Bulb"), block = node("Block");
        CHECK(bulb != m.nodes.end() && block != m.nodes.end());
        if (bulb != m.nodes.end()) {
            CHECK(std::fabs(bulb->world.Translation().y - 3.0f) < 1e-5f && m.meshes[std::size_t(bulb->mesh)].primitives[0].colors.at(0).y == 1.0f);
        }
        // instancer: Box at x = -2 and 2; the tree once at (0, 0, 5) scaled 2, its crown 1 above the trunk -> (0, 2, 5)
        int boxes = 0, crowns = 0;
        for (const gltf::Node& n : m.nodes) {
            if (n.instances.empty()) { continue; }
            if (n.name == "Box") { boxes += int(n.instances.size()); CHECK(std::fabs(std::fabs(n.instances[0].Translation().x) - 2.0f) < 1e-5f); }
            if (n.name == "Crown") { ++crowns; CHECK((n.instances[0].Translation() - Vec3{0, 2, 5}).Length() < 1e-4f); }
        }
        CHECK(boxes == 2 && crowns == 1);
        // the blend shape: weight 0 -> 1 over a second; point 3 rises by 1
        const auto quad = node("Quad");
        CHECK(quad != m.nodes.end() && !m.animations.empty());
        if (quad != m.nodes.end() && !m.animations.empty()) {
            const gltf::Mesh& qm = m.meshes[std::size_t(quad->mesh)];
            CHECK(qm.targetNames.size() == 1 && qm.primitives[0].targets.size() == 1);
            gltf::Animate(m, m.animations[0], 1.0f, false);
            CHECK(quad->weights.size() == 1 && std::fabs(quad->weights[0] - 1.0f) < 1e-5f);
            float lift = 0.0f;
            for (const Vec3& d : qm.primitives[0].targets[0].positions) { lift = std::max(lift, d.y); }
            CHECK(lift == 1.0f);
        }
    }
    for (std::size_t cut = 0; cut < crate.size(); cut += 37) { // truncated crates fail cleanly
        gltf::Model t;
        (void)usd::Load({reinterpret_cast<const std::byte*>(crate.data()), cut}, "a.usdc", {}, t, &error);
    }
    std::string broken = text.substr(0, text.size() / 2);
    CHECK(!usd::Load({reinterpret_cast<const std::byte*>(broken.data()), broken.size()}, "a.usda", {}, bad, &error));
}

static void TestShapes() {
    // Every shape: indices in range, faces wound to agree with the vertex normals, outward normals (convex shapes),
    // bounds as asked, unit-length normals.
    auto check = [](const char* name, const MeshData& m, Vec3 halfExtent, bool convex) {
        bool ok = !m.indices.empty() && m.indices.size() % 3 == 0, wound = true, outward = true, unit = true;
        for (std::uint32_t i : m.indices) { ok &= i < m.vertices.size(); }
        if (!ok) { std::printf("shape %s: bad indices\n", name); CHECK(false); return; }
        int against = 0;
        for (std::size_t i = 0; i < m.indices.size(); i += 3) {
            const Vertex3D &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
            const Vec3 f = Cross(b.position - a.position, c.position - a.position);
            if (f.LengthSquared() < 1e-14f) { continue; } // (degenerate pole / seam triangles)
            if (Dot(f, a.normal + b.normal + c.normal) <= 0) { ++against; }
        }
        wound = against == 0;
        for (const Vertex3D& v : m.vertices) {
            unit &= std::fabs(v.normal.Length() - 1.0f) < 1e-3f;
            if (convex) { outward &= Dot(v.normal, v.position) > -1e-4f; }
        }
        const bool bounds = std::fabs(m.bounds.max.x - halfExtent.x) < 1e-3f && std::fabs(m.bounds.max.y - halfExtent.y) < 1e-3f && std::fabs(m.bounds.max.z - halfExtent.z) < 1e-3f &&
                            std::fabs(m.bounds.min.x + halfExtent.x) < 1e-3f;
        if (!(wound && outward && unit && bounds)) {
            std::printf("shape %s: wound %d (%d against), outward %d, unit %d, bounds %d (max %.3f %.3f %.3f)\n", name, wound, against, outward, unit, bounds, m.bounds.max.x, m.bounds.max.y, m.bounds.max.z);
        }
        CHECK(wound && outward && unit && bounds);
    };
    check("plane", shapes::Plane({2, 4}, 3, 5), {1, 0, 2}, false);
    check("box", shapes::Box({2, 4, 6}, 3), {1, 2, 3}, true);
    check("rounded box", shapes::RoundedBox({2, 4, 6}, 0.5f, 4), {1, 2, 3}, true);
    check("rounded box (r = half)", shapes::RoundedBox({1, 1, 1}, 0.5f, 6), {0.5f, 0.5f, 0.5f}, true);
    check("uv sphere", shapes::UvSphere(1, 16, 8), {1, 1, 1}, true);
    check("ico sphere", shapes::IcoSphere(1, 3), {1, 1, 1}, false); // (icosahedron vertices: x max is not exactly 1)
    check("cube sphere", shapes::CubeSphere(1, 8), {1, 1, 1}, true);
    check("cylinder", shapes::Cylinder({.radiusTop = 0.5f, .radiusBottom = 1, .height = 2, .segments = 16, .heightSegments = 3}), {1, 1, 1}, true);
    check("cone", shapes::Cone(1, 2, 16), {1, 1, 1}, true);
    check("capsule", shapes::Capsule({.radius = 0.5f, .height = 3}), {0.5f, 1.5f, 0.5f}, true);
    check("torus", shapes::Torus({.radius = 1, .tube = 0.25f}), {1.25f, 0.25f, 1.25f}, false);
    check("disc", shapes::Disc(1, 16), {1, 0, 1}, false);
    check("ring", shapes::Disc(1, 16, 0.5f), {1, 0, 1}, false);
    const Vec2 lshape[] = {{0, 0}, {2, 0}, {2, -1}, {1, -1}, {1, -2}, {0, -2}}; // an L (concave), clockwise from above
    const MeshData l = shapes::Extrude(lshape, 1);
    CHECK(l.indices.size() == 6 * 6 + 2 * 4 * 3 && l.bounds.max.y == 1.0f);
    check("extrude", shapes::Transformed(l, Mat4::Translation({-1, -0.5f, 1})), {1, 0.5f, 1}, false);
    const float heights[] = {0, 1, 0, 1, 2, 1, 0, 1, 0};
    check("heightfield", shapes::Heightfield(heights, 3, {2, 2}), {1, 2, 1}, false);
    const MeshData inside = shapes::Inverted(shapes::Box({2, 2, 2}));
    CHECK(Dot(inside.vertices[0].normal, inside.vertices[0].position) < 0);
    const MeshData mirrored = shapes::Transformed(shapes::Box({2, 2, 2}), Mat4::Scale({-1, 1, 1}));
    check("mirrored box", mirrored, {1, 1, 1}, true);
    const MeshData merged = shapes::Merge({{shapes::Box({1, 1, 1}), Mat4::Translation({-2, 0, 0})}, {shapes::UvSphere(0.5f, 8, 4), Mat4::Translation({2, 0, 0})}});
    CHECK(merged.vertices.size() == 24 + 9 * 5 && std::fabs(merged.bounds.max.x - 2.5f) < 1e-4f && std::fabs(merged.bounds.min.x + 2.5f) < 1e-4f);
}

static void TestEnvironment() {
    // Direction <-> equirect uv round trip; the picture's middle faces -Z, the top row is up.
    for (const Vec3 d : {Vec3{0, 0, -1}, Vec3{1, 0, 0}, Vec3{0.3f, 0.8f, 0.52f}, Vec3{-0.6f, -0.5f, 0.62f}}) {
        const Vec3 n = d.Normalized(), back = EquirectDirection(EquirectUv(n));
        CHECK((back - n).Length() < 1e-4f);
    }
    CHECK(std::fabs(EquirectUv({0, 0, -1}).x - 0.5f) < 1e-6f && EquirectUv({0, 1, 0}).y < 1e-6f);
    // A uniform sky of radiance 2: irradiance / pi = 2 everywhere; every reflection level stays 2.
    std::vector<float> flat(64 * 32 * 4);
    for (std::size_t i = 0; i < flat.size(); ++i) { flat[i] = i % 4 == 3 ? 1.0f : 2.0f; }
    const EnvironmentBake b = BakeEnvironment(flat, 64, 32);
    CHECK(b.levels == 6 && b.atlasWidth == 256 && b.atlasHeight == 252 && b.atlas.size() == std::size_t(256 * 252 * 4));
    bool levelsFlat = true;
    for (int y = 0; y < b.atlasHeight; ++y) { // (only the texels inside each level: x < width of that level)
        int top = 0, level = 0;
        while (level < b.levels && y >= top + (256 >> level) / 2) { top += (256 >> level) / 2, ++level; }
        for (int x = 0; x < (256 >> level); ++x) { levelsFlat &= std::fabs(b.atlas[std::size_t((y * 256 + x) * 4)] - 2.0f) < 1e-3f; }
    }
    CHECK(levelsFlat);
    const auto sh = ProjectIrradiance(b);
    for (const Vec3 n : {Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{1, 0, 0}, Vec3{0, 0, 1}}) { CHECK(std::fabs(EvaluateSh(sh, n).x - 2.0f) < 0.03f); }
    // Bright above, dark below: the irradiance up is far higher than down; turning the sky leaves up / down alone.
    const std::vector<float> grad = GradientSky(Color{1, 1, 1, 1}, Color{0.5f, 0.5f, 0.5f, 1}, Color{0, 0, 0, 1}, 64);
    const EnvironmentBake g = BakeEnvironment(grad, 64, 32);
    const auto gs = ProjectIrradiance(g), turned = ProjectIrradiance(g, 1.0f);
    CHECK(EvaluateSh(gs, {0, 1, 0}).x > 4.0f * EvaluateSh(gs, {0, -1, 0}).x);
    CHECK(std::fabs(EvaluateSh(gs, {0, 1, 0}).x - EvaluateSh(turned, {0, 1, 0}).x) < 1e-3f);
    // Cubemap: each face's colour ends up in its direction.
    std::array<std::vector<float>, 6> faces;
    for (int f = 0; f < 6; ++f) { faces[std::size_t(f)].assign(8 * 8 * 4, float(f + 1)); }
    const std::vector<float> eq = EquirectFromCubemap({faces[0], faces[1], faces[2], faces[3], faces[4], faces[5]}, 8, 64);
    auto at = [&](Vec3 d) { const Vec2 uv = EquirectUv(d.Normalized()); return eq[std::size_t((std::min(int(uv.y * 32), 31) * 64 + std::min(int(uv.x * 64), 63)) * 4)]; };
    CHECK(at({1, 0, 0}) == 1.0f && at({-1, 0, 0}) == 2.0f && at({0, 1, 0}) == 3.0f && at({0, -1, 0}) == 4.0f && at({0, 0, 1}) == 5.0f && at({0, 0, -1}) == 6.0f);
}

static void TestFbx() {
    auto load = [](const char* path, gltf::Model& m) {
        std::string raw, error;
        CHECK(ReadFileUtf8(path, raw));
        const bool ok = meshfmt::Load(std::as_bytes(std::span(raw)), path, {}, m, &error);
        if (!ok) { std::printf("fbx %s: %s\n", path, error.c_str()); }
        return ok;
    };
    gltf::Model cube, anim, skinned;
    CHECK(load("tests/data/fbx/maya_cube_7500_ascii.fbx", cube));
    std::size_t triangles = 0;
    for (const gltf::Mesh& mesh : cube.meshes) { for (const gltf::Primitive& p : mesh.primitives) { triangles += p.indices.size() / 3; } }
    CHECK(triangles == 12 && cube.materials.size() == 1 && cube.roots.size() == 1);
    const Aabb b = gltf::SceneBounds(cube);
    CHECK(std::fabs((b.max.x - b.min.x) - 0.01f) < 1e-5f && std::fabs((b.max.y - b.min.y) - 0.01f) < 1e-5f); // Maya's 1-unit cube: 1 cm, in metres
    CHECK(load("tests/data/fbx/max2009_cube_anim_6100_ascii.fbx", anim));
    CHECK(anim.animations.size() == 1 && !anim.animations[0].channels.empty() && anim.animations[0].duration > 0.0f);
    CHECK(load("tests/data/fbx/blender_293_half_skinned_7400_binary.fbx", skinned));
    CHECK(skinned.skins.size() == 1 && !skinned.skins[0].joints.empty());
    bool weightsOk = !skinned.meshes.empty() && !skinned.meshes[0].primitives.empty() && !skinned.meshes[0].primitives[0].weights.empty();
    if (weightsOk) { for (const Vec4& w : skinned.meshes[0].primitives[0].weights) { weightsOk &= std::fabs(w.x + w.y + w.z + w.w - 1.0f) < 1e-4f; } }
    CHECK(weightsOk);
    gltf::Model shape; // a blend shape whose weight is animated (Blender 4.4)
    CHECK(load("tests/data/fbx/blender440_shape_weight_anim_7400_binary.fbx", shape));
    bool weightsAnimated = false;
    for (const gltf::Animation& a : shape.animations) {
        for (const gltf::AnimationChannel& c : a.channels) {
            if (c.path != gltf::AnimationChannel::Path::Weights) { continue; }
            const gltf::AnimationSampler& s = a.samplers[std::size_t(c.sampler)];
            const auto [lo, hi] = std::minmax_element(s.values.begin(), s.values.end());
            weightsAnimated |= s.components >= 1 && *hi - *lo > 0.1f && *hi <= 1.0001f && *lo >= -1e-4f;
        }
    }
    CHECK(weightsAnimated && !shape.meshes.empty() && !shape.meshes[0].targetNames.empty());
    gltf::Model bad;
    std::string error;
    const std::string junk = "Kaydara FBX Binary  \0garbage";
    CHECK(!fbx::Load(std::as_bytes(std::span(junk)), {}, bad, &error) && !error.empty());
}

static void TestOfflineOnline() {
    // The store-less IOnlineService: achievements, stats and the best leaderboard score survive a restart (user://),
    // cloud files round-trip, lobbies refuse.
    VirtualFileSystem files;
    files.Mount("user", std::make_unique<MemoryMount>());
    {
        OfflineOnlineService s(&files, "Ada");
        CHECK(s.Name() == "offline" && !s.Available() && s.LocalUser().name == "Ada");
        s.UnlockAchievement("ACH_WIN"), s.SetStat("laps", 12);
        bool uploaded = false;
        const std::int32_t splits[] = {31000, 30500};
        s.UploadScore("track1", 61500, splits, [&](bool ok) { uploaded = ok; });
        s.UploadScore("track1", 70000, {}, nullptr); // (worse: kept out)
        s.StoreStats();
        CHECK(uploaded);
        const std::string save = "slot-1";
        CHECK(s.CloudWrite("save/1.bin", std::as_bytes(std::span(save))));
        bool joined = true;
        s.JoinLobby(42, [&](bool ok) { joined = ok; });
        CHECK(!joined);
    }
    OfflineOnlineService again(&files);
    CHECK(again.AchievementUnlocked("ACH_WIN") && !again.AchievementUnlocked("ACH_LOSE") && again.Stat("laps").value_or(0) == 12 && !again.Stat("nope"));
    std::vector<LeaderboardEntry> board;
    again.DownloadScores("track1", 1, 10, false, [&](std::vector<LeaderboardEntry> e) { board = std::move(e); });
    CHECK(board.size() == 1 && board[0].score == 61500 && board[0].details.size() == 2 && board[0].details[1] == 30500);
    const auto cloud = again.CloudRead("save/1.bin");
    CHECK(cloud && cloud->size() == 6 && again.CloudFiles().size() == 1);
}

static void TestBindingText() {
    // Every binding kind survives text and back; people-facing descriptions; bad text is refused.
    const InputBinding all[] = {InputBinding::FromKey(Key::W), InputBinding::FromCombo(KeyMod::Ctrl | KeyMod::Shift, Key::S), InputBinding::FromKeyAxis(Key::A, Key::D),
                                InputBinding::FromMouse(MouseButton::Right), InputBinding::FromGamepadButton(GamepadButton::South),
                                InputBinding::FromGamepadAxis(GamepadAxis::LeftX, -1.0f, 0.2f), InputBinding::FromMouseJoystickX(2.0f), InputBinding::FromMouseJoystickY(),
                                InputBinding::FromTiltX(), InputBinding::FromTiltY(-1.0f, 0.1f)};
    for (const InputBinding& b : all) {
        const std::string text = BindingToText(b);
        const auto back = BindingFromText(text);
        CHECK(back && back->source == b.source && SameSource(*back, b) && back->modifiers == b.modifiers && std::fabs(back->scale - b.scale) < 1e-5f);
        if (!back) { std::printf("binding text: %s did not parse\n", text.c_str()); }
        CHECK(!DescribeBinding(b).empty() && DescribeBinding(b) != "?");
    }
    InputBinding wheel;
    wheel.source = InputBinding::Source::MouseWheelY, wheel.scale = -1.0f;
    CHECK(BindingFromText(BindingToText(wheel)) && BindingFromText(BindingToText(wheel))->source == InputBinding::Source::MouseWheelY);
    CHECK(DescribeBinding(InputBinding::FromKeyAxis(Key::A, Key::D)) == "A / D" && DescribeBinding(InputBinding::FromMouse(MouseButton::Right)) == "Mouse Right");
    CHECK(DescribeBinding(InputBinding::FromGamepadAxis(GamepadAxis::LeftX, -1.0f)).ends_with(" -"));
    CHECK(BindingToText(InputBinding::FromKeyAxis(Key::A, Key::D)) == "keys:A,D");
    for (const char* bad : {"", "key:", "key:NoSuchKey", "keys:A", "mouse:Nose", "yoke:Z", "tilt:Q", "pad:Nope", "axis:LeftX*1000", "axis:LeftX@1.5", "laser:on", "key:Hyper+S"}) {
        CHECK(!BindingFromText(bad));
        if (BindingFromText(bad)) { std::printf("binding text: '%s' parsed\n", bad); }
    }
    // Ctrl+S and S are different physical inputs; keys of an axis count as the key
    CHECK(!SameSource(InputBinding::FromCombo(KeyMod::Ctrl, Key::S), InputBinding::FromKey(Key::S)) && SameSource(InputBinding::FromKey(Key::D), InputBinding::FromKeyAxis(Key::A, Key::D)));
    CHECK(!SameSource(InputBinding::FromMouse(MouseButton::Left), InputBinding::FromMouse(MouseButton::Right)));
    // split-screen players: pad pinned, keyboard remapped for the second keyboard player
    ActionDesc jump{"Jump", ActionType::Button, {InputBinding::FromKey(Key::Space), InputBinding::FromGamepadButton(GamepadButton::South), InputBinding::FromKey(Key::W)}};
    PlayerDevices p2{1, true, ArrowKeysForWasd()};
    const ActionDesc a = PlayerAction(jump, 1, p2);
    CHECK(a.name == "p2.Jump" && a.bindings.size() == 3 && a.bindings[1].gamepadIndex == 1 && a.bindings[2].key == Key::Up && a.bindings[0].key != Key::Space);
    const ActionDesc padOnly = PlayerAction(jump, 0, PlayerDevices{0, false, {}});
    CHECK(padOnly.bindings.size() == 1 && padOnly.bindings[0].source == InputBinding::Source::GamepadButton && padOnly.bindings[0].gamepadIndex == 0);
}

/// An IRenderer3D that only records: what SkyManager hands a view.
struct RecordingRenderer3D final : IRenderer3D {
    int textures = 0, live = 0;
    View3D::Environment environment;
    View3D::Atmosphere atmosphere;
    Color sky{}, ground{};
    MeshId CreateMesh(const MeshData&) override { return {}; }
    void DestroyMesh(MeshId) override {}
    TextureId CreateViewTarget(int, int) override { return {}; }
    void DestroyViewTarget(TextureId) override {}
    TextureId CreateTexture(const TextureDesc& d, const void* px) override { CHECK(d.format == PixelFormat::RGBA16F && px); ++live; return TextureId{std::uint32_t(++textures)}; }
    void DestroyTexture(TextureId) override { --live; }
    void BeginView(TextureId, const Camera3D&, Color) override { environment = {}, atmosphere = {}; }
    void BeginView(TextureId, const Mat4&, const Mat4&, Color) override {}
    void SetAmbient(Color s, Color g) override { sky = s, ground = g; }
    void SetShadows(const ShadowSettings&) override {}
    void AddLight(const Light3D&) override {}
    void Draw(MeshId, const Material3D&, const Mat4&, std::span<const Mat4>) override {}
    void SetLods(MeshId, std::span<const MeshLod>) override {}
    SplatsId CreateSplats(const GaussianCloud&) override { return {}; }
    void DestroySplats(SplatsId) override {}
    void DrawSplats(SplatsId, const Mat4&, float) override {}
    void EndView() override {}
    Stats3D LastStats() const override { return {}; }
    bool Supported() const override { return true; }
    void SetEnvironment(const View3D::Environment& e) override { environment = e; }
    void SetAtmosphere(const View3D::Atmosphere& a) override { atmosphere = a; }
};

static void TestSkyManager() {
    RecordingRenderer3D r;
    {
        SkyManager sky(r);
        sky.AddGradient("day", Color{0.3f, 0.5f, 0.9f, 1}, Color{0.8f, 0.85f, 0.9f, 1}, Color{0.2f, 0.2f, 0.2f, 1});
        ImageRgba8 night{4, 2, std::vector<std::uint8_t>(4 * 2 * 4, 20)};
        CHECK(sky.AddImage("night", night));
        sky.AddAtmosphere("physical", {});
        CHECK(r.textures == 4 && sky.Names().size() == 3 && !sky.Show("nope"));
        CHECK(sky.Show("day") && sky.Current() == "day");
        sky.Apply();
        CHECK(r.environment.enabled && r.environment.levels == 6 && r.environment.blend == 0.0f && r.environment.background.IsValid());
        CHECK(r.sky.r > r.ground.r); // (fallback hemisphere: brighter above)
        const float dayUp = sky.Irradiance({0, 1, 0}).x;
        // crossfade to night over 1 s: halfway, both skies show and the light is between them
        CHECK(sky.Show("night", 1.0f));
        sky.Update(0.5f);
        sky.Apply();
        CHECK(std::fabs(r.environment.blend - 0.5f) < 1e-5f && r.environment.nextBackground.IsValid());
        const float mid = sky.Irradiance({0, 1, 0}).x;
        sky.Update(1.0f);
        sky.Apply();
        const float nightUp = sky.Irradiance({0, 1, 0}).x;
        CHECK(r.environment.blend == 0.0f && nightUp < mid && mid < dayUp);
        sky.SetIntensity(2.0f), sky.SetRotation(1.0f);
        sky.Apply();
        CHECK(r.environment.intensity == 2.0f && r.environment.rotation == 1.0f);
        CHECK(sky.Show("physical", 2.0f)); // (to the atmosphere: immediate)
        sky.Apply();
        CHECK(r.atmosphere.enabled && r.atmosphere.ambient);
        sky.Remove("night");
        CHECK(sky.Names().size() == 2 && r.live == 2);
    }
    CHECK(r.live == 0); // every texture freed
}

/// Ballistics: vacuum parabola, G7 drag on a 5.56 mm round, denser air slows more, wind drift, sub-tick spawns, hits on
/// terrain / a wall / a capsule, lag compensation; then 7,500 shots at 240 Hz as a benchmark.
/// image::* (ImageOps.hpp): resize filters keep flat colours and alpha edges clean, pixel-art scalers, fit modes,
/// quantise + remap + dithering, adjustments.
void TestImageOps() {
    using namespace macro::image;
    auto make = [](int w, int h, auto fn) { ImageRgba8 im; im.width = w, im.height = h; im.rgba.resize(std::size_t(w) * h * 4);
        for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { const std::uint32_t p = fn(x, y); std::memcpy(&im.rgba[(std::size_t(y) * w + x) * 4], &p, 4); } } return im; };
    auto at = [](const ImageRgba8& im, int x, int y) { std::uint32_t p; std::memcpy(&p, &im.rgba[(std::size_t(y) * im.width + x) * 4], 4); return p; };
    // a flat colour stays exactly that colour through every filter, up and down
    const ImageRgba8 flat = make(37, 23, [](int, int) { return 0xff3c78b4u; });
    for (Filter f : {Filter::Nearest, Filter::Box, Filter::Bilinear, Filter::Lanczos3}) {
        for (auto [w, h] : {std::pair{11, 7}, std::pair{100, 61}, std::pair{1, 1}}) {
            const ImageRgba8 r = Resize(flat, w, h, {f, true});
            bool same = r.width == w && r.height == h;
            for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { same = same && at(r, x, y) == 0xff3c78b4u; } }
            CHECK(same);
        }
    }
    // premultiplied filtering: a red sprite on transparent black never darkens at its edge
    const ImageRgba8 sprite = make(16, 16, [](int x, int y) { return (x >= 4 && x < 12 && y >= 4 && y < 12) ? 0xff0000ffu : 0x00000000u; });
    const ImageRgba8 half = Resize(sprite, 7, 7, {Filter::Lanczos3, true});
    bool clean = true;
    for (int y = 0; y < 7; ++y) { for (int x = 0; x < 7; ++x) { const std::uint32_t p = at(half, x, y); if ((p >> 24) > 8) { clean = clean && (p & 0xff) > 240 && ((p >> 8) & 0xff) < 16; } } }
    CHECK(clean);
    // linear light: a 1px black / white checker shrinks to sRGB ~188 (not 128)
    const ImageRgba8 checker = make(64, 64, [](int x, int y) { return ((x + y) & 1) ? 0xffffffffu : 0xff000000u; });
    const std::uint32_t avg = at(Resize(checker, 8, 8, {Filter::Box, true}), 4, 4);
    CHECK((avg & 0xff) >= 185 && (avg & 0xff) <= 190);
    CHECK((at(Resize(checker, 8, 8, {Filter::Box, false}), 4, 4) & 0xff) >= 126 && (at(Resize(checker, 8, 8, {Filter::Box, false}), 4, 4) & 0xff) <= 129);
    // Scale2x: a diagonal stays a clean staircase, no new colours; sizes
    const ImageRgba8 diag = make(4, 4, [](int x, int y) { return x >= y ? 0xffffffffu : 0xff000000u; });
    const ImageRgba8 d2 = Scale2x(diag);
    CHECK(d2.width == 8 && d2.height == 8 && at(d2, 0, 3) == 0xff000000u && at(d2, 1, 2) == 0xffffffffu); // (EPX fills the step: smoother than nearest)
    bool twoColours = true;
    for (int y = 0; y < 8; ++y) { for (int x = 0; x < 8; ++x) { twoColours = twoColours && (at(d2, x, y) == 0xffffffffu || at(d2, x, y) == 0xff000000u); } }
    CHECK(twoColours && Scale3x(diag).width == 12 && Scale4x(diag).height == 16);
    // crop, canvas, fit, flips, rotations, opaque bounds
    const ImageRgba8 grad = make(10, 6, [](int x, int y) { return 0xff000000u | std::uint32_t(x * 20) | (std::uint32_t(y * 40) << 8); });
    const ImageRgba8 c = Crop(grad, 7, 4, 10, 10);
    CHECK(c.width == 3 && c.height == 2 && at(c, 0, 0) == at(grad, 7, 4));
    const ImageRgba8 contain = FitTo(grad, 20, 20, Fit::Contain, {Filter::Bilinear}, 0xff00ff00u);
    CHECK(contain.width == 20 && contain.height == 20 && at(contain, 0, 0) == 0xff00ff00u && at(contain, 10, 10) != 0xff00ff00u);
    const ImageRgba8 cover = FitTo(grad, 20, 20, Fit::Cover, {Filter::Bilinear});
    CHECK(cover.width == 20 && (at(cover, 0, 0) >> 24) == 0xff && (at(cover, 19, 19) >> 24) == 0xff);
    CHECK(at(FlipHorizontal(grad), 0, 0) == at(grad, 9, 0) && at(FlipVertical(grad), 0, 0) == at(grad, 0, 5));
    const ImageRgba8 r1 = Rotate90(grad, 1);
    CHECK(r1.width == 6 && r1.height == 10 && at(r1, 5, 0) == at(grad, 0, 0) && at(Rotate90(grad, 3), 0, 9) == at(grad, 0, 0));
    CHECK(at(Rotate90(grad, 2), 0, 0) == at(grad, 9, 5) && Rotate90(Rotate90(r1, 1), 2).rgba == grad.rgba);
    const PixelRect ob = OpaqueBounds(sprite);
    CHECK(ob.x == 4 && ob.y == 4 && ob.width == 8 && ob.height == 8);
    // quantise: four flat colours (and transparency) come back exactly; remap is then lossless
    const std::uint32_t four[4] = {0xff2040e0u, 0xff10c010u, 0xffe0e0e0u, 0xff800000u};
    const ImageRgba8 quads = make(32, 32, [&](int x, int y) { return (x < 2 && y < 2) ? 0u : four[(x / 16) + (y / 16) * 2]; });
    const std::vector<std::uint32_t> pal = Quantize(quads, 8);
    CHECK(pal.size() == 5 && pal[0] == 0);
    CHECK(Remap(quads, pal).rgba == quads.rgba);
    // a smooth gradient into 4 greys: dithering keeps the local average close, plain remap bands
    const ImageRgba8 ramp = make(256, 16, [](int x, int) { return 0xff000000u | std::uint32_t(x) * 0x010101u; });
    const std::uint32_t greys[4] = {0xff000000u, 0xff555555u, 0xffaaaaaau, 0xffffffffu};
    auto blockError = [&](const ImageRgba8& im) { double worst = 0; for (int bx = 0; bx < 256; bx += 16) { double s = 0; for (int y = 0; y < 16; ++y) { for (int x = bx; x < bx + 16; ++x) { s += at(im, x, y) & 0xff; } } worst = std::max(worst, std::fabs(s / 256.0 - (bx + 7.5))); } return worst; };
    const double plain = blockError(Remap(ramp, greys)), fs = blockError(Remap(ramp, greys, {Dither::FloydSteinberg})), bayer = blockError(Remap(ramp, greys, {Dither::Bayer8}));
    CHECK(plain > 20 && fs < 4 && bayer < 5 && blockError(Remap(ramp, greys, {Dither::Noise})) < 5); // (worst 16-px block mean off by: 34 / 1.2 / 2.0 / 1.2)
    CHECK(RemapIndices(ramp, greys)[255] == 3);
    // adjustments
    ImageRgba8 adj = make(2, 1, [](int x, int) { return x ? 0xff2040c0u : 0xff808080u; });
    Adjust(adj, {.saturation = 0.0f});
    CHECK((at(adj, 1, 0) & 0xff) == ((at(adj, 1, 0) >> 8) & 0xff) && at(adj, 0, 0) == 0xff808080u);
    ImageRgba8 inv = make(1, 1, [](int, int) { return 0xff102030u; });
    Adjust(inv, {.invert = true});
    CHECK(at(inv, 0, 0) == 0xffefdfcfu);
    ImageRgba8 hue = make(1, 1, [](int, int) { return 0xff0000ffu; }), hue0 = hue;
    Adjust(hue, {.hueDegrees = 360.0f});
    CHECK(std::abs(int(at(hue, 0, 0) & 0xff) - 255) <= 2 && ((at(hue, 0, 0) >> 8) & 0xff) <= 2);
    Adjust(hue0, {.hueDegrees = 120.0f});
    CHECK(((at(hue0, 0, 0) >> 8) & 0xff) > (at(hue0, 0, 0) & 0xff)); // red turns green-ish
    ImageRgba8 pm = make(1, 1, [](int, int) { return 0x80ff8040u; });
    Premultiply(pm);
    CHECK((at(pm, 0, 0) & 0xff) == 0x20);
    Unpremultiply(pm);
    CHECK(std::abs(int(at(pm, 0, 0) & 0xff) - 0x40) <= 2);
    // speed: a 1024^2 Lanczos downscale (thumbnails, mip previews)
    const ImageRgba8 big = make(1024, 1024, [](int x, int y) { return 0xff000000u | std::uint32_t(x ^ y) * 0x010203u; });
    const auto t0 = std::chrono::steady_clock::now();
    const ImageRgba8 small = Resize(big, 256, 256);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(small.width == 256);
    std::printf("image ops: resize (4 filters, linear light, premultiplied), scale2x/3x, fit, quantise, 4 dithers, adjust; 1024^2 -> 256^2 Lanczos %.1f ms\n", ms);
}

/// sprites::* (SpriteSheet.hpp): grid / island cutting, grid guessing, MaxRects atlas with trim + extrude, Aseprite JSON
/// and clip timing.
void TestSpriteSheets() {
    using namespace macro::sprites;
    auto blank = [](int w, int h) { ImageRgba8 im; im.width = w, im.height = h; im.rgba.assign(std::size_t(w) * h * 4, 0); return im; };
    auto fill = [](ImageRgba8& im, int x, int y, int w, int h, std::uint32_t c) {
        for (int yy = y; yy < y + h; ++yy) { for (int xx = x; xx < x + w; ++xx) { std::memcpy(&im.rgba[(std::size_t(yy) * im.width + xx) * 4], &c, 4); } } };
    // a 4 x 2 grid of 16 px cells, the last cell empty, sprites of varying size inside
    ImageRgba8 sheet = blank(64, 32);
    for (int i = 0; i < 7; ++i) { fill(sheet, (i % 4) * 16 + 2 + (i % 3), (i / 4) * 16 + 3, 8 + i % 4, 10, 0xff0000ffu + std::uint32_t(i) * 0x100u); }
    const auto cells = CutGrid(sheet, {16, 16});
    CHECK(cells.size() == 7 && cells[4].x == 0 && cells[4].y == 16);
    CHECK(CutGrid(sheet, {.cellWidth = 16, .cellHeight = 16, .skipEmpty = false}).size() == 8);
    const GridGuess g = GuessGrid(sheet);
    CHECK(g.cellWidth == 16 && g.cellHeight == 16 && g.columns == 4 && g.rows == 2);
    // islands: 7 sprites, plus a sword 1 px from sprite 0 (merged) and a 1-px speck (dropped)
    fill(sheet, 2 + 8 + 1, 3, 2, 6, 0xff00ff00u);
    fill(sheet, 60, 30, 1, 1, 0xffffffffu);
    const auto islands = CutIslands(sheet, {.mergeDistance = 1, .minArea = 4});
    CHECK(islands.size() == 7 && islands[0].x == 2 && islands[0].width == 11 && islands[4].y == 19 && islands[1].x > islands[0].x);
    const Clip fromCells = MakeClip("walk", islands, sheet.width, sheet.height, 0.05f);
    CHECK(fromCells.frames.size() == 7 && std::fabs(fromCells.Length() - 0.35f) < 1e-5f && fromCells.frames[0].size.x == 1.0f);
    // atlas: trims, every frame inside, no overlaps (with padding), extruded edges, uvs match
    std::vector<ImageRgba8> imgs;
    for (int i = 0; i < 40; ++i) { ImageRgba8 im = blank(20 + i % 7 * 5, 12 + i % 5 * 6); fill(im, 3, 2, im.width - 6, im.height - 4, 0xff000000u | std::uint32_t(i * 6)); imgs.push_back(im); }
    imgs.push_back(blank(8, 8)); // fully transparent: empty frame
    const Atlas atlas = BuildAtlas(imgs, {.padding = 2, .extrude = 1});
    bool inside = atlas.complete, apart = true, pixels = true;
    for (std::size_t i = 0; i < 40; ++i) {
        const AtlasFrame& f = atlas.frames[i];
        inside = inside && f.rect.x >= 1 && f.rect.y >= 1 && f.rect.x + f.rect.width < atlas.image.width && f.rect.y + f.rect.height < atlas.image.height;
        inside = inside && f.offsetX == 3 && f.offsetY == 2 && f.rect.width == imgs[i].width - 6 && std::fabs(f.uv.min.x * atlas.image.width - f.rect.x) < 1e-3f;
        for (std::size_t j = i + 1; j < 40; ++j) {
            const PixelRect a{f.rect.x - 2, f.rect.y - 2, f.rect.width + 4, f.rect.height + 4}, &b = atlas.frames[j].rect;
            apart = apart && !(a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height);
        }
        auto px = [&](int x, int y) { std::uint32_t p; std::memcpy(&p, &atlas.image.rgba[(std::size_t(y) * atlas.image.width + x) * 4], 4); return p; };
        const std::uint32_t c = 0xff000000u | std::uint32_t(i * 6);
        pixels = pixels && px(f.rect.x, f.rect.y) == c && px(f.rect.x - 1, f.rect.y - 1) == c && px(f.rect.x + f.rect.width, f.rect.y + f.rect.height - 1) == c;
    }
    const bool pow2 = (atlas.image.width & (atlas.image.width - 1)) == 0 && (atlas.image.height & (atlas.image.height - 1)) == 0;
    CHECK(inside && apart && pixels && pow2 && atlas.frames[40].rect.width == 0);
    RectPacker packer(64, 64);
    int fitted = 0;
    while (packer.Insert(16, 16)) { ++fitted; }
    CHECK(fitted == 16 && packer.Occupancy() > 0.99f && !packer.Insert(1, 1));
    // Aseprite JSON (hash form), trimmed frames, durations, a ping-pong tag
    const char* json = R"({"frames": {
        "a 0.aseprite": {"frame": {"x":0,"y":0,"w":16,"h":16}, "rotated": false, "trimmed": false, "spriteSourceSize": {"x":0,"y":0,"w":16,"h":16}, "sourceSize": {"w":16,"h":16}, "duration": 100},
        "a 1.aseprite": {"frame": {"x":16,"y":0,"w":8,"h":12}, "rotated": false, "trimmed": true, "spriteSourceSize": {"x":4,"y":4,"w":8,"h":12}, "sourceSize": {"w":16,"h":16}, "duration": 200},
        "a 2.aseprite": {"frame": {"x":32,"y":0,"w":16,"h":16}, "rotated": false, "trimmed": false, "spriteSourceSize": {"x":0,"y":0,"w":16,"h":16}, "sourceSize": {"w":16,"h":16}, "duration": 300}},
      "meta": {"image": "a.png", "size": {"w":64,"h":16}, "frameTags": [{"name":"idle","from":0,"to":2,"direction":"pingpong"}, {"name":"back","from":1,"to":2,"direction":"reverse"}]}})";
    std::string err;
    const auto data = ParseSheetJson(json, &err);
    CHECK(data && data->frames.size() == 3 && data->imageName == "a.png" && data->clips.size() == 2);
    if (data) {
        const Clip* idle = data->Find("idle");
        CHECK(idle && idle->direction == PlayDirection::PingPong && std::fabs(idle->frames[1].uv.min.x - 0.25f) < 1e-6f && idle->frames[1].size.x == 0.5f && idle->frames[1].offset.y == 0.25f);
        // ping-pong 0(0.1) 1(0.2) 2(0.3) 1(0.2) = a 0.8 s cycle
        CHECK(idle->FrameAt(0.05, true) == 0 && idle->FrameAt(0.25, true) == 1 && idle->FrameAt(0.45, true) == 2 && idle->FrameAt(0.7, true) == 1 && idle->FrameAt(0.85, true) == 0);
        CHECK(idle->FrameAt(5.0, false) == 1 && data->Find("back")->FrameAt(0.1, true) == 1 && data->Find("back")->FrameAt(0.0, true) == 1);
        const Clip* back = data->Find("back");
        CHECK(back->FrameAt(0.29, true) == 1 && back->FrameAt(0.31, true) == 0); // reverse: frame "a 2" (0.3 s) first
    }
    CHECK(!ParseSheetJson("{\"frames\": {}}", &err) && !ParseSheetJson("[1]", &err));
    std::printf("sprite sheets: grid + guess, islands (merge, specks), MaxRects atlas %dx%d (41 images, trim, extrude), Aseprite JSON, ping-pong / reverse clips\n", atlas.image.width, atlas.image.height);
}

/// tiles::Tilemap (Tilemap.hpp): sparse chunks, blob / edge autotiling, merged colliders, ray casts, the box mover with
/// one-way platforms, cached chunk meshes with flips and animated tiles.
void TestTilemaps() {
    using namespace macro::tiles;
    // 47 blob masks; reduction drops corners without both edges
    CHECK(BlobMasks().size() == 47 && BlobMasks()[0] == 0 && BlobMasks()[46] == 255);
    CHECK(ReduceBlobMask(2) == 0 && ReduceBlobMask(1 | 2 | 4) == 7 && BlobIndex(255) == 46 && BlobIndex(0) == 0 && BlobIndex(2) == 0);
    TileSet set = TileSet::Grid(TextureId{7}, 128, 64, 16, 16);
    CHECK(set.columns == 8 && std::fabs(set.Uv(10).min.x - 16.0f / 128.0f) < 1e-6f && std::fabs(set.Uv(10).min.y - 16.0f / 64.0f) < 1e-6f);
    Tilemap map(2);
    map.tileSet = &set;
    // sparse chunks over negative coordinates; emptying a chunk frees it
    map.SetTile(-1, -1, 5), map.SetTile(40, 3, 6);
    CHECK(map.Get(-1, -1).tile == 5 && map.Get(40, 3).tile == 6 && map.Get(0, 0).tile == 0 && map.ChunkCount() == 2);
    const TileRect b = map.Bounds();
    CHECK(b.x == -1 && b.y == -1 && b.width == 42 && b.height == 5);
    map.SetTile(-1, -1, 0);
    CHECK(map.ChunkCount() == 1);
    map.Clear();
    // blob autotiling: a 3 x 3 square -> centre fully surrounded, corners have 3 neighbours
    const Terrain grass = Terrain::Blob47(1, 100);
    for (int y = 0; y < 3; ++y) { for (int x = 0; x < 3; ++x) { map.PaintTerrain(x, y, grass, 1); } }
    CHECK(map.Get(1, 1, 1).tile == 100 + 46);
    CHECK(map.Get(0, 0, 1).tile == TileId(100 + BlobIndex(1 | 2 | 4))); // bottom-left corner: N, NE, E
    CHECK(map.Get(2, 2, 1).tile == TileId(100 + BlobIndex(16 | 32 | 64)));
    map.EraseTerrain(1, 1, 1);
    CHECK(map.Get(1, 1, 1).tile == 0 && map.Get(1, 0, 1).tile == TileId(100 + BlobIndex(4 | 64))); // bottom middle lost N, NE, NW
    const Terrain water = Terrain::Edge16(2, 200);
    map.PaintTerrain(10, 10, water), map.PaintTerrain(11, 10, water);
    CHECK(map.Get(10, 10).tile == 200 + 2 && map.Get(11, 10).tile == 200 + 8);
    map.Clear();
    // collision: a floor, a wall, a one-way platform
    set.SetFlags(1, Solid), set.SetFlags(2, OneWay);
    map.Fill(0, 0, 20, 1, Cell{1});                  // floor y = 0..1
    map.Fill(10, 1, 1, 5, Cell{1});                  // wall x = 10, y = 1..6
    map.Fill(3, 4, 4, 1, Cell{2});                   // platform y = 4..5 (one way)
    const auto rects = map.SolidRects({0, 0, 20, 10});
    CHECK(rects.size() == 2 && ((rects[0].width == 20 && rects[1].height == 5) || (rects[1].width == 20 && rects[0].height == 5)));
    const Tilemap::Hit down = map.Raycast({2.5f, 8.0f}, {0, -1}, 20.0f);
    CHECK(down.hit && down.tileX == 2 && down.tileY == 0 && std::fabs(down.distance - 7.0f) < 1e-4f && down.normal.y == 1.0f);
    const Tilemap::Hit right = map.Raycast({1.0f, 2.5f}, {1, 0}, 20.0f);
    CHECK(right.hit && right.tileX == 10 && std::fabs(right.point.x - 10.0f) < 1e-4f && right.normal.x == -1.0f);
    CHECK(!map.Raycast({1.0f, 2.5f}, {1, 0}, 5.0f).hit && map.Raycast({4.5f, 8.0f}, {0, -1}, 20.0f, OneWay).tileY == 4);
    // the box mover: falls onto the floor, walks into the wall, lands on the platform from above, jumps up through it
    const Vec2 half{0.4f, 0.4f};
    Tilemap::Move m = map.MoveBox({2.0f, 3.0f}, half, {0, -5.0f});
    CHECK(m.onGround && std::fabs(m.position.y - 1.4f) < 1e-4f);
    m = map.MoveBox({8.0f, 1.4f}, half, {5.0f, 0});
    CHECK(m.hitX && std::fabs(m.position.x - 9.6f) < 1e-4f);
    m = map.MoveBox({4.5f, 7.0f}, half, {0, -4.0f});
    CHECK(m.onGround && std::fabs(m.position.y - 5.4f) < 1e-4f);
    m = map.MoveBox({4.5f, 3.0f}, half, {0, 3.0f});
    CHECK(!m.hitY && std::fabs(m.position.y - 6.0f) < 1e-4f);
    m = map.MoveBox({4.5f, 5.4f}, half, {0, -1.0f}, true);
    CHECK(!m.onGround && std::fabs(m.position.y - 4.4f) < 1e-4f); // drop through
    m = map.MoveBox({2.0f, 1.4f}, half, {0, -0.5f});
    CHECK(m.onGround && std::fabs(m.position.y - 1.4f) < 1e-4f); // resting stays put
    // meshes: 4 vertices a tile, flips swap uvs, cached until edited, animated tiles change with time
    Tilemap art;
    art.tileSize = 0.5f;
    art.Set(0, 0, Cell{3, FlipX});
    art.SetTile(1, 0, 4);
    set.animations.push_back({4, {4, 5}, {0.25f}});
    auto mesh = art.ChunkMesh(0, 0, 0, 0.0, set);
    CHECK(mesh.size() == 8 && std::fabs(mesh[1].position.x - 0.5f) < 1e-6f && std::fabs(mesh[4].position.x - 0.5f) < 1e-6f);
    CHECK(mesh[0].uv.x == set.Uv(3).max.x && mesh[1].uv.x == set.Uv(3).min.x && mesh[0].uv.y == set.Uv(3).max.y);
    CHECK(mesh[4].uv.x == set.Uv(4).min.x);
    mesh = art.ChunkMesh(0, 0, 0, 0.3, set);
    CHECK(mesh[4].uv.x == set.Uv(5).min.x);
    // Tiled JSON: a hand-written finite map (CSV + base64 layers, flips, tile properties, an animation)
    {
        // base64 of little-endian u32 gids {1, 0, 0x80000002 (flip x), 3}
        const char* tmj = R"({"orientation":"orthogonal","width":2,"height":2,"tilewidth":16,"tileheight":16,"infinite":false,
          "layers":[{"type":"tilelayer","name":"ground","width":2,"height":2,"data":[1,2,0,3]},
                    {"type":"group","layers":[{"type":"tilelayer","name":"deco","width":2,"height":2,"encoding":"base64","data":"AQAAAAAAAAACAACAAwAAAA=="}]},
                    {"type":"objectgroup","name":"spawns","objects":[]}],
          "tilesets":[{"firstgid":1,"image":"tiles.png","imagewidth":64,"imageheight":32,"tilewidth":16,"tileheight":16,"columns":4,
             "tiles":[{"id":0,"properties":[{"name":"solid","type":"bool","value":true}]},{"id":2,"animation":[{"tileid":2,"duration":100},{"tileid":3,"duration":150}]}]}]})";
        std::string terr;
        auto tm = LoadTiledJson(tmj, &terr);
        CHECK(tm.has_value());
        if (tm) {
            CHECK(tm->map.LayerCount() == 2 && tm->layerNames[1] == "deco" && tm->image == "tiles.png" && tm->tileSet.columns == 4);
            CHECK(tm->map.Get(0, 1).tile == 1 && tm->map.Get(1, 1).tile == 2 && tm->map.Get(0, 0).tile == 0 && tm->map.Get(1, 0).tile == 3); // top row -> y 1
            CHECK(tm->map.Get(0, 0, 1).tile == 2 && tm->map.Get(0, 0, 1).flags == FlipX && tm->map.Get(1, 1, 1).tile == 0);
            CHECK(tm->tileSet.Flags(1) == Solid && tm->tileSet.IsAnimated(3) && tm->tileSet.Animated(3, 0.12) == 4);
            // round trip through our writer (keeps a negative offset)
            tm->map.SetTile(-3, -2, 2);
            const std::string saved = SaveTiledJson(tm->map, tm->tileSet, "tiles.png", tm->layerNames);
            auto again = LoadTiledJson(saved, &terr);
            CHECK(again && again->map.Get(-3, -2).tile == 2 && again->map.Get(0, 0, 1).flags == FlipX && again->map.Get(1, 0).tile == 3);
            CHECK(again && again->tileSet.Flags(1) == Solid && again->tileSet.Animated(3, 0.12) == 4 && again->layerNames[0] == "ground");
        }
        CHECK(!LoadTiledJson(R"({"orientation":"isometric"})", &terr) && !LoadTiledJson(R"({"tilesets":[{"firstgid":1,"source":"a.tsj"}],"layers":[]})", &terr));
        const char* infinite = R"({"orientation":"orthogonal","width":1,"height":1,"infinite":true,"tilewidth":8,"tileheight":8,
          "layers":[{"type":"tilelayer","name":"a","chunks":[{"x":-16,"y":0,"width":2,"height":1,"data":[5,0]}]}],
          "tilesets":[{"firstgid":10,"source":"t.tsj"}]})";
        auto inf = LoadTiledJson(infinite, &terr, R"({"columns":2,"tilewidth":8,"tileheight":8,"image":"t.png","imagewidth":16,"imageheight":16})");
        CHECK(inf && inf->map.ChunkCount() == 0); // (gid 5 is below the tile set's firstgid 10: nothing placed)
        auto inf2 = LoadTiledJson(std::string(infinite).replace(std::string(infinite).find("[5,0]"), 5, "[11,0]"), &terr, R"({"columns":2,"tilewidth":8,"tileheight":8,"image":"t.png","imagewidth":16,"imageheight":16})");
        CHECK(inf2 && inf2->map.Get(-16, 0).tile == 2 && inf2->image == "t.png");
    }
    // speed: fill + autotile a 256 x 256 terrain, mesh it, sweep boxes
    Tilemap big;
    big.tileSet = &set;
    const auto t0 = std::chrono::steady_clock::now();
    for (int y = 0; y < 256; ++y) { for (int x = 0; x < 256; ++x) { if (((x / 7) + (y / 5)) % 3) { big.PaintTerrain(x, y, grass); } } }
    const auto t1 = std::chrono::steady_clock::now();
    std::size_t verts = 0;
    for (int cy = 0; cy < 8; ++cy) { for (int cx = 0; cx < 8; ++cx) { verts += big.ChunkMesh(cx, cy, 0, 0.0, set).size(); } }
    const auto t2 = std::chrono::steady_clock::now();
    CHECK(verts > 100000);
    const double paintMs = std::chrono::duration<double, std::milli>(t1 - t0).count(), meshMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("tilemaps: chunks, blob47 + edge16 autotiling, merged colliders, DDA ray casts, box mover + one-way, cached meshes; 65k-tile autotile paint %.1f ms, mesh %.2f ms\n", paintMs, meshMs);
}

/// ai pathfinding (Pathfinding.hpp): A* and JPS agree on random grids, paths are legal (no corner cutting), weights,
/// partial paths, smoothing, flow fields match A* distances.
void TestNavigation() {
    using namespace macro::ai;
    // 10 x 10 cells of 2 m on x/z from (-10, 0, -10); a wall across x = 4 (cells) with a gap at the top row
    GridGraph g(10, 10);
    for (int y = 0; y < 9; ++y) { g.Set(4, y, 0); }
    GridNavigation nav(std::move(g), {-10, 0, -10}, 2.0f);
    INavigation& n = nav;
    std::vector<Vec3> path;
    const Vec3 a{-9, 1, -9}, b{9, 1, -9};
    CHECK(n.Walkable(a) && n.Walkable(b) && !n.Walkable({-1, 0, -5}));
    CHECK(!n.StraightWalk(a, b));
    CHECK(n.FindPath(a, b, path) && path.size() >= 3 && path.front() == a && path.back() == b);
    for (std::size_t i = 1; i < path.size(); ++i) { CHECK(n.StraightWalk(path[i - 1], path[i])); } // corners see each other
    bool viaGap = false;
    for (const Vec3& p : path) { viaGap |= p.z > 6.0f; }
    CHECK(viaGap);
    const auto near = n.NearestWalkable({-1, 0, -5}, 3.0f); // inside the wall: a neighbouring cell centre
    CHECK(near && n.Walkable(*near) && (*near - Vec3{-1, 0, -5}).Length() <= 3.0f);
    nav.Graph().Set(4, 9, 0); // close the gap: unreachable; partial gives the nearest spot
    CHECK(!n.FindPath(a, b, path) && path.empty());
    CHECK(!n.FindPath(a, b, path, true) && !path.empty() && path.back().x < 0.0f);
}

void TestNavMesh() {
    using namespace macro::ai;
    // a 20 x 20 m floor; a wall across z = 0 (x -10..6) leaving a gap at x 6..10; a 1.5 m high deck at x -8..-4,
    // z -9..-5 reached by a ramp from the east (x -4..2 rising from 0 at x 2 to 1.5)
    const MeshData level = shapes::Merge({
        {shapes::Box({20, 0.2f, 20}), Mat4::Translation({0, -0.1f, 0})},
        {shapes::Box({16, 3.0f, 0.4f}), Mat4::Translation({-2, 1.5f, 0})},
        {shapes::Box({4, 1.5f, 4}), Mat4::Translation({-6, 0.75f, -7})},
        {shapes::Box({6.2f, 0.2f, 4}), Mat4::Trs({-1, 0.75f, -7}, Quat::AxisAngle({0, 0, 1}, -0.245f), {1, 1, 1})},
    });
    std::vector<Vec3> verts;
    for (const Vertex3D& v : level.vertices) { verts.push_back(v.position); }
    std::string error;
    auto nav = NavMeshNavigation::Build(verts, level.indices, {}, &error);
    CHECK(nav != nullptr);
    if (!nav) { std::printf("navmesh: %s\n", error.c_str()); return; }
    INavigation& n = *nav;
    std::vector<Vec3> path;
    const Vec3 a{-8, 0, 5}, b{-8, 0, -3};               // either side of the wall: round through the gap
    CHECK(n.FindPath(a, b, path) && path.size() >= 3);
    bool viaGap = false;
    for (const Vec3& p : path) { viaGap |= p.x > 5.0f; }
    CHECK(viaGap && !n.StraightWalk(a, b));
    for (std::size_t i = 1; i < path.size(); ++i) { CHECK(n.StraightWalk(path[i - 1], path[i])); }
    const Vec3 deck{-6, 1.5f, -8};                       // up the ramp onto the deck
    CHECK(n.FindPath({5, 0, 5}, deck, path) && std::abs(path.back().y - 1.5f) < 0.3f);
    CHECK(n.Walkable({0, 0, 5}) && !n.Walkable({-2, 0, 0}));  // floor yes; inside the wall no
    const auto near = n.NearestWalkable({-2, 0, 0.1f}, 1.0f);
    CHECK(near && std::abs(near->z) > 0.3f);             // pushed off the wall by at least the agent's radius
    std::vector<Vec3> tris;
    nav->DebugTriangles(tris);
    CHECK(nav->PolygonCount() > 2 && tris.size() % 3 == 0 && !tris.empty());
}

void TestPathfinding() {
    using namespace macro::ai;
    auto legal = [](const GridGraph& g, const PathResult& r) {
        for (std::size_t k = 1; k < r.points.size(); ++k) {
            const GridPoint a = r.points[k - 1], b = r.points[k];
            const int dx = b.x - a.x, dy = b.y - a.y;
            if (std::abs(dx) > 1 || std::abs(dy) > 1 || (dx == 0 && dy == 0) || !g.Open(b.x, b.y)) { return false; }
            if (dx && dy && (!g.Open(a.x + dx, a.y) || !g.Open(a.x, a.y + dy))) { return false; }
        }
        return true;
    };
    Pathfinder pf;
    std::uint32_t seed = 12345;
    auto rnd = [&]() { seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5; return seed; };
    int agree = 0, trials = 0, jpsExpanded = 0, astarExpanded = 0;
    bool allLegal = true;
    for (int t = 0; t < 200; ++t) {
        GridGraph g(48, 48);
        for (auto& c : g.cost) { c = (rnd() % 100) < 28 ? 0 : 1; }
        const GridPoint a{int(rnd() % 48), int(rnd() % 48)}, b{int(rnd() % 48), int(rnd() % 48)};
        g.Set(a.x, a.y, 1), g.Set(b.x, b.y, 1);
        const PathResult ra = pf.Find(g, a, b, {.search = Search::AStar});
        const PathResult rj = pf.Find(g, a, b, {.search = Search::JumpPoint});
        ++trials;
        if (ra.found == rj.found && (!ra.found || std::fabs(ra.cost - rj.cost) < 1e-3f)) { ++agree; }
        else if (trials - agree <= 3) { std::printf("  jps/astar disagree: trial %d found %d/%d cost %.3f/%.3f\n", t, ra.found, rj.found, ra.cost, rj.cost); }
        allLegal = allLegal && legal(g, ra) && legal(g, rj) && (!rj.found || (rj.points.front() == a && rj.points.back() == b));
        jpsExpanded += rj.expanded, astarExpanded += ra.expanded;
    }
    CHECK(agree == trials && allLegal && jpsExpanded < astarExpanded);
    // no squeezing between diagonal walls; 4-neighbour mode; weights steer around mud; partial paths
    GridGraph corner(3, 3);
    corner.Set(1, 0, 0), corner.Set(0, 1, 0);
    CHECK(!pf.Find(corner, {0, 0}, {1, 1}).found);
    GridGraph four(5, 5);
    four.diagonal = false;
    const PathResult r4 = pf.Find(four, {0, 0}, {4, 4});
    CHECK(r4.found && r4.points.size() == 9 && std::fabs(r4.cost - 8.0f) < 1e-5f);
    GridGraph mud(9, 5);
    for (int y = 0; y < 4; ++y) { mud.Set(4, y, 50); } // a mud column with a dry gap at the top row
    const PathResult rm = pf.Find(mud, {0, 0}, {8, 0});
    bool avoided = rm.found;
    for (const GridPoint& p : rm.points) { avoided = avoided && !(p.x == 4 && p.y < 4); }
    CHECK(avoided);
    GridGraph walled(10, 10);
    for (int y = 0; y < 10; ++y) { walled.Set(5, y, 0); }
    const PathResult rp = pf.Find(walled, {1, 5}, {8, 5}, {.partial = true});
    CHECK(!rp.found && rp.partial && rp.points.back().x == 4);
    // smoothing: an L-shaped route around a block keeps only the corner
    GridGraph room(20, 20);
    for (int y = 0; y < 15; ++y) { room.Set(10, y, 0); }
    const PathResult rr = pf.Find(room, {2, 2}, {18, 2});
    const std::vector<GridPoint> smooth = SmoothPath(room, rr.points);
    CHECK(rr.found && smooth.size() >= 3 && smooth.size() <= 4 && smooth.front() == (GridPoint{2, 2}) && smooth.back() == (GridPoint{18, 2}));
    bool visible = true;
    for (std::size_t k = 1; k < smooth.size(); ++k) { visible = visible && LineOfSight(room, smooth[k - 1], smooth[k]); }
    CHECK(visible && !LineOfSight(room, {2, 2}, {18, 2}) && LineOfSight(room, {2, 2}, {9, 14}));
    // flow field: distances equal A* costs; following the directions reaches the goal
    FlowField flow;
    const GridPoint goal{17, 3};
    flow.Build(mud, std::span<const GridPoint>(&goal, 1));
    FlowField roomFlow;
    roomFlow.Build(room, std::span<const GridPoint>(&goal, 1));
    bool distancesMatch = true;
    for (const GridPoint s : {GridPoint{2, 2}, GridPoint{5, 18}, GridPoint{12, 1}}) {
        const PathResult ref = pf.Find(room, s, goal, {.search = Search::AStar});
        distancesMatch = distancesMatch && std::fabs(roomFlow.Distance(s.x, s.y) - ref.cost) < 1e-3f;
    }
    Vec2 pos{2.5f, 2.5f};
    for (int i = 0; i < 400 && (std::fabs(pos.x - 17.5f) > 0.6f || std::fabs(pos.y - 3.5f) > 0.6f); ++i) { pos = pos + roomFlow.Sample(pos) * 0.25f; }
    CHECK(distancesMatch && std::fabs(pos.x - 17.5f) <= 0.6f && std::fabs(pos.y - 3.5f) <= 0.6f && !(flow.Distance(4, 0) < 0.0f));
    // speed: 512 x 512 with scattered walls, corner to corner
    GridGraph big(512, 512);
    for (int i = 0; i < 9000; ++i) { const int x = int(rnd() % 512), y = int(rnd() % 512); for (int k = 0; k < 6; ++k) { big.Set(x + k, y, 0); } }
    big.Set(1, 1, 1), big.Set(510, 510, 1);
    auto t0 = std::chrono::steady_clock::now();
    const PathResult bj = pf.Find(big, {1, 1}, {510, 510}, {.search = Search::JumpPoint});
    auto t1 = std::chrono::steady_clock::now();
    const PathResult ba = pf.Find(big, {1, 1}, {510, 510}, {.search = Search::AStar});
    auto t2 = std::chrono::steady_clock::now();
    FlowField bigFlow;
    const GridPoint bigGoal{510, 510};
    bigFlow.Build(big, std::span<const GridPoint>(&bigGoal, 1));
    auto t3 = std::chrono::steady_clock::now();
    CHECK(bj.found && ba.found && std::fabs(bj.cost - ba.cost) < 1e-2f);
    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("pathfinding: 200 random grids A* = JPS, no corner cutting, weights, partial, smoothing, flow fields; 512^2: JPS %.2f ms (%d nodes), A* %.2f ms (%d), flow field %.1f ms\n",
                ms(t0, t1), bj.expanded, ms(t1, t2), ba.expanded, ms(t2, t3));
}

/// ai steering (Steering.hpp): seek / arrive without overshoot, pursuit beats seek, path following, obstacle and wall
/// avoidance, flocking, prioritised blending, ORCA crowds that never overlap.
void TestSteering() {
    using namespace macro::ai;
    const float dt = 1.0f / 60.0f;
    // arrive: gets there, never overshoots, ends nearly still
    Mover m;
    float maxX = 0;
    for (int i = 0; i < 600; ++i) { Integrate(m, Arrive(m, {10, 0}, 3.0f), dt); maxX = std::max(maxX, m.position.x); }
    CHECK(std::fabs(m.position.x - 10.0f) < 0.05f && maxX < 10.05f && m.velocity.Length() < 0.05f);
    // pursue catches a crossing target sooner than seek
    auto chase = [&](bool pursue) {
        Mover hunter, prey;
        hunter.maxSpeed = 5, prey.position = {10, -6}, prey.velocity = {0, 3};
        for (int i = 0; i < 1200; ++i) {
            Integrate(hunter, pursue ? Pursue(hunter, prey) : Seek(hunter, prey.position), dt);
            prey.position = prey.position + prey.velocity * dt;
            if (Vec2::Distance(hunter.position, prey.position) < 0.5f) { return i; }
        }
        return 99999;
    };
    const int tPursue = chase(true), tSeek = chase(false);
    CHECK(tPursue < tSeek && tPursue < 400);
    // path following visits every waypoint and stops at the end
    const Vec2 path[] = {{0, 0}, {5, 0}, {5, 5}, {0, 5}};
    Mover walker;
    PathFollow follow;
    bool passedCorner = false;
    for (int i = 0; i < 900 && !follow.finished; ++i) {
        Integrate(walker, FollowPath(walker, path, follow), dt);
        passedCorner = passedCorner || Vec2::Distance(walker.position, {5, 5}) < 0.6f;
    }
    CHECK(follow.finished && passedCorner && Vec2::Distance(walker.position, {0, 5}) < 0.06f);
    // obstacle avoidance: heading straight at a pillar, never touches it, still makes progress
    const Circle pillar{{6, 0.05f}, 1.0f};
    Mover runner;
    runner.velocity = {3, 0};
    float closest = 1e9f;
    for (int i = 0; i < 300; ++i) {
        SteeringBlend blend;
        blend.Add(AvoidObstacles(runner, std::span<const Circle>(&pillar, 1)), 1.0f, 1);
        blend.Add(Seek(runner, {14, 0}), 1.0f, 0);
        Integrate(runner, blend.Prioritised(runner.maxForce), dt);
        closest = std::min(closest, Vec2::Distance(runner.position, pillar.centre) - pillar.radius - runner.radius);
    }
    CHECK(closest > 0.0f && runner.position.x > 10.0f);
    // walls: running at a wall turns away before it
    const Segment wall{{4, -5}, {4, 5}};
    Mover bumper;
    bumper.velocity = {3, 0.5f};
    for (int i = 0; i < 120; ++i) { Integrate(bumper, AvoidWalls(bumper, std::span<const Segment>(&wall, 1)) + Seek(bumper, {10, 1}) * 0.2f, dt); }
    CHECK(bumper.position.x < 4.0f - bumper.radius * 0.5f);
    // wander stays within speed and is reproducible
    Mover a, b;
    WanderState wa, wb;
    for (int i = 0; i < 300; ++i) { Integrate(a, Wander(a, wa, dt), dt), Integrate(b, Wander(b, wb, dt), dt); }
    CHECK(a.position == b.position && a.velocity.Length() <= a.maxSpeed + 1e-4f && a.position.Length() > 1.0f);
    // flocking: separation keeps spacing, alignment lines headings up
    std::vector<Mover> flock(24);
    for (std::size_t i = 0; i < flock.size(); ++i) { flock[i].position = {float(i % 6) * 0.6f, float(i / 6) * 0.6f}, flock[i].velocity = Vec2::FromAngle(float(i) * 0.9f) * 2.0f; }
    for (int step = 0; step < 400; ++step) {
        std::vector<Mover> before = flock;
        for (Mover& f : flock) {
            SteeringBlend blend;
            blend.Add(Separation(f, before, 1.2f), 2.0f);
            blend.Add(Alignment(f, before, 3.0f), 1.0f);
            blend.Add(Cohesion(f, before, 3.0f), 0.6f);
            Integrate(f, blend.Weighted(f.maxForce), dt);
        }
    }
    float minDist = 1e9f;
    Vec2 meanHeading{};
    for (std::size_t i = 0; i < flock.size(); ++i) {
        meanHeading = meanHeading + flock[i].velocity.Normalized();
        for (std::size_t j = i + 1; j < flock.size(); ++j) { minDist = std::min(minDist, Vec2::Distance(flock[i].position, flock[j].position)); }
    }
    CHECK(minDist > 0.35f && meanHeading.Length() / float(flock.size()) > 0.8f);
    // prioritised blending: the higher priority gets the whole budget first
    SteeringBlend pb;
    pb.Add({10, 0}, 1, 2), pb.Add({0, 10}, 1, 1);
    const Vec2 pr = pb.Prioritised(12.0f);
    CHECK(std::fabs(pr.x - 10.0f) < 1e-4f && std::fabs(pr.y - 2.0f) < 1e-4f && pb.Weighted(5.0f).Length() <= 5.0001f);
    // ORCA: 40 agents on a circle swap to the opposite side through the jam in the middle, barely touching
    Crowd crowd;
    const int n = 40;
    std::vector<Vec2> goals;
    for (int i = 0; i < n; ++i) {
        CrowdAgent ag;
        const float jx = float((i * 37) % 11) / 10.0f - 0.5f, jy = float((i * 53) % 7) / 6.0f - 0.5f; // (not perfectly mirrored)
        ag.position = Vec2::FromAngle(float(i) * 6.2831853f / n) * 12.0f + Vec2{jx, jy} * 0.5f;
        ag.radius = 0.5f, ag.maxSpeed = 2.0f;
        crowd.agents.push_back(ag), goals.push_back(-ag.position);
    }
    float worst = 1e9f;
    int arrived = 0, steps = 0;
    for (; steps < 2400 && arrived < n; ++steps) {
        for (int i = 0; i < n; ++i) {
            const Vec2 to = goals[std::size_t(i)] - crowd.agents[std::size_t(i)].position;
            crowd.agents[std::size_t(i)].preferred = to.Length() > 1.0f ? to.Normalized() * 2.0f : to * 2.0f;
        }
        crowd.Step(0.05f);
        arrived = 0;
        for (int i = 0; i < n; ++i) {
            arrived += Vec2::Distance(crowd.agents[std::size_t(i)].position, goals[std::size_t(i)]) < 0.3f ? 1 : 0;
            for (int j = i + 1; j < n; ++j) { worst = std::min(worst, Vec2::Distance(crowd.agents[std::size_t(i)].position, crowd.agents[std::size_t(j)].position) - 1.0f); }
        }
    }
    CHECK(arrived == n && worst > -0.08f); // (a dense jam squeezes a few cm at 20 Hz steps)
    // speed: 2000 agents in a square, one step
    Crowd big;
    for (int i = 0; i < 2000; ++i) { CrowdAgent ag; ag.position = {float(i % 50) * 1.3f, float(i / 50) * 1.3f}, ag.preferred = {float((i * 7) % 5) - 2.0f, 1.0f}; big.agents.push_back(ag); }
    const auto t0 = std::chrono::steady_clock::now();
    big.Step(0.05f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("steering: arrive, pursue (%d vs seek %d steps), path follow, avoidance, wander, flocking, priorities; ORCA 40-agent swap in %d steps (min gap %.3f m), 2000 agents %.2f ms/step\n",
                tPursue, tSeek, steps, worst, ms);
}

/// ai decision making (Behaviour.hpp): blackboard, reflex rules, triggers, behaviour trees (memory vs reactive,
/// decorators, halting), utility with momentum, GOAP plans, perception (cone, occlusion, awareness, memory, hearing).
void TestAgents() {
    using namespace macro::ai;
    Blackboard bb;
    const auto v0 = bb.Version();
    bb.Set("hp", std::int64_t(40)), bb.Set("enemy", false), bb.Set("home", Vec3{1, 2, 3});
    CHECK(bb.GetInt("hp") == 40 && bb.GetNumber("hp") == 40.0 && !bb.GetBool("enemy") && bb.GetVec3("home").z == 3 && bb.Version() > v0);
    const auto v1 = bb.Version();
    bb.Set("hp", std::int64_t(40));
    CHECK(bb.Version() == v1 && bb.GetBool("missing", true));
    // reflex rules: the most urgent applicable rule acts
    RuleSet rules;
    std::string did;
    rules.Add({"wander", [](const Blackboard&) { return true; }, [&](Blackboard&) { did = "wander"; }, 0});
    rules.Add({"flee", [](const Blackboard& b) { return b.GetInt("hp") < 30; }, [&](Blackboard&) { did = "flee"; }, 10});
    rules.Add({"heal", [](const Blackboard& b) { return b.GetInt("hp") < 50; }, [&](Blackboard&) { did = "heal"; }, 5});
    CHECK(rules.Fire(bb) == 2 && did == "heal");
    bb.Set("hp", std::int64_t(20));
    CHECK(rules.Fire(bb) == 1 && did == "flee");
    // triggers: a box the player walks through, a once-only sphere, a cooldown, timers
    TriggerSet trig;
    const int door = trig.AddVolume({.name = "door", .centre = {5, 0, 0}, .halfExtents = {1, 2, 2}});
    const int mine = trig.AddVolume({.name = "mine", .centre = {8, 0, 0}, .radius = 0.5f, .once = true});
    const int bell = trig.AddVolume({.name = "bell", .centre = {0, 0, 0}, .radius = 1.0f, .cooldown = 5.0f});
    const int tick = trig.AddTimer(0.5f, true);
    trig.AddTimer(1.0f, false);
    int enters = 0, exits = 0, timers = 0, mines = 0, bells = 0;
    for (int step = 0; step <= 100; ++step) {
        const float x = float(step) * 0.1f;
        const TriggerSet::Object obj[] = {{1, {x, 0, 0}, 1}, {2, {std::fmod(x, 3.0f) - 1.5f, 0, 0}, 1}};
        for (const auto& e : trig.Update(obj, 0.1f)) {
            if (e.kind == TriggerSet::Kind::Timer) { timers += e.trigger == tick ? 1 : 100; }
            else if (e.trigger == door && e.object == 1) { e.kind == TriggerSet::Kind::Enter ? ++enters : ++exits; }
            else if (e.trigger == mine && e.kind == TriggerSet::Kind::Enter) { ++mines; }
            else if (e.trigger == bell && e.kind == TriggerSet::Kind::Enter) { ++bells; }
        }
    }
    CHECK(enters == 1 && exits == 1 && mines == 1 && timers == 20 + 100 && bells >= 2 && bells <= 3);
    // behaviour tree: guard that patrols, but attacks whenever an enemy is seen (reactive), patrol restarting afterwards
    BehaviourTree bt;
    std::vector<std::string> log;
    int walkTicks = 0;
    const auto attack = bt.Do([&](BtContext&) { log.push_back("attack"); return Status::Running; }, "attack");
    const auto fight = bt.ReactiveSequence({bt.IsSet("enemy"), attack}); // (reactive: the check runs every tick)
    const auto walkA = bt.Do([&](BtContext&) { log.push_back("walkA"); return ++walkTicks % 3 == 0 ? Status::Success : Status::Running; }, "walk to A");
    const auto look = bt.Wait(0.5f);
    const auto walkB = bt.Do([&](BtContext&) { log.push_back("walkB"); return Status::Success; }, "walk to B");
    const auto patrol = bt.Sequence({walkA, look, walkB});
    bt.SetRoot(bt.ReactiveSelector({fight, bt.Repeat(patrol)}));
    BehaviourTree::State st = bt.MakeState(), other = bt.MakeState();
    Blackboard guard;
    BtContext ctx{guard, 0.1f};
    for (int i = 0; i < 4; ++i) { bt.Tick(st, ctx); } // walkA x3, then waiting
    CHECK(log.size() == 3 && log.back() == "walkA" && st.counter[std::size_t(patrol)] == 1);
    guard.Set("enemy", true);
    bt.Tick(st, ctx);
    CHECK(log.back() == "attack" && st.counter[std::size_t(patrol)] == 0); // the patrol was halted
    CHECK(bt.Trace(st).find("attack: running") != std::string::npos);
    guard.Set("enemy", false);
    log.clear();
    for (int i = 0; i < 10; ++i) { bt.Tick(st, ctx); }
    CHECK(!log.empty() && log.front() == "walkA" && std::count(log.begin(), log.end(), "walkB") >= 1); // restarted from the top
    Blackboard calm;
    BtContext c2{calm, 0.1f};
    CHECK(bt.Tick(other, c2) == Status::Running && other.counter[std::size_t(patrol)] == 0); // (independent state)
    // decorators: retry, cooldown, timeout, parallel
    BehaviourTree d;
    int tries = 0;
    d.SetRoot(d.Retry(d.Do([&](BtContext&) { return ++tries < 3 ? Status::Failure : Status::Success; }), 5));
    auto ds = d.MakeState();
    Status res = Status::Running;
    for (int i = 0; i < 10 && res == Status::Running; ++i) { res = d.Tick(ds, ctx); }
    CHECK(res == Status::Success && tries == 3);
    BehaviourTree cd;
    int shots = 0;
    cd.SetRoot(cd.Cooldown(cd.Do([&](BtContext&) { ++shots; return Status::Success; }), 1.0f));
    auto cs = cd.MakeState();
    for (int i = 0; i < 25; ++i) { cd.Tick(cs, ctx); } // 2.5 s
    CHECK(shots == 3);
    BehaviourTree to;
    to.SetRoot(to.Timeout(to.Do([](BtContext&) { return Status::Running; }), 0.35f));
    auto ts = to.MakeState();
    int ticksToFail = 0;
    while (to.Tick(ts, ctx) == Status::Running && ticksToFail < 50) { ++ticksToFail; }
    CHECK(ticksToFail >= 3 && ticksToFail <= 4);
    BehaviourTree par;
    int a = 0, b = 0;
    par.SetRoot(par.Parallel({par.Do([&](BtContext&) { return ++a >= 2 ? Status::Success : Status::Running; }), par.Do([&](BtContext&) { return ++b >= 4 ? Status::Success : Status::Running; })}, 2));
    auto ps = par.MakeState();
    int pt = 0;
    while (par.Tick(ps, ctx) == Status::Running) { ++pt; }
    CHECK(pt == 3 && a == 2 && b == 4); // (a finished child is not ticked again)
    // utility: hungry beats tired when starving; momentum holds a near tie
    UtilityReasoner u;
    u.options.push_back({"eat", {{"hunger", [](const Blackboard& x) { return float(x.GetNumber("hunger")); }, 0, 100, macro::ai::Curve::Quadratic}}, 1.0f, nullptr});
    u.options.push_back({"sleep", {{"fatigue", [](const Blackboard& x) { return float(x.GetNumber("fatigue")); }, 0, 100, macro::ai::Curve::Linear}}, 1.0f, nullptr});
    Blackboard needs;
    needs.Set("hunger", 90.0), needs.Set("fatigue", 60.0);
    CHECK(u.Choose(needs) == 0);
    needs.Set("hunger", 50.0), needs.Set("fatigue", 60.0);
    CHECK(u.Choose(needs) == 1);
    needs.Set("hunger", 79.0), needs.Set("fatigue", 64.0); // eat 0.624 vs sleep 0.64 * 1.15: momentum keeps sleeping
    CHECK(u.Choose(needs) == 1);
    needs.Set("hunger", 95.0);
    CHECK(u.Choose(needs) == 0 && u.Scores().size() == 2);
    // GOAP: the gun plan beats melee; with no gun around, melee
    enum { HasGun, Loaded, EnemyDead };
    std::vector<GoapAction> acts = {
        {"pick up gun", {}, Facts{}.Set(HasGun, true), 2.0f, [](const Blackboard& x) { return x.GetBool("gunNearby"); }},
        {"load", Facts{}.Set(HasGun, true), Facts{}.Set(Loaded, true), 1.0f, nullptr},
        {"shoot", Facts{}.Set(HasGun, true).Set(Loaded, true), Facts{}.Set(EnemyDead, true).Set(Loaded, false), 1.0f, nullptr},
        {"melee", {}, Facts{}.Set(EnemyDead, true), 10.0f, nullptr}};
    Facts start;
    start.Set(HasGun, false).Set(Loaded, false).Set(EnemyDead, false);
    const Facts goal = Facts{}.Set(EnemyDead, true);
    Blackboard world;
    world.Set("gunNearby", true);
    const GoapPlan p1 = Plan(start, goal, acts, &world);
    CHECK(p1.found && p1.actions == (std::vector<int>{0, 1, 2}) && std::fabs(p1.cost - 4.0f) < 1e-5f);
    world.Set("gunNearby", false);
    const GoapPlan p2 = Plan(start, goal, acts, &world);
    CHECK(p2.found && p2.actions == std::vector<int>{3});
    CHECK(!Plan(start, Facts{}.Set(HasGun, true), acts, &world).found);
    // perception: seen in the cone grows to detection; behind / blocked unseen; memory fades; hearing
    Perception eyes;
    eyes.memorySeconds = 2.0f;
    const Perception::Target front{1, {0, 0, -8}}, behind{2, {0, 0, 8}}, hidden{3, {3, 0, -6}}, close{4, {0, 1.6f, 1.0f}};
    const Perception::Target targets[] = {front, behind, hidden, close};
    auto wall = [](Vec3, Vec3 to) { return to.x > 2.0f; };
    int ticksToDetect = 0;
    for (; ticksToDetect < 200; ++ticksToDetect) {
        eyes.See({0, 1.6f, 0}, {0, 0, -1}, targets, wall, 0.05f);
        eyes.Update(0.05f);
        if (eyes.Find(1) && eyes.Find(1)->awareness >= 1.0f) { break; }
    }
    CHECK(eyes.Find(1) && !eyes.Find(2) && !eyes.Find(3) && eyes.Find(4) && ticksToDetect > 5 && ticksToDetect < 60);
    CHECK(eyes.Find(4) && eyes.Find(4)->awareness >= 1.0f && eyes.Focus() && eyes.Focus()->awareness >= 1.0f);
    for (int i = 0; i < 30; ++i) { eyes.See({0, 1.6f, 0}, {0, 0, 1}, std::span<const Perception::Target>(&front, 1), wall, 0.05f), eyes.Update(0.05f); } // turned away 1.5 s
    CHECK(eyes.Find(1) && !eyes.Find(1)->visible && eyes.Find(1)->confidence < 0.4f && eyes.Find(1)->lastPosition.z == -8.0f);
    for (int i = 0; i < 20; ++i) { eyes.Update(0.05f); }
    CHECK(!eyes.Find(1));
    const Perception::Sound steps[] = {{7, {6, 0, 0}, 8.0f}, {8, {30, 0, 0}, 8.0f}};
    eyes.Hear({0, 0, 0}, steps);
    CHECK(eyes.Find(7) && eyes.Find(7)->sense == Perception::Sense::Hearing && eyes.Find(7)->awareness < 1.0f && !eyes.Find(8));
    eyes.Hear({0, 0, 0}, std::span<const Perception::Sound>(steps, 1), [](Vec3, Vec3) { return 0.5f; }); // behind a wall: 4 m reach
    std::printf("agents: blackboard, rules, triggers (enter/exit/once/cooldown/timers), behaviour trees (reactive halt, decorators), utility + momentum, GOAP, perception (detected after %d ticks)\n", ticksToDetect);
}

/// cam::* (CameraRigs.hpp): look rotation, smoothing, shake + comfort, first / third person, top-down, side-scroller,
/// orbit, rail, group framing.
void TestCameraRigs() {
    using namespace macro::cam;
    auto near = [](Vec3 a, Vec3 b, float e = 1e-3f) { return (a - b).Length() < e; };
    const Vec3 dir = Vec3{1, -0.5f, -2}.Normalized();
    CHECK(near(LookRotation(dir).Rotate({0, 0, -1}), dir) && near(LookRotation(dir).Rotate({1, 0, 0}) * 1.0f, Vec3{LookRotation(dir).Rotate({1, 0, 0}).x, 0, LookRotation(dir).Rotate({1, 0, 0}).z}));
    float x = 0, v = 0, peak = 0;
    for (int i = 0; i < 120; ++i) { x = SmoothDamp(x, 10.0f, v, 0.3f, 1.0f / 60.0f), peak = std::max(peak, x); }
    CHECK(std::fabs(x - 10.0f) < 0.05f && peak <= 10.0f);
    float ang = 3.0f, av = 0;
    for (int i = 0; i < 120; ++i) { ang = SmoothDampAngle(ang, -3.0f, av, 0.2f, 1.0f / 60.0f); }
    CHECK(std::fabs(std::remainder(ang + 3.0f, 6.2831853f)) < 0.02f && std::fabs(ang) > 2.5f); // (went the short way, through pi)
    // shake
    Shake shake;
    shake.Add(0.8f);
    shake.Update(0.1f);
    const Pose still{{0, 1, 0}, {}, 1.0f};
    const Pose shaken = shake.Apply(still);
    CHECK(!near(shaken.position, still.position, 1e-5f) && near(shake.Apply(still, {1.0f, 0.0f}).position, still.position));
    for (int i = 0; i < 100; ++i) { shake.Update(0.02f); }
    CHECK(shake.Trauma() == 0.0f && near(shake.Apply(still).position, still.position));
    // first person
    FirstPersonRig fp;
    fp.Look(0.5f, 5.0f);
    CHECK(fp.pitch == fp.maxPitch);
    fp.pitch = 0;
    float minY = 9, maxY = -9;
    Pose fpPose;
    for (int i = 0; i < 120; ++i) { fpPose = fp.Update({0, 0, 0}, 4.0f, true, 0, 0, 1.0f / 60.0f); minY = std::min(minY, fpPose.position.y), maxY = std::max(maxY, fpPose.position.y); }
    CHECK(maxY - minY > 0.02f && std::fabs(fpPose.fovY - fp.fov) < 1e-4f);
    FirstPersonRig calm;
    float cMin = 9, cMax = -9;
    for (int i = 0; i < 120; ++i) { const Pose p = calm.Update({0, 0, 0}, 4.0f, true, 0, 0, 1.0f / 60.0f, {0.0f, 0.0f}); cMin = std::min(cMin, p.position.y), cMax = std::max(cMax, p.position.y); }
    CHECK(cMax - cMin < 1e-4f && std::fabs(cMax - calm.eyeHeight) < 1e-4f);
    for (int i = 0; i < 60; ++i) { fpPose = fp.Update({0, 0, 0}, 0.0f, true, 1.0f, 1.0f, 1.0f / 60.0f); }
    CHECK(std::fabs(fpPose.fovY - fp.aimFov) < 0.01f && fpPose.rotation.Rotate({1, 0, 0}).y < -0.1f); // aiming + leaning right
    FirstPersonRig jumper;
    jumper.Update({0, 0, 0}, 0, false, 0, 0, 0.1f);
    float lowest = 9;
    for (int i = 0; i < 30; ++i) { lowest = std::min(lowest, jumper.Update({0, 0, 0}, 0, true, 0, 0, 1.0f / 60.0f).position.y); }
    CHECK(lowest < jumper.eyeHeight - 0.01f && std::fabs(jumper.Update({0, 0, 0}, 0, true, 0, 0, 1.0f).position.y - jumper.eyeHeight) < 0.01f);
    // third person: behind the character; a wall pulls the arm in at once, it eases back out
    ThirdPersonRig tp;
    tp.pitch = 0, tp.shoulder = 0;
    Pose tpPose = tp.Update({0, 0, 0}, 1.0f / 60.0f);
    CHECK(near(tpPose.position, Vec3{0, 1.6f, 4.0f}));
    float wall = 0.25f;
    auto cast = [&](Vec3, Vec3, float) { return wall; };
    tpPose = tp.Update({0, 0, 0}, 1.0f / 60.0f, cast);
    CHECK(std::fabs(tp.ArmLength() - 1.0f) < 1e-3f);
    wall = 1.0f;
    tp.Update({0, 0, 0}, 1.0f / 60.0f, cast);
    const float easing = tp.ArmLength();
    for (int i = 0; i < 120; ++i) { tp.Update({0, 0, 0}, 1.0f / 60.0f, cast); }
    CHECK(easing < 2.0f && std::fabs(tp.ArmLength() - 4.0f) < 0.05f);
    const Vec3 enemy{10, 0, 0};
    for (int i = 0; i < 120; ++i) { tpPose = tp.Update({0, 0, 0}, 1.0f / 60.0f, {}, &enemy); }
    CHECK(tpPose.position.x < -1.0f && tpPose.rotation.Rotate({0, 0, -1}).x > 0.5f); // behind, facing the enemy
    // top-down: a dead zone, then follows
    TopDownRig td;
    td.lookAhead = 0;
    td.Update({0, 0, 0}, {}, 0.1f);
    for (int i = 0; i < 60; ++i) { td.Update({0.5f, 0, 0}, {}, 1.0f / 60.0f); }
    CHECK(std::fabs(td.Focus().x) < 1e-4f);
    Pose tdPose;
    for (int i = 0; i < 240; ++i) { tdPose = td.Update({5, 0, 0}, {}, 1.0f / 60.0f); }
    CHECK(std::fabs(td.Focus().x - 4.25f) < 0.05f && std::fabs(tdPose.position.y - td.height) < 0.05f);
    // side-scroller: window, no vertical follow mid-jump, level bounds
    SideScrollerRig ss;
    ss.lookAhead = 0;
    ss.bounds = {{0, 0}, {50, 20}};
    ss.Update({10, 5}, 1, true, 0.1f, {4, 3});
    for (int i = 0; i < 60; ++i) { ss.Update({11, 5}, 1, true, 1.0f / 60.0f, {4, 3}); }
    CHECK(std::fabs(ss.Centre().x - 10.0f) < 0.01f);
    for (int i = 0; i < 30; ++i) { ss.Update({11, 7.5f}, 1, false, 1.0f / 60.0f, {4, 3}); } // jumping
    CHECK(std::fabs(ss.Centre().y - 5.0f) < 0.05f);
    for (int i = 0; i < 300; ++i) { ss.Update({1, 1}, -1, true, 1.0f / 60.0f, {4, 3}); }
    CHECK(ss.Centre().x >= 4.0f - 1e-3f && ss.Centre().y >= 3.0f - 1e-3f);
    // orbit + rail + framing
    OrbitRig orbit;
    orbit.Zoom(5);
    orbit.Pan({0, 10});
    Pose op;
    for (int i = 0; i < 120; ++i) { op = orbit.Update(1.0f / 60.0f); }
    CHECK(std::fabs((op.position - orbit.target).Length() - 12.0f * std::pow(0.9f, 5.0f)) < 0.05f && orbit.target.Length() > 9.0f);
    RailRig rail;
    rail.points = {{0, 2, 0}, {10, 2, 0}, {20, 2, 5}, {30, 2, 5}};
    CHECK(near(rail.PointAt(0), rail.points[0]) && near(rail.PointAt(1), rail.points[3]) && std::fabs(rail.Closest({10, 0, 0}) - 1.0f / 3.0f) < 0.02f);
    Pose rp;
    for (int i = 0; i < 120; ++i) { rp = rail.Update({25, 0, 5}, 1.0f / 60.0f); }
    CHECK(std::fabs(rp.position.x - 25.0f) < 1.0f && rp.rotation.Rotate({0, 0, -1}).y < -0.5f);
    const Vec3 group[] = {{-5, 0, 0}, {5, 0, 0}, {0, 3, 2}, {1, -1, -2}};
    const Framing fr = FrameGroup(group, {0, -0.3f, -1}, 1.0f, 16.0f / 9.0f, 0.5f);
    const Vec3 f = Vec3{0, -0.3f, -1}.Normalized();
    const Vec3 eye = fr.centre - f * fr.distance;
    const Quat look = LookRotation(f);
    bool inside = true;
    for (const Vec3& p : group) {
        const Vec3 local = look.Conjugate().Rotate(p - eye);
        inside = inside && local.z < 0 && std::fabs(local.y / -local.z) <= std::tan(0.5f) && std::fabs(local.x / -local.z) <= std::tan(0.5f) * 16.0f / 9.0f;
    }
    CHECK(inside);
    std::printf("camera rigs: look rotation, smooth damp, shake + comfort, first person (bob, lean, aim, dip), third person (arm collision, lock-on), top-down, side-scroller, orbit, rail, framing\n");
}

/// seq::* (Sequencer.hpp): interpolation kinds, events once per crossing (loops, seeks), timed text, the world sink,
/// JSON round trip.
void TestSequencer() {
    using namespace macro::seq;
    macro::seq::Sequence s;
    s.name = "door";
    Track& pos = s.AddTrack(Track::Kind::Vec3, "Door", "position");
    pos.Add(0.0f, Vec3{0, 0, 0}).Add(1.0f, Vec3{0, 2, 0}, Interp::Step).Add(2.0f, Vec3{4, 2, 0});
    Track& fov = s.AddTrack(Track::Kind::Float, "camera", "fov");
    fov.Add(0.0f, 1.0f, Interp::EaseInOut).Add(2.0f, 0.5f);
    Track& smooth = s.AddTrack(Track::Kind::Float, "camera", "dolly");
    smooth.Add(0.0f, 0.0f, Interp::Smooth).Add(1.0f, 1.0f, Interp::Smooth).Add(2.0f, 4.0f, Interp::Smooth).Add(3.0f, 9.0f);
    Track& rot = s.AddTrack(Track::Kind::Rotation, "Door", "rotation");
    rot.Add(0.0f, Quat{}).Add(2.0f, Quat::AxisAngle({0, 1, 0}, 1.5707963f));
    Track& ev = s.AddTrack(Track::Kind::Event, "audio", "cue");
    ev.AddEvent(0.0f, "start").AddEvent(0.5f, "creak").AddEvent(2.0f, "slam", "loud");
    Track& subs = s.AddTrack(Track::Kind::Text, "subtitles", "line");
    subs.AddText(0.2f, 1.0f, "Who's there?").AddText(1.5f, 1.0f, "Just the wind.");
    CHECK(std::fabs(s.Length() - 3.0f) < 1e-6f);
    CHECK(std::fabs(pos.Sample(0.5f).y - 1.0f) < 1e-5f && pos.Sample(1.5f).x == 0.0f && std::fabs(pos.Sample(2.5f).x - 4.0f) < 1e-6f); // linear, step, held
    CHECK(std::fabs(fov.Sample(1.0f).x - 0.75f) < 1e-5f && std::fabs(fov.Sample(0.5f).x - (1.0f - 0.5f * 0.15625f)) < 1e-4f);
    CHECK(std::fabs(smooth.Sample(1.5f).x - 2.25f) < 0.15f); // (Catmull-Rom on t^2 data lands near the curve)
    const Vec4 q = rot.Sample(1.0f);
    CHECK(std::fabs(Quat{q.x, q.y, q.z, q.w}.Rotate({0, 0, -1}).x + 0.7071f) < 1e-3f);
    CHECK(subs.TextAt(0.5f) == "Who's there?" && subs.TextAt(1.3f).empty() && subs.TextAt(2.0f) == "Just the wind.");
    // playing: events once each, looped twice -> start fires on the wrap, not at the very first frame
    std::vector<std::string> fired;
    std::string line;
    float lastFov = 0;
    Sink sink;
    sink.onEvent = [&](const Track&, const EventKey& e) { fired.push_back(e.name); };
    sink.onText = [&](const Track&, std::string_view t) { line = std::string(t); };
    sink.onFloat = [&](const Track& t, float v) { if (t.property == "fov") { lastFov = v; } };
    SequencePlayer player(&s);
    player.loop = true;
    player.Play();
    for (int i = 0; i < 60; ++i) { player.Update(0.1f, sink); } // 6 s = two passes
    CHECK(fired == (std::vector<std::string>{"creak", "slam", "start", "creak", "slam", "start"}) && std::fabs(player.Time()) < 1e-3f);
    player.loop = false;
    fired.clear();
    player.Seek(0.4f, sink);
    CHECK(fired.empty() && line == "Who's there?" && std::fabs(lastFov - fov.Sample(0.4f).x) < 1e-6f);
    player.Seek(2.5f, sink, true);
    CHECK(fired == (std::vector<std::string>{"creak", "slam"}));
    player.Play();
    for (int i = 0; i < 20; ++i) { player.Update(0.1f, sink); }
    CHECK(player.Finished() && !player.Playing() && std::fabs(player.Time() - 3.0) < 1e-6);
    // the world sink moves the entity named Door
    World world;
    const Entity door = world.Create();
    world.Add(door, macro::Name::From("Door"));
    world.Add(door, Transform3D{});
    Sink ws = WorldSink(world, sink);
    SequencePlayer wp(&s);
    wp.Seek(0.5f, ws);
    CHECK(std::fabs(world.Get<Transform3D>(door)->position.y - 1.0f) < 1e-5f && std::fabs(lastFov - fov.Sample(0.5f).x) < 1e-6f);
    wp.Seek(2.0f, ws);
    CHECK(std::fabs(world.Get<Transform3D>(door)->rotation.Rotate({0, 0, -1}).x + 1.0f) < 1e-3f);
    // JSON round trip
    std::string err;
    const std::string json = SaveSequenceJson(s);
    const auto back = ParseSequenceJson(json, &err);
    CHECK(back.has_value());
    if (back) {
        bool same = back->tracks.size() == s.tracks.size() && back->name == "door";
        for (float t = 0.0f; t <= 3.0f && same; t += 0.13f) {
            for (std::size_t k = 0; k < s.tracks.size(); ++k) {
                const Vec4 a = s.tracks[k].Sample(t), b = back->tracks[k].Sample(t);
                same = same && std::fabs(a.x - b.x) < 1e-4f && std::fabs(a.y - b.y) < 1e-4f && std::fabs(a.z - b.z) < 1e-4f && std::fabs(a.w - b.w) < 1e-4f;
                same = same && s.tracks[k].TextAt(t) == back->tracks[k].TextAt(t) && s.tracks[k].events.size() == back->tracks[k].events.size();
            }
        }
        CHECK(same && back->tracks[4].events[2].payload == "loud");
    }
    CHECK(!ParseSequenceJson(R"({"tracks":[{"kind":"banana"}]})", &err));
    std::printf("sequencer: step/linear/smooth/ease keys, slerped rotations, events once per crossing (loops, seeks), subtitles, world sink, JSON round trip\n");
}

/// vehicle::* (Vehicle.hpp): a sedan on flat ground settles on its springs, launches and shifts, brakes with weight
/// transfer, corners near its tyres' grip and stays upright.
void TestVehicle() {
    using namespace macro::vehicle;
    const Raycast flat = [](Vec3 from, Vec3 dir, float len, Ground& g) {
        if (dir.y >= -1e-4f) { return false; }
        const float d = -from.y / dir.y;
        if (d < 0 || d > len) { return false; }
        g.distance = d, g.normal = {0, 1, 0};
        return true;
    };
    CHECK(std::fabs(Pacejka{}.Eval(0)) < 1e-6f && Pacejka{}.PeakSlip() > 0.03f && Pacejka{}.PeakSlip() < 0.3f);
    const float dt = 1.0f / 120.0f;
    auto run = [&](Vehicle& car, RigidBody& body, const Controls& c, int steps) { for (int i = 0; i < steps; ++i) { body.Step(car.Step(body.state, c, dt, flat), dt); } };
    // at rest: static sag = quarter weight / spring rate
    Vehicle car(VehicleDesc::Sedan());
    RigidBody body;
    body.state.position = {0, 0.75f, 0};
    run(car, body, {}, 360);
    const float quarter = body.mass * 9.81f / 4.0f;
    CHECK(std::fabs(car.Wheels()[2].compression - quarter / car.Desc().wheels[2].stiffness) < 0.01f && std::fabs(body.state.velocity.y) < 0.01f);
    // launch: 0-100 km/h in a sane time, gears climb, top speed limited by drag
    Controls go;
    go.throttle = 1;
    float t100 = 0, t = 0;
    for (int i = 0; i < 120 * 40; ++i) {
        body.Step(car.Step(body.state, go, dt, flat), dt), t += dt;
        if (t100 == 0 && car.Speed() > 27.78f) { t100 = t; }
    }
    CHECK(t100 > 3.5f && t100 < 10.0f && car.Gear() >= 5 && car.Speed() * 3.6f > 180.0f && car.Speed() * 3.6f < 300.0f);
    // braking from 100 km/h: about v^2 / (2 mu g), the front loaded
    Vehicle brakeCar(VehicleDesc::Sedan());
    RigidBody bb;
    bb.state.position = {0, 0.7f, 0}, bb.state.velocity = {0, 0, -27.78f};
    brakeCar.SetRolling(27.78f);
    run(brakeCar, bb, {}, 60);
    const float z0 = bb.state.position.z;
    Controls stop;
    stop.brake = 1;
    float front = 0, rear = 0;
    for (int i = 0; i < 1200 && brakeCar.Speed() > 0.1f; ++i) {
        bb.Step(brakeCar.Step(bb.state, stop, dt, flat), dt);
        front = std::max(front, brakeCar.Wheels()[0].load), rear = std::max(rear, brakeCar.Wheels()[2].load);
    }
    const float dist = std::fabs(bb.state.position.z - z0);
    CHECK(dist > 30.0f && dist < 55.0f && front > rear * 1.3f);
    // cornering at 15 m/s, half lock: turns right, lateral acceleration within the tyres' reach, upright
    Vehicle turner(VehicleDesc::Sedan());
    RigidBody tb;
    tb.state.position = {0, 0.7f, 0}, tb.state.velocity = {0, 0, -15};
    turner.SetRolling(15);
    Controls turn;
    turn.throttle = 0.25f, turn.steer = 0.5f;
    float lateral = 0;
    Vec3 last = tb.state.velocity;
    for (int i = 0; i < 120 * 8; ++i) {
        tb.Step(turner.Step(tb.state, turn, dt, flat), dt);
        const Vec3 a = (tb.state.velocity - last) * (1.0f / dt);
        last = tb.state.velocity;
        if (i > 120 * 4) { lateral = std::max(lateral, std::sqrt(a.x * a.x + a.z * a.z)); }
    }
    CHECK(tb.state.position.x > 10.0f && tb.state.angularVelocity.y < -0.2f && lateral / 9.81f > 0.4f && lateral / 9.81f < 1.2f && tb.state.rotation.Rotate({0, 1, 0}).y > 0.98f);
    std::printf("vehicle: sag %.3f m, 0-100 km/h %.2f s, top %.0f km/h, 100-0 in %.1f m, cornering %.2f g\n", car.Wheels()[2].compression, t100, car.Speed() * 3.6f, dist, lateral / 9.81f);
}

/// aero::* (Aero.hpp): airfoil stall, standard atmosphere, a trainer that flies stably and answers its controls,
/// buoyancy that floats a half-dense box at half depth and rights it.
void TestAero() {
    using namespace macro;
    const aero::Airfoil foil;
    const auto c5 = foil.Eval(0.087f, 7), c14 = foil.Eval(0.24f, 7), c25 = foil.Eval(0.44f, 7);
    CHECK(c5.lift > 0.5f && c14.lift > c5.lift && c25.lift < c14.lift * 0.7f && c25.drag > c5.drag * 4.0f);
    CHECK(std::fabs(aero::AirDensity(0) - 1.225f) < 0.01f && std::fabs(aero::AirDensity(3000) - 0.909f) < 0.01f);
    const float dt = 1.0f / 120.0f;
    auto fly = [&](vehicle::RigidBody& b, aero::FlightModel& plane, const aero::FlightControls& c, int steps) {
        for (int i = 0; i < steps; ++i) {
            const aero::Wrench w = plane.Step({b.state.position, b.state.rotation, b.state.velocity, b.state.angularVelocity}, c);
            b.Step({w.force, w.torque}, dt);
        }
    };
    auto makePlane = [](vehicle::RigidBody& b) { b.mass = 750, b.inertia = {1500, 2400, 1100}, b.state.position = {0, 500, 0}, b.state.velocity = {0, 0, -50}; };
    // hands off for 30 s: holds together, oscillates gently (phugoid) around a trim speed
    aero::FlightModel plane = aero::FlightModel::Trainer();
    vehicle::RigidBody b;
    makePlane(b);
    aero::FlightControls cruise;
    cruise.throttle = 0.6f;
    float minAlt = 1e9f, maxAlt = -1e9f, maxPitch = 0;
    for (int i = 0; i < 30 * 120; ++i) {
        fly(b, plane, cruise, 1);
        minAlt = std::min(minAlt, b.state.position.y), maxAlt = std::max(maxAlt, b.state.position.y);
        maxPitch = std::max(maxPitch, std::fabs(std::asin(b.state.rotation.Rotate({0, 0, -1}).y)));
    }
    CHECK(minAlt > 300 && maxAlt < 700 && maxPitch < 0.35f && plane.Airspeed() > 40 && plane.Airspeed() < 90);
    // controls: roll right, pitch up, yaw right
    auto response = [&](aero::FlightControls c) { aero::FlightModel p = aero::FlightModel::Trainer(); vehicle::RigidBody r; makePlane(r); c.throttle = 0.6f; fly(r, p, c, 120); return r.state.rotation; };
    CHECK(response({.roll = 1}).Rotate({1, 0, 0}).y < -0.2f);
    CHECK(response({.pitch = 1}).Rotate({0, 0, -1}).y > 0.1f);
    CHECK(response({.yaw = 1}).Rotate({0, 0, -1}).x > 0.05f);
    // stall: slow and nose high
    aero::FlightModel slow = aero::FlightModel::Trainer();
    const Quat noseUp = Quat::Euler(0, 0.4f);
    slow.Step({{0, 100, 0}, noseUp, {0, 0, -20}, {}}, {});
    CHECK(slow.surfaces[0].stalled && !aero::FlightModel::Trainer().surfaces[0].stalled);
    // buoyancy: a 2 x 1 x 2 m box of 2 t (half water's density) floats with its middle at the surface; tilted, it rights itself
    vehicle::RigidBody boat;
    boat.mass = 2000, boat.inertia = {800, 1300, 800}, boat.state.position = {0, 1.0f, 0}, boat.state.rotation = Quat::Euler(0, 0, 0.5f);
    for (int i = 0; i < 120 * 30; ++i) {
        const aero::Wrench w = aero::Buoyancy({boat.state.position, boat.state.rotation, boat.state.velocity, boat.state.angularVelocity}, {1, 0.5f, 1}, 0.0f);
        boat.Step({w.force, w.torque}, dt);
    }
    CHECK(std::fabs(boat.state.position.y) < 0.08f && boat.state.rotation.Rotate({0, 1, 0}).y > 0.98f && boat.state.velocity.Length() < 0.05f);
    std::printf("aero: stall curve, ISA density, trainer stable 30 s (alt %.0f-%.0f m, %.0f m/s), controls answer, stall detected, box floats at %.3f m upright\n", minAlt, maxAlt, plane.Airspeed(), boat.state.position.y);
}

/// rope::Rope (Rope.hpp): a load hangs without stretching the rope, tension matches the weight below, a pendulum swings
/// at about the right period, the rope drapes over a sphere, snaps above its breaking tension, winches in.
void TestRopes() {
    using namespace macro::rope;
    const float dt = 1.0f / 60.0f;
    struct Load { Vec3 p, v; float m; };
    auto stepLoad = [&](Rope& r, Load& b) {
        r.SetBodyPoint(-1, b.p, b.v);
        r.Step(dt);
        b.v = b.v + (r.BodyForce(-1) * (1.0f / b.m) + Vec3{0, -9.81f, 0}) * dt;
        b.p = b.p + b.v * dt;
    };
    Rope hang = Rope::Between({0, 10, 0}, {0, 5, 0}, 20, 0.3f);
    hang.Pin(0, {0, 10, 0});
    hang.AttachBody(-1, 10.0f);
    Load load{{0, 5, 0}, {}, 10.0f};
    for (int i = 0; i < 600; ++i) { stepLoad(hang, load); }
    CHECK(std::fabs(hang.Length() - 5.0f) < 0.01f && std::fabs(load.p.y - 5.0f) < 0.02f);
    CHECK(std::fabs(hang.Tension(0) - 11.5f * 9.81f) < 3.0f && std::fabs(hang.Tension(19) - 10.0f * 9.81f) < 3.0f && std::fabs(hang.BodyForce(-1).y - 98.1f) < 2.0f);
    // pendulum released horizontally: period ~1.18 x the small-angle one
    Rope swing = Rope::Between({0, 10, 0}, {3, 10, 0}, 30, 0.05f);
    swing.Pin(0, {0, 10, 0});
    swing.AttachBody(-1, 5.0f);
    Load bob{{3, 10, 0}, {}, 5.0f};
    int crossings = 0;
    float t = 0, first = 0, third = 0, lastX = 3;
    for (int i = 0; i < 60 * 12; ++i) {
        stepLoad(swing, bob), t += dt;
        if ((lastX > 0) != (bob.p.x > 0)) { ++crossings; if (crossings == 1) { first = t; } if (crossings == 3) { third = t; } }
        lastX = bob.p.x;
    }
    const float period = third - first, expected = 1.18f * 2.0f * 3.14159265f * std::sqrt(3.0f / 9.81f);
    CHECK(crossings >= 3 && std::fabs(period - expected) < 0.35f && std::fabs((bob.p - Vec3{0, 10, 0}).Length() - 3.0f) < 0.03f);
    // draped over a sphere: never inside it
    Rope drape = Rope::Between({-3, 3, 0}, {3, 3, 0}, 40, 0.2f, 1.2f);
    drape.Pin(0, {-3, 3, 0}), drape.Pin(-1, {3, 3, 0});
    Collider ball;
    ball.a = {0, 2, 0}, ball.radius = 1.0f;
    for (int i = 0; i < 300; ++i) { drape.Step(dt, std::span<const Collider>(&ball, 1)); }
    float closest = 1e9f;
    for (const Vec3& p : drape.Points()) { closest = std::min(closest, (p - ball.a).Length()); }
    CHECK(closest >= ball.radius + drape.settings.radius - 1e-3f);
    // snapping under a 100 kg load rated 500 N
    Rope weak = Rope::Between({0, 10, 0}, {0, 8, 0}, 10, 0.3f);
    weak.settings.breakTension = 500.0f;
    weak.Pin(0, {0, 10, 0});
    weak.AttachBody(-1, 100.0f);
    Load heavy{{0, 8, 0}, {}, 100.0f};
    for (int i = 0; i < 60; ++i) { stepLoad(weak, heavy); }
    CHECK(weak.Broken() && heavy.p.y < 7.0f);
    // winch: reel in to 60%, the load rises
    for (int i = 0; i < 900; ++i) { hang.SetLengthScale(std::max(0.6f, 1.0f - float(i) / 300.0f)), stepLoad(hang, load); } // (a winch reels at 1 m/s)
    CHECK(std::fabs(hang.RestLength() - 3.0f) < 1e-3f && std::fabs(load.p.y - 7.0f) < 0.05f);
    std::printf("ropes: no stretch under load, tension %.1f N top / %.1f N bottom, pendulum %.2f s (expect %.2f), drape over sphere, snaps, winch\n",
                hang.Tension(0), hang.Tension(19), period, expected);
}

/// ground::SoftGround (SoftGround.hpp): a car leaves packed ruts in snow (a second pass barely deepens them), digging
/// and depositing keep volume, a pile slumps to its repose angle, the vehicle drives on it through Raycast.
void TestSoftGround() {
    using namespace macro;
    ground::SoftGround snow(120, 60, 0.1f, {-6.0f, -3.0f}, 0.0f, 0.5f, ground::Material::Snow());
    float dist = 0, grip = 0;
    Vec3 normal;
    CHECK(snow.Raycast({1, 2, 0}, {0, -1, 0}, 3, dist, normal, grip) && std::fabs(dist - 1.5f) < 1e-3f && normal.y > 0.999f && std::fabs(grip - 0.45f) < 1e-4f);
    // drive a sedan across (its wheels press the snow each step)
    vehicle::Vehicle car(vehicle::VehicleDesc::Sedan());
    vehicle::RigidBody body;
    body.state.position = {0, 1.2f, 2.0f};
    body.state.rotation = Quat::Euler(-1.5707963f, 0); // facing +x
    const vehicle::Raycast ray = [&](Vec3 from, Vec3 dir, float len, vehicle::Ground& g) { return snow.Raycast(from, dir, len, g.distance, g.normal, g.grip); };
    const float dt = 1.0f / 120.0f;
    auto drive = [&](float throttle, int steps) {
        vehicle::Controls c;
        c.throttle = throttle;
        for (int i = 0; i < steps; ++i) {
            body.Step(car.Step(body.state, c, dt, ray), dt);
            for (const vehicle::WheelState& w : car.Wheels()) { if (w.contact) { snow.Touch(w.contactPoint, 0.12f, w.load); } }
        }
    };
    body.state.position = {-4.5f, 1.2f, 0.0f};
    drive(0.0f, 120);
    drive(0.35f, 240);
    const float wheelZ = 0.775f, rutX = -3.2f; // (where the front wheels stood and set off)
    const float rut = snow.HeightAt(rutX, wheelZ), untouched = snow.HeightAt(rutX, -2.5f);
    CHECK(untouched == 0.5f && rut < 0.47f && snow.CompactionAt(rutX, wheelZ) > 0.1f && snow.GripAt(rutX, wheelZ) < snow.GripAt(rutX, -2.5f));
    const auto dirty = snow.TakeDirty();
    CHECK(dirty.x1 >= dirty.x0 && snow.TakeDirty().x1 < 0);
    // a second wheel at the same load over the rut: barely deeper
    const float before = snow.HeightAt(rutX, wheelZ);
    snow.Touch({rutX, before, wheelZ}, 0.12f, car.Wheels()[0].load);
    CHECK(before - snow.HeightAt(rutX, wheelZ) < 0.01f);
    // dig + deposit keep the volume; a pile slumps to the repose angle
    ground::SoftGround sand(80, 80, 0.1f, {0, 0}, 0.0f, 0.3f, ground::Material::Sand());
    const float v0 = sand.Volume();
    const float dug = sand.Dig({2, 2}, 0.6f, 0.25f);
    sand.Deposit({5, 5}, 0.25f, dug);
    CHECK(dug > 0.05f && std::fabs(sand.Volume() - v0) < 1e-3f);
    sand.Deposit({4, 4}, 0.2f, 0.4f);
    const float v1 = sand.Volume();
    for (int i = 0; i < 400; ++i) { sand.Relax(); }
    float steepest = 0;
    for (int z = 1; z < 79; ++z) { for (int x = 1; x < 79; ++x) { steepest = std::max(steepest, std::fabs(sand.CellHeight(x + 1, z) - sand.CellHeight(x, z)) / 0.1f); } }
    CHECK(std::fabs(sand.Volume() - v1) < 1e-3f && steepest < std::tan(sand.material.reposeAngle) * 1.25f);
    std::printf("soft ground: car at x %.1f, ruts %.3f m deep in snow (packed %.2f, grip %.2f vs %.2f), dig/deposit volume kept, pile slumps to %.2f (repose %.2f)\n",
                body.state.position.x, untouched - rut, snow.CompactionAt(rutX, wheelZ), snow.GripAt(rutX, wheelZ), snow.GripAt(rutX, -2.5f), steepest, std::tan(sand.material.reposeAngle));
}

/// LZ4 + packs (Pack.hpp): round trips on awkward data, a corrupted stream never overruns, packs mount, detect damage,
/// read from a file, and stack as base < DLC (owned only) < patch < mod.
void TestPacks() {
    std::uint32_t seed = 99;
    auto rnd = [&]() { seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5; return seed; };
    std::vector<std::vector<std::uint8_t>> samples = {{}, {1}, std::vector<std::uint8_t>(12, 7), std::vector<std::uint8_t>(100000, 0)};
    std::string text;
    for (int i = 0; i < 4000; ++i) { text += "the quick brown fox " + std::to_string(i % 37) + " "; }
    samples.push_back({text.begin(), text.end()});
    std::vector<std::uint8_t> noise(50000);
    for (auto& b : noise) { b = std::uint8_t(rnd()); }
    samples.push_back(noise);
    std::vector<std::uint8_t> mixed;
    for (int i = 0; i < 3000; ++i) { const int run = int(rnd() % 40); for (int k = 0; k < run; ++k) { mixed.push_back(std::uint8_t(i % 3 ? k : rnd())); } }
    samples.push_back(mixed);
    bool roundTrips = true;
    std::size_t textPacked = 0;
    for (const auto& s : samples) {
        const auto packed = lz4::Compress(s);
        const auto back = lz4::Decompress(packed, s.size());
        roundTrips = roundTrips && back && *back == s;
        if (s.size() == text.size()) { textPacked = packed.size(); }
    }
    CHECK(roundTrips && textPacked < text.size() / 4 && lz4::Compress(samples[3]).size() < 500);
    // damaged streams: never crash, mostly refused
    const auto good = lz4::Compress(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    int refused = 0;
    for (int t = 0; t < 2000; ++t) {
        auto bad = good;
        for (int k = 0; k < 3; ++k) { bad[rnd() % bad.size()] = std::uint8_t(rnd()); }
        if (rnd() % 4 == 0) { bad.resize(rnd() % bad.size()); }
        const auto r = lz4::Decompress(bad, text.size());
        if (!r) { ++refused; } else { CHECK(r->size() == text.size()); }
    }
    CHECK(refused > 1500);
    // a pack: entries back exactly, listing, compression kept only when it helps
    PackWriter w;
    w.Add("data/levels/one.json", text);
    w.Add("data/noise.bin", noise);
    w.Add("readme.txt", std::string_view("hello"));
    std::vector<std::uint8_t> file = w.Finish();
    std::string err;
    auto pack = PackMount::Open(file, nullptr, &err);
    CHECK(pack && pack->Count() == 3 && !pack->Signed() && !pack->Encrypted());
    if (!pack) { return; }
    auto rd = pack->Read("data/levels/one.json");
    CHECK(rd && rd->size() == text.size() && std::memcmp(rd->data(), text.data(), text.size()) == 0 && pack->Exists("readme.txt") && !pack->Exists("nope"));
    CHECK(pack->List("data").size() == 2 && pack->List("").size() == 3 && file.size() < text.size() / 3 + noise.size() + 1000);
    // a flipped byte in an entry: that entry refuses to read, the rest still do
    auto damaged = file;
    damaged[40] ^= 0x5a;
    auto dpack = PackMount::Open(damaged, nullptr, &err);
    CHECK(dpack && (!dpack->Read("data/levels/one.json") || !dpack->Read("data/noise.bin")) && dpack->Read("readme.txt"));
    CHECK(!PackMount::Open({1, 2, 3}, nullptr, &err) && !PackMount::Open(std::vector<std::uint8_t>(file.begin(), file.begin() + 40), nullptr, &err));
    // from a file on disk
    const std::string path = "user/test-pack.mpak";
    std::filesystem::create_directories("user");
    if (std::FILE* f = OpenFileUtf8(path, "wb")) { std::fwrite(file.data(), 1, file.size(), f); std::fclose(f); }
    auto fpack = PackMount::OpenFile(path, nullptr, &err);
    CHECK(fpack && fpack->Read("readme.txt") && fpack->Read("readme.txt")->size() == 5);
    fpack.reset();
    std::filesystem::remove(path);
    // layers: the mod wins over the patch over the DLC over the base; unowned DLC left out
    auto packOf = [](std::string_view name, std::string_view body) { PackWriter pw; pw.Add(std::string(name), body); pw.Add("only/" + std::string(body) + ".txt", body); return PackMount::Open(pw.Finish()); };
    std::vector<ContentLayer> layers;
    layers.push_back({ContentLayer::Kind::Mod, "", packOf("shared.txt", "mod")});
    layers.push_back({ContentLayer::Kind::Base, "", packOf("shared.txt", "base")});
    layers.push_back({ContentLayer::Kind::Dlc, "dlc.islands", packOf("shared.txt", "islands")});
    layers.push_back({ContentLayer::Kind::Dlc, "dlc.space", packOf("shared.txt", "space")});
    layers.push_back({ContentLayer::Kind::Patch, "", packOf("shared.txt", "patch")});
    FixedEntitlements owned({"dlc.islands"});
    std::vector<std::string> skipped;
    auto overlay = BuildContentOverlay(std::move(layers), &owned, &skipped);
    auto shared = overlay ? overlay->Read("shared.txt") : std::nullopt;
    CHECK(shared && std::string(reinterpret_cast<const char*>(shared->data()), shared->size()) == "mod");
    CHECK(overlay->Exists("only/islands.txt") && !overlay->Exists("only/space.txt") && overlay->Exists("only/base.txt") && skipped == std::vector<std::string>{"dlc.space"});
    std::printf("packs: lz4 round trips (text %zu -> %zu bytes), %d/2000 damaged streams refused, mount/list/damage/file, base < DLC (owned) < patch < mod\n", text.size(), textPacked, refused);
}

/// access::* (Accessibility.hpp): colour-vision simulation and correction, the safe palette, WCAG contrast, the
/// high-contrast imui style.
void TestAccessibility() {
    using namespace macro::access;
    auto dist = [](Color a, Color b) { return std::sqrt((a.r - b.r) * (a.r - b.r) + (a.g - b.g) * (a.g - b.g) + (a.b - b.b) * (a.b - b.b)); };
    const Color red = Color::FromRGBA8(220, 50, 40), green = Color::FromRGBA8(60, 170, 50);
    const float normal = dist(red, green);
    const float deutan = dist(Simulate(red, ColorVision::Deutan), Simulate(green, ColorVision::Deutan));
    const float corrected = dist(Simulate(Daltonize(red, ColorVision::Deutan), ColorVision::Deutan), Simulate(Daltonize(green, ColorVision::Deutan), ColorVision::Deutan));
    CHECK(deutan < normal * 0.6f && corrected > deutan * 1.2f);
    const Color grey = Color::FromRGBA8(128, 128, 128);
    CHECK(dist(Simulate(grey, ColorVision::Protan), grey) < 0.01f && dist(Simulate(red, ColorVision::Deutan, 0.0f), red) < 1e-4f); // greys stay grey; severity 0 = no change
    const Color a = Simulate(red, ColorVision::Achromat);
    CHECK(std::fabs(a.r - a.g) < 1e-4f && std::fabs(a.g - a.b) < 1e-4f);
    // Okabe-Ito stays distinguishable (except near-pairs the palette documents) under all three deficiencies
    float worst = 1e9f;
    for (ColorVision v : {ColorVision::Protan, ColorVision::Deutan, ColorVision::Tritan}) {
        const auto pal = SafePalette();
        for (std::size_t i = 0; i < pal.size(); ++i) { for (std::size_t j = i + 1; j < pal.size(); ++j) { worst = std::min(worst, dist(Simulate(pal[i], v), Simulate(pal[j], v))); } }
    }
    CHECK(SafePalette().size() == 8 && worst > 0.05f);
    // contrast
    CHECK(std::fabs(ContrastRatio({1, 1, 1, 1}, {0, 0, 0, 1}) - 21.0f) < 0.01f && std::fabs(ContrastRatio(grey, grey) - 1.0f) < 1e-5f);
    const Color dim{0.35f, 0.35f, 0.4f, 1}, panel{0.11f, 0.12f, 0.14f, 1};
    const Color fixed = EnsureContrast(dim, panel, 4.5f);
    CHECK(ContrastRatio(dim, panel) < 4.5f && ContrastRatio(fixed, panel) >= 4.5f && ContrastRatio(fixed, panel) < 4.8f);
    CHECK(ContrastRatio(EnsureContrast(Color{0.8f, 0.8f, 0.8f, 1}, Color{1, 1, 1, 1}, 7.0f), Color{1, 1, 1, 1}) >= 7.0f); // (darkens on light)
    const imui::Style hc = imui::HighContrastStyle();
    CHECK(ContrastRatio(hc.text, hc.window) >= 7.0f && ContrastRatio(hc.textDim, hc.window) >= 7.0f && ContrastRatio(hc.accent, hc.window) >= 7.0f);
    CHECK(imui::ScaledStyle(hc, 1.5f).fontSize == hc.fontSize * 1.5f && FilterGlsl(ColorVision::Deutan, 1.0f, true).find("macroColorFilter") != std::string::npos);
    ImageRgba8 img;
    img.width = 2, img.height = 1, img.rgba = {220, 50, 40, 255, 60, 170, 50, 255};
    SimulateImage(img, ColorVision::Deutan);
    CHECK(std::abs(int(img.rgba[0]) - int(img.rgba[4])) < 60 && img.rgba[3] == 255);
    std::printf("accessibility: deutan red/green %.2f -> %.2f apart, corrected %.2f; Okabe-Ito min %.2f; WCAG contrast + EnsureContrast; high-contrast style\n", normal, deutan, corrected, worst);
}

void TestProjectiles() {
    using namespace macro::ballistics;
    const float dt = 1.0f / 240.0f;
    std::vector<Impact> hits;
    auto fly = [&](ProjectileSystem& s, double seconds, double start = 0.0) {
        for (int i = 0; i < int(seconds * 240.0 + 0.5); ++i) { s.Step(start + double(i) * dt, dt, hits); }
    };
    { // vacuum: x = v t, y = -g t^2 / 2 (midpoint integration is exact for constant acceleration)
        ProjectileSystem s;
        s.ammo.push_back({0.0f});
        s.Spawn(0.0, {0, 0, 0}, {100, 0, 0}, 0, 1);
        fly(s, 1.0);
        CHECK(s.Count() == 1 && std::fabs(s.X()[0] - 100.0f) < 1e-3f && std::fabs(s.Y()[0] + 4.903325f) < 2e-3f);
    }
    CHECK(DragCoefficient(DragModel::G7, 0.0f) == 0.1198f && DragCoefficient(DragModel::G7, 1.05f) > 0.40f && DragCoefficient(DragModel::G1, 1.4f) > 0.66f);
    Atmosphere std;
    CHECK(std::fabs(std.Density() - 1.225f) < 0.002f && std::fabs(std.SpeedOfSound() - 340.3f) < 0.5f);
    Atmosphere humid = std;
    humid.humidity = 1.0f, humid.temperatureK = 303.15f;
    Atmosphere dryWarm = humid;
    dryWarm.humidity = 0.0f;
    CHECK(humid.Density() < dryWarm.Density()); // (water vapour is lighter)
    // M855 (G7 BC 0.151) at 940 m/s, level: speed at 300 m; cold dense air slows it more
    auto at300 = [&](Atmosphere air, Vec3 wind, float& drift, double& time) {
        ProjectileSystem s;
        s.ammo.push_back({0.151f, DragModel::G7});
        air.wind = wind;
        s.atmosphere = air;
        s.gravity = {};
        s.Spawn(0.0, {0, 0, 0}, {940, 0, 0}, 0, 1);
        Vec3 pPrev{}, vPrev{};
        double t = 0;
        while (s.X()[0] < 300.0f && t < 3.0) {
            pPrev = {s.X()[0], s.Y()[0], s.Z()[0]};
            s.Step(t, dt, hits);
            t += dt;
            vPrev = (Vec3{s.X()[0], s.Y()[0], s.Z()[0]} - pPrev) * (1.0f / dt);
        }
        drift = s.Z()[0], time = t;
        return vPrev.Length();
    };
    float drift = 0;
    double time = 0;
    const float v300 = at300(std, {}, drift, time);
    Atmosphere cold = std;
    cold.temperatureK = 253.15f, cold.pressurePa = 103000;
    float d2 = 0, dw = 0;
    double t2 = 0, tw = 0;
    const float vCold = at300(cold, {}, d2, t2);
    const float vWind = at300(std, {0, 0, 5}, dw, tw); // 5 m/s from the left
    CHECK(std::fabs(vWind - v300) < 5.0f); // (a crosswind barely changes the speed)
    std::printf("ballistics: M855 at 300 m %.0f m/s after %.3f s (cold dense air %.0f), 5 m/s crosswind drift %.3f m\n", v300, time, vCold, dw);
    CHECK(v300 > 600 && v300 < 720 && vCold < v300 && dw > 0.05f && dw < 0.6f);
    { // sub-tick spawns: half a step later = half a step behind
        ProjectileSystem s;
        s.ammo.push_back({0.0f});
        s.gravity = {};
        s.Spawn(0.0, {0, 0, 0}, {100, 0, 0}, 0, 1);
        s.Spawn(dt * 0.5, {0, 0, 1}, {100, 0, 0}, 0, 1);
        fly(s, 0.1);
        const float a = s.Z()[0] == 0.0f ? s.X()[0] : s.X()[1], b = s.Z()[0] == 0.0f ? s.X()[1] : s.X()[0];
        CHECK(std::fabs((a - b) - 100.0f * dt * 0.5f) < 1e-3f);
    }
    // terrain (flat at 0, 64 x 64 cells of 2 m), a wall box at x 50, a capsule at x 30
    std::vector<float> ground(64 * 64, 0.0f);
    Heightfield hf{64, 64, 2.0f, {-10, -64}, ground};
    std::vector<Aabb> boxes = {{{50, -1, -5}, {52, 10, 5}}};
    Bvh bvh;
    bvh.Build(boxes);
    {
        ProjectileSystem s;
        s.ammo.push_back({0.0f});
        s.terrain = &hf, s.world = &bvh, s.worldBoxes = boxes;
        hits.clear();
        s.Spawn(0.0, {0, 2, 0}, {100, -20, 0}, 0, 7);  // down onto the ground short of the wall
        s.Spawn(0.0, {0, 2, 3}, {300, 0, 0}, 0, 8);    // into the wall
        fly(s, 1.0);
        bool ground1 = false, wall = false;
        for (const Impact& h : hits) {
            if (h.owner == 7) { ground1 = h.what == Impact::What::Terrain && std::fabs(h.point.y) < 1e-3f && h.point.x > 5 && h.point.x < 15; }
            if (h.owner == 8) { wall = h.what == Impact::What::World && h.id == 0 && std::fabs(h.point.x - 50.0f) < 1e-2f; }
        }
        CHECK(ground1 && wall && s.Count() == 0);
    }
    { // lag compensation: a player crossing at x 30 moved 1.5 m in the last 100 ms; a shooter 100 ms behind hits the old place
        HitboxHistory history;
        for (int f = 0; f <= 24; ++f) {
            const double t = f / 240.0 - 0.1 + 0.1; // 0 .. 0.1 s
            const float z = -1.5f + 15.0f * float(t);
            const Capsule c{{30, 0, z}, {30, 1.8f, z}, 0.3f, 42};
            history.Record(t, std::span<const Capsule>(&c, 1));
        }
        auto shoot = [&](float delay) {
            ProjectileSystem s;
            s.ammo.push_back({0.0f});
            s.gravity = {};
            s.hitboxes = &history;
            hits.clear();
            s.Spawn(0.1, {0, 1, -1.0f}, {900, 0, 0}, 0, 1, delay); // (where the player was 100 ms before it got there)
            for (int i = 0; i < 30; ++i) { s.Step(0.1 + i * dt, dt, hits); }
            return !hits.empty() && hits[0].what == Impact::What::Hitbox && hits[0].id == 42;
        };
        CHECK(shoot(0.1f) && !shoot(0.0f));
        float tc = 0;
        CHECK(SegmentCapsule({0, 0, 0}, {10, 0, 0}, {{5, -1, 0}, {5, 1, 0}, 0.5f, 1}, tc) && std::fabs(tc - 0.45f) < 1e-3f);
    }
    { // the benchmark: 7,500 shots, 240 Hz, terrain + 1,000 boxes + 2,000 capsules
        std::vector<float> hills(256 * 256);
        for (int z = 0; z < 256; ++z) { for (int x = 0; x < 256; ++x) { hills[std::size_t(z * 256 + x)] = 3.0f * std::sin(x * 0.05f) * std::cos(z * 0.07f) - 5.0f; } }
        Heightfield big{256, 256, 4.0f, {-512, -512}, hills};
        std::vector<Aabb> crates;
        std::uint32_t seed = 9;
        auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f; };
        for (int i = 0; i < 1000; ++i) { const Vec3 c{rnd() * 1000 - 500, 0, rnd() * 1000 - 500}; crates.push_back({c - Vec3{2, 0, 2}, c + Vec3{2, 3, 2}}); }
        Bvh world;
        world.Build(crates);
        std::vector<Capsule> players;
        for (int i = 0; i < 2000; ++i) { const Vec3 c{rnd() * 1000 - 500, 0, rnd() * 1000 - 500}; players.push_back({c, c + Vec3{0, 1.6f, 0}, 0.25f, std::uint32_t(i)}); }
        HitboxHistory history;
        history.Record(0.0, players);
        ProjectileSystem s;
        s.ammo.push_back({0.151f});
        s.terrain = &big, s.world = &world, s.worldBoxes = crates, s.hitboxes = &history;
        for (int i = 0; i < 7500; ++i) {
            const float a = rnd() * 6.2831853f;
            s.Spawn(0.0, {rnd() * 800 - 400, 1.5f, rnd() * 800 - 400}, {std::cos(a) * 900, rnd() * 20 - 5, std::sin(a) * 900}, 0, 1, float(int(rnd() * 4)) * 0.03f);
        }
        hits.clear();
        std::size_t steps = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 240; ++i) { steps += s.Count(); s.Step(i * dt, dt, hits); }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("ballistics bench: %zu shot-steps in %.1f ms = %.0f ns each (%zu impacts, %zu still flying)\n", steps, ms, ms * 1e6 / double(std::max<std::size_t>(steps, 1)), hits.size(), s.Count());
        CHECK(steps > 100000 && !hits.empty());
    }
}

static void TestGltfMeshopt() {
    const float pos[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const unsigned idx[6] = {0, 1, 2, 2, 1, 3};
    std::vector<unsigned char> vb(meshopt_encodeVertexBufferBound(4, 12)), ib(meshopt_encodeIndexBufferBound(6, 4));
    vb.resize(meshopt_encodeVertexBuffer(vb.data(), vb.size(), pos, 4, 12));
    ib.resize(meshopt_encodeIndexBuffer(ib.data(), ib.size(), idx, 6));
    std::vector<unsigned char> buf(vb);
    buf.insert(buf.end(), ib.begin(), ib.end());
    static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b64;
    for (std::size_t i = 0; i < buf.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, buf.size() - i);
        std::uint32_t v = std::uint32_t(buf[i]) << 16;
        if (n > 1) { v |= std::uint32_t(buf[i + 1]) << 8; }
        if (n > 2) { v |= buf[i + 2]; }
        b64 += kB64[(v >> 18) & 63], b64 += kB64[(v >> 12) & 63], b64 += n > 1 ? kB64[(v >> 6) & 63] : '=', b64 += n > 2 ? kB64[v & 63] : '=';
    }
    const std::string text = R"({"asset":{"version":"2.0"},"extensionsUsed":["EXT_meshopt_compression"],"extensionsRequired":["EXT_meshopt_compression"],
 "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
 "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],
 "buffers":[{"byteLength":)" + std::to_string(buf.size()) + R"(,"uri":"data:application/octet-stream;base64,)" + b64 + R"("},
            {"byteLength":72,"extensions":{"EXT_meshopt_compression":{"fallback":true}}}],
 "bufferViews":[{"buffer":1,"byteOffset":0,"byteLength":48,"byteStride":12,"extensions":{"EXT_meshopt_compression":{"buffer":0,"byteOffset":0,"byteLength":)" +
                             std::to_string(vb.size()) + R"(,"byteStride":12,"count":4,"mode":"ATTRIBUTES"}}},
                {"buffer":1,"byteOffset":48,"byteLength":24,"extensions":{"EXT_meshopt_compression":{"buffer":0,"byteOffset":)" + std::to_string(vb.size()) +
                             R"(,"byteLength":)" + std::to_string(ib.size()) + R"(,"byteStride":4,"count":6,"mode":"TRIANGLES"}}}],
 "accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5125,"count":6,"type":"SCALAR"}]})";
    gltf::Model m;
    std::string error;
    const bool ok = gltf::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, [](std::string_view) { return std::optional<ByteBuffer>(); }, m, &error);
    CHECK(ok && error.empty() && m.warnings.empty());
    if (!ok) { std::printf("gltf meshopt: %s\n", error.c_str()); return; }
    const auto& p = m.meshes[0].primitives[0];
    CHECK(p.positions.size() == 4 && p.positions[3].x == 1.0f && p.positions[3].y == 1.0f && p.indices.size() == 6 && p.indices[5] == 3 && p.indices[3] == 2);
    // EXT_mesh_gpu_instancing on the same mesh: 2 copies, moved by +x 5 and scaled by 2 (positions reuse accessor 0).
    std::string inst = text;
    inst.replace(inst.find(R"("nodes":[{"mesh":0}])"), 20, R"("nodes":[{"mesh":0,"extensions":{"EXT_mesh_gpu_instancing":{"attributes":{"TRANSLATION":0,"SCALE":0}}}}])");
    gltf::Model mi;
    CHECK(gltf::Load({reinterpret_cast<const std::byte*>(inst.data()), inst.size()}, [](std::string_view) { return std::optional<ByteBuffer>(); }, mi, &error));
    CHECK(mi.nodes.size() == 1 && mi.nodes[0].instances.size() == 4 && mi.nodes[0].instances[3].TransformPoint({1, 0, 0}).x == 2.0f);
    std::printf("gltf meshopt: %zu vertices, %zu indices decoded (%zu compressed bytes)\n", p.positions.size(), p.indices.size(), buf.size());
    // A corrupt stream is an error, not a crash.
    std::string bad = text;
    bad.replace(bad.find("base64,") + 7, 8, "AAAAAAAA");
    gltf::Model m2;
    CHECK(!gltf::Load({reinterpret_cast<const std::byte*>(bad.data()), bad.size()}, [](std::string_view) { return std::optional<ByteBuffer>(); }, m2, &error));
}

/// KHR_draco_mesh_compression: a 2x2 grid of quads (8 triangles, positions 14-bit, UVs 12-bit) made with Draco's
/// encoder here (/tmp tool, not part of the engine), stored as base64.
static void TestGltfDraco() {
    const std::string b64 = "RFJBQ08CAgEBAAAAGAgBCAAAA/////8CiEABAQAC/wAAAAAAAQAJAwAAAgEDCQIAAQIBAQEADwNVBS+tOgSxiMCA6/8BAAAAAOj/AQD/HwAAAAAA/x8A6P/7fwAAAPD/AYD/HwAAAACA/h8A+P8BAAAAAPD/AYD/v/8HANL/AwAAAADw/wMA/j8AAAAAAP8/AND///8AAADw/wMA/z8AAAAAAP8/APD/AwAAAADw/wMA////DwAAAAAAAP8/AAAAAAAAAAAAAAAAAAAAAABADgEBAQANA1UFJ606BLGIwID3PwAAQP/7PwAAgP/3f/8DgP//PwAAQP//PwAAgP//f//X/wAAAP/v/wAAAP/f//8PAP///wAAAP///wAAAP////8PAAAAAP8PAAAAAAAAAAAAAAAAgD8M";
    const std::string text = R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_draco_mesh_compression"],"extensionsRequired":["KHR_draco_mesh_compression"],
 "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
 "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,
   "extensions":{"KHR_draco_mesh_compression":{"bufferView":0,"attributes":{"POSITION":0,"TEXCOORD_0":1}}}}]}],
 "buffers":[{"byteLength":312,"uri":"data:application/octet-stream;base64,)" + b64 + R"("}],
 "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":312}],
 "accessors":[{"componentType":5126,"count":24,"type":"VEC3","min":[0,0,0],"max":[2,2,0]},{"componentType":5126,"count":24,"type":"VEC2"},
              {"componentType":5123,"count":24,"type":"SCALAR"}]})";
    gltf::Model m;
    std::string error;
    const bool ok = gltf::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, [](std::string_view) { return std::optional<ByteBuffer>(); }, m, &error);
    CHECK(ok && m.warnings.empty());
    if (!ok) { std::printf("gltf draco: %s\n", error.c_str()); return; }
    const auto& p = m.meshes[0].primitives[0];
    float worst = 0;
    for (std::size_t i = 0; i < p.positions.size() && i < p.uv0.size(); ++i) { // UV = position / 2 by construction
        worst = std::max({worst, std::fabs(p.uv0[i].x - p.positions[i].x * 0.5f), std::fabs(p.uv0[i].y - p.positions[i].y * 0.5f)});
    }
    float area = 0; // the 8 triangles cover the 2x2 square once
    for (std::size_t t = 0; t + 2 < p.indices.size(); t += 3) {
        const Vec3 a = p.positions[p.indices[t]], b = p.positions[p.indices[t + 1]], c = p.positions[p.indices[t + 2]];
        area += 0.5f * std::fabs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y));
    }
    CHECK(p.positions.size() == 24 && p.indices.size() == 24 && worst < 1e-3f && std::fabs(area - 4.0f) < 1e-3f);
    std::printf("gltf draco: %zu points, %zu triangles, uv error %.5f, area %.4f\n", p.positions.size(), p.indices.size() / 3, worst, area);
    std::string bad = text; // corrupt stream: an error, not a crash
    bad.replace(bad.find("base64,") + 30, 12, "AAAAAAAAAAAA");
    gltf::Model m2;
    CHECK(!gltf::Load({reinterpret_cast<const std::byte*>(bad.data()), bad.size()}, [](std::string_view) { return std::optional<ByteBuffer>(); }, m2, &error));
}

static void TestDialogue() {
    const char* script = R"(title: Start
tags: intro
---
<<declare $name = "traveller">>
Ada: Hello, {$name}! #line:greet
// a comment
Narration without a speaker.
<<set $coins to 2 + 3 * 2>>
<<if $coins > 8>>
    Ada: Rich!
<<elseif $coins == 9>>
    Ada: Never.
<<else>>
    Ada: You have {$coins} coins.
<<endif>>
-> Buy a map <<if $coins >= 5>> #shop
    <<set $coins to $coins - 5>>
    <<show map "big map">>
-> Buy a castle <<if $coins >= 100>>
    Ada: Ha.
-> Leave
    <<jump End>>
Ada: Left with {$coins}.
===
title: End
---
Ada: Goodbye{visited("Start") ? "" : "?"}
===
)";
    DialogueRunner d;
    const bool loaded = d.Load(script, "test.yarn");
    CHECK(!loaded); // (?: is not Yarn: the error is reported with file and line)
    CHECK(!d.Errors().empty() && d.Errors()[0].find("test.yarn:") == 0);
    DialogueRunner r;
    std::string fixed = script;
    const std::string bad = R"({visited("Start") ? "" : "?"})";
    fixed.replace(fixed.find(bad), bad.size(), R"(, visits {visited_count("Start")})");
    CHECK(r.Load(fixed, "test.yarn"));
    for (const auto& e : r.Errors()) { std::printf("  dialogue error: %s\n", e.c_str()); }
    CHECK(r.Start("Start"));
    DialogueEvent e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Line && e.speaker == "Ada" && e.text == "Hello, traveller!" && e.tags.size() == 1 && e.tags[0] == "line:greet");
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Line && e.speaker.empty() && e.text == "Narration without a speaker.");
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Line && e.text == "You have 8 coins.");
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Options && e.options.size() == 3 && e.options[0].available && !e.options[1].available && e.options[0].tags.size() == 1);
    CHECK(!r.Choose(1)); // unavailable
    CHECK(r.Choose(0));
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Command && e.command == "show" && e.arguments.size() == 2 && e.arguments[1] == "big map");
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Line && e.text == "Left with 3.");
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::End && !r.Running());
    // The other path: Leave jumps to End.
    CHECK(r.Start("Start"));
    for (int i = 0; i < 3; ++i) { r.Next(); }
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Options && r.Choose(2));
    e = r.Next();
    CHECK(e.kind == DialogueEvent::Kind::Line && e.text == "Goodbye, visits 2");
    CHECK(r.Next().kind == DialogueEvent::Kind::End && r.VisitCount("End") == 1);
    std::printf("dialogue: ok (%zu nodes)\n", r.Nodes().size());
}

static void TestGltf() {
    // Buffer: 3 positions (36 B), 3 u16 indices (6 B + 2 pad), sparse: 1 u16 index (2 B + 2 pad) + 1 vec3 (12 B),
    // animation: 2 times (8 B) + 2 vec3 (24 B), inverse bind: 1 mat4 (64 B).
    std::vector<std::byte> buf;
    auto put = [&](const void* p, std::size_t n) { const auto* b = static_cast<const std::byte*>(p); buf.insert(buf.end(), b, b + n); };
    const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const std::uint16_t idx[4] = {0, 1, 2, 0};
    const std::uint16_t sparseIdx[2] = {2, 0};
    const float sparseVal[3] = {0, 3, 0};
    const float times[2] = {0, 1}, moves[6] = {1, 0, 0, 1, 2, 0};
    const Mat4 ibm = Mat4::Translation({-1, 0, 0});
    put(pos, 36), put(idx, 8), put(sparseIdx, 4), put(sparseVal, 12), put(times, 8), put(moves, 24), put(ibm.Data(), 64);
    static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b64;
    for (std::size_t i = 0; i < buf.size(); i += 3) {
        std::uint32_t v = std::uint32_t(buf[i]) << 16;
        if (i + 1 < buf.size()) { v |= std::uint32_t(buf[i + 1]) << 8; }
        if (i + 2 < buf.size()) { v |= std::uint32_t(buf[i + 2]); }
        b64 += kB64[(v >> 18) & 63], b64 += kB64[(v >> 12) & 63];
        b64 += i + 1 < buf.size() ? kB64[(v >> 6) & 63] : '=';
        b64 += i + 2 < buf.size() ? kB64[v & 63] : '=';
    }
    auto json = [&](const std::string& bufferUri) {
        return R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
 "nodes":[{"name":"root","translation":[1,0,0],"children":[1]},{"name":"tri","mesh":0,"skin":0,"rotation":[0,0.7071068,0,0.7071068]}],
 "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],
 "skins":[{"joints":[0],"inverseBindMatrices":5}],
 "animations":[{"channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}],"samplers":[{"input":3,"output":4}]}],
 "buffers":[{"byteLength":)" + std::to_string(buf.size()) + bufferUri + R"(}],
 "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6},
   {"buffer":0,"byteOffset":44,"byteLength":2},{"buffer":0,"byteOffset":48,"byteLength":12},
   {"buffer":0,"byteOffset":60,"byteLength":8},{"buffer":0,"byteOffset":68,"byteLength":24},{"buffer":0,"byteOffset":92,"byteLength":64}],
 "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",
     "sparse":{"count":1,"indices":{"bufferView":2,"componentType":5123},"values":{"bufferView":3}}},
   {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
   {"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR"},{"bufferView":5,"componentType":5126,"count":2,"type":"VEC3"},
   {"bufferView":6,"componentType":5126,"count":1,"type":"MAT4"}]})";
    };
    auto check = [&](const gltf::Model& m) {
        CHECK(m.meshes.size() == 1 && m.meshes[0].primitives[0].indices.size() == 3);
        const auto& p = m.meshes[0].primitives[0];
        CHECK(p.positions[2] == (Vec3{0, 3, 0}) && p.positions[1] == (Vec3{1, 0, 0})); // sparse replaced vertex 2
        CHECK(m.nodes[1].parent == 0 && m.roots.size() == 1);
        const Vec3 w = m.nodes[1].world.TransformPoint({1, 0, 0}); // rotated 90 degrees about Y, then moved +1 X
        CHECK(std::fabs(w.x - 1) < 1e-5f && std::fabs(w.z + 1) < 1e-5f);
        CHECK(m.animations.size() == 1 && m.animations[0].duration == 1.0f);
    };
    gltf::Model model;
    std::string error;
    const std::string text = json(R"(,"uri":"data:application/octet-stream;base64,)" + b64 + "\"");
    CHECK(gltf::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, {}, model, &error));
    CHECK(error.empty());
    check(model);
    gltf::Animate(model, model.animations[0], 0.5f);
    gltf::UpdateWorld(model);
    CHECK(model.nodes[0].translation == (Vec3{1, 1, 0}));
    std::vector<Mat4> joints;
    gltf::SkinMatrices(model, 0, model.nodes[1].world, joints);
    CHECK(joints.size() == 1);
    // GLB: header + JSON chunk + BIN chunk (each padded to 4 bytes).
    std::string glbJson = json("");
    while (glbJson.size() % 4) { glbJson += ' '; }
    std::vector<std::byte> bin = buf;
    while (bin.size() % 4) { bin.push_back(std::byte{0}); }
    std::vector<std::byte> glb(12);
    auto u32 = [&](std::uint32_t v) { put(&v, 4); };
    buf.swap(glb);
    std::memcpy(buf.data(), "glTF", 4);
    const std::uint32_t version = 2, total = std::uint32_t(12 + 8 + glbJson.size() + 8 + bin.size());
    std::memcpy(buf.data() + 4, &version, 4), std::memcpy(buf.data() + 8, &total, 4);
    u32(std::uint32_t(glbJson.size())), u32(0x4E4F534A), put(glbJson.data(), glbJson.size());
    u32(std::uint32_t(bin.size())), u32(0x004E4942), put(bin.data(), bin.size());
    gltf::Model fromGlb;
    CHECK(gltf::Load(buf, {}, fromGlb, &error));
    check(fromGlb);
    // Broken files fail with a message instead of crashing.
    for (const char* bad : {"{}", R"({"asset":{"version":"1.0"}})", R"({"asset":{"version":"2.0"},"nodes":[{"children":[0]}]})",
                            R"({"asset":{"version":"2.0"},"nodes":[{"children":[1]},{"children":[0]}]})",
                            R"({"asset":{"version":"2.0"},"extensionsRequired":["EXT_not_a_real_extension"]})"}) {
        gltf::Model m;
        CHECK(!gltf::Load({reinterpret_cast<const std::byte*>(bad), std::strlen(bad)}, {}, m, &error) && !error.empty());
    }
    std::printf("gltf: data URI + GLB, sparse, hierarchy, animation, skin; 5 broken files rejected\n");
}

// Text editing: caret moves (chars, words, UTF-8), selection, clipboard, undo coalescing, limits, multi-line.
static void TestTextEdit() {
    {   // non-text keys delivered as characters (macOS arrows U+F700..F703, C1 controls) type nothing
        TextEdit k;
        for (char32_t cp : {char32_t(0xF703), char32_t(0xF702), char32_t(0x85), char32_t(0x7F), char32_t(0xD800)}) { CHECK(!k.Type(cp)); }
        CHECK(k.Text().empty() && k.Caret() == 0);
        CHECK(k.Type(0x00E9) && k.Type(0x1F600) && k.Caret() == 6); // e-acute and an emoji still type
    }
    TextEdit e;
    LocalClipboard clip;
    using M = TextEdit::Modifiers;
    for (char32_t c : std::u32string(U"héllo wörld")) { e.Type(c); }
    CHECK(e.Text() == "h\xC3\xA9llo w\xC3\xB6rld" && e.Caret() == e.Text().size());
    e.HandleKey(Key::Left, {}, &clip);
    CHECK(e.Caret() == e.Text().size() - 1);
    e.HandleKey(Key::Left, M{.ctrl = true}, &clip); // to the start of "wörld"
    CHECK(e.Caret() == 7);
    e.HandleKey(Key::Left, M{.shift = true, .ctrl = true}, &clip); // select "héllo "
    CHECK(e.SelectedText() == "h\xC3\xA9llo ");
    e.HandleKey(Key::C, M{.ctrl = true}, &clip);
    CHECK(clip.GetText() == "h\xC3\xA9llo ");
    e.HandleKey(Key::End, {}, &clip);
    e.HandleKey(Key::V, M{.ctrl = true}, &clip);
    CHECK(e.Text() == "h\xC3\xA9llo w\xC3\xB6rldh\xC3\xA9llo ");
    e.HandleKey(Key::Z, M{.ctrl = true}, &clip); // undo the paste
    CHECK(e.Text() == "h\xC3\xA9llo w\xC3\xB6rld");
    e.HandleKey(Key::Backspace, M{.ctrl = true}, &clip); // delete word "wörld"
    CHECK(e.Text() == "h\xC3\xA9llo ");
    e.HandleKey(Key::Backspace, {}, &clip);
    e.HandleKey(Key::Backspace, {}, &clip);
    CHECK(e.Text() == "h\xC3\xA9ll");
    e.HandleKey(Key::Left, {}, &clip);
    e.HandleKey(Key::Left, {}, &clip);
    e.HandleKey(Key::Left, {}, &clip); // past the 2-byte é
    CHECK(e.Caret() == 1);
    e.HandleKey(Key::Delete, {}, &clip);
    CHECK(e.Text() == "hll");
    e.HandleKey(Key::A, M{.ctrl = true}, &clip);
    e.HandleKey(Key::X, M{.ctrl = true}, &clip);
    CHECK(e.Text().empty() && clip.GetText() == "hll");
    CHECK(e.HandleKey(Key::Enter, {}, &clip) == TextEdit::Result::Submit);
    // Typing undoes per word; redo works.
    for (char32_t c : std::u32string(U"ab cd")) { e.Type(c); }
    e.Undo();
    CHECK(e.Text() == "ab ");
    e.Redo();
    CHECK(e.Text() == "ab cd");
    // Limits and filtering.
    TextEdit f;
    f.maxLength = 4;
    f.Insert("x\ty\nz\x01\xC3\xA9q");
    CHECK(f.Text() == "x y ");
    f.SetText("one two");
    f.SelectWordAt(5);
    CHECK(f.SelectedText() == "two");
    f.password = true;
    f.HandleKey(Key::C, M{.ctrl = true}, &clip);
    CHECK(clip.GetText() == "hll"); // passwords are never copied
    // Multi-line: Enter inserts, Up/Down keep the column.
    TextEdit m;
    m.multiline = true;
    m.Insert("abcd\nxy\nlong line");
    m.SetCaret(3);
    m.HandleKey(Key::Down, {}, &clip);
    CHECK(m.Caret() == 7); // end of "xy" (column clamped)
    m.HandleKey(Key::Down, {}, &clip);
    CHECK(m.Caret() == 10);
    CHECK(m.HandleKey(Key::Enter, {}, &clip) == TextEdit::Result::Edited && m.Text().find("lo\nng") != std::string::npos);
}

/// Bvh queries against brute force: random boxes, frustum / box / ray, after a build and after a refit.
/// EntityIndex: add / move / remove against brute force on 500 random boxes, nearest, sphere, ray.
void TestEntityIndex() {
    EntityIndex index;
    std::vector<Aabb> boxes(500);
    std::uint32_t seed = 7;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
    auto randomBox = [&] { const Vec3 c{rnd() * 100, rnd() * 10, rnd() * 100}; return Aabb{c - Vec3{0.5f, 0.5f, 0.5f}, c + Vec3{0.5f, 0.5f, 0.5f}}; };
    for (std::uint32_t i = 0; i < 500; ++i) { boxes[i] = randomBox(), index.Set(Entity{i, 1}, boxes[i]); }
    bool ok = true;
    for (int round = 0; round < 50; ++round) {
        for (int k = 0; k < 20; ++k) { const std::uint32_t i = std::uint32_t(rnd() * 499); boxes[i] = randomBox(), index.Set(Entity{i, 1}, boxes[i]); } // movers
        if (round % 10 == 9) { const std::uint32_t i = std::uint32_t(rnd() * 499); index.Remove(Entity{i, 1}), boxes[i] = Aabb{}; }
        const Vec3 c{rnd() * 100, 5, rnd() * 100};
        const Aabb q{c - Vec3{8, 8, 8}, c + Vec3{8, 8, 8}};
        std::size_t got = 0, want = 0;
        index.Query(q, [&](Entity) { ++got; });
        for (const Aabb& b : boxes) { want += Bvh::Overlaps(b, q); }
        ok = ok && got == want;
        Entity near = index.Nearest(c, 20);
        float best = 1e30f;
        std::uint32_t bestI = ~0u;
        for (std::uint32_t i = 0; i < 500; ++i) {
            if (boxes[i].Empty()) { continue; }
            const float d = EntityIndex::DistanceSquared(boxes[i], c);
            if (d < best) { best = d, bestI = i; }
        }
        ok = ok && (best > 400 ? !near.IsValid() : (near.index == bestI || std::fabs(EntityIndex::DistanceSquared(boxes[near.index], c) - best) < 1e-4f));
    }
    std::size_t hits = 0;
    index.Raycast({-1, 5, 50}, {1, 0, 0}, 200, [&](Entity, float) { ++hits; });
    std::printf("entity index: %zu entities, queries match brute force %d, ray hits %zu\n", index.Size(), ok, hits);
    std::size_t live = 0;
    for (const Aabb& b : boxes) { live += !b.Empty(); }
    CHECK(ok && index.Size() == live);
}

/// Spring bones: a 3-bone "Skirt" chain pointing sideways sags under gravity towards straight down, keeps its bone
/// lengths, and stays out of a "Thigh" capsule placed under it.
void TestSpringBones() {
    gltf::Model m;
    m.nodes.resize(6);
    m.nodes[0].name = "Hips", m.nodes[0].children = {1, 4};
    m.nodes[1].name = "Skirt_1", m.nodes[1].parent = 0, m.nodes[1].children = {2};
    m.nodes[2].name = "Skirt_2", m.nodes[2].parent = 1, m.nodes[2].translation = {0.2f, 0, 0}, m.nodes[2].children = {3};
    m.nodes[3].name = "Skirt_3", m.nodes[3].parent = 2, m.nodes[3].translation = {0.2f, 0, 0};
    m.nodes[4].name = "Thigh_L", m.nodes[4].parent = 0, m.nodes[4].translation = {0.25f, -0.3f, 0}, m.nodes[4].children = {5};
    m.nodes[5].name = "Knee_L", m.nodes[5].parent = 4, m.nodes[5].translation = {0, -0.4f, 0};
    gltf::UpdateWorld(m);
    SpringBones springs;
    springs.Setup(m);
    springs.settings.stiffness = 0.02f;
    for (int i = 0; i < 300; ++i) { gltf::UpdateWorld(m), springs.Update(m, 1.0f / 60); }
    auto pos = [&](int n) { return Vec3{m.nodes[std::size_t(n)].world.m[3][0], m.nodes[std::size_t(n)].world.m[3][1], m.nodes[std::size_t(n)].world.m[3][2]}; };
    const Vec3 a = pos(1), b = pos(2), c = pos(3);
    const float l1 = (b - a).Length(), l2 = (c - b).Length();
    // distance of the tip from the thigh capsule's axis (x = 0.25, y in [-0.7, -0.3])
    const Vec3 q{0.25f, std::clamp(c.y, -0.7f, -0.3f), 0};
    std::printf("spring bones: %zu bones %zu colliders, tip (%.2f, %.2f, %.2f), lengths %.3f %.3f, clearance %.3f\n", springs.BoneCount(), springs.ColliderCount(),
                c.x, c.y, c.z, l1, l2, (c - q).Length());
    CHECK(springs.BoneCount() == 2 && springs.ColliderCount() == 2);
    CHECK(std::fabs(l1 - 0.2f) < 1e-3f && std::fabs(l2 - 0.2f) < 1e-3f && c.y < -0.1f && (c - q).Length() > 0.05f);
    // a limit cone: the skirt (animated pointing along +x) may swing at most 30 degrees from it, so gravity cannot
    // pull it down; the chain reports its swing
    const int chain = springs.FindChain("skirt");
    springs.settings.maxAngle = 0.5236f, springs.settings.stiffness = 0, springs.settings.gravity = 9.81f;
    springs.Reset();
    auto animate = [&] { m.nodes[1].rotation = m.nodes[2].rotation = Quat{}; gltf::UpdateWorld(m); }; // (the clip's pose, every step)
    for (int i = 0; i < 300; ++i) { animate(), springs.Update(m, 1.0f / 60); }
    const float swing = std::atan2(-(pos(2) - pos(1)).y, (pos(2) - pos(1)).x); // (the first bone; each bone's cone is about its own animated direction)
    const float angleParam = springs.Chain(0).angle;
    // grabbed: the chain points at the hand; released, it swings back within the cone
    springs.Grab(chain, {0.0f, 0.4f, 0.0f});
    for (int i = 0; i < 30; ++i) { animate(), springs.Update(m, 1.0f / 60); }
    const Vec3 held = pos(3);
    const bool grabbed = springs.Chain(std::size_t(chain)).grabbed;
    springs.Release(chain);
    for (int i = 0; i < 120; ++i) { animate(), springs.Update(m, 1.0f / 60); }
    std::printf("spring bones: %zu chain(s); 30 degree cone: swing %.1f degrees (angle param %.3f); grabbed tip (%.2f, %.2f) towards (0, 0.4); released angle %.3f\n",
                springs.ChainCount(), swing * 57.2958f, angleParam, held.x, held.y, springs.Chain(std::size_t(chain)).angle);
    CHECK(chain == 0 && swing < 30.5f / 57.2958f && swing > 20.0f / 57.2958f && grabbed && held.y > 0.3f && std::fabs(held.x) < 0.05f && angleParam > 0.15f && angleParam <= 0.17f && springs.Chain(0).angle <= 0.17f);
}

void TestBvh() {
    std::uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
    std::vector<Aabb> boxes(2000);
    auto scatter = [&] {
        for (Aabb& b : boxes) {
            const Vec3 c{rnd() * 200 - 100, rnd() * 20, rnd() * 200 - 100}, e{rnd() * 2 + 0.1f, rnd() * 2 + 0.1f, rnd() * 2 + 0.1f};
            b = {c - e, c + e};
        }
        boxes[7] = Aabb{}; // an empty one is never returned
    };
    scatter();
    Bvh bvh;
    bvh.Build(boxes);
    Camera3D camera;
    camera.position = {0, 5, 0};
    const Frustum f = Frustum::FromMatrix(camera.Projection(16.0f / 9.0f) * camera.View());
    const Aabb probe{{-20, 0, -20}, {10, 5, 15}};
    auto check = [&](const char* when) {
        std::vector<std::uint32_t> a, b;
        bvh.Query(f, [&](std::uint32_t i) { a.push_back(i); });
        for (std::uint32_t i = 0; i < boxes.size(); ++i) { if (f.Intersects(boxes[i])) { b.push_back(i); } }
        std::sort(a.begin(), a.end());
        if (a != b) { std::printf("bvh mismatch: %zu vs %zu\n", a.size(), b.size()); }
        CHECK(a == b);
        std::size_t overlap = 0, brute = 0;
        bvh.Query(probe, [&](std::uint32_t) { ++overlap; });
        for (const Aabb& x : boxes) { brute += Bvh::Overlaps(x, probe) ? 1 : 0; }
        if (overlap != brute) { std::printf("bvh box mismatch: %zu vs %zu\n", overlap, brute); }
        CHECK(overlap == brute);
        float nearest = 1e30f, bruteNearest = 1e30f, t = 0;
        const Vec3 o{-100, 3, -1}, d = Vec3{1, 0.01f, 0.02f}.Normalized(), inv = Bvh::SafeInverse(d);
        bvh.Raycast(o, d, 1e30f, [&](std::uint32_t, float hit) { nearest = std::min(nearest, hit); });
        for (const Aabb& x : boxes) { if (Bvh::RayHits(x, o, inv, 1e30f, t)) { bruteNearest = std::min(bruteNearest, t); } }
        CHECK(nearest == bruteNearest);
        std::printf("bvh (%s): frustum %zu, box %zu, ray nearest %.2f, quality %.2f\n", when, a.size(), overlap, nearest, bvh.Quality());
    };
    check("built");
    scatter();
    bvh.Refit(boxes);
    check("refit");
    CHECK(bvh.Quality() > 1.5f); // a full reshuffle makes a loose tree
}

/// Gaussian splats: .ply (3DGS layout with degree-1 SH) and .splat decoding, back-to-front sorting.
void TestSplats() {
    std::string ply = "ply\nformat binary_little_endian 1.0\nelement vertex 2\n";
    const char* names[] = {"x", "y", "z", "f_dc_0", "f_dc_1", "f_dc_2", "f_rest_0", "f_rest_1", "f_rest_2", "f_rest_3", "f_rest_4", "f_rest_5",
                           "f_rest_6", "f_rest_7", "f_rest_8", "opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3"};
    for (const char* n : names) { ply += std::string("property float ") + n + "\n"; }
    ply += "end_header\n";
    for (int s = 0; s < 2; ++s) {
        float v[23] = {float(s), 2, 3, 0, 0, 0};
        for (int k = 0; k < 9; ++k) { v[6 + k] = float(k + 1); } // channel-major: R coeffs 1..3, G 4..6, B 7..9
        v[15] = 0, v[16] = std::log(0.5f), v[17] = std::log(0.25f), v[18] = 0, v[19] = 2, v[20] = 0, v[21] = 0, v[22] = 0; // w = 2 (normalised)
        ply.append(reinterpret_cast<const char*>(v), sizeof v);
    }
    std::string error;
    const auto cloud = LoadGaussianCloud(std::as_bytes(std::span(ply.data(), ply.size())), "ply", &error);
    CHECK(cloud && cloud->Count() == 2 && cloud->shDegree == 1);
    if (cloud) {
        CHECK(std::fabs(cloud->colors[0].x - 0.5f) < 1e-6f && std::fabs(cloud->opacities[0] - 0.5f) < 1e-6f);
        CHECK(std::fabs(cloud->scales[0].x - 0.5f) < 1e-5f && std::fabs(cloud->scales[0].y - 0.25f) < 1e-5f && cloud->rotations[0].w == 1.0f);
        CHECK(cloud->sh[0] == 1 && cloud->sh[1] == 4 && cloud->sh[2] == 7 && cloud->sh[3] == 2); // coefficient-major RGB
        CHECK(cloud->bounds.min.x == 0 && cloud->bounds.max.x == 1);
    }
    std::vector<std::byte> splat(64);
    const float a[6] = {1, 2, 3, 0.1f, 0.2f, 0.3f};
    std::memcpy(splat.data(), a, 24);
    const std::uint8_t c[8] = {255, 0, 128, 255, 255, 128, 128, 128}; // RGBA, rotation w x y z
    std::memcpy(splat.data() + 24, c, 8), std::memcpy(splat.data() + 32, splat.data(), 32);
    const auto s2 = LoadGaussianCloud(splat, "splat", &error);
    CHECK(s2 && s2->Count() == 2 && s2->colors[0].x == 1.0f && s2->opacities[0] == 1.0f && std::fabs(s2->rotations[0].w - 1.0f) < 1e-6f);
    CHECK(!LoadGaussianCloud(std::span(splat).first(40), "splat", &error));

    // Sorting: far first for a camera at the origin looking down -z.
    const Vec3 points[4] = {{0, 0, -1}, {0, 0, -10}, {0, 0, -5}, {0, 0, 3}};
    std::vector<std::uint32_t> order;
    SortSplatsBackToFront(points, Mat4::Identity(), order);
    CHECK(order.size() == 4 && order[0] == 1 && order[1] == 2 && order[2] == 0 && order[3] == 3);
    // With the projection: only those in view (the one behind and one far off to the side are dropped).
    const Vec3 more[5] = {{0, 0, -1}, {0, 0, -10}, {0, 0, -5}, {0, 0, 3}, {50, 0, -5}};
    SortSplatsBackToFront(more, Mat4::Identity(), Mat4::Perspective(1.2f, 1.0f, 0.1f, 100.0f), order);
    CHECK(order.size() == 3 && order[0] == 1 && order[1] == 2 && order[2] == 0);
    const SimdLevel simd = ChosenSimd(); // runtime SIMD choice: a known level, stable across calls
    CHECK(simd == ChosenSimd() && std::string(SimdName(simd)) != "?");
    std::printf("cpu: SIMD %s\n", SimdName(simd));
}

/// Audio DSP: filter responses (formula and measured), reverb decay vs room size, compressor curve and steady
/// state, distance models, Doppler, binaural ITD and level difference.
void TestDsp() {
    using namespace macro::dsp;
    constexpr float fs = 48000.0f;
    auto rms = [](std::span<const float> s) { double a = 0; for (float v : s) { a += double(v) * v; } return float(std::sqrt(a / double(std::max<std::size_t>(s.size(), 1)))); };
    auto sine = [&](float hz, std::size_t n) { std::vector<float> v(n); for (std::size_t i = 0; i < n; ++i) { v[i] = std::sin(2 * dsp::kPi * hz * float(i) / fs); } return v; };
    Biquad lp;
    lp.Set(Biquad::Type::LowPass, fs, 1000.0f);
    CHECK(std::fabs(lp.Magnitude(100, fs) - 1.0f) < 0.01f && std::fabs(lp.Magnitude(1000, fs) - 0.7071f) < 0.01f && lp.Magnitude(10000, fs) < 0.02f);
    std::vector<float> s = sine(4000, 9600);
    lp.Reset(), lp.Process(s);
    const float measured = rms(std::span(s).subspan(4800)) / 0.70710678f;
    CHECK(std::fabs(measured - lp.Magnitude(4000, fs)) < 0.005f);
    Biquad peak;
    peak.Set(Biquad::Type::Peak, fs, 1000.0f, 1.0f, 6.0f);
    CHECK(std::fabs(GainToDb(peak.Magnitude(1000, fs)) - 6.0f) < 0.05f && std::fabs(peak.Magnitude(50, fs) - 1.0f) < 0.02f);
    Biquad shelf;
    shelf.Set(Biquad::Type::HighShelf, fs, 2000.0f, 0.7071f, -12.0f);
    CHECK(std::fabs(GainToDb(shelf.Magnitude(15000, fs)) + 12.0f) < 0.5f && std::fabs(shelf.Magnitude(100, fs) - 1.0f) < 0.02f);

    // Reverb: an impulse's tail; a bigger room keeps more energy in the second half second.
    auto tail = [&](float room) {
        Reverb r;
        r.Prepare(fs);
        r.SetParams({room, 0.3f, 1.0f, 0.0f, 1.0f, 0.0f});
        std::vector<float> buf(std::size_t(fs) * 2, 0.0f);
        buf[0] = buf[1] = 1.0f;
        r.Process(buf, 2);
        const std::size_t half = std::size_t(fs * 0.5f) * 2;
        return rms(std::span(buf).subspan(half, half)) / std::max(rms(std::span(buf).first(half)), 1e-9f);
    };
    const float small = tail(0.2f), big = tail(0.9f);
    std::printf("dsp: reverb tail ratio room 0.2 %.3f, room 0.9 %.3f\n", small, big);
    CHECK(big > small * 2.0f && big < 1.0f);

    Compressor comp;
    comp.Prepare(fs);
    comp.SetParams({-12.0f, 4.0f, 0.0f, 1.0f, 50.0f, 0.0f});
    CHECK(std::fabs(comp.StaticCurve(0.0f) + 9.0f) < 1e-4f && comp.StaticCurve(-20.0f) == -20.0f);
    std::vector<float> loud = sine(500, std::size_t(fs));
    comp.Process(loud, 1);
    const float outPeak = *std::max_element(loud.end() - 2000, loud.end());
    std::printf("dsp: compressor 0 dBFS sine -> %.2f dB (want -9)\n", GainToDb(outPeak));
    CHECK(std::fabs(GainToDb(outPeak) + 9.0f) < 0.6f);

    CHECK(std::fabs(DistanceGain(DistanceModel::Inverse, 4, 2, 100, 1) - 0.5f) < 1e-5f);
    CHECK(std::fabs(DistanceGain(DistanceModel::Linear, 6, 2, 10, 1) - 0.5f) < 1e-5f && DistanceGain(DistanceModel::Linear, 1, 2, 10, 1) == 1.0f);
    CHECK(std::fabs(DistanceGain(DistanceModel::Exponential, 8, 2, 100, 1) - 0.25f) < 1e-5f);
    CHECK(std::fabs(DopplerFactor(0, 34.3f) - 343.0f / 308.7f) < 1e-4f && DopplerFactor(0, 0) == 1.0f);
    float l = 0, r = 0;
    EqualPowerPan(0, l, r);
    CHECK(std::fabs(l - r) < 1e-6f && std::fabs(l * l + r * r - 1.0f) < 1e-5f);

    // Binaural: a source to the right reaches the right ear first (ITD ~ (a/c)(pi/2 + 1) = 0.66 ms) and louder.
    SphericalHeadBinaural b;
    b.Prepare(fs);
    b.SetDirection(dsp::kPi / 2);
    std::vector<float> silence(2048, 0.0f), settle(4096);
    b.Process(silence, settle); // let the delay glide settle
    std::vector<float> impulse(512, 0.0f), out(1024);
    impulse[0] = 1;
    b.Process(impulse, out);
    std::size_t peakL = 0, peakR = 0;
    float eL = 0, eR = 0;
    for (std::size_t i = 0; i < 512; ++i) {
        if (std::fabs(out[i * 2]) > std::fabs(out[peakL * 2])) { peakL = i; }
        if (std::fabs(out[i * 2 + 1]) > std::fabs(out[peakR * 2 + 1])) { peakR = i; }
        eL += out[i * 2] * out[i * 2], eR += out[i * 2 + 1] * out[i * 2 + 1];
    }
    const float itdMs = float(peakL - peakR) / fs * 1000.0f;
    std::printf("dsp: binaural 90 deg right: ITD %.3f ms (want ~0.66), level difference %.1f dB\n", itdMs, 10 * std::log10(eR / std::max(eL, 1e-12f)));
    CHECK(itdMs > 0.55f && itdMs < 0.75f && eR > eL * 2.0f);
}

/// Text and Integer settings: a text value saved / loaded / overridden; integers snapped to whole steps and clamped.
void TestSettingKinds() {
    Settings s;
    s.Load("dev.gfx.vulkanDevice = Radeon\n");
    CHECK(s.Define({.key = "dev.gfx.vulkanDevice", .label = "Vulkan device", .category = "Developer", .kind = SettingKind::Text}));
    CHECK(s.GetText("dev.gfx.vulkanDevice") == "Radeon" && s.Get("dev.gfx.vulkanDevice") == 0.0);
    s.Override("dev.gfx.vulkanDevice", " GeForce ");
    CHECK(s.GetText("dev.gfx.vulkanDevice") == "GeForce" && s.IsOverridden("dev.gfx.vulkanDevice"));
    CHECK(s.SetText("dev.gfx.vulkanDevice", "Arc") && s.Save().find("dev.gfx.vulkanDevice = Arc") != std::string::npos);
    CHECK(s.SetText("dev.gfx.vulkanDevice", "") && s.Save().find("vulkanDevice") == std::string::npos); // (back to the default: not saved)
    CHECK(s.Describe("dev.gfx.vulkanDevice") == "(none)" && s.Listing().find("text") != std::string::npos);
    CHECK(s.Define({.key = "game.lives", .label = "Lives", .kind = SettingKind::Integer, .defaultValue = 3, .min = 1, .max = 9}));
    CHECK(s.Set("game.lives", 4.6) && s.GetInt("game.lives") == 5);
    CHECK(s.Set("game.lives", 40) && s.GetInt("game.lives") == 9);
    CHECK(s.Define({.key = "game.even", .label = "Even", .kind = SettingKind::Integer, .defaultValue = 2, .min = 0, .max = 10, .step = 2}));
    CHECK(s.Set("game.even", 5.2) && s.GetInt("game.even") == 6 && s.GetFloat("game.even") == 6.0f);
    s.Override("game.lives", "2");
    CHECK(s.GetInt("game.lives") == 2 && s.GetText("game.lives").empty());
    // many settings: lookups stay right (the index)
    for (int i = 0; i < 300; ++i) { s.Define({.key = "bulk." + std::to_string(i), .kind = SettingKind::Integer, .defaultValue = double(i), .min = 0, .max = 1000}); }
    CHECK(s.GetInt("bulk.0") == 0 && s.GetInt("bulk.299") == 299 && s.GetInt("game.even") == 6 && !s.Has("bulk.300"));
}

/// Choice settings whose options come and go (microphones): the saved choice survives being unplugged.
void TestDynamicChoices() {
    Settings s;
    s.Load("audio.microphone = USB Mic\n");
    s.Define({.key = "audio.microphone", .label = "Microphone", .category = "Audio", .kind = SettingKind::Choice, .defaultValue = 0, .choices = {"System default"}});
    CHECK(s.GetChoice("audio.microphone") == "System default");                 // not plugged in: the default meanwhile
    s.SetChoices("audio.microphone", {"System default", "Built-in"});
    CHECK(s.GetChoice("audio.microphone") == "System default" && s.Save().find("audio.microphone = USB Mic") != std::string::npos);
    s.SetChoices("audio.microphone", {"System default", "Built-in", "USB Mic"}); // plugged in: chosen again
    CHECK(s.GetChoice("audio.microphone") == "USB Mic");
    s.SetChoices("audio.microphone", {"System default", "USB Mic", "Built-in"}); // order changes keep the name
    CHECK(s.GetChoice("audio.microphone") == "USB Mic");
    CHECK(s.SetChoice("audio.microphone", "Built-in") && s.GetChoice("audio.microphone") == "Built-in");
    s.SetChoices("audio.microphone", {"System default"});                         // unplugged
    CHECK(s.GetChoice("audio.microphone") == "System default" && s.Save().find("audio.microphone = Built-in") != std::string::npos);
    CHECK(s.Reset("audio.microphone") && s.Save().find("audio.microphone") == std::string::npos);
    // --list-settings: by category, the key, the values --set takes, the current value
    s.Define({.key = "game.speed", .label = "Speed", .category = "Game", .help = "How fast", .kind = SettingKind::Number, .defaultValue = 5, .min = 1, .max = 9, .unit = "m/s"});
    s.Override("game.speed", "7");
    const std::string list = s.Listing();
    CHECK(list.find("Game\n") != std::string::npos && list.find("game.speed") != std::string::npos && list.find("7 m/s (--set)") != std::string::npos);
    CHECK(list.find("1..9 m/s  - How fast") != std::string::npos && list.find("System default") != std::string::npos);
}

/// A 1.75 m test humanoid (Mixamo-style names) as a glTF model.
gltf::Model TestHumanoid() {
    gltf::Model m;
    auto add = [&](const char* name, int parent, Vec3 t) {
        gltf::Node n;
        n.name = name, n.parent = parent, n.translation = t;
        m.nodes.push_back(n);
        const int i = int(m.nodes.size()) - 1;
        if (parent >= 0) { m.nodes[std::size_t(parent)].children.push_back(i); }
        return i;
    };
    const int root = add("Armature", -1, {}), hips = add("mixamorig:Hips", root, {0, 1.0f, 0});
    const int spine = add("mixamorig:Spine", hips, {0, 0.15f, 0}), chest = add("mixamorig:Chest", spine, {0, 0.2f, 0});
    const int neck = add("mixamorig:Neck", chest, {0, 0.2f, 0}), head = add("mixamorig:Head", neck, {0, 0.1f, 0});
    add("mixamorig:LeftEye", head, {-0.03f, 0.07f, -0.09f}), add("mixamorig:RightEye", head, {0.03f, 0.07f, -0.09f});
    for (int s = 0; s < 2; ++s) {
        const float x = s == 0 ? -1.0f : 1.0f;
        const char* side = s == 0 ? "Left" : "Right";
        const std::string p = std::string("mixamorig:") + side;
        const int up = add((p + "UpLeg").c_str(), hips, {0.1f * x, 0, 0});
        const int lo = add((p + "Leg").c_str(), up, {0, -0.45f, -0.01f}); // knee slightly forward: a bend direction
        const int foot = add((p + "Foot").c_str(), lo, {0, -0.45f, 0.01f});
        add((p + "ToeBase").c_str(), foot, {0, -0.05f, -0.12f});
        const int sh = add((p + "Shoulder").c_str(), chest, {0.05f * x, 0.15f, 0});
        const int arm = add((p + "Arm").c_str(), sh, {0.12f * x, 0, 0});
        const int fore = add((p + "ForeArm").c_str(), arm, {0.28f * x, 0, 0.01f});
        const int hand = add((p + "Hand").c_str(), fore, {0.25f * x, 0, 0});
        add((p + "HandMiddle1").c_str(), hand, {0.08f * x, 0, 0});
    }
    gltf::UpdateWorld(m);
    return m;
}

/// Body IK on the test humanoid: headset + controllers, lost tracking, collision.
void TestBodyIk() {
    using namespace anim;
    gltf::Model model = TestHumanoid();
    const Skeleton skeleton = Skeleton::FromModel(model);
    const HumanoidRig rig = HumanoidRig::Detect(skeleton);
    const Mat4 world = Mat4::Identity();
    BodyIk ik;
    {
        PoseEditor pose(model, world);
        ik.Bind(pose, rig);
    }
    CHECK(ik.Bound());
    {
        PoseEditor pose(model, world);
        const Vec3 facing = BodyIk::RestFacing(pose, rig);
        CHECK(facing.z < -0.99f); // the test humanoid faces -z
    }
    {   // a model whose rest faces the other way in the world (a glTF character turned, or not): the body still faces
        // where the headset looks
        gltf::Model turned = TestHumanoid();
        const Mat4 back = Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 3.14159265f));
        BodyIk other;
        { PoseEditor pose(turned, back); other.Bind(pose, rig); }
        BodyIk::Input in2;
        in2.head = {{0, 1.72f, 0}, Quat{}};
        for (int f = 0; f < 5; ++f) {
            ApplyToModel(skeleton.rest, turned);
            PoseEditor pose(turned, back);
            other.Update(pose, rig, in2);
        }
        PoseEditor pose(turned, back);
        CHECK(BodyIk::RestFacing(pose, rig).z < -0.95f);
    }
    auto yawQ = [](float deg) { return Quat::AxisAngle({0, 1, 0}, deg * 0.0174533f); };
    const Vec3 eyes{0, 1.72f, -0.09f};
    auto frame = [&](gltf::Model& m, const BodyIk::Input& in, const IAnimationProbe* probe = nullptr) {
        ApplyToModel(skeleton.rest, m);
        PoseEditor pose(m, world);
        ik.Update(pose, rig, in, probe);
    };
    gltf::Model m = model;
    BodyIk::Input in;
    in.dt = 1.0f / 90;
    in.head = {eyes + Vec3{0.05f, -0.03f, 0.02f}, yawQ(15) * Quat::AxisAngle({1, 0, 0}, -0.3f)};
    in.tracked = {true, true};
    in.hands[0] = {{-0.25f, 1.2f, -0.35f}, yawQ(10)};
    in.hands[1] = {{0.3f, 1.35f, -0.4f}, yawQ(-20) * Quat::AxisAngle({0, 0, 1}, 0.8f)};
    for (int f = 0; f < 30; ++f) { frame(m, in); }
    {
        PoseEditor pose(m, world);
        const float headErr = GazeTest::Angle(pose.Rotation(rig.head).Rotate({0, 0, -1}), in.head.orientation.Rotate({0, 0, -1}));
        float handErr = 0;
        for (int s = 0; s < 2; ++s) {
            const Vec3 wrist = in.hands[std::size_t(s)].position + in.hands[std::size_t(s)].orientation.Rotate(ik.settings.gripToWrist);
            handErr = std::max(handErr, (pose.Position(rig.hand[std::size_t(s)]) - wrist).Length());
        }
        const Vec3 hipsFwd = pose.Rotation(rig.hips).Rotate({0, 0, -1});
        const float hipsYaw = std::atan2(-hipsFwd.x, -hipsFwd.z) * 57.29578f;
        std::printf("body ik: head %.2f deg off, hands %.2f mm off, hips yaw %.1f deg (head 15)\n", headErr, handErr * 1000, hipsYaw);
        CHECK(headErr < 0.5f && handErr < 0.001f && std::fabs(hipsYaw - 15) < 1.0f); // the hips start facing the head's way
        CHECK(pose.Position(rig.foot[0]).y > 0.09f && pose.Position(rig.foot[0]).y < 0.12f);
    }
    in.head.orientation = yawQ(35); // 20 more: inside the dead zone, the hips stay put
    for (int f = 0; f < 60; ++f) { frame(m, in); }
    {
        PoseEditor pose(m, world);
        const Vec3 hipsFwd = pose.Rotation(rig.hips).Rotate({0, 0, -1});
        CHECK(std::fabs(std::atan2(-hipsFwd.x, -hipsFwd.z) * 57.29578f - 15) < 1.0f);
    }
    // turn the head 80 degrees: the hips follow to within the dead zone, then catch up
    in.head.orientation = yawQ(80);
    for (int f = 0; f < 180; ++f) { frame(m, in); }
    {
        PoseEditor pose(m, world);
        const Vec3 hipsFwd = pose.Rotation(rig.hips).Rotate({0, 0, -1});
        CHECK(std::atan2(-hipsFwd.x, -hipsFwd.z) * 57.29578f > 70.0f);
    }
    // lost tracking: the right hand moves behind the back and disappears; the left disappears in front
    in.head.orientation = Quat{};
    for (int f = 0; f < 120; ++f) { frame(m, in); }
    for (int f = 0; f < 20; ++f) { in.hands[1].position = in.hands[1].position + Vec3{0, 0.005f, 0.03f}; frame(m, in); } // towards the shoulder, backwards
    in.tracked = {false, false};
    for (int f = 0; f < 120; ++f) { frame(m, in); }
    CHECK(ik.State(1) == BodyIk::HandState::Held && ik.BehindBack(1));
    CHECK(ik.State(0) == BodyIk::HandState::Rest && !ik.BehindBack(0));
    {
        PoseEditor pose(m, world);
        const Vec3 left = pose.Position(rig.hand[0]);
        CHECK(left.y < 1.1f && left.y > 0.8f && std::isfinite(left.x)); // hanging at the side
    }
    // collision: a hand target inside the chest ends on the torso's surface; a wall in front stops a reach
    in.tracked = {false, true};
    in.hands[1] = {{0.0f, 1.3f, -0.02f}, Quat{}};
    for (int f = 0; f < 40; ++f) { frame(m, in); }
    {
        PoseEditor pose(m, world);
        const Vec3 h = pose.Position(rig.hand[1]);
        CHECK((Vec3{h.x, 0, h.z}).Length() > 0.14f);
    }
    struct Wall final : IAnimationProbe { // a wall at z = -0.35
        std::optional<ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
            if (d.z >= -1e-4f) { return std::nullopt; }
            const float t = (-0.35f - o.z) / d.z;
            if (t < 0 || t > max) { return std::nullopt; }
            return ProbeHit{o + d * t, {0, 0, 1}, t};
        }
    } wall;
    in.hands[1] = {{0.2f, 1.4f, -0.7f}, Quat{}};
    for (int f = 0; f < 40; ++f) { frame(m, in, &wall); }
    {
        PoseEditor pose(m, world);
        CHECK(pose.Position(rig.hand[1]).z > -0.36f);
    }
    {   // cost per frame (the brief's budget: 0.05 ms per character)
        const auto t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < 1000; ++f) { frame(m, in, &wall); }
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 1000.0;
        std::printf("body ik: %.1f us per update (rest pose reset included)\n", us);
    }
    // far out of reach: an extended arm pointing at it, no NaNs
    in.hands[1] = {{2.0f, 1.5f, -2.0f}, Quat{}};
    for (int f = 0; f < 10; ++f) { frame(m, in); }
    {
        PoseEditor pose(m, world);
        const Vec3 h = pose.Position(rig.hand[1]), sh = pose.Position(rig.upperArm[1]);
        CHECK(std::isfinite(h.x) && (h - sh).Length() > 0.5f);
    }
}

/// Retargeting a walk onto a differently built skeleton: other names, proportions and rest orientations.
void TestRetarget() {
    using namespace anim;
    gltf::Model src = TestHumanoid();
    const Skeleton srcSkel = Skeleton::FromModel(src);
    const HumanoidRig srcRig = HumanoidRig::Detect(srcSkel);
    // the target: no "mixamorig:" prefix, short thighs / long shins / longer arms, and a rolled thigh rest rotation
    gltf::Model dstModel = TestHumanoid();
    for (gltf::Node& n : dstModel.nodes) {
        const std::string name = n.name;
        if (const auto c = name.find(':'); c != std::string::npos) { n.name = name.substr(c + 1); }
        float k = 0.7f;
        if (name.find("UpLeg") == std::string::npos && name.find("Leg") != std::string::npos) { k = 0.9f; }      // shin (knee -> ankle)
        else if (name.find("Arm") != std::string::npos || name.find("Hand") != std::string::npos) { k = 0.85f; }
        n.translation = n.translation * k;
    }
    {   // thigh roll: rotate the rest about the bone and counter-rotate its child, so the shape is unchanged
        const Skeleton tmp = Skeleton::FromModel(dstModel);
        const int thigh = tmp.Find("LeftUpLeg"), knee = tmp.Find("LeftLeg");
        const Quat roll = Quat::AxisAngle({0, 1, 0}, 1.0f);
        dstModel.nodes[std::size_t(thigh)].rotation = roll;
        dstModel.nodes[std::size_t(knee)].translation = roll.Conjugate().Rotate(dstModel.nodes[std::size_t(knee)].translation);
        dstModel.nodes[std::size_t(knee)].rotation = roll.Conjugate();
        gltf::UpdateWorld(dstModel);
    }
    const Skeleton dstSkel = Skeleton::FromModel(dstModel);
    Retargeter rt;
    CHECK(rt.Bind(srcSkel, dstSkel));
    const HumanoidRig dstRig = HumanoidRig::Detect(dstSkel);
    int matched = 0;
    for (int m : rt.Map()) { matched += m >= 0; }
    CHECK(matched >= int(dstSkel.Count()) - 1 && rt.Map()[std::size_t(dstRig.foot[0])] == srcRig.foot[0]);
    // the source walk: hips forward at 1 m/s, each foot planted for 0.6 s then swinging 1 m to its next spot
    const float period = 1.0f, stance = 0.6f, dt = 1.0f / 60;
    auto footAt = [&](int side, float t, bool& planted) {
        const float phase = t / period + (side == 0 ? 0.0f : 0.5f);
        const float cycle = std::floor(phase), u = phase - cycle;
        const float x = side == 0 ? -0.1f : 0.1f;
        const float plant = -(cycle * period + stance * 0.5f * period) + (side == 0 ? 0.0f : 0.5f * period);
        planted = u < stance;
        if (planted) { return Vec3{x, 0.1f, plant}; }
        const float w = (u - stance) / (1 - stance);
        return Vec3{x, 0.1f + 0.1f * std::sin(w * 3.14159265f), plant - period * (0.5f - 0.5f * std::cos(w * 3.14159265f))};
    };
    float drift[2] = {0, 0}, rawDrift[2] = {0, 0};
    for (int pass = 0; pass < 2; ++pass) {
        rt.settings.fixFeet = pass == 0;
        rt.Reset();
        Vec3 lockAt[2]{};
        bool was[2]{};
        Pose dstPose;
        std::vector<Mat4> mats;
        for (int f = 0; f < 240; ++f) {
            const float t = float(f) * dt;
            ApplyToModel(srcSkel.rest, src);
            PoseEditor pose(src, Mat4::Identity());
            pose.TranslateWorld(srcRig.hips, {0, -0.06f, -t});
            bool planted[2];
            for (int s = 0; s < 2; ++s) {
                const Vec3 target = footAt(s, t, planted[s]);
                pose.TwoBoneIk(srcRig.upperLeg[std::size_t(s)], srcRig.lowerLeg[std::size_t(s)], srcRig.foot[std::size_t(s)], target,
                               pose.Position(srcRig.lowerLeg[std::size_t(s)]) + Vec3{0, 0, -1}, 1.0f);
            }
            Pose srcPose(srcSkel.Count());
            for (std::size_t i = 0; i < srcSkel.Count(); ++i) { srcPose[i] = {src.nodes[i].translation, src.nodes[i].rotation, src.nodes[i].scale}; }
            rt.Apply(srcPose, dstPose, f == 0 ? 0.0f : dt);
            for (std::size_t i = 0; i < dstSkel.Count(); ++i) { // bone lengths are the target's
                if (int(i) != dstRig.hips) { CHECK((dstPose[i].translation - dstSkel.rest[i].translation).Length() < 1e-6f); }
            }
            ModelSpace(dstSkel, dstPose, mats);
            for (int s = 0; s < 2; ++s) {
                const Mat4& m = mats[std::size_t(dstRig.foot[std::size_t(s)])];
                const Vec3 p{m.m[3][0], m.m[3][1], m.m[3][2]};
                const bool contact = planted[s] && f > 0 && footAt(s, t - dt, planted[s]).z == footAt(s, t, planted[s]).z;
                if (contact && was[s]) { (pass == 0 ? drift : rawDrift)[s] = std::max((pass == 0 ? drift : rawDrift)[s], (p - lockAt[s]).Length()); }
                if (contact && !was[s]) { lockAt[s] = p; }
                was[s] = contact;
            }
        }
    }
    std::printf("retarget: scale %.3f, foot drift while planted %.1f / %.1f mm (locked), %.1f / %.1f mm (rotations only)\n", rt.Scale(),
                drift[0] * 1000, drift[1] * 1000, rawDrift[0] * 1000, rawDrift[1] * 1000);
    CHECK(drift[0] < 0.005f && drift[1] < 0.005f);
    CHECK(rawDrift[0] > drift[0] * 2);
}

/// Predictive locomotion (Locomotion.hpp): the exact character spring, footstep planning on stairs / slopes / gaps,
/// inertialization, and FootPlacement lowering the hips for a planned step down.
void TestLocomotion() {
    using namespace anim;
    {   // the spring predicts exactly what stepping it frame by frame gives, and reaches the desired velocity
        CharacterSpring a;
        a.velocity = {0, 0, 0};
        const Vec3 want{1.4f, 0, -0.5f};
        std::array<TrajectorySample, 10> path{};
        a.Predict(want, 1.0f, 0.1f, path);
        CharacterSpring b = a;
        for (int i = 0; i < 60; ++i) { b.Update(want, 1.0f, 1.0f / 60); }
        const float err = (b.position - path[9].position).Length(), verr = (b.velocity - path[9].velocity).Length();
        std::printf("locomotion: spring 1 s ahead: position error %.2e m, velocity error %.2e, speed %.3f of %.3f, yaw %.3f\n", err, verr, path[9].velocity.Length(), want.Length(), path[9].yaw);
        CHECK(err < 1e-4f && verr < 1e-4f && std::fabs(path[9].velocity.Length() - want.Length()) < 0.05f && std::fabs(b.yaw - path[9].yaw) < 1e-4f && std::fabs(path[9].yaw - 1.0f) < 0.02f);
    }
    // Analytic worlds: stairs (riser 0.18, tread 0.30) from x = 0 up 6 steps, a ramp, a gap.
    struct World final : IAnimationProbe {
        int kind = 0; // 0 stairs, 1 ramp, 2 gap
        mutable int calls = 0;
        float H(float x, bool& hit) const {
            hit = true;
            if (kind == 0) { return x < 0 ? 0.0f : std::min(std::floor(x / 0.30f) + 1.0f, 6.0f) * 0.18f; }
            if (kind == 1) { return x < 0 ? 0.0f : 0.15f * x; }
            hit = x < 0.5f || x > 1.5f;
            return 0.0f;
        }
        std::optional<ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
            ++calls;
            if (d.y > -0.5f) { return std::nullopt; }
            bool hit = false;
            const float h = H(o.x, hit), t = o.y - h;
            if (!hit || t < 0 || t > max) { return std::nullopt; }
            const Vec3 n = kind == 1 && o.x >= 0 ? Vec3{-0.15f, 1, 0}.Normalized() : Vec3{0, 1, 0};
            return ProbeHit{{o.x, h, o.z}, n, t};
        }
    } world;
    auto plan = [&](int kind, float x, float vx, float ground, FootstepPlanner& p) {
        world.kind = kind;
        CharacterSpring c;
        c.position = {x, 0, 0}, c.velocity = {vx, 0, 0};
        std::array<TrajectorySample, 32> path{};
        c.Predict({vx, 0, 0}, vx > 0 ? -1.5708f : 1.5708f, 0.1f, path);
        p.settings.footfalls = 6;
        p.Plan(path, {0, 1, 0}, world, 0, 0.1f, ground);
    };
    {   // up the stairs: every foothold on a tread, clear of nose and riser, one riser up each
        FootstepPlanner p;
        plan(0, -0.5f, 1.2f, 0.0f, p);
        int up = 0, clear = 0, stairs = 0, rises = 0;
        float last = 0;
        for (const Foothold& f : p.Footholds()) {
            const bool rose = f.point.y > last + 0.05f;
            last = f.point.y;
            if (f.point.x < 0) { continue; }
            rises += rose, up += rose && f.kind == Terrain::StairUp, up -= !rose && f.kind == Terrain::StairUp;
            const float local = std::fmod(f.point.x, 0.30f);
            if (f.point.x < 1.5f) { ++stairs, clear += local > 0.12f && local < 0.18f; } // (0.09 half contact + 0.04 margin)
            std::printf("  up:   x %.3f (on tread at %.3f) h %.2f %s riser %.2f\n", f.point.x, local, f.point.y, TerrainName(f.kind), f.riser);
        }
        std::printf("locomotion: stairs up: %d of %d rising footholds 'stairs up', %d of %d on a flight clear of nose and riser; stride scale %.2f, %u rays\n", up, rises, clear, stairs, p.StrideScale(), p.Rays());
        CHECK(rises >= 4 && up == rises && clear == stairs && stairs >= 3);
    }
    {   // down the same stairs
        FootstepPlanner p;
        plan(0, 2.6f, -1.2f, 6 * 0.18f, p);
        int down = 0, stairs = 0;
        for (const Foothold& f : p.Footholds()) { if (f.point.x < 1.5f && f.point.x > 0) { ++stairs, down += f.kind == Terrain::StairDown; } }
        std::printf("locomotion: stairs down: %d of %d footholds 'stairs down'\n", down, stairs);
        CHECK(stairs >= 3 && down == stairs);
    }
    {   // a ramp is a slope, not stairs
        FootstepPlanner p;
        plan(1, 0.2f, 1.2f, 0.03f, p);
        int slope = 0, stair = 0;
        for (const Foothold& f : p.Footholds()) { slope += f.kind == Terrain::Slope, stair += f.kind == Terrain::StairUp; }
        std::printf("locomotion: ramp: %d slope, %d stairs\n", slope, stair);
        CHECK(slope == 6 && stair == 0);
    }
    {   // a gap: no foothold inside it, the footfalls there are marked
        FootstepPlanner p;
        plan(2, -0.5f, 1.2f, 0.0f, p);
        int gaps = 0, inside = 0;
        for (const Foothold& f : p.Footholds()) { gaps += f.kind == Terrain::Gap, inside += f.valid && f.point.x > 0.5f && f.point.x < 1.5f; }
        std::printf("locomotion: gap 0.5..1.5 m: %d footfalls marked gap, %d footholds inside it\n", gaps, inside);
        CHECK(gaps >= 1 && inside == 0);
    }
    {   // cost
        FootstepPlanner p;
        plan(0, -0.5f, 1.2f, 0.0f, p);
        const std::uint32_t fresh = p.Rays();
        std::uint64_t rays = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 1000; ++i) { // walking 1.2 m/s at 60 fps: the footfalls stay put in the world as time passes
            const float time = float(i % 120) / 60.0f, x = -0.5f + 1.2f * time;
            CharacterSpring c;
            c.position = {x, 0, 0}, c.velocity = {1.2f, 0, 0};
            std::array<TrajectorySample, 32> path{};
            c.Predict({1.2f, 0, 0}, -1.5708f, 0.1f, path);
            const int step = int(time / 0.5f);
            p.Plan(path, {0, 1, 0}, world, step & 1, 0.5f - std::fmod(time, 0.5f), 0.18f * float(std::max(0, std::min(6, int(std::floor(x / 0.3f)) + 1))) * (x >= 0));
            rays += p.Rays();
        }
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 1000.0;
        std::printf("locomotion: plan of 6 footfalls on stairs: %.1f us, %u rays fresh, %.1f rays per frame walking (footfalls reused)\n", us, fresh, double(rays) / 1000.0);
        CHECK(double(rays) / 1000.0 < fresh * 0.25);
        CHECK(us < 200.0);
    }
    {   // inertialization: the offset decays smoothly to nothing
        Inertializer in;
        in.halflife = 0.1f;
        const Vec3 fromT[1] = {{1, 0, 0}}, toT[1] = {{0, 0, 0}};
        const Quat fromR[1] = {Quat::AxisAngle({0, 1, 0}, 1.5708f)}, toR[1] = {Quat{}};
        in.Transition(fromT, fromR, toT, toR);
        float last = 2, worstRise = 0, at01 = 0;
        for (int f = 0; f < 60; ++f) {
            Vec3 t[1] = {{0, 0, 0}};
            Quat r[1] = {Quat{}};
            in.Apply(t, r, 1.0f / 60);
            worstRise = std::max(worstRise, t[0].x - last), last = t[0].x;
            if (f == 5) { at01 = t[0].x; }
        }
        std::printf("locomotion: inertialize: offset 1 -> %.3f after 0.1 s -> %.5f after 1 s, never rises (%.1e)\n", at01, last, worstRise);
        CHECK(at01 > 0.3f && at01 < 0.8f && last < 1e-3f && worstRise <= 0.0f);
    }
}

/// Contacts: another avatar's hand touches this one's head - OnEnter fires once, Constant holds, Proximity grows as
/// the hand goes deeper; the avatar's own hand is ignored unless allowed; capsule distance; cost for 2 x 2 avatars.
void TestContacts() {
    using namespace anim;
    CHECK(std::fabs(SegmentDistance({0, 0, 0}, {1, 0, 0}, {0.5f, 1, -1}, {0.5f, 1, 1}) - 1.0f) < 1e-5f &&
          std::fabs(SegmentDistance({0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}) - 1.0f) < 1e-5f);
    ContactSystem c;
    ContactReceiver head;
    head.shape = {{0, 1.6f, 0}, {0, 1.6f, 0}, 0.12f}, head.tags = {"Hand"}, head.owner = 1, head.param = "Boop", head.mode = ContactReceiver::Mode::OnEnter;
    c.AddReceiver(head);
    head.param = "Touched", head.mode = ContactReceiver::Mode::Constant;
    c.AddReceiver(head);
    head.param = "Near", head.mode = ContactReceiver::Mode::Proximity, head.shape.radius = 0.3f;
    c.AddReceiver(head);
    ContactSender own; // avatar 1's own hand, right on its head: ignored
    own.shape = {{0, 1.6f, 0.05f}, {0, 1.6f, 0.05f}, 0.05f}, own.tags = {"Hand", "HandL"}, own.owner = 1;
    c.AddSender(own);
    ContactSender other;
    other.shape = {{0, 1.6f, 1.0f}, {0, 1.6f, 1.0f}, 0.05f}, other.tags = {"Hand", "HandR"}, other.owner = 2, other.velocity = {0, 0, -1};
    const int hand = c.AddSender(other);
    Params p1, p2;
    auto lookup = [&](std::uint32_t o) { return o == 1 ? &p1 : o == 2 ? &p2 : nullptr; };
    int boops = 0;
    float nearAt20 = 0, nearAt5 = 0;
    bool touchedAt5 = false, touchedFar = true;
    for (int f = 0; f <= 50; ++f) { // the hand comes in from 1 m to 0 at 2 cm per frame
        c.Sender(hand).shape.a = c.Sender(hand).shape.b = {0, 1.6f, 1.0f - 0.02f * f};
        c.Update(lookup);
        if (p1.Trigger("Boop")) { ++boops, p1.ConsumeTrigger("Boop"); }
        const float z = 1.0f - 0.02f * f;
        if (std::fabs(z - 0.20f) < 1e-3f) { nearAt20 = p1.Float("Near"); }
        if (std::fabs(z - 0.06f) < 1e-3f) { nearAt5 = p1.Float("Near"), touchedAt5 = p1.Bool("Touched"); }
        if (std::fabs(z - 0.5f) < 1e-3f) { touchedFar = p1.Bool("Touched"); }
    }
    std::printf("contacts: boops %d (once), touched far %d / at 6 cm %d, proximity at 20 cm %.2f, at 6 cm %.2f, pairs tested %u\n", boops, touchedFar, touchedAt5, nearAt20, nearAt5, c.PairsTested());
    CHECK(boops == 1 && !touchedFar && touchedAt5 && nearAt20 > 0.45f && nearAt20 < 0.55f && nearAt5 > 0.95f && c.States()[0].relativeVelocity.z == -1.0f);
    c.Receiver(1).allowSelf = true;
    c.Sender(hand).enabled = false;
    c.Update(lookup);
    CHECK(p1.Bool("Touched")); // (its own hand counts now)
    c.RemoveOwner(2);
    CHECK(c.States().size() == 3);
    // the standard set from the test humanoid
    gltf::Model model = TestHumanoid();
    const HumanoidRig rig = HumanoidRig::Detect(anim::Skeleton::FromModel(model));
    PoseEditor pose(model, Mat4::Identity());
    ContactSystem s;
    const auto ids = StandardContacts(s, pose, rig, 7);
    CHECK(ids.size() == 6 && s.Sender(ids[2]).tags[1] == "HandL");
}

/// Built-in avatar parameters: tracking type from what is tracked, AFK after the headset is off for afkDelay (not
/// for a quick adjustment), root-local velocity, turn rate, upright.
void TestAvatarState() {
    using namespace anim;
    AvatarState st;
    Params p;
    AvatarStateInput in;
    in.headPosition = {0, 1.6f, 0}, in.handsTracked = {true, true}, in.dt = 0.1f;
    st.Update(in, p);
    const float t3 = p.Float("TrackingType");
    in.hipTracked = true, in.feetTracked = {true, true};
    st.Update(in, p);
    const float t6 = p.Float("TrackingType");
    in.hmdPresent = false;
    for (int i = 0; i < 5; ++i) { st.Update(in, p); } // 0.5 s off: adjusting
    const bool afkShort = p.Bool("AFK");
    for (int i = 0; i < 6; ++i) { st.Update(in, p); } // 1.1 s
    const bool afkLong = p.Bool("AFK");
    in.hmdPresent = true;
    in.yaw = 1.5707963f, in.velocity = {-1.2f, 0, 0}; // facing -x (turned left), walking forward
    st.Update(in, p);
    in.yaw += 0.05f, in.headPosition.y = 0.8f;
    st.Update(in, p);
    std::printf("avatar state: tracking %.0f / %.0f, AFK after 0.5 s off %d, after 1.1 s %d, forward %.2f right %.2f m/s, turn %.2f rad/s, upright %.2f\n",
                t3, t6, afkShort, afkLong, p.Float("VelocityZ"), p.Float("VelocityX"), p.Float("AngularY"), p.Float("Upright"));
    CHECK(t3 == 3 && t6 == 6 && !afkShort && afkLong && !p.Bool("AFK") && std::fabs(p.Float("VelocityZ") - 1.2f) < 0.01f && std::fabs(p.Float("VelocityX")) < 0.06f);
    CHECK(std::fabs(p.Float("AngularY") - 0.5f) < 1e-3f && std::fabs(p.Float("Upright") - 0.5f) < 1e-3f);
}

/// Lip sync: synthetic vowels (a 120 Hz voice through two formant resonances), a hiss and silence - the analyser picks
/// the right mouth shape for each.
void TestVisemes() {
    using audio::Viseme;
    constexpr int rate = 48000;
    audio::VisemeAnalyzer lips(rate);
    auto vowel = [&](float f1, float f2, float seconds) { // harmonics of 120 Hz weighted by resonances at f1, f2
        std::vector<float> out(std::size_t(seconds * rate));
        for (std::size_t i = 0; i < out.size(); ++i) {
            float v = 0;
            for (int h = 1; h * 120 < 5000; ++h) {
                const float f = 120.0f * h;
                auto res = [&](float fc, float bw) { const float x = (f - fc) / bw; return 1.0f / (1.0f + x * x); };
                v += (res(f1, 80) + 0.7f * res(f2, 110)) * std::sin(6.2831853f * f * float(i) / rate) / std::sqrt(float(h));
            }
            out[i] = 0.05f * v;
        }
        return out;
    };
    struct Case { const char* name; Viseme want; std::vector<float> audio; };
    std::uint32_t seed = 7;
    std::vector<float> hiss(rate / 2), quiet(rate / 2, 0.0f);
    for (std::size_t i = 1; i < hiss.size(); ++i) { seed = seed * 1664525u + 1013904223u; const float w = float(seed >> 8) / float(1u << 23) - 1.0f; hiss[i] = 0.1f * (w - 0.95f * (hiss[i - 1] / 0.1f)); } // (high-passed noise)
    std::vector<Case> cases = {{"a", Viseme::aa, vowel(750, 1200, 0.5f)}, {"e", Viseme::E, vowel(550, 1850, 0.5f)}, {"i", Viseme::ih, vowel(300, 2250, 0.5f)},
                               {"o", Viseme::oh, vowel(520, 880, 0.5f)}, {"u", Viseme::ou, vowel(320, 820, 0.5f)}, {"s", Viseme::SS, hiss}, {"silence", Viseme::Sil, quiet}};
    int right = 0;
    for (const Case& c : cases) {
        lips.Push(c.audio);
        Viseme best = Viseme::Sil;
        for (int v = 0; v < int(Viseme::kCount); ++v) { if (lips.Weight(Viseme(v)) > lips.Weight(best)) { best = Viseme(v); } }
        std::printf("  viseme %-7s -> %-3s (%.2f), F1 %.0f F2 %.0f, volume %.2f\n", c.name, audio::VisemeName(best), lips.Weight(best), lips.F1(), lips.F2(), lips.Volume());
        right += best == c.want;
    }
    std::printf("visemes: %d of %zu right\n", right, cases.size());
    CHECK(right == int(cases.size()) && lips.VrmWeight("aa") < 0.05f);
}

/// Leaning on a wall behind (after standing still, not while walking), a push that tips the upper body and recovers,
/// and two characters holding hands (both hands reach the shared grip).
void TestSocial() {
    using namespace anim;
    gltf::Model model = TestHumanoid();
    const Skeleton skeleton = Skeleton::FromModel(model);
    const HumanoidRig rig = HumanoidRig::Detect(skeleton);
    struct WallBehind final : IAnimationProbe { // the character faces -z; a wall at z = +0.35 behind it
        std::optional<ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
            if (d.z <= 1e-4f) { return std::nullopt; }
            const float t = (0.35f - o.z) / d.z;
            if (t < 0 || t > max) { return std::nullopt; }
            return ProbeHit{o + d * t, {0, 0, -1}, t};
        }
    } wall;
    auto chestZ = [&](bool moving, int frames) {
        gltf::Model m = model;
        LeanOnWall lean;
        float z = 0;
        for (int f = 0; f < frames; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, Mat4::Identity());
            lean.Update(pose, rig, wall, {0, 0, -1}, {0, 1, 0}, moving, 1.0f / 60);
            z = pose.Position(rig.chest >= 0 ? rig.chest : rig.spine).z;
        }
        return std::pair<float, float>{z, lean.Weight()};
    };
    gltf::Model rest = model;
    ApplyToModel(skeleton.rest, rest);
    const float z0 = PoseEditor(rest, Mat4::Identity()).Position(rig.chest >= 0 ? rig.chest : rig.spine).z;
    const auto [zStill, wStill] = chestZ(false, 180);
    const auto [zEarly, wEarly] = chestZ(false, 30);
    const auto [zWalk, wWalk] = chestZ(true, 180);
    std::printf("social: lean - chest z %.3f -> %.3f after 3 s still (wall 0.35, back 0.12 thick), %.3f after 0.5 s, %.3f walking; weight %.2f\n", z0, zStill, zEarly, zWalk, wStill);
    CHECK(wStill == 1.0f && std::fabs(zStill - (0.35f - 0.12f)) < 0.03f && std::fabs(zEarly - z0) < 1e-4f && std::fabs(zWalk - z0) < 1e-4f);
    { // a push from the front-right at 1.5 m/s
        gltf::Model m = model;
        BumpReaction bump;
        float peak = 0, at1s = 0;
        for (int f = 0; f < 90; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, Mat4::Identity());
            if (f == 0) { bump.Bump(pose, rig, {0.2f, 1.3f, -0.3f}, {0, 0, 1.5f}); }
            bump.Update(pose, rig, 1.0f / 60);
            peak = std::max(peak, bump.Angle());
            if (f == 59) { at1s = bump.Angle(); }
        }
        std::printf("social: bump - upper body turns %.3f rad at most (want ~%.3f), %.4f after 1 s\n", peak, std::min(0.35f * 1.5f, 0.6f), at1s);
        CHECK(peak > 0.4f && peak < 0.6f && at1s < 0.02f);
    }
    { // two characters side by side 0.7 m apart: left one's right hand holds right one's left hand
        gltf::Model ma = model, mb = model;
        ApplyToModel(skeleton.rest, ma), ApplyToModel(skeleton.rest, mb);
        Reach ra, rb;
        float gap = 1;
        bool reachable = false;
        for (int f = 0; f < 40; ++f) {
            ApplyToModel(skeleton.rest, ma), ApplyToModel(skeleton.rest, mb);
            PoseEditor a(ma, Mat4::Translation({-0.35f, 0, 0})), b(mb, Mat4::Translation({0.35f, 0, 0}));
            const HandHoldGrip g = HandHold(a, rig, 1, b, rig, 0);
            reachable = g.reachable;
            ra.goal[1] = {g.point, g.normalA, true}, rb.goal[0] = {g.point, g.normalB, true};
            ra.Update(a, rig, {0, 1, 0}, 1.0f / 60), rb.Update(b, rig, {0, 1, 0}, 1.0f / 60);
            gap = (a.Position(rig.hand[1]) - b.Position(rig.hand[0])).Length();
        }
        std::printf("social: hand hold - hands %.3f m apart (palms 2 x 4 cm off the grip), reachable %d\n", gap, reachable);
        CHECK(reachable && gap < 0.1f);
    }
    { // the same through ProceduralRig: HoldHands sets both Reach goals, LeanOnWall runs as a layer
        gltf::Model ma = model, mb = model;
        ProceduralRig pa(skeleton), pb(skeleton);
        pa.feetOn = pb.feetOn = false;
        LeanOnWall lean;
        pa.layers.push_back(&lean);
        const Mat4 wa = Mat4::Translation({-0.35f, 0, 0}), wb = Mat4::Translation({0.35f, 0, 0});
        bool holding = false;
        float gap = 1;
        for (int f = 0; f < 120; ++f) {
            ApplyToModel(skeleton.rest, ma), ApplyToModel(skeleton.rest, mb);
            holding = HoldHands(ma, wa, pa, 1, mb, wb, pb, 0);
            pa.Update(ma, wa, &wall, {0, 0, -1}, false, 1.0f / 60), pb.Update(mb, wb, &wall, {0, 0, -1}, false, 1.0f / 60);
            gap = (PoseEditor(ma, wa).Position(rig.hand[1]) - PoseEditor(mb, wb).Position(rig.hand[0])).Length();
        }
        std::printf("social: rig layers - hands %.3f m apart, lean weight %.2f after 2 s\n", gap, lean.Weight());
        CHECK(holding && gap < 0.1f && lean.Weight() > 0.6f);
    }
    { // a hug: A at z = +0.2 facing -z, B at z = -0.2 turned to face +z; each the other's partner
        gltf::Model ma = model, mb = model;
        const Mat4 wa = Mat4::Translation({0, 0, 0.2f}), wb = Mat4::Translation({0, 0, -0.2f}) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 3.14159265f));
        Hug ha, hb;
        hb.settings.highRight = false;
        ha.active = hb.active = true;
        float behind = 0, weight = 0;
        Vec3 handA{}, chestB{};
        for (int f = 0; f < 60; ++f) {
            ApplyToModel(skeleton.rest, ma), ApplyToModel(skeleton.rest, mb);
            PoseEditor a(ma, wa), b(mb, wb);
            ha.partner = HugPartner::From(b, rig, {0, 0, 1}), hb.partner = HugPartner::From(a, rig, {0, 0, -1});
            const IPoseLayer::Context c{nullptr, {0, 0, -1}, {0, 1, 0}, false, 1.0f / 60, 1.0f, nullptr};
            IPoseLayer::Context cb = c;
            cb.forward = {0, 0, 1};
            ha.Apply(a, rig, c), hb.Apply(b, rig, cb);
            handA = a.Position(rig.hand[1]), chestB = b.Position(rig.chest >= 0 ? rig.chest : rig.spine);
            behind = Dot(handA - chestB, Vec3{0, 0, 1}) * -1.0f; // B faces +z: behind B is -z
            weight = ha.Weight();
        }
        std::printf("social: hug - A's right hand %.3f m behind B's chest centre (x %.2f), weight %.2f\n", behind, handA.x - chestB.x, weight);
        CHECK(weight == 1.0f && behind > 0.05f && std::fabs(handA.x - chestB.x) < 0.25f);
    }
    { // grip selection for the right hand: out of reach, behind the wall, across the body, a good one in front
        gltf::Model m = model;
        ApplyToModel(skeleton.rest, m);
        PoseEditor pose(m, Mat4::Identity());
        const Vec3 shoulder = pose.Position(rig.upperArm[1]), other = pose.Position(rig.upperArm[0]);
        const Vec3 out = Vec3{shoulder.x - other.x, 0, 0}.Normalized();
        const GripPoint grips[] = {{shoulder + Vec3{0, 0, -2.0f}, {0, 0, 1}},          // 0: too far
                                   {shoulder + Vec3{0, 0, 0.3f}, {0, 0, -1}},           // 1: behind the shoulder, past the pane
                                   {other + out * -0.3f + Vec3{0, 0, -0.3f}, {0, 0, 1}}, // 2: over on the left side
                                   {shoulder + Vec3{0, -0.1f, -0.4f}, {0, 0, 1}},       // 3: in front, palm-first
                                   {shoulder + Vec3{0, -0.1f, -0.42f}, {0, 0, 1}}};     // 4: nearly the same as 3
        struct Blocker final : IAnimationProbe { // a pane between the shoulder and grip 1 (z 0.15)
            Vec3 s;
            std::optional<ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
                if (d.z <= 1e-4f) { return std::nullopt; }
                const float t = (s.z + 0.15f - o.z) / d.z;
                return t >= 0 && t <= max ? std::optional<ProbeHit>(ProbeHit{o + d * t, {0, 0, -1}, t}) : std::nullopt;
            }
        } blocker;
        blocker.s = shoulder;
        const GripChoice pick = SelectGrip(pose, rig, 1, grips, &blocker);
        const GripChoice keep = SelectGrip(pose, rig, 1, grips, &blocker, 4);
        const GripChoice noProbe = SelectGrip(pose, rig, 1, std::span<const GripPoint>(grips, 3));
        std::printf("social: grip - picked %d (want 3), held 4 stays %d, without the probe among 0-2 picks %d (want 1)\n", pick.index, keep.index, noProbe.index);
        CHECK(pick.index == 3 && keep.index == 4 && noProbe.index == 1);
    }
}

/// SVG: parse + rasterise a test card (rect, rounded rect, circle with stroke, an even-odd ring, a linear gradient,
/// a path with curves and an arc, a transformed group) and check pixels where the shapes are.
void TestSvg() {
    const char* text = R"svg(<?xml version="1.0"?>
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#000"/><stop offset="1" stop-color="#fff"/></linearGradient></defs>
  <rect x="0" y="0" width="50" height="50" fill="red"/>
  <circle cx="75" cy="25" r="15" fill="blue" stroke="#00ff00" stroke-width="6"/>
  <path fill-rule="evenodd" fill="black" d="M10 60 h30 v30 h-30 z M18 68 h14 v14 h-14 z"/>
  <rect x="55" y="55" width="40" height="10" fill="url(#g)"/>
  <g transform="translate(55 70) scale(0.5)"><path d="M0 0 C 20 -20, 60 -20, 80 0 A 20 20 0 0 1 40 30 Q 20 40 0 0 Z" style="fill:orange;stroke:none"/></g>
</svg>)svg";
    const SvgImage svg = ParseSvg(text);
    const std::vector<std::uint8_t> px = RasterizeSvg(svg, 100, 100);
    auto at = [&](int x, int y) { const std::uint8_t* p = &px[std::size_t((y * 100 + x) * 4)]; return std::array<int, 4>{p[0], p[1], p[2], p[3]}; };
    const auto red = at(25, 25), blue = at(75, 25), ring = at(75, 10 + 1), hole = at(25, 75), solid = at(13, 75), gradL = at(57, 60), gradR = at(93, 60), orange = at(70, 72), empty = at(99, 99);
    std::printf("svg: %zu shapes; red (%d %d %d %d) blue (%d %d %d) stroke (%d %d %d) hole alpha %d solid alpha %d gradient %d -> %d orange (%d %d %d) empty alpha %d\n",
                svg.shapes.size(), red[0], red[1], red[2], red[3], blue[0], blue[1], blue[2], ring[0], ring[1], ring[2], hole[3], solid[3], gradL[0], gradR[0], orange[0], orange[1], orange[2], empty[3]);
    if (macro::testing::TestArg("svg-dump")) { // (a PPM to look at)
        if (std::FILE* f = std::fopen(macro::testing::TestArg("svg-dump"), "wb")) {
            std::fprintf(f, "P6 100 100 255\n");
            for (std::size_t i = 0; i < 100 * 100; ++i) { const int a = px[i * 4 + 3]; for (int c = 0; c < 3; ++c) { std::fputc(px[i * 4 + std::size_t(c)] * a / 255 + 255 - a, f); } }
            std::fclose(f);
        }
    }
    CHECK(svg.error.empty() && svg.shapes.size() == 5);
    CHECK(red[0] == 255 && red[1] == 0 && red[3] == 255 && blue[2] == 255 && blue[0] == 0 && ring[1] > 200 && ring[2] < 60);
    CHECK(hole[3] == 0 && solid[3] == 255 && gradL[0] < 40 && gradR[0] > 215 && orange[0] > 240 && orange[1] > 140 && orange[1] < 190 && empty[3] == 0);
}

/// Local multiplayer actions: one base map turned into each player's (keyboard WASD / arrows, own gamepads).
void TestPlayerActions() {
    ActionDesc steer;
    steer.name = "steer", steer.type = ActionType::Axis;
    steer.bindings = {InputBinding::FromKeyAxis(Key::A, Key::D)};
    InputBinding pad;
    pad.source = InputBinding::Source::GamepadAxis, pad.gamepadAxis = GamepadAxis::LeftX;
    steer.bindings.push_back(pad);
    InputBinding mouse;
    mouse.source = InputBinding::Source::MouseJoystickX;
    steer.bindings.push_back(mouse);
    const ActionDesc p1 = PlayerAction(steer, 0, {0, true, {}});
    const ActionDesc p2 = PlayerAction(steer, 1, {1, true, ArrowKeysForWasd()});
    const ActionDesc p3 = PlayerAction(steer, 2, {2, false, {}});
    std::printf("player actions: %s %zu bindings, %s %zu (keys %d/%d, pad %d), %s %zu\n", p1.name.c_str(), p1.bindings.size(), p2.name.c_str(), p2.bindings.size(),
                int(p2.bindings[0].negativeKey), int(p2.bindings[0].key), p2.bindings[1].gamepadIndex, p3.name.c_str(), p3.bindings.size());
    CHECK(p1.name == "p1.steer" && p1.bindings.size() == 3 && p1.bindings[1].gamepadIndex == 0);
    CHECK(p2.bindings.size() == 2 && p2.bindings[0].negativeKey == Key::Left && p2.bindings[0].key == Key::Right && p2.bindings[1].gamepadIndex == 1);
    CHECK(p3.bindings.size() == 1 && p3.bindings[0].source == InputBinding::Source::GamepadAxis && p3.bindings[0].gamepadIndex == 2);
}

/// Immediate-mode UI: clicks, a checkbox, a slider drag, typing into a text field, dragging a window by its title,
/// raising a window by clicking it, and the draw list it hands to a renderer.
/// imui tables, plots, colour widgets and keyboard navigation.
/// Crash reports: a report written as by the handler (with the log tail), found and dismissed; on POSIX a child
/// process that really crashes leaves a report.
void TestCrashReports() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "macro_crash_test";
    std::error_code ec;
    fs::remove_all(dir, ec), fs::create_directories(dir, ec);
    CHECK(crash::Install(dir.string(), "CrashTest", "1.0"));
    auto tail = crash::LogTail();
    tail->Write(LogLevel::Info, "Game", "loading level 3");
    tail->Write(LogLevel::Warning, "Physics", "body 12 fell out of the world");
    const std::string path = crash::WriteTestReport(6);
    auto reports = crash::PendingReports(dir.string());
    std::string text;
    { // (closed before Dismiss: Windows cannot delete a file that is still open)
        std::ifstream f(path);
        text.assign(std::istreambuf_iterator<char>(f), {});
    }
    CHECK(reports.size() == 1 && reports[0].summary.find(" at 0x") != std::string::npos && text.find("CrashTest 1.0") != std::string::npos &&
          text.find("body 12 fell out of the world") != std::string::npos && text.find("stack:") != std::string::npos);
    if (!reports.empty()) { crash::Dismiss(reports[0]); }
    CHECK(crash::PendingReports(dir.string()).empty());
#if !defined(_WIN32) && !defined(__wasi__)
    std::fflush(stdout);
    const pid_t child = fork();
    if (child == 0) { // the child crashes for real (a null write) - the parent checks the report it leaves
        volatile int* nowhere = nullptr;
        *nowhere = 1;
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    reports = crash::PendingReports(dir.string());
    std::string childText;
    if (!reports.empty()) { std::ifstream g(reports.back().path); childText.assign((std::istreambuf_iterator<char>(g)), {}); }
    std::printf("crash report: child %s, report \"%s\"\n", WIFSIGNALED(status) ? "died of a signal" : "exited", reports.empty() ? "none" : reports.back().summary.c_str());
    CHECK(WIFSIGNALED(status) && reports.size() == 1 && reports[0].summary.starts_with("SIGSEGV") && childText.find("loading level 3") != std::string::npos);
#endif
    crash::Uninstall();
    fs::remove_all(dir, ec);
}

/// Save games: save / load, header, migrations, refusing newer saves, damage -> backup, autosave rotation, missing
/// content, world round trip.
void TestSaveGames() {
    VirtualFileSystem files;
    files.Mount("save", std::make_unique<MemoryMount>());
    std::string error;
    auto obj = [](std::vector<Json::Member> m) { return Json::MakeObject(std::move(m)); };
    {
        save::SaveSystem v1(files, {.version = 1, .build = "0.9"});
        CHECK(v1.Save("slot1", obj({{"gold", Json::MakeNumber(5)}}), {.label = "Harbour", .playSeconds = 61.5, .content = {"dlc.islands"}}, &error));
        CHECK(!v1.Save("../evil", obj({}), {}, &error) && error == "bad slot name");
    }
    // version 2 renamed gold -> coins
    save::SaveSystem saves(files, {.version = 2, .build = "1.0", .autosaves = 2});
    saves.AddMigration(1, [](const Json& d) { return Json::MakeObject({{"coins", d["gold"]}}); });
    const std::string mounted[] = {"base"};
    auto loaded = saves.Load("slot1", &error, mounted);
    CHECK(loaded && loaded->data["coins"].Int() == 5 && !loaded->data.Has("gold") && loaded->info.label == "Harbour" && loaded->info.version == 1 &&
          loaded->info.build == "0.9" && loaded->info.playSeconds == 61.5 && loaded->missingContent.size() == 1 && loaded->missingContent[0] == "dlc.islands" && !loaded->fromBackup);
    // a save from a newer build is refused
    {
        save::SaveSystem v3(files, {.version = 3, .build = "2.0"});
        CHECK(v3.Save("future", obj({}), {}, &error));
    }
    CHECK(!saves.Load("future", &error) && error.find("newer version") != std::string::npos);
    // overwrite slot1 (the old one becomes the backup), then damage the file: loading falls back to the backup
    CHECK(saves.Save("slot1", obj({{"coins", Json::MakeNumber(9)}}), {}, &error));
    auto text = files.ReadText(Uri("save://saves/slot1.save"));
    if (text) { (*text)[text->size() - 4] ^= 1; files.WriteText(Uri("save://saves/slot1.save"), *text); }
    loaded = saves.Load("slot1", &error);
    CHECK(loaded && loaded->fromBackup && loaded->data["coins"].Int() == 5);
    // autosaves rotate through two slots
    const std::string a = saves.Autosave(obj({{"n", Json::MakeNumber(1)}}), {}, &error), b = saves.Autosave(obj({{"n", Json::MakeNumber(2)}}), {}, &error);
    CHECK(a == "autosave-0" && b == "autosave-1");
    bool autosaveListed = false;
    for (const save::Info& i : saves.List()) { autosaveListed |= i.autosave && i.slot == "autosave-1"; }
    CHECK(autosaveListed && saves.List().size() >= 4);
    CHECK(saves.Delete("future") && !saves.Load("future", &error));
    // the world round trip
    World w;
    const Entity e = w.Create();
    w.Add(e, Name{"Chest"});
    const Json data = save::WorldToJson(w);
    CHECK(saves.Save("world", data, {}, &error));
    World w2;
    loaded = saves.Load("world", &error);
    CHECK(loaded && save::JsonToWorld(w2, loaded->data, &error));
    bool found = false;
    w2.Each<Name>([&](Entity, const Name& n) { found |= std::string_view(n.text.data()) == "Chest"; });
    CHECK(found && save::Crc32("123456789") == 0xCBF43926u);
}

void TestImuiMenus() {
    // the safe zone on its own: row on the left, sub-menu to its right
    const Rect row{{10, 40}, {110, 60}}, sub{{112, 36}, {232, 160}};
    CHECK(imui::InMenuSafeZone({60, 70}, {60, 50}, row, sub) == false);   // straight down: not heading to the sub-menu
    CHECK(imui::InMenuSafeZone({100, 70}, {60, 50}, row, sub));          // diagonally towards it, over the next row
    CHECK(imui::InMenuSafeZone({111, 100}, {60, 50}, row, sub));         // the gap
    CHECK(imui::InMenuSafeZone({150, 150}, {60, 50}, row, sub));         // inside it
    CHECK(!imui::InMenuSafeZone({100, 20}, {60, 50}, row, sub));         // up and away
    imui::Context ui;
    std::string picked;
    bool grid = false;
    auto frame = [&](Vec2 mouse, bool down, float dt = 1.0f / 60.0f) {
        imui::Input in;
        in.viewport = {800, 600}, in.mouse = mouse, in.mouseDown[0] = down, in.dt = dt;
        ui.BeginFrame(in);
        if (ui.Begin("Main", {0, 0}, {400, 300})) {
            if (ui.BeginMenuBar()) {
                if (ui.BeginMenu("File")) {
                    if (ui.MenuItem("New", "Ctrl+N")) { picked = "new"; }
                    if (ui.BeginMenu("Recent")) {
                        for (const char* f : {"a.txt", "b.txt", "c.txt", "d.txt", "e.txt", "f.txt"}) { if (ui.MenuItem(f)) { picked = f; } }
                        ui.EndMenu();
                    }
                    if (ui.MenuItem("Open")) { picked = "open"; }
                    ui.MenuSeparator();
                    if (ui.MenuItem("Quit")) { picked = "quit"; }
                    ui.EndMenu();
                }
                if (ui.BeginMenu("View")) { ui.MenuItem("Grid", {}, &grid); ui.EndMenu(); }
                ui.EndMenuBar();
            }
            ui.Button("Under");
        }
        ui.End();
        ui.EndFrame();
    };
    auto find = [&](std::string_view text) -> std::optional<Vec2> {
        for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text && d.text == text) { return Vec2{d.rect.min.x + 6, d.rect.min.y + 7}; } }
        return std::nullopt;
    };
    frame({-5, -5}, false);
    const auto file = find("File");
    CHECK(file.has_value());
    if (!file) { return; }
    frame(*file, true), frame(*file, false), frame(*file, false);
    CHECK(ui.AnyMenuOpen() && find("Recent") && !find("a.txt"));
    const Vec2 recent = *find("Recent");
    frame(recent, false), frame(recent, false), frame(recent, false);
    CHECK(find("a.txt").has_value());
    const Vec2 open = *find("Open");
    const auto e = find("e.txt");
    CHECK(e && e->x > recent.x + 60);
    // diagonal travel over "Open" towards the sub-menu: stays open
    const Vec2 over{recent.x + 85, open.y}; // (inside the File popup, short of its right edge)
    frame({(recent.x + over.x) * 0.5f, (recent.y + over.y) * 0.5f}, false), frame(over, false);
    CHECK(find("a.txt").has_value());
    // lingering there: the grace time runs out and "Open" wins
    for (int i = 0; i < 30; ++i) { frame(over, false); }
    CHECK(!find("a.txt"));
    // straight down from the row: closes at once
    frame(recent, false), frame(recent, false), frame(recent, false);
    CHECK(find("a.txt").has_value());
    frame({recent.x, open.y}, false), frame({recent.x, open.y}, false);
    CHECK(!find("a.txt"));
    // pick c.txt in the sub-menu (picked on release; everything closes)
    frame(recent, false), frame(recent, false), frame(recent, false);
    const Vec2 c = *find("c.txt");
    frame({(recent.x + c.x) * 0.5f, (recent.y + c.y) * 0.5f}, false), frame(c, false), frame(c, false);
    frame(c, true), frame(c, false);
    CHECK(picked == "c.txt" && !ui.AnyMenuOpen());
    // the bar slides: with File open, hovering View switches; a checkable item toggles; a click outside closes
    frame(*file, true), frame(*file, false), frame(*file, false);
    const Vec2 view = *find("View");
    frame(view, false), frame(view, false), frame(view, false);
    CHECK(find("Grid") && !find("Recent"));
    const Vec2 g = *find("Grid");
    frame(g, false), frame(g, false), frame(g, true), frame(g, false);
    CHECK(grid && !ui.AnyMenuOpen());
    frame(*file, true), frame(*file, false), frame(*file, false);
    frame({390, 290}, true), frame({390, 290}, false);
    CHECK(!ui.AnyMenuOpen());
    std::printf("imui menus: bar, sub-menus, safe triangle (diagonal keeps, lingering / straight down closes), pick on release, sliding bar\n");
}

void TestImuiImage() {
    imui::Context ui;
    int clicks = 0;
    auto frame = [&](Vec2 mouse, bool down) {
        imui::Input in;
        in.viewport = {400, 300}, in.mouse = mouse, in.mouseDown[0] = down;
        ui.BeginFrame(in);
        if (ui.Begin("Pics", {0, 0}, {300, 200})) {
            ui.Image(TextureId{5}, {32, 16}, Rect{{0.5f, 0}, {1, 0.5f}});
            if (ui.ImageButton("tile", TextureId{5}, {24, 24}, Rect{{0, 0}, {0.25f, 0.25f}}, true)) { ++clicks; }
        }
        ui.End();
        ui.EndFrame();
    };
    frame({-10, -10}, false);
    int images = 0;
    Rect button{};
    for (const imui::Draw& d : ui.Draws()) {
        if (d.kind == imui::Draw::Kind::Image) { ++images; CHECK(d.texture.value == 5); if (images == 2) { button = d.rect; CHECK(d.uv.max.x == 0.25f); } }
    }
    CHECK(images == 2 && button.max.x - button.min.x == 24);
    const Vec2 c = (button.min + button.max) * 0.5f;
    frame(c, true), frame(c, false);
    CHECK(clicks == 1);
}

void TestImuiWidgets() {
    imui::Context ui;
    int goes = 0, stops = 0, step = 0;
    float colour[4] = {0.5f, 0.25f, 1.0f, 1.0f}, picked[3] = {1, 0, 0}, slider = 5;
    std::vector<float> samples = {1, 3, 2, 5};
    auto frame = [&](Vec2 mouse, bool down, std::vector<imui::Input::KeyPress> keys = {}) {
        imui::Input in;
        in.viewport = {800, 600}, in.mouse = mouse, in.mouseDown[0] = down, in.keys = std::move(keys);
        ui.BeginFrame(in);
        if (ui.Begin("Widgets", {0, 0}, {600, 560})) {
            if (ui.Button("Go")) { ++goes; }
            if (ui.Button("Stop")) { ++stops; }
            ui.SliderFloat("s", &slider, 0, 10);
            if (ui.BeginTable("t", 3)) {
                const std::string_view heads[3] = {"a", "b", "c"};
                ui.TableHeaders(heads);
                for (int i = 0; i < 6; ++i) {
                    ui.TableNextColumn();
                    ui.Text(std::to_string(i));
                }
                ui.EndTable();
            }
            ui.PlotLines("lines", samples);
            ui.PlotHistogram("bars", samples);
            ui.ColorEdit("tint", colour);
            ui.ColorPicker("pick", picked);
        }
        ui.End();
        ui.EndFrame();
        ++step;
    };
    frame({-1, -1}, false);
    // the table: cell texts "0".."5", the second row below the first, three columns side by side
    std::map<std::string, Rect> texts;
    for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text) { texts[d.text] = d.rect; } }
    CHECK(texts.count("0") && texts.count("5") && texts.count("a") && texts["3"].min.y > texts["0"].min.y && texts["1"].min.x > texts["0"].min.x &&
          texts["2"].min.x > texts["1"].min.x && texts["3"].min.x == texts["0"].min.x && texts["a"].min.y < texts["0"].min.y);
    CHECK(texts.count("lines") && texts["lines"].min.y > texts["5"].min.y); // (layout continues under the table)
    int lines = 0;
    for (const imui::Draw& d : ui.Draws()) { lines += d.kind == imui::Draw::Kind::Line; }
    CHECK(lines >= 3); // (3 segments for 4 samples, plus any icons)
    // keyboard: Tab focuses Go, Enter presses it; Tab again: Stop; Space presses it; Tab: the slider, Right moves it 1 %
    frame({-1, -1}, false, {{Key::Tab, {}}});
    const auto goId = ui.NavFocus();
    frame({-1, -1}, false, {{Key::Enter, {}}});
    frame({-1, -1}, false, {{Key::Tab, {}}});
    frame({-1, -1}, false, {{Key::Space, {}}});
    frame({-1, -1}, false, {{Key::Tab, {}}});
    frame({-1, -1}, false, {{Key::Right, {}}, {Key::Right, {}}});
    CHECK(goId != 0 && goes == 1 && stops == 1 && std::fabs(slider - 5.2f) < 1e-4f);
    TextEdit::Modifiers shift;
    shift.shift = true;
    frame({-1, -1}, false, {{Key::Tab, shift}}); // back to Stop
    frame({-1, -1}, false, {{Key::Enter, {}}});
    CHECK(stops == 2);
    frame({-1, -1}, false, {{Key::Escape, {}}});
    CHECK(ui.NavFocus() == 0);
    // the colour edit: drag in the G channel's box to its right end -> 1.0
    Rect g{};
    for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text && d.text.rfind("G ", 0) == 0) { g = d.rect; } }
    const Vec2 at{g.min.x + 1, (g.min.y + g.max.y) * 0.5f};
    frame(at, false), frame(at, true), frame(at + Vec2{200, 0}, true), frame(at + Vec2{200, 0}, false);
    CHECK(colour[1] == 1.0f && colour[0] == 0.5f);
    // the picker: a press at the square's top-right corner -> full saturation and value at the current hue (red)
    Rect pick{};
    for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text && d.text == "pick") { pick = d.rect; } }
    const Vec2 corner{pick.min.x - ui.style.spacing - 16 - 6 - 2, pick.min.y + 1}; // (left of the hue bar, top row)
    picked[1] = 0.5f, picked[2] = 0.5f; // (a pale red)
    frame(corner, false), frame(corner, true), frame(corner, false);
    CHECK(picked[0] > 0.95f && picked[1] < 0.1f && picked[2] < 0.1f);
    // the profiler panel: summary, plots and a row per sample name (a GPU step among them)
    FrameProfiler prof;
    for (int f = 0; f < 30; ++f) {
        prof.BeginFrame();
        prof.Add("physics", FrameProfiler::Kind::Cpu, 1.5), prof.Add("lit pass", FrameProfiler::Kind::Gpu, 3.25);
        prof.EndFrame();
    }
    prof.BeginFrame();
    imui::Input in;
    ui.BeginFrame(in);
    if (ui.Begin("Profiler", {0, 0}, {640, 400})) { imui::ProfilerPanel(ui, prof); }
    ui.End();
    ui.EndFrame();
    bool physics = false, gpu = false, fps = false;
    for (const imui::Draw& d : ui.Draws()) {
        physics |= d.text == "physics", gpu |= d.text == "gpu", fps |= d.text.find(" fps ") != std::string::npos;
    }
    CHECK(physics && gpu && fps);
}

void TestImui() {
    imui::Context ui;
    bool on = false;
    float v = 1.0f;
    std::string name = "ab";
    int clicks = 0;
    auto frame = [&](Vec2 mouse, bool down, std::vector<char32_t> typed = {}, std::vector<imui::Input::KeyPress> keys = {}) {
        imui::Input in;
        in.viewport = {800, 600}, in.mouse = mouse, in.mouseDown[0] = down, in.typed = std::move(typed), in.keys = std::move(keys);
        ui.BeginFrame(in);
        if (ui.Begin("Tools", {20, 20}, {320, 220})) {
            if (ui.Button("Go")) { ++clicks; }     // y 52..74
            ui.Checkbox("on", &on);                 // y 79..101
            ui.SliderFloat("v", &v, 0.0f, 10.0f);   // y 106..128, track x 28..178
            ui.InputText("name", name);             // y 133..155
        }
        ui.End();
        ui.Begin("Other", {500, 300}, {200, 120});
        ui.Text("second window");
        ui.End();
        ui.EndFrame();
    };
    frame({40, 60}, false), frame({40, 60}, true), frame({40, 60}, false);       // click Go
    const bool overWindow = ui.WantMouse();
    frame({35, 90}, false), frame({35, 90}, true), frame({35, 90}, false);       // toggle the checkbox
    frame({30, 117}, false), frame({30, 117}, true), frame({103, 117}, true), frame({103, 117}, false); // slider to the middle
    frame({60, 144}, false), frame({60, 144}, true), frame({60, 144}, false);   // focus the text field
    const bool keyboard = ui.WantKeyboard();
    frame({60, 144}, false, {U'c', U'd'});
    frame({60, 144}, false, {}, {{Key::Backspace, {}}});
    frame({60, 144}, false, {}, {{Key::Enter, {}}});                             // submit: focus leaves
    const bool keyboardAfter = ui.WantKeyboard();
    // drag the window by its title bar 50 px right and down
    frame({120, 30}, false), frame({120, 30}, true), frame({170, 80}, true), frame({170, 80}, false);
    frame({800, 0}, false);
    bool foundGo = false;
    float goX = 0;
    for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text && d.text == "Go") { foundGo = true, goX = d.rect.min.x; } }
    // the second window first in the draw order until it is clicked
    auto firstTitle = [&] {
        for (const imui::Draw& d : ui.Draws()) { if (d.kind == imui::Draw::Kind::Text && (d.text == "Tools" || d.text == "Other")) { return d.text; } }
        return std::string();
    };
    const std::string before = firstTitle();
    frame({600, 360}, false), frame({600, 360}, true), frame({600, 360}, false);
    const std::string after = firstTitle();
    std::printf("imui: clicks %d, checkbox %d, slider %.2f, text '%s' (keyboard %d -> %d), mouse over window %d, Go drawn at x %.0f (after the drag), first drawn %s -> %s\n",
                clicks, on, v, name.c_str(), keyboard, keyboardAfter, overWindow, goX, before.c_str(), after.c_str());
    CHECK(clicks == 1 && on && std::fabs(v - 5.0f) < 0.1f && name == "abc" && keyboard && !keyboardAfter && overWindow);
    CHECK(foundGo && goX > 60.0f && before == "Other" && after == "Tools"); // (dragging raised Tools; clicking Other raises it back over Tools)
    { // docking: tabs on one edge, the free area, dragging a title onto an edge target, layout text round trip
        imui::Context d;
        d.DockWindow("A", imui::DockSide::Left);
        d.DockWindow("B", imui::DockSide::Left);
        bool shownA = false, shownB = false, shownC = false;
        auto dockFrame = [&](Vec2 mouse, bool down) {
            imui::Input in;
            in.viewport = {800, 600}, in.mouse = mouse, in.mouseDown[0] = down;
            d.BeginFrame(in);
            shownA = d.Begin("A"), d.End();
            shownB = d.Begin("B"), d.End();
            shownC = d.Begin("C", {300, 200}, {200, 150}), d.End();
            d.EndFrame();
        };
        dockFrame({-1, -1}, false);
        dockFrame({-1, -1}, false);
        CHECK(!shownA && shownB && shownC);                      // B docked last: its tab in front
        CHECK(d.FreeArea().min.x > 100 && d.FreeArea().max.x == 800);
        dockFrame({350, 210}, true);                             // C's title: press, drag to the right edge target
        dockFrame({600, 300}, true);
        dockFrame({775, 300}, true);
        dockFrame({775, 300}, false);
        dockFrame({-1, -1}, false);
        CHECK(shownC && d.FreeArea().max.x < 800);                // docked right
        const std::string layout = d.SaveLayout();
        imui::Context e;
        e.LoadLayout(layout);
        CHECK(e.SaveLayout() == layout || e.SaveLayout().size() == layout.size());
    }
}

/// Procedural animation and the animation graph on the test humanoid.
void TestAnimation() {
    using namespace anim;
    gltf::Model model = TestHumanoid();
    const Skeleton skeleton = Skeleton::FromModel(model);
    const HumanoidRig rig = HumanoidRig::Detect(skeleton);
    CHECK(rig.hips == 1 && rig.HasLegs() && rig.HasArms() && rig.head >= 0 && rig.eye[0] >= 0 && rig.eye[1] >= 0 && rig.shoulder[1] >= 0 && rig.toes[0] >= 0);
    CHECK(skeleton.names[std::size_t(rig.foot[0])].find("LeftFoot") != std::string::npos && skeleton.names[std::size_t(rig.hand[1])].find("RightHand") != std::string::npos);
    const Mat4 world = Mat4::Identity();
    {   // IK reaches a point in range
        gltf::Model m = model;
        PoseEditor pose(m, world);
        const Vec3 target{0.35f, 1.35f, -0.3f};
        pose.TwoBoneIk(rig.upperArm[1], rig.lowerArm[1], rig.hand[1], target, {0.4f, 1.0f, 0.2f}, 1.0f);
        CHECK((pose.Position(rig.hand[1]) - target).Length() < 0.002f);
    }
    struct Level final : IAnimationProbe { // floor y=0, a 0.2 m step for x > 0, a wall at x = 0.55
        std::optional<ProbeHit> Raycast(Vec3 o, Vec3 d, float max) const override {
            if (d.y < -0.5f) {
                const float h = o.x > 0 ? 0.2f : 0.0f, t = (o.y - h) / -d.y;
                if (t >= 0 && t <= max) { return ProbeHit{o + d * t, {0, 1, 0}, t}; }
            }
            if (d.x > 0.5f) {
                const float t = (0.55f - o.x) / d.x;
                if (t >= 0 && t <= max) { return ProbeHit{o + d * t, {-1, 0, 0}, t}; }
            }
            return std::nullopt;
        }
    } level;
    {   // feet: the right foot steps up 0.2 m, hips stay with the lower (left) foot
        gltf::Model m = model;
        FootPlacement feet;
        for (int f = 0; f < 120; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, world);
            feet.Update(pose, rig, level, {0, 1, 0}, 1.0f / 60);
        }
        PoseEditor pose(m, world);
        const float l = pose.Position(rig.foot[0]).y, r = pose.Position(rig.foot[1]).y;
        std::printf("anim: feet on a step: left %.3f right %.3f (ankle 0.10 / 0.30), pelvis %.3f\n", l, r, feet.PelvisOffset());
        CHECK(std::fabs(l - 0.10f) < 0.01f && std::fabs(r - 0.30f) < 0.01f && std::fabs(feet.PelvisOffset()) < 0.01f);
    }
    {   // stairs ahead: walking at 1 m/s towards the step, the right foot rises before it is over the step
        gltf::Model m = model;
        float early = 0, earlyOff = 0;
        for (int pass = 0; pass < 2; ++pass) {
            FootPlacement f;
            f.settings.lookAhead = pass == 0 ? 0.18f : 0.0f;
            for (int frame = 0; frame < 60; ++frame) {
                const Mat4 at = Mat4::Translation({-0.6f + frame / 60.0f, 0, 0});
                ApplyToModel(skeleton.rest, m);
                PoseEditor pose(m, at);
                f.Update(pose, rig, level, {0, 1, 0}, 1.0f / 60);
                const Vec3 foot = pose.Position(rig.foot[1]);
                if (foot.x > -0.08f && foot.x < -0.02f) { (pass == 0 ? early : earlyOff) = std::max(pass == 0 ? early : earlyOff, foot.y); }
            }
        }
        std::printf("anim: right ankle just before the step: %.3f with look-ahead, %.3f without (rest 0.10)\n", early, earlyOff);
        CHECK(early > 0.2f && earlyOff < 0.11f);
    }
    {   // planned step down: walking -x off the 0.2 m step, the hips start down before the feet leave it
        float withPlan = 0, without = 0;
        for (int pass = 0; pass < 2; ++pass) {
            gltf::Model m = model;
            FootPlacement f;
            FootstepPlanner planner;
            if (pass == 0) { f.plan = &planner; }
            for (int frame = 0; frame < 30; ++frame) {
                const float x = 0.6f - frame / 60.0f;
                CharacterSpring c;
                c.position = {x, 0, 0}, c.velocity = {-1, 0, 0};
                std::array<TrajectorySample, 10> path{};
                c.Predict({-1, 0, 0}, 1.5708f, 0.1f, path);
                planner.Plan(path, {0, 1, 0}, level, 0, 0.25f, 0.2f); // (the next foot lands in 0.25 s, 25 cm ahead)
                ApplyToModel(skeleton.rest, m);
                PoseEditor pose(m, Mat4::Translation({x, 0, 0}));
                f.Update(pose, rig, level, {0, 1, 0}, 1.0f / 60);
                if (frame == 29) { (pass == 0 ? withPlan : without) = f.PelvisOffset(); } // root at x = 0.12: both feet still up
            }
        }
        std::printf("anim: hips 12 cm before a 0.2 m step down: %.3f with the plan, %.3f without (both feet on the step: 0.2)\n", withPlan, without);
        CHECK(without > 0.17f && withPlan < without - 0.05f);
    }
    {   // foot locking: the clip's planted feet slide with the root (a mismatched walk speed); locked, they stay put
        float slideLocked = 0, slideFree = 0;
        for (int pass = 0; pass < 2; ++pass) {
            gltf::Model m = model;
            FootPlacement f;
            f.footLock = pass == 0;
            float start = 0;
            for (int frame = 0; frame < 12; ++frame) { // 1 cm per frame: 11 cm in all, under lockRelease
                ApplyToModel(skeleton.rest, m);
                PoseEditor pose(m, Mat4::Translation({-0.8f - 0.01f * frame, 0, 0}));
                f.Update(pose, rig, level, {0, 1, 0}, 1.0f / 60);
                const float x = pose.Position(rig.foot[0]).x;
                if (frame == 0) { start = x; }
                (pass == 0 ? slideLocked : slideFree) = std::fabs(x - start);
            }
        }
        std::printf("anim: foot lock: planted foot slid %.4f m locked, %.3f m free\n", slideLocked, slideFree);
        CHECK(slideLocked < 0.003f && slideFree > 0.1f);
    }
    {   // hand on the wall while walking along it
        gltf::Model m = model;
        HandOnWall hands;
        for (int f = 0; f < 60; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, world);
            hands.Update(pose, rig, level, {0, 0, -1}, {0, 1, 0}, true, 1.0f / 60);
        }
        PoseEditor pose(m, world);
        const float x = pose.Position(rig.hand[1]).x;
        std::printf("anim: hand on wall: weight %.2f, right hand x %.3f (wall 0.55, wrist 7 cm off)\n", hands.Weight(1), x);
        CHECK(hands.Weight(1) == 1.0f && hands.Weight(0) == 0.0f && std::fabs(x - 0.48f) < 0.03f);
    }
    {   // a T-posed model with no clips stands relaxed: arms down, elbows a little bent, run twice = no change
        gltf::Model m = model;
        ApplyToModel(skeleton.rest, m);
        PoseEditor pose(m, world);
        const float shoulderY = pose.Position(rig.upperArm[1]).y, handBefore = pose.Position(rig.hand[1]).y;
        RelaxBindPose(pose, rig, {0, 0, -1});
        const Vec3 hand = pose.Position(rig.hand[1]);
        RelaxBindPose(pose, rig, {0, 0, -1});
        std::printf("anim: relaxed bind pose: right hand %.2f m below the shoulder (was %.2f), %.3f m moved by a second call\n", shoulderY - hand.y, shoulderY - handBefore, (pose.Position(rig.hand[1]) - hand).Length());
        CHECK(shoulderY - hand.y > 0.35f && (pose.Position(rig.hand[1]) - hand).Length() < 1e-3f);
    }
    {   // sitting on a 0.45 m chair, hands on knees, then crossing the legs
        gltf::Model m = model;
        Sit sit;
        sit.seat = {{0, 0.45f, 0.05f}, {0, 0, -1}, {0, 0, -0.5f}, {}};
        sit.seated = true;
        for (int f = 0; f < 90; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, world);
            sit.Update(pose, rig, {0, 1, 0}, 1.0f / 60);
        }
        PoseEditor pose(m, world);
        const Vec3 hips = pose.Position(rig.hips), lf = pose.Position(rig.foot[0]), knee = pose.Position(rig.lowerLeg[0]), hand = pose.Position(rig.hand[0]);
        std::printf("anim: seated: hips %.2f %.2f %.2f, left foot y %.2f z %.2f, knee y %.2f, hand-knee %.2f m\n", hips.x, hips.y, hips.z, lf.y, lf.z, knee.y,
                    (hand - knee).Length());
        CHECK(std::fabs(hips.y - 0.54f) < 0.02f && lf.y < 0.15f && lf.z < -0.2f && knee.y > 0.4f && (hand - knee).Length() < 0.15f);
        sit.cross = Sit::Cross::LeftOverRight;
        for (int f = 0; f < 60; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor p2(m, world);
            sit.Update(p2, rig, {0, 1, 0}, 1.0f / 60);
        }
        PoseEditor p3(m, world);
        const Vec3 top = p3.Position(rig.foot[0]), otherKnee = p3.Position(rig.lowerLeg[1]), topKnee = p3.Position(rig.lowerLeg[0]);
        const Vec3 handL = p3.Position(rig.hand[0]), handR = p3.Position(rig.hand[1]);
        const float out = (topKnee.x - p3.Position(rig.upperLeg[0]).x) * (p3.Position(rig.upperLeg[0]).x < p3.Position(rig.upperLeg[1]).x ? -1.0f : 1.0f);
        std::printf("anim: legs crossed: ankle %.2f m from the other knee (%.2f above), top knee opens %.2f m outward, hands %.2f / %.2f m from knee / ankle\n",
                    (top - otherKnee).Length(), top.y - otherKnee.y, out, (handL - topKnee).Length(), (handR - top).Length());
        CHECK(top.y > otherKnee.y && (top - otherKnee).Length() < 0.15f && out > 0.05f && (handL - topKnee).Length() < 0.15f && (handR - top).Length() < 0.15f);
    }
    {   // gaze: a target 60 degrees to the right - eyes first (a saccade), head follows, eyes recentre
        CHECK(std::fabs(Gaze::SaccadeSeconds(10.0f * 3.14159265f / 180.0f) - 0.043f) < 0.001f);
        gltf::Model m = model;
        Gaze gaze;
        gaze.target = Vec3{2.0f * 0.866f, 1.62f, -2.0f * 0.5f};
        float eyeAt20ms = 0, headAt20ms = 0;
        for (int f = 0; f < 120; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, world);
            gaze.Update(pose, rig, {0, 0, -1}, {0, 1, 0}, 1.0f / 120);
            if (f == 4) { eyeAt20ms = gaze.EyeYaw(), headAt20ms = gaze.HeadYaw(); }
        }
        std::printf("anim: gaze 60 deg right: at 40 ms eyes %.2f head %.2f rad; after 1 s eyes %.2f head %.2f\n", eyeAt20ms, headAt20ms, gaze.EyeYaw(), gaze.HeadYaw());
        CHECK(eyeAt20ms > headAt20ms && eyeAt20ms > 0.05f && std::fabs(gaze.EyeYaw()) < 0.3f && gaze.HeadYaw() > 0.7f); // eyes lead, head carries most
        int blinks = 0;
        bool closed = false;
        gaze.target.reset();
        for (int f = 0; f < 60 * 120; ++f) {
            ApplyToModel(skeleton.rest, m);
            PoseEditor pose(m, world);
            gaze.Update(pose, rig, {0, 0, -1}, {0, 1, 0}, 1.0f / 120);
            if (gaze.Blink() > 0.9f && !closed) { ++blinks, closed = true; }
            if (gaze.Blink() < 0.1f) { closed = false; }
        }
        std::printf("anim: %d blinks in 60 s (people: ~10-25)\n", blinks);
        CHECK(blinks >= 8 && blinks <= 35);
    }
    {   // a door ahead: look at the handle, the right hand reaches it, follows it while it opens, lets go when open
        gltf::Model m = model;
        ProceduralRig rig(skeleton);
        rig.door.door = {{-0.5f, 0, -0.3f}, {1, 0, 0}, 0.9f, 1.15f, 0.0f, 1.1f}; // close: the test arms are short
        rig.door.active = true;
        DoorInteraction::Phase seen[3] = {};
        float handError = 1;
        for (int f = 0; f < 240; ++f) {
            if (f >= 60) { rig.door.door.angle = std::min(1.2f, (float(f) - 60) / 120.0f * 1.2f); } // the game swings the door
            ApplyToModel(skeleton.rest, m);
            rig.Update(m, world, nullptr, {0, 0, -1}, false, 1.0f / 60);
            if (f == 5) { seen[0] = rig.door.phase; }
            if (f == 66) {
                seen[1] = rig.door.phase;
                PoseEditor pose(m, world);
                const Reach::Goal& g = rig.reach.goal[std::size_t(rig.door.hand)];
                handError = (pose.Position(rig.rig.hand[std::size_t(rig.door.hand)]) - (g.point + g.normal * 0.04f)).Length();
                std::printf("anim: door handle at %.2f %.2f %.2f, shoulder distance %.2f\n", g.point.x, g.point.y, g.point.z, (pose.Position(rig.rig.upperArm[1]) - g.point).Length());
            }
        }
        seen[2] = rig.door.phase;
        std::printf("anim: door phases %d %d %d (2 reach, 3 hold, 4 released), right hand %.3f m from the moving handle\n", int(seen[0]), int(seen[1]), int(seen[2]), handError);
        CHECK(seen[0] == DoorInteraction::Phase::Reaching && seen[1] == DoorInteraction::Phase::Holding && seen[2] == DoorInteraction::Phase::Released);
        CHECK(rig.door.hand == 1 && handError < 0.08f);
    }
    {   // graph: a 1D blend space and a state machine with a trigger and a cross-fade
        gltf::Model m = model;
        auto clip = [&](const char* name, float angle) { // rotates the hips about y to `angle` over 1 s
            gltf::Animation a;
            a.name = name, a.duration = 1.0f;
            gltf::AnimationSampler s;
            s.components = 4, s.times = {0, 1};
            const Quat q = Quat::AxisAngle({0, 1, 0}, angle);
            s.values = {0, 0, 0, 1, q.x, q.y, q.z, q.w};
            a.samplers.push_back(s);
            a.channels.push_back({rig.hips, 0, gltf::AnimationChannel::Path::Rotation});
            m.animations.push_back(a);
        };
        clip("Idle", 0.0f), clip("Walk", 1.0f), clip("Wave", -1.0f);
        auto locomotion = std::make_shared<BlendSpace1D>("speed", std::vector<BlendSpace1D::Point>{{0.0f, Clip(m, "Idle")}, {2.0f, Clip(m, "Walk")}});
        std::size_t a, b;
        float t;
        locomotion->Weights(1.5f, a, b, t);
        CHECK(a == 0 && b == 1 && std::fabs(t - 0.75f) < 1e-5f);
        auto machine = std::make_shared<StateMachine>();
        const int move = machine->AddState("Move", locomotion), wave = machine->AddState("Wave", Clip(m, "Wave", 1.0f, false));
        machine->AddTransition({move, wave, {{"wave", StateMachine::Condition::Op::Trigger}}, -1.0f, 0.2f});
        machine->AddTransition({wave, move, {}, 0.95f, 0.2f}); // back when the wave clip is done
        Animator animator(skeleton, machine);
        animator.params.SetFloat("speed", 2.0f);
        animator.Update(0.5f);
        CHECK(machine->CurrentName() == "Move");
        animator.params.SetTrigger("wave");
        animator.Update(0.1f);
        CHECK(machine->CurrentName() == "Wave" && machine->InTransition() && !animator.params.Trigger("wave"));
        animator.Update(0.2f);
        CHECK(!machine->InTransition());
        for (int i = 0; i < 12; ++i) { animator.Update(0.1f); }
        std::printf("anim: state after the wave: %s\n", std::string(machine->CurrentName()).c_str());
        CHECK(machine->CurrentName() == "Move");

        {   // inertialized transition: switches at once (one state evaluated), the hips never jump, the offset decays
            auto sm = std::make_shared<StateMachine>();
            const int idle = sm->AddState("Idle", Clip(m, "Walk")), wv = sm->AddState("Wave", Clip(m, "Wave"));
            StateMachine::Transition tr{idle, wv, {{"wave", StateMachine::Condition::Op::Trigger}}, -1.0f, 0.3f};
            tr.inertialize = true;
            sm->AddTransition(tr);
            Animator an(skeleton, sm);
            for (int i = 0; i < 36; ++i) { an.Update(1.0f / 60); } // hips at 0.6 rad; the wave starts at 0: a 0.6 rad pop uninertialized
            auto hipsAngle = [&] { const Quat q = an.pose[std::size_t(rig.hips)].rotation; return 2.0f * std::atan2(q.y, q.w); };
            float before = hipsAngle(), worstJump = 0;
            an.params.SetTrigger("wave");
            int frames = 0;
            for (; frames < 120; ++frames) {
                an.Update(1.0f / 60);
                const float a = hipsAngle();
                worstJump = std::max(worstJump, std::fabs(a - before)), before = a;
                if (frames > 0 && !sm->Inertializing()) { break; }
            }
            std::printf("anim: inertialized switch: state %s at once, largest hips step %.3f rad/frame, settled after %d frames\n", std::string(sm->CurrentName()).c_str(), worstJump, frames);
            CHECK(sm->CurrentName() == "Wave" && !sm->InTransition() && worstJump < 0.12f && frames < 100);
        }
        // The same graph as a JSON file, plus a layer, root motion and parameter defaults.
        const char* json = R"({
          "root": "main", "rootMotion": "Hips", "params": {"speed": 2, "waving": false},
          "nodes": {
            "move": {"blend1d": "speed", "points": [[0, {"clip": "Idle"}], [2, {"clip": "Walk"}]]},
            "ground": {"states": [{"name": "Move", "node": "move"}, {"name": "Wave", "node": {"clip": "Wave", "loop": false}}],
                       "transitions": [{"from": "Move", "to": "Wave", "when": ["trigger wave"], "duration": 0.2},
                                       {"from": "Wave", "to": "Move", "exitTime": 0.95, "duration": 0.2},
                                       {"from": "any", "to": "Move", "when": ["!waving", "speed > 5"]}]},
            "main": {"base": "ground", "layers": [{"node": {"clip": "Wave"}, "weightParam": "waving", "mask": "Spine"}]}
          }})";
        std::string error;
        const auto file = LoadAnimGraph(json, m, skeleton, &error);
        CHECK(file && file->Machine("ground") && file->rootMotionBone == rig.hips);
        if (file) {
            Animator fromFile = file->MakeAnimator(skeleton);
            const auto ground = file->Machine("ground");
            fromFile.Update(0.5f);
            fromFile.params.SetTrigger("wave");
            fromFile.Update(0.1f);
            CHECK(ground->CurrentName() == "Wave" && fromFile.params.Float("speed") == 2.0f);
            for (int i = 0; i < 14; ++i) { fromFile.Update(0.1f); }
            CHECK(ground->CurrentName() == "Move");
        }
        const auto typo = LoadAnimGraph(R"({"root": {"blend1d": "speed", "points": [[0, {"clip": "Idel"}]]}})", m, skeleton, &error);
        std::printf("anim: graph file ok; a typo reports: %s\n", error.c_str());
        CHECK(!typo && error.find("Idel") != std::string::npos && error.find("Walk") != std::string::npos && error.find("points[0]") != std::string::npos);
        CHECK(!LoadAnimGraph(R"({"root": "a", "nodes": {"a": {"base": "a"}}})", m, skeleton, &error) && error.find("itself") != std::string::npos);
        CHECK(!LoadAnimGraph(R"({"root": {"states": [{"name": "A", "node": {"clip": "Idle"}}], "transitions": [{"from": "A", "to": "A", "when": ["speed >"]}]}})", m, skeleton, &error));
    }
}


/// core/simd: F32x4 lanes give the same results as the scalar functions, and both track <cmath>.
void TestFft() {
    for (std::size_t n : {std::size_t(4), std::size_t(8), std::size_t(64), std::size_t(1024)}) {
        macro::simd::Fft fft(n);
        std::vector<float> re(n), im(n), r0(n), i0(n);
        for (std::size_t i = 0; i < n; ++i) { re[i] = r0[i] = std::sin(float(i) * 0.37f) + 0.1f * float(i % 7), im[i] = i0[i] = std::cos(float(i) * 1.3f); }
        fft.Forward(re.data(), im.data());
        double worstDft = 0;
        for (std::size_t k = 0; k < n; k += (n > 64 ? 37 : 1)) { // reference DFT in double
            double sr = 0, si = 0;
            for (std::size_t j = 0; j < n; ++j) {
                const double a = -2.0 * 3.14159265358979323846 * double(j * k % n) / double(n);
                sr += r0[j] * std::cos(a) - i0[j] * std::sin(a), si += r0[j] * std::sin(a) + i0[j] * std::cos(a);
            }
            worstDft = std::max(worstDft, std::max(std::fabs(sr - re[k]), std::fabs(si - im[k])) / std::sqrt(double(n)));
        }
        fft.Inverse(re.data(), im.data());
        double worstRound = 0;
        for (std::size_t i = 0; i < n; ++i) { worstRound = std::max(worstRound, double(std::max(std::fabs(re[i] - r0[i]), std::fabs(im[i] - i0[i])))); }
        std::printf("fft %zu: vs dft %.2g, round trip %.2g\n", n, worstDft, worstRound);
        CHECK(worstDft < 1e-5 && worstRound < 1e-5);
    }
}

void TestConvolver() {
    // Partitioned FFT convolution == direct convolution delayed by one block; any call sizes.
    const std::size_t block = 64, irLen = 300, n = 2000;
    std::vector<float> ir(irLen), x(n), ref(n, 0.0f);
    for (std::size_t i = 0; i < irLen; ++i) { ir[i] = std::sin(float(i) * 0.21f) * std::exp(-float(i) / 80.0f); }
    for (std::size_t i = 0; i < n; ++i) { x[i] = std::sin(float(i) * 0.05f) + ((i * 7919) % 13 == 0 ? 0.5f : 0.0f); }
    for (std::size_t i = 0; i < n; ++i) { for (std::size_t j = 0; j < irLen && j <= i; ++j) { ref[i] += ir[j] * x[i - j]; } }
    macro::dsp::PartitionedConvolver conv(block, irLen, 1);
    const std::span<const float> irs[1] = {ir};
    conv.SetFilter(irs);
    std::vector<float> y(n);
    for (std::size_t at = 0, step = 1; at < n; at += step, step = step % 97 + 13) {
        const std::size_t c = std::min(step, n - at);
        conv.Process(std::span<const float>(x.data() + at, c), std::span<float>(y.data() + at, c));
    }
    float worst = 0;
    for (std::size_t i = block; i < n; ++i) { worst = std::max(worst, std::fabs(y[i] - ref[i - block])); }
    std::printf("convolver: %zu partitions, max error %.2g\n", conv.Partitions(), worst);
    CHECK(worst < 1e-4f && conv.Partitions() == 5);

    // HRIR sets: synthetic spherical head, serialise round trip, nearest lookup, panner places sources.
    macro::dsp::HrirSet set = macro::dsp::HrirSet::SphericalHead(48000.0f, 15.0f, 128);
    const auto bytes = set.Serialise();
    macro::dsp::HrirSet back;
    std::string err;
    CHECK(back.Parse(bytes, &err) && back.Count() == set.Count() && back.left == set.left && back.azimuth == set.azimuth);
    CHECK(!back.Parse(std::span<const std::byte>(bytes.data(), bytes.size() - 4), &err));
    { // audit F-001: a header whose sizes wrap 32-bit size_t (count = len = 65536) with an 8-byte payload
        std::vector<std::byte> evil(bytes.begin(), bytes.begin() + 8);
        const std::uint32_t hdr[3] = {48000, 65536, 65536};
        const auto* h = reinterpret_cast<const std::byte*>(hdr);
        evil.insert(evil.end(), h, h + 12), evil.resize(evil.size() + 8);
        CHECK(!back.Parse(evil, &err));
    }
    { // audit F-005: non-power-of-two FFT sizes are refused (no out-of-range swaps); convolver blocks round up
        macro::simd::Fft bad(192);
        std::vector<float> re(192, 1.0f), im(192, 0.0f);
        bad.Forward(re.data(), im.data());
        CHECK(bad.Size() == 0 && re[0] == 1.0f);
        macro::dsp::PartitionedConvolver odd(192, 300, 1);
        CHECK(odd.BlockSize() == 256);
    }
    const std::size_t right = set.Nearest(1.5708f, 0.0f);
    CHECK(std::fabs(set.azimuth[right] - 1.5708f) < 0.01f && std::fabs(set.elevation[right]) < 0.01f);
    macro::dsp::HrtfBinaural pan;
    pan.Prepare(&set, 128);
    pan.SetDirection(1.2f, 0.0f);
    std::vector<float> mono(4800), stereo(9600);
    for (std::size_t i = 0; i < mono.size(); ++i) { mono[i] = std::sin(float(i) * 0.3f); }
    pan.Process(mono, stereo);
    double el = 0, er = 0;
    for (std::size_t i = 0; i < mono.size(); ++i) { el += stereo[i * 2] * stereo[i * 2], er += stereo[i * 2 + 1] * stereo[i * 2 + 1]; }
    pan.SetDirection(-1.2f, 0.0f); // crossfades to the left
    pan.Process(mono, stereo);
    double fl = 0, fr = 0, jump = 0;
    for (std::size_t i = 2400; i < mono.size(); ++i) { fl += stereo[i * 2] * stereo[i * 2], fr += stereo[i * 2 + 1] * stereo[i * 2 + 1]; }
    for (std::size_t i = 1; i < mono.size(); ++i) { jump = std::max(jump, double(std::fabs(stereo[i * 2] - stereo[i * 2 - 2]))); }
    std::printf("hrtf: %zu dirs, right src L/R %.2f, left src L/R %.2f, max step %.2f\n", set.Count(), el / er, fl / fr, jump);
    CHECK(el < er * 0.8 && fl > fr * 1.25 && jump < 0.7);
}

/// Three-band materials, ISO 9613-1 air absorption and impulse responses (AcousticResponse.cpp): in a shoebox the
/// arrivals land at the analytic image-source times and the decay matches Eyring's formula.
void TestAcousticResponse() {
    using macro::Vec3;
    using namespace macro::dsp;
    const Air air;
    const float a1k = AirAbsorptionDb(1000, air), a4k = AirAbsorptionDb(4000, air);
    CHECK(std::fabs(a1k - 0.0049f) < 0.0006f && std::fabs(a4k - 0.026f) < 0.004f && AirGain(100, air).high < AirGain(100, air).low);
    CHECK(AcousticMaterial::Carpet().Absorption().high > AcousticMaterial::Carpet().Absorption().low && (AcousticMaterial{0.3f, 0.1f}).Absorption().mid == 0.3f);
    AcousticScene room; // 10 x 3 x 6 m, absorption 0.2 in every band
    AcousticMaterial wall;
    wall.absorptionBands = Bands::All(0.2f), wall.transmissionBands = Bands::All(0.0f), wall.scattering = 0.15f;
    const auto mat = room.AddMaterial(wall);
    std::vector<Vec3> p;
    std::vector<std::uint32_t> idx;
    auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) { const auto base = std::uint32_t(p.size()); p.insert(p.end(), {a, b, c, d}); idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3}); };
    const Vec3 lo{0, 0, 0}, hi{10, 3, 6};
    quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z});
    quad({lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z});
    quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z});
    quad({lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z});
    quad({lo.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {lo.x, hi.y, hi.z}, {lo.x, lo.y, hi.z});
    quad({hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {hi.x, lo.y, hi.z});
    room.AddMesh(p, idx, mat);
    room.Build();
    const Vec3 L{3, 1.5f, 2}, S{7, 1.2f, 4};
    AcousticScene::ResponseSettings rs;
    rs.duration = 1.2f, rs.tailRays = 8000;
    const auto t0 = std::chrono::steady_clock::now();
    const AcousticScene::EnergyResponse resp = room.ComputeResponse(L, S, rs);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const float c = room.speedOfSound;
    // the analytic first-order images
    const Vec3 images[6] = {{S.x, -S.y, S.z}, {S.x, 2 * hi.y - S.y, S.z}, {S.x, S.y, -S.z}, {S.x, S.y, 2 * hi.z - S.z}, {-S.x, S.y, S.z}, {2 * hi.x - S.x, S.y, S.z}};
    int matched = 0, firstOrder = 0, secondOrder = 0, thirdOrder = 0;
    for (const auto& a : resp.specular) {
        firstOrder += a.order == 1, secondOrder += a.order == 2, thirdOrder += a.order == 3;
        if (a.order != 1) { continue; }
        for (const Vec3& im : images) { if (std::fabs(a.time - (im - L).Length() / c) < 1e-5f) { ++matched; break; } }
    }
    CHECK(!resp.specular.empty() && resp.specular[0].order == 0 && std::fabs(resp.specular[0].time - (S - L).Length() / c) < 1e-6f);
    CHECK(firstOrder == 6 && matched == 6 && secondOrder >= 15 && thirdOrder >= 30);
    // decay vs Eyring: RT60 = 0.161 V / (-S ln(1 - a))
    const float V = 10 * 3 * 6, area = 2 * (10 * 3 + 10 * 6 + 3 * 6);
    const float eyring = 0.161f * V / (-area * std::log(1.0f - 0.2f));
    const float rt = AcousticScene::DecayTime(resp, 0), rtHigh = AcousticScene::DecayTime(resp, 2);
    CHECK(std::fabs(rt - eyring) / eyring < 0.2f && rtHigh < rt); // (air eats the highs)
    // the IR: the direct sound is the first strong sample
    const std::vector<float> ir = AcousticScene::SynthesizeIR(resp, 48000);
    std::size_t first = 0;
    float peak = 0;
    for (std::size_t i = 0; i < ir.size(); ++i) { peak = std::max(peak, std::fabs(ir[i])); }
    while (first < ir.size() && std::fabs(ir[first]) < peak * 0.1f) { ++first; }
    CHECK(ir.size() > 48000 && std::abs(int(first) - int((S - L).Length() / c * 48000.0f)) < 8);
    // per-band transmission through a concrete wall
    AcousticScene wallScene;
    const auto concrete = wallScene.AddMaterial(AcousticMaterial::Concrete());
    const Vec3 wp[4] = {{0, -5, -5}, {0, 5, -5}, {0, 5, 5}, {0, -5, 5}};
    const std::uint32_t wi[6] = {0, 1, 2, 0, 2, 3};
    wallScene.AddMesh(wp, wi, concrete);
    wallScene.Build();
    const Bands through = wallScene.TransmissionBands({-2, 0, 0}, {2, 0, 0});
    CHECK(through.low > through.high * 10.0f && std::fabs(through.low - 0.015f) < 1e-6f);
    std::printf("acoustic response: air 1 kHz %.4f dB/m, 4 kHz %.4f; shoebox %zu arrivals (6/6 first-order on time), RT60 %.2f s vs Eyring %.2f (high band %.2f), %.0f ms\n",
                a1k, a4k, resp.specular.size(), rt, eyring, rtHigh, ms);
}

/// Shock waves (Shockwaves.hpp): the Mach-cone arrival equals the earliest wavefront (brute force), Whitham's N-wave is
/// in the measured range for rifle bullets, Kinney-Graham blast numbers, thunder arrives late and rumbles low.
void TestShockwaves() {
    using namespace macro::dsp;
    const Vec3 muzzle{0, 1.5f, 0}, dir{0, 0, -1}, ear{4, 1.6f, -150};
    const float v = 930, c = 343;
    const Crack crack = BulletCrack(muzzle, dir, v, ear);
    float brute = 1e9f;
    for (int i = 0; i < 200000; ++i) { const float te = float(i) * 1e-6f; brute = std::min(brute, te + (ear - (muzzle + dir * (v * te))).Length() / c); }
    CHECK(crack.heard && std::fabs(crack.arrival - brute) < 2e-6f && crack.origin.z < 0 && crack.origin.z > ear.z && std::fabs(crack.missDistance - std::sqrt(16.0f + 0.01f)) < 1e-3f);
    CHECK(crack.duration > 100e-6f && crack.duration < 400e-6f && crack.peakPa > 20.0f && crack.peakPa < 500.0f);
    CHECK(!BulletCrack(muzzle, dir, 300, ear).heard && !BulletCrack(muzzle, dir, v, {4, 1.6f, 30}).heard); // subsonic; behind the gun
    const auto nw = NWave(100, 0.001f, 48000);
    CHECK(nw.size() == 48 && nw.front() == 100.0f && std::fabs(nw.back() + 100.0f) < 1e-4f);
    // blast: 1 kg TNT at 10 m ~ 7 kPa for a few ms; closer is stronger and shorter
    const Blast b10 = BlastAt(10, 1), b5 = BlastAt(5, 1);
    CHECK(b10.peakPa > 5000 && b10.peakPa < 12000 && b10.duration > 0.003f && b10.duration < 0.012f && b5.peakPa > b10.peakPa * 2 && std::fabs(b10.arrival - 10.0f / 343) < 1e-6f);
    const auto bw = BlastWaveform(b10, 0.05f, 48000);
    float minP = 0;
    for (float x : bw) { minP = std::min(minP, x); }
    CHECK(std::fabs(bw[0] - b10.peakPa) < 1e-3f && minP < 0 && minP > -b10.peakPa * 0.5f);
    // thunder 3 km away: nothing for ~8 s, then seconds of sound, mostly below 500 Hz
    ThunderSettings ts;
    ts.cloud = {0, 2500, 0}, ts.ground = {300, 0, 200};
    const int sr = 16000;
    const auto th = Thunder(ts, {3000, 0, 0}, 20.0f, sr);
    std::size_t first = 0;
    while (first < th.size() && th[first] == 0.0f) { ++first; }
    double lowE = 0, highE = 0, totalE = 0;
    for (std::size_t i = 1; i < th.size(); ++i) { const double d = th[i] - th[i - 1]; highE += d * d, totalE += double(th[i]) * th[i]; }
    lowE = totalE;
    std::size_t last = th.size();
    while (last > 0 && std::fabs(th[last - 1]) < 1e-6f) { --last; }
    CHECK(float(first) / sr > 7.5f && float(last - first) / sr > 1.5f && highE < lowE * 0.05); // (a differenced signal small = low frequencies)
    std::printf("shock waves: crack at %.4f s from z=%.1f (N-wave %.0f us, %.0f Pa), blast 1 kg @10 m %.1f kPa / %.1f ms, thunder from %.1f s for %.1f s\n",
                crack.arrival, crack.origin.z, crack.duration * 1e6f, crack.peakPa, b10.peakPa / 1000, b10.duration * 1000, float(first) / sr, float(last - first) / sr);
}

/// world::EnvironmentField: lapse rate and barometric pressure with height, the log wind profile, day / night, weather
/// transitions, gusts averaging to the mean wind, conversions for ballistics and sound.
void TestEnvironmentField() {
    using namespace macro::world;
    EnvironmentField env({-500, 0, -500}, {100, 200, 100}, 10, 20, 10); // 1 x 4 x 1 km
    env.weather = Weather::Clear();
    env.Update(0.5f, 0.0f);
    const AirState ground = env.Sample({0, 2, 0}), km = env.Sample({0, 1000, 0}), km3 = env.Sample({0, 3000, 0});
    CHECK(std::fabs((ground.temperatureK - km.temperatureK) - 6.5f) < 1.5f && std::fabs(km.pressurePa - 89875.0f) < 600.0f && km3.pressurePa < km.pressurePa);
    CHECK(ground.Density() > km.Density() && std::fabs(ground.SpeedOfSound() - macro::dsp::SpeedOfSound(ground.temperatureK)) < 1e-3f);
    // the wind profile: 10 m is the reference, slower near the ground, faster aloft
    EnvironmentField fine({-50, 0, -50}, {100, 2, 100}, 1, 100, 1);
    fine.weather.windSpeed = 5.0f, fine.roughness = 0.03f;
    fine.Update(0, 0.3f);
    CHECK(std::fabs(fine.Sample({0, 10, 0}).wind.Length() - 5.0f) < 0.2f && fine.Sample({0, 1, 0}).wind.Length() < 3.8f && fine.Sample({0, 100, 0}).wind.Length() > 6.5f);
    // day is warmer than night at the ground, clouds narrow the swing
    env.Update(0.5f, 1.0f);
    const float day = env.Sample({0, 2, 0}).temperatureK;
    env.Update(0.5f, -0.4f);
    const float night = env.Sample({0, 2, 0}).temperatureK;
    CHECK(day - night > 4.0f);
    // a weather change eases over its time and lands on the target
    env.SetTarget(Weather::Storm(), 60.0f);
    env.Update(30.0f, 0.5f);
    const float mid = env.weather.windSpeed;
    env.Update(31.0f, 0.5f);
    CHECK(mid > Weather::Clear().windSpeed + 2 && mid < Weather::Storm().windSpeed - 2 && std::fabs(env.weather.windSpeed - Weather::Storm().windSpeed) < 1e-4f);
    CHECK(env.Sample({0, 1500, 0}).cloud > 0.9f && env.Sample({0, 10, 0}).cloud == 0.0f && env.Sample({0, 10, 0}).precipitation > 10.0f);
    // gusts: averaged over time they give the mean wind
    Vec3 sum{};
    for (int i = 0; i < 20000; ++i) { sum = sum + env.WindAt({10, 10, 20}, double(i) * 0.1); }
    const Vec3 mean = env.Sample({10, 10, 20}).wind;
    CHECK((sum * (1.0f / 20000.0f) - mean).Length() < 0.1f * mean.Length() && (env.WindAt({10, 10, 20}, 3.3) - mean).Length() > 0.1f);
    // readers
    const auto atmo = env.ToBallistics({0, 2, 0});
    const auto air = env.ToAir({0, 2, 0});
    CHECK(atmo.wind.Length() > 1 && std::fabs(atmo.temperatureK - air.temperatureK) < 1e-4f && air.humidity > 50.0f);
    std::printf("environment field: -%.1f K and %.0f Pa at 1 km, wind 1/10/100 m %.1f/%.1f/%.1f m/s, day-night %.1f K, clear->storm eased\n",
                ground.temperatureK - km.temperatureK, km.pressurePa, fine.Sample({0, 1, 0}).wind.Length(), fine.Sample({0, 10, 0}).wind.Length(), fine.Sample({0, 100, 0}).wind.Length(), day - night);
}

void TestAcoustics() {
    using macro::Vec3;
    using macro::dsp::AcousticScene;
    // A box room (inward or outward facing does not matter: hits face the ray), quads as 2 triangles.
    auto addBox = [](AcousticScene& sc, Vec3 lo, Vec3 hi, std::uint16_t mat, bool withFloorOnly) {
        std::vector<Vec3> p;
        std::vector<std::uint32_t> idx;
        auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
            const auto base = std::uint32_t(p.size());
            p.insert(p.end(), {a, b, c, d});
            idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        };
        quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z}); // floor
        if (!withFloorOnly) {
            quad({lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z});
            quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z});
            quad({lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z});
            quad({lo.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {lo.x, hi.y, hi.z}, {lo.x, lo.y, hi.z});
            quad({hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {hi.x, lo.y, hi.z});
        }
        sc.AddMesh(p, idx, mat);
    };
    AcousticScene hall; // 10 x 4 x 8 m concrete room
    const auto concrete = hall.AddMaterial({0.03f, 0.01f});
    addBox(hall, {-5, 0, -4}, {5, 4, 4}, concrete, false);
    hall.Build();
    const auto room = hall.EstimateRoom({0, 1.7f, 0});
    AcousticScene field; // just a grass floor
    const auto grass = field.AddMaterial({0.3f, 0.0f});
    addBox(field, {-50, 0, -50}, {50, 1, 50}, grass, true);
    field.Build();
    const auto open = field.EstimateRoom({0, 1.7f, 0});
    std::printf("acoustics: hall enclosure %.2f mfp %.2f rt60 %.2f s size %.2f; field enclosure %.2f rt60 %.2f s; wall pass %.3f\n",
                room.enclosure, room.meanFreePath, room.rt60, room.reverb.roomSize, open.enclosure, open.rt60, hall.Transmission({0, 1, 0}, {0, 1, 9}));
    CHECK(room.enclosure == 1.0f && room.rt60 > 1.5f && room.rt60 < 6.0f && room.reverb.roomSize > 0.8f);
    CHECK(open.enclosure > 0.4f && open.enclosure < 0.6f && open.rt60 < 0.5f && open.amount < 0.6f);
    CHECK(std::fabs(hall.Transmission({0, 1, 0}, {0, 1, 9}) - 0.01f) < 1e-4f && hall.Transmission({0, 1, 0}, {1, 2, 1}) == 1.0f);
    // Floor bounce: listener and source 1.7 m up, 4 m apart -> one path of sqrt(4^2 + 3.4^2) m.
    macro::dsp::AcousticScene::Reflection refl[8];
    const std::size_t n = field.EarlyReflections({0, 1.7f, 0}, {4, 1.7f, 0}, refl);
    const float path = std::sqrt(16.0f + 3.4f * 3.4f);
    std::printf("reflections: %zu, delay %.2f ms (want %.2f), gain %.3f, bounce (%.2f %.2f %.2f)\n", n, n ? refl[0].delay * 1000 : 0.0f,
                (path - 4) / 343 * 1000, n ? refl[0].gain : 0.0f, n ? refl[0].point.x : 0.0f, n ? refl[0].point.y : 0.0f, n ? refl[0].point.z : 0.0f);
    CHECK(n == 1 && std::fabs(refl[0].delay - (path - 4) / 343) < 1e-4f && std::fabs(refl[0].point.x - 2) < 0.01f && refl[0].point.y < 1e-3f);
    const std::size_t inHall = hall.EarlyReflections({-2, 1.7f, 0}, {2, 1.2f, 1}, refl);
    std::printf("hall reflections: %zu\n", inHall);
    CHECK(inHall == 6);
}

void TestVbap() {
    using macro::dsp::SpeakerLayout;
    const float deg = 3.14159265f / 180.0f;
    float g[8];
    const auto l51 = SpeakerLayout::Surround51(), l71 = SpeakerLayout::Surround71(), st = SpeakerLayout::Stereo();
    auto power = [&](std::size_t n) { float p = 0; for (std::size_t i = 0; i < n; ++i) { p += g[i] * g[i]; } return p; };
    macro::dsp::VbapGains(l51, 0, 0, g); // dead ahead: centre only
    CHECK(std::fabs(g[2] - 1) < 1e-5f && g[0] < 1e-5f && g[3] == 0);
    macro::dsp::VbapGains(l51, 30 * deg, 0, g); // on the right speaker
    CHECK(std::fabs(g[1] - 1) < 1e-5f);
    macro::dsp::VbapGains(l51, 15 * deg, 0, g); // half way C-R: equal
    CHECK(std::fabs(g[2] - g[1]) < 1e-4f && std::fabs(power(6) - 1) < 1e-4f);
    macro::dsp::VbapGains(l51, 180 * deg, 0, g); // behind: the two surrounds equally
    CHECK(std::fabs(g[4] - g[5]) < 1e-4f && g[4] > 0.7f && g[3] == 0);
    macro::dsp::VbapGains(l71, -120 * deg, 0, g); // between SL (-90) and BL (-150)
    CHECK(g[6] > 0.5f && g[4] > 0.5f && g[0] < 1e-5f && std::fabs(power(8) - 1) < 1e-4f);
    macro::dsp::VbapGains(l71, 0, 1.5707963f, g); // straight up: even
    CHECK(std::fabs(g[0] - g[7]) < 1e-5f && g[3] == 0 && std::fabs(power(8) - 1) < 1e-4f);
    macro::dsp::VbapGains(st, 90 * deg, 0, g); // stereo, hard right of the speakers: right only
    CHECK(g[1] > 0.99f);
    // MixMono: SIMD paths == scalar
    std::vector<float> in(37), out2(74, 0.5f), out8(296, 0.25f);
    for (std::size_t i = 0; i < in.size(); ++i) { in[i] = float(i) * 0.1f - 1; }
    const float g2[2] = {0.3f, 0.7f}, g8[8] = {1, 2, 3, 0, 5, 6, 7, 8};
    macro::dsp::MixMono(in, g2, out2), macro::dsp::MixMono(in, g8, out8);
    bool same = true;
    for (std::size_t i = 0; i < in.size(); ++i) {
        for (int c = 0; c < 2; ++c) { same &= std::fabs(out2[i * 2 + c] - (0.5f + in[i] * g2[c])) < 1e-6f; }
        for (int c = 0; c < 8; ++c) { same &= std::fabs(out8[i * 8 + c] - (0.25f + in[i] * g8[c])) < 1e-6f; }
    }
    CHECK(same);
}

void TestMorphTargets() {
    // A triangle with one target ("Blink": vertex 2 moves +1 z), default weight 0.25, animated 0 -> 1 over 1 s.
    std::vector<std::byte> buf;
    auto put = [&](const void* p, std::size_t n) { const auto* b = static_cast<const std::byte*>(p); buf.insert(buf.end(), b, b + n); };
    const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0}, delta[9] = {0, 0, 0, 0, 0, 0, 0, 0, 1};
    const std::uint16_t idx[4] = {0, 1, 2, 0};
    const float times[2] = {0, 1}, weights[2] = {0, 1};
    put(pos, 36), put(idx, 8), put(delta, 36), put(times, 8), put(weights, 8);
    static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string b64;
    for (std::size_t i = 0; i < buf.size(); i += 3) {
        std::uint32_t v = std::uint32_t(buf[i]) << 16;
        if (i + 1 < buf.size()) { v |= std::uint32_t(buf[i + 1]) << 8; }
        if (i + 2 < buf.size()) { v |= std::uint32_t(buf[i + 2]); }
        b64 += kB64[(v >> 18) & 63], b64 += kB64[(v >> 12) & 63];
        b64 += i + 1 < buf.size() ? kB64[(v >> 6) & 63] : '=';
        b64 += i + 2 < buf.size() ? kB64[v & 63] : '=';
    }
    const std::string text = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"face","mesh":0}],
 "meshes":[{"weights":[0.25],"extras":{"targetNames":["Blink"]},"primitives":[{"attributes":{"POSITION":0},"indices":1,"targets":[{"POSITION":2}]}]}],
 "animations":[{"channels":[{"sampler":0,"target":{"node":0,"path":"weights"}}],"samplers":[{"input":3,"output":4}]}],
 "buffers":[{"byteLength":)" + std::to_string(buf.size()) + R"(,"uri":"data:application/octet-stream;base64,)" + b64 + R"("}],
 "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6},{"buffer":0,"byteOffset":44,"byteLength":36},
   {"buffer":0,"byteOffset":80,"byteLength":8},{"buffer":0,"byteOffset":88,"byteLength":8}],
 "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},
   {"bufferView":2,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":3,"componentType":5126,"count":2,"type":"SCALAR"},
   {"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR"}]})";
    gltf::Model model;
    std::string error;
    CHECK(gltf::Load({reinterpret_cast<const std::byte*>(text.data()), text.size()}, {}, model, &error));
    const auto& prim = model.meshes[0].primitives[0];
    CHECK(prim.targets.size() == 1 && prim.targets[0].positions[2] == (Vec3{0, 0, 1}) && model.meshes[0].targetNames == std::vector<std::string>{"Blink"});
    CHECK(model.nodes[0].weights.size() == 1 && model.nodes[0].weights[0] == 0.25f);
    gltf::Animate(model, model.animations[0], 0.5f);
    CHECK(std::fabs(model.nodes[0].weights[0] - 0.5f) < 1e-6f);
    // Sparse blend: only vertex 2 is stored, moved by weight * delta; normals renormalised.
    const SparseMorphTarget target = MakeSparseTarget(prim.targets[0].positions, std::vector<Vec3>{{0, 0, 0}, {0, 0, 0}, {1, 0, 0}});
    CHECK(target.vertices == std::vector<std::uint32_t>{2});
    std::vector<Vertex3D> base(3), out(3);
    for (int i = 0; i < 3; ++i) { base[std::size_t(i)].position = prim.positions[std::size_t(i)], base[std::size_t(i)].normal = {0, 0, 1}; }
    BlendMorphs(base, std::span<const SparseMorphTarget>(&target, 1), model.nodes[0].weights, out);
    CHECK(out[2].position == (Vec3{0, 1, 0.5f}) && out[0].position == base[0].position);
    CHECK(std::fabs(out[2].normal.Length() - 1) < 1e-5f && out[2].normal.x > 0.4f && out[1].normal == (Vec3{0, 0, 1}));
}

void TestFramePacer() {
    // 60 Hz vsync, frames that take 3 ms (+-0.5): without pacing input is polled right after vsync.
    macro::FramePacer pacer;
    const double refresh = 1.0 / 60.0;
    double vsync = 0.0, latencyBefore = 0, latencyAfter = 0;
    int missed = 0;
    for (int f = 0; f < 200; ++f) {
        const double input = vsync + pacer.SleepSeconds();               // the render module sleeps, then polls input
        const double work = 0.003 + 0.0005 * std::sin(f * 1.7) + (f == 150 ? 0.006 : 0.0); // one slow frame
        const double call = input + work;
        double next = vsync + refresh;
        while (next < call) { next += refresh, ++missed; }               // missed vsync: one more refresh
        pacer.Record(input, call, next);
        if (f < 12) { latencyBefore += next - input; } else if (f >= 30) { latencyAfter += next - input; }
        vsync = next;
    }
    latencyBefore /= 12, latencyAfter /= 170;
    std::printf("frame pacer: input->vsync %.1f ms unpaced, %.1f ms paced (refresh %.1f, work p95 %.1f ms), %d missed\n", latencyBefore * 1000,
                latencyAfter * 1000, pacer.RefreshSeconds() * 1000, pacer.WorkP95() * 1000, missed);
    CHECK(latencyBefore > 0.016 && latencyAfter < 0.0075 && missed <= 1);
    // No vsync (present returns at once): never sleeps.
    macro::FramePacer free;
    for (int f = 0; f < 100; ++f) { free.Record(f * 0.004, f * 0.004 + 0.003, f * 0.004 + 0.0031); }
    CHECK(free.SleepSeconds() == 0.0);
    // Present blocks, but at uneven intervals (a busy GPU, not a display): never sleeps.
    macro::FramePacer busy;
    double t = 0.0;
    for (int f = 0; f < 100; ++f) {
        const double input = t, call = t + 0.003, ret = call + 0.002 + 0.004 * ((f * 7) % 5);
        busy.Record(input, call, ret);
        t = ret;
    }
    CHECK(busy.SleepSeconds() == 0.0);
}

void TestVecMath() {
    using namespace macro::simd;
    double worst[6] = {};
    float maxLaneDiff = 0;
    for (int i = 0; i < 40000; i += 4) {
        float in[4], out[4];
        for (int k = 0; k < 4; ++k) { in[k] = -60.0f + 120.0f * float(i + k) / 40000.0f; }
        const F32x4 x = F32x4::Load(in);
        auto check = [&](int slot, F32x4 v, auto scalar, auto reference, bool relative) {
            v.Store(out);
            for (int k = 0; k < 4; ++k) {
                maxLaneDiff = std::max(maxLaneDiff, std::fabs(out[k] - scalar(in[k])) / std::max(std::fabs(scalar(in[k])), 1.0f));
                const double want = reference(double(in[k]));
                const double err = std::fabs(double(out[k]) - want) / (relative ? std::max(std::fabs(want), 1e-30) : 1.0);
                if (std::isfinite(want)) { worst[slot] = std::max(worst[slot], err); }
            }
        };
        check(0, Exp(x), [](float a) { return Exp(a); }, [](double a) { return std::exp(a); }, true);
        check(1, Log(Abs(x) + F32x4(1e-3f)), [](float a) { return Log(std::fabs(a) + 1e-3f); }, [](double a) { return std::log(std::fabs(a) + 1e-3); }, false);
        check(2, Sin(x), [](float a) { return Sin(a); }, [](double a) { return std::sin(a); }, false);
        check(3, Cos(x), [](float a) { return Cos(a); }, [](double a) { return std::cos(a); }, false);
        check(4, Atan2(x, F32x4(3.0f) - x), [](float a) { return Atan2(a, 3.0f - a); }, [](double a) { return std::atan2(a, 3.0 - a); }, false);
        check(5, Floor(x * F32x4(0.37f)), [](float a) { return Floor(a * 0.37f); }, [](double a) { return std::floor(double(float(a * 0.37f))); }, false);
    }
    std::printf("simd: exp %.2g rel, log %.2g, sin %.2g, cos %.2g, atan2 %.2g, floor %.2g abs; lanes vs scalar max rel diff %g\n", worst[0], worst[1],
                worst[2], worst[3], worst[4], worst[5], double(maxLaneDiff));
    CHECK(worst[0] < 3e-7 && worst[1] < 3e-7 && worst[2] < 3e-7 && worst[3] < 3e-7 && worst[4] < 5e-7 && worst[5] == 0 && maxLaneDiff < 3e-7f);
    const F32x4 v = F32x4::Set(1, 2, 3, 4);
    CHECK(SumLanes(v) == 10.0f && (v > F32x4(2.5f)).Any() && !(v > F32x4(5.0f)).Any() && (v > F32x4(0.0f)).All());
}


/// The game utilities from report F section 10: generational handle pool, timers, double-buffered event queue and
/// the deferred-transition state machine - each with the pitfall the report names.
static void TestGameUtilities() {
    int checks = 0;
    const auto check = [&](bool ok, std::string_view what) {
        if (!ok) { std::printf("FAIL game utils: %s\n", what.data()); }
        CHECK(ok);
        ++checks;
    };
    {   // handle pool: stale handles rejected, ids reused only with a new generation
        HandlePool<int> pool;
        const Handle a = pool.Allocate(10);
        const Handle b = pool.Allocate(20);
        check(pool.Size() == 2 && *pool.Get(a) == 10, "pool size / value");
        pool.Release(a);
        check(pool.Get(a) == nullptr, "released handle rejected");
        const Handle c = pool.Allocate(30);
        check(c.index == a.index && c.generation == a.generation + 1, "slot reused with a bumped generation");
        check(pool.Get(a) == nullptr && *pool.Get(c) == 30, "old handle stays stale, new one reads");
        check(pool.Release(a) == false && pool.Release(b) == true, "double release rejected, live release ok");
        // wrap-around: a generation that wraps to 0 retires the slot, so the old handle cannot revive
        Handle w = pool.Allocate(7);
        pool.SetGenerationForTest(w, 0xffffffffu);
        pool.Release(w); // generation wraps to 0 -> the slot retires instead of reusing
        const Handle after = pool.Allocate(8);
        check(after.index != w.index || after.generation == 0xffffffffu, "wrapped slot retired (or still carries the old generation)");
        check(pool.Get(w) == nullptr, "a handle from before the wrap stays dead");
    }
    {   // timers: one-shot, repeating with several firings in one long frame, pause, zero duration
        Timers timers;
        int oneShot = 0, repeats = 0;
        timers.Start(1, 0.5f, Timers::Once, [&] { ++oneShot; });
        timers.Start(2, 1.0f, 1.0f, [&] { ++repeats; });
        timers.Tick(0.25f); // nothing yet
        check(oneShot == 0 && repeats == 0 && timers.Remaining(1) > 0.2f, "not yet fired");
        timers.Tick(0.25f);
        check(oneShot == 1 && repeats == 0, "one-shot fired at 0.5 s");
        timers.Tick(2.5f); // a long frame: the 1 s timer fires 2-3 times (0.75 carry from the first two ticks)
        check(repeats == 3, "repeating timer fired across the long frame with carry");
        check(timers.Size() == 1, "one-shot removed itself");
        timers.Pause(2);
        const float held = timers.Remaining(2);
        timers.Tick(5.0f);
        check(repeats == 3 && std::fabs(timers.Remaining(2) - held) < 1e-6f, "paused timer holds its remaining time");
        timers.Resume(2);
        timers.Tick(1.0f);
        check(repeats == 4, "resumed timer fires again");
        int zero = 0;
        timers.Start(3, 0.0f, Timers::Once, [&] { ++zero; });
        check(zero == 0, "zero duration does not fire inline");
        timers.Tick(0.016f);
        check(zero == 1, "zero duration fires once on the next tick");
        int selfCancel = 0;
        timers.Start(4, 0.1f, Timers::Once, [&] { ++selfCancel, timers.Cancel(4); });
        timers.Tick(0.2f);
        check(selfCancel == 1, "a callback may cancel its own timer");
    }
    {   // event queue: events live two updates, re-entrant publishes are not re-entered
        EventQueue<int> queue;
        std::vector<int> got;
        queue.Publish(1);
        queue.Update();
        queue.Drain([&](int v) { got.push_back(v); });
        check(got.size() == 1 && got[0] == 1, "published event read after one update");
        got.clear();
        queue.Drain([&](int v) { got.push_back(v); });
        check(got.size() == 1, "still readable in the second update");
        queue.Update();
        got.clear();
        queue.Drain([&](int v) { got.push_back(v); });
        check(got.empty(), "dropped after two updates");
        queue.Publish(5);
        queue.Update();
        std::size_t delivered = queue.Drain([&](int) { queue.Publish(6); }); // publish inside the handler
        check(delivered == 1 && queue.Count() == 2, "a publish inside Drain is not re-entered (5 still readable, 6 queued)");
        queue.Update();
        got.clear();
        queue.Drain([&](int v) { got.push_back(v); });
        check(got.size() == 1 && got[0] == 6, "the handler's event arrives with the next update");
    }
    {   // state machine (Fsm): deferred transitions, requests from handlers, last request wins, same state no-op
        enum : Fsm::Id { kIdle = 0, kChase = 1, kFlee = 2 };
        Fsm sm(kIdle);
        std::vector<std::string> log;
        sm.OnEnter(kChase, [&] { log.push_back("enter-chase"), sm.Request(kFlee); }); // a transition inside a transition
        sm.OnExit(kIdle, [&] { log.push_back("exit-idle"); });
        sm.OnEnter(kFlee, [&] { log.push_back("enter-flee"); });
        sm.OnExit(kChase, [&] { log.push_back("exit-chase"); });
        sm.Request(kChase);
        check(sm.Current() == kIdle && sm.Pending(), "requested, not applied yet");
        sm.Update();
        check(sm.Current() == kChase && log.size() == 2 && log[0] == "exit-idle" && log[1] == "enter-chase", "applied on Update");
        check(sm.Pending(), "the request from the enter callback is queued, not applied re-entrantly");
        sm.Update();
        check(sm.Current() == kFlee && log.back() == "enter-flee", "applied on the next update");
        sm.Request(kFlee); // same state: no transition
        sm.Update();
        check(sm.Current() == kFlee && !sm.Pending(), "requesting the current state is a no-op");
        sm.Request(kIdle);
        sm.Request(kChase); // two requests between updates: the last one wins
        sm.Update();
        check(sm.Current() == kChase, "the last request wins");
    }
    std::printf("game utils: pool, timers, event queue, state machine ok (%d checks)\n", checks);
    CHECK(checks == 27);
}

/// 1-euro filter: noise at rest is damped, a fast step is followed quickly.
static void TestOneEuro() {
    OneEuroFilter f(1.0f, 0.5f);
    float worst = 0, value = 0;
    for (int i = 0; i < 600; ++i) { // 5 s of +-0.05 noise around 0 at 120 Hz
        value = f((i % 2 ? 0.05f : -0.05f), 1.0f / 120.0f);
        if (i > 120) { worst = std::max(worst, std::fabs(value)); }
    }
    int frames = 0;
    for (; frames < 120 && value < 0.9f; ++frames) { value = f(1.0f, 1.0f / 120.0f); } // a step to 1
    std::printf("one euro: rest jitter %.4f (raw 0.05), step reaches 90%% in %d frames\n", worst, frames);
    CHECK(worst < 0.01f && frames < 30);
}

static void TestControllerAnimator() {
    // Loads the bundled generic-trigger-squeeze-thumbstick profile and model (paths as in gfx_tests: the
    // suite runs from the repo root or a build directory) and checks the trigger response's world matrices.
    const std::filesystem::path base =
        std::filesystem::path(__FILE__).parent_path() / ".." / "assets" / "vr" / "controllers" / "generic-trigger-squeeze-thumbstick";
    const auto read = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string profileText = read(base / "profile.json"), glb = read(base / "left.glb");
    if (profileText.empty() || glb.empty()) {
        std::printf("SKIP controller animator: %s not found\n", base.string().c_str());
        return;
    }
    std::string error;
    const Json profile = Json::Parse(profileText, &error);
    CHECK(profile.IsObject() && error.empty());
    gltf::Model model;
    CHECK(gltf::Load({reinterpret_cast<const std::byte*>(glb.data()), glb.size()}, [](std::string_view) { return std::optional<ByteBuffer>{}; }, model, &error));
    CHECK(model.nodes.size() > 10);
    const auto node = [&model](std::string_view name) {
        for (std::size_t i = 0; i < model.nodes.size(); ++i) {
            if (model.nodes[i].name == name) { return int(i); }
        }
        return -1;
    };
    const auto sameWorld = [](const Mat4& a, const Mat4& b) {
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                if (std::fabs(a.m[r][c] - b.m[r][c]) > 1e-5f) { return false; }
            }
        }
        return true;
    };
    const int triggerValue = node("xr_standard_trigger_pressed_value"), triggerMin = node("xr_standard_trigger_pressed_min"),
              triggerMax = node("xr_standard_trigger_pressed_max");
    CHECK(triggerValue >= 0 && triggerMin >= 0 && triggerMax >= 0);
    ControllerAnimator animator;
    const bool parsed = animator.Parse(profile, model, VrHand::Left, &error);
    if (!parsed) { std::printf("animator parse: %s\n", error.c_str()); }
    CHECK(parsed && animator.Parsed());
    VrController controller;
    controller.trigger = 1.0f;
    animator.Animate(model, controller);
    CHECK(sameWorld(model.nodes[std::size_t(triggerValue)].world, model.nodes[std::size_t(triggerMax)].world));
    controller.trigger = 0.0f;
    animator.Animate(model, controller);
    CHECK(sameWorld(model.nodes[std::size_t(triggerValue)].world, model.nodes[std::size_t(triggerMin)].world));
    controller.trigger = 0.5f; // halfway: equal to neither end (the pose really interpolates)
    animator.Animate(model, controller);
    const Mat4 halfway = model.nodes[std::size_t(triggerValue)].world;
    CHECK(!sameWorld(halfway, model.nodes[std::size_t(triggerMax)].world) && !sameWorld(halfway, model.nodes[std::size_t(triggerMin)].world));
    controller.trigger = 1.0f; // and back to the pressed pose: no state leaks between frames
    animator.Animate(model, controller);
    CHECK(sameWorld(model.nodes[std::size_t(triggerValue)].world, model.nodes[std::size_t(triggerMax)].world));
    const int stickYValue = node("xr_standard_thumbstick_yaxis_pressed_value"), stickYMax = node("xr_standard_thumbstick_yaxis_pressed_max"),
              squeezeValue = node("xr_standard_squeeze_pressed_value"), squeezeMax = node("xr_standard_squeeze_pressed_max");
    CHECK(stickYValue >= 0 && stickYMax >= 0 && squeezeValue >= 0 && squeezeMax >= 0);
    controller.trigger = 0.0f, controller.squeeze = 1.0f, controller.stick = {0.0f, 1.0f};
    animator.Animate(model, controller);
    CHECK(sameWorld(model.nodes[std::size_t(stickYValue)].world, model.nodes[std::size_t(stickYMax)].world));
    CHECK(sameWorld(model.nodes[std::size_t(squeezeValue)].world, model.nodes[std::size_t(squeezeMax)].world));
    CHECK(!sameWorld(model.nodes[std::size_t(triggerValue)].world, model.nodes[std::size_t(triggerMax)].world)); // trigger released again
    {   // a profile without a usable layout fails with an error, no responses
        ControllerAnimator bad;
        const Json empty = Json::Parse("{}", &error);
        CHECK(!bad.Parse(empty, model, VrHand::Left, &error) && !error.empty());
        CHECK(!bad.Parsed());
    }
    std::printf("controller animator: trigger / squeeze / stick poses match min and max nodes\n");
}

/// Gaze tracker: steady fixations, saccades detected, landing predicted before the eye gets there.
static void TestAimStabilizer() { // the wrist kicks the ray up 4 degrees during a trigger pull: the ray must not move
    AimStabilizer aim;
    auto pitched = [](float deg) { return Quat::AxisAngle({1, 0, 0}, deg * 0.0174533f); };
    double t = 0;
    const double dt = 1.0 / 120.0;
    for (int i = 0; i < 60; ++i, t += dt) { aim.Update(t, pitched(0), 0); }
    float worst = 0;
    for (int i = 0; i < 12; ++i, t += dt) { // 100 ms pull: trigger 0 -> 1 while the pose tilts up 4 degrees
        const float k = float(i + 1) / 12.0f;
        worst = std::max(worst, AimStabilizer::Angle(aim.Update(t, pitched(4 * k), k), pitched(0)));
    }
    for (int i = 0; i < 12; ++i, t += dt) { worst = std::max(worst, AimStabilizer::Angle(aim.Update(t, pitched(4), 1), pitched(0))); }
    CHECK(worst < 0.5f);
    CHECK(aim.Holding());
    for (int i = 0; i < 60; ++i, t += dt) { aim.Update(t, pitched(4), 0); } // released: eases back to the live pose
    CHECK(!aim.Holding());
    CHECK(AimStabilizer::Angle(aim.Update(t, pitched(4), 0), pitched(4)) < 0.01f);
    for (int i = 0; i < 4; ++i, t += dt) { aim.Update(t, pitched(4), 0.5f); } // a pull, then a deliberate 20 degree drag
    CHECK(aim.Holding());
    for (int i = 0; i < 12; ++i, t += dt) { aim.Update(t, pitched(4 + 20.0f * float(i + 1) / 12.0f), 1); }
    CHECK(!aim.Holding());
}

static void TestGazeTest() { // a simulated eye: 200 ms saccade latency, 40 ms pursuit lag, +-0.35 deg noise
    GazeTest test;
    GazeTracker tracker;
    const Vec3 head{0, 1.6f, 0};
    test.Start(head, Quat{});
    std::uint32_t seed = 7;
    auto noise = [&] { seed = seed * 1664525u + 1013904223u; return (float((seed >> 8) & 0xFFFF) / 65535.0f - 0.5f) * 0.012f; };
    for (double t = 0; t < GazeTest::kDuration + 0.1; t += 1.0 / 240.0) {
        const GazeTest::Phase phase = GazeTest::PhaseAt(t);
        const double seen = phase == GazeTest::Phase::Snap ? t - 0.2 : t - 0.04;
        const Vec3 raw = ((test.Target(seen) - head).Normalized() + Vec3{noise(), noise(), noise()}).Normalized();
        tracker.Add(t, raw);
        test.Add({t, head, raw, tracker.Direction(), tracker.InSaccade()});
    }
    CHECK(!test.Running());
    const GazeTest::Result r = test.Score();
    CHECK(r.rate > 230 && r.rate < 250);
    CHECK(r.raw.accuracy < 0.6f);
    CHECK(r.filtered.precisionS2S < r.raw.precisionS2S * 0.5f);
    CHECK(r.raw.snapsLanded == GazeTest::kJumps);
    CHECK(r.raw.snapLatencyMs >= 190 && r.raw.snapLatencyMs < 260);
    CHECK(std::abs(r.raw.pursuitLagMs - 40) <= 10);
    CHECK(r.saccades >= 10 && r.saccades <= 14);
    std::printf("gaze test (simulated eye): raw accuracy %.2f, jitter %.3f -> %.3f deg; snap %.0f -> %.0f ms; pursuit lag %.0f -> %.0f ms; %d saccades\n",
                r.raw.accuracy, r.raw.precisionS2S, r.filtered.precisionS2S, r.raw.snapLatencyMs, r.filtered.snapLatencyMs, r.raw.pursuitLagMs, r.filtered.pursuitLagMs, r.saccades);
}

static void TestGazeTracker() {
    GazeTracker::Settings euro;
    euro.filter = GazeTracker::Settings::Filter::OneEuro; // (this test follows the speed-based saccade logic and its landing prediction)
    GazeTracker g(euro);
    const double dt = 1.0 / 200.0;
    double time = 0;
    std::uint32_t seed = 1;
    auto noise = [&] { seed = seed * 1664525u + 1013904223u; return (float((seed >> 8) & 0xFFFF) / 65535.0f - 0.5f) * 0.012f; }; // ~ +-0.35 deg
    auto dirAt = [](float yawDeg) { const float r = yawDeg / 57.2957795f; return Vec3{std::sin(r), 0, -std::cos(r)}; };
    float rawJitter = 0, outJitter = 0;
    for (int i = 0; i < 200; ++i, time += dt) { // 1 s fixation at 0 deg
        const Vec3 d = (dirAt(0) + Vec3{noise(), noise(), 0}).Normalized();
        g.Add(time, d);
        if (i > 40) { rawJitter = std::max(rawJitter, GazeTracker::Angle(d, dirAt(0))), outJitter = std::max(outJitter, GazeTracker::Angle(g.Direction(), dirAt(0))); }
    }
    // a 20 degree saccade on the main sequence: peak 560 (1 - e^(-20/14)) = 426 deg/s; this bell profile peaks at
    // 2 A / T, so T = 94 ms
    const float amplitude = 20.0f, duration = 2.0f * amplitude / 426.0f;
    float firstPredictionError = -1;
    double firstPredictionAt = 0;
    for (double s = dt; s <= duration + 1e-9; s += dt, time += dt) {
        const float u = float(s / duration), pos = amplitude * (u - std::sin(6.2831853f * u) / 6.2831853f); // smooth bell velocity
        g.Add(time, dirAt(pos));
        if (g.InSaccade() && firstPredictionError < 0 && GazeTracker::Angle(g.Direction(), dirAt(pos)) > 1.0f) {
            firstPredictionError = GazeTracker::Angle(g.Direction(), dirAt(amplitude)), firstPredictionAt = s;
        }
    }
    for (int i = 0; i < 60; ++i, time += dt) { g.Add(time, dirAt(amplitude)); }
    const float landed = GazeTracker::Angle(g.Direction(), dirAt(amplitude));
    std::printf("gaze tracker: fixation jitter %.2f deg raw -> %.2f filtered; saccades %llu; prediction %.1f deg off the landing at %.0f ms of %.0f; settled %.2f deg\n",
                rawJitter, outJitter, (unsigned long long)g.Saccades(), firstPredictionError, firstPredictionAt * 1000, duration * 1000, landed);
    CHECK(outJitter < rawJitter * 0.6f && g.Saccades() == 1 && firstPredictionError >= 0 && firstPredictionError < 6.0f && landed < 0.5f);
}

// Lightmap UVs: a box and a sphere unwrapped - every UV inside the atlas, no texel claimed by two charts (triangles
// grown by half a texel), true scale within the projection's cosine, and the atlas reasonably full.
static void TestUnwrap() {
    for (int shape = 0; shape < 3; ++shape) {
        const MeshData mesh = shape == 0 ? MakeBox({1.0f, 2.0f, 0.5f}) : shape == 1 ? MakeSphere(1.0f, 32, 16) : MakePlane({4, 4});
        std::vector<Vec3> pos;
        for (const Vertex3D& v : mesh.vertices) { pos.push_back(v.position); }
        UnwrapOptions o;
        o.resolution = 256, o.padding = 2;
        const UnwrapResult u = Unwrap(pos, mesh.indices, o);
        CHECK(u.ok && u.indices.size() == mesh.indices.size());
        if (!u.ok) { continue; }
        const int R = int(o.resolution);
        std::vector<std::int32_t> owner(std::size_t(R) * R, -1);
        int outside = 0, overlaps = 0;
        double uvArea = 0, worst = 1e9, best = 0;
        for (std::size_t t = 0; t < u.indices.size() / 3; ++t) {
            Vec2 q[3];
            for (int k = 0; k < 3; ++k) {
                q[k] = u.uv[u.indices[t * 3 + std::size_t(k)]] * float(R);
                outside += q[k].x < 0 || q[k].y < 0 || q[k].x > float(R) || q[k].y > float(R);
            }
            const double area = std::fabs(double((q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[2].x - q[0].x) * (q[1].y - q[0].y))) * 0.5;
            uvArea += area;
            const Vec3 a = pos[u.vertexOf[u.indices[t * 3]]], b = pos[u.vertexOf[u.indices[t * 3 + 1]]], c = pos[u.vertexOf[u.indices[t * 3 + 2]]];
            const double world = Cross(b - a, c - a).Length() * 0.5 * double(u.texelsPerUnit) * double(u.texelsPerUnit);
            if (world > 1e-3 * double(u.texelsPerUnit) * double(u.texelsPerUnit) * 0.01) { worst = std::min(worst, area / world), best = std::max(best, area / world); } // (not the sphere's slivers at the poles)
            const int x0 = std::max(0, int(std::floor(std::min({q[0].x, q[1].x, q[2].x}) - 1))), x1 = std::min(R - 1, int(std::ceil(std::max({q[0].x, q[1].x, q[2].x}) + 1)));
            const int y0 = std::max(0, int(std::floor(std::min({q[0].y, q[1].y, q[2].y}) - 1))), y1 = std::min(R - 1, int(std::ceil(std::max({q[0].y, q[1].y, q[2].y}) + 1)));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const Vec2 p{float(x) + 0.5f, float(y) + 0.5f};
                    float d = 1e9f; // distance from the texel centre to the triangle's edges
                    for (int e = 0; e < 3; ++e) {
                        const Vec2 e0 = q[e], e1 = q[(e + 1) % 3], ed = e1 - e0;
                        const float len2 = ed.x * ed.x + ed.y * ed.y;
                        const float s = len2 > 0 ? std::clamp(((p.x - e0.x) * ed.x + (p.y - e0.y) * ed.y) / len2, 0.0f, 1.0f) : 0.0f;
                        const Vec2 near{e0.x + ed.x * s - p.x, e0.y + ed.y * s - p.y};
                        d = std::min(d, std::sqrt(near.x * near.x + near.y * near.y));
                    }
                    const float s0 = (q[1].x - q[0].x) * (p.y - q[0].y) - (q[1].y - q[0].y) * (p.x - q[0].x);
                    const float s1 = (q[2].x - q[1].x) * (p.y - q[1].y) - (q[2].y - q[1].y) * (p.x - q[1].x);
                    const float s2 = (q[0].x - q[2].x) * (p.y - q[2].y) - (q[0].y - q[2].y) * (p.x - q[2].x);
                    const bool inside = (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
                    if (!inside && d > 0.5f) { continue; }
                    std::int32_t& o2 = owner[std::size_t(y) * R + std::size_t(x)];
                    if (o2 >= 0 && o2 != std::int32_t(u.chartOf[t])) { ++overlaps; }
                    o2 = std::int32_t(u.chartOf[t]);
                }
            }
        }
        const double fill = uvArea / double(R * R);
        std::printf("unwrap %s: %u charts, %zu -> %zu vertices, %.1f texels/unit, atlas %.0f%% full, scale %.2f..%.2f, %d outside, %d texels shared\n",
                    shape == 0 ? "box" : shape == 1 ? "sphere" : "plane", u.charts, mesh.vertices.size(), u.vertexOf.size(), u.texelsPerUnit, fill * 100, worst, best, outside, overlaps);
        CHECK(outside == 0 && overlaps == 0);
        CHECK(worst > 0.6 && best < 1.01);         // (projection: cos of up to the chart angle; never stretched)
        CHECK(fill > (shape == 1 ? 0.3 : 0.45));
        if (shape == 0) { CHECK(u.charts == 6); }
        if (shape == 2) { CHECK(u.charts == 1); }
    }
}

static void TestFileSystemStorage() {
    int checks = 0;
    const auto check = [&](bool ok, std::string_view what) {
        if (!ok) { std::printf("FAIL file system: %s\n", what.data()); }
        CHECK(ok);
        ++checks;
    };
    // ---- URI handling: schemes are isolated, nothing escapes a mount, odd names round-trip
    {
        VirtualFileSystem vfs;
        vfs.Mount("mem", std::make_unique<MemoryMount>());
        vfs.Mount("mem2", std::make_unique<MemoryMount>());
        check(vfs.WriteText(Uri("mem://iso.txt"), "one") && vfs.WriteText(Uri("mem2://iso.txt"), "two"), "same path in two schemes");
        check(vfs.ReadText(Uri("mem://iso.txt")).value_or("") == "one" && vfs.ReadText(Uri("mem2://iso.txt")).value_or("") == "two", "schemes do not see each other");
        check(!Uri("mem://../secret.txt").IsValid() && !Uri("mem://a/../../secret.txt").IsValid(), "dot-dot refused");
        check(!vfs.ReadBytes(Uri("mem://../secret.txt")).has_value(), "no read outside the mount");
        check(vfs.WriteText(Uri("mem://\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e/\xf0\x9f\x99\x82.txt"), "unicode"), "Japanese + emoji name write");
        check(vfs.ReadText(Uri("mem://\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e/\xf0\x9f\x99\x82.txt")).value_or("") == "unicode", "Japanese + emoji name read");
        check(vfs.WriteText(Uri("mem://with space/file name.txt"), "spaced"), "spaces in the name");
        check(vfs.ReadText(Uri("mem://with space/file name.txt")).value_or("") == "spaced", "spaces read back");
        const std::string longName(255, 'n');
        check(vfs.WriteText(Uri("mem://" + longName + ".txt"), "long") && vfs.Exists(Uri("mem://" + longName + ".txt")), "255-character name");
        check(vfs.WriteText(Uri("mem://Case.txt"), "upper") && vfs.Exists(Uri("mem://Case.txt")) && !vfs.Exists(Uri("mem://case.txt")), "names are case-sensitive");
    }
    // ---- MemoryMount: overwrite, zero bytes, a 50 MB file, remove, list
    {
        VirtualFileSystem vfs;
        vfs.Mount("mem", std::make_unique<MemoryMount>());
        check(vfs.WriteText(Uri("mem://a.txt"), "first") && vfs.WriteText(Uri("mem://a.txt"), "second"), "overwrite");
        check(vfs.ReadText(Uri("mem://a.txt")).value_or("") == "second", "read sees the overwrite");
        check(vfs.Write(Uri("mem://empty.bin"), nullptr, 0), "zero-byte write");
        const auto empty = vfs.ReadBytes(Uri("mem://empty.bin"));
        check(empty.has_value() && empty->empty(), "zero-byte read");
        ByteBuffer big(50u << 20);
        for (std::size_t i = 0; i < big.size(); i += 4096) { big[i] = std::byte(i & 0xff); }
        check(vfs.Write(Uri("mem://big.bin"), big.data(), big.size()), "50 MB write");
        const auto back = vfs.ReadBytes(Uri("mem://big.bin"));
        check(back.has_value() && *back == big, "50 MB read matches");
        check(vfs.List(Uri("mem://")).size() == 3, "list counts the files");
        check(vfs.Remove(Uri("mem://a.txt")) && !vfs.Exists(Uri("mem://a.txt")), "remove");
        check(!vfs.Remove(Uri("mem://a.txt")) && !vfs.Remove(Uri("mem://never.txt")), "removing a missing file fails");
        check(!vfs.ReadBytes(Uri("mem://missing.txt")).has_value(), "missing file: an error, not a crash");
    }
#if !defined(__wasm__)
    // ---- DirectoryMount: real files (Unicode + spaces on disk), read-only refuses, a file removed while open
    {
        std::error_code ec;
        const auto root = std::filesystem::temp_directory_path(ec) / "macro-fs-test";
        std::filesystem::create_directories(root, ec);
        check(!ec, "temp directory created");
        {
            VirtualFileSystem vfs;
            vfs.Mount("dir", std::make_unique<DirectoryMount>(Utf8FromPath(root), true));
            check(vfs.WriteText(Uri("dir://saves/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e save.txt"), "on disk"), "DirectoryMount unicode + spaces write");
            check(vfs.ReadText(Uri("dir://saves/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e save.txt")).value_or("") == "on disk", "DirectoryMount unicode read");
            check(vfs.List(Uri("dir://saves")).size() == 1, "DirectoryMount list");
            const auto stamp = vfs.ModifiedStamp(Uri("dir://saves/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e save.txt"));
            check(stamp > 0, "DirectoryMount modification stamp");
            {   // the file is open while it is removed: POSIX unlinks it, Windows refuses (the bug that killed
                // core_tests with exit 9 - the tests use error_code everywhere and only assert POSIX)
                const std::string native = vfs.NativePath(Uri("dir://saves/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e save.txt"));
                std::ofstream open(native, std::ios::binary);
                const bool removed = vfs.Remove(Uri("dir://saves/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e save.txt"));
#if defined(_WIN32)
                check(!removed || !std::filesystem::exists(PathFromUtf8(native), ec), "Windows may refuse to remove an open file");
#else
                check(removed, "remove while the file is open (POSIX unlinks)");
#endif
                open.close();
                std::filesystem::remove(std::filesystem::path(native), ec); // tidy up either way (error_code: may be gone)
            }
        }
        {
            VirtualFileSystem vfs;
            vfs.Mount("ro", std::make_unique<DirectoryMount>(Utf8FromPath(root), false));
            check(!vfs.WriteText(Uri("ro://no.txt"), "refused"), "a read-only mount refuses writes");
            check(!vfs.Remove(Uri("ro://no.txt")), "a read-only mount refuses removes");
        }
        std::filesystem::remove_all(root, ec);
    }
    // ---- PickedFileMount: one file picked for reading (not writable), one for saving
    {
        std::error_code ec;
        const auto root = std::filesystem::temp_directory_path(ec) / "macro-fs-picked";
        std::filesystem::create_directories(root, ec);
        const auto open = root / "chosen.txt", save = root / "target.txt";
        { std::ofstream f(open, std::ios::binary); f << "picked"; }
        VirtualFileSystem vfs;
        auto mount = std::make_unique<PickedFileMount>();
        PickedFileMount* picked = mount.get();
        vfs.Mount("picked", std::move(mount));
        const Uri forReading = picked->Add(Utf8FromPath(open), false);
        const Uri forSaving = picked->Add(Utf8FromPath(save), true);
        check(vfs.ReadText(forReading).value_or("") == "picked", "picked file reads");
        check(!vfs.WriteText(forReading, "no"), "a file picked for reading refuses writes");
        check(vfs.WriteText(forSaving, "saved") && vfs.ReadText(forSaving).value_or("") == "saved", "a file picked for saving writes");
        std::filesystem::remove_all(root, ec);
    }
#endif
    // ---- OverlayMount: the top layer wins reads, writes go to the first writable layer, List merges
    {
        std::error_code ec;
        const auto topDir = std::filesystem::temp_directory_path(ec) / "macro-fs-overlay";
        std::filesystem::create_directories(topDir, ec);
        { std::ofstream f(topDir / "shadowed.txt", std::ios::binary); f << "top"; }
        VirtualFileSystem vfs;
        std::vector<std::unique_ptr<IMount>> layers;
        layers.push_back(std::make_unique<DirectoryMount>(Utf8FromPath(topDir), false)); // top: read-only
        layers.push_back(std::make_unique<MemoryMount>());                               // mid: takes the writes
        layers.push_back(std::make_unique<MemoryMount>());                               // bottom
        MemoryMount* mid = static_cast<MemoryMount*>(layers[1].get());
        MemoryMount* bottom = static_cast<MemoryMount*>(layers[2].get());
        bottom->Restore("base.txt", std::as_bytes(std::span{"bottom", 6}));
        vfs.Mount("over", std::make_unique<OverlayMount>(std::move(layers)));
        check(vfs.ReadText(Uri("over://base.txt")).value_or("") == "bottom", "the bottom layer is reachable");
        check(vfs.ReadText(Uri("over://shadowed.txt")).value_or("") == "top", "the top layer wins the read");
        check(vfs.WriteText(Uri("over://shadowed.txt"), "from the overlay"), "write through the overlay");
        const auto inMid = mid->Read("shadowed.txt");
        check(inMid.has_value() && !bottom->Exists("shadowed.txt"), "the write landed in the first writable layer");
        check(vfs.ReadText(Uri("over://shadowed.txt")).value_or("") == "top", "a read-only layer above still shadows it (reads go top first)");
        check(vfs.WriteText(Uri("over://fresh.txt"), "new") && vfs.ReadText(Uri("over://fresh.txt")).value_or("") == "new", "a new file written through the overlay is visible");
        const auto names = vfs.List(Uri("over://"));
        check(names.size() >= 2, "List merges the layers");
        std::filesystem::remove_all(topDir, ec);
    }
    // ---- Concurrency: writes from several jobs to different files at once (MemoryMount had no lock until
    // this test found it, 19 Dec)
    {
        VirtualFileSystem vfs;
        vfs.Mount("mem", std::make_unique<MemoryMount>());
        auto jobs = CreateJobSystem(4);
        struct Write {
            VirtualFileSystem* vfs;
            std::atomic<int> index{0};
            std::atomic<int> refused{0};
        };
        Write ctx{&vfs};
        constexpr int kWrites = 12;
        std::vector<JobHandle> handles;
        const TaskFn task = [](void* p) {
            Write& w = *static_cast<Write*>(p);
            const int i = w.index.fetch_add(1);
            std::string text = "payload " + std::to_string(i) + " " + std::string(500, char('a' + i % 26));
            if (!w.vfs->WriteText(Uri("mem://jobs/file" + std::to_string(i) + ".txt"), text)) { ++w.refused; }
        };
        for (int i = 0; i < kWrites; ++i) { handles.push_back(jobs->Run(task, &ctx)); }
        for (const JobHandle h : handles) { jobs->Wait(h); }
        check(ctx.refused.load() == 0, "no job's write was refused");
        bool all = true;
        for (int i = 0; i < kWrites; ++i) {
            const std::string text = "payload " + std::to_string(i) + " " + std::string(500, char('a' + i % 26));
            all = all && vfs.ReadText(Uri("mem://jobs/file" + std::to_string(i) + ".txt")).value_or("") == text;
        }
        check(all, "every concurrent write landed intact");
    }
    std::printf("file system storage: %d checks\n", checks);
}

static void TestConvert() { // every f16 code both ways, floats (ties, overflow, denormals) to f16 / bf16, int8 dots
    std::vector<std::uint16_t> codes(65536);
    for (std::uint32_t i = 0; i < 65536; ++i) { codes[i] = std::uint16_t(i); }
    std::vector<float> f(65536);
    F16ToF32(codes.data(), f.data(), f.size());
    std::vector<std::uint16_t> back(65536);
    F32ToF16(f.data(), back.data(), f.size());
    int bad = 0;
    for (std::uint32_t i = 0; i < 65536; ++i) {
        const bool nan = (i & 0x7C00u) == 0x7C00u && (i & 0x3FFu);
        if (nan ? !(std::isnan(f[i]) && (back[i] & 0x7C00u) == 0x7C00u && (back[i] & 0x3FFu)) : back[i] != i) { ++bad; }
    }
    // floats between codes: the reference rounding (ties to even) from double maths
    std::uint32_t seed = 3;
    std::vector<float> probe;
    for (int i = 0; i < 20000; ++i) { seed = seed * 1664525u + 1013904223u; probe.push_back(std::ldexp(float(seed >> 8) / 16777216.0f * 2.0f - 1.0f, int(seed % 40) - 26)); }
    for (float v : {65504.0f, 65519.0f, 65520.0f, 1e6f, -1e6f, 5.96e-8f, 2.98e-8f, 2.99e-8f, 0.0f, -0.0f, 1.00048828125f, 1.000732421875f}) { probe.push_back(v); }
    std::vector<std::uint16_t> h(probe.size()), bf(probe.size());
    F32ToF16(probe.data(), h.data(), probe.size());
    F32ToBF16(probe.data(), bf.data(), probe.size());
    for (std::size_t i = 0; i < probe.size(); ++i) {
        // reference: the nearest f16 code by value (ties to the even code), via the code table
        const double v = probe[i];
        std::uint16_t best = 0;
        double bestErr = 1e300;
        const std::uint16_t s = std::signbit(probe[i]) ? 0x8000u : 0u;
        for (std::uint32_t c = 0; c < 0x7C01u; ++c) { // magnitudes 0 .. inf
            const double cv = c == 0x7C00u ? (std::fabs(v) >= 65520.0 ? std::fabs(v) : 1e300) : double(f[c]);
            const double err = std::fabs(cv - std::fabs(v));
            if (err < bestErr || (err == bestErr && (c & 1u) == 0)) { bestErr = err, best = std::uint16_t(c); }
        }
        if (h[i] != (best | s)) { ++bad; }
        const std::uint32_t u = std::bit_cast<std::uint32_t>(probe[i]);
        if (bf[i] != std::uint16_t((u + 0x7FFFu + ((u >> 16) & 1u)) >> 16)) { ++bad; }
    }
    std::vector<std::int8_t> a(1000), b(1000);
    std::int32_t want = 0;
    for (int i = 0; i < 1000; ++i) { seed = seed * 1664525u + 1013904223u; a[i] = std::int8_t(seed >> 24), b[i] = std::int8_t(seed >> 16), want += a[i] * b[i]; }
    if (DotI8(a.data(), b.data(), 1000) != want || DotI8(a.data(), b.data(), 7) != [&] { std::int32_t w = 0; for (int i = 0; i < 7; ++i) { w += a[i] * b[i]; } return w; }()) { ++bad; }
    CHECK(bad == 0);
    std::printf("convert (%s): all f16 codes, %zu floats to f16 / bf16, int8 dots: %d wrong\n", ConvertKernelNames(), probe.size(), bad);
}

static void TestGguf() { // write a small model file, read it back; truncations and garbage fail cleanly
    std::vector<std::uint8_t> q8(34 * 4), f16(2 * 64);
    for (std::size_t i = 0; i < q8.size(); ++i) { q8[i] = std::uint8_t(i * 7); }
    for (std::size_t i = 0; i < f16.size(); ++i) { f16[i] = std::uint8_t(i); }
    const GgufWriteTensor tensors[] = {{"blk.0.attn_q.weight", {32, 4}, GgmlType::Q8_0, q8}, {"output_norm.weight", {64}, GgmlType::F16, f16}};
    const std::vector<std::pair<std::string, GgufValue>> meta = {
        {"general.architecture", std::string("llama")}, {"llama.context_length", std::uint64_t(4096)},
        {"tokenizer.ggml.tokens", GgufArray{std::string("<s>"), std::string("</s>"), std::string("hi")}}, {"general.flag", true},
        {"llama.rope.freq_base", 10000.0}};
    for (std::uint32_t alignment : {32u, 64u}) {
        const std::vector<std::uint8_t> file = WriteGguf(meta, tensors, alignment);
        GgufFile f;
        std::string err;
        CHECK(ParseGguf(file, f, &err));
        CHECK(f.version == 3 && f.alignment == alignment && f.String("general.architecture") == "llama" && f.Unsigned("llama.context_length") == 4096);
        const GgufValue* toks = f.Value("tokenizer.ggml.tokens");
        CHECK(toks && std::holds_alternative<GgufArray>(*toks) && std::get<GgufArray>(*toks).size() == 3);
        const GgufTensor* t = f.Find("blk.0.attn_q.weight");
        CHECK(t && t->type == GgmlType::Q8_0 && t->Elements() == 128 && t->data.size() == q8.size() && std::memcmp(t->data.data(), q8.data(), q8.size()) == 0);
        const GgufTensor* n = f.Find("output_norm.weight");
        CHECK(n && n->data.size() == f16.size() && std::memcmp(n->data.data(), f16.data(), f16.size()) == 0 &&
              (reinterpret_cast<std::uintptr_t>(n->data.data()) - reinterpret_cast<std::uintptr_t>(file.data())) % alignment == 0);
        int failedCleanly = 0;
        for (std::size_t cut = 0; cut < file.size(); cut += 7) { // every truncation fails without reading past the end
            GgufFile g;
            failedCleanly += ParseGguf(std::span<const std::uint8_t>(file.data(), cut), g, &err) ? 0 : 1;
        }
        CHECK(failedCleanly == int((file.size() + 6) / 7));
    }
    std::printf("gguf: v3 write + read, metadata arrays, q8_0 / f16 tensors, alignment 32 / 64, truncations rejected\n");
}

static void TestSgemm() { // the CPU SGEMM kernel this machine picked, against a double-precision reference (odd sizes: edges)
    std::uint32_t seed = 5;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(int(seed >> 24) - 128) / 64.0f; };
    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(3);
    for (const auto& [m, n, k] : {std::array<int, 3>{37, 53, 300}, std::array<int, 3>{64, 64, 64}, std::array<int, 3>{1, 7, 513}, std::array<int, 3>{129, 31, 17}}) {
        std::vector<float> a(std::size_t(m) * k), b(std::size_t(k) * n), c(std::size_t(m) * n, 0.5f), c2 = c;
        for (float& x : a) { x = rnd(); }
        for (float& x : b) { x = rnd(); }
        Sgemm(m, n, k, a.data(), k, b.data(), n, c.data(), n, false, jobs.get());
        Sgemm(m, n, k, a.data(), k, b.data(), n, c2.data(), n, true, nullptr);
        double worst = 0;
        for (int i = 0; i < m; ++i) {
            for (int j = 0; j < n; ++j) {
                double ref = 0;
                for (int p = 0; p < k; ++p) { ref += double(a[std::size_t(i) * k + p]) * double(b[std::size_t(p) * n + j]); }
                worst = std::max({worst, std::fabs(double(c[std::size_t(i) * n + j]) - ref), std::fabs(double(c2[std::size_t(i) * n + j]) - 0.5 - ref)});
            }
        }
        CHECK(worst < 1e-2);
        if (worst >= 1e-2) { std::printf("sgemm %dx%dx%d worst %g\n", m, n, k, worst); }
    }
    std::printf("sgemm (%s): odd sizes, accumulate and threads match the reference\n", SgemmKernelName());
}

namespace golden {
#include "data/shape_golden.inc"
}

static std::vector<std::uint8_t> ReadAll(const char* path) {
    std::vector<std::uint8_t> out;
    if (std::FILE* f = std::fopen(path, "rb")) {
        std::uint8_t buf[65536];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) { out.insert(out.end(), buf, buf + n); }
        std::fclose(f);
    }
    return out;
}

namespace golden {
#include "data/linebreak_golden.inc"
#include "data/bidi_golden.inc"
}

namespace reflecttest {
struct Stats { std::int32_t level = 1; float speed = 2.5f; };
struct Hero { macro::Vec3 home{}; Stats stats{}; bool alive = true; macro::Entity target{}; std::array<char, 16> title{}; macro::Color tint{}; };
} // namespace reflecttest
MACRO_REFLECT(reflecttest::Stats, level, speed)
MACRO_REFLECT(reflecttest::Hero, home, stats, alive, target, title, tint)

static void TestReflectScene() {
    std::printf("reflection, scene files, undo\n");
    using namespace macro;
    using reflecttest::Hero;
    const reflect::TypeInfo* hero = reflect::Registry::Get().Find("Hero");
    CHECK(hero && hero->component && hero->fields.size() == 6 && hero->fields[1].type == reflect::FieldType::Struct);
    CHECK(reflect::Registry::Get().Find("Transform3D") && reflect::Registry::Get().Find("Name"));
    Hero h;
    h.home = {1, 2, 3}, h.stats.level = 7, h.alive = false, h.tint = {0.5f, 0.25f, 1, 1};
    std::memcpy(h.title.data(), "Sir", 3);
    const Json j = reflect::ToJson(*hero, &h);
    Hero back;
    CHECK(reflect::FromJson(*hero, j, &back));
    CHECK(back.home.y == 2 && back.stats.level == 7 && back.stats.speed == 2.5f && !back.alive && std::string(back.title.data()) == "Sir" && back.tint.g == 0.25f);
    CHECK(reflect::FromJson(*hero, Json::Parse(R"({"alive": true, "bogus": 4})"), &back) && back.alive && back.stats.level == 7); // partial
    CHECK(reflect::FieldFromString(*hero->FindField("home"), "4 5 6", &back) && back.home.z == 6);
    CHECK(reflect::FieldToString(*hero->FindField("home"), &back) == "4 5 6");
    // scenes: a parent / child pair and a target reference survive a round trip into another world, twice (prefab)
    World w;
    const Entity a = w.Create(), b = w.Create();
    w.Add(a, Name::From("Root"));
    w.Add(a, Transform3D{{1, 0, 0}});
    w.Add(b, Name::From("Child"));
    w.Add(b, Parent{a});
    w.Add(b, Hero{{}, {3, 1}, true, a});
    const std::string text = scene::Save(w);
    World w2;
    w2.Create(); // something already there: ids must not collide
    scene::LoadResult r1, r2;
    CHECK(scene::Load(w2, text, &r1) && scene::Load(w2, text, &r2));
    CHECK(r1.created.size() == 2 && r2.created.size() == 2 && r1.warnings.empty());
    const Entity a1 = r1.created[0], b1 = r1.created[1], a2 = r2.created[0], b2 = r2.created[1];
    CHECK(w2.Get<Name>(a1)->View() == "Root" && w2.Get<Transform3D>(a1)->position.x == 1);
    CHECK(w2.Get<Parent>(b1)->entity == a1 && w2.Get<Hero>(b1)->target == a1 && w2.Get<Hero>(b1)->stats.level == 3);
    CHECK(w2.Get<Parent>(b2)->entity == a2 && w2.Get<Hero>(b2)->target == a2);
    CHECK(scene::Subtree(w, a).size() == 2 && scene::Subtree(w, b).size() == 1);
    // unknown components are skipped with a warning; bad files are refused
    scene::LoadResult r3;
    CHECK(scene::Load(w2, R"({"format":"macro-scene","version":1,"entities":[{"id":1,"components":{"Nope":{}}}]})", &r3) && r3.warnings.size() == 1);
    std::string err;
    CHECK(!scene::Load(w2, "{\"format\":\"other\"}", nullptr, &err) && !err.empty());
    // undo: a drag (three edits with one key) is one step; redo restores the last value
    UndoStack undo;
    Hero* hb = w.Get<Hero>(b);
    for (int step = 1; step <= 3; ++step) {
        std::vector<std::uint8_t> before(sizeof(Hero)), after(sizeof(Hero));
        std::memcpy(before.data(), hb, sizeof(Hero));
        hb->stats.level = 3 + step;
        std::memcpy(after.data(), hb, sizeof(Hero));
        undo.Push(reflect::EditCommand(w, b, *hero, before, after, 42));
    }
    undo.Seal();
    CHECK(hb->stats.level == 6 && undo.Undo() && w.Get<Hero>(b)->stats.level == 3 && !undo.CanUndo());
    CHECK(undo.Redo() && w.Get<Hero>(b)->stats.level == 6);
    { // prefab instances: saved as path + overrides; later prefab edits reach them
        std::string prefabText = text; // Root + Child (Hero targets Root)
        scene::Options opts;
        opts.readPrefab = [&](std::string_view path) -> std::optional<std::string> { if (path == "p.json") { return prefabText; } return std::nullopt; };
        World s;
        const Entity anchor = s.Create();
        s.Add(anchor, Name::From("Anchor"));
        scene::LoadResult made;
        const Entity inst = scene::Instantiate(s, "p.json", opts, nullptr, &made);
        CHECK(inst.IsValid() && made.created.size() == 2 && s.Get<scene::PrefabInstance>(inst)->View() == "p.json");
        CHECK(scene::Overrides(s, inst, opts).empty());
        s.Get<Transform3D>(inst)->position.x = 7;                 // a changed field
        s.Add(inst, Parent{anchor});                              // an added component pointing outside
        s.Remove<Hero>(made.created[1]);                          // a removed component
        const std::vector<std::string> ov = scene::Overrides(s, inst, opts);
        CHECK(ov.size() == 3);
        const std::string saved = scene::Save(s, nullptr, &opts);
        CHECK(saved.find("\"prefab\":\"p.json\"") != std::string::npos && saved.find("\"level\"") == std::string::npos); // no full copy
        prefabText = std::string(text).replace(text.find("\"Root\""), 6, "\"Base\""); // the prefab changes
        World s2;
        scene::LoadResult back;
        CHECK(scene::Load(s2, saved, &back, nullptr, &opts) && back.created.size() == 3);
        Entity root2 = kNullEntity, anchor2 = kNullEntity, child2 = kNullEntity;
        for (Entity e : back.created) {
            const Name* n = s2.Get<Name>(e);
            if (n && n->View() == "Base") { root2 = e; } else if (n && n->View() == "Anchor") { anchor2 = e; } else if (n) { child2 = e; }
        }
        CHECK(root2.IsValid() && anchor2.IsValid() && child2.IsValid());                 // the rename reached the instance
        CHECK(s2.Get<Transform3D>(root2)->position.x == 7 && s2.Get<Parent>(root2)->entity == anchor2);
        CHECK(!s2.Has<Hero>(child2) && s2.Get<Parent>(child2)->entity == root2);
        CHECK(s2.Get<scene::PrefabMember>(child2)->root == root2);
        // without a reader the instance is saved as plain entities
        CHECK(scene::Save(s2).find("\"prefab\"") == std::string::npos);
        scene::Unpack(s2, root2);
        CHECK(!s2.Has<scene::PrefabInstance>(root2) && !s2.Has<scene::PrefabMember>(child2));
        std::string why;
        CHECK(!scene::Instantiate(s2, "missing.json", opts, &why).IsValid() && !why.empty());
    }
}

static void TestLineBreak() {
    std::printf("line breaking\n");
    std::vector<macro::text::LineBreak> breaks;
    int bad = 0;
    for (const auto& c : golden::kLineBreakCases) {
        macro::text::FindLineBreaks(c.text, breaks);
        bool same = breaks.size() == c.breaks.size();
        for (std::size_t i = 0; same && i < breaks.size(); ++i) { same = breaks[i].offset == c.breaks[i]; }
        if (!same && ++bad <= 3) { std::printf("  differs: \"%s\"\n", c.text); }
    }
    CHECK(bad == 0);
    macro::text::FindLineBreaks("a\nb", breaks);
    CHECK(breaks.size() == 2 && breaks[0].offset == 2 && breaks[0].mandatory && breaks[1].mandatory);
    macro::text::FindLineBreaks("", breaks);
    CHECK(breaks.empty());
}

/// QR encoder: a golden symbol (checked module for module against python-qrcode, like 578 random symbols of every
/// version / level / mask were when it was written), sizes, capacity limits, function patterns.
/// Acoustic modem: Reed-Solomon repairs up to parity/2 bad bytes; an invite survives noise, a lead-in, 8 / 44.1 /
/// 48 kHz and a quieter level; random noise alone decodes to nothing.
static void TestAcousticModem() {
    using namespace macro::audio;
    std::uint32_t seed = 11;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    int repaired = 0;
    for (int t = 0; t < 300; ++t) {
        std::vector<std::uint8_t> m(1 + rnd() % 200);
        for (auto& b : m) { b = std::uint8_t(rnd()); }
        const auto cw = macro::audio::detail::RsEncode(m, 16);
        auto bad = cw;
        for (int e = int(rnd() % 9); e > 0; --e) { bad[rnd() % bad.size()] ^= std::uint8_t(1 + rnd() % 255); }
        repaired += macro::audio::detail::RsDecode(bad, 16) && bad == cw;
    }
    CHECK(repaired == 300);
    const std::string invite = "MCR1-7QXK-ABCD-EFGH-IJKL-MNOP-QRST-UVWX-1234";
    const std::vector<std::uint8_t> payload(invite.begin(), invite.end());
    int ok = 0;
    for (std::uint32_t rate : {8000u, 44100u, 48000u}) {
        const std::vector<float> sound = ModemEncode(payload, rate);
        CHECK(std::abs(double(sound.size()) / rate - ModemDurationSeconds(payload.size())) < 0.05);
        std::vector<float> heard(rate * 7 / 10, 0.0f); // (0.7 s before it starts)
        for (float v : sound) { heard.push_back(v * 0.6f); }
        heard.insert(heard.end(), rate / 2, 0.0f);
        for (float& v : heard) { v += (float(rnd() % 2001) / 1000.0f - 1.0f) * 0.3f; } // (loud white noise)
        const auto got = ModemDecode(heard, rate);
        ok += got && std::string(got->begin(), got->end()) == invite;
    }
    CHECK(ok == 3);
    std::vector<float> noise(48000 * 3);
    for (float& v : noise) { v = (float(rnd() % 2001) / 1000.0f - 1.0f) * 0.5f; }
    CHECK(!ModemDecode(noise, 48000));
    std::printf("acoustic modem: %zu-byte invite in %.1f s, 3 sample rates with noise ok, RS 300/300\n", payload.size(), ModemDurationSeconds(payload.size()));
}

static void TestQrCode() {
    QrCode q;
    CHECK(EncodeQr({reinterpret_cast<const std::uint8_t*>("hello"), 5}, q, QrEcc::M, 1, 40, 0) && q.version == 1 && q.size == 21 && q.mask == 0);
    std::string rows;
    for (int y = 0; y < q.size; ++y) { for (int x = 0; x < q.size; ++x) { rows += q.Dark(x, y) ? '1' : '0'; } rows += '\n'; }
    std::uint64_t h = 1469598103934665603ull; // FNV-1a of the module rows
    for (char c : rows) { h = (h ^ std::uint8_t(c)) * 1099511628211ull; }
    CHECK(rows.substr(0, 22) == "111111100110001111111\n"); // (finder, format bits, finder)
    CHECK(h == 0xbe9e3e9c726eafefull || (std::printf("qr golden hash %llx\n", (unsigned long long)h), false));
    CHECK(EncodeQr("macro://join/MCR1-ABCD-EFGH-IJKL", q) && q.version == 3 && q.mask >= 0 && q.mask < 8); // (auto mask)
    for (int i = 0; i < 7; ++i) { CHECK(q.Dark(i, 0) && q.Dark(q.size - 1 - i, 0) && q.Dark(0, q.size - 1 - i)); } // finder edges
    std::vector<std::uint8_t> big(2953, 'x');
    CHECK(EncodeQr(big, q, QrEcc::L) && q.version == 40 && q.size == 177);
    big.push_back('x');
    CHECK(!EncodeQr(big, q, QrEcc::L));                            // (more than version 40-L holds)
    CHECK(!EncodeQr(std::vector<std::uint8_t>(20, 'y'), q, QrEcc::H, 1, 1) && EncodeQr(std::vector<std::uint8_t>(20, 'y'), q, QrEcc::H) && q.version == 3);
}

static void TestBidi() {
    std::printf("bidi\n");
    using namespace macro::text;
    std::vector<BidiRun> runs;
    int bad = 0;
    for (const auto& c : golden::kBidiCases) {
        const std::string_view text(c.text);
        std::vector<std::size_t> starts; // byte offset of each code point
        for (std::size_t i = 0; i < text.size(); ++i) { if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) { starts.push_back(i); } }
        const int para = BidiLine(text, c.base, runs);
        std::vector<int> order;
        for (const BidiRun& r : runs) {
            const std::size_t before = order.size();
            for (std::size_t k = 0; k < starts.size(); ++k) {
                if (starts[k] < r.start || starts[k] >= r.end) { continue; }
                if (std::find(c.removed.begin(), c.removed.end(), int(k)) == c.removed.end()) { order.push_back(int(k)); }
            }
            if (r.rtl()) { std::reverse(order.begin() + std::ptrdiff_t(before), order.end()); }
        }
        if ((para != c.para || order != c.order) && ++bad <= 3) { std::printf("  differs: case with %zu code points\n", starts.size()); }
    }
    CHECK(bad == 0);
    CHECK(!HasRightToLeft("plain ascii") && HasRightToLeft("abc \xd7\x90"));
    CHECK(BidiMirror('(') == ')' && BidiMirror('a') == 'a');
    CHECK(JoiningType(0x0628) == 3 && JoiningType(0x0627) == 1 && JoiningType('a') == 0); // beh dual, alef right
    CHECK(BidiLine("", 0, runs) == 0 && runs.empty());
}

static void TestOpenType() {
    std::printf("opentype\n");
    using namespace macro::text;
    // shaping matches HarfBuzz (ligatures, kerning, composition of e + combining acute, Cyrillic)
    for (const auto& g : golden::kGoldenShapes) {
        const auto bytes = ReadAll(g.font);
        CHECK(!bytes.empty());
        auto face = FontFace::Load(bytes);
        CHECK(face != nullptr);
        if (!face) { continue; }
        std::vector<ShapedGlyph> run;
        ShapeOptions go;
        go.rtl = g.rtl;
        text::Shape(*face, g.text, run, go);
        bool same = run.size() == g.glyphs.size();
        for (std::size_t i = 0; same && i < run.size(); ++i) {
            same = int(run[i].glyph) == g.glyphs[i][0] && int(run[i].xAdvance) == g.glyphs[i][1] &&
                   int(run[i].xOffset) == g.glyphs[i][2] && int(run[i].yOffset) == g.glyphs[i][3];
        }
        if (!same) {
            std::printf("  shaping differs from HarfBuzz: %s \"%s\"\n   ours:", g.font, g.text);
            for (const ShapedGlyph& sg : run) { std::printf(" {%u,%d,%d,%d}", sg.glyph, int(sg.xAdvance), int(sg.xOffset), int(sg.yOffset)); }
            std::printf("\n");
        }
        CHECK(same);
    }
    // metrics, cmap and outlines
    const auto noto = ReadAll("assets/fonts/NotoSans-Regular.ttf");
    auto face = FontFace::Load(noto);
    CHECK(face && face->unitsPerEm == 1000 && face->familyName == "Noto Sans" && !face->cff);
    const std::uint32_t a = face->GlyphIndex('a');
    CHECK(a == 68 && face->Advance(a) == 561 && face->GlyphIndex(0x10FFFF) == 0);
    std::vector<PathCommand> path;
    CHECK(face->Outline(a, path) && path.size() > 8 && path[0].kind == PathCommand::Move);
    const GlyphBounds b = face->Bounds(face->GlyphIndex('O'));
    CHECK(!b.empty && b.x1 > b.x0 && b.y1 > 600 && b.y0 < 0);
    // the right-to-left order flag reverses the output
    std::vector<ShapedGlyph> ltr, rtl;
    ShapeOptions o;
    text::Shape(*face, "ab", ltr);
    o.rtl = true;
    text::Shape(*face, "ab", rtl, o);
    CHECK(ltr.size() == 2 && rtl.size() == 2 && ltr[0].glyph == rtl[1].glyph);
    // hostile input: truncated / garbage fonts are refused, never read out of bounds
    std::vector<std::uint8_t> cut(noto.begin(), noto.begin() + 300);
    CHECK(FontFace::Load(cut) == nullptr || FontFace::Load(cut)->numGlyphs >= 0);
    std::vector<std::uint8_t> junk(5000, 0xff);
    CHECK(FontFace::Load(junk) == nullptr);
    // CFF outlines (cubic), a second OFL family; and the remaining table queries
    const auto bask = ReadAll("tests/data/fonts/GFSBaskerville.otf");
    auto cff = FontFace::Load(bask);
    CHECK(cff && cff->cff && FontFace::FaceCount(bask) == 1 && cff->HasTable(Tag("CFF ")) && !cff->HasTable(Tag("glyf")));
    if (cff) {
        int cubic = 0, glyphsWithOutline = 0;
        for (std::uint32_t cp : {U'&', U'\u03b1', U'\u03b2', U'\u03b3', U'\u03bb', U'\u03a9'}) {
            const std::uint32_t g = cff->GlyphIndex(cp);
            if (g == 0 || !cff->Outline(g, path)) { continue; }
            ++glyphsWithOutline;
            for (const PathCommand& c : path) { cubic += c.kind == PathCommand::Cubic; }
            const GlyphBounds gb = cff->Bounds(g);
            CHECK(!gb.empty && gb.x1 > gb.x0 && cff->Advance(g) > 0);
        }
        CHECK(glyphsWithOutline >= 5 && cubic > 10);
        std::vector<ShapedGlyph> run;
        text::Shape(*cff, "\xce\xb1\xce\xb2\xce\xb3 &", run);
        CHECK(run.size() == 5 && run[0].glyph == cff->GlyphIndex(0x3b1));
        for (int trial = 0; trial < 100; ++trial) { // flipped CFF bytes: charstrings must stay bounded
            std::vector<std::uint8_t> bad = bask;
            std::uint32_t seed = 99u + std::uint32_t(trial);
            for (int k = 0; k < 32; ++k) { seed = seed * 1664525u + 1013904223u; bad[seed % bad.size()] ^= std::uint8_t(seed >> 24); }
            if (auto f = FontFace::Load(bad)) {
                for (std::uint32_t g = 0; g < std::min<std::uint32_t>(f->numGlyphs, 64); ++g) { f->Outline(g, path), (void)f->Bounds(g); }
            }
        }
    }
    CHECK(face->KernTable(face->GlyphIndex('A'), face->GlyphIndex('V')) <= 0.0f && !face->HasColorGlyphs());
    std::vector<FontFace::ColorLayer> layers;
    FontFace::ColorBitmap bmp;
    CHECK(!face->ColorLayers(a, layers) && !face->BitmapGlyph(a, 32, bmp));
    CHECK(face->LeftSideBearing(a) == 46);
    // MSDF: inside > 0.5 > outside, in alpha and in the median of the three channels; the hole of an O is outside
    {
        const float scale = 48.0f / float(face->unitsPerEm), range = 4.0f;
        auto sample = [&](const MsdfGlyph& g, float fx, float fy, int& median) {
            const int px = std::clamp(int(g.originX + fx * scale), 0, g.width - 1), py = std::clamp(int(g.originY - fy * scale), 0, g.height - 1);
            const std::uint8_t* p = &g.pixels[(std::size_t(py) * std::size_t(g.width) + std::size_t(px)) * 4];
            median = std::max(std::min(p[0], p[1]), std::min(std::max(p[0], p[1]), p[2]));
            return int(p[3]);
        };
        int med = 0;
        for (std::uint32_t cp : {U'l', U'O', U'V'}) {
            const std::uint32_t g = face->GlyphIndex(cp);
            MsdfGlyph m;
            CHECK(face->Outline(g, path) && GenerateMsdf(path, scale, range, m));
            CHECK(m.width > 2 * range && m.height > 2 * range && m.pixels.size() == std::size_t(m.width * m.height * 4));
            const GlyphBounds gb = face->Bounds(g);
            const float cx = (gb.x0 + gb.x1) * 0.5f, cy = (gb.y0 + gb.y1) * 0.5f;
            CHECK(sample(m, gb.x0 - 2.0f / scale, cy, med) < 128 && med < 128); // left of the glyph
            if (cp == 'l') { CHECK(sample(m, cx, cy, med) > 128 && med > 128); }
            if (cp == 'O') { CHECK(sample(m, cx, cy, med) < 100 && med < 128); }
            if (cp == 'V') { CHECK(sample(m, cx, gb.y1 + 2.0f / scale, med) < 128); }
        }
        MsdfGlyph empty;
        CHECK(!GenerateMsdf({}, scale, range, empty) && empty.width == 0);
        if (cff) { // cubic outlines too
            MsdfGlyph m;
            CHECK(cff->Outline(cff->GlyphIndex(0x3a9), path) && GenerateMsdf(path, 48.0f / float(cff->unitsPerEm), range, m) && m.width > 0);
        }
    }
    for (int trial = 0; trial < 200; ++trial) { // flipped bytes: must not crash
        std::vector<std::uint8_t> bad = noto;
        std::uint32_t seed = 1234u + std::uint32_t(trial);
        for (int k = 0; k < 64; ++k) { seed = seed * 1664525u + 1013904223u; bad[seed % bad.size()] ^= std::uint8_t(seed >> 24); }
        if (auto f = FontFace::Load(bad)) {
            std::vector<ShapedGlyph> run;
            text::Shape(*f, "office AV naive", run);
            for (const ShapedGlyph& sg : run) { f->Outline(sg.glyph, path); }
        }
    }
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
    TestSgemm();
    TestConvert();
    TestGguf();
    TestGazeTracker();
    TestGazeTest();
    TestAimStabilizer();
    TestOneEuro();
    TestGameUtilities();
    TestControllerAnimator();
    TestFileSystemStorage();
    TestUnwrap();
    TestVecMath();
    TestFft();
    TestConvolver();
    TestAcoustics();
    TestAcousticResponse();
    TestShockwaves();
    TestEnvironmentField();
    TestVbap();
    TestMorphTargets();
    TestFramePacer();
    TestAnimation();
    TestLocomotion();
    TestContacts();
    TestAvatarState();
    TestVisemes();
    TestSocial();
    TestImui();
    TestImuiWidgets();
    TestImuiImage();
    TestImuiMenus();
    TestSvg();
    TestOpenType();
    TestLineBreak();
    TestBidi();
    TestQrCode();
    TestAcousticModem();
    TestReflectScene();
    TestPlayerActions();
    TestBodyIk();
    TestRetarget();
    TestSettingKinds();
    TestDynamicChoices();
    TestDsp();
    TestSplats();
    TestBvh();
    TestEntityIndex();
    TestSpringBones();
    TestProfiler();
    TestTextEdit();
    TestSubtitles();
    TestJson();
    TestGltf();
    TestGltfExtensions();
    TestMeshFormats();
    TestUsd();
    TestShapes();
    TestEnvironment();
    TestFbx();
    TestOfflineOnline();
    TestBindingText();
    TestSkyManager();
    TestProjectiles();
    TestImageOps();
    TestSpriteSheets();
    TestTilemaps();
    TestPathfinding();
    TestNavigation();
    TestNavMesh();
    TestSteering();
    TestAgents();
    TestCameraRigs();
    TestSequencer();
    TestVehicle();
    TestAero();
    TestRopes();
    TestSoftGround();
    TestPacks();
    TestAccessibility();
    TestCrashReports();
    TestSaveGames();
    TestGltfMeshopt();
    TestDialogue();
    TestGltfDraco();
    TestTas();
    TestLinkPath();
    // ECS
    World world;
    Entity a = world.Create();
    Entity b = world.Create();
    world.Add<Transform>(a);
    world.Add<Velocity>(a, {{1, 0}});
    world.Add<Transform>(b);
    int visited = 0;
    world.Each<Transform, Velocity>([&](Entity, Transform& t, Velocity& v) { t.local.position += v.v; ++visited; });
    CHECK(visited == 1);
    CHECK(world.Get<Transform>(a)->local.position.x == 1.0f);
    world.Destroy(a);
    CHECK(!world.IsAlive(a));
    Entity c = world.Create(); // reuses a's slot with a new generation
    CHECK(c.index == a.index && c.generation != a.generation);
    CHECK(world.Get<Transform>(a) == nullptr);
    // removal during iteration
    for (int i = 0; i < 100; ++i) { world.Add<Velocity>(world.Create()); }
    world.Each<Velocity>([&](Entity e, Velocity&) { world.Destroy(e); });
    CHECK(world.Pool<Velocity>().Size() == 0);

    // Events: immediate, deferred, owner removal
    EventBus bus;
    int hits = 0;
    bus.Subscribe<Hit>([&](const Hit& h) { hits += h.damage; }, 7);
    bus.Publish(Hit{2});
    bus.Enqueue(Hit{3});
    CHECK(hits == 2);
    bus.Flush();
    CHECK(hits == 5);
    bus.UnsubscribeOwner(7);
    bus.Publish(Hit{10});
    CHECK(hits == 5);

    // Scheduler order & owner removal
    SystemScheduler sched;
    std::string order;
    sched.Add("b", Phase::Update, [&](World&, const FrameTime&) { order += 'b'; }, 1, 10);
    sched.Add("a", Phase::Update, [&](World&, const FrameTime&) { order += 'a'; }, 2, 0);
    FrameTime ft;
    sched.Run(Phase::Update, world, ft);
    CHECK(order == "ab");
    sched.RemoveOwner(2);
    sched.Run(Phase::Update, world, ft);
    CHECK(order == "abb");
    {   // a mutable system keeps its state between frames
        SystemScheduler s2;
        int last = 0;
        s2.Add("counter", Phase::Update, [n = 0, &last](World&, const FrameTime&) mutable { last = ++n; });
        s2.Run(Phase::Update, world, ft);
        s2.Run(Phase::Update, world, ft);
        CHECK(last == 2);
    }

    // URIs / VFS
    CHECK(Uri("game://textures/car.png").Extension() == "png");
    CHECK(!Uri("game://../secret").IsValid());
    CHECK(Uri("textures\\a.png").ToString() == "game://textures/a.png");
    VirtualFileSystem vfs;
    vfs.Mount("mem", std::make_unique<MemoryMount>());
    vfs.WriteText(Uri("mem://x/y.txt"), "hello");
    CHECK(vfs.ReadText(Uri("mem://x/y.txt")).value_or("") == "hello");

    // Paths that could escape a mount on Windows, or confuse native APIs
    CHECK(!Uri("game://C:/Windows/win.ini").IsValid());
    CHECK(!Uri("game://textures/C:evil.png").IsValid());
    CHECK(!Uri(std::string_view("game://a\0b", 10)).IsValid());

    // Stale entity handles never touch the slot's next owner
    {
        World w;
        const Entity old = w.Create();
        w.Destroy(old);
        const Entity reused = w.Create(); // same index, new generation
        w.Add<Transform>(old, Transform{Transform2D{{9, 9}, 0, {1, 1}}});
        CHECK(!w.Has<Transform>(reused));
        w.Add<Transform>(reused);
        CHECK(!w.Remove<Transform>(old) && w.Has<Transform>(reused));
    }

    // Mutable event handlers keep their state between calls
    {
        EventBus b2;
        int seen = 0;
        b2.Subscribe<Hit>([count = 0, &seen](const Hit&) mutable { seen = ++count; });
        b2.Publish(Hit{1});
        b2.Publish(Hit{1});
        CHECK(seen == 2);
    }

    // Job system: every index visited exactly once, on any number of threads; tasks complete
    for (int threads : {0, 1, 3, 7}) {
        auto jobs = CreateJobSystem(threads);
        std::vector<std::atomic<int>> hits(10000);
        for (int round = 0; round < 20; ++round) {
            jobs->ParallelFor(static_cast<std::uint32_t>(hits.size()), 37, [&](std::uint32_t b, std::uint32_t e, std::uint32_t worker) {
                for (std::uint32_t i = b; i < e; ++i) { hits[i].fetch_add(1, std::memory_order_relaxed); }
                (void)worker;
            });
        }
        bool exact = true;
        for (auto& h : hits) { exact = exact && h.load() == 20; }
        CHECK(exact);
        std::atomic<int> ran{0};
        auto task = [](void* c) { static_cast<std::atomic<int>*>(c)->fetch_add(1); };
        JobHandle handles[8];
        for (auto& h : handles) { h = jobs->Run(task, &ran); }
        for (auto& h : handles) { jobs->Wait(h); }
        CHECK(ran.load() == 8);
        CHECK(jobs->WorkerCount() == static_cast<std::uint32_t>(threads));
    }

    // Thread budgets: ParallelFor through a budget uses at most its thread count; saved counts only load on the same machine
    {
        auto pool = CreateJobSystem(3);
        ThreadBudgets budgets(*pool);
        ThreadBudget& b = budgets.Get("test-consumer");
        CHECK(b.MaxThreads() == 4 && b.Threads() == 4 && !b.Decided());
        for (std::uint32_t cap : {1u, 2u}) {
            b.SetThreads(cap);
            std::atomic<int> sum{0};
            std::uint32_t widest = 0, all = 0; // threads in one call (which pool workers help may change per call)
            for (int round = 0; round < 50; ++round) {
                std::atomic<std::uint32_t> mask{0};
                b.Jobs().ParallelFor(4000, 1, [&](std::uint32_t lo, std::uint32_t hi, std::uint32_t worker) {
                    mask.fetch_or(1u << worker);
                    sum.fetch_add(static_cast<int>(hi - lo));
                    for (volatile int spin = 0; spin < 50; spin = spin + 1) {}
                });
                widest = std::max(widest, static_cast<std::uint32_t>(std::popcount(mask.load())));
                all |= mask.load();
            }
            CHECK(sum.load() == 50 * 4000 && widest <= cap);
            if (cap == 1) { CHECK(all == 1u); }
        }
        CHECK(b.TakeTime() > 0.0 && b.TakeTime() == 0.0);
        ThreadBudget& fixed = budgets.Get("fixed", 2);
        CHECK(fixed.Threads() == 2 && fixed.Decided() && &budgets.Get("fixed") == &fixed);
        b.SetThreads(3), b.SetDecided(true);
        const std::string saved = budgets.Save();
        CHECK(saved.find("test-consumer 3") != std::string::npos && saved.find("fixed") == std::string::npos);
        ThreadBudgets again(*pool);
        again.Configure("pinned", 1);
        again.Load(saved);
        CHECK(again.Get("test-consumer").Threads() == 3 && again.Get("test-consumer").Decided());
        CHECK(again.Get("pinned").Threads() == 1 && again.Get("pinned").Setting() == 1);
        ThreadBudgets other(*pool);
        other.Load("machine: some other computer\ntest-consumer 3\n");
        CHECK(other.Get("test-consumer").Threads() == 4 && !other.Get("test-consumer").Decided());
    }

    // Settings: define/clamp/snap, saved by name, command-line overrides not saved, events, restart pending
    {
        EventBus bus;
        Settings st(&bus);
        std::vector<std::pair<std::string, double>> seen;
        bus.Subscribe<SettingChangedEvent>([&](const SettingChangedEvent& e) { seen.emplace_back(std::string(e.key), e.value); });
        st.Load("# comment\naudio.music = 40\nrender.renderer = gfx\ngame.unknown = 3\nbad line\n");
        st.Override("display.vsync", "off");
        CHECK(st.Define({.key = "audio.music", .label = "Music", .category = "Audio", .kind = SettingKind::Number, .defaultValue = 100, .min = 0, .max = 100, .step = 5, .unit = "%"}));
        CHECK(!st.Define({.key = "audio.music"}));
        st.Define({.key = "render.renderer", .category = "Graphics", .kind = SettingKind::Choice, .apply = SettingApply::Restart, .choices = {"OpenGL", "gfx", "Software"}});
        st.Define({.key = "display.vsync", .kind = SettingKind::Toggle, .apply = SettingApply::Restart, .defaultValue = 1});
        CHECK(st.Get("audio.music") == 40 && st.GetChoice("render.renderer") == "gfx" && !st.GetBool("display.vsync"));
        CHECK(st.IsOverridden("display.vsync") && st.Describe("audio.music") == "40 %" && st.Describe("display.vsync") == "Off");
        CHECK(st.Set("audio.music", 63) && st.Get("audio.music") == 65 && st.Set("audio.music", 500) && st.Get("audio.music") == 100);
        CHECK(!st.Set("nope", 1) && seen.size() == 2 && seen.back().first == "audio.music");
        CHECK(!st.RestartPending() && st.SetChoice("render.renderer", "software") && st.RestartPending());
        CHECK(st.InCategory("Audio").size() == 1 && st.All().size() == 3 && st.Dirty());
        const std::string saved = st.Save();
        CHECK(saved.find("render.renderer = Software") != std::string::npos && saved.find("audio.music") == std::string::npos); // 100 = default
        CHECK(saved.find("display.vsync") == std::string::npos && saved.find("game.unknown = 3") != std::string::npos && !st.Dirty());
        Settings again;
        again.Load(saved);
        again.Define({.key = "render.renderer", .kind = SettingKind::Choice, .choices = {"OpenGL", "gfx", "Software"}});
        CHECK(again.Get("render.renderer") == 2);
        again.Load("render.renderer = nonsense\n");
        CHECK(again.Get("render.renderer") == 2);
    }

    // Replay file round trip: chunks per frame, checks, end of recording, bad files
    {
        const std::string path = (std::filesystem::temp_directory_path() / "macro_replay_test.mrp").string();
        Replay rec;
        CHECK(rec.StartRecording(path, 1234, 120.0));
        for (int f = 0; f < 3; ++f) {
            CHECK(rec.BeginFrame());
            rec.WriteValue(ReplayTag("dt  "), 0.016 * (f + 1));
            rec.Check(ReplayTag("hash"), std::uint64_t(f * 7));
            rec.EndFrame();
        }
        rec.Stop();
        Replay play;
        std::uint64_t seed = 0;
        double hz = 0;
        CHECK(play.StartPlayback(path, seed, hz) && seed == 1234 && hz == 120.0);
        for (int f = 0; f < 3; ++f) {
            CHECK(play.BeginFrame());
            double dt = 0;
            CHECK(play.ReadValue(ReplayTag("dt  "), dt) && std::fabs(dt - 0.016 * (f + 1)) < 1e-12 && play.Read(ReplayTag("none")).empty());
            play.Check(ReplayTag("hash"), f == 1 ? 99u : std::uint64_t(f * 7)); // frame 2 differs
        }
        CHECK(!play.BeginFrame() && play.Desyncs() == 1 && play.FirstDesyncFrame() == 2);
        std::ofstream(path, std::ios::binary) << "not a replay";
        Replay bad;
        CHECK(!bad.StartPlayback(path, seed, hz) && !bad.Error().empty());
        play.Stop(), bad.Stop(); // close the file first: Windows can't remove an open file (core_tests died with exit 9 here)
        std::error_code removeError;
        std::filesystem::remove(path, removeError);
    }

    // Localisation (Fluent subset): messages, terms, attributes, plurals per language, NUMBER, fallback, errors
    {
        Localisation loc;
        const auto errorsEn = loc.Add("en", R"(# comment
-brand = Turbo Racers
menu-start = Start
    .tooltip = Race against { $count } opponents
welcome = Welcome to { -brand }, { $name }!
laps-left = { $count ->
    [0] Race over
    [one] Final lap!
   *[other] { $count } laps to go
}
multi =
    First line
    second line
speed = { NUMBER($kmh, maximumFractionDigits: 1) } km/h
braces = { "{" } literal { "é" }
nested = { welcome }
)");
        CHECK(errorsEn.empty());
        CHECK(loc.Format("menu-start") == "Start" && loc.Format("menu-start.tooltip", {{"count", 5}}) == "Race against 5 opponents");
        CHECK(loc.Format("welcome", {{"name", "Ann"}}) == "Welcome to Turbo Racers, Ann!");
        CHECK(loc.Format("laps-left", {{"count", 1}}) == "Final lap!" && loc.Format("laps-left", {{"count", 3}}) == "3 laps to go" &&
              loc.Format("laps-left", {{"count", 0}}) == "Race over");
        CHECK(loc.Format("multi") == "First line\nsecond line" && loc.Format("speed", {{"kmh", 123.456}}) == "123.5 km/h");
        CHECK(loc.Format("braces") == "{ literal \xc3\xa9" && loc.Format("nested", {{"name", "Bo"}}) == "Welcome to Turbo Racers, Bo!");
        CHECK(loc.Format("nope") == "nope" && loc.Missing().size() == 1 && !loc.Has("nope") && loc.Has("menu-start.tooltip"));
        CHECK(loc.Format("welcome") == "Welcome to Turbo Racers, {$name}!"); // a missing variable stays visible
        CHECK(loc.Add("ru", "laps = { $n ->\n    [one] {$n} круг\n    [few] {$n} круга\n   *[many] {$n} кругов\n}\nspeed = { NUMBER($v, maximumFractionDigits: 1) }\n").empty());
        loc.SetLanguage("ru-RU"); // falls back to "ru", then "en"
        CHECK(loc.Format("laps", {{"n", 21}}) == "21 круг" && loc.Format("laps", {{"n", 3}}) == "3 круга" && loc.Format("laps", {{"n", 11}}) == "11 кругов");
        CHECK(loc.Format("speed", {{"v", 2.25}}) == "2,3" || loc.Format("speed", {{"v", 2.25}}) == "2,2"); // decimal comma
        CHECK(loc.Format("menu-start") == "Start"); // from the default language
        CHECK(PluralCategory("pl", 22) == "few" && PluralCategory("pl", 25) == "many" && PluralCategory("fr", 0) == "one" &&
              PluralCategory("ja", 1) == "other" && PluralCategory("en", 1.5) == "other" && PluralCategory("ar", 2) == "two");
        const auto errors = loc.Add("de", "ok = gut\nbroken\nno-value =\nsel = { $x ->\n  [a] A\n}\nafter = danach\n");
        CHECK(errors.size() == 3);
        loc.SetLanguage("de");
        CHECK(loc.Format("ok") == "gut" && loc.Format("after") == "danach"); // entries around errors still load
        CHECK((loc.Languages() == std::vector<std::string>{"de", "en", "ru"}));
        VirtualFileSystem vfs;
        vfs.Mount("mem", std::make_unique<MemoryMount>());
        vfs.WriteText(Uri("mem://locale/en/a.ftl"), "hello = Hello\n");
        vfs.WriteText(Uri("mem://locale/nl/a.ftl"), "hello = Hallo\n");
        Localisation fromFiles;
        CHECK(fromFiles.LoadFolder(vfs, "mem://locale").empty());
        fromFiles.SetLanguage("nl");
        CHECK(fromFiles.Format("hello") == "Hallo" && fromFiles.Languages().size() == 2);
    }

    // Tweens, easing, curves
    {
        auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        for (int e = 0; e <= int(Ease::InOutBounce); ++e) { // every curve starts at 0 and ends at 1
            CHECK(near(Apply(Ease(e), 0.0f), 0.0f) && near(Apply(Ease(e), 1.0f), 1.0f));
        }
        CHECK(near(Apply(Ease::InOutCubic, 0.5f), 0.5f) && Apply(Ease::OutBack, 0.8f) > 1.0f && near(Apply(Ease::OutQuad, 0.5f), 0.75f));
        const Tween<float> t{10.0f, 20.0f, 2.0f, Ease::Linear, 1.0f};
        CHECK(near(t.At(0.5f), 10) && near(t.At(2.0f), 15) && near(t.At(9.0f), 20) && t.Done(3.0f) && !t.Done(2.9f));
        const Tween<float> pp{0, 1, 1, Ease::Linear, 0, Repeat::PingPong}, lp{0, 1, 1, Ease::Linear, 0, Repeat::Loop};
        CHECK(near(pp.At(1.25f), 0.75f) && near(lp.At(1.25f), 0.25f) && !pp.Done(100));
        const Tween<Vec2> v{{0, 0}, {10, 20}, 1};
        CHECK(near(v.At(0.5f).x, 5) && near(v.At(0.5f).y, 10));
        Curve<float> lin{{{0, 0}, {1, 10}, {3, 30}}, false};
        CHECK(near(lin.At(-1), 0) && near(lin.At(0.5f), 5) && near(lin.At(2), 20) && near(lin.At(5), 30) && near(lin.Duration(), 3));
        Curve<float> smooth{{0, 0}, {1, 1}, {2, 2}, {3, 3}};
        CHECK(near(smooth.At(1.5f), 1.5f) && near(smooth.At(1.0f), 1.0f)); // Catmull-Rom keeps straight lines straight
        Sequence<float> seq{0.0f};
        seq.To(10.0f, 1.0f).Hold(0.5f).Cue("hit").To(0.0f, 2.0f, Ease::InQuad);
        CHECK(near(seq.Duration(), 3.5f) && near(seq.At(0.5f), 5) && near(seq.At(1.2f), 10) && near(seq.At(2.5f), 7.5f) && near(seq.At(9), 0));
        CHECK(seq.CuesBetween(1.0f, 1.6f).size() == 1 && seq.CuesBetween(1.5f, 2.0f).empty() && seq.CuesBetween(0, 1.0f).empty());
        smooth.Add(0.5f, 7.0f);
        CHECK(near(smooth.At(0.5f), 7.0f));
    }

    // Formatter (std::format syntax, compile-time checked placeholder count)
    CHECK(Format("LAP {}/{}", 2, 3) == "LAP 2/3");
    CHECK(Format("{:6.3f}|", 1.23456) == " 1.235|");
    CHECK(Format("{:02}:{:06.3f}", 1, 5.5f) == "01:05.500");
    CHECK(Format("{:<6}|{:>4}|{:^5}|", "ab", 7, "x") == "ab    |   7|  x  |");
    CHECK(Format("{:+.2f} {} {}", 0.5, true, 'c') == "+0.50 true c");
    CHECK(Format("{} {} {}", std::string("s"), std::string_view("v"), -42ll) == "s v -42");
    CHECK(Format("{:x} {:b} {{}}", 255u, 5) == "ff 101 {}");
    CHECK(Format("{:3.0f} KM/H", 99.6f) == "100 KM/H");
    CHECK(Format("{}", static_cast<std::uint8_t>(7)) == "7");
    CHECK(Format("{:.0f}", 120.0f) == "120" && Format("{}", 120.0f) == "120");

    // Random determinism & range
    Random r(1234);
    for (int i = 0; i < 1000; ++i) { int v = r.Range(-3, 3); CHECK(v >= -3 && v <= 3); }

    // Canvas scaler: 21:9 window shows more width, reference canvas fully visible
    CanvasScaler s(kRef, {2560, 1080});
    CHECK(s.VisibleCanvas().min.x < 0.0f && s.VisibleCanvas().max.x > 1.0f);
    CHECK(s.ToPixels({0.5f, 0.5f}) == Vec2(1280, 540));

    std::printf(g_failures ? "%d core test(s) FAILED\n" : "all core tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
