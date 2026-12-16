// Model3D posing and drawing (the GPU upload is the models module's job).
#include "macro/core/render/Model3D.hpp"

#include <algorithm>
#include <cmath>

namespace macro {

namespace {

void DrawNodes(const Model3D& model, IRenderer3D& renderer, const Mat4& world, const Material3D* overrideMaterial) {
    static thread_local std::vector<Mat4> joints;
    static thread_local std::vector<Mat4> instanced; // EXT_mesh_gpu_instancing worlds
    for (std::size_t i = 0; i < model.data.nodes.size(); ++i) {
        const gltf::Node& node = model.data.nodes[i];
        if (node.light >= 0 && std::size_t(node.light) < model.data.lights.size() && !overrideMaterial) { // KHR_lights_punctual
            const gltf::Light& gl = model.data.lights[std::size_t(node.light)];
            const Mat4 w = world * node.world;
            Light3D l;
            l.type = gl.type == gltf::Light::Type::Directional ? Light3D::Type::Directional : gl.type == gltf::Light::Type::Spot ? Light3D::Type::Spot : Light3D::Type::Point;
            l.position = w.TransformPoint({0, 0, 0});
            l.direction = w.TransformDirection({0, 0, -1}).Normalized();
            auto srgb = [](float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }; // Color is sRGB
            l.color = Color{srgb(std::min(gl.color.x, 1.0f)), srgb(std::min(gl.color.y, 1.0f)), srgb(std::min(gl.color.z, 1.0f)), 1.0f};
            l.intensity = gl.intensity;
            l.range = gl.range > 0.0f ? gl.range : 1e4f;
            l.innerCone = gl.innerCone, l.outerCone = gl.outerCone;
            renderer.AddLight(l);
        }
        if (node.mesh < 0 || std::size_t(node.mesh) >= model.meshes.size()) { continue; }
        const Mat4 nodeWorld = world * node.world;
        joints.clear();
        if (node.skin >= 0) { gltf::SkinMatrices(model.data, node.skin, node.world, joints); }
        const auto& prims = model.meshes[std::size_t(node.mesh)];
        if (std::size_t(node.mesh) < model.morphs.size()) { // blendshapes: re-blend and upload when the weights changed
            const auto& morphs = model.morphs[std::size_t(node.mesh)];
            for (std::size_t k = 0; k < morphs.size() && k < prims.size(); ++k) {
                const Model3D::MorphMesh& m = morphs[k];
                if (m.targets.empty() || m.applied == node.weights) { continue; }
                m.scratch.resize(m.base.size());
                BlendMorphs(m.base, m.targets, node.weights, m.scratch);
                renderer.UpdateMeshVertices(prims[k], m.scratch);
                m.applied = node.weights;
            }
        }
        for (std::size_t k = 0; k < prims.size(); ++k) {
            const int mat = model.materialOf[std::size_t(node.mesh)][k];
            static const Material3D kDefault{};
            const Material3D& material = overrideMaterial ? *overrideMaterial : mat >= 0 ? model.materials[std::size_t(mat)] : kDefault;
            if (!node.instances.empty()) { // EXT_mesh_gpu_instancing (not skinned: the extension forbids skins)
                instanced.resize(node.instances.size());
                for (std::size_t i = 0; i < node.instances.size(); ++i) { instanced[i] = nodeWorld * node.instances[i]; }
                renderer.DrawInstanced(prims[k], material, instanced);
                continue;
            }
            const std::vector<int>* palette = std::size_t(node.mesh) < model.jointPalettes.size() && k < model.jointPalettes[std::size_t(node.mesh)].size()
                                                  ? &model.jointPalettes[std::size_t(node.mesh)][k] : nullptr;
            if (palette && !palette->empty() && !joints.empty()) { // this primitive's joints only (any skin size)
                std::vector<Mat4> used; // (no thread_local: wasm)
                used.reserve(palette->size());
                for (int j : *palette) { used.push_back(std::size_t(j) < joints.size() ? joints[std::size_t(j)] : Mat4::Identity()); }
                renderer.Draw(prims[k], material, nodeWorld, used);
                continue;
            }
            renderer.Draw(prims[k], material, nodeWorld, joints);
        }
    }
}

} // namespace

void Model3D::SetVariant(int index) {
    for (std::size_t m = 0; m < materialOf.size() && m < data.meshes.size(); ++m) {
        for (std::size_t k = 0; k < materialOf[m].size() && k < data.meshes[m].primitives.size(); ++k) {
            const gltf::Primitive& p = data.meshes[m].primitives[k];
            int mat = p.material;
            for (const auto& [variant, material] : p.variants) {
                if (variant == index) { mat = material; }
            }
            materialOf[m][k] = mat >= 0 && std::size_t(mat) < materials.size() ? mat : -1;
        }
    }
}

void Model3D::Animate(int index, float time, bool loop) {
    if (index < 0 || std::size_t(index) >= data.animations.size()) { return; }
    const gltf::Animation& anim = data.animations[std::size_t(index)];
    gltf::Animate(data, anim, time, loop);
    gltf::UpdateWorld(data);
    for (const gltf::AnimationChannel& c : anim.channels) { // KHR_animation_pointer: material values into the Material3Ds
        if (c.index < 0 || c.path < gltf::AnimationChannel::Path::BaseColor || c.path > gltf::AnimationChannel::Path::EmissiveStrength) { continue; }
        if (std::size_t(c.index) >= materials.size() || std::size_t(c.index) >= data.materials.size()) { continue; }
        const gltf::Material& gm = data.materials[std::size_t(c.index)];
        Material3D& m = materials[std::size_t(c.index)];
        m.baseColor = {std::pow(gm.baseColor.x, 1.0f / 2.2f), std::pow(gm.baseColor.y, 1.0f / 2.2f), std::pow(gm.baseColor.z, 1.0f / 2.2f), gm.baseColor.w}; // (as ModelsModule)
        m.metallic = gm.metallic, m.roughness = gm.roughness, m.emissive = gm.emissive, m.alphaCutoff = gm.alphaCutoff;
    }
}

void Model3D::Draw(IRenderer3D& renderer, const Mat4& world) const { DrawNodes(*this, renderer, world, nullptr); }
void Model3D::Draw(IRenderer3D& renderer, const Mat4& world, const Material3D& overrideMaterial) const { DrawNodes(*this, renderer, world, &overrideMaterial); }

} // namespace macro

namespace macro {

std::vector<std::string> Model3D::MorphTargetNames() const {
    std::vector<std::string> names;
    for (const gltf::Mesh& mesh : data.meshes) {
        for (const std::string& n : mesh.targetNames) {
            if (std::find(names.begin(), names.end(), n) == names.end()) { names.push_back(n); }
        }
    }
    return names;
}

bool Model3D::SetMorphWeight(std::string_view name, float weight) {
    bool any = false;
    for (gltf::Node& node : data.nodes) {
        if (node.mesh < 0) { continue; }
        const auto& names = data.meshes[std::size_t(node.mesh)].targetNames;
        for (std::size_t t = 0; t < names.size(); ++t) {
            if (names[t] != name) { continue; }
            if (node.weights.size() <= t) { node.weights.resize(names.size(), 0.0f); }
            node.weights[t] = weight, any = true;
        }
    }
    return any;
}

float Model3D::MorphWeight(std::string_view name) const {
    for (const gltf::Node& node : data.nodes) {
        if (node.mesh < 0) { continue; }
        const auto& names = data.meshes[std::size_t(node.mesh)].targetNames;
        for (std::size_t t = 0; t < names.size() && t < node.weights.size(); ++t) {
            if (names[t] == name) { return node.weights[t]; }
        }
    }
    return 0.0f;
}

} // namespace macro
