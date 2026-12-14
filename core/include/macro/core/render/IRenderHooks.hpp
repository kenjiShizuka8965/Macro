#pragma once
// Work that must run where the frame is drawn: on the render thread, after the device executed the frame, with its
// graphics context current (VR: copy the eye images into the headset's swapchain and end the XR frame).
// The render module provides it as a service.

#include <cstdint>
#include <functional>

namespace macro {

class IRenderDevice;

class IRenderHooks {
public:
    virtual ~IRenderHooks() = default;
    /// For the frame being recorded (call before the render module's EndFrame: modules added after it qualify).
    virtual void AfterExecute(std::function<void(IRenderDevice&)> fn) = 0;
    /// Same, but before the device executes the frame (VR on Vulkan: acquire the headset's images and ExportView
    /// into them, so the copies go into the frame's own command buffer).
    virtual void BeforeExecute(std::function<void(IRenderDevice&)> fn) { (void)fn; }
};

} // namespace macro
