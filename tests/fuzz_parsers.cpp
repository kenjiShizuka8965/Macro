// Random + mutated inputs through the engine's own text parsers, with libc++ hardening (bounds checks).
#include <cstdio>
#include <random>
#include <string>
#include "macro/core/FileSystem.hpp"
#include "macro/core/Gltf.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Localisation.hpp"
#include "macro/core/audio/Hrtf.hpp"
#include "macro/core/Profiler.hpp"
#include "macro/core/ThreadBudget.hpp"
#include "macro/core/input/ActionMap.hpp"
#include "macro/core/anim/AnimGraphFile.hpp"
#include "macro/core/render/Splats.hpp"
#include "macro/runtime/CommandLine.hpp"
using namespace macro;
int main() {
    std::mt19937 rng(42);
    const std::string seeds[] = {"key:Space", "pad:0:button:South", "mouse:Left", "pad:1:axis:LeftX:+:0.25",
        "machine: x, 2 hardware threads, release build\nsoftware-render 2\n", "config://a/b.txt", "save://../x", "game://a//b",
        R"({"asset":{"version":"2.0"},"nodes":[{"children":[1],"mesh":0},{"translation":[1,2,3]}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":1,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteLength":12}],"buffers":[{"byteLength":12,"uri":"data:,AAAAAAAAAAAAAAAA"}]})",
        "frame = 16.7\npeak cpu = 3 # x\nasset .png = 4 MB\n",
        R"({"root":"m","rootMotion":"Hips","params":{"s":1,"b":true},"nodes":{"m":{"base":{"states":[{"name":"A","node":{"blend1d":"s","points":[[0,{"clip":"Idle"}],[1,"w"]]}},{"name":"B","node":"w"}],"transitions":[{"from":"any","to":"B","when":["s > 1","!b","trigger t"],"exitTime":0.5}]},"layers":[{"node":"w","mask":"Hips","additive":true,"reference":"Idle"}]},"w":{"blend2d":["x","y"],"points":[[0,0,{"clip":"Idle"}]]}}})",
        std::string("ply\nformat binary_little_endian 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nend_header\n\0\0\x80?\0\0\0@\0\0@@\xff", 147),
        "hello = Hi { $name }!\nsel = { $n ->\n [one] one { NUMBER($n) }\n *[other] { $n } { -brand }\n}\n-brand = X\n",
        std::string("MHRIR1\0\0\x80\xbb\0\0\x01\0\0\0\x02\0\0\0\0\0\0\0\0\0\0\0\0\0\x80?\0\0\0\0\0\0\x80?\0\0\0\0", 44),
        std::string("NGSP\3\0\0\0\1\0\0\0\1\x0c\0\0\0\x10\0\0\x20\0\0\x30\0\xff\x80\x80\x80\xa0\xa0\xa0\0\0\0\xc0\x80\x80\x80\x80\x80\x80\x80\x80\x80", 45)};
    const char alphabet[] = ":+-.0123456789abcxyzKeyPadAxis/ \n=_\xff\x80{}[],\"";
    auto pool = CreateJobSystem(0);
    gltf::Model animModel; // two bones and one clip for the animation graph parser
    animModel.nodes.resize(2), animModel.nodes[0].name = "Hips", animModel.nodes[0].children = {1}, animModel.nodes[1].name = "Spine";
    animModel.roots = {0};
    animModel.animations.emplace_back().name = "Idle";
    gltf::UpdateWorld(animModel);
    const anim::Skeleton animSkeleton = anim::Skeleton::FromModel(animModel);
    long iterations = 0;
    for (int round = 0; round < 300000; ++round) {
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
        gltf::Model model;
        (void)gltf::Load({reinterpret_cast<const std::byte*>(s.data()), s.size()}, {}, model);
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
        Uri u(s);
        (void)u.Scheme(); (void)u.Path();
        std::string args[4] = {"host", s, s, "--size"};
        const char* argv[4] = {args[0].c_str(), args[1].c_str(), args[2].c_str(), args[3].c_str()};
        EngineConfig c;
        (void)ParseCommandLine(1 + rng() % 4, argv, c);
        ++iterations;
    }
    std::printf("fuzz: %ld inputs, no crash\n", iterations);
}
