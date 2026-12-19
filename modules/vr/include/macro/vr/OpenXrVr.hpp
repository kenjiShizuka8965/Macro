#pragma once
// OpenXR backend for IVrSystem (see src/openxr/OpenXrVr.cpp for what it supports). Construct it, check Available(),
// and hand it to VrModule. Graphics: OpenGL (Windows, --renderer gl) or Vulkan (Windows + Linux, --renderer gfx on
// the Vulkan backend). Construct it BEFORE the engine initialises: with Vulkan it tells the renderer which GPU and
// extensions the headset needs (SetVulkanDeviceRequest).

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "macro/core/vr/IVrSystem.hpp"

namespace macro {

class OpenXrVr final : public IVrSystem {
public:
    enum class Graphics : std::uint8_t { OpenGL, Vulkan };
    explicit OpenXrVr(Graphics graphics = Graphics::OpenGL);
    ~OpenXrVr() override;
    /// Why the runtime or headset is not usable (empty when fine).
    std::string_view LastError() const;
    void SetUserHeight(float metres) { m_height = metres; }

    std::string_view BackendName() const override { return "openxr"; }
    VrSystemInfo Info() const override;
    VrControllerModel ControllerModel(VrHand hand) const override;
    bool Available() const override;
    bool Presenting() const override;
    std::array<int, 2> RecommendedEyeSize() const override;
    bool Supports(VrBlendMode mode) const override;
    bool SetBlendMode(VrBlendMode mode) override;
    VrBlendMode BlendMode() const override;
    VrFrame BeginFrame() override;
    void EndFrame(std::span<const TextureId> eyeImages) override;
    void SetEyeImageSize(std::array<int, 2> size) override;
    bool SetInsetLayer(const VrInsetLayer& inset) override;
    void SetGazeCompensation(bool on) override;
    std::size_t TakeGazeSamples(std::span<VrGazeSample> out) override;
    VrController Controller(VrHand hand) const override;
    VrHandSkeleton HandSkeleton(VrHand hand) const override;
    std::span<const VrTracker> Trackers() const override { return m_trackers; }
    VrBody Body() const override;
    VrEyes Eyes() const override;
    VrFace Face() const override { return {}; }
    void OnRenderThread(IRenderDevice& device) override;
    void BeforeRenderThread(IRenderDevice& device) override;

private:
    struct State;
    VrInsetLayer m_pendingInset; ///< (main thread) for the next EndFrame
    bool Start();
    void CreateActions();
    bool CreateSession(IRenderDevice& device);
    bool SetUpVulkan();
    void PollEvents();
    void SubmitFrame(IRenderDevice& device);
    void BeginNextFrame();
    bool Fail(const char* what, long long result);

    std::unique_ptr<State> m_state;
    std::string m_error;
    mutable std::array<std::string, 2> m_profile;
    float m_height = 1.75f;
    std::vector<VrTracker> m_trackers; ///< main thread: refreshed by BeginFrame
};

} // namespace macro
