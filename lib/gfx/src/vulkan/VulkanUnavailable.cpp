// Targets without Vulkan (WebAssembly: the Web gets WebGPU): the factory always says no.
#include "../Backend.hpp"

namespace macro::gfx {
int VulkanValidationErrors() { return 0; }
std::unique_ptr<IBackend> CreateVulkanBackend(std::string& error) {
    error = "not available on this platform";
    return nullptr;
}
} // namespace macro::gfx
