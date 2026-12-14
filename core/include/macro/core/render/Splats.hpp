#pragma once
// 3D Gaussian splats (Kerbl et al. 2023): a cloud of oriented, coloured, semi-transparent 3D Gaussians. Captured
// scenes and objects with view-dependent colour (spherical harmonics: sheen, iridescence such as butterfly wings,
// reflections) that meshes struggle with. Loaded here from .ply (the 3DGS training output) and .splat (antimatter15's
// 32-byte packing) and .spz (Niantic's compressed format, ~10x smaller than .ply); drawn through IRenderer3D::DrawSplats
// as a placeable scene object.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro {

class IMediaCodecs;

struct GaussianCloud {
    std::vector<Vec3> positions;
    std::vector<Vec3> scales;     ///< standard deviations along the local axes (linear, not log)
    std::vector<Quat> rotations;  ///< normalised
    std::vector<float> opacities; ///< 0..1 (after the sigmoid)
    std::vector<Vec3> colors;     ///< base colour 0..1 (spherical harmonics band 0, display space as trained)
    int shDegree = 0;             ///< 0..3: higher bands in `sh`
    std::vector<float> sh;        ///< per splat: ((shDegree + 1)^2 - 1) coefficients x RGB, coefficient-major
    Aabb bounds;                  ///< every splat centre
    Aabb coreBounds;              ///< 2nd..98th percentile per axis (framing: ignores far-away background splats)

    std::size_t Count() const { return positions.size(); }
    std::size_t ShPerSplat() const { return std::size_t((shDegree + 1) * (shDegree + 1) - 1) * 3; }
    /// Bounds and core bounds from the positions.
    void FinishBounds();
};

/// .ply (binary little-endian 3DGS layout: x y z, f_dc_*, f_rest_*, opacity, scale_*, rot_*) or .splat; `format` is
/// the file extension ("ply", "splat"). Empty optional + `error` on failure.
/// "spz" here takes an already decompressed payload (the gzip layer stripped); files go through the overload below.
std::optional<GaussianCloud> LoadGaussianCloud(std::span<const std::byte> file, std::string_view format, std::string* error = nullptr);
/// As above, and gzip-compressed .spz (versions 1-3) are unpacked with `codecs` (IMediaCodecs::Decompress). SPZ v4
/// (zstd streams) is reported as unsupported for now.
std::optional<GaussianCloud> LoadGaussianCloud(std::span<const std::byte> file, std::string_view format, const IMediaCodecs& codecs, std::string* error = nullptr);

/// Back-to-front order of the splats for a camera: `modelView` maps cloud space to view space (camera looks down
/// -z). A 16-bit counting sort over view depth (O(n), as the fast web viewers do); splats behind the camera go last.
void SortSplatsBackToFront(std::span<const Vec3> positions, const Mat4& modelView, std::vector<std::uint32_t>& order);
/// Same, keeping only splats inside the view (with a 50% margin: the order is reused while the camera turns a
/// little, and splats reach past their centres): with a capture around you most are behind or beside you.
void SortSplatsBackToFront(std::span<const Vec3> positions, const Mat4& modelView, const Mat4& projection, std::vector<std::uint32_t>& order);

} // namespace macro
