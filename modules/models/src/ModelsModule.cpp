// glTF model loading (Model3D assets). Images are decoded by the media service (IMediaCodecs).
#include <cstdlib>
#include "macro/models/ModelsModule.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/Assets.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/MeshFormats.hpp"
#include "macro/core/Services.hpp"

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

namespace {

std::uint8_t ToByte(float v) { return std::uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

/// palette: filled with the skin joints the primitive uses (its vertices then index this list, so skins of any size
/// work as long as one primitive uses at most 256 joints).
MeshData ConvertPrimitive(const gltf::Primitive& p, std::vector<int>* palette = nullptr) {
    MeshData m;
    const std::size_t n = p.positions.size();
    std::vector<int> local; // skin joint -> palette slot
    if (palette && p.joints.size() == n && p.weights.size() == n) {
        palette->clear();
        for (std::size_t i = 0; i < n; ++i) {
            const float ws[4] = {p.weights[i].x, p.weights[i].y, p.weights[i].z, p.weights[i].w};
            for (int k = 0; k < 4; ++k) {
                const int j = p.joints[i][std::size_t(k)];
                if (ws[k] <= 0) { continue; }
                if (std::size_t(j) >= local.size()) { local.resize(std::size_t(j) + 1, -1); }
                if (local[std::size_t(j)] < 0 && palette->size() < 256) { local[std::size_t(j)] = int(palette->size()), palette->push_back(j); }
            }
        }
    }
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
                const std::size_t j = p.joints[i][std::size_t(k)];
                v.joints[k] = palette ? std::uint8_t(j < local.size() && local[j] >= 0 ? local[j] : 0) : std::uint8_t(std::min<std::size_t>(j, 255));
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


/// .gltf / .glb (and OBJ / STL / PLY, imported into the same gltf::Model) -> Model3D. Sibling files (.bin, textures) are read from the model's folder through the VFS.
class ModelLoader final : public IAssetLoader {
public:
    ModelLoader(IRenderer3D& renderer, ServiceRegistry& services, VirtualFileSystem* files, Logger* log, ModelLoadOptions options)
        : m_renderer(renderer), m_services(services), m_files(files), m_log(log), m_options(options) {}
    TypeId AssetType() const override { return TypeIdOf<Model3D>(); }
    std::string_view DebugName() const override { return "ModelLoader"; }
    std::vector<std::string> Extensions() const override { return {"gltf", "glb", "obj", "stl", "ply", "usda", "usdc", "usdz", "usd", "fbx"}; }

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
        const gltf::FileReader sibling = [&](std::string_view rel) -> std::optional<ByteBuffer> {
            if (!m_files) { return std::nullopt; }
            const auto path = Uri::NormalizePath(folder + std::string(rel)); // no escaping the mount with ../
            if (!path) { return std::nullopt; }
            return m_files->ReadBytes(Uri(uri.Scheme() + "://" + *path));
        };
        const std::string_view file = uri.Path();
        const std::size_t dot = file.find_last_of('.');
        std::string ext(dot == std::string_view::npos ? std::string_view() : file.substr(dot + 1));
        for (char& c : ext) { c = char(c >= 'A' && c <= 'Z' ? c + 32 : c); }
        const bool ok = meshfmt::Supported(ext) ? meshfmt::Load(bytes, file, sibling, model, &error) : gltf::Load(bytes, sibling, model, &error);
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
    if (ctx.embeds) { // <model> / <splat> in UI documents
        m_views.m_services = ctx.services, m_views.m_assets = ctx.assets, m_views.m_files = ctx.files;
        ctx.embeds->Register("model", &m_views, ctx.owner);
        ctx.embeds->Register("splat", &m_views, ctx.owner);
    }
    return true;
}

void ModelsModule::Shutdown(EngineContext& ctx) { ctx.assets->UnregisterLoader(TypeIdOf<Model3D>()); }

namespace {
float ToLinear(std::uint8_t v) { return std::pow(float(v) / 255.0f, 2.2f); }
std::uint8_t ToGamma(float v) { return std::uint8_t(std::lround(std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f)); }
} // namespace

/// KHR_materials_pbrSpecularGlossiness with a specular-glossiness texture: converted texel by texel to a base colour
/// texture and a metallic-roughness one (the diffuse texture sampled at the same spot, nearest), new images appended.
static void ConvertSpecGlossTextures(gltf::Model& model, gltf::Material& gm, std::vector<std::vector<std::uint8_t>>& pixels, std::vector<std::pair<int, int>>& sizes) {
    if (!gm.specularGlossiness || gm.specularGlossinessTexture.texture < 0) { return; }
    const gltf::Texture sgTex = model.textures[std::size_t(gm.specularGlossinessTexture.texture)];
    if (sgTex.image < 0 || pixels[std::size_t(sgTex.image)].empty()) { return; }
    const std::vector<std::uint8_t>* diffuse = nullptr;
    std::pair<int, int> dSize{};
    if (gm.baseColorTexture.texture >= 0) {
        const int di = model.textures[std::size_t(gm.baseColorTexture.texture)].image;
        if (di >= 0 && !pixels[std::size_t(di)].empty()) { diffuse = &pixels[std::size_t(di)], dSize = sizes[std::size_t(di)]; }
    }
    const auto [w, h] = sizes[std::size_t(sgTex.image)];
    const std::vector<std::uint8_t>& sg = pixels[std::size_t(sgTex.image)];
    std::vector<std::uint8_t> base(std::size_t(w) * std::size_t(h) * 4), mr(std::size_t(w) * std::size_t(h) * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (std::size_t(y) * std::size_t(w) + std::size_t(x)) * 4;
            Vec4 d = gm.diffuseFactor;
            if (diffuse) {
                const std::size_t j = (std::size_t(y * dSize.second / h) * std::size_t(dSize.first) + std::size_t(x * dSize.first / w)) * 4;
                d = {d.x * ToLinear((*diffuse)[j]), d.y * ToLinear((*diffuse)[j + 1]), d.z * ToLinear((*diffuse)[j + 2]), d.w * float((*diffuse)[j + 3]) / 255.0f};
            }
            const Vec3 spec{ToLinear(sg[i]) * gm.specularFactor.x, ToLinear(sg[i + 1]) * gm.specularFactor.y, ToLinear(sg[i + 2]) * gm.specularFactor.z};
            const gltf::SpecGlossToMetalRough c = gltf::ConvertSpecGloss({d.x, d.y, d.z}, spec, float(sg[i + 3]) / 255.0f * gm.glossiness);
            base[i] = ToGamma(c.baseColor.x), base[i + 1] = ToGamma(c.baseColor.y), base[i + 2] = ToGamma(c.baseColor.z), base[i + 3] = std::uint8_t(std::lround(std::clamp(d.w, 0.0f, 1.0f) * 255.0f));
            mr[i] = 255, mr[i + 1] = std::uint8_t(std::lround(c.roughness * 255.0f)), mr[i + 2] = std::uint8_t(std::lround(c.metallic * 255.0f)), mr[i + 3] = 255;
        }
    }
    auto add = [&](std::vector<std::uint8_t> px) {
        model.images.emplace_back(), pixels.push_back(std::move(px)), sizes.push_back({w, h});
        gltf::Texture t = sgTex;
        t.image = int(model.images.size()) - 1, t.fallbackImage = -1;
        model.textures.push_back(t);
        return int(model.textures.size()) - 1;
    };
    gm.baseColorTexture = gm.specularGlossinessTexture, gm.baseColorTexture.texture = add(std::move(base));
    gm.metallicRoughnessTexture = gm.specularGlossinessTexture, gm.metallicRoughnessTexture.texture = add(std::move(mr));
    gm.baseColor = {1, 1, 1, 1}, gm.metallic = 1.0f, gm.roughness = 1.0f; // (all in the textures now)
}

std::shared_ptr<Model3D> CreateModel3D(IRenderer3D& renderer, const IMediaCodecs* codecs, gltf::Model model, const ModelLoadOptions& options) {
    auto out = std::make_shared<Model3D>();
    // Textures: decode each image once, only when a texture uses it (an extension's image first, its fallback only if
    // that one does not decode here); one GPU texture per glTF texture (its sampler decides filter / wrap).
    std::vector<std::vector<std::uint8_t>> pixels(model.images.size());
    std::vector<std::pair<int, int>> sizes(model.images.size());
    std::vector<bool> tried(model.images.size(), false);
    // KTX2 / Basis textures go to the GPU as BC7 where the device samples it (a quarter of RGBA8's memory and
    // bandwidth, mips included); everything else is decoded to RGBA8.
    std::vector<std::vector<std::uint32_t>> bc7(model.images.size());
    const bool wantBc7 = renderer.SupportsBC7(); // (dev.gfx.bc7 off: the device reports none, so RGBA8)
    auto decode = [&](int i) -> bool {
        if (i < 0) { return false; }
        const std::size_t k = std::size_t(i);
        if (!tried[k]) {
            tried[k] = true;
            if (codecs && !model.images[k].bytes.empty()) {
                if (auto c = wantBc7 ? codecs->DecodeImageBc7(model.images[k].bytes) : std::nullopt) { sizes[k] = {c->width, c->height}, bc7[k] = std::move(c->words); }
                else if (auto image = codecs->DecodeImage(model.images[k].bytes)) { sizes[k] = {image->width, image->height}, pixels[k] = std::move(image->rgba); }
            }
            model.images[k].bytes = {}; // decoded (or not decodable): free the file bytes
        }
        return !pixels[k].empty() || !bc7[k].empty();
    };
    for (gltf::Texture& t : model.textures) {
        if (!decode(t.image) && decode(t.fallbackImage)) { t.image = t.fallbackImage; }
    }
    for (gltf::Material& gm : model.materials) { ConvertSpecGlossTextures(model, gm, pixels, sizes); }
    bc7.resize(model.images.size()); // (the conversion adds images: RGBA8 ones)
    // Normal, metal-rough, occlusion and the extensions' scalar maps hold data, not sRGB colour.
    std::vector<bool> isData(model.textures.size(), false);
    for (const gltf::Material& gm : model.materials) {
        const gltf::Material::ExtensionTextures& x = gm.extTextures;
        for (const gltf::TextureRef* r : {&gm.normalTexture, &gm.metallicRoughnessTexture, &gm.occlusionTexture, &x.clearcoat, &x.clearcoatRoughness,
                                          &x.clearcoatNormal, &x.sheenRoughness, &x.specular, &x.transmission, &x.thickness}) {
            if (r->texture >= 0 && std::size_t(r->texture) < isData.size()) { isData[std::size_t(r->texture)] = true; }
        }
    }
    for (const gltf::Texture& t : model.textures) {
        TextureId id{};
        if (t.image >= 0 && (!pixels[std::size_t(t.image)].empty() || !bc7[std::size_t(t.image)].empty())) {
            const gltf::Sampler s = t.sampler >= 0 ? model.samplers[std::size_t(t.sampler)] : gltf::Sampler{};
            TextureDesc desc;
            desc.width = sizes[std::size_t(t.image)].first, desc.height = sizes[std::size_t(t.image)].second;
            desc.filter = s.magFilter == gltf::Sampler::Filter::Nearest ? TextureFilter::Nearest : TextureFilter::Linear;
            desc.wrap = s.wrapS == gltf::Sampler::Wrap::ClampToEdge ? TextureWrap::Clamp : TextureWrap::Repeat;
            desc.mipmaps = s.mipmaps;
            desc.srgb = !isData[std::size_t(&t - model.textures.data())];
            if (!bc7[std::size_t(t.image)].empty()) {
                desc.format = PixelFormat::BC7, desc.mipmaps = true;
                id = renderer.CreateTexture(desc, bc7[std::size_t(t.image)].data());
            } else {
                id = renderer.CreateTexture(desc, pixels[std::size_t(t.image)].data());
            }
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
        const gltf::Material::ExtensionTextures& x = gm.extTextures;
        m.pbrTextures = {tex(x.clearcoat), tex(x.clearcoatRoughness), tex(x.clearcoatNormal), tex(x.sheenColor), tex(x.sheenRoughness),
                         tex(x.specular), tex(x.specularColor), tex(x.transmission), tex(x.thickness)};
        out->materials.push_back(m);
    }
    for (gltf::Mesh& mesh : model.meshes) {
        std::vector<MeshId> ids;
        std::vector<int> mats;
        std::vector<Model3D::MorphMesh> morphs;
        bool anyMorph = false;
        std::vector<std::vector<int>> palettes;
        for (gltf::Primitive& p : mesh.primitives) {
            const MeshData data = ConvertPrimitive(p, &palettes.emplace_back());
            ids.push_back(renderer.CreateMesh(data));
            Model3D::MorphMesh& morph = morphs.emplace_back();
            if (!p.targets.empty()) { // blendshapes: keep the base vertices and the sparse deltas on the CPU
                morph.base = data.vertices;
                for (const gltf::MorphTarget& t : p.targets) { morph.targets.push_back(MakeSparseTarget(t.positions, t.normals)); }
                anyMorph = true;
            }
            // Not skinned meshes: vertex clustering over a whole character (cells of 1/60 of its height, ~2.5 cm)
            // erased faces and fingers on avatars a metre or two away.
            if (options.autoLods && p.targets.empty() && p.joints.empty() && data.topology == MeshData::Topology::Triangles && data.indices.size() / 3 >= options.lodMinTriangles) {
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
        out->jointPalettes.push_back(std::move(palettes));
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

std::vector<VatPart> BakeVat(gltf::Model model, int animation, float fps) {
    std::vector<VatPart> parts;
    if (animation < 0 || std::size_t(animation) >= model.animations.size() || fps <= 0) { return parts; }
    const gltf::Animation& anim = model.animations[std::size_t(animation)];
    const std::uint32_t frames = std::clamp<std::uint32_t>(std::uint32_t(std::ceil(std::max(anim.duration, 1.0f / fps) * fps)), 1, 255);
    static std::uint64_t nextId = 0x5641540000000000ull; // ("VAT")
    struct Source { int node; const gltf::Primitive* p; };
    std::vector<Source> sources;
    for (std::size_t n = 0; n < model.nodes.size(); ++n) {
        const gltf::Node& node = model.nodes[n];
        if (node.mesh < 0) { continue; }
        for (const gltf::Primitive& p : model.meshes[std::size_t(node.mesh)].primitives) {
            if (p.topology != gltf::Primitive::Topology::Triangles || p.positions.empty() || p.positions.size() > 65535) { continue; }
            sources.push_back({int(n), &p});
        }
    }
    for (const Source& src : sources) {
        VatPart part;
        part.mesh = ConvertPrimitive(*src.p);
        part.material = src.p->material;
        part.clip.id = ++nextId, part.clip.fps = fps, part.clip.frameCount = frames, part.clip.vertexCount = std::uint32_t(src.p->positions.size());
        part.clip.data.resize(std::size_t(frames) * part.clip.vertexCount * 8);
        parts.push_back(std::move(part));
    }
    std::vector<Mat4> joints;
    for (std::uint32_t f = 0; f < frames; ++f) {
        gltf::Animate(model, anim, float(f) / fps, true);
        gltf::UpdateWorld(model);
        for (std::size_t k = 0; k < sources.size(); ++k) {
            const gltf::Node& node = model.nodes[std::size_t(sources[k].node)];
            const gltf::Primitive& p = *sources[k].p;
            VatPart& part = parts[k];
            const bool skinned = node.skin >= 0 && p.joints.size() == p.positions.size() && p.weights.size() == p.positions.size();
            if (skinned) { gltf::SkinMatrices(model, node.skin, node.world, joints); }
            float* out = part.clip.data.data() + std::size_t(f) * part.clip.vertexCount * 8;
            for (std::size_t v = 0; v < p.positions.size(); ++v, out += 8) {
                Vec3 pos = p.positions[v], nrm = part.mesh.vertices[v].normal;
                if (skinned) {
                    Mat4 m{};
                    for (auto& col : m.m) { for (float& x : col) { x = 0; } } // (Mat4{} is the identity)
                    const float w[4] = {p.weights[v].x, p.weights[v].y, p.weights[v].z, p.weights[v].w};
                    bool any = false;
                    for (int j = 0; j < 4; ++j) {
                        const std::size_t joint = p.joints[v][std::size_t(j)];
                        if (w[j] <= 0 || joint >= joints.size()) { continue; }
                        for (int c = 0; c < 4; ++c) { for (int r = 0; r < 4; ++r) { m.m[c][r] += joints[joint].m[c][r] * w[j]; } }
                        any = true;
                    }
                    if (any) { pos = m.TransformPoint(pos), nrm = m.TransformDirection(nrm); }
                }
                pos = node.world.TransformPoint(pos), nrm = node.world.TransformDirection(nrm).Normalized(); // (model space)
                out[0] = pos.x, out[1] = pos.y, out[2] = pos.z, out[3] = nrm.x, out[4] = nrm.y, out[5] = nrm.z, out[6] = out[7] = 0;
                part.clip.bounds.Add(pos);
            }
        }
    }
    for (VatPart& part : parts) { // the drawn mesh carries each vertex's index in position.x
        for (std::size_t v = 0; v < part.mesh.vertices.size(); ++v) { part.mesh.vertices[v].position = {float(v), 0, 0}; }
        part.mesh.skinned = false, part.mesh.bounds = part.clip.bounds;
    }
    return parts;
}

} // namespace macro
