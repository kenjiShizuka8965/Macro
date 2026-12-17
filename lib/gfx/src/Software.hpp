#pragma once
// Software backend (layer 3 on the CPU): the reference every GPU backend is compared against.
//   SoftwareKernels.cpp - kernel graphs compiled to a small register program, run over 64-pixel row segments
//   SoftwareRaster.cpp  - triangle rasteriser (spans, top-left rule, per-triangle variants; ideas from raylib's rlsw)
// It computes in fp32 and rounds every store to the image format, so precision problems (banding) show up here too.
#include <array>
#include <bit>
#include <cstdint>
#include <vector>
#include "Plan.hpp"

namespace macro {
class IJobSystem;
}

namespace macro::gfx {

struct Buffer {
    ImageDesc desc{};
    std::vector<float> px; // RGBA fp32, row 0 = bottom
};

inline void Fill(Buffer& b, const ImageDesc& d) {
    b.desc = d;
    b.px.assign(std::size_t(d.width) * d.height * 4, 0.0f);
}

/// Rounds a value to what the format can store. Branch-free per format, so store loops vectorise.
template <Format F>
inline float RoundTo(float v) {
    if constexpr (F == Format::RGBA8) {
        const float c = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        return static_cast<float>(static_cast<std::int32_t>(c * 255.0f + 0.5f)) * (1.0f / 255.0f);
    } else if constexpr (F == Format::RGBA16F) { // keep 10 mantissa bits, round to nearest even (range limits ignored)
        std::uint32_t u = std::bit_cast<std::uint32_t>(v);
        u += 0x0fffu + ((u >> 13) & 1u);
        u &= 0xffffe000u;
        return std::bit_cast<float>(u);
    } else {
        return v;
    }
}

inline float RoundTo(Format f, float v) {
    switch (f) {
        case Format::RGBA8: case Format::SRGBA8: return RoundTo<Format::RGBA8>(v); // (SRGBA8 colour: RoundTexel)
        case Format::RGBA16F: return RoundTo<Format::RGBA16F>(v);
        case Format::RGBA32F: return v;
    }
    return v;
}

/// A kernel graph prepared for interpretation (built once per plan step, then replayed every frame).
struct KernelProgram {
    struct Instr {
        Op op = Op::Const;
        std::uint8_t mask = 0xf;      ///< components anybody reads (x=1, y=2, z=4, w=8): the rest is skipped
        std::uint32_t dst = 0;        ///< register slot
        std::uint32_t a = kNone, b = kNone, c = kNone, d = kNone, base = kNone; ///< operand slots
        std::int32_t dx = 0, dy = 0;
        std::uint32_t input = 0, uniform = 0;
        std::array<std::uint8_t, 4> swz{0, 1, 2, 3};
        std::array<float, 4> value{};
    };
    std::vector<Instr> invariant; ///< no per-pixel inputs: run once per job, not per segment (constants, uniforms...)
    /// Kernels: values that change only from row to row (maths on the pixel's y, the image size, uniforms): run once
    /// per row instead of once per 64-pixel segment. Raster programs run them per tile (lanes span rows there).
    std::vector<Instr> perRow;
    std::vector<Instr> perPixel;
    std::uint32_t slots = 0;      ///< registers after allocation (dead values' slots are reused)
    std::uint32_t sharedWords = 0; ///< workgroup memory (KernelContext::Shared): after the registers, zeroed per 64-lane segment (= one group)
    std::uint32_t root = 0;
    std::uint32_t kill = kNone;   ///< raster programs with Clip: register whose x lanes are 1 for dropped pixels
    std::uint32_t graphNodes = 0;
    bool loops = false;           ///< perPixel has loop jumps (KernelContext::Loop): run through Runner::RunPixels
};

KernelProgram CompileKernel(const KernelGraph& graph);

/// A storage buffer as kernels see it on the CPU.
struct StorageView {
    std::uint32_t* words = nullptr;
    std::uint32_t count = 0;
};

/// Runs one kernel step over the whole output image on the job system.
void RunKernel(const KernelProgram& program, const std::vector<const Buffer*>& inputs, Buffer& out,
               const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch,
               std::span<const StorageView> storage = {}, bool compute = false);

/// Rasterises a Raster node into `out` (cleared first).
void Rasterise(const FrameNode& node, const Buffer* texture, Buffer& out, IJobSystem& jobs);

/// Rasterises a Raster node with a fragment program (FrameBuilder::Raster with a KernelFn): `program` is the
/// compiled node graph, `textures` its inputs, `base` the image drawn onto (null: start from the clear colour).
/// The program runs on 2x2 pixel quads like a GPU's, so Fwidth sees real neighbours.
void RasteriseProgram(const FrameNode& node, const KernelProgram& program, const std::vector<const Buffer*>& textures, const Buffer* base,
                      Buffer& out, const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch);

/// Rasterises a mesh pass (FrameBuilder::RasterMeshes): vertex programs per vertex, clipping, perspective-correct
/// varyings, depth test against `depth` (resized to the target and cleared as the node says).
void RasteriseMeshes(const FrameNode& node, const KernelProgram& program, const std::vector<const Buffer*>& textures, const Buffer* base,
                     Buffer& out, const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch,
                     std::vector<float>& depth,
                     std::span<const StorageView> storage = {});
} // namespace macro::gfx
