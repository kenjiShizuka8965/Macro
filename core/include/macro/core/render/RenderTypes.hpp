#pragma once
#include <array>
#include <functional>
#include "macro/core/gfx/Image.hpp" // gfx::ImageData (screenshots)
#include <cstdint>
#include <vector>
#include <string_view>
#include "macro/core/Math.hpp"
#include "macro/core/render/Material.hpp"
#include "macro/core/render/RenderIds.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {

class IRenderDevice;


/// RGBA8 / R8: one byte per channel. RGBA16F: half-float texture, uploaded from float[4] per texel
/// (distance fields and other data textures that need precision and linear filtering).
enum class PixelFormat : std::uint8_t { RGBA8, R8, RGBA16F };
enum class TextureFilter : std::uint8_t { Nearest, Linear };
enum class TextureWrap : std::uint8_t { Clamp, Repeat };
enum class BlendMode : std::uint8_t { Opaque, Alpha, Additive, Multiply }; ///< Multiply: colours premultiplied by alpha (see gfx Blend::Multiply)

struct TextureDesc {
    int width = 0;
    int height = 0;
    PixelFormat format = PixelFormat::RGBA8;
    TextureFilter filter = TextureFilter::Nearest; ///< low-fi pixel look by default
    TextureWrap wrap = TextureWrap::Clamp;
    bool renderTarget = false; ///< 3D views render into it (it gets its own depth buffer); RGBA8 only
    bool srgb = true;          ///< RGBA8 colour (sRGB-encoded); false = data in RGBA8 (normal maps, metal-roughness)
    bool mipmaps = false;      ///< generate a mip chain (3D textures seen at a distance)
};

/// The single vertex format of the 2D pipeline.
struct Vertex2D {
    Vec2 position{};
    Vec2 uv{};
    std::uint32_t color = 0xFFFFFFFFu; ///< RGBA8, see Color::ToRGBA8
};

/// A *material*: custom fragment code for instanced quads. GLSL that defines `vec4 Material()`; it can
/// read the standard inputs vLocal (-1..1 across the quad), vUv, vWorld, vColor, vParams (4 floats per
/// instance), uTexture0/uTexture1 and uTime. The device adds the shared vertex stage around it.
struct ShaderDesc {
    std::string_view glslMaterial; ///< legacy: GLSL `vec4 Material()`, OpenGL device only
    MaterialFn program;            ///< a material in C++ ops (Material.hpp): every device
};

/// Built-in shape of an instance, evaluated per pixel in the fragment shader (no tessellation).
/// SdfGlyph: the texture's alpha is a signed distance field (0.5 = edge), so text stays sharp at any size.
enum class Shape : std::uint8_t { Quad = 0, Circle = 1, Capsule = 2, SdfGlyph = 3, RoundedRect = 4 };

/// One instanced primitive in GPU layout (64 bytes). The vertex shader expands a unit quad around
/// `center` (rotation and the camera matrix are applied on the GPU), so the CPU writes one record per
/// sprite, glyph, circle or line instead of 4-24 transformed vertices.
struct Instance2D {
    Vec2 center{};
    Vec2 halfSize{1, 1};
    float rotation = 0.0f;
    float shape = 0.0f;            ///< Shape + 8 if the quad is built in isotropic canvas space
    std::uint32_t color = 0xFFFFFFFFu;
    std::uint32_t pad = 0;
    float uv[4] = {0, 0, 1, 1};    ///< min.xy, max.xy (image rows top-down, like the textures)
    float params[4] = {0, 0, 0, 0}; ///< shape parameters (ring width) or material parameters
};
static_assert(sizeof(Instance2D) == 64, "Instance2D is a GPU layout");

/// One GPU draw: plain data, so a frame's commands can be recorded on one thread and executed on another.
struct DrawCommand {
    enum class Kind : std::uint8_t { Instances, Mesh };
    Kind kind = Kind::Instances;
    BlendMode blend = BlendMode::Alpha;
    std::uint8_t view = 0;          ///< index into RenderFrame::views (0 world, 1 canvas)
    ShaderId shader{};              ///< 0 = built-in shape shader / mesh shader
    TextureId texture0{}, texture1{};
    std::uint32_t first = 0;        ///< first instance, or first index (Mesh)
    std::uint32_t count = 0;        ///< instances, or indices (Mesh)
    /// Clip rectangle in framebuffer pixels (origin bottom-left): x0, y0, x1, y1; x1 <= x0 = none (IRenderer2D::PushClip).
    std::array<int, 4> scissor{0, 0, 0, 0};
};

/// Everything the device needs to draw one frame: the "command buffer" of the 2D pipeline. All
/// per-frame data lives in three linear arrays that are uploaded once; commands only reference ranges.
struct RenderFrame {
    Vec2 framebufferSize{1, 1};
    double inputSeconds = 0.0; ///< FrameTime::inputSeconds of the frame that recorded this (latency measurement)
    float clear[4] = {0.12f, 0.12f, 0.12f, 1.0f};
    Mat3 views[2]{};                ///< world and canvas view-projection matrices
    Vec2 aspect[2]{{1, 1}, {1, 1}}; ///< x scale that makes canvas shapes round (per view)
    float time = 0.0f;
    std::vector<Instance2D> instances;
    std::vector<Vertex2D> meshVertices;
    std::vector<std::uint32_t> meshIndices;
    std::vector<DrawCommand> commands;
    /// 3D views, rendered before the 2D commands (which may then draw their targets).
    std::vector<View3D> views3D;
    /// Screenshot of this frame: called with the finished pixels (linear RGBA, row 0 at the bottom), on the thread
    /// that executes the frame, possibly a frame later (GPU readback). Only when the device CanCapture().
    std::function<void(gfx::ImageData&&)> capture;
    /// Run on the thread that executes the frame, after the device drew it and before the window presents
    /// (IRenderHooks::AfterExecute: VR submission, external encoders...). The device's context is current.
    std::vector<std::function<void(IRenderDevice&)>> afterExecute;
    std::vector<std::function<void(IRenderDevice&)>> beforeExecute; ///< IRenderHooks::BeforeExecute

    void Reset() {
        capture = nullptr;
        afterExecute.clear();
        beforeExecute.clear();
        instances.clear();
        meshVertices.clear();
        meshIndices.clear();
        commands.clear();
        views3D.clear();
    }
};

struct RenderStats {
    std::uint32_t drawCalls = 0;
    std::uint32_t vertices = 0;   ///< mesh vertices uploaded
    std::uint32_t sprites = 0;
    std::uint32_t instances = 0;  ///< instance records uploaded
};

} // namespace macro
