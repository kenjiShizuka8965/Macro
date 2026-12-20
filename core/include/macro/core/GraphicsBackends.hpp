#pragma once
// Which graphics APIs this build compiled in (build.zig -Dgraphics defines MACRO_GRAPHICS_<API> as 0 or 1). A build
// that doesn't define them (CMake, Visual Studio, a game's own files) gets every API the platform can have.

#ifndef MACRO_GRAPHICS_OPENGL
#define MACRO_GRAPHICS_OPENGL 1
#endif
#ifndef MACRO_GRAPHICS_VULKAN
#if defined(__wasm__) || defined(__APPLE__)
#define MACRO_GRAPHICS_VULKAN 0
#else
#define MACRO_GRAPHICS_VULKAN 1
#endif
#endif
#ifndef MACRO_GRAPHICS_METAL
#if defined(__APPLE__)
#define MACRO_GRAPHICS_METAL 1
#else
#define MACRO_GRAPHICS_METAL 0
#endif
#endif
#ifndef MACRO_GRAPHICS_WEBGPU
#if defined(__wasm__)
#define MACRO_GRAPHICS_WEBGPU 1
#else
#define MACRO_GRAPHICS_WEBGPU 0
#endif
#endif

namespace macro {
/// The renderer this build starts with when nothing chose one: "gl" where OpenGL is compiled in (the most widely
/// working path), else "gfx" (Vulkan / Metal / WebGPU).
inline constexpr const char* kDefaultRenderer = MACRO_GRAPHICS_OPENGL ? "gl" : "gfx";
} // namespace macro
