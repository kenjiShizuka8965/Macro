#pragma once
// USD import (the parts a model viewer needs) into gltf::Model, like the other mesh formats:
//   .usda  text: def / over prims, Xform ops (translate / scale / rotateX|Y|Z|XYZ|... / orient / transform, in
//          xformOpOrder), Mesh (points, faceVertexCounts / Indices, normals, primvars:st / st0 / UVMap, displayColor /
//          displayOpacity; vertex / faceVarying / uniform / constant, indexed primvars), orientation, GeomSubset
//          material bindings, Material + UsdPreviewSurface (diffuseColor, emissiveColor, metallic, roughness, opacity,
//          normal, occlusion; UsdUVTexture files), stage upAxis (Z turned to Y) and metersPerUnit; time samples use
//          their first value.
//   .usdz  a zip (stored, as the spec requires) holding a .usda and its textures.
// Not read (reported in `warnings`): .usdc (binary crate files), references / payloads / sublayers, variants (the
// prims inside them), skeletons and animation, cameras and lights.
#include <span>
#include <string>
#include "macro/core/Gltf.hpp"

namespace macro::usd {

/// `fileName` picks .usda / .usdz / .usd (text or crate, by its first bytes).
bool Load(std::span<const std::byte> bytes, std::string_view fileName, const gltf::FileReader& readFile, gltf::Model& out,
          std::string* error = nullptr);

} // namespace macro::usd
