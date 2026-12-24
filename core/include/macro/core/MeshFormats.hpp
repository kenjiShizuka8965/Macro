#pragma once
// Simple mesh formats imported into the same gltf::Model the glTF loader fills, so everything downstream (Model3D,
// the viewers, the renderers) handles them unchanged:
//   OBJ (+ MTL): v / vt / vn / f (polygons fanned, negative indices), o / g / usemtl split primitives; MTL Kd / Ke /
//                d / Tr / Ns / Pr / Pm / map_Kd / map_Bump / norm / map_Ke (images read as siblings).
//   STL:         binary and ASCII (flat normals per facet; vertices welded only within a facet).
//   PLY:         ascii / binary_little_endian / binary_big_endian; vertex x y z [nx ny nz] [s t | u v] [red green
//                blue [alpha]] and face vertex_indices (any list types; polygons fanned).
//   USD:         .usda / .usdz through usd::Load (Usd.hpp).
//   FBX:         through fbx::Load (Fbx.hpp, ufbx).
//
//   gltf::Model model;
//   if (!meshfmt::Load(bytes, "chair.obj", readSibling, model, &error)) { ... }
#include <span>
#include <string>
#include <string_view>
#include "macro/core/Gltf.hpp"

namespace macro::meshfmt {

/// True for the extensions Load reads ("obj", "stl", "ply", "usda", "usdz", "usd", "fbx"; lower case, no dot).
bool Supported(std::string_view extension);
/// Parses by the file name's extension. `readFile` reads sibling files (OBJ's .mtl and textures); may be empty.
bool Load(std::span<const std::byte> bytes, std::string_view fileName, const gltf::FileReader& readFile, gltf::Model& out,
          std::string* error = nullptr);

/// A PLY that holds Gaussian splats (f_dc_* / scale_* properties) rather than a mesh or plain point cloud: those go to
/// LoadGaussianCloud (Splats.hpp) instead.
bool IsSplatPly(std::span<const std::byte> bytes);

bool LoadObj(std::span<const std::byte> bytes, const gltf::FileReader& readFile, gltf::Model& out, std::string* error = nullptr);
bool LoadStl(std::span<const std::byte> bytes, gltf::Model& out, std::string* error = nullptr);
bool LoadPly(std::span<const std::byte> bytes, gltf::Model& out, std::string* error = nullptr);

} // namespace macro::meshfmt
