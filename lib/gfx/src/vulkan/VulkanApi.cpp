#include "VulkanApi.hpp"
#include <initializer_list>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace macro::gfx::vk {

namespace {
void* OpenLibrary() {
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryA("vulkan-1.dll"));
#elif defined(__APPLE__)
    for (const char* name : {"libvulkan.1.dylib", "libvulkan.dylib", "libMoltenVK.dylib"}) {
        if (void* h = dlopen(name, RTLD_NOW | RTLD_LOCAL)) { return h; }
    }
    return nullptr;
#else
    for (const char* name : {"libvulkan.so.1", "libvulkan.so"}) {
        if (void* h = dlopen(name, RTLD_NOW | RTLD_LOCAL)) { return h; }
    }
    return nullptr;
#endif
}

void* Symbol(void* library, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}
} // namespace

bool Api::LoadLoader() {
    library = OpenLibrary();
    if (!library) { return false; }
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(Symbol(library, "vkGetInstanceProcAddr"));
    if (!vkGetInstanceProcAddr) { return false; }
    bool ok = true;
#define MACRO_VK_LOAD(name) ok = ok && (name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name))) != nullptr;
    MACRO_VK_GLOBAL_FUNCTIONS(MACRO_VK_LOAD)
#undef MACRO_VK_LOAD
    return ok;
}

bool Api::LoadInstance(VkInstance instance) {
    bool ok = true;
#define MACRO_VK_LOAD(name) ok = ok && (name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name))) != nullptr;
    MACRO_VK_INSTANCE_FUNCTIONS(MACRO_VK_LOAD)
#undef MACRO_VK_LOAD
#define MACRO_VK_LOAD_OPTIONAL(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
    MACRO_VK_SURFACE_FUNCTIONS(MACRO_VK_LOAD_OPTIONAL)
#undef MACRO_VK_LOAD_OPTIONAL
    vkCreateXlibSurfaceKHR = vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR");
    vkCreateWaylandSurfaceKHR = vkGetInstanceProcAddr(instance, "vkCreateWaylandSurfaceKHR");
    vkCreateWin32SurfaceKHR = vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR");
    vkCreateMetalSurfaceEXT = vkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT");
    vkCreateDebugUtilsMessengerEXT = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    vkDestroyDebugUtilsMessengerEXT = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    return ok;
}

bool Api::LoadDevice(VkDevice device) {
    bool ok = true;
#define MACRO_VK_LOAD(name) ok = ok && (name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name))) != nullptr;
    MACRO_VK_DEVICE_FUNCTIONS(MACRO_VK_LOAD)
#undef MACRO_VK_LOAD
#define MACRO_VK_LOAD_OPTIONAL(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
    MACRO_VK_SWAPCHAIN_FUNCTIONS(MACRO_VK_LOAD_OPTIONAL)
    MACRO_VK_RAY_FUNCTIONS(MACRO_VK_LOAD_OPTIONAL)
#undef MACRO_VK_LOAD_OPTIONAL
    return ok;
}

void Api::Unload() {
#if defined(_WIN32)
    if (library) { FreeLibrary(static_cast<HMODULE>(library)); }
#else
    if (library) { dlclose(library); }
#endif
    library = nullptr;
}

} // namespace macro::gfx::vk
