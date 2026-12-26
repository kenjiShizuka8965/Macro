#pragma once
// Layer 3: a backend runs compiled plans. Backends stay thin (tinygrad's rule): memory, copies, programs, draws,
// dispatches. Everything clever happens in the frame compiler before them.
#include <memory>
#include <string>
#include <vector>
#include "Plan.hpp"

namespace macro {
class IJobSystem;
}

namespace macro::gfx {

/// What one execution produces. `presented` keeps its previous value when a plan has no Present step.
struct FrameOutput {
    ImageData presented;
    bool havePresented = false;
    std::vector<ImageData> readbacks;
    std::vector<FrameStats::StepTime> steps;
    std::uint32_t texturesUploaded = 0;
    std::uint32_t barriers = 0, barriersSkipped = 0; ///< FrameStats::barriers / barriersSkipped
    std::uint32_t gpuMemoryUsedMB = 0, gpuMemoryBudgetMB = 0; ///< FrameStats::gpuMemoryUsedMB / gpuMemoryBudgetMB
};

class IBackend {
public:
    virtual ~IBackend() = default;
    virtual std::string Name() const = 0;
    /// Runs `plan` with this frame's data (pixels, vertices, uniform values).
    virtual void Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) = 0;
    /// The renderer dropped its cached plans: forget anything keyed by their steps.
    virtual void PlansEvicted() {}
    virtual bool AttachWindow(const NativeWindow&, PresentMode, std::string& error) {
        error = "the " + Name() + " backend cannot present to a window yet";
        return false;
    }
    virtual void ResizeWindow(std::uint32_t, std::uint32_t) {}
    /// HDR output (Renderer::RequestHdr / Display): backends without it stay Sdr.
    virtual void RequestHdr(bool, float, float) {}
    virtual DisplayOutput Display() const { return {}; }
    /// Driver-compiled programs kept between runs. An empty key: this backend has nothing to keep.
    virtual std::string ProgramCacheKey() const { return {}; }
    virtual bool LoadProgramCache(const ByteBuffer&) { return false; }
    virtual ByteBuffer SaveProgramCache() { return {}; }
    /// Counts programs compiled so far (the renderer saves once this stops changing).
    virtual std::uint64_t ProgramsCompiled() const { return 0; }
    /// Storage buffers and compute steps (FrameBuilder::Storage / Compute, KernelContext::Load / Store / Atomic).
    virtual bool SupportsStorage() const { return false; }
    /// Runs Op::RayQuery and builds FrameBuilder::AccelerationStructure nodes (else RtTrace walks a BVH in compute).
    virtual bool SupportsRayQuery() const { return false; }
    /// Runs FrameBuilder::HostCompute steps (CPU backends).
    virtual bool SupportsHostCompute() const { return false; }
    /// Filled once at creation (Renderer::Capabilities).
    virtual GpuCapabilities Capabilities() const { GpuCapabilities c; c.device = Name(); return c; }
    /// The texture `name` at `version` is held by the backend (its pixels need not be given again).
    virtual bool TextureResident(const std::string& /*name*/, std::uint64_t /*version*/) const { return false; }
    /// The caller is done with a texture / kept mesh: free its GPU memory (between frames).
    virtual void ReleaseTexture(const std::string& /*name*/) {}
    virtual void ReleaseMesh(std::uint64_t /*key*/) {}
    /// The API handles underneath (Vulkan only).
    virtual NativeGraphics Native() const { return {}; }
};

std::unique_ptr<IBackend> CreateSoftwareBackend(IJobSystem& jobs);
/// nullptr when Vulkan is unavailable (no loader, no suitable device); `error` says why.
std::unique_ptr<IBackend> CreateVulkanBackend(std::string& error);
/// nullptr outside the Web build, or when the browser has no WebGPU device.
std::unique_ptr<IBackend> CreateWebGpuBackend(std::string& error);
std::unique_ptr<IBackend> CreateMetalBackend(std::string& error); ///< null with `error` set off Apple platforms

} // namespace macro::gfx
