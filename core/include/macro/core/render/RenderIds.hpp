#pragma once
// GPU resource handles shared by the 2D and 3D pipelines (0 = invalid). Backends map them to native objects.
#include <cstdint>

namespace macro {

struct TextureId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } constexpr bool operator==(const TextureId&) const noexcept = default; };
struct ShaderId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } };
struct BufferId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } };
/// A Gaussian splat cloud on the device (IRenderer3D::CreateSplats).
struct SplatsId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } constexpr bool operator==(const SplatsId&) const noexcept = default; };
struct MeshId {
    std::uint32_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const MeshId&) const noexcept = default;
};


} // namespace macro
