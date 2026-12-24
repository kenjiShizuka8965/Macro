#pragma once
// Kernel graph -> Metal Shading Language text, for the Metal backend. Same heap model and parameter blocks as the
// SPIR-V and WGSL emitters (HeapLayout.hpp), same semantics as the software backend. Metal has small inline
// constants (setBytes), so the root offset is passed like a push constant:
//   device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]]     // root.x = the parameter block
// The fixed shaders the backend also needs (raster, render target -> heap, base-image load, present) are here too,
// so all MSL lives in one file. Entry points: kernels "kmain" (MSL forbids "main"), raster stages "vs" / "fs".
#include <span>
#include <string>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

/// Acceleration-structure slots in MetalBackend's ray-scene table (Op::RayQuery handles name a slot).
inline constexpr std::uint32_t kRaySceneSlots = 16;

/// `storage`: the last `storage` inputs are storage buffers; `compute`: no image output (effects only).
/// `native`: bit i = input i is a native texture (argument buffer at buffer 2: MetalBackend).
/// The MSL of a Metal 4 tensor-op matrix multiply (KernelContext::TensorMatMul): the backend's probe compiles one at
/// start to decide GpuCapabilities::tensorOps. a, b, c: parameter-block input slots of the three buffers.
std::string TensorMatMulMsl(std::uint32_t m, std::uint32_t n, std::uint32_t k, std::uint32_t a, std::uint32_t b, std::uint32_t c, bool add, bool relaxed, bool halfInputs = false);
std::string EmitKernelMsl(const KernelGraph& graph, std::span<const Format> inputFormats, Format outputFormat, std::size_t storage = 0, bool compute = false,
                          std::uint32_t native = 0);
/// A raster program (vertex pulling from the heap + the graph as the fragment stage). Parameter block as for WGSL.
/// `vertexProgram`: an instanced raster's vertex program (null = vertices pulled from the heap).
/// `mesh`: a mesh pass's vertex program (record by instance id, Attribute by vertex id, clip-space output).
std::string EmitRasterMsl(const KernelGraph& program, std::span<const Format> textureFormats, std::uint32_t varyings,
                        const KernelGraph* vertexProgram = nullptr, bool mesh = false, std::uint32_t native = 0, std::uint32_t storage = 0,
                        bool points = false);

/// Fixed shaders, all reading root = (heap word offset or block, width, height, format 1..3) as their WGSL twins.
extern const char* const kMslRaster;  ///< vs / fs: vertex pulling + texture sampling (port of shaders/Raster.slang)
extern const char* const kMslPack;    ///< kmain: render target (texture 0) -> heap at the target's format
extern const char* const kMslLoad;    ///< vs / fs: heap image -> render target, exact texels (drawing onto a base image)
extern const char* const kMslPresent; ///< vs / fs: heap image -> drawable, bilinear, row 0 to the top, sRGB-encoded
/// The same from the render target the last draw left (texture 0, hardware bilinear): no copy into the heap first.
extern const char* const kMslPresentTexture;

} // namespace macro::gfx
