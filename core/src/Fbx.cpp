#include "macro/core/Fbx.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include "ufbx.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace macro::fbx {
namespace {

Vec3 V3(ufbx_vec3 v) { return {float(v.x), float(v.y), float(v.z)}; }
Vec4 V4(ufbx_vec4 v) { return {float(v.x), float(v.y), float(v.z), float(v.w)}; }
Mat4 M4(const ufbx_matrix& m) { // ufbx: 3 columns + translation (column-major affine), ours column-major too
    Mat4 r;
    for (int c = 0; c < 4; ++c) {
        r.m[c][0] = float(m.cols[c].x), r.m[c][1] = float(m.cols[c].y), r.m[c][2] = float(m.cols[c].z), r.m[c][3] = c == 3 ? 1.0f : 0.0f;
    }
    return r;
}
std::string Str(ufbx_string s) { return std::string(s.data, s.length); }

struct Key {
    std::uint32_t p, n, t, t1, c;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept {
        return std::size_t(k.p) * 0x9E3779B97F4A7C15ull ^ std::size_t(k.n) * 0xC2B2AE3D27D4EB4Full ^ std::size_t(k.t) * 0x165667B19E3779F9ull ^
               std::size_t(k.t1) * 0x27D4EB2F165667C5ull ^ std::size_t(k.c) * 0x94D049BB133111EBull;
    }
};

struct Converter {
    const ufbx_scene& scene;
    const gltf::FileReader& readFile;
    gltf::Model& out;
    std::unordered_map<const ufbx_texture*, int> textures;
    std::unordered_map<const ufbx_material*, int> materials;
    struct ShapeSlot { int node, target, targets; };
    std::unordered_map<std::uint32_t, std::vector<ShapeSlot>> channels; ///< blend channel element id -> (mesh node, target index)
    int currentNode = -1;

    int Texture(const ufbx_texture* t) {
        if (!t) { return -1; }
        if (t->type == UFBX_TEXTURE_LAYERED && t->layers.count > 0) { t = t->layers.data[0].texture; } // (the first layer)
        if (!t) { return -1; }
        if (const auto it = textures.find(t); it != textures.end()) { return it->second; }
        gltf::Image image;
        image.uri = Str(t->relative_filename);
        if (t->content.size > 0) {
            const auto* b = static_cast<const std::byte*>(t->content.data);
            image.bytes.assign(b, b + t->content.size);
        } else if (readFile) {
            std::string rel = Str(t->relative_filename);
            std::replace(rel.begin(), rel.end(), '\\', '/');
            std::string name = rel.substr(rel.find_last_of('/') + 1);
            if (auto bytes = rel.empty() ? std::nullopt : readFile(rel)) { image.bytes = std::move(*bytes); }
            else if (auto bytes2 = name.empty() ? std::nullopt : readFile(name)) { image.bytes = std::move(*bytes2); } // (exporters store their own machine's folders)
        }
        if (image.bytes.empty()) { out.warnings.push_back("texture " + (image.uri.empty() ? Str(t->name) : image.uri) + " is missing"); }
        out.images.push_back(std::move(image));
        gltf::Texture tex;
        tex.image = int(out.images.size()) - 1;
        out.textures.push_back(tex);
        return textures[t] = int(out.textures.size()) - 1;
    }

    int Material(const ufbx_material* m) {
        if (!m) { return -1; }
        if (const auto it = materials.find(m); it != materials.end()) { return it->second; }
        gltf::Material g;
        g.name = Str(m->name);
        const ufbx_material_pbr_maps& p = m->pbr;
        const float factor = p.base_factor.has_value ? float(p.base_factor.value_real) : 1.0f;
        const Vec4 base = p.base_color.has_value ? V4(p.base_color.value_vec4) : Vec4{0.8f, 0.8f, 0.8f, 1.0f};
        g.baseColor = {base.x * factor, base.y * factor, base.z * factor, 1.0f};
        g.roughness = p.roughness.has_value ? std::clamp(float(p.roughness.value_real), 0.0f, 1.0f) : 0.5f;
        g.metallic = p.metalness.has_value ? std::clamp(float(p.metalness.value_real), 0.0f, 1.0f) : 0.0f;
        if (p.opacity.has_value) { g.baseColor.w = std::clamp(float(p.opacity.value_real), 0.0f, 1.0f); }
        if (g.baseColor.w < 1.0f) { g.alphaMode = gltf::Material::Alpha::Blend; }
        const float emissionFactor = p.emission_factor.has_value ? float(p.emission_factor.value_real) : 1.0f;
        if (p.emission_color.has_value) { g.emissive = V3(ufbx_vec3{p.emission_color.value_vec3.x, p.emission_color.value_vec3.y, p.emission_color.value_vec3.z}) * emissionFactor; }
        if (const int t = Texture(p.base_color.texture); t >= 0) { g.baseColorTexture.texture = t; }
        if (const int t = Texture(p.normal_map.texture); t >= 0) { g.normalTexture.texture = t; }
        if (const int t = Texture(p.emission_color.texture); t >= 0) { g.emissiveTexture.texture = t; if (g.emissive.LengthSquared() == 0) { g.emissive = {1, 1, 1}; } }
        if (const int t = Texture(p.ambient_occlusion.texture); t >= 0) { g.occlusionTexture.texture = t; }
        if (p.roughness.texture || p.metalness.texture) { out.warnings.push_back("material " + g.name + ": roughness / metalness textures are not read (the values are)"); }
        g.doubleSided = false;
        out.materials.push_back(std::move(g));
        return materials[m] = int(out.materials.size()) - 1;
    }

    /// A gltf mesh for this node's mesh: one primitive per material part, corners welded by their attribute indices.
    int Mesh(const ufbx_node& node, const ufbx_mesh& mesh, int skinIndex) {
        const bool skinned = skinIndex >= 0;
        const ufbx_skin_deformer* skin = skinned ? mesh.skin_deformers.data[0] : nullptr;
        const Mat4 geometry = M4(node.geometry_to_node);
        const Mat4 normalMatrix = geometry.Inverse().Transposed();
        const bool bake = !skinned && node.has_geometry_transform; // (skinned: the inverse binds include it)
        gltf::Mesh g;
        g.name = Str(mesh.name);
        std::vector<std::uint32_t> tri(mesh.max_face_triangles * 3);
        const ufbx_uv_set* uv1 = mesh.uv_sets.count > 1 ? &mesh.uv_sets.data[1] : nullptr;
        // Blend shapes: the full-weight shape of each channel (its last keyframe).
        std::vector<const ufbx_blend_shape*> shapes;
        std::vector<std::uint32_t> channelIds;
        for (const ufbx_blend_deformer* bd : mesh.blend_deformers) {
            for (const ufbx_blend_channel* ch : bd->channels) {
                if (ch->keyframes.count > 0 && ch->keyframes.data[ch->keyframes.count - 1].shape) {
                    channelIds.push_back(ch->element_id);
                    shapes.push_back(ch->keyframes.data[ch->keyframes.count - 1].shape);
                    g.targetNames.push_back(Str(ch->name));
                    g.weights.push_back(float(ch->weight));
                }
            }
        }
        std::vector<std::vector<std::pair<Vec3, Vec3>>> shapeOffsets(shapes.size()); // per shape: per mesh vertex (position, normal) delta
        for (std::size_t s = 0; s < shapes.size(); ++s) {
            shapeOffsets[s].assign(mesh.num_vertices, {Vec3{}, Vec3{}});
            const ufbx_blend_shape& bs = *shapes[s];
            for (std::size_t i = 0; i < bs.num_offsets; ++i) {
                const std::uint32_t v = bs.offset_vertices.data[i];
                if (v >= mesh.num_vertices) { continue; }
                shapeOffsets[s][v].first = V3(bs.position_offsets.data[i]);
                if (bs.normal_offsets.count > i) { shapeOffsets[s][v].second = V3(bs.normal_offsets.data[i]); }
            }
        }
        for (const ufbx_mesh_part& part : mesh.material_parts) {
            if (part.num_triangles == 0) { continue; }
            gltf::Primitive prim;
            const ufbx_material* mat = part.index < node.materials.count ? node.materials.data[part.index] : (part.index < mesh.materials.count ? mesh.materials.data[part.index] : nullptr);
            prim.material = Material(mat);
            prim.targets.resize(shapes.size());
            std::unordered_map<Key, std::uint32_t, KeyHash> weld;
            for (std::uint32_t fi : part.face_indices) {
                const ufbx_face face = mesh.faces.data[fi];
                const std::uint32_t n = ufbx_triangulate_face(tri.data(), tri.size(), &mesh, face);
                for (std::uint32_t k = 0; k < n * 3; ++k) {
                    const std::uint32_t c = tri[k];
                    const Key key{mesh.vertex_position.indices.data[c], mesh.vertex_normal.exists ? mesh.vertex_normal.indices.data[c] : 0u,
                                  mesh.vertex_uv.exists ? mesh.vertex_uv.indices.data[c] : 0u, uv1 ? uv1->vertex_uv.indices.data[c] : 0u,
                                  mesh.vertex_color.exists ? mesh.vertex_color.indices.data[c] : 0u};
                    auto [it, added] = weld.try_emplace(key, std::uint32_t(prim.positions.size()));
                    if (added) {
                        Vec3 pos = V3(ufbx_get_vertex_vec3(&mesh.vertex_position, c));
                        Vec3 nrm = mesh.vertex_normal.exists ? V3(ufbx_get_vertex_vec3(&mesh.vertex_normal, c)) : Vec3{0, 1, 0};
                        if (bake) {
                            pos = geometry.TransformPoint(pos);
                            const Vec3 t = normalMatrix.TransformDirection(nrm);
                            nrm = t.LengthSquared() > 0 ? t.Normalized() : nrm;
                        }
                        prim.positions.push_back(pos), prim.normals.push_back(nrm.LengthSquared() > 0 ? nrm.Normalized() : Vec3{0, 1, 0});
                        if (mesh.vertex_uv.exists) { const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh.vertex_uv, c); prim.uv0.push_back({float(uv.x), 1.0f - float(uv.y)}); }
                        if (uv1) { const ufbx_vec2 uv = ufbx_get_vertex_vec2(&uv1->vertex_uv, c); prim.uv1.push_back({float(uv.x), 1.0f - float(uv.y)}); }
                        if (mesh.vertex_color.exists) { prim.colors.push_back(V4(ufbx_get_vertex_vec4(&mesh.vertex_color, c))); }
                        const std::uint32_t vertex = mesh.vertex_indices.data[c];
                        if (skin && vertex < skin->vertices.count) { // the 4 strongest weights (ufbx sorts them), normalised
                            const ufbx_skin_vertex sv = skin->vertices.data[vertex];
                            std::array<std::uint16_t, 4> j{0, 0, 0, 0};
                            Vec4 w{0, 0, 0, 0};
                            float sum = 0.0f;
                            for (std::uint32_t i = 0; i < std::min<std::uint32_t>(sv.num_weights, 4); ++i) {
                                const ufbx_skin_weight sw = skin->weights.data[sv.weight_begin + i];
                                j[i] = std::uint16_t(sw.cluster_index);
                                (&w.x)[i] = float(sw.weight), sum += float(sw.weight);
                            }
                            if (sum > 0) { w = w * (1.0f / sum); } else { w = {1, 0, 0, 0}; }
                            prim.joints.push_back(j), prim.weights.push_back(w);
                        }
                        for (std::size_t s = 0; s < shapes.size(); ++s) {
                            const auto& o = vertex < shapeOffsets[s].size() ? shapeOffsets[s][vertex] : std::pair<Vec3, Vec3>{};
                            prim.targets[s].positions.push_back(bake ? geometry.TransformDirection(o.first) : o.first);
                            if (!shapes[s]->normal_offsets.count) { continue; }
                            prim.targets[s].normals.push_back(bake ? normalMatrix.TransformDirection(o.second) : o.second);
                        }
                    }
                    prim.indices.push_back(it->second);
                }
            }
            if (skin && prim.joints.size() != prim.positions.size()) { prim.joints.clear(), prim.weights.clear(); }
            for (const Vec3& p : prim.positions) { prim.bounds.Add(p); }
            g.primitives.push_back(std::move(prim));
        }
        if (g.primitives.empty()) { return -1; }
        for (std::size_t k = 0; k < channelIds.size(); ++k) { channels[channelIds[k]].push_back({currentNode, int(k), int(channelIds.size())}); }
        out.meshes.push_back(std::move(g));
        return int(out.meshes.size()) - 1;
    }

    void Animations() {
        for (const ufbx_anim_stack* stack : scene.anim_stacks) {
            ufbx_bake_opts opts = {};
            ufbx_error err;
            ufbx_baked_anim* baked = ufbx_bake_anim(&scene, stack->anim, &opts, &err);
            if (!baked) { out.warnings.push_back("animation " + Str(stack->name) + " could not be baked"); continue; }
            gltf::Animation a;
            a.name = Str(stack->name);
            for (const ufbx_baked_node& bn : baked->nodes) {
                const int node = int(bn.typed_id);
                if (node < 0 || std::size_t(node) >= out.nodes.size()) { continue; }
                auto vec3 = [&](const ufbx_baked_vec3_list& keys, gltf::AnimationChannel::Path path) {
                    if (keys.count == 0) { return; }
                    gltf::AnimationSampler s;
                    s.components = 3;
                    for (const ufbx_baked_vec3& k : keys) {
                        s.times.push_back(float(k.time)), s.values.insert(s.values.end(), {float(k.value.x), float(k.value.y), float(k.value.z)});
                        a.duration = std::max(a.duration, float(k.time));
                    }
                    a.samplers.push_back(std::move(s));
                    a.channels.push_back({node, int(a.samplers.size()) - 1, path});
                };
                if (!bn.constant_translation) { vec3(bn.translation_keys, gltf::AnimationChannel::Path::Translation); }
                if (!bn.constant_scale) { vec3(bn.scale_keys, gltf::AnimationChannel::Path::Scale); }
                if (!bn.constant_rotation && bn.rotation_keys.count > 0) {
                    gltf::AnimationSampler s;
                    s.components = 4;
                    for (const ufbx_baked_quat& k : bn.rotation_keys) {
                        s.times.push_back(float(k.time)), s.values.insert(s.values.end(), {float(k.value.x), float(k.value.y), float(k.value.z), float(k.value.w)});
                        a.duration = std::max(a.duration, float(k.time));
                    }
                    a.samplers.push_back(std::move(s));
                    a.channels.push_back({node, int(a.samplers.size()) - 1, gltf::AnimationChannel::Path::Rotation});
                }
            }
            // Blend shape weights ("DeformPercent" of each blend channel, 0..100): one weights channel per mesh node.
            std::unordered_map<int, std::vector<std::pair<int, const ufbx_baked_prop*>>> weightProps; // node -> (target, prop)
            int targetCount = 0;
            std::unordered_map<int, int> targetsOf;
            for (const ufbx_baked_element& be : baked->elements) {
                const auto it = channels.find(be.element_id);
                if (it == channels.end()) { continue; }
                for (const ufbx_baked_prop& prop : be.props) {
                    if (std::string_view(prop.name.data, prop.name.length) != "DeformPercent" || prop.keys.count == 0) { continue; }
                    for (const ShapeSlot& slot : it->second) { weightProps[slot.node].emplace_back(slot.target, &prop), targetsOf[slot.node] = slot.targets; }
                }
            }
            (void)targetCount;
            for (const auto& [node, props] : weightProps) {
                std::vector<double> times; // every key time of every channel of this mesh
                for (const auto& [t, prop] : props) { for (const ufbx_baked_vec3& k : prop->keys) { times.push_back(k.time); } }
                std::sort(times.begin(), times.end());
                times.erase(std::unique(times.begin(), times.end()), times.end());
                gltf::AnimationSampler smp;
                smp.components = targetsOf[node];
                for (const double t : times) {
                    smp.times.push_back(float(t));
                    std::vector<float> w(std::size_t(smp.components), 0.0f);
                    for (const auto& [target, prop] : props) { w[std::size_t(target)] = float(ufbx_evaluate_baked_vec3(prop->keys, t).x / 100.0); }
                    smp.values.insert(smp.values.end(), w.begin(), w.end());
                    a.duration = std::max(a.duration, float(t));
                }
                a.samplers.push_back(std::move(smp));
                a.channels.push_back({node, int(a.samplers.size()) - 1, gltf::AnimationChannel::Path::Weights});
            }
            ufbx_free_baked_anim(baked);
            if (!a.channels.empty()) { out.animations.push_back(std::move(a)); }
        }
    }

    bool Run(std::string& error) {
        // Nodes: one per ufbx node (index 0 is the root), local TRS as ufbx gives it.
        out.nodes.resize(scene.nodes.count);
        for (std::size_t i = 0; i < scene.nodes.count; ++i) {
            const ufbx_node& n = *scene.nodes.data[i];
            gltf::Node& g = out.nodes[i];
            g.name = Str(n.name);
            g.translation = V3(n.local_transform.translation);
            g.rotation = Quat{float(n.local_transform.rotation.x), float(n.local_transform.rotation.y), float(n.local_transform.rotation.z), float(n.local_transform.rotation.w)}.Normalized();
            g.scale = V3(n.local_transform.scale);
            if (n.parent) { g.parent = int(n.parent->typed_id), out.nodes[std::size_t(n.parent->typed_id)].children.push_back(int(i)); }
        }
        if (scene.root_node) { out.roots.push_back(int(scene.root_node->typed_id)); }
        for (std::size_t i = 0; i < scene.nodes.count; ++i) {
            const ufbx_node& n = *scene.nodes.data[i];
            gltf::Node& g = out.nodes[i];
            if (n.mesh) {
                int skinIndex = -1;
                if (n.mesh->skin_deformers.count > 0) {
                    const ufbx_skin_deformer& sd = *n.mesh->skin_deformers.data[0];
                    gltf::Skin s;
                    s.name = Str(sd.name);
                    for (const ufbx_skin_cluster* c : sd.clusters) {
                        s.joints.push_back(c->bone_node ? int(c->bone_node->typed_id) : 0);
                        s.inverseBind.push_back(M4(c->geometry_to_bone));
                    }
                    if (s.joints.size() > 256) { out.warnings.push_back("skin " + s.name + " has more than 256 bones (the rest do not move)"); }
                    out.skins.push_back(std::move(s));
                    skinIndex = int(out.skins.size()) - 1;
                }
                currentNode = int(i);
                out.nodes[i].mesh = Mesh(n, *n.mesh, skinIndex);
                out.nodes[i].skin = out.nodes[i].mesh >= 0 ? skinIndex : -1;
                if (out.nodes[i].mesh >= 0) {
                    const gltf::Mesh& m = out.meshes[std::size_t(out.nodes[i].mesh)];
                    out.nodes[i].weights = m.weights;
                }
            }
            if (n.light) {
                gltf::Light l;
                const ufbx_light& u = *n.light;
                l.name = Str(u.name);
                l.type = u.type == UFBX_LIGHT_DIRECTIONAL ? gltf::Light::Type::Directional : u.type == UFBX_LIGHT_SPOT ? gltf::Light::Type::Spot : gltf::Light::Type::Point;
                l.color = V3(u.color), l.intensity = float(u.intensity);
                l.innerCone = float(u.inner_angle) * 0.5f * 3.14159265f / 180.0f, l.outerCone = float(u.outer_angle) * 0.5f * 3.14159265f / 180.0f;
                out.lights.push_back(l);
                g.light = int(out.lights.size()) - 1;
            }
            if (n.camera) {
                gltf::Camera c;
                const ufbx_camera& u = *n.camera;
                c.name = Str(u.name);
                c.perspective = u.projection_mode == UFBX_PROJECTION_MODE_PERSPECTIVE;
                c.yfov = float(u.field_of_view_deg.y) * 3.14159265f / 180.0f, c.znear = float(u.near_plane), c.zfar = float(u.far_plane);
                c.ymag = float(u.orthographic_size.y) * 0.5f, c.xmag = float(u.orthographic_size.x) * 0.5f;
                out.cameras.push_back(c);
                g.camera = int(out.cameras.size()) - 1;
            }
        }
        Animations();
        if (out.meshes.empty()) { error = "no meshes in the file"; return false; }
        std::sort(out.warnings.begin(), out.warnings.end());
        out.warnings.erase(std::unique(out.warnings.begin(), out.warnings.end()), out.warnings.end());
        gltf::UpdateWorld(out);
        return true;
    }
};

} // namespace

bool Load(std::span<const std::byte> bytes, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    ufbx_load_opts opts = {};
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1.0f;
    opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY; // (units and axes baked: no scaled root node)
    opts.generate_missing_normals = true;
    opts.load_external_files = false; // (textures through readFile, the engine's VFS)
    ufbx_error err;
    ufbx_scene* scene = ufbx_load_memory(bytes.data(), bytes.size(), &opts, &err);
    if (!scene) {
        if (error) { *error = std::string(err.description.data, err.description.length); }
        return false;
    }
    std::string problem;
    Converter conv{*scene, readFile, out, {}, {}};
    const bool ok = conv.Run(problem);
    for (const ufbx_warning& w : scene->metadata.warnings) { out.warnings.push_back("ufbx: " + std::string(w.description.data, w.description.length)); }
    ufbx_free_scene(scene);
    if (!ok && error) { *error = problem; }
    return ok;
}

} // namespace macro::fbx
