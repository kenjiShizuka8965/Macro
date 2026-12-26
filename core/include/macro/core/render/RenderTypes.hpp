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
/// NV12: video as decoded - a full-size luma plane (one byte a pixel) then a half-size plane of interleaved Cb Cr
/// pairs ((w+1)/2 x (h+1)/2 pairs). The renderer converts it to colour on the GPU (gfx) - 1.5 bytes a pixel cross
/// to the GPU instead of 4, and the CPU skips the colour conversion.
/// BC7: block-compressed with every mip level (gfx::CompressedWords words: ImageBc7), on devices with
/// IRenderDevice::SupportsBC7 only; sampled trilinear from its own mips (`mipmaps` is implied).
enum class PixelFormat : std::uint8_t { RGBA8, R8, RGBA16F, NV12, BC7 };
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
    bool videoBt709 = true;    ///< NV12: BT.709 colour (HD); false = BT.601 (SD)
    bool videoFullRange = false; ///< NV12: 0-255 levels (JPEG-style); false = studio 16-235
};

/// Bytes of an NV12 picture of this size (the layout above).
inline std::size_t Nv12Bytes(int w, int h) { return std::size_t(w) * std::size_t(h) + std::size_t((w + 1) / 2) * std::size_t((h + 1) / 2) * 2; }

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
/// Split screen: world viewports beyond the main camera (IRenderer2D::SetViewports).
inline constexpr int kMaxViewports2D = 4;

/// 2D global illumination by radiance cascades (IRenderer2D::ComputeRadiance2D; gfx devices): from a distance field
/// of every surface (`field`, R8: distance / `range` texels) and the light those surfaces give off (`emission`,
/// RGBA16F, same size), the device fills `output` this frame with the irradiance at every second texel
/// (paddedWidth / 2 x paddedHeight / 2, linear RGBA16F), which 2D draws then sample like any texture.
struct Radiance2DJob {
    TextureId field{}, emission{}, output{};
    int width = 0, height = 0;             ///< field and emission
    int paddedWidth = 0, paddedHeight = 0; ///< multiples of 2^cascades (the cascades' images)
    int cascades = 6;
    float range = 32.0f;                   ///< texels field value 1 stands for
};

struct DrawCommand {
    enum class Kind : std::uint8_t { Instances, Mesh };
    Kind kind = Kind::Instances;
    BlendMode blend = BlendMode::Alpha;
    std::uint8_t view = 0;          ///< index into RenderFrame::views (0 world, 1 canvas, 2 + i world viewport i)
    ShaderId shader{};              ///< 0 = built-in shape shader / mesh shader
    TextureId texture0{}, texture1{};
    std::uint32_t first = 0;        ///< first instance, or first index (Mesh)
    std::uint32_t count = 0;        ///< instances, or indices (Mesh)
    /// Clip rectangle in framebuffer pixels (origin bottom-left): x0, y0, x1, y1; x1 <= x0 = none (IRenderer2D::PushClip).
    std::array<int, 4> scissor{0, 0, 0, 0};
    TextureId texture2{};           ///< a material's third input (MaterialDraw::texture2)
};

/// Everything the device needs to draw one frame: the "command buffer" of the 2D pipeline. All
/// per-frame data lives in three linear arrays that are uploaded once; commands only reference ranges.
struct RenderFrame {
    Vec2 framebufferSize{1, 1};
    double inputSeconds = 0.0; ///< FrameTime::inputSeconds of the frame that recorded this (latency measurement)
    float clear[4] = {0.12f, 0.12f, 0.12f, 1.0f};
    Mat3 views[2 + kMaxViewports2D]{};  ///< world, canvas, then the split-screen viewports' view-projection matrices
    Vec2 aspect[2 + kMaxViewports2D]{{1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}}; ///< x scale that makes canvas shapes round (per view)
    float time = 0.0f;
    std::vector<Instance2D> instances;
    std::vector<Vertex2D> meshVertices;
    std::vector<std::uint32_t> meshIndices;
    std::vector<DrawCommand> commands;
    /// 3D views, rendered before the 2D commands (which may then draw their targets).
    std::vector<View3D> views3D;
    std::vector<Radiance2DJob> radiance2D; ///< computed after the 3D views, before the 2D commands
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
        radiance2D.clear();
    }
};

struct RenderStats {
    std::uint32_t drawCalls = 0;
    std::uint32_t vertices = 0;   ///< mesh vertices uploaded
    std::uint32_t sprites = 0;
    std::uint32_t instances = 0;  ///< instance records uploaded
};

} // namespace macro
