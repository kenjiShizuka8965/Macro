#include "macro/core/DynamicLibrary.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif (defined(__EMSCRIPTEN__) || defined(__wasm__))
// no dynamic libraries
#else
#include <dlfcn.h>
#endif

namespace macro {

bool DynamicLibrary::IsSupported() noexcept {
#if (defined(__EMSCRIPTEN__) || defined(__wasm__))
    return false;
#else
    return true;
#endif
}

std::string DynamicLibrary::PlatformFileName(std::string_view baseName) {
#if defined(_WIN32)
    return std::string(baseName) + ".dll";
#elif defined(__APPLE__)
    return "lib" + std::string(baseName) + ".dylib";
#else
    return "lib" + std::string(baseName) + ".so";
#endif
}

bool DynamicLibrary::Open(const std::string& nativePath) {
    Close();
#if defined(_WIN32)
    m_handle = reinterpret_cast<void*>(LoadLibraryA(nativePath.c_str()));
    if (!m_handle) { m_error = "LoadLibrary failed (" + std::to_string(GetLastError()) + ")"; }
#elif (defined(__EMSCRIPTEN__) || defined(__wasm__))
    m_error = "dynamic libraries are not supported on this platform";
#else
    m_handle = dlopen(nativePath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m_handle) { const char* e = dlerror(); m_error = e ? e : "dlopen failed"; }
#endif
    return m_handle != nullptr;
}

void DynamicLibrary::Close() {
    if (!m_handle) { return; }
#if defined(_WIN32)
    FreeLibrary(reinterpret_cast<HMODULE>(m_handle));
#elif !(defined(__EMSCRIPTEN__) || defined(__wasm__))
    dlclose(m_handle);
#endif
    m_handle = nullptr;
}

void* DynamicLibrary::Symbol(const char* name) const {
    if (!m_handle) { return nullptr; }
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(m_handle), name));
#elif (defined(__EMSCRIPTEN__) || defined(__wasm__))
    (void)name;
    return nullptr;
#else
    return dlsym(m_handle, name);
#endif
}

} // namespace macro
