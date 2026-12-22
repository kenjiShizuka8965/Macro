#pragma once
// Models module: loads glTF 2.0 files (.gltf with its .bin and images, or .glb) as Model3D assets through the
// IRenderer3D service (any 3D-capable render backend). Only 3D games / scenes add it.
//
//   engine.AddModule(std::make_unique<RenderModule>());
//   engine.AddModule(std::make_unique<ModelsModule>());
//   auto ship = ctx.assets->Load<Model3D>("game://models/ship.glb");
#include "macro/core/UiEmbeds.hpp"
#include <memory>

#include "macro/core/Module.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/core/render/Model3D.hpp"

namespace macro {

/// How models are prepared at load.
struct ModelLoadOptions {
    /// Two coarser levels of detail (SimplifyMesh) for primitives above `lodMinTriangles`; drawn automatically when
    /// the model is small on screen (below 30% / 10% of the view height). Kept only when they save 40%+ triangles.
    bool autoLods = true;
    std::uint32_t lodMinTriangles = 2000;
};

/// Serves <model> (glTF) and <splat> (.ply / .splat / .spz) in UI documents (ModelEmbed.cpp): rendered into a view
/// target the element's size through the IRenderer3D service.
class ViewEmbedFactory final : public IEmbedFactory {
public:
    std::unique_ptr<IEmbed> Create(const EmbedRequest& request) override;
    ServiceRegistry* m_services = nullptr;
    AssetManager* m_assets = nullptr;
    VirtualFileSystem* m_files = nullptr;
};

class ModelsModule final : public IModule {
public:
    explicit ModelsModule(ModelLoadOptions options = {}) : m_options(options) {}
    std::string_view Name() const override { return "Models"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    ModelLoadOptions m_options;
    ViewEmbedFactory m_views;
};

/// Uploads a parsed glTF model through `renderer`, decoding its images with `codecs` (null: no textures). The
/// shared_ptr frees the GPU objects.
std::shared_ptr<Model3D> CreateModel3D(IRenderer3D& renderer, const IMediaCodecs* codecs, gltf::Model model, const ModelLoadOptions& options = {});
/// A magenta box: what a missing or broken model looks like.
std::shared_ptr<Model3D> CreateFallbackModel3D(IRenderer3D& renderer);

/// Vertex-animation bake for crowds: every triangle primitive of the default scene's mesh nodes, posed by animation
/// `animation` at `fps` (at most 255 frames, looping), skinned on the CPU, in model space. Draw part i with
/// renderer.DrawVat(renderer.CreateMesh(parts[i].mesh), material, parts[i].clip, worlds, times).
struct VatPart { MeshData mesh; VatClip clip; int material = -1; };
std::vector<VatPart> BakeVat(gltf::Model model, int animation, float fps = 30.0f);

} // namespace macro
