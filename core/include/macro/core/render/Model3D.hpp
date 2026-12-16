#pragma once
// 3D model asset: a glTF file turned into GPU meshes, materials and textures, keeping the node hierarchy,
// skins and animations for posing on the CPU.
//
//   auto car = assets.Load<Model3D>(Uri("game://models/car.glb"));
//   car->Animate(0, time);                              // first animation (if any)
//   car->Draw(renderer3D, Mat4::Translation(position)); // inside BeginView / EndView
//   face->SetMorphWeight("Blink", 1.0f);                // blendshapes by name (applied at the next Draw)
#include <memory>
#include <vector>

#include "macro/core/Assets.hpp"
#include "macro/core/Gltf.hpp"
#include "macro/core/render/Morph.hpp"
#include "macro/core/render/Render3D.hpp"

namespace macro {

struct Model3D {
    gltf::Model data;                         ///< hierarchy, skins, animations (meshes' CPU arrays are dropped)
    std::vector<std::vector<MeshId>> meshes;  ///< per glTF mesh, per primitive
    std::vector<std::vector<int>> materialOf; ///< material index per primitive (-1 = default)
    std::vector<std::vector<std::vector<int>>> jointPalettes; ///< per mesh, per primitive: skin joints its vertices index (empty: the skin's order)
    std::vector<Material3D> materials;
    std::vector<TextureId> textures;          ///< per glTF texture
    std::vector<MeshId> lodMeshes;            ///< automatic levels of detail (registered with SetLods; owned here)
    Aabb bounds;                              ///< of the default scene at load (bind pose)
    /// Morph targets per glTF mesh, per primitive (no targets = empty). Blended on the CPU and re-uploaded by Draw
    /// when a node's weights change; nodes sharing one morphing mesh share its shape (the last drawn wins).
    struct MorphMesh {
        std::vector<Vertex3D> base;
        std::vector<SparseMorphTarget> targets;
        mutable std::vector<Vertex3D> scratch;
        mutable std::vector<float> applied; ///< the weights now on the GPU
    };
    std::vector<std::vector<MorphMesh>> morphs;
    bool isFallback = false;

    /// KHR_materials_variants: draws with the materials of variant `index` (data.variants names them); -1 = defaults.
    void SetVariant(int index);
    /// Poses the nodes from animation `index` at `time` seconds and updates world matrices.
    void Animate(int index, float time, bool loop = true);
    /// Names of every morph target (blendshape) of the model's meshes, without repeats.
    std::vector<std::string> MorphTargetNames() const;
    /// Sets a named target's weight (usually 0..1) on every node whose mesh has it; false if none has.
    bool SetMorphWeight(std::string_view name, float weight);
    /// Weight of a named target on the first node that has it (0 if none).
    float MorphWeight(std::string_view name) const;
    /// Records every mesh node of the default scene. `world` places the whole model.
    void Draw(IRenderer3D& renderer, const Mat4& world) const;
    /// Same with one material for everything (highlighting, shadows-only proxies, debugging).
    void Draw(IRenderer3D& renderer, const Mat4& world, const Material3D& overrideMaterial) const;
};

using Model3DHandle = AssetHandle<Model3D>;

} // namespace macro
