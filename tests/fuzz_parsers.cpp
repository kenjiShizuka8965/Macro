// Random + mutated inputs through the engine's own text parsers, with libc++ hardening (bounds checks).
#include <cstdio>
#include "TestArgs.hpp"
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include "macro/core/FileSystem.hpp"
#include "macro/core/Gltf.hpp"
#include "macro/core/MeshFormats.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Localisation.hpp"
#include "macro/core/audio/Hrtf.hpp"
#include "macro/core/Profiler.hpp"
#include "macro/core/ThreadBudget.hpp"
#include "macro/core/input/ActionMap.hpp"
#include "macro/core/anim/AnimGraphFile.hpp"
#include "macro/core/render/Splats.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/core/Dialogue.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/Ui.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/AvatarSync.hpp"
#include "macro/net/INetTransport.hpp"
#include "macro/net/Rollback.hpp"
#include "macro/net/Session.hpp"
#include "Ktx2.hpp"
#include "macro/core/Gguf.hpp"
#include "macro/wasm/Wasm.hpp"
#include "macro/core/Tilemap.hpp"
#include "macro/core/Sequencer.hpp"
#include "macro/core/Pack.hpp"
#include "macro/core/media/SpriteSheet.hpp"
#include "Mp4Demux.hpp"
#include "Tiff.hpp"
#include "../tests/data/tiff_samples.inc"
#include "../tests/data/ktx2_samples.inc"
#include "../tests/data/mp4_sample.inc"
using namespace macro;
int main(int argc, char** argv) {
    macro::testing::InitTestArgs(argc, argv);
    // (line-buffered even into a pipe, so a crash still shows the last test's lines in CI; the Windows CRT has no
    // line buffering: unbuffered there)
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
#endif
    // Short run (--short, given by `zig build test` / fuzz-short): a few seconds per family on the same fixed seeds, so
    // a crash in a parser shows up in every test run. Full depth stays `zig build fuzz`.
    const bool shortRun = macro::testing::TestArg("short") != nullptr;
    const int textRounds = shortRun ? 3000 : 300000;
    const int binaryRounds = shortRun ? 600 : 60000;
    const int netSessions = shortRun ? 1 : 40;
    const int netRounds = shortRun ? 200 : 2500;
    std::mt19937 rng(42);
    const std::string seeds[] = {
        R"({"name":"intro","length":3,"tracks":[{"kind":"vec3","target":"door","property":"position","keys":[{"t":0,"v":[0,0,0],"interp":"smooth"},{"t":1,"v":[0,2,0]},{"t":2.5,"v":[1,2,0],"interp":"step"}]},{"kind":"rotation","target":"door","property":"rotation","keys":[{"t":0,"v":[0,0,0,1]},{"t":2,"v":[0,0.7,0,0.7]}]},{"kind":"event","target":"audio","keys":[{"t":0.5,"name":"creak"}]},{"kind":"text","target":"subtitles","keys":[{"t":0.2,"duration":1,"text":"Hello"}]},{"kind":"float","target":"camera","property":"fov","keys":[{"t":0,"v":1},{"t":3,"v":0.6,"interp":"easeInOut"}]}]})",
        R"({"orientation":"orthogonal","width":2,"height":2,"layers":[{"type":"tilelayer","width":2,"height":2,"data":[1,2,0,2147483651]},{"type":"group","layers":[{"type":"tilelayer","width":2,"height":2,"data":"AQAAAAAAAAACAACAAwAAAA=="}]},{"type":"tilelayer","chunks":[{"x":-16,"y":0,"width":2,"height":1,"data":[1,0]}]}],"tilesets":[{"firstgid":1,"columns":4,"imagewidth":64,"imageheight":32,"tiles":[{"id":0,"properties":[{"name":"solid","value":true}]},{"id":2,"animation":[{"tileid":2,"duration":100}]}]}],"properties":[{"name":"macroOffsetX","value":-3}]})",
        R"({"frames":{"a":{"frame":{"x":0,"y":0,"w":16,"h":16},"spriteSourceSize":{"x":1,"y":2,"w":8,"h":8},"sourceSize":{"w":16,"h":16},"duration":100},"b":{"frame":{"x":16,"y":0,"w":16,"h":16}}},"meta":{"size":{"w":64,"h":16},"frameTags":[{"name":"t","from":0,"to":5,"direction":"pingpong"}]}})",
        "key:Space", "pad:0:button:South", "mouse:Left", "pad:1:axis:LeftX:+:0.25",
        "machine: x, 2 hardware threads, release build\nsoftware-render 2\n", "config://a/b.txt", "save://../x", "game://a//b",
        R"({"asset":{"version":"2.0"},"nodes":[{"children":[1],"mesh":0},{"translation":[1,2,3]}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":1,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteLength":12}],"buffers":[{"byteLength":12,"uri":"data:,AAAAAAAAAAAAAAAA"}]})",
        "frame = 16.7\npeak cpu = 3 # x\nasset .png = 4 MB\n",
        R"({"root":"m","rootMotion":"Hips","params":{"s":1,"b":true},"nodes":{"m":{"base":{"states":[{"name":"A","node":{"blend1d":"s","points":[[0,{"clip":"Idle"}],[1,"w"]]}},{"name":"B","node":"w"}],"transitions":[{"from":"any","to":"B","when":["s > 1","!b","trigger t"],"exitTime":0.5}]},"layers":[{"node":"w","mask":"Hips","additive":true,"reference":"Idle"}]},"w":{"blend2d":["x","y"],"points":[[0,0,{"clip":"Idle"}]]}}})",
        std::string("ply\nformat binary_little_endian 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nend_header\n\0\0\x80?\0\0\0@\0\0@@\xff", 147),
        "hello = Hi { $name }!\nsel = { $n ->\n [one] one { NUMBER($n) }\n *[other] { $n } { -brand }\n}\n-brand = X\n",
        std::string("MHRIR1\0\0\x80\xbb\0\0\x01\0\0\0\x02\0\0\0\0\0\0\0\0\0\0\0\0\0\x80?\0\0\0\0\0\0\x80?\0\0\0\0", 44),
        std::string("NGSP\3\0\0\0\1\0\0\0\1\x0c\0\0\0\x10\0\0\x20\0\0\x30\0\xff\x80\x80\x80\xa0\xa0\xa0\0\0\0\xc0\x80\x80\x80\x80\x80\x80\x80\x80\x80", 45),
        "title: Start\n---\nAda: Hi {$name}! #tag\n<<set $x to 1 + 2 * (3 % 2)>>\n-> Yes <<if $x > 1>>\n    <<jump End>>\n-> No\n    Bo: {visited(\"End\")}\n<<if not $x or $y == \"s\">>\nZ\n<<elseif $x>>\nW\n<<else>>\n<<wait 1>>\n<<endif>>\n===\ntitle: End\n---\n<<stop>>\n===\n",
        "<style>@media (min-width: 10px) { .a { color: red } } @keyframes k { from { opacity: 0 } 50% { opacity: .5 } to { opacity: 1 } }"
        ".a:hover > b, #c .d { display: grid; grid-template-columns: repeat(3, 1fr) minmax(10px, 2fr); grid-column: 1 / -1; box-shadow: 0 1px 2px rgba(0,0,0,.5), 1px 1px red;"
        " background: linear-gradient(45deg, red 10%, blue) , url(x.png) no-repeat #fff; transition: opacity 1s ease-in, transform 2s; animation: k 1s steps(3) infinite alternate;"
        " filter: sepia(1) hue-rotate(30deg); transform: scale(1.1) translate(2px, 3px); font: italic bold 12px/1.5 \"A B\", serif; border-radius: 1px 2px / 3px; }</style>"
        "<div class=\"a\" style=\"white-space: pre-wrap; text-overflow: ellipsis; overflow: hidden; letter-spacing: 1px\"><b>x</b><ul><li>a</li></ul><input value=\"v\"><img src=\"y\"></div>",
        "<!DOCTYPE html><style>@layer a, b; @layer b { p { margin: 1em 0 !important } } div { margin: -5px 0 } .x { display: inline-block; vertical-align: middle; width: 3em }"
        " span { padding: 2px; border: 1px solid; vertical-align: super } pre { white-space: pre } h1 { font-size: revert; color: inherit; margin: unset }</style>"
        "<body><p>a <b>b <i>c</i></b> d<br>e<span class=\"x\">f</span> g</p><div></div><div><div><p>q</p></div></div><pre>  x\n  y</pre>"
        "<ul><li>z<textarea>\nt</textarea></li></ul><div style=\"display: flex\"> a <span>b</span> </div>"
        "<table style=\"border-spacing: 3px 1px\"><caption>c</caption><tr><td colspan=3>a<td>b<tr><th>x</th><td style=\"vertical-align: bottom; height: 9px\">y</table>"
        "<p style=\"text-align: justify; width: 3em; overflow-wrap: anywhere\">aaaaaaa bb <img style=\"float: right; width: 5px\"> cc</p></body>",
        "v 0 0 0\nv 1 0 0 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvn 0 0 1\nusemtl m\nf 1/1/1 2/2/1 3/-1/-1 -1\nf 1//1 2//1 3\n",
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0 255 0 0\n1 0 0 0 255 0\n0 1 0 0 0 255\n3 0 1 2\n",
        "#usda 1.0\n(\n upAxis = \"Z\"\n)\ndef Xform \"W\" { float3 xformOp:rotateXYZ = (0, 0, 90)\n uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
        " def Mesh \"M\" { int[] faceVertexCounts = [3]\n int[] faceVertexIndices = [0, 1, 2]\n point3f[] points = [(0,0,0), (1,0,0), (0,1,0)]\n"
        " texCoord2f[] primvars:st = [(0,0)] ( interpolation = \"faceVarying\" )\n int[] primvars:st:indices = [0, 0, 0]\n rel material:binding = </W/L>\n }\n"
        " def Material \"L\" { token outputs:surface.connect = </W/L/S.outputs:surface>\n def Shader \"S\" { uniform token info:id = \"UsdPreviewSurface\"\n"
        " float inputs:roughness.timeSamples = { 0: 0.5, 1: 0.2 }\n } } }\n",
        "solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid t\n"};
    const char alphabet[] = ":+-.0123456789abcxyzKeyPadAxis/ \n=_\xff\x80{}[],\"";
    auto pool = CreateJobSystem(0);
    gltf::Model animModel; // two bones and one clip for the animation graph parser
    animModel.nodes.resize(2), animModel.nodes[0].name = "Hips", animModel.nodes[0].children = {1}, animModel.nodes[1].name = "Spine";
    animModel.roots = {0};
    animModel.animations.emplace_back().name = "Idle";
    gltf::UpdateWorld(animModel);
    const anim::Skeleton animSkeleton = anim::Skeleton::FromModel(animModel);
    long iterations = 0;
    for (int round = 0; round < textRounds; ++round) {
        std::string s = seeds[rng() % std::size(seeds)];
        const int edits = 1 + rng() % 6;
        for (int e = 0; e < edits; ++e) {
            const int kind = rng() % 4;
            const std::size_t pos = s.empty() ? 0 : rng() % (s.size() + 1);
            if (kind == 0 && !s.empty() && pos < s.size()) { s.erase(pos, 1 + rng() % 3); }
            else if (kind == 1) { s.insert(pos, 1, alphabet[rng() % (sizeof(alphabet) - 1)]); }
            else if (kind == 2 && pos < s.size()) { s[pos] = static_cast<char>(rng()); }
            else { s = s.substr(0, pos); }
        }
        if (auto b = BindingFromText(s)) { (void)BindingToText(*b); (void)DescribeBinding(*b); }
        ThreadBudgets budgets(*pool);
        budgets.Load(s);
        (void)budgets.Get("software-render");
        (void)budgets.Save();
        (void)Json::Parse(s).Dump();
        if (auto tm = tiles::LoadTiledJson(s)) { (void)tiles::SaveTiledJson(tm->map, tm->tileSet, tm->image, tm->layerNames); }
        { // packs and LZ4 from arbitrary bytes (a valid pack is a seed in the binary family below)
            const std::vector<std::uint8_t> raw(s.begin(), s.end());
            if (auto pk = PackMount::Open(raw)) { for (const auto& f : pk->List("")) { (void)pk->Read(f); } }
            (void)lz4::Decompress(raw, std::size_t(rng() % 4096));
        }
        if (auto sq = seq::ParseSequenceJson(s)) { seq::SequencePlayer pl(&*sq); seq::Sink sink; pl.loop = true, pl.Play(); pl.Update(0.7f, sink), pl.Update(5.0f, sink); (void)seq::SaveSequenceJson(*sq); }
        if (auto sheet = sprites::ParseSheetJson(s)) { for (const auto& c : sheet->clips) { (void)c.FrameAt(0.37, true); (void)c.FrameAt(9.0, false); } }
        gltf::Model model;
        (void)gltf::Load({reinterpret_cast<const std::byte*>(s.data()), s.size()}, {}, model);
        for (const char* name : {"a.obj", "a.ply", "a.stl", "a.usda", "a.usdz", "a.fbx"}) { gltf::Model m; (void)meshfmt::Load({reinterpret_cast<const std::byte*>(s.data()), s.size()}, name, {}, m); }
        (void)ParseBudgets(s);
        const std::span<const std::byte> bytes{reinterpret_cast<const std::byte*>(s.data()), s.size()};
        for (const char* format : {"ply", "splat", "spz"}) { (void)LoadGaussianCloud(bytes, format); }
        { dsp::HrirSet h; (void)h.Parse(bytes); }
        { Localisation loc; (void)loc.Add("en", s); (void)loc.Format("a"); }
        if (auto g = anim::LoadAnimGraph(s, animModel, animSkeleton)) {
            anim::Animator a = g->MakeAnimator(animSkeleton);
            a.params.SetTrigger("t");
            a.Update(0.3f), a.Update(0.3f);
        }
        { DialogueRunner d; if (d.Load(s) && d.Start("Start")) { for (int i = 0; i < 20; ++i) { const auto e = d.Next(); if (e.kind == DialogueEvent::Kind::Options) { d.Choose(0); } if (e.kind == DialogueEvent::Kind::End) { break; } } } }
        if (round % 4 == 0) { ui::Document doc; (void)ui::LoadHtml(doc, s); doc.SetTime(0.5); doc.Layout({640, 480}); doc.SetTime(1.5); doc.Layout({640, 480}); }
        Uri u(s);
        (void)u.Scheme(); (void)u.Path();
        std::string args[4] = {"host", s, s, "--size"};
        const char* argv[4] = {args[0].c_str(), args[1].c_str(), args[2].c_str(), args[3].c_str()};
        EngineConfig c;
        (void)ParseCommandLine(1 + rng() % 4, argv, c);
        ++iterations;
    }
    // ---- binary formats and network messages: byte-level mutations of real files / messages
    using Bytes = std::vector<std::byte>;
    auto bytesOf = [](const unsigned char* p, std::size_t n) { return Bytes(reinterpret_cast<const std::byte*>(p), reinterpret_cast<const std::byte*>(p) + n); };
    const Bytes files[] = {bytesOf(kTiff_a_tiff, sizeof kTiff_a_tiff), bytesOf(kTiff_b_tiff, sizeof kTiff_b_tiff), bytesOf(kTiff_c_tiff, sizeof kTiff_c_tiff),
                           bytesOf(kKtx2Etc1s, sizeof kKtx2Etc1s), bytesOf(kKtx2Uastc, sizeof kKtx2Uastc), bytesOf(kMp4Sample, sizeof kMp4Sample)};
    auto mutate = [&](Bytes b) {
        const int edits = 1 + rng() % 8;
        static const unsigned char interesting[] = {0, 1, 0x7f, 0x80, 0xff, 0xfe, 0x10, 0x40};
        for (int e = 0; e < edits; ++e) {
            const std::size_t pos = b.empty() ? 0 : rng() % b.size();
            switch (rng() % 6) {
                case 0: if (!b.empty()) { b[pos] = std::byte(rng()); } break;
                case 1: if (!b.empty()) { b[pos] = std::byte(interesting[rng() % sizeof interesting]); } break;
                case 2: if (!b.empty()) { b[pos] ^= std::byte(1u << (rng() % 8)); } break;
                case 3: b.insert(b.begin() + std::ptrdiff_t(pos), std::byte(rng())); break;
                case 4: if (!b.empty()) { b.erase(b.begin() + std::ptrdiff_t(pos)); } break;
                default: b.resize(pos); break;
            }
        }
        return b;
    };
    long binary = 0;
    { // packs: mutations of a real pack (index, sizes, LZ4 streams) must be refused or read safely
        PackWriter pw;
        std::string body;
        for (int i = 0; i < 300; ++i) { body += "entry " + std::to_string(i % 17) + " "; }
        pw.Add("a/b.txt", body), pw.Add("c.bin", std::string_view("\x01\x02\x03 raw")), pw.Add("a/z.json", std::string_view("{}"));
        const std::vector<std::uint8_t> packBytes = pw.Finish();
        const Bytes pack(reinterpret_cast<const std::byte*>(packBytes.data()), reinterpret_cast<const std::byte*>(packBytes.data()) + packBytes.size());
        for (int round = 0; round < binaryRounds / 4; ++round) {
            const Bytes b = mutate(pack);
            if (auto pk = PackMount::Open(std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(b.data()), reinterpret_cast<const std::uint8_t*>(b.data()) + b.size()))) {
                for (const auto& f : pk->List("")) { (void)pk->Read(f); }
            }
            ++binary;
        }
    }
    { // GGUF: mutations of a small model file (core/Gguf.cpp must reject, never read past the end)
        std::vector<std::uint8_t> q8(34 * 2, 5);
        const GgufWriteTensor t[] = {{"w", {32, 2}, GgmlType::Q8_0, q8}};
        const std::vector<std::uint8_t> model = WriteGguf({{"general.architecture", std::string("llama")}, {"a", GgufArray{std::uint64_t(1), std::uint64_t(2)}}}, t);
        const Bytes gguf(reinterpret_cast<const std::byte*>(model.data()), reinterpret_cast<const std::byte*>(model.data()) + model.size());
        for (int round = 0; round < binaryRounds / 4; ++round) {
            const Bytes b = mutate(gguf);
            GgufFile f;
            std::string err;
            (void)ParseGguf(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(b.data()), b.size()), f, &err);
            ++binary;
        }
    }
    for (int round = 0; round < binaryRounds; ++round) {
        const std::size_t which = rng() % std::size(files);
        const Bytes b = mutate(files[which]);
        std::string err;
        if (which < 3) { (void)DecodeTiff(b, &err); }
        else if (which < 5) { if (round % 8 == 0) { (void)DecodeKtx2(b, &err); } else if (round % 8 == 4) { (void)DecodeKtx2Bc7(b, &err); } } // (transcoding is slower)
        else { Mp4Track track; (void)DemuxMp4(b, track, err); }
        ++binary;
    }
    { // binary 3D formats: USD crates and binary FBX, mutated
        std::vector<std::pair<Bytes, const char*>> scenes;
        for (const char* path : {"tests/data/meshes/scene.usdc", "tests/data/meshes/torus.usdc", "tests/data/fbx/blender_293_half_skinned_7400_binary.fbx"}) {
            std::string raw;
            if (ReadFileUtf8(path, raw)) { Bytes b(raw.size()); std::memcpy(b.data(), raw.data(), raw.size()); scenes.emplace_back(std::move(b), path); }
        }
        for (int round = 0; !scenes.empty() && round < binaryRounds / 2; ++round) {
            const auto& [seed, name] = scenes[std::size_t(rng()) % scenes.size()];
            const Bytes b = mutate(seed);
            gltf::Model m;
            (void)meshfmt::Load({reinterpret_cast<const std::byte*>(b.data()), b.size()}, name, {}, m);
            ++binary;
        }
    }
    { // avatar sync: OSC packets (messages + nested bundles) and snapshots with a parameter block
        net::OscMessage m{"/avatar/parameters/Smile", {0.5f, std::int32_t(3), std::string("x"), true}};
        const std::vector<std::byte> osc = net::EncodeOsc(m);
        Bytes oscSeed(osc.size());
        std::memcpy(oscSeed.data(), osc.data(), osc.size());
        net::AvatarParameters params;
        params.Add("a", net::AvatarParam::Type::Float), params.Add("b", net::AvatarParam::Type::Int), params.Add("c", net::AvatarParam::Type::Bool);
        net::AvatarSnapshot snap;
        for (auto& t : snap.targets) { t.tracked = true; }
        snap.hasParameters = true;
        net::BitWriter w;
        net::WriteSnapshot(w, snap, &params, {});
        Bytes snapSeed(w.Bytes().size());
        std::memcpy(snapSeed.data(), w.Bytes().data(), snapSeed.size());
        for (int round = 0; round < binaryRounds; ++round) {
            const Bytes b = mutate(round & 1 ? oscSeed : snapSeed);
            const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(b.data()), b.size());
            if (round & 1) { std::vector<net::OscMessage> out; (void)net::DecodeOsc(bytes, out); }
            else { net::BitReader r(bytes); net::AvatarSnapshot s; (void)net::ReadSnapshot(r, s, &params, {}); }
            ++binary;
        }
    }
    // network: a raw client sends mutated messages to a rollback host and a client-server host
    struct NoGame final : net::IRollbackGame {
        std::uint64_t x = 0;
        void SaveState(std::vector<std::byte>& out) override { out.resize(8), std::memcpy(out.data(), &x, 8); }
        void LoadState(std::span<const std::byte> st) override { if (st.size() == 8) { std::memcpy(&x, st.data(), 8); } }
        void Advance(std::uint32_t, std::span<const std::byte> in) override { for (std::byte v : in) { x = x * 31 + std::uint64_t(v); } }
    } game;
    net::LoopbackNetwork network;
    net::LoopbackTransport hostT(network), rawT(network), csHostT(network), rawT2(network);
    auto hello = [](std::uint32_t protocol, bool rollback) {
        Bytes h{std::byte{1}};
        for (int i = 0; i < 4; ++i) { h.push_back(std::byte(protocol >> (8 * i))); }
        if (rollback) { h.push_back(std::byte{2}); }
        h.push_back(std::byte{1}), h.push_back(std::byte{'f'});
        return h;
    };
    Bytes inputs{std::byte{6}, std::byte{1}, std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{2}, std::byte{1}, std::byte{0}, std::byte{0xff}, std::byte{3}};
    inputs.resize(inputs.size() + 8 * 4 + 4 + 8, std::byte{2});
    const Bytes netSeeds[] = {hello(0x4d520001, true), inputs, hello(0x4d4e0001, false), Bytes{std::byte{5}}, Bytes{std::byte{3}, std::byte{2}, std::byte{0}, std::byte{1}, std::byte{'a'}}};
    long messages = 0;
    for (int session = 0; session < netSessions; ++session) {
        net::RollbackSession host(hostT, game, 2);
        net::NetSession csHost(csHostT);
        net::SessionDesc desc;
        desc.topology = net::Topology::PeerToPeer, desc.port = std::uint16_t(9000 + session);
        net::SessionDesc csDesc;
        csDesc.port = std::uint16_t(9500 + session);
        if (!host.Host(desc) || !csHost.Host(csDesc)) { continue; }
        const net::PeerId toHost = rawT.Connect("127.0.0.1:" + std::to_string(desc.port), {});
        const net::PeerId toCs = rawT2.Connect("127.0.0.1:" + std::to_string(csDesc.port), {});
        std::vector<net::NetEvent> sink;
        for (int i = 0; i < 4; ++i) { network.Advance(1), host.Poll(), csHost.Poll(), rawT.Poll(sink), rawT2.Poll(sink); }
        rawT.Send(toHost, 0, hello(0x4d520001, true)), rawT2.Send(toCs, 0, hello(0x4d4e0001, false));
        for (int i = 0; i < 4; ++i) { network.Advance(1), host.Poll(), csHost.Poll(), rawT.Poll(sink), rawT2.Poll(sink); }
        host.Start();
        for (int m = 0; m < netRounds; ++m) {
            const Bytes msg = mutate(netSeeds[rng() % std::size(netSeeds)]);
            const auto channel = std::uint8_t(rng() % 2);
            rawT.Send(toHost, channel, msg), rawT2.Send(toCs, channel, msg);
            network.Advance(1);
            host.Poll(), csHost.Poll();
            const std::byte in[2] = {std::byte(rng()), std::byte(rng())};
            host.SetLocalInput(in);
            (void)host.Tick();
            sink.clear(), rawT.Poll(sink), rawT2.Poll(sink);
            ++messages;
        }
        rawT.Disconnect(toHost), rawT2.Disconnect(toCs);
        for (int i = 0; i < 4; ++i) { network.Advance(1), host.Poll(), csHost.Poll(), rawT.Poll(sink), rawT2.Poll(sink); }
    }
#if !defined(__wasm__)
    { // our UDP transport: hostile datagrams at the handshake, and hostile frames from an authenticated peer
        net::SimulatedNetwork sim(3);
        net::PeerTransport server(sim.CreateSocket()), framed(sim.CreateSocket());
        net::TransportDesc tdesc;
        tdesc.channels = {{net::Delivery::Reliable}, {net::Delivery::UnreliableSequenced}, {net::Delivery::Unreliable}};
        tdesc.maxMessageBytes = 1u << 20;
        server.Listen(27100, tdesc), framed.Listen(27101, tdesc);
        auto attacker = sim.CreateSocket();
        attacker->Bind(0);
        Bytes hello{std::byte{1}, std::byte{'M'}, std::byte{'C'}, std::byte{'R'}, std::byte{'1'}, std::byte{1}};
        hello.resize(1200, std::byte{7});
        Bytes data{std::byte{0x10}};
        data.resize(80, std::byte{3});
        Bytes frames{std::byte{2}, std::byte{0}, std::byte{5}, std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{4}, std::byte{0},
                     std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{9}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{'a'}, std::byte{'b'},
                     std::byte{'c'}, std::byte{'d'}, std::byte{1}};
        frames.resize(frames.size() + 18, std::byte{0});
        frames.push_back(std::byte{3}), frames.push_back(std::byte{4}), frames.push_back(std::byte{2}), frames.push_back(std::byte{'x'}), frames.push_back(std::byte{'y'});
        std::vector<net::NetEvent> sink;
        const Bytes seeds[] = {hello, data, Bytes{std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}}, Bytes{std::byte{3}}};
        for (int m = 0; m < netRounds * 4; ++m) {
            const Bytes msg = mutate(seeds[rng() % std::size(seeds)]);
            attacker->SendTo(net::NetAddress::Loopback(27100), msg);
            framed.FuzzFrames(mutate(frames));
            sim.Advance(1);
            sink.clear(), server.Poll(sink), framed.Poll(sink);
            ++messages;
        }
    }
#endif
    // WebAssembly: mutated spec modules through decode -> validate -> instantiate -> call every export with random
    // arguments, interpreter and JIT, under a fuel limit (a sandbox escape or memory error shows as a crash / UBSan trap)
    long wasmCalls = 0, wasmDecoded = 0;
    {
        std::vector<std::string> mods;
        if (std::FILE* f = std::fopen("tests/data/wasm_spec_2.0.pack", "rb")) {
            std::string data;
            char buf[65536];
            for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) { data.append(buf, n); }
            std::fclose(f);
            for (std::size_t p = 0; p < data.size();) { // ("name size\n" + bytes)
                const std::size_t nl = data.find('\n', p);
                if (nl == std::string::npos) { break; }
                const std::string head = data.substr(p, nl - p);
                const std::size_t sp = head.rfind(' ');
                const std::size_t size = std::strtoull(head.c_str() + sp + 1, nullptr, 10);
                if (sp != std::string::npos && sp > 5 && head.compare(sp - 5, 5, ".wasm") == 0) { mods.push_back(data.substr(nl + 1, size)); }
                p = nl + 1 + size;
            }
        }
        const int wasmRounds = mods.empty() ? 0 : shortRun ? 4000 : 400000;
        for (int r = 0; r < wasmRounds; ++r) {
            std::string m = mods[rng() % mods.size()];
            for (int k = 0, edits = 1 + int(rng() % 4); k < edits && m.size() > 8; ++k) {
                const std::size_t at = 8 + rng() % (m.size() - 8);
                switch (rng() % 4) {
                    case 0: m[at] = char(rng()); break;
                    case 1: m[at] = char(m[at] ^ (1 << (rng() % 8))); break;
                    case 2: m.insert(m.begin() + std::ptrdiff_t(at), char(rng())); break;
                    default: m.erase(m.begin() + std::ptrdiff_t(at)); break;
                }
            }
            wasm::CompileOptions o;
            o.fuel = true, o.jit = (r & 1) != 0, o.canonicalNaN = (r & 2) != 0;
            if (const char* save = macro::testing::TestArg("save-wasm")) { // (the input being tried, to reproduce a crash: name.wasm + its options)
                if (std::FILE* f = std::fopen(save, "wb")) { std::fwrite(m.data(), 1, m.size(), f), std::fprintf(f, "%c%c", char(o.jit), char(o.canonicalNaN)), std::fclose(f); }
            }
            const bool trace = macro::testing::TestArg("save-wasm") != nullptr;
            if (trace) { std::fprintf(stderr, "wasm round %d: decode\n", r); }
            auto mod = wasm::Decode(std::span(reinterpret_cast<const std::uint8_t*>(m.data()), m.size()), o);
            if (!mod) { continue; }
            ++wasmDecoded;
            wasm::Imports imports;
            wasm::Limits limits;
            limits.maxMemoryPages = 64;
            auto inst = wasm::Instance::Instantiate(mod, imports, limits);
            if (!inst) { continue; }
            for (const auto& e : wasm::Info(*mod).exports) {
                if (e.kind != wasm::ExternKind::Func) { continue; }
                std::vector<wasm::Value> args;
                bool plain = true;
                for (wasm::ValType v : wasm::FunctionType(*mod, e.index).params) {
                    if (v == wasm::ValType::FuncRef || v == wasm::ValType::ExternRef) { plain = false; break; }
                    args.push_back({v, std::uint64_t(rng()) | (std::uint64_t(rng()) << 32)});
                }
                if (!plain) { continue; }
                inst->SetFuel(200000);
                if (trace) { std::fprintf(stderr, "  call %s\n", e.name.c_str()); }
                (void)inst->Call(e.name, args, nullptr);
                ++wasmCalls;
            }
        }
    }
    std::printf("fuzz%s: %ld text inputs, %ld binary files, %ld network messages, %ld wasm modules (%ld calls), no crash\n", shortRun ? " (short)" : "",
                iterations, binary, messages, wasmDecoded, wasmCalls);
}
