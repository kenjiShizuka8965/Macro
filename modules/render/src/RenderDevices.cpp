// The render device for a graphics API: only the APIs compiled in (build.zig -Dgraphics, MACRO_GRAPHICS_*) are
// reachable, so a build without OpenGL carries no GL device and a macOS build no Vulkan backend.
#include "macro/core/GraphicsBackends.hpp"
#include "macro/core/render/IRenderDevice.hpp"

namespace macro {

#if MACRO_GRAPHICS_OPENGL
std::unique_ptr<IRenderDevice> CreateGlRenderDevice(); // gl/GLRenderDevice.cpp
#endif

std::unique_ptr<IRenderDevice> CreateRenderDevice(GraphicsApi api) {
    switch (api) {
#if MACRO_GRAPHICS_OPENGL
        case GraphicsApi::OpenGL33:
        case GraphicsApi::OpenGLES3:
        case GraphicsApi::WebGL2: return CreateGlRenderDevice();
#endif
        case GraphicsApi::Vulkan:
        case GraphicsApi::Metal:
        case GraphicsApi::WebGPU:
        case GraphicsApi::Software: return CreateGfxRenderDevice(api); // (an API not compiled in fails to initialise)
        default: return std::make_unique<NullRenderDevice>();
    }
}

} // namespace macro
