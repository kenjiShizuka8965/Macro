// gltf_info: loads a .gltf / .glb with the engine's importer and prints what it found (a quick check that a model
// will import, and the numbers to budget for).
//   gltf_info model.glb [more.gltf ...]
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "macro/core/Utf8Path.hpp"
#include "macro/core/Gltf.hpp"

using namespace macro;

static std::optional<ByteBuffer> ReadFile(const std::string& path) {
    std::string s;
    if (!ReadFileUtf8(path, s)) { return std::nullopt; }
    ByteBuffer out(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) { out[i] = std::byte(s[i]); }
    return out;
}

int main(int argc, char** argv) {
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    if (argc < 2) {
        std::fprintf(stderr, "usage: gltf_info model.glb [more.gltf ...]\n");
        return 2;
    }
    int failures = 0;
    for (int a = 1; a < argc; ++a) {
        const std::string path = argv[a];
        const std::string folder = path.find_last_of("/\\") == std::string::npos ? "" : path.substr(0, path.find_last_of("/\\") + 1);
        auto bytes = ReadFile(path);
        if (!bytes) {
            std::printf("%s: cannot read\n", path.c_str());
            ++failures;
            continue;
        }
        gltf::Model model;
        std::string error;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = gltf::Load(*bytes, [&](std::string_view rel) { return ReadFile(folder + std::string(rel)); }, model, &error);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (!ok) {
            std::printf("%s: FAILED: %s\n", path.c_str(), error.c_str());
            ++failures;
            continue;
        }
        std::size_t vertices = 0, triangles = 0, primitives = 0, skinned = 0;
        for (const auto& m : model.meshes) {
            for (const auto& p : m.primitives) {
                vertices += p.positions.size(), triangles += p.indices.size() / 3, ++primitives;
                skinned += !p.joints.empty();
            }
        }
        std::size_t imageBytes = 0;
        for (const auto& i : model.images) { imageBytes += i.bytes.size(); }
        const Aabb b = gltf::SceneBounds(model);
        std::printf("%s: %.1f ms%s%s\n", path.c_str(), ms, model.generator.empty() ? "" : ", by ", model.generator.c_str());
        std::printf("  %zu meshes, %zu primitives (%zu skinned), %zu vertices, %zu triangles\n", model.meshes.size(), primitives, skinned, vertices, triangles);
        std::printf("  %zu nodes (%zu roots), %zu materials, %zu textures, %zu images (%.1f KB), %zu skins, %zu animations, %zu cameras\n",
                    model.nodes.size(), model.roots.size(), model.materials.size(), model.textures.size(), model.images.size(), imageBytes / 1024.0,
                    model.skins.size(), model.animations.size(), model.cameras.size());
        if (!b.Empty()) {
            std::printf("  bounds (%.3g, %.3g, %.3g) .. (%.3g, %.3g, %.3g)\n", b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z);
        }
        for (const auto& anim : model.animations) {
            std::printf("  animation '%s': %.2f s, %zu channels\n", anim.name.c_str(), anim.duration, anim.channels.size());
        }
        for (const auto& w : model.warnings) { std::printf("  warning: %s\n", w.c_str()); }
    }
    return failures ? 1 : 0;
}
