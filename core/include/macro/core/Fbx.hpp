#pragma once
// FBX import (binary and ASCII, FBX 6 and 7) through ufbx (vendor/ufbx, MIT) into gltf::Model, like the other mesh
// formats: node hierarchy, meshes (triangulated, one primitive per material, positions / normals / UVs (2 sets) /
// colours, the geometric transform baked in), skinning (4 strongest weights per vertex, inverse binds from the
// clusters), blend shapes (morph targets), materials (PBR or Phong-derived: base colour / roughness / metalness /
// normal / emission / occlusion maps, opacity), embedded or sibling textures, lights, cameras, and every animation
// stack baked to linear TRS keys. Converted to metres and Y-up, right-handed.
#include <span>
#include <string>
#include "macro/core/Gltf.hpp"

namespace macro::fbx {

bool Load(std::span<const std::byte> bytes, const gltf::FileReader& readFile, gltf::Model& out, std::string* error = nullptr);

} // namespace macro::fbx
