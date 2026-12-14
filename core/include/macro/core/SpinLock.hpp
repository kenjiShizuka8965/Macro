#pragma once
// Minimal mutual exclusion that works on every target, including single-threaded WebAssembly builds
// whose C++ library has no std::mutex. Meant for very short critical sections (queue push/pop).
#include <atomic>
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif
#if !defined(__wasm__)
#include <thread>
#endif

namespace macro {

class SpinLock {
public:
    void lock() noexcept {
        while (m_flag.test_and_set(std::memory_order_acquire)) {
            // Spin on a read (no cache-line ping-pong) with the CPU's pause hint (saves power, frees the sibling
            // hyper-thread); after a short burst give the core away, so a lock held across a long section (a frame's
            // Execute) never burns a whole core. (14 Dec: under valgrind, which runs one thread at a time, the old bare spin was 64% of the main thread.)
            for (int spins = 0; m_flag.test(std::memory_order_relaxed); ++spins) {
                if (spins < 64) { Pause(); } else { GiveUpCore(); }
            }
        }
    }
    bool try_lock() noexcept { return !m_flag.test_and_set(std::memory_order_acquire); }
    void unlock() noexcept { m_flag.clear(std::memory_order_release); }

private:
    static void Pause() noexcept {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
        __asm__ __volatile__("yield");
#endif
    }
    static void GiveUpCore() noexcept { // (not "Yield": <windows.h> defines a Yield() macro)
#if !defined(__wasm__)
        std::this_thread::yield();
#else
        Pause();
#endif
    }
    std::atomic_flag m_flag;
};

/// RAII guard (std::lock_guard needs <mutex>, which single-threaded libc++ builds may not provide).
template <typename Lock>
class LockGuard {
public:
    explicit LockGuard(Lock& lock) noexcept : m_lock(lock) { m_lock.lock(); }
    ~LockGuard() { m_lock.unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    Lock& m_lock;
};

} // namespace macro
