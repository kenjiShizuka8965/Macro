// Native builds: WebGPU is the Web's backend (Vulkan / Metal are used natively), so the factory says no.
#include "../Backend.hpp"

namespace macro::gfx {
int WebGpuErrors() { return 0; }
std::unique_ptr<IBackend> CreateWebGpuBackend(std::string& error) {
    error = "WebGPU is only used in the Web build";
    return nullptr;
}
} // namespace macro::gfx
