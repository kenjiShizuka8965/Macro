#pragma once
// USD import (the parts a model viewer needs) into gltf::Model, like the other mesh formats:
//   .usda  text: def / over prims, Xform ops (translate / scale / rotateX|Y|Z|XYZ|... / orient / transform, in
//          xformOpOrder), Mesh (points, faceVertexCounts / Indices, normals, primvars:st / st0 / UVMap, displayColor /
//          displayOpacity; vertex / faceVarying / uniform / constant, indexed primvars), orientation, GeomSubset
//          material bindings, Material + UsdPreviewSurface (diffuseColor, emissiveColor, metallic, roughness, opacity,
//          normal, occlusion; UsdUVTexture files), stage upAxis (Z turned to Y) and metersPerUnit; time samples use
//          their first value.
//   .usdc  binary crate files (version 0.4 and later: LZ4 sections, compressed integer / float arrays, time samples).
//   .usdz  a zip (stored, as the spec requires) holding a .usda or .usdc and its textures.
// Not read (reported in `warnings`): references / payloads / sublayers, variants (the prims inside them), skeletons and
// animation, cameras and lights.
#include <span>
#include <string>
#include "macro/core/Gltf.hpp"

namespace macro::usd {

/// .usdz by name or zip signature; text or crate by the first bytes (.usd can be either).
bool Load(std::span<const std::byte> bytes, std::string_view fileName, const gltf::FileReader& readFile, gltf::Model& out,
          std::string* error = nullptr);

} // namespace macro::usd
