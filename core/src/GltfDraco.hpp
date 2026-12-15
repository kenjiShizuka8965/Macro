#pragma once
// KHR_draco_mesh_compression decoding (vendor/draco, Apache-2.0), kept apart from Gltf.cpp so only this file sees
// Draco's headers.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace macro::gltf::detail {

struct DracoAttribute {
    int uniqueId = -1;   ///< the id in the Draco stream (the extension's "attributes" map)
    int components = 0;  ///< as the glTF accessor's type
    bool normalized = false;
    std::vector<float> values;        ///< out: count * components
    std::vector<std::uint32_t> ints;  ///< out: the same as integers (JOINTS_n)
};

/// Decodes a Draco mesh: `attributes` filled per point, `indices` the triangle list. False + `error` when the
/// stream is corrupt, not a triangle mesh, or lacks an attribute.
bool DecodeDraco(std::span<const std::byte> data, std::vector<DracoAttribute>& attributes, std::vector<std::uint32_t>& indices,
                 std::size_t& points, std::string& error);

} // namespace macro::gltf::detail
