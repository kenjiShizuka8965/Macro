#pragma once
// Single-producer single-consumer lock-free ring buffer of floats: one thread writes (an audio callback), one reads
// (the game thread), neither ever waits. Capacity is fixed at construction (rounded up to a power of two).

#include <atomic>
#include <cstddef>
#include <span>
#include <vector>

namespace macro {

class AudioRingBuffer {
public:
    explicit AudioRingBuffer(std::size_t capacity = 1 << 16) {
        std::size_t c = 1;
        while (c < capacity) { c <<= 1; }
        m_data.assign(c, 0.0f), m_mask = c - 1;
    }
    /// Producer: writes as much as fits; returns how many samples were written (the rest is dropped: overrun).
    std::size_t Write(std::span<const float> samples) {
        const std::size_t w = m_write.load(std::memory_order_relaxed), r = m_read.load(std::memory_order_acquire);
        const std::size_t n = std::min(samples.size(), m_data.size() - (w - r));
        for (std::size_t i = 0; i < n; ++i) { m_data[(w + i) & m_mask] = samples[i]; }
        m_write.store(w + n, std::memory_order_release);
        if (n < samples.size()) { m_dropped.fetch_add(samples.size() - n, std::memory_order_relaxed); }
        return n;
    }
    /// Consumer: reads up to out.size() samples; returns how many.
    std::size_t Read(std::span<float> out) {
        const std::size_t r = m_read.load(std::memory_order_relaxed), w = m_write.load(std::memory_order_acquire);
        const std::size_t n = std::min(out.size(), w - r);
        for (std::size_t i = 0; i < n; ++i) { out[i] = m_data[(r + i) & m_mask]; }
        m_read.store(r + n, std::memory_order_release);
        return n;
    }
    std::size_t Available() const { return m_write.load(std::memory_order_acquire) - m_read.load(std::memory_order_acquire); }
    std::size_t Capacity() const { return m_data.size(); }
    /// Samples lost because the reader was too slow (since construction).
    std::size_t Dropped() const { return m_dropped.load(std::memory_order_relaxed); }
    /// Consumer: discard everything buffered.
    void Clear() { m_read.store(m_write.load(std::memory_order_acquire), std::memory_order_release); }

private:
    std::vector<float> m_data;
    std::size_t m_mask = 0;
    std::atomic<std::size_t> m_write{0}, m_read{0}, m_dropped{0};
};

} // namespace macro
