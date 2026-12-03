#pragma once
#include <cstdint>
#include "macro/core/Math.hpp"

namespace macro {

/// Opaque GPU resource handles (0 = invalid). Backends map them to native objects.
struct TextureId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } constexpr bool operator==(const TextureId&) const noexcept = default; };
struct ShaderId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } };
struct BufferId { std::uint32_t value = 0; constexpr bool IsValid() const noexcept { return value != 0; } };

enum class PixelFormat : std::uint8_t { RGBA8, R8 };
enum class TextureFilter : std::uint8_t { Nearest, Linear };
enum class TextureWrap : std::uint8_t { Clamp, Repeat };
enum class BlendMode : std::uint8_t { Opaque, Alpha, Additive };

struct TextureDesc {
    int width = 0;
    int height = 0;
    PixelFormat format = PixelFormat::RGBA8;
    TextureFilter filter = TextureFilter::Nearest; ///< low-fi pixel look by default
    TextureWrap wrap = TextureWrap::Clamp;
};

/// The single vertex format of the 2D pipeline.
struct Vertex2D {
    Vec2 position{};
    Vec2 uv{};
    std::uint32_t color = 0xFFFFFFFFu; ///< RGBA8, see Color::ToRGBA8
};

/// Shader source per backend family; the device picks the one it understands.
struct ShaderDesc {
    const char* glslVertex = nullptr;   ///< GLSL body without #version (device prepends 330 core / 300 es)
    const char* glslFragment = nullptr;
};

struct RenderStats {
    std::uint32_t drawCalls = 0;
    std::uint32_t vertices = 0;
    std::uint32_t sprites = 0;
};

} // namespace macro
