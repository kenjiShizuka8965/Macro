#pragma once
// Whether std::thread / std::mutex / std::condition_variable exist on this target. The WebAssembly
// build's C++ library is single-threaded; there, threads come from Web Workers (see JobSystem).
#if defined(__wasm__)
#define MACRO_HAS_STD_THREADS 0
#else
#define MACRO_HAS_STD_THREADS 1
#endif

// WebAssembly built with the atomics feature and shared memory (the "_mt" web build): extra threads are Web
// Workers, each instantiating the same module against the same memory. The engine's JobSystem spawns them.
#if defined(__wasm__) && defined(__wasm_atomics__)
#define MACRO_WEB_THREADS 1
#else
#define MACRO_WEB_THREADS 0
#endif

#if MACRO_WEB_THREADS
#include "macro/core/SpinLock.hpp"
namespace macro {
/// The web libc's allocator has no locks: every allocation that can happen on a worker goes through this
/// lock (C++ operator new/delete are replaced in JobSystem.cpp; Box2D gets locked callbacks).
SpinLock& HeapLock() noexcept;
} // namespace macro
#endif
