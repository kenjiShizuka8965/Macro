#pragma once
// Kernel graph -> WGSL compute shader text, for the WebGPU backend. Same heap model and parameter blocks as the
// SPIR-V emitter (HeapLayout.hpp), same semantics as the software backend. WebGPU has no push constants, so the
// root offset comes from a small uniform buffer bound with a dynamic offset (one 256-byte entry per dispatch):
//   @group(0) @binding(0) var<storage, read_write> heap : array<u32>;
//   @group(0) @binding(1) var<uniform> root : vec4<u32>;    // root.x = the parameter block's word index
// The fixed shaders the backend also needs (raster, render target -> heap, heap copy, present) are here too, so
// all WGSL lives in one file.
#include <span>
#include <string>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

/// `storage`: the last `storage` inputs are storage buffers; `compute`: no image output (effects only).
/// The device has the "subgroups" feature with one subgroup size (GpuCapabilities::subgroupSize): SubgroupAdd emitted.
void SetWgslSubgroups(bool on) noexcept;
std::string EmitKernelWgsl(const KernelGraph& graph, std::span<const Format> inputFormats, Format outputFormat, std::size_t storage = 0, bool compute = false);
/// A raster program as WGSL with entry points vs / fs: the parameter block is a kernel's with [0] vertex offset and
/// [3] vertex stride (HeapLayout.hpp); heap bound read-only.
/// `vertexProgram`: an instanced raster's vertex program (null = vertices pulled from the heap).
/// `mesh`: a mesh pass's vertex program (record by instance index, Attribute by vertex index, clip-space output).
std::string EmitRasterWgsl(const KernelGraph& program, std::span<const Format> textureFormats, std::uint32_t varyings,
                        const KernelGraph* vertexProgram = nullptr, bool mesh = false, std::uint32_t storage = 0);
/// Starts a render target from a heap image (drawing onto a base image): fullscreen triangle, exact texels.
/// root = (heap word offset, width, height, format 1..3).
extern const char* const kWgslLoad;

/// Vertex pulling + texture sampling from the heap (WGSL port of shaders/Raster.slang). Entry points vs / fs.
/// Bindings: heap read-only storage (binding 0) + root (binding 1, root.x = raster parameter block).
extern const char* const kWgslRaster;
/// Render target -> heap, packed at the target's format. root = (heap word offset, width, height, format 1..3).
/// Bindings: heap (0), root (1); @group(1) @binding(0) the render target texture.
extern const char* const kWgslPack;
/// Heap words copied within the heap (copyBufferToBuffer cannot copy a buffer onto itself). root = (src, dst, count).
extern const char* const kWgslCopy;
/// Presents a heap image into the canvas: fullscreen triangle in a letterbox viewport; bilinear; row 0 at the
/// bottom flipped to the top; sRGB-encoded. root = (heap word offset, width, height, format 1..3).
extern const char* const kWgslPresent;

} // namespace macro::gfx
