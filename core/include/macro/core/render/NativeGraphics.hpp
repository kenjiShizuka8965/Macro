#pragma once
// The graphics API underneath a render device, for code that must share it with something outside the engine:
// OpenXR (the headset compositor reads our images) is the user so far. Handles are the API's own, as integers
// (VkInstance, VkPhysicalDevice, VkDevice, VkImage), so core stays free of API headers.
//
// Vulkan + OpenXR order: the XR runtime decides some of the Vulkan setup (extensions, which GPU), so the VR backend
// calls SetVulkanDeviceRequest before the render device is created; the Vulkan backend reads it when it starts.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace macro {

struct NativeGraphics {
    enum class Api : std::uint8_t { None, OpenGL, Vulkan };
    Api api = Api::None;
    std::uint64_t instance = 0, physicalDevice = 0, device = 0; ///< Vulkan
    std::uint32_t queueFamily = 0, queueIndex = 0;              ///< Vulkan: the one queue the renderer submits to
};

/// Extra needs for the Vulkan instance and device (process-wide; set before the render device is created).
struct VulkanDeviceRequest {
    std::vector<std::string> instanceExtensions, deviceExtensions;
    /// Given the new VkInstance: the VkPhysicalDevice that must be used (0 = the renderer's usual choice).
    std::function<std::uint64_t(std::uint64_t instance)> pickPhysicalDevice;
    std::uint32_t minApiVersion = 0; ///< VK_MAKE_API_VERSION form; 0 = any
};
void SetVulkanDeviceRequest(VulkanDeviceRequest request);
const VulkanDeviceRequest& GetVulkanDeviceRequest();

/// An image owned by someone else that a render device copies a finished view into (IRenderDevice::ExportView).
struct NativeImageTarget {
    std::uint64_t image = 0;          ///< VkImage
    std::uint32_t width = 0, height = 0;
    std::uint32_t layoutAfter = 2;    ///< VkImageLayout to leave it in (2 = COLOR_ATTACHMENT_OPTIMAL, what OpenXR wants)
    bool flipY = false;               ///< write row 0 of the view to the image's last row
};

} // namespace macro
