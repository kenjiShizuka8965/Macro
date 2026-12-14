#include "macro/core/render/NativeGraphics.hpp"

namespace macro {

namespace {
VulkanDeviceRequest& Request() {
    static VulkanDeviceRequest request;
    return request;
}
} // namespace

void SetVulkanDeviceRequest(VulkanDeviceRequest request) { Request() = std::move(request); }
const VulkanDeviceRequest& GetVulkanDeviceRequest() { return Request(); }

} // namespace macro
