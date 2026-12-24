#pragma once
// The Vulkan functions the backend uses, loaded at run time from the system's loader (libvulkan.so.1,
// vulkan-1.dll, libvulkan.1.dylib / MoltenVK). No link-time dependency: a machine without Vulkan still runs the
// engine on the software backend. Every function used must be listed here, which also documents how small the
// backend's slice of Vulkan is.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace macro::gfx::vk {

#define MACRO_VK_GLOBAL_FUNCTIONS(X) \
    X(vkCreateInstance)              \
    X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumerateInstanceLayerProperties)

#define MACRO_VK_INSTANCE_FUNCTIONS(X)        \
    X(vkDestroyInstance)                      \
    X(vkEnumeratePhysicalDevices)             \
    X(vkGetPhysicalDeviceProperties)          \
    X(vkGetPhysicalDeviceFeatures2)           \
    X(vkGetPhysicalDeviceProperties2)         \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties)    \
    X(vkGetPhysicalDeviceFormatProperties)    \
    X(vkEnumerateDeviceExtensionProperties)   \
    X(vkCreateDevice)                         \
    X(vkGetDeviceProcAddr)

#define MACRO_VK_DEVICE_FUNCTIONS(X)  \
    X(vkDestroyDevice)                \
    X(vkGetDeviceQueue)               \
    X(vkCreateBuffer)                 \
    X(vkDestroyBuffer)                \
    X(vkGetBufferMemoryRequirements)  \
    X(vkAllocateMemory)               \
    X(vkFreeMemory)                   \
    X(vkBindBufferMemory)             \
    X(vkMapMemory)                    \
    X(vkCreateImage)                  \
    X(vkDestroyImage)                 \
    X(vkGetImageMemoryRequirements)   \
    X(vkBindImageMemory)              \
    X(vkCreateImageView)              \
    X(vkDestroyImageView)             \
    X(vkCreateShaderModule)           \
    X(vkDestroyShaderModule)          \
    X(vkCreateDescriptorSetLayout)    \
    X(vkDestroyDescriptorSetLayout)   \
    X(vkCreatePipelineLayout)         \
    X(vkDestroyPipelineLayout)        \
    X(vkCreateComputePipelines)       \
    X(vkCreateGraphicsPipelines)      \
    X(vkDestroyPipeline)              \
    X(vkCreateDescriptorPool)         \
    X(vkDestroyDescriptorPool)        \
    X(vkAllocateDescriptorSets)       \
    X(vkUpdateDescriptorSets)         \
    X(vkCreateCommandPool)            \
    X(vkDestroyCommandPool)           \
    X(vkAllocateCommandBuffers)       \
    X(vkResetCommandPool)             \
    X(vkBeginCommandBuffer)           \
    X(vkEndCommandBuffer)             \
    X(vkCmdBindPipeline)              \
    X(vkCmdBindDescriptorSets)        \
    X(vkCmdPushConstants)             \
    X(vkCmdDispatch)                  \
    X(vkCmdCopyBuffer)                \
    X(vkCmdCopyImageToBuffer)         \
    X(vkCmdFillBuffer)                \
    X(vkCmdPipelineBarrier2)          \
    X(vkCmdBeginRendering)            \
    X(vkCmdEndRendering)              \
    X(vkCmdSetViewport)               \
    X(vkCmdSetScissor)                \
    X(vkCmdDraw)                      \
    X(vkCmdDrawIndexed)               \
    X(vkCmdDrawIndirect)              \
    X(vkCmdDrawIndexedIndirect)       \
    X(vkCmdBindIndexBuffer)           \
    X(vkCmdResetQueryPool)            \
    X(vkCmdWriteTimestamp2)           \
    X(vkCreateQueryPool)              \
    X(vkDestroyQueryPool)             \
    X(vkGetQueryPoolResults)          \
    X(vkCmdCopyBufferToImage)         \
    X(vkCmdBlitImage)                 \
    X(vkCreateSampler)                \
    X(vkDestroySampler)               \
    X(vkCmdClearColorImage)           \
    X(vkCreateSemaphore)              \
    X(vkCreatePipelineCache)          \
    X(vkDestroyPipelineCache)         \
    X(vkGetPipelineCacheData)         \
    X(vkMergePipelineCaches)          \
    X(vkDestroySemaphore)             \
    X(vkCreateFence)                  \
    X(vkDestroyFence)                 \
    X(vkWaitForFences)                \
    X(vkResetFences)                  \
    X(vkQueueSubmit)                  \
    X(vkDeviceWaitIdle)

struct Api {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#define MACRO_VK_DECLARE(name) PFN_##name name = nullptr;
    MACRO_VK_GLOBAL_FUNCTIONS(MACRO_VK_DECLARE)
    MACRO_VK_INSTANCE_FUNCTIONS(MACRO_VK_DECLARE)
    MACRO_VK_DEVICE_FUNCTIONS(MACRO_VK_DECLARE)
#undef MACRO_VK_DECLARE
    // Optional: presenting to a window (VK_KHR_surface + one platform extension, VK_KHR_swapchain). Platform
    // surface functions are kept untyped: their prototypes need the platform's headers (Xlib, Wayland, windows.h).
#define MACRO_VK_SURFACE_FUNCTIONS(X)            \
    X(vkDestroySurfaceKHR)                       \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)      \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)      \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define MACRO_VK_SWAPCHAIN_FUNCTIONS(X) \
    X(vkCreateSwapchainKHR)             \
    X(vkDestroySwapchainKHR)            \
    X(vkGetSwapchainImagesKHR)          \
    X(vkAcquireNextImageKHR)            \
    X(vkQueuePresentKHR)
    // Optional: hardware ray tracing (VK_KHR_acceleration_structure + VK_KHR_ray_query; bufferDeviceAddress)
#define MACRO_VK_RAY_FUNCTIONS(X)                    \
    X(vkGetBufferDeviceAddress)                      \
    X(vkGetAccelerationStructureBuildSizesKHR)       \
    X(vkCreateAccelerationStructureKHR)              \
    X(vkDestroyAccelerationStructureKHR)             \
    X(vkCmdBuildAccelerationStructuresKHR)           \
    X(vkGetAccelerationStructureDeviceAddressKHR)
#define MACRO_VK_DECLARE_OPTIONAL(name) PFN_##name name = nullptr;
    MACRO_VK_SURFACE_FUNCTIONS(MACRO_VK_DECLARE_OPTIONAL)
    MACRO_VK_SWAPCHAIN_FUNCTIONS(MACRO_VK_DECLARE_OPTIONAL)
    MACRO_VK_RAY_FUNCTIONS(MACRO_VK_DECLARE_OPTIONAL)
#undef MACRO_VK_DECLARE_OPTIONAL
    PFN_vkVoidFunction vkCreateXlibSurfaceKHR = nullptr, vkCreateWaylandSurfaceKHR = nullptr, vkCreateWin32SurfaceKHR = nullptr,
                       vkCreateMetalSurfaceEXT = nullptr;
    PFN_vkCreateDebugUtilsMessengerEXT vkCreateDebugUtilsMessengerEXT = nullptr;   // optional (validation)
    PFN_vkDestroyDebugUtilsMessengerEXT vkDestroyDebugUtilsMessengerEXT = nullptr;

    void* library = nullptr;

    /// Opens the system loader. False if there is none.
    bool LoadLoader();
    /// Instance-level functions; false if one is missing.
    bool LoadInstance(VkInstance instance);
    bool LoadDevice(VkDevice device);
    void Unload();
};

} // namespace macro::gfx::vk
