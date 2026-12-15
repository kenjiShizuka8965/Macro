#include "GltfDraco.hpp"

#include <algorithm>

#include "draco/compression/decode.h"

namespace macro::gltf::detail {

bool DecodeDraco(std::span<const std::byte> data, std::vector<DracoAttribute>& attributes, std::vector<std::uint32_t>& indices,
                 std::size_t& points, std::string& error) {
    draco::DecoderBuffer buffer;
    buffer.Init(reinterpret_cast<const char*>(data.data()), data.size());
    draco::Decoder decoder;
    auto result = decoder.DecodeMeshFromBuffer(&buffer);
    if (!result.ok()) { error = "Draco: " + result.status().error_msg_string(); return false; }
    const std::unique_ptr<draco::Mesh> mesh = std::move(result).value();
    points = mesh->num_points();
    if (points == 0 || points > (1u << 24) || mesh->num_faces() > (1u << 25)) { error = "Draco: mesh size out of range"; return false; }
    indices.resize(std::size_t(mesh->num_faces()) * 3);
    for (draco::FaceIndex f(0); f < mesh->num_faces(); ++f) {
        const draco::Mesh::Face& face = mesh->face(f);
        for (int c = 0; c < 3; ++c) { indices[std::size_t(f.value()) * 3 + std::size_t(c)] = face[c].value(); }
    }
    for (DracoAttribute& a : attributes) {
        const draco::PointAttribute* pa = mesh->GetAttributeByUniqueId(std::uint32_t(a.uniqueId));
        if (!pa || a.components < 1 || a.components > 4 || pa->num_components() < 1) { error = "Draco: missing attribute " + std::to_string(a.uniqueId); return false; }
        a.values.assign(points * std::size_t(a.components), 0.0f);
        a.ints.assign(points * std::size_t(a.components), 0u);
        float f[4] = {};
        std::uint32_t u[4] = {};
        // glTF "normalized": Draco normalizes itself when the stream says so, else scale here (signed: clamp at -1).
        const draco::DataType t = pa->data_type();
        const float scale = !a.normalized || pa->normalized() ? 1.0f
                            : t == draco::DT_UINT8 ? 1.0f / 255.0f : t == draco::DT_UINT16 ? 1.0f / 65535.0f
                            : t == draco::DT_INT8 ? 1.0f / 127.0f : t == draco::DT_INT16 ? 1.0f / 32767.0f : 1.0f;
        for (draco::PointIndex p(0); p < std::uint32_t(points); ++p) {
            const draco::AttributeValueIndex v = pa->mapped_index(p);
            pa->ConvertValue<float>(v, std::int8_t(a.components), f);
            pa->ConvertValue<std::uint32_t>(v, std::int8_t(a.components), u);
            for (int c = 0; c < a.components; ++c) {
                a.values[std::size_t(p.value()) * std::size_t(a.components) + std::size_t(c)] = scale == 1.0f ? f[c] : std::max(f[c] * scale, -1.0f);
                a.ints[std::size_t(p.value()) * std::size_t(a.components) + std::size_t(c)] = u[c];
            }
        }
    }
    return true;
}

} // namespace macro::gltf::detail
