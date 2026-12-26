#pragma once
// Kernel graph -> SPIR-V compute shader, written directly (no shader compiler at run time: microseconds, no
// stutter, no 40 MB dependency). Decided 5 Dec 2026: our own emitters per backend (SPIR-V here; MSL and WGSL
// text later), Slang only for hand-written kernels compiled at build time.
//
// The shader sees the GPU heap: one storage buffer of 32-bit words (set 0, binding 0). Images are packed rows
// in it, at their storage format: RGBA8 = 1 word per pixel (unorm4x8), RGBA16F = 2 (half2x16 pairs), RGBA32F = 4.
// A 4-byte push constant holds the word index of the dispatch's parameter block ("root offset", GpuInterface.md):
//   [0] output offset  [1] output width  [2] output height  [3] 0
//   then per input i:  [4+4i] offset  [5+4i] width  [6+4i] height  [7+4i] 0
//   then the uniforms: vec4 per slot, slot order = KernelSpirv::uniforms
// Semantics match the software backend (SoftwareKernels.cpp): Sample = clamped texel fetch, SampleUV = manual
// bilinear with clamped taps, stores rounded by the format.
#include <cstdint>
#include <span>
#include <vector>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct KernelSpirv {
    std::vector<std::uint32_t> words;
    std::vector<std::uint32_t> uniforms; ///< frame uniform index for each uniform slot of the parameter block
};

/// Matrix units for KernelContext::MatMulAcc nodes that allow half inputs: VK_KHR_cooperative_matrix, 16x16x16
/// f16*f16+f32 (VulkanBackend.cpp sets it when the device was created with it).
void SetCooperativeMatrixF16(bool on) noexcept;
/// The device has VK_EXT_fragment_shader_interlock (pixel interlock) enabled: KernelContext::Interlock is emitted.
void SetFragmentInterlock(bool on) noexcept;
bool CooperativeMatrixF16() noexcept;

inline constexpr std::uint32_t kKernelGroupSize = 8; // 8x8 threads per group
/// 64 x 1 groups instead of 8 x 8 (the emitter's local size and the backend's dispatch must agree).
inline bool LinearGroups(std::uint32_t sharedWords, bool compute, std::uint32_t nativeMask) { return sharedWords > 0 || (compute && nativeMask == 0); }

inline std::uint32_t WordsPerPixel(Format f) { return f == Format::RGBA8 || f == Format::SRGBA8 ? 1u : f == Format::RGBA16F ? 2u : 4u; }

/// `storage`: the last `storage` inputs are storage buffers ([offset, words]); `compute`: no image output (effects only).
/// `native`: bit i = input i is a native texture (TextureMode::Filtered): its parameter-block offset is its index in
/// the texture array (set 1, binding 0: kNativeTextureSlots sampled images; binding 1: the trilinear clamp sampler).
KernelSpirv EmitKernelSpirv(const KernelGraph& graph, std::span<const Format> inputFormats, Format outputFormat, std::uint32_t storage = 0,
                            bool compute = false, std::uint32_t native = 0);

/// A raster program (FrameBuilder::Raster with a KernelFn) as a vertex + fragment pair. The parameter block is a
/// kernel's with [0] = vertex word offset and [3] = vertex stride in words (2 + 4 * varyings); textures are the
/// inputs. The fragment stage writes the program's colour to location 0; blending is pipeline state.
struct RasterSpirv {
    std::vector<std::uint32_t> vertex, fragment;
    std::vector<std::uint32_t> uniforms;
};
/// `vertexProgram`: an instanced raster's vertex program (null = vertices pulled from the heap).
/// `mesh`: a mesh pass's vertex stage (Attribute, Instance from the instance index, clip-space position).
RasterSpirv EmitRasterSpirv(const KernelGraph& program, std::span<const Format> textureFormats, std::uint32_t varyings,
                            const KernelGraph* vertexProgram = nullptr, bool mesh = false, std::uint32_t native = 0,
                            std::uint32_t storage = 0, bool points = false); ///< storage: the last `storage` of textureFormats are buffers (mesh passes)

} // namespace macro::gfx
