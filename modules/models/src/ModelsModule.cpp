// glTF model loading (Model3D assets). Images are decoded by the media service (IMediaCodecs).
#include "macro/models/ModelsModule.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/Assets.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Services.hpp"

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

namespace {

std::uint8_t ToByte(float v) { return std::uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

MeshData ConvertPrimitive(const gltf::Primitive& p) {
    MeshData m;
    const std::size_t n = p.positions.size();
    m.vertices.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        Vertex3D& v = m.vertices[i];
        v.position = p.positions[i];
        if (i < p.normals.size()) { v.normal = p.normals[i].Normalized(); }
        if (i < p.tangents.size()) { v.tangent = p.tangents[i]; }
        if (i < p.uv0.size()) { v.uv = p.uv0[i]; }
        if (i < p.colors.size()) {
            const Vec4 c = p.colors[i];
            v.color = Color{c.x, c.y, c.z, c.w}.ToRGBA8();
        }
        if (i < p.joints.size() && i < p.weights.size()) {
            const Vec4 w = p.weights[i];
            const float ws[4] = {w.x, w.y, w.z, w.w};
            int total = 0;
            for (int k = 0; k < 4; ++k) {
                v.joints[k] = std::uint8_t(std::min<std::uint16_t>(p.joints[i][std::size_t(k)], 63)); // 64 joints per draw
                v.weights[k] = ToByte(ws[k]);
                total += v.weights[k];
            }
            v.weights[0] = std::uint8_t(std::clamp(int(v.weights[0]) + 255 - total, 0, 255)); // exact sum after rounding
            m.skinned = true;
        }
    }
    m.indices = p.indices;
    m.topology = p.topology == gltf::Primitive::Topology::Lines ? MeshData::Topology::Lines
               : p.topology == gltf::Primitive::Topology::Points ? MeshData::Topology::Points : MeshData::Topology::Triangles;
    if (m.topology != MeshData::Topology::Triangles) { // unlit: no normals or tangents to make
        m.bounds = p.bounds;
        FinishMesh(m, false);
        return m;
    }
    // Missing normals: smooth normals from the triangles (area weighted).
    if (p.normals.size() != n) {
        std::vector<Vec3> acc(n);
        for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
            const std::uint32_t a = m.indices[i], b = m.indices[i + 1], c = m.indices[i + 2];
            const Vec3 face = Cross(m.vertices[b].position - m.vertices[a].position, m.vertices[c].position - m.vertices[a].position);
            acc[a] += face, acc[b] += face, acc[c] += face;
        }
        for (std::size_t i = 0; i < n; ++i) { m.vertices[i].normal = acc[i].LengthSquared() > 0 ? acc[i].Normalized() : Vec3{0, 1, 0}; }
    }
    m.bounds = p.bounds;
    FinishMesh(m, p.tangents.size() != n);
    return m;
}


/// .gltf / .glb -> Model3D. Sibling files (.bin, textures) are read from the model's folder through the VFS.
class ModelLoader final : public IAssetLoader {
public:
    ModelLoader(IRenderer3D& renderer, ServiceRegistry& services, VirtualFileSystem* files, Logger* log, ModelLoadOptions options)
        : m_renderer(renderer), m_services(services), m_files(files), m_log(log), m_options(options) {}
    TypeId AssetType() const override { return TypeIdOf<Model3D>(); }
    std::string_view DebugName() const override { return "ModelLoader"; }
    std::vector<std::string> Extensions() const override { return {"gltf", "glb"}; }

    // Background loading: the glTF (and its buffers) is parsed on the loader thread; GPU meshes and textures are made in
    // Finish on the main thread.
    std::shared_ptr<void> Decode(const ByteBuffer& bytes, const Uri& uri) override {
        auto model = std::make_shared<gltf::Model>();
        if (!Parse(bytes, uri, *model)) { return nullptr; }
        return model;
    }
    std::shared_ptr<void> Finish(std::shared_ptr<void> decoded, const Uri& uri) override {
        return Build(std::move(*static_cast<gltf::Model*>(decoded.get())), uri);
    }

    bool Parse(const ByteBuffer& bytes, const Uri& uri, gltf::Model& model) {
        const std::string folder = uri.Path().substr(0, uri.Path().find_last_of('/') + 1); // npos + 1 = 0
        std::string error;
        const bool ok = gltf::Load(bytes, [&](std::string_view rel) -> std::optional<ByteBuffer> {
            if (!m_files) { return std::nullopt; }
            const auto path = Uri::NormalizePath(folder + std::string(rel)); // no escaping the mount with ../
            if (!path) { return std::nullopt; }
            return m_files->ReadBytes(Uri(uri.Scheme() + "://" + *path));
        }, model, &error);
        if (!ok && m_log) { m_log->Error("Models", "{}: {}", uri.ToString(), error); }
        return ok;
    }
    std::shared_ptr<void> Build(gltf::Model model, const Uri& uri) {
        if (m_log) {
            for (const std::string& w : model.warnings) { m_log->Warn("Models", "{}: {}", uri.ToString(), w); }
            if (!m_renderer.Supported()) { m_log->Warn("Models", "{}: this renderer has no 3D yet (the model loads but won't draw)", uri.ToString()); }
        }
        const IMediaCodecs* codecs = m_services.Get<IMediaCodecs>();
        if (!codecs && m_log && !model.images.empty()) { m_log->Warn("Models", "{}: no IMediaCodecs service: textures skipped (add the media module)", uri.ToString()); }
        return CreateModel3D(m_renderer, codecs, std::move(model), m_options);
    }

    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri& uri) override {
        gltf::Model parsed;
        if (!Parse(bytes, uri, parsed)) { return nullptr; }
        return Build(std::move(parsed), uri);
    }

    std::shared_ptr<void> CreateFallback(const Uri&) override { return CreateFallbackModel3D(m_renderer); }

private:
    IRenderer3D& m_renderer;
    ServiceRegistry& m_services;
    VirtualFileSystem* m_files;
    Logger* m_log;
    ModelLoadOptions m_options;
};

} // namespace

bool ModelsModule::Initialize(EngineContext& ctx) {
    IRenderer3D* renderer = ctx.services->Get<IRenderer3D>();
    if (!renderer) {
        ctx.log->Error("Models", "no IRenderer3D service: add a render module before the models module");
        return false;
    }
    ctx.assets->RegisterLoader(std::make_unique<ModelLoader>(*renderer, *ctx.services, ctx.files, ctx.log, m_options));
    return true;
}

void ModelsModule::Shutdown(EngineContext& ctx) { ctx.assets->UnregisterLoader(TypeIdOf<Model3D>()); }

std::shared_ptr<Model3D> CreateModel3D(IRenderer3D& renderer, const IMediaCodecs* codecs, gltf::Model model, const ModelLoadOptions& options) {
    auto out = std::make_shared<Model3D>();
    // Textures: decode each image once; one GPU texture per glTF texture (its sampler decides filter / wrap).
    std::vector<std::vector<std::uint8_t>> pixels(model.images.size());
    std::vector<std::pair<int, int>> sizes(model.images.size());
    for (std::size_t i = 0; i < model.images.size(); ++i) {
        if (codecs && !model.images[i].bytes.empty()) {
            if (auto image = codecs->DecodeImage(model.images[i].bytes)) {
                sizes[i] = {image->width, image->height};
                pixels[i] = std::move(image->rgba);
            }
        }
        model.images[i].bytes = {}; // decoded: free the file bytes
    }
    // Normal, metal-rough and occlusion maps hold data, not sRGB colour.
    std::vector<bool> isData(model.textures.size(), false);
    for (const gltf::Material& gm : model.materials) {
        for (const gltf::TextureRef* r : {&gm.normalTexture, &gm.metallicRoughnessTexture, &gm.occlusionTexture}) {
            if (r->texture >= 0 && std::size_t(r->texture) < isData.size()) { isData[std::size_t(r->texture)] = true; }
        }
    }
    for (const gltf::Texture& t : model.textures) {
        TextureId id{};
        if (t.image >= 0 && !pixels[std::size_t(t.image)].empty()) {
            const gltf::Sampler s = t.sampler >= 0 ? model.samplers[std::size_t(t.sampler)] : gltf::Sampler{};
            TextureDesc desc;
            desc.width = sizes[std::size_t(t.image)].first, desc.height = sizes[std::size_t(t.image)].second;
            desc.filter = s.magFilter == gltf::Sampler::Filter::Nearest ? TextureFilter::Nearest : TextureFilter::Linear;
            desc.wrap = s.wrapS == gltf::Sampler::Wrap::ClampToEdge ? TextureWrap::Clamp : TextureWrap::Repeat;
            desc.mipmaps = s.mipmaps;
            desc.srgb = !isData[std::size_t(&t - model.textures.data())];
            id = renderer.CreateTexture(desc, pixels[std::size_t(t.image)].data());
        }
        out->textures.push_back(id);
    }
    auto tex = [&](const gltf::TextureRef& r) { return r.texture >= 0 ? out->textures[std::size_t(r.texture)] : TextureId{}; };
    for (const gltf::Material& gm : model.materials) {
        Material3D m;
        m.baseColor = {gm.baseColor.x, gm.baseColor.y, gm.baseColor.z, gm.baseColor.w};
        // glTF factors are linear; our colours are gamma like the 2D pipeline's (the shader linearises).
        m.baseColor.r = std::pow(m.baseColor.r, 1.0f / 2.2f), m.baseColor.g = std::pow(m.baseColor.g, 1.0f / 2.2f), m.baseColor.b = std::pow(m.baseColor.b, 1.0f / 2.2f);
        m.metallic = gm.metallic, m.roughness = gm.roughness, m.emissive = gm.emissive;
        m.normalScale = gm.normalTexture.scale, m.occlusionStrength = gm.occlusionTexture.scale;
        m.baseColorTexture = tex(gm.baseColorTexture), m.metallicRoughnessTexture = tex(gm.metallicRoughnessTexture);
        m.normalTexture = tex(gm.normalTexture), m.occlusionTexture = tex(gm.occlusionTexture), m.emissiveTexture = tex(gm.emissiveTexture);
        m.alpha = gm.alphaMode == gltf::Material::Alpha::Mask ? Material3D::Alpha::Mask : gm.alphaMode == gltf::Material::Alpha::Blend ? Material3D::Alpha::Blend : Material3D::Alpha::Opaque;
        m.alphaCutoff = gm.alphaCutoff, m.doubleSided = gm.doubleSided, m.unlit = gm.unlit;
        m.pbr = gm.ext;
        out->materials.push_back(m);
    }
    for (gltf::Mesh& mesh : model.meshes) {
        std::vector<MeshId> ids;
        std::vector<int> mats;
        std::vector<Model3D::MorphMesh> morphs;
        bool anyMorph = false;
        for (gltf::Primitive& p : mesh.primitives) {
            const MeshData data = ConvertPrimitive(p);
            ids.push_back(renderer.CreateMesh(data));
            Model3D::MorphMesh& morph = morphs.emplace_back();
            if (!p.targets.empty()) { // blendshapes: keep the base vertices and the sparse deltas on the CPU
                morph.base = data.vertices;
                for (const gltf::MorphTarget& t : p.targets) { morph.targets.push_back(MakeSparseTarget(t.positions, t.normals)); }
                anyMorph = true;
            }
            if (options.autoLods && p.targets.empty() && data.topology == MeshData::Topology::Triangles && data.indices.size() / 3 >= options.lodMinTriangles) {
                // Grid cells of 1/60 and 1/25 of the primitive's diagonal; each level must save 40%+ triangles.
                const float diagonal = (data.bounds.max - data.bounds.min).Length();
                std::vector<MeshLod> lods;
                std::size_t previous = data.indices.size();
                for (auto [fraction, screenHeight] : {std::pair{1.0f / 60.0f, 0.3f}, std::pair{1.0f / 25.0f, 0.1f}}) {
                    MeshData coarse = SimplifyMesh(data, diagonal * fraction);
                    if (coarse.indices.empty() || coarse.indices.size() * 10 > previous * 6) { continue; }
                    previous = coarse.indices.size();
                    const MeshId id = renderer.CreateMesh(coarse);
                    lods.push_back({id, screenHeight}), out->lodMeshes.push_back(id);
                }
                if (!lods.empty()) { renderer.SetLods(ids.back(), lods); }
            }
            mats.push_back(p.material);
            p = gltf::Primitive{.material = p.material, .bounds = p.bounds, .variants = std::move(p.variants)}; // on the GPU now: keep only these
        }
        out->meshes.push_back(std::move(ids));
        out->morphs.push_back(anyMorph ? std::move(morphs) : std::vector<Model3D::MorphMesh>{});
        out->materialOf.push_back(std::move(mats));
    }
    gltf::UpdateWorld(model);
    out->bounds = gltf::SceneBounds(model);
    out->data = std::move(model);
    IRenderer3D* r3 = &renderer;
    return std::shared_ptr<Model3D>(new Model3D(std::move(*out)), [r3](Model3D* m) {
        for (const auto& prims : m->meshes) {
            for (MeshId id : prims) { r3->DestroyMesh(id); }
        }
        for (MeshId id : m->lodMeshes) { r3->DestroyMesh(id); }
        for (TextureId t : m->textures) {
            if (t.IsValid()) { r3->DestroyTexture(t); }
        }
        delete m;
    });
}

std::shared_ptr<Model3D> CreateFallbackModel3D(IRenderer3D& renderer) {
    gltf::Model empty;
    gltf::Node node;
    node.mesh = 0;
    empty.nodes.push_back(node);
    empty.roots = {0};
    empty.meshes.emplace_back();
    auto model = CreateModel3D(renderer, nullptr, std::move(empty));
    Material3D magenta;
    magenta.baseColor = Color::FromHex(0xFF00FFFF);
    model->materials.push_back(magenta);
    model->meshes[0].push_back(renderer.CreateMesh(MakeBox({1, 1, 1})));
    model->materialOf[0].push_back(0);
    model->bounds = {{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};
    model->isFallback = true;
    return model;
}

} // namespace macro
