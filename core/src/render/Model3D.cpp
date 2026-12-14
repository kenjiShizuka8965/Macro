// Model3D posing and drawing (the GPU upload is the models module's job).
#include "macro/core/render/Model3D.hpp"

#include <algorithm>

namespace macro {

namespace {

void DrawNodes(const Model3D& model, IRenderer3D& renderer, const Mat4& world, const Material3D* overrideMaterial) {
    static thread_local std::vector<Mat4> joints;
    for (std::size_t i = 0; i < model.data.nodes.size(); ++i) {
        const gltf::Node& node = model.data.nodes[i];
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
            renderer.Draw(prims[k], material, nodeWorld, joints);
        }
    }
}

} // namespace

void Model3D::Animate(int index, float time, bool loop) {
    if (index < 0 || std::size_t(index) >= data.animations.size()) { return; }
    gltf::Animate(data, data.animations[std::size_t(index)], time, loop);
    gltf::UpdateWorld(data);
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
