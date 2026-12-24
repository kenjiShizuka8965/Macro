#pragma once
// Procedural shapes: MeshData for greyboxing, tools, particles, physics debug drawing and generated geometry. Every
// shape is centred on the origin (Y up), has outward normals, UVs and tangents, counter-clockwise front faces, and is
// ready for IRenderer3D::CreateMesh. Segment counts are clamped to sensible minimums.
//
//   MeshId pillar = r3.CreateMesh(shapes::Cylinder({.radiusTop = 0.3f, .radiusBottom = 0.4f, .height = 3}));
//   MeshData arch = shapes::Merge({{shapes::Box({1, 3, 1}), Mat4::Translation({-2, 1.5f, 0})},
//                                  {shapes::Box({1, 3, 1}), Mat4::Translation({2, 1.5f, 0})},
//                                  {shapes::Torus({.radius = 2, .tube = 0.5f}), Mat4::Translation({0, 3, 0})}});
#include <span>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro::shapes {

/// A flat grid in the XZ plane facing +Y, `segments` quads per side (terrain, water, floors).
MeshData Plane(Vec2 size = {1, 1}, int segmentsX = 1, int segmentsZ = 1, Vec2 uvRepeat = {1, 1});
/// A box with each face split into `segments` quads per side (for vertex displacement / lighting detail).
MeshData Box(Vec3 size = {1, 1, 1}, int segments = 1);
/// A box with rounded edges and corners of `radius` (quarter circles of `segments` steps).
MeshData RoundedBox(Vec3 size = {1, 1, 1}, float radius = 0.1f, int segments = 4);
/// Longitude / latitude sphere (poles at +-Y; UVs wrap once around).
MeshData UvSphere(float radius = 0.5f, int segments = 32, int rings = 16);
/// Icosahedron subdivided `subdivisions` times: evenly spread triangles (no pole pinching). UVs: equirectangular.
MeshData IcoSphere(float radius = 0.5f, int subdivisions = 3);
/// A subdivided cube pushed out to a sphere: quads, each face its own UV square (good for cube-mapped planets).
MeshData CubeSphere(float radius = 0.5f, int segments = 16);

struct CylinderDesc {
    float radiusTop = 0.5f, radiusBottom = 0.5f, height = 1.0f;
    int segments = 32, heightSegments = 1;
    bool capTop = true, capBottom = true;
};
/// A cylinder (or truncated cone) along Y; caps flat-shaded, the side smooth.
MeshData Cylinder(const CylinderDesc& d = {});
/// A cone along Y: the point at +height/2.
MeshData Cone(float radius = 0.5f, float height = 1.0f, int segments = 32, bool cap = true);

struct CapsuleDesc {
    float radius = 0.25f, height = 1.0f; ///< total height, hemispheres included (at least 2 * radius)
    int segments = 24, rings = 8;          ///< rings per hemisphere
};
MeshData Capsule(const CapsuleDesc& d = {});

struct TorusDesc {
    float radius = 0.5f, tube = 0.15f; ///< ring radius (to the tube's centre) and tube radius
    int segments = 48, sides = 16;
};
/// A torus lying in the XZ plane.
MeshData Torus(const TorusDesc& d = {});

/// A flat disc facing +Y; `innerRadius` > 0 makes a ring (annulus).
MeshData Disc(float radius = 0.5f, int segments = 32, float innerRadius = 0.0f);

/// Surface of revolution: `profile` points (x = distance from the Y axis, y = height), bottom to top, spun around Y.
/// Normals follow the profile (smooth); UV u around, v along the profile's length.
MeshData Lathe(std::span<const Vec2> profile, int segments = 32);

/// A 2D outline (points are x, z; either winding) extruded `depth` along +Y from y = 0, with ear-clipped caps; side
/// faces flat-shaded. Simple polygons only (no holes, no self-crossing).
MeshData Extrude(std::span<const Vec2> outline, float depth = 1.0f, bool caps = true);

/// A heightfield: `heights` row by row (`columns` per row, z rows from -size.y/2 to +size.y/2), on a grid of `size`
/// in XZ; smooth normals from the neighbours.
MeshData Heightfield(std::span<const float> heights, int columns, Vec2 size, Vec2 uvRepeat = {1, 1});

/// The mesh with every vertex moved by `transform` (normals and tangents by its rotation / scale).
MeshData Transformed(MeshData mesh, const Mat4& transform);
/// The mesh seen from inside: winding reversed and normals flipped (sky domes, rooms).
MeshData Inverted(MeshData mesh);
/// One mesh from several (each moved by its matrix), for fewer draws.
MeshData Merge(std::span<const std::pair<MeshData, Mat4>> parts);
MeshData Merge(std::initializer_list<std::pair<MeshData, Mat4>> parts);

} // namespace macro::shapes
