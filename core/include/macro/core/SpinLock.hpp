#pragma once
// Minimal mutual exclusion that works on every target, including single-threaded WebAssembly builds
// whose C++ library has no std::mutex. Meant for very short critical sections (queue push/pop).
#include <atomic>

namespace macro {

class SpinLock {
public:
    void lock() noexcept {
        while (m_flag.test_and_set(std::memory_order_acquire)) {
            while (m_flag.test(std::memory_order_relaxed)) {} // spin on a read: no cache-line ping-pong
        }
    }
    bool try_lock() noexcept { return !m_flag.test_and_set(std::memory_order_acquire); }
    void unlock() noexcept { m_flag.clear(std::memory_order_release); }

private:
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
