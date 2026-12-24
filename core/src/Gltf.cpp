#include "macro/core/Gltf.hpp"

#include <algorithm>
#include <unordered_map>
#include <cstring>

#include "macro/core/Json.hpp"
#include "GltfDraco.hpp"
#include "meshoptimizer.h" // vendor/meshoptimizer (MIT): EXT_meshopt_compression

namespace macro::gltf {

namespace {

// ---- Raw data -------------------------------------------------------------------------------------------------

std::optional<ByteBuffer> DecodeBase64(std::string_view s) {
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') { return c - 'A'; }
        if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
        if (c >= '0' && c <= '9') { return c - '0' + 52; }
        if (c == '+' || c == '-') { return 62; }
        if (c == '/' || c == '_') { return 63; }
        return -1;
    };
    ByteBuffer out;
    out.reserve(s.size() * 3 / 4);
    std::uint32_t bits = 0;
    int count = 0;
    for (char c : s) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') { continue; }
        const int v = value(c);
        if (v < 0) { return std::nullopt; }
        bits = (bits << 6) | std::uint32_t(v), count += 6;
        if (count >= 8) { count -= 8, out.push_back(std::byte((bits >> count) & 0xFF)); }
    }
    return out;
}

/// "my%20file.bin" -> "my file.bin" (glTF URIs are percent-encoded).
std::string PercentDecode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
            const int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out += char(hi * 16 + lo), i += 2; continue; }
        }
        out += s[i];
    }
    return out;
}

std::uint32_t ReadU32(const std::byte* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v; // glTF is little-endian, as are all our targets
}

struct Loader {
    const Json& doc;
    const FileReader& readFile;
    std::span<const std::byte> glbBin;
    Model& model;
    std::string error;
    std::vector<ByteBuffer> buffers;
    std::vector<bool> buffersLoaded;
    struct Decoded { std::vector<float> values; std::vector<std::uint32_t> ints; int components = 0; std::size_t count = 0; };
    std::unordered_map<int, Decoded> decodedAccessors; ///< KHR_draco_mesh_compression: the primitive's accessors, decoded
    std::vector<ByteBuffer> decodedViews; ///< EXT/KHR_meshopt_compression views, decoded on first use
    std::vector<bool> viewsDecoded;

    bool Fail(std::string message) {
        if (error.empty()) { error = std::move(message); }
        return false;
    }
    void Warn(std::string message) {
        if (std::find(model.warnings.begin(), model.warnings.end(), message) == model.warnings.end()) { model.warnings.push_back(std::move(message)); }
    }

    const ByteBuffer* Buffer(int index) {
        const Json& b = doc["buffers"][std::size_t(index)];
        if (index < 0 || b.IsNull()) { return nullptr; }
        if (buffers.empty()) { buffers.resize(doc["buffers"].Size()), buffersLoaded.resize(buffers.size()); }
        if (!buffersLoaded[std::size_t(index)]) {
            buffersLoaded[std::size_t(index)] = true;
            const std::string_view uri = b["uri"].String("");
            ByteBuffer& data = buffers[std::size_t(index)];
            if (uri.empty()) {
                if (index == 0 && !glbBin.empty()) { data.assign(glbBin.begin(), glbBin.end()); }
                else { Fail("buffer " + std::to_string(index) + " has no data"); }
            } else if (uri.starts_with("data:")) {
                const auto comma = uri.find(',');
                auto decoded = comma == std::string_view::npos ? std::nullopt : DecodeBase64(uri.substr(comma + 1));
                if (!decoded) { Fail("buffer " + std::to_string(index) + ": bad data URI"); }
                else { data = std::move(*decoded); }
            } else if (auto file = readFile ? readFile(PercentDecode(uri)) : std::nullopt) {
                data = std::move(*file);
            } else {
                Fail("buffer file not found: " + std::string(uri));
            }
            if (data.size() < b["byteLength"].Unsigned()) { Fail("buffer " + std::to_string(index) + " is shorter than its byteLength"); }
        }
        return &buffers[std::size_t(index)];
    }

    /// Bytes of a buffer view (empty span on error).
    std::span<const std::byte> View(int index, std::size_t* stride = nullptr) {
        const Json& v = doc["bufferViews"][std::size_t(index)];
        if (index < 0 || v.IsNull()) { Fail("bad buffer view " + std::to_string(index)); return {}; }
        if (stride) { *stride = v["byteStride"].Unsigned(); }
        const Json& mo = v["extensions"].Has("KHR_meshopt_compression") ? v["extensions"]["KHR_meshopt_compression"] : v["extensions"]["EXT_meshopt_compression"];
        if (!mo.IsNull()) { return MeshoptView(index, mo); }
        const ByteBuffer* buffer = Buffer(v["buffer"].Int(-1));
        if (!buffer) { Fail("bad buffer in view " + std::to_string(index)); return {}; }
        const std::size_t offset = v["byteOffset"].Unsigned(), length = v["byteLength"].Unsigned();
        if (offset > buffer->size() || length > buffer->size() - offset) { Fail("buffer view " + std::to_string(index) + " is out of range"); return {}; }
        return {buffer->data() + offset, length};
    }

    /// A meshoptimizer-compressed view (EXT_meshopt_compression / KHR_meshopt_compression): decoded once into
    /// count * byteStride bytes; the view's own buffer is then only a fallback and never read.
    std::span<const std::byte> MeshoptView(int index, const Json& mo) {
        if (viewsDecoded.empty()) { viewsDecoded.resize(doc["bufferViews"].Size()), decodedViews.resize(viewsDecoded.size()); }
        ByteBuffer& out = decodedViews[std::size_t(index)];
        if (viewsDecoded[std::size_t(index)]) { return out; }
        viewsDecoded[std::size_t(index)] = true;
        const std::string name = "compressed buffer view " + std::to_string(index);
        const ByteBuffer* buffer = Buffer(mo["buffer"].Int(-1));
        const std::size_t offset = mo["byteOffset"].Unsigned(), length = mo["byteLength"].Unsigned();
        const std::size_t stride = mo["byteStride"].Unsigned(), count = mo["count"].Unsigned();
        const std::string_view mode = mo["mode"].String(""), filter = mo["filter"].String("NONE");
        if (!buffer || offset > buffer->size() || length > buffer->size() - offset) { Fail(name + " is out of range"); return {}; }
        if (stride == 0 || stride > 256 || count > (std::size_t(1) << 28) / stride) { Fail(name + ": bad count or byteStride"); return {}; }
        out.resize(count * stride);
        const auto* src = reinterpret_cast<const unsigned char*>(buffer->data() + offset);
        int rc = -1;
        if (mode == "ATTRIBUTES" && stride % 4 == 0) { rc = meshopt_decodeVertexBuffer(out.data(), count, stride, src, length); }
        else if (mode == "TRIANGLES" && (stride == 2 || stride == 4) && count % 3 == 0) { rc = meshopt_decodeIndexBuffer(out.data(), count, stride, src, length); }
        else if (mode == "INDICES" && (stride == 2 || stride == 4)) { rc = meshopt_decodeIndexSequence(out.data(), count, stride, src, length); }
        if (rc != 0) { out.clear(); Fail(name + ": cannot decode (mode " + std::string(mode) + ")"); return {}; }
        if (filter == "OCTAHEDRAL" && (stride == 4 || stride == 8)) { meshopt_decodeFilterOct(out.data(), count, stride); }
        else if (filter == "QUATERNION" && stride == 8) { meshopt_decodeFilterQuat(out.data(), count, stride); }
        else if (filter == "EXPONENTIAL" && stride % 4 == 0) { meshopt_decodeFilterExp(out.data(), count, stride); }
        else if (filter == "COLOR" && (stride == 4 || stride == 8)) { meshopt_decodeFilterColor(out.data(), count, stride); }
        else if (filter != "NONE") { out.clear(); Fail(name + ": unsupported filter " + std::string(filter)); return {}; }
        return out;
    }

    /// KHR_draco_mesh_compression: decodes the primitive's stream and stands its results in for the accessors it
    /// names (attributes, and indices), so the usual reading below takes them.
    bool Draco(const Json& jp, const Json& dr) {
        const auto view = View(dr["bufferView"].Int(-1));
        if (!error.empty()) { return false; }
        std::vector<detail::DracoAttribute> attrs;
        std::vector<int> accessors;
        for (const auto& [name, id] : dr["attributes"].Members()) {
            const int acc = jp["attributes"][name].Int(-1);
            const Json& a = doc["accessors"][std::size_t(acc)];
            if (acc < 0 || a.IsNull()) { continue; } // (a Draco attribute the primitive does not use)
            detail::DracoAttribute d;
            d.uniqueId = id.Int(-1), d.components = ComponentCount(a["type"].String("")), d.normalized = a["normalized"].Bool();
            attrs.push_back(std::move(d)), accessors.push_back(acc);
        }
        std::vector<std::uint32_t> indices;
        std::size_t points = 0;
        std::string why;
        if (!detail::DecodeDraco(view, attrs, indices, points, why)) { return Fail(why); }
        for (std::size_t i = 0; i < attrs.size(); ++i) {
            decodedAccessors[accessors[i]] = {std::move(attrs[i].values), std::move(attrs[i].ints), attrs[i].components, points};
        }
        if (const int ia = jp["indices"].Int(-1); ia >= 0) {
            std::vector<float> f(indices.begin(), indices.end());
            decodedAccessors[ia] = {std::move(f), std::move(indices), 1, 0};
            decodedAccessors[ia].count = decodedAccessors[ia].ints.size();
        }
        return true;
    }

    static int ComponentCount(std::string_view type) {
        if (type == "SCALAR") { return 1; }
        if (type == "VEC2") { return 2; }
        if (type == "VEC3") { return 3; }
        if (type == "VEC4" || type == "MAT2") { return 4; }
        if (type == "MAT3") { return 9; }
        if (type == "MAT4") { return 16; }
        return 0;
    }
    static std::size_t ComponentSize(int type) {
        switch (type) {
        case 5120: case 5121: return 1;
        case 5122: case 5123: return 2;
        case 5125: case 5126: return 4;
        default: return 0;
        }
    }
    static float ReadComponent(const std::byte* p, int type, bool normalized) {
        switch (type) {
        case 5126: { float f; std::memcpy(&f, p, 4); return f; }
        case 5121: { const auto v = std::uint8_t(*p); return normalized ? float(v) / 255.0f : float(v); }
        case 5120: { const auto v = std::int8_t(*p); return normalized ? std::max(float(v) / 127.0f, -1.0f) : float(v); }
        case 5123: { std::uint16_t v; std::memcpy(&v, p, 2); return normalized ? float(v) / 65535.0f : float(v); }
        case 5122: { std::int16_t v; std::memcpy(&v, p, 2); return normalized ? std::max(float(v) / 32767.0f, -1.0f) : float(v); }
        case 5125: { std::uint32_t v; std::memcpy(&v, p, 4); return float(v); }
        default: return 0.0f;
        }
    }

    /// Any accessor as floats (count * components), with sparse substitution. Integers are exact up to 2^24,
    /// which covers every index buffer we could upload in one draw.
    bool Accessor(int index, std::vector<float>& out, int& components, std::size_t& count, std::vector<std::uint32_t>* exactInts = nullptr) {
        const Json& a = doc["accessors"][std::size_t(index)];
        if (index < 0 || a.IsNull()) { return Fail("bad accessor " + std::to_string(index)); }
        if (const auto d = decodedAccessors.find(index); d != decodedAccessors.end()) {
            out = d->second.values, components = d->second.components, count = d->second.count;
            if (exactInts) { *exactInts = d->second.ints; }
            return true;
        }
        components = ComponentCount(a["type"].String(""));
        const int type = a["componentType"].Int();
        const std::size_t size = ComponentSize(type);
        count = a["count"].Unsigned();
        const bool normalized = a["normalized"].Bool();
        if (!components || !size) { return Fail("accessor " + std::to_string(index) + ": unknown type"); }
        if (count > (1u << 28) || std::uint64_t(count) * std::uint64_t(components) > (1u << 28)) { return Fail("accessor " + std::to_string(index) + ": too many elements"); }
        out.assign(count * std::size_t(components), 0.0f);
        if (exactInts) { exactInts->assign(count * std::size_t(components), 0); }
        auto readInto = [&](std::span<const std::byte> data, std::size_t stride, std::size_t offset, std::size_t n, auto&& place) -> bool {
            // Matrices of 1- and 2-byte components pad each column to 4 bytes (spec 3.6.2.4); not supported: rare.
            const std::size_t element = size * std::size_t(components);
            if (!stride) { stride = element; }
            // 64-bit and a stride cap (spec: <= 252) so a hostile file cannot wrap the bound (size_t is 32-bit on the web).
            if (stride > 256 || offset > data.size()) { return Fail("accessor " + std::to_string(index) + ": bad stride or offset"); }
            if (n && std::uint64_t(offset) + std::uint64_t(n - 1) * stride + element > data.size()) { return Fail("accessor " + std::to_string(index) + " reads past its view"); }
            for (std::size_t i = 0; i < n; ++i) {
                const std::byte* p = data.data() + offset + i * stride;
                for (int c = 0; c < components; ++c) { place(i, c, p + std::size_t(c) * size); }
            }
            return true;
        };
        if (a.Has("bufferView")) {
            std::size_t stride = 0;
            const auto view = View(a["bufferView"].Int(-1), &stride);
            if (!error.empty()) { return false; }
            if (!readInto(view, stride, a["byteOffset"].Unsigned(), count, [&](std::size_t i, int c, const std::byte* p) {
                    out[i * std::size_t(components) + std::size_t(c)] = ReadComponent(p, type, normalized);
                    if (exactInts) {
                        std::uint32_t v = 0;
                        std::memcpy(&v, p, size);
                        (*exactInts)[i * std::size_t(components) + std::size_t(c)] = v;
                    }
                })) {
                return false;
            }
        }
        if (const Json& sparse = a["sparse"]; !sparse.IsNull()) {
            const std::size_t n = sparse["count"].Unsigned();
            const Json& idx = sparse["indices"];
            const Json& val = sparse["values"];
            const int idxType = idx["componentType"].Int();
            const auto idxView = View(idx["bufferView"].Int(-1));
            const auto valView = View(val["bufferView"].Int(-1));
            if (!error.empty()) { return false; }
            if (n > count) { return Fail("accessor " + std::to_string(index) + ": more sparse values than elements"); }
            std::vector<std::uint32_t> targets(n);
            const std::size_t idxSize = ComponentSize(idxType), idxOffset = idx["byteOffset"].Unsigned();
            if (!idxSize || std::uint64_t(idxOffset) + std::uint64_t(n) * idxSize > idxView.size()) { return Fail("accessor " + std::to_string(index) + ": bad sparse indices"); }
            for (std::size_t i = 0; i < n; ++i) {
                std::uint32_t v = 0;
                std::memcpy(&v, idxView.data() + idxOffset + i * idxSize, idxSize);
                if (v >= count) { return Fail("accessor " + std::to_string(index) + ": sparse index out of range"); }
                targets[i] = v;
            }
            if (!readInto(valView, 0, val["byteOffset"].Unsigned(), n, [&](std::size_t i, int c, const std::byte* p) {
                    out[targets[i] * std::size_t(components) + std::size_t(c)] = ReadComponent(p, type, normalized);
                    if (exactInts) {
                        std::uint32_t v = 0;
                        std::memcpy(&v, p, size);
                        (*exactInts)[targets[i] * std::size_t(components) + std::size_t(c)] = v;
                    }
                })) {
                return false;
            }
        }
        return true;
    }

    template <typename T, int N>
    bool Attribute(const Json& attributes, std::string_view name, std::vector<T>& out, std::size_t expected) {
        if (!attributes.Has(name)) { return true; }
        std::vector<float> data;
        int components = 0;
        std::size_t count = 0;
        if (!Accessor(attributes[name].Int(-1), data, components, count)) { return false; }
        if (expected != std::size_t(-1) && count != expected) { return Fail(std::string(name) + " has a different count from POSITION"); }
        if (components < N - (N == 4 && name.starts_with("COLOR") ? 1 : 0) || components > N) { return Fail(std::string(name) + ": unexpected type"); }
        out.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            float v[4] = {0, 0, 0, 1};
            for (int c = 0; c < components; ++c) { v[c] = data[i * std::size_t(components) + std::size_t(c)]; }
            if constexpr (N == 2) { out[i] = T{v[0], v[1]}; }
            else if constexpr (N == 3) { out[i] = T{v[0], v[1], v[2]}; }
            else { out[i] = T{v[0], v[1], v[2], v[3]}; }
        }
        return true;
    }

    bool Primitives(const Json& jm, Mesh& mesh) {
        for (const Json& jp : jm["primitives"].Items()) {
            const int mode = jp["mode"].Int(4);
            decodedAccessors.clear();
            if (const Json& dr = jp["extensions"]["KHR_draco_mesh_compression"]; !dr.IsNull() && !Draco(jp, dr)) { return false; }
            Primitive p;
            const Json& attrs = jp["attributes"];
            if (!attrs.Has("POSITION")) { Warn("a primitive without POSITION was skipped"); continue; }
            if (!Attribute<Vec3, 3>(attrs, "POSITION", p.positions, std::size_t(-1))) { return false; }
            const std::size_t n = p.positions.size();
            if (!Attribute<Vec3, 3>(attrs, "NORMAL", p.normals, n) || !Attribute<Vec4, 4>(attrs, "TANGENT", p.tangents, n) ||
                !Attribute<Vec2, 2>(attrs, "TEXCOORD_0", p.uv0, n) || !Attribute<Vec2, 2>(attrs, "TEXCOORD_1", p.uv1, n) ||
                !Attribute<Vec4, 4>(attrs, "COLOR_0", p.colors, n) || !Attribute<Vec4, 4>(attrs, "WEIGHTS_0", p.weights, n)) {
                return false;
            }
            if (attrs.Has("JOINTS_0")) {
                std::vector<float> data;
                std::vector<std::uint32_t> ints;
                int components = 0;
                std::size_t count = 0;
                if (!Accessor(attrs["JOINTS_0"].Int(-1), data, components, count, &ints)) { return false; }
                if (count != n || components != 4) { return Fail("JOINTS_0 must be VEC4 with POSITION's count"); }
                p.joints.resize(n);
                for (std::size_t i = 0; i < n; ++i) {
                    for (int c = 0; c < 4; ++c) { p.joints[i][std::size_t(c)] = std::uint16_t(ints[i * 4 + std::size_t(c)]); }
                }
            }
            if (attrs.Has("JOINTS_1") || attrs.Has("WEIGHTS_1")) { Warn("only 4 joint influences per vertex are used"); }
            for (const Json& jt : jp["targets"].Items()) {
                MorphTarget t;
                if (!Attribute<Vec3, 3>(jt, "POSITION", t.positions, n) || !Attribute<Vec3, 3>(jt, "NORMAL", t.normals, n)) { return false; }
                if (t.positions.empty()) { t.positions.resize(n); }
                if (jt.Has("TANGENT")) { Warn("morph target tangents are ignored"); }
                p.targets.push_back(std::move(t));
            }
            // Weights must sum to 1; exporters often leave rounding error.
            for (Vec4& w : p.weights) {
                const float s = w.x + w.y + w.z + w.w;
                if (s > 1e-6f) { w = w * (1.0f / s); }
            }
            std::vector<std::uint32_t> indices;
            if (jp.Has("indices")) {
                std::vector<float> data;
                int components = 0;
                std::size_t count = 0;
                if (!Accessor(jp["indices"].Int(-1), data, components, count, &indices)) { return false; }
                if (components != 1) { return Fail("indices must be SCALAR"); }
                for (std::uint32_t i : indices) {
                    if (i >= n) { return Fail("an index is out of range"); }
                }
            } else {
                indices.resize(n);
                for (std::size_t i = 0; i < n; ++i) { indices[i] = std::uint32_t(i); }
            }
            if (mode == 0) { // points
                p.topology = Primitive::Topology::Points, p.indices = std::move(indices);
            } else if (mode == 1) { // lines
                p.topology = Primitive::Topology::Lines, p.indices = std::move(indices);
                p.indices.resize(p.indices.size() / 2 * 2);
            } else if (mode == 2 || mode == 3) { // line loop / strip: as a line list
                p.topology = Primitive::Topology::Lines;
                for (std::size_t i = 1; i < indices.size(); ++i) { p.indices.insert(p.indices.end(), {indices[i - 1], indices[i]}); }
                if (mode == 2 && indices.size() > 2) { p.indices.insert(p.indices.end(), {indices.back(), indices.front()}); }
            } else if (mode == 4) {
                p.indices = std::move(indices);
                p.indices.resize(p.indices.size() / 3 * 3);
            } else if (mode == 5) { // strip: alternate winding
                for (std::size_t i = 2; i < indices.size(); ++i) {
                    const bool odd = i % 2;
                    p.indices.insert(p.indices.end(), {indices[i - 2 + odd], indices[i - 1 - odd], indices[i]});
                }
            } else if (mode == 6) { // fan
                for (std::size_t i = 2; i < indices.size(); ++i) { p.indices.insert(p.indices.end(), {indices[0], indices[i - 1], indices[i]}); }
            } else {
                Warn("unknown primitive mode " + std::to_string(mode));
                continue;
            }
            p.material = jp["material"].Int(-1);
            for (const Json& mp : jp["extensions"]["KHR_materials_variants"]["mappings"].Items()) {
                const int mat = mp["material"].Int(-1);
                if (mat < 0 || mat >= int(doc["materials"].Size())) { Warn("a material variant refers to a missing material"); continue; }
                for (const Json& v : mp["variants"].Items()) {
                    if (v.Int(-1) >= 0 && v.Int(-1) < int(doc["extensions"]["KHR_materials_variants"]["variants"].Size())) { p.variants.emplace_back(v.Int(), mat); }
                }
            }
            if (p.material >= int(doc["materials"].Size())) { return Fail("bad material index"); }
            for (const Vec3& v : p.positions) { p.bounds.Add(v); }
            mesh.primitives.push_back(std::move(p));
        }
        return true;
    }

    static TextureRef ReadTextureRef(const Json& j, std::string_view scaleKey = "scale") {
        TextureRef t;
        if (j.IsNull()) { return t; }
        t.texture = j["index"].Int(-1);
        t.uvSet = j["texCoord"].Int(0);
        t.scale = j[scaleKey].Float(1.0);
        if (const Json& x = j["extensions"]["KHR_texture_transform"]; !x.IsNull()) {
            t.transformed = true;
            if (const Json& o = x["offset"]; o.Size() == 2) { t.offset = {o[0].Float(), o[1].Float()}; }
            if (const Json& s = x["scale"]; s.Size() == 2) { t.uvScale = {s[0].Float(), s[1].Float()}; }
            t.rotation = x["rotation"].Float(0.0);
            if (x.Has("texCoord")) { t.uvSet = x["texCoord"].Int(t.uvSet); }
        }
        return t;
    }

    bool Materials() {
        for (const Json& jm : doc["materials"].Items()) {
            Material m;
            m.name = jm["name"].String();
            const Json& pbr = jm["pbrMetallicRoughness"];
            if (const Json& f = pbr["baseColorFactor"]; f.Size() == 4) { m.baseColor = {f[0].Float(), f[1].Float(), f[2].Float(), f[3].Float()}; }
            m.metallic = pbr["metallicFactor"].Float(1.0);
            m.roughness = pbr["roughnessFactor"].Float(1.0);
            m.baseColorTexture = ReadTextureRef(pbr["baseColorTexture"]);
            m.metallicRoughnessTexture = ReadTextureRef(pbr["metallicRoughnessTexture"]);
            m.normalTexture = ReadTextureRef(jm["normalTexture"]);
            m.occlusionTexture = ReadTextureRef(jm["occlusionTexture"], "strength");
            m.emissiveTexture = ReadTextureRef(jm["emissiveTexture"]);
            if (const Json& e = jm["emissiveFactor"]; e.Size() == 3) { m.emissive = {e[0].Float(), e[1].Float(), e[2].Float()}; }
            const Json& ext = jm["extensions"];
            if (ext.Has("KHR_materials_emissive_strength")) {
                m.emissiveStrength = ext["KHR_materials_emissive_strength"]["emissiveStrength"].Float(1.0);
                m.emissive *= m.emissiveStrength;
            }
            m.unlit = ext.Has("KHR_materials_unlit");
            auto vec3 = [](const Json& j, Vec3 fallback) { return j.Size() == 3 ? Vec3{j[0].Float(), j[1].Float(), j[2].Float()} : fallback; };
            if (const Json& sg = ext["KHR_materials_pbrSpecularGlossiness"]; !sg.IsNull()) { // converted to metallic-roughness
                if (const Json& d = sg["diffuseFactor"]; d.Size() == 4) { m.baseColor = {d[0].Float(), d[1].Float(), d[2].Float(), d[3].Float()}; }
                else { m.baseColor = {1, 1, 1, 1}; }
                m.baseColorTexture = ReadTextureRef(sg["diffuseTexture"]);
                m.specularGlossiness = true, m.diffuseFactor = m.baseColor;
                m.specularFactor = vec3(sg["specularFactor"], {1, 1, 1}), m.glossiness = float(sg["glossinessFactor"].Float(1.0));
                m.specularGlossinessTexture = ReadTextureRef(sg["specularGlossinessTexture"]);
                const SpecGlossToMetalRough mr = ConvertSpecGloss({m.baseColor.x, m.baseColor.y, m.baseColor.z}, m.specularFactor, m.glossiness);
                m.baseColor = {mr.baseColor.x, mr.baseColor.y, mr.baseColor.z, m.baseColor.w}, m.metallic = mr.metallic, m.roughness = mr.roughness;
                m.metallicRoughnessTexture = {};
            }
            PbrExtensions& x = m.ext;
            if (const Json& e = ext["KHR_materials_clearcoat"]; !e.IsNull()) { x.clearcoat = e["clearcoatFactor"].Float(0.0), x.clearcoatRoughness = e["clearcoatRoughnessFactor"].Float(0.0); }
            if (const Json& e = ext["KHR_materials_sheen"]; !e.IsNull()) { x.sheenColor = vec3(e["sheenColorFactor"], {0, 0, 0}), x.sheenRoughness = e["sheenRoughnessFactor"].Float(0.0); }
            if (const Json& e = ext["KHR_materials_specular"]; !e.IsNull()) { x.specular = e["specularFactor"].Float(1.0), x.specularColor = vec3(e["specularColorFactor"], {1, 1, 1}); }
            if (const Json& e = ext["KHR_materials_ior"]; !e.IsNull()) { x.ior = e["ior"].Float(1.5); }
            if (const Json& e = ext["KHR_materials_transmission"]; !e.IsNull()) { x.transmission = e["transmissionFactor"].Float(0.0); }
            if (const Json& e = ext["KHR_materials_volume"]; !e.IsNull()) {
                x.thickness = e["thicknessFactor"].Float(0.0), x.attenuationDistance = e["attenuationDistance"].Float(0.0);
                x.attenuationColor = vec3(e["attenuationColor"], {1, 1, 1});
            }
            if (const Json& e = ext["KHR_materials_diffuse_transmission"]; !e.IsNull()) {
                x.diffuseTransmission = e["diffuseTransmissionFactor"].Float(0.0), x.diffuseTransmissionColor = vec3(e["diffuseTransmissionColorFactor"], {1, 1, 1});
            }
            Material::ExtensionTextures& xt = m.extTextures;
            xt.clearcoat = ReadTextureRef(ext["KHR_materials_clearcoat"]["clearcoatTexture"]);
            xt.clearcoatRoughness = ReadTextureRef(ext["KHR_materials_clearcoat"]["clearcoatRoughnessTexture"]);
            xt.clearcoatNormal = ReadTextureRef(ext["KHR_materials_clearcoat"]["clearcoatNormalTexture"]);
            xt.sheenColor = ReadTextureRef(ext["KHR_materials_sheen"]["sheenColorTexture"]);
            xt.sheenRoughness = ReadTextureRef(ext["KHR_materials_sheen"]["sheenRoughnessTexture"]);
            xt.specular = ReadTextureRef(ext["KHR_materials_specular"]["specularTexture"]);
            xt.specularColor = ReadTextureRef(ext["KHR_materials_specular"]["specularColorTexture"]);
            xt.transmission = ReadTextureRef(ext["KHR_materials_transmission"]["transmissionTexture"]);
            xt.thickness = ReadTextureRef(ext["KHR_materials_volume"]["thicknessTexture"]);
            static constexpr std::string_view kDrawn[] = {"KHR_materials_emissive_strength", "KHR_materials_unlit", "KHR_materials_pbrSpecularGlossiness", "KHR_materials_clearcoat", "KHR_materials_sheen",
                                                          "KHR_materials_specular", "KHR_materials_ior", "KHR_materials_transmission", "KHR_materials_volume",
                                                          "KHR_materials_diffuse_transmission"};
            for (const auto& [name, value] : ext.Members()) {
                if (std::find(std::begin(kDrawn), std::end(kDrawn), name) == std::end(kDrawn)) { Warn("material extension " + name + " is approximated"); continue; }
                for (const auto& [field, v] : value.Members()) { // factors and textures are drawn, except these
                    if (field == "diffuseTransmissionTexture" || field == "diffuseTransmissionColorTexture") { Warn("material extension " + name + ": " + field + " is not read yet (its factor is)"); }
                }
            }
            const std::string_view alpha = jm["alphaMode"].String("OPAQUE");
            m.alphaMode = alpha == "MASK" ? Material::Alpha::Mask : alpha == "BLEND" ? Material::Alpha::Blend : Material::Alpha::Opaque;
            m.alphaCutoff = jm["alphaCutoff"].Float(0.5);
            m.doubleSided = jm["doubleSided"].Bool();
            model.materials.push_back(std::move(m));
        }
        return true;
    }

    bool Images() {
        for (const Json& js : doc["samplers"].Items()) {
            Sampler s;
            const auto wrap = [](int v) { return v == 33071 ? Sampler::Wrap::ClampToEdge : v == 33648 ? Sampler::Wrap::MirroredRepeat : Sampler::Wrap::Repeat; };
            s.magFilter = js["magFilter"].Int(9729) == 9728 ? Sampler::Filter::Nearest : Sampler::Filter::Linear;
            const int minFilter = js["minFilter"].Int(9987);
            s.minFilter = minFilter == 9728 || minFilter == 9984 || minFilter == 9986 ? Sampler::Filter::Nearest : Sampler::Filter::Linear;
            s.mipmaps = minFilter != 9728 && minFilter != 9729;
            s.wrapS = wrap(js["wrapS"].Int(10497)), s.wrapT = wrap(js["wrapT"].Int(10497));
            model.samplers.push_back(s);
        }
        for (const Json& jt : doc["textures"].Items()) {
            Texture t;
            t.image = jt["source"].Int(-1);
            t.sampler = jt["sampler"].Int(-1);
            for (const auto& [name, value] : jt["extensions"].Members()) { // the extension's image first, the core one as the fallback
                if (!value.Has("source")) { continue; }
                if (t.image >= 0 && t.fallbackImage < 0) { t.fallbackImage = t.image; }
                t.image = value["source"].Int(-1);
            }
            model.textures.push_back(t);
        }
        for (const Json& ji : doc["images"].Items()) {
            Image img;
            img.name = ji["name"].String();
            img.mimeType = ji["mimeType"].String();
            const std::string_view uri = ji["uri"].String("");
            if (ji.Has("bufferView")) {
                const auto view = View(ji["bufferView"].Int(-1));
                if (!error.empty()) { return false; }
                img.bytes.assign(view.begin(), view.end());
            } else if (uri.starts_with("data:")) {
                const auto comma = uri.find(',');
                auto decoded = comma == std::string_view::npos ? std::nullopt : DecodeBase64(uri.substr(comma + 1));
                if (!decoded) { return Fail("image: bad data URI"); }
                img.bytes = std::move(*decoded);
            } else if (!uri.empty()) {
                img.uri = PercentDecode(uri);
                if (auto file = readFile ? readFile(img.uri) : std::nullopt) { img.bytes = std::move(*file); }
                else { Warn("image not found: " + img.uri); }
            }
            model.images.push_back(std::move(img));
        }
        return true;
    }

    bool Nodes() {
        const std::size_t count = doc["nodes"].Size();
        model.nodes.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            const Json& jn = doc["nodes"][i];
            Node& n = model.nodes[i];
            n.name = jn["name"].String();
            n.mesh = jn["mesh"].Int(-1), n.skin = jn["skin"].Int(-1), n.camera = jn["camera"].Int(-1);
            n.light = jn["extensions"]["KHR_lights_punctual"]["light"].Int(-1);
            if (n.light >= int(model.lights.size())) { n.light = -1, Warn("a node refers to a missing light"); }
            for (const Json& w : jn["weights"].Items()) { n.weights.push_back(w.Float()); }
            if (n.mesh >= int(model.meshes.size()) || n.skin >= int(doc["skins"].Size()) || n.camera >= int(doc["cameras"].Size())) {
                return Fail("node " + std::to_string(i) + " refers to a missing mesh, skin or camera");
            }
            if (const Json& gi = jn["extensions"]["EXT_mesh_gpu_instancing"]["attributes"]; !gi.IsNull() && n.mesh >= 0) {
                std::vector<float> v[3];
                std::size_t count = 0;
                const char* names[3] = {"TRANSLATION", "ROTATION", "SCALE"};
                for (int k = 0; k < 3; ++k) {
                    if (!gi.Has(names[k])) { continue; }
                    int comps = 0;
                    std::size_t c = 0;
                    if (!Accessor(gi[names[k]].Int(-1), v[k], comps, c) || comps != (k == 1 ? 4 : 3) || (count && c != count)) {
                        return Fail("node " + std::to_string(i) + ": bad EXT_mesh_gpu_instancing " + names[k]);
                    }
                    count = c;
                }
                if (count > (1u << 24)) { return Fail("node " + std::to_string(i) + ": too many instances"); }
                n.instances.reserve(count);
                for (std::size_t k = 0; k < count; ++k) {
                    const Vec3 t = v[0].empty() ? Vec3{} : Vec3{v[0][k * 3], v[0][k * 3 + 1], v[0][k * 3 + 2]};
                    const Quat r = v[1].empty() ? Quat{} : Quat{v[1][k * 4], v[1][k * 4 + 1], v[1][k * 4 + 2], v[1][k * 4 + 3]};
                    const Vec3 s = v[2].empty() ? Vec3{1, 1, 1} : Vec3{v[2][k * 3], v[2][k * 3 + 1], v[2][k * 3 + 2]};
                    n.instances.push_back(Mat4::Trs(t, r, s));
                }
            }
            if (n.mesh >= 0 && n.weights.empty()) { // the mesh's defaults, else zeros for each target
                const Mesh& mesh = model.meshes[std::size_t(n.mesh)];
                n.weights = mesh.weights;
                if (n.weights.empty() && !mesh.primitives.empty()) { n.weights.assign(mesh.primitives[0].targets.size(), 0.0f); }
            }
            if (const Json& m = jn["matrix"]; m.Size() == 16) {
                // Decompose (glTF forbids matrix on animated nodes, so TRS is only needed for consistency).
                Mat4 mat;
                for (int k = 0; k < 16; ++k) { (&mat.m[0][0])[k] = m[std::size_t(k)].Float(); }
                SetMatrix(n, mat);
            } else {
                if (const Json& t = jn["translation"]; t.Size() == 3) { n.translation = {t[0].Float(), t[1].Float(), t[2].Float()}; }
                if (const Json& r = jn["rotation"]; r.Size() == 4) { n.rotation = Quat{r[0].Float(), r[1].Float(), r[2].Float(), r[3].Float()}.Normalized(); }
                if (const Json& s = jn["scale"]; s.Size() == 3) { n.scale = {s[0].Float(), s[1].Float(), s[2].Float()}; }
            }
            for (const Json& c : jn["children"].Items()) {
                const int child = c.Int(-1);
                if (child < 0 || std::size_t(child) >= count || child == int(i)) { return Fail("node " + std::to_string(i) + " has a bad child"); }
                n.children.push_back(child);
            }
        }
        for (std::size_t i = 0; i < count; ++i) {
            for (int c : model.nodes[i].children) {
                if (model.nodes[std::size_t(c)].parent >= 0) { return Fail("node " + std::to_string(c) + " has two parents"); }
                model.nodes[std::size_t(c)].parent = int(i);
            }
        }
        // A cycle would leave every node in it with a parent: walk up from each node with a step limit.
        for (std::size_t i = 0; i < count; ++i) {
            int p = model.nodes[i].parent;
            for (std::size_t steps = 0; p >= 0; ++steps) {
                if (steps > count) { return Fail("the node hierarchy has a cycle"); }
                p = model.nodes[std::size_t(p)].parent;
            }
        }
        // Default scene roots (or every parentless node when there is no scene).
        const Json& scenes = doc["scenes"];
        const Json& scene = scenes[std::size_t(doc["scene"].Int(0))];
        if (!scene.IsNull()) {
            for (const Json& r : scene["nodes"].Items()) {
                const int root = r.Int(-1);
                if (root < 0 || std::size_t(root) >= count) { return Fail("the scene lists a missing node"); }
                model.roots.push_back(root);
            }
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                if (model.nodes[i].parent < 0) { model.roots.push_back(int(i)); }
            }
        }
        return true;
    }

    bool Skins() {
        for (const Json& js : doc["skins"].Items()) {
            Skin s;
            s.name = js["name"].String();
            s.skeleton = js["skeleton"].Int(-1);
            for (const Json& j : js["joints"].Items()) {
                const int node = j.Int(-1);
                if (node < 0 || std::size_t(node) >= model.nodes.size()) { return Fail("a skin lists a missing joint"); }
                s.joints.push_back(node);
            }
            s.inverseBind.assign(s.joints.size(), Mat4{});
            if (js.Has("inverseBindMatrices")) {
                std::vector<float> data;
                int components = 0;
                std::size_t count = 0;
                if (!Accessor(js["inverseBindMatrices"].Int(-1), data, components, count)) { return false; }
                if (components != 16 || count < s.joints.size()) { return Fail("inverseBindMatrices must be MAT4, one per joint"); }
                for (std::size_t i = 0; i < s.joints.size(); ++i) { std::memcpy(&s.inverseBind[i].m[0][0], &data[i * 16], 64); }
            }
            model.skins.push_back(std::move(s));
        }
        return true;
    }

    bool Cameras() {
        for (const Json& jc : doc["cameras"].Items()) {
            Camera c;
            c.name = jc["name"].String();
            c.perspective = jc["type"].String("perspective") == "perspective";
            const Json& p = c.perspective ? jc["perspective"] : jc["orthographic"];
            c.yfov = p["yfov"].Float(0.8), c.aspect = p["aspectRatio"].Float(0.0);
            c.znear = p["znear"].Float(0.1), c.zfar = p["zfar"].Float(c.perspective ? 1e6 : 1000.0);
            c.xmag = p["xmag"].Float(1.0), c.ymag = p["ymag"].Float(1.0);
            model.cameras.push_back(c);
        }
        return true;
    }

    bool Animations() {
        for (const Json& ja : doc["animations"].Items()) {
            Animation anim;
            anim.name = ja["name"].String();
            for (const Json& js : ja["samplers"].Items()) {
                AnimationSampler s;
                const std::string_view interp = js["interpolation"].String("LINEAR");
                s.interpolation = interp == "STEP" ? AnimationSampler::Interpolation::Step
                                : interp == "CUBICSPLINE" ? AnimationSampler::Interpolation::CubicSpline : AnimationSampler::Interpolation::Linear;
                int components = 0;
                std::size_t count = 0, valueCount = 0;
                if (!Accessor(js["input"].Int(-1), s.times, components, count)) { return false; }
                if (components != 1) { return Fail("animation input must be SCALAR"); }
                if (!Accessor(js["output"].Int(-1), s.values, s.components, valueCount)) { return false; }
                const std::size_t perKey = s.interpolation == AnimationSampler::Interpolation::CubicSpline ? 3 : 1;
                if (count == 0 || valueCount % (count * perKey) != 0) { return Fail("animation output does not match its input"); }
                s.components *= int(valueCount / (count * perKey)); // morph weights: several scalars per key
                for (std::size_t i = 1; i < s.times.size(); ++i) {
                    if (s.times[i] < s.times[i - 1]) { return Fail("animation times must increase"); }
                }
                anim.duration = std::max(anim.duration, s.times.back());
                anim.samplers.push_back(std::move(s));
            }
            for (const Json& jc : ja["channels"].Items()) {
                AnimationChannel c;
                c.sampler = jc["sampler"].Int(-1);
                c.node = jc["target"]["node"].Int(-1);
                std::string_view path = jc["target"]["path"].String("");
                if (c.sampler < 0 || std::size_t(c.sampler) >= anim.samplers.size()) { return Fail("an animation channel has a bad sampler"); }
                if (path == "pointer") { // KHR_animation_pointer: a JSON pointer into the document
                    if (!Pointer(jc["target"]["extensions"]["KHR_animation_pointer"]["pointer"].String(""), c, path)) { continue; }
                    if (c.index >= 0) {
                        const AnimationSampler& s = anim.samplers[std::size_t(c.sampler)];
                        const int need = c.path == AnimationChannel::Path::BaseColor ? 4 : c.path == AnimationChannel::Path::Emissive || c.path == AnimationChannel::Path::LightColor ? 3 : 1;
                        if (s.components != need) { Warn("an animation pointer has the wrong value type"); continue; }
                        anim.channels.push_back(c);
                        continue;
                    }
                }
                if (c.node < 0 || std::size_t(c.node) >= model.nodes.size()) { continue; } // allowed: targets from extensions
                if (path == "translation") { c.path = AnimationChannel::Path::Translation; }
                else if (path == "rotation") { c.path = AnimationChannel::Path::Rotation; }
                else if (path == "scale") { c.path = AnimationChannel::Path::Scale; }
                else if (path == "weights") { c.path = AnimationChannel::Path::Weights; }
                else { Warn("animation path " + std::string(path) + " is ignored"); continue; }
                const int need = c.path == AnimationChannel::Path::Rotation ? 4 : c.path == AnimationChannel::Path::Weights ? 0 : 3;
                if (need && anim.samplers[std::size_t(c.sampler)].components != need) { return Fail("an animation channel has the wrong value type"); }
                anim.channels.push_back(c);
            }
            model.animations.push_back(std::move(anim));
        }
        return true;
    }

    /// KHR_animation_pointer: maps a pointer to a channel. Node TRS / weights become the usual node paths (`path`
    /// set to their name); materials, lights and cameras set c.path and c.index. False (with a warning) otherwise.
    bool Pointer(std::string_view ptr, AnimationChannel& c, std::string_view& path) {
        auto segments = [&] {
            std::vector<std::string_view> s;
            for (std::size_t at = 1; at <= ptr.size();) {
                const std::size_t end = std::min(ptr.find('/', at), ptr.size());
                s.push_back(ptr.substr(at, end - at)), at = end + 1;
            }
            return s;
        }();
        auto number = [](std::string_view v) {
            int n = 0;
            if (v.empty() || v.size() > 7) { return -1; }
            for (char ch : v) {
                if (ch < '0' || ch > '9') { return -1; }
                n = n * 10 + (ch - '0');
            }
            return n;
        };
        using P = AnimationChannel::Path;
        auto set = [&](P p, int index, std::size_t limit) {
            if (index < 0 || std::size_t(index) >= limit) { return false; }
            c.path = p, c.index = index;
            return true;
        };
        const auto& s = segments;
        bool ok = false;
        if (s.size() == 3 && s[0] == "nodes") {
            c.node = number(s[1]), path = s[2];
            ok = c.node >= 0 && std::size_t(c.node) < model.nodes.size();
        } else if (s.size() >= 3 && s[0] == "materials") {
            const int m = number(s[1]);
            const std::size_t n = model.materials.size();
            if (s.size() == 4 && s[2] == "pbrMetallicRoughness") {
                ok = s[3] == "baseColorFactor" ? set(P::BaseColor, m, n) : s[3] == "metallicFactor" ? set(P::Metallic, m, n) : s[3] == "roughnessFactor" ? set(P::Roughness, m, n) : false;
            } else if (s.size() == 3) {
                ok = s[2] == "emissiveFactor" ? set(P::Emissive, m, n) : s[2] == "alphaCutoff" ? set(P::AlphaCutoff, m, n) : false;
            } else if (s.size() == 5 && s[2] == "extensions" && s[3] == "KHR_materials_emissive_strength" && s[4] == "emissiveStrength") {
                ok = set(P::EmissiveStrength, m, n);
            }
        } else if (s.size() >= 5 && s[0] == "extensions" && s[1] == "KHR_lights_punctual" && s[2] == "lights") {
            const int l = number(s[3]);
            const std::size_t n = model.lights.size();
            if (s.size() == 5) { ok = s[4] == "color" ? set(P::LightColor, l, n) : s[4] == "intensity" ? set(P::LightIntensity, l, n) : s[4] == "range" ? set(P::LightRange, l, n) : false; }
            else if (s.size() == 6 && s[4] == "spot") { ok = s[5] == "innerConeAngle" ? set(P::SpotInner, l, n) : s[5] == "outerConeAngle" ? set(P::SpotOuter, l, n) : false; }
        } else if (s.size() == 4 && s[0] == "cameras" && s[2] == "perspective" && s[3] == "yfov") {
            ok = set(P::CameraYfov, number(s[1]), model.cameras.size());
        }
        if (!ok) { Warn("animation pointer " + std::string(ptr) + " is ignored"); }
        return ok;
    }

    bool Run() {
        const Json& asset = doc["asset"];
        const std::string_view version = asset["version"].String("");
        if (!version.starts_with("2.")) { return Fail("not glTF 2.x (version '" + std::string(version) + "')"); }
        model.generator = asset["generator"].String();
        for (const Json& v : doc["extensions"]["KHR_materials_variants"]["variants"].Items()) { model.variants.emplace_back(v["name"].String()); }
        static constexpr std::string_view kSupported[] = {"KHR_materials_pbrSpecularGlossiness", "KHR_animation_pointer", "KHR_materials_variants", "KHR_draco_mesh_compression", "EXT_mesh_gpu_instancing", "EXT_meshopt_compression", "KHR_meshopt_compression", "KHR_mesh_quantization", "KHR_materials_emissive_strength", "KHR_materials_unlit",
                                                          "KHR_lights_punctual", "KHR_texture_transform",
                                                          "EXT_texture_webp", "EXT_texture_avif", "KHR_texture_basisu", "KHR_xmp_json_ld"}; // (WebP / AVIF where the system can, KTX2 / Basis always: decoded by IMediaCodecs; XMP: metadata only)
        // Material extensions drawn approximately (the metal-rough base of the material, a warning): a viewer shows
        // something close instead of refusing the file.
        static constexpr std::string_view kApproximated[] = {
            "KHR_materials_specular", "KHR_materials_sheen", "KHR_materials_clearcoat", "KHR_materials_iridescence", "KHR_materials_transmission",
            "KHR_materials_volume", "KHR_materials_ior", "KHR_materials_anisotropy", "KHR_materials_dispersion", "KHR_materials_diffuse_transmission",
            "KHR_node_visibility"};
        for (const Json& e : doc["extensionsRequired"].Items()) {
            if (std::find(std::begin(kApproximated), std::end(kApproximated), e.String()) != std::end(kApproximated)) {
                Warn("required extension " + e.String() + " is approximated");
            } else if (std::find(std::begin(kSupported), std::end(kSupported), e.String()) == std::end(kSupported)) {
                return Fail("requires the unsupported extension " + e.String());
            }
        }
        for (const Json& e : doc["extensionsUsed"].Items()) {
            if (std::find(std::begin(kSupported), std::end(kSupported), e.String()) == std::end(kSupported) &&
                std::find(std::begin(kApproximated), std::end(kApproximated), e.String()) == std::end(kApproximated)) { Warn("extension " + e.String() + " is not supported"); }
        }
        if (!Materials() || !Images()) { return false; }
        for (const Json& jm : doc["meshes"].Items()) {
            Mesh mesh;
            mesh.name = jm["name"].String();
            for (const Json& w : jm["weights"].Items()) { mesh.weights.push_back(w.Float()); }
            for (const Json& name : jm["extras"]["targetNames"].Items()) { mesh.targetNames.push_back(name.String()); }
            if (!Primitives(jm, mesh)) { return false; }
            model.meshes.push_back(std::move(mesh));
        }
        for (const Material& m : model.materials) {
            for (const TextureRef* t : {&m.baseColorTexture, &m.metallicRoughnessTexture, &m.normalTexture, &m.occlusionTexture, &m.emissiveTexture}) {
                if (t->texture >= int(model.textures.size())) { return Fail("material " + m.name + " uses a missing texture"); }
            }
        }
        for (const Texture& t : model.textures) {
            if (t.image >= int(model.images.size()) || t.fallbackImage >= int(model.images.size()) || t.sampler >= int(model.samplers.size())) { return Fail("a texture refers to a missing image or sampler"); }
        }
        BakeTextureTransforms();
        return Lights() && Nodes() && Skins() && Cameras() && Animations() && error.empty();
    }

    /// KHR_texture_transform, baked into each primitive's UVs: per UV set, the transform of the material's textures
    /// on that set (the base colour's when they differ: the renderers have one UV per set, not one per texture).
    void BakeTextureTransforms() {
        for (Mesh& mesh : model.meshes) {
            for (Primitive& p : mesh.primitives) {
                if (p.material < 0 || std::size_t(p.material) >= model.materials.size()) { continue; }
                const Material& m = model.materials[std::size_t(p.material)];
                for (int set = 0; set < 2; ++set) {
                    const TextureRef* chosen = nullptr;
                    bool differ = false;
                    for (const TextureRef* t : {&m.baseColorTexture, &m.metallicRoughnessTexture, &m.normalTexture, &m.occlusionTexture, &m.emissiveTexture}) {
                        if (t->texture < 0 || t->uvSet != set) { continue; }
                        if (!chosen) { chosen = t; continue; }
                        differ |= t->transformed != chosen->transformed || t->offset.x != chosen->offset.x || t->offset.y != chosen->offset.y ||
                                  t->uvScale.x != chosen->uvScale.x || t->uvScale.y != chosen->uvScale.y || t->rotation != chosen->rotation;
                    }
                    if (!chosen || !chosen->transformed) { continue; }
                    if (differ) { Warn("material " + m.name + ": textures with different KHR_texture_transform on one UV set (the base colour's is used)"); }
                    std::vector<Vec2>& uv = set == 0 ? p.uv0 : p.uv1;
                    const float c = std::cos(chosen->rotation), s = std::sin(chosen->rotation);
                    for (Vec2& t : uv) {
                        // KHR_texture_transform: uv' = R(rotation) * scale * uv + offset, R counter-clockwise
                        // in UV space: [[c, -s], [s, c]].
                        const float u = t.x * chosen->uvScale.x, v = t.y * chosen->uvScale.y;
                        t = {c * u - s * v + chosen->offset.x, s * u + c * v + chosen->offset.y};
                    }
                }
            }
        }
    }

    bool Lights() {
        for (const Json& jl : doc["extensions"]["KHR_lights_punctual"]["lights"].Items()) {
            Light l;
            l.name = jl["name"].String();
            const std::string_view type = jl["type"].String("point");
            l.type = type == "directional" ? Light::Type::Directional : type == "spot" ? Light::Type::Spot : Light::Type::Point;
            if (const Json& c = jl["color"]; c.Size() == 3) { l.color = {c[0].Float(), c[1].Float(), c[2].Float()}; }
            l.intensity = jl["intensity"].Float(1.0);
            l.range = jl["range"].Float(0.0);
            l.innerCone = jl["spot"]["innerConeAngle"].Float(0.0);
            l.outerCone = jl["spot"]["outerConeAngle"].Float(0.7853982);
            model.lights.push_back(std::move(l));
        }
        return true;
    }
};

} // namespace

bool Load(std::span<const std::byte> bytes, const FileReader& readFile, Model& out, std::string* error) {
    out = Model{};
    auto fail = [&](std::string message) {
        if (error) { *error = std::move(message); }
        out = Model{};
        return false;
    };
    std::string_view json;
    std::span<const std::byte> bin;
    if (bytes.size() >= 12 && std::memcmp(bytes.data(), "glTF", 4) == 0) {
        // GLB: 12-byte header, then chunks (length, type, data) padded to 4 bytes.
        if (ReadU32(bytes.data() + 4) != 2) { return fail("GLB version is not 2"); }
        const std::size_t total = std::min<std::size_t>(ReadU32(bytes.data() + 8), bytes.size());
        for (std::size_t pos = 12; pos + 8 <= total;) {
            const std::size_t length = ReadU32(bytes.data() + pos), type = ReadU32(bytes.data() + pos + 4);
            if (pos + 8 + length > total) { return fail("GLB chunk runs past the end of the file"); }
            const std::byte* data = bytes.data() + pos + 8;
            if (type == 0x4E4F534Au && json.empty()) { json = {reinterpret_cast<const char*>(data), length}; }
            else if (type == 0x004E4942u && bin.empty()) { bin = {data, length}; }
            pos += 8 + ((length + 3) & ~std::size_t(3));
        }
        if (json.empty()) { return fail("GLB has no JSON chunk"); }
    } else {
        json = {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
    std::string parseError;
    const Json doc = Json::Parse(json, &parseError);
    if (!parseError.empty()) { return fail("glTF JSON: " + parseError); }
    if (!doc.IsObject()) { return fail("glTF JSON is not an object"); }
    Loader loader{doc, readFile, bin, out, {}, {}, {}};
    if (!loader.Run()) { return fail(loader.error.empty() ? "glTF is invalid" : loader.error); }
    UpdateWorld(out);
    return true;
}

SpecGlossToMetalRough ConvertSpecGloss(Vec3 diffuse, Vec3 specular, float glossiness) {
    // The Khronos converter's method: metallic solved from the perceived brightness of diffuse and specular.
    constexpr float kDielectric = 0.04f, kEps = 1e-6f;
    auto brightness = [](Vec3 c) { return std::sqrt(0.299f * c.x * c.x + 0.587f * c.y * c.y + 0.114f * c.z * c.z); };
    const float oneMinusSpec = 1.0f - std::max(specular.x, std::max(specular.y, specular.z));
    const float d = brightness(diffuse), sp = brightness(specular);
    float metallic = 0.0f;
    if (sp >= kDielectric) {
        const float a = kDielectric, b = d * oneMinusSpec / (1.0f - kDielectric) + sp - 2.0f * kDielectric, c = kDielectric - sp;
        metallic = std::clamp((-b + std::sqrt(std::max(b * b - 4.0f * a * c, 0.0f))) / (2.0f * a), 0.0f, 1.0f);
    }
    const Vec3 fromDiffuse = diffuse * (oneMinusSpec / (1.0f - kDielectric) / std::max(1.0f - metallic, kEps));
    const Vec3 fromSpecular = (specular - Vec3{kDielectric, kDielectric, kDielectric} * (1.0f - metallic)) * (1.0f / std::max(metallic, kEps));
    const float t = metallic * metallic;
    auto mix = [&](float x, float y) { return std::clamp(x + (y - x) * t, 0.0f, 1.0f); };
    return {{mix(fromDiffuse.x, fromSpecular.x), mix(fromDiffuse.y, fromSpecular.y), mix(fromDiffuse.z, fromSpecular.z)}, metallic, std::clamp(1.0f - glossiness, 0.0f, 1.0f)};
}

void SetMatrix(Node& n, const Mat4& mat) {
    n.translation = mat.Translation();
    Vec3 cols[3];
    for (int c = 0; c < 3; ++c) { cols[c] = {mat.m[c][0], mat.m[c][1], mat.m[c][2]}; }
    n.scale = {cols[0].Length(), cols[1].Length(), cols[2].Length()};
    if (Dot(Cross(cols[0], cols[1]), cols[2]) < 0) { n.scale.x = -n.scale.x; } // mirrored
    const Vec3 x = cols[0] / (n.scale.x == 0 ? 1 : n.scale.x), y = cols[1] / (n.scale.y == 0 ? 1 : n.scale.y), z = cols[2] / (n.scale.z == 0 ? 1 : n.scale.z);
    n.rotation = QuatFromBasis(x, y, z);
}

void UpdateWorld(Model& model) {
    // (the allocating form: hot per-frame callers pass their own scratch to the overload below)
    std::vector<std::pair<int, Mat4>> stack;
    std::vector<char> done;
    UpdateWorld(model, stack, done);
}

void UpdateWorld(Model& model, std::vector<std::pair<int, Mat4>>& stack, std::vector<char>& done) {
    // Iterative from the roots (deep hierarchies cannot overflow the stack); `stack` / `done` are reused scratch.
    stack.clear();
    done.assign(model.nodes.size(), 0);
    auto visitFrom = [&](int root) {
        stack.push_back({root, Mat4{}});
        while (!stack.empty()) {
            const auto [index, parentWorld] = stack.back();
            stack.pop_back();
            Node& n = model.nodes[std::size_t(index)];
            n.world = parentWorld * Mat4::Trs(n.translation, n.rotation, n.scale);
            done[std::size_t(index)] = true;
            for (int c : n.children) { stack.push_back({c, n.world}); }
        }
    };
    for (int r : model.roots) { visitFrom(r); }
    for (std::size_t i = 0; i < model.nodes.size(); ++i) { // nodes outside the default scene
        if (!done[i] && model.nodes[i].parent < 0) { visitFrom(int(i)); }
    }
}

Aabb SceneBounds(const Model& model) {
    Aabb out;
    std::vector<int> stack(model.roots.begin(), model.roots.end());
    while (!stack.empty()) {
        const Node& n = model.nodes[std::size_t(stack.back())];
        stack.pop_back();
        if (n.mesh >= 0) {
            // Skinned meshes are drawn through their joints (the node's own transform is ignored, glTF 2.0 3.7.3): in the
            // bind pose that is joint world x inverse bind (the first joint's; rigid at bind time)
            Mat4 placed = n.world;
            if (n.skin >= 0 && std::size_t(n.skin) < model.skins.size()) {
                const Skin& skin = model.skins[std::size_t(n.skin)];
                if (!skin.joints.empty() && std::size_t(skin.joints[0]) < model.nodes.size()) {
                    placed = model.nodes[std::size_t(skin.joints[0])].world * (skin.inverseBind.empty() ? Mat4::Identity() : skin.inverseBind[0]);
                }
            }
            for (const Primitive& p : model.meshes[std::size_t(n.mesh)].primitives) { out.Add(p.bounds.Transformed(placed)); }
        }
        stack.insert(stack.end(), n.children.begin(), n.children.end());
    }
    return out;
}

namespace {
/// Cubic Hermite spline (glTF Appendix C): tangents are stored pre-multiplied by the key interval.
float Hermite(float p0, float m0, float p1, float m1, float t, float dt) {
    const float t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * p0 + (t3 - 2 * t2 + t) * dt * m0 + (-2 * t3 + 3 * t2) * p1 + (t3 - t2) * dt * m1;
}
} // namespace

void Animate(Model& model, const Animation& animation, float time, bool loop) {
    if (loop && animation.duration > 0) {
        time = std::fmod(time, animation.duration);
        if (time < 0) { time += animation.duration; }
    }
    float value[4];
    for (const AnimationChannel& c : animation.channels) {
        const AnimationSampler& s = animation.samplers[std::size_t(c.sampler)];
        if (s.times.empty()) { continue; }
        if (c.path == AnimationChannel::Path::Weights) { // one scalar per morph target (linear / step / cubic)
            std::vector<float>& w = model.nodes[std::size_t(c.node)].weights;
            const std::size_t m = std::size_t(s.components);
            w.resize(m);
            const bool cub = s.interpolation == AnimationSampler::Interpolation::CubicSpline;
            const std::size_t st = m * (cub ? 3 : 1), off = cub ? m : 0;
            const auto up = std::upper_bound(s.times.begin(), s.times.end(), time);
            const std::size_t k1 = up == s.times.end() ? s.times.size() - 1 : std::size_t(up - s.times.begin());
            const std::size_t k0 = up == s.times.begin() ? 0 : up == s.times.end() ? k1 : k1 - 1;
            const float dt = s.times[k1] - s.times[k0], t = dt > 0 ? (time - s.times[k0]) / dt : 0.0f;
            for (std::size_t i = 0; i < m && k1 * st + off + i < s.values.size(); ++i) {
                const float a = s.values[k0 * st + off + i], b = s.values[k1 * st + off + i];
                w[i] = s.interpolation == AnimationSampler::Interpolation::Step ? a : a + (b - a) * std::clamp(t, 0.0f, 1.0f);
            }
            continue;
        }
        const int n = s.components;
        const bool cubic = s.interpolation == AnimationSampler::Interpolation::CubicSpline;
        const std::size_t stride = std::size_t(n) * (cubic ? 3 : 1), at = cubic ? std::size_t(n) : 0; // value within a key
        auto key = [&](std::size_t k, int comp) { return s.values[k * stride + at + std::size_t(comp)]; };
        const auto upper = std::upper_bound(s.times.begin(), s.times.end(), time);
        if (upper == s.times.begin() || upper == s.times.end()) { // before the first / after the last key: clamp
            const std::size_t k = upper == s.times.begin() ? 0 : s.times.size() - 1;
            for (int i = 0; i < n; ++i) { value[i] = key(k, i); }
        } else {
            const std::size_t k1 = std::size_t(upper - s.times.begin()), k0 = k1 - 1;
            const float dt = s.times[k1] - s.times[k0], t = dt > 0 ? (time - s.times[k0]) / dt : 0.0f;
            if (s.interpolation == AnimationSampler::Interpolation::Step) {
                for (int i = 0; i < n; ++i) { value[i] = key(k0, i); }
            } else if (cubic) {
                for (int i = 0; i < n; ++i) {
                    const float outTangent = s.values[k0 * stride + 2 * std::size_t(n) + std::size_t(i)];
                    const float inTangent = s.values[k1 * stride + std::size_t(i)];
                    value[i] = Hermite(key(k0, i), outTangent, key(k1, i), inTangent, t, dt);
                }
            } else if (c.path == AnimationChannel::Path::Rotation) {
                const Quat q = Slerp({key(k0, 0), key(k0, 1), key(k0, 2), key(k0, 3)}, {key(k1, 0), key(k1, 1), key(k1, 2), key(k1, 3)}, t);
                value[0] = q.x, value[1] = q.y, value[2] = q.z, value[3] = q.w;
            } else {
                for (int i = 0; i < n; ++i) { value[i] = key(k0, i) + (key(k1, i) - key(k0, i)) * t; }
            }
        }
        if (c.index >= 0) { // KHR_animation_pointer targets (indices checked at load)
            using P = AnimationChannel::Path;
            Material* m = std::size_t(c.index) < model.materials.size() ? &model.materials[std::size_t(c.index)] : nullptr;
            Light* l = std::size_t(c.index) < model.lights.size() ? &model.lights[std::size_t(c.index)] : nullptr;
            switch (c.path) {
            case P::BaseColor: if (m) { m->baseColor = {value[0], value[1], value[2], value[3]}; } break;
            case P::Emissive: if (m) { m->emissive = Vec3{value[0], value[1], value[2]} * m->emissiveStrength; } break;
            case P::Metallic: if (m) { m->metallic = value[0]; } break;
            case P::Roughness: if (m) { m->roughness = value[0]; } break;
            case P::AlphaCutoff: if (m) { m->alphaCutoff = value[0]; } break;
            case P::EmissiveStrength:
                if (m) {
                    m->emissive = m->emissiveStrength != 0 ? m->emissive * (value[0] / m->emissiveStrength) : m->emissive;
                    m->emissiveStrength = value[0];
                }
                break;
            case P::LightColor: if (l) { l->color = {value[0], value[1], value[2]}; } break;
            case P::LightIntensity: if (l) { l->intensity = value[0]; } break;
            case P::LightRange: if (l) { l->range = value[0]; } break;
            case P::SpotInner: if (l) { l->innerCone = value[0]; } break;
            case P::SpotOuter: if (l) { l->outerCone = value[0]; } break;
            case P::CameraYfov: if (std::size_t(c.index) < model.cameras.size()) { model.cameras[std::size_t(c.index)].yfov = value[0]; } break;
            default: break;
            }
            continue;
        }
        Node& node = model.nodes[std::size_t(c.node)];
        switch (c.path) {
        case AnimationChannel::Path::Translation: node.translation = {value[0], value[1], value[2]}; break;
        case AnimationChannel::Path::Rotation: node.rotation = Quat{value[0], value[1], value[2], value[3]}.Normalized(); break;
        case AnimationChannel::Path::Scale: node.scale = {value[0], value[1], value[2]}; break;
        default: break;
        }
    }
}

void SkinMatrices(const Model& model, int skin, const Mat4& meshWorld, std::vector<Mat4>& out) {
    out.clear();
    if (skin < 0 || std::size_t(skin) >= model.skins.size()) { return; }
    const Skin& s = model.skins[std::size_t(skin)];
    const Mat4 toMesh = meshWorld.Inverse(); // the vertex shader then applies the mesh's world matrix once
    out.reserve(s.joints.size());
    for (std::size_t i = 0; i < s.joints.size(); ++i) { out.push_back(toMesh * model.nodes[std::size_t(s.joints[i])].world * s.inverseBind[i]); }
}

} // namespace macro::gltf
