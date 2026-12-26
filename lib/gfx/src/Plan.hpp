#pragma once
// Internal: the compiled form of a frame (layer 2's output, layer 3's input).
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

enum class StepKind : std::uint8_t { Upload, Texture, Kernel, Raster, HistoryLoad, HistoryStore, Readback, Present, Storage, Compute };

struct Step {
    StepKind kind = StepKind::Kernel;
    std::uint32_t node = kNone;           ///< frame node this step came from (per-frame data: pixels, vertices)
    std::string name;                     ///< "a + b + c" when kernels were fused
    std::vector<std::uint32_t> inputs;    ///< buffer slots read (kernel input i = inputs[i])
    std::uint32_t output = kNone;         ///< buffer slot written
    ImageDesc desc{};
    KernelGraph kernel;                   ///< Kernel: the fused graph (uniform nodes index the frame's table)
    std::string history;
    std::uint32_t readback = kNone;       ///< Readback: index of the readback in the frame
    std::vector<std::uint32_t> uniformTable; ///< KernelUniformTable(kernel), computed once when the plan is compiled
    bool uniformTableReady = false;
    std::uint32_t storage = 0;            ///< Kernel / Compute: the last `storage` inputs are storage buffer slots (buffer i = inputs[size - storage + i])
};

struct Plan {
    std::uint64_t shape = 0;
    std::vector<Step> steps;
    std::vector<ImageDesc> buffers;       ///< buffer slots after aliasing
    std::vector<std::string> textureOf;   ///< per slot: the persistent texture it is (read in place), or "" (transient)
    std::vector<std::uint8_t> textureFiltered; ///< per slot: a TextureMode::Filtered texture (native on backends with them)
    std::vector<std::string> storageOf;
    /// per slot: a history read in place (its HistoryLoad copies nothing: nothing in the frame stores that history), or ""
    std::vector<std::string> historyOf;   ///< per slot: the storage buffer it is (desc = words x 1 RGBA8: one word each), or ""
    std::uint32_t readbacks = 0;          ///< Readback steps (results in FrameOutput::readbacks)
    std::uint32_t laterReadbacks = 0;     ///< ReadbackLater steps (results through their callbacks)
    bool readsHistory = false;
    std::string text;                     ///< human-readable plan (MACRO_RENDER_DEBUG=1)
    std::vector<std::string> slang;       ///< generated Slang per kernel step (MACRO_RENDER_DEBUG=2, tests)
    FrameStats stats;                     ///< compile-time counts (recordedNodes, fusedAway, ...)
};

/// Structural hash of a recorded frame: what the plan depends on (not pixel/vertex/uniform data).
std::uint64_t FrameShape(const FrameBuilder& frame);
/// Hash of everything, data included (for skipping unchanged frames).
std::uint64_t FrameContent(const FrameBuilder& frame, std::uint64_t shape);
Plan CompileFrame(const FrameBuilder& frame, const CompileOptions& options);
/// Range analysis (RangeAnalysis.cpp): marks the storage accesses of a kernel / compute step that provably stay inside
/// their buffers (`words` per storage index; width x height the step's size). Returns how many it proved.
std::uint32_t ProveStorageAccesses(KernelGraph& graph, std::span<const std::uint32_t> words, std::uint32_t width, std::uint32_t height);
/// The memory checker (MemoryCheck.cpp): appends what it finds in one step to `report`; returns the count.
std::uint32_t CheckStepMemory(const Step& step, std::span<const std::uint32_t> words, std::string& report, std::uint32_t& errors);
std::string GenerateSlang(const Step& kernelStep, const std::vector<ImageDesc>& inputDescs);

} // namespace macro::gfx
