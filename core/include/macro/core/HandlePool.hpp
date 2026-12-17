#pragma once
// A generational handle pool (slotmap-style): stable ids into dense storage, stale handles rejected.
//
//   HandlePool<AudioVoice> voices;
//   const Handle v = voices.Allocate(AudioVoice{...});
//   if (AudioVoice* voice = voices.Get(v)) { voice->Stop(); }   // null after Release(v) - the slot moved on
//   voices.Release(v);
//
// Each slot carries a generation bumped on release; a handle is valid only while its generation matches, so a
// released slot's id is never silently reused for an old handle (the semantics of slotmap, zlib - the data layout
// here is a plain free-list). Wrapping: a generation that wraps to 0 retires the slot (never reused again), so a
// wrapped-around stale handle cannot come back to life - the known slotmap pitfall. Reset clears everything.
//
// Complements the ECS (Ecs.hpp): entities are world-scoped and component-keyed; this holds plain engine-side
// resources (audio voices, view slots, ...) that any module can own without pulling the ECS in.
#include <cstdint>
#include <vector>

namespace macro {

/// An opaque reference into a HandlePool: index + generation, 8 bytes, POD.
struct Handle {
    std::uint32_t index = 0xffffffffu;
    std::uint32_t generation = 0;
    constexpr bool IsValid() const noexcept { return index != 0xffffffffu; }
    constexpr bool operator==(const Handle&) const noexcept = default;
};

template <typename T>
class HandlePool {
public:
    /// A new slot holding `value`; never fails short of memory.
    Handle Allocate(T value) {
        if (!m_free.empty()) {
            const std::uint32_t slot = m_free.back();
            m_free.pop_back();
            m_slots[slot].value = std::move(value);
            m_slots[slot].alive = true;
            return Handle{slot, m_slots[slot].generation};
        }
        m_slots.push_back(Slot{std::move(value), 0, true});
        return Handle{std::uint32_t(m_slots.size() - 1), 0};
    }
    /// Frees the slot; false (and nothing changed) when the handle is stale.
    bool Release(Handle h) {
        if (!IsAlive(h)) { return false; }
        Slot& s = m_slots[h.index];
        s.alive = false;
        if (++s.generation == 0) { // wrapped: retire the slot so a wrapped stale handle cannot revive it
            s.retired = true;
            return true;
        }
        m_free.push_back(h.index);
        return true;
    }
    T* Get(Handle h) { return IsAlive(h) ? &m_slots[h.index].value : nullptr; }
    const T* Get(Handle h) const { return IsAlive(h) ? &m_slots[h.index].value : nullptr; }
    bool IsAlive(Handle h) const {
        return h.IsValid() && h.index < m_slots.size() && m_slots[h.index].alive && m_slots[h.index].generation == h.generation;
    }
    std::size_t Size() const noexcept { return m_slots.size() - m_free.size(); } ///< live slots
    void Reserve(std::size_t n) { m_slots.reserve(n); }
    /// Releases every live slot (each generation bumped: old handles stay stale - the slots are kept, not cleared, so
    /// a new allocation can never revive a handle from before the reset).
    void Reset() {
        for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
            if (m_slots[i].alive) { Release(Handle{i, m_slots[i].generation}); }
        }
    }
    /// Test hook: forces a slot's generation, so tests can exercise the wrap-to-zero retire path without
    /// four billion releases.
    void SetGenerationForTest(Handle h, std::uint32_t generation) {
        if (IsAlive(h)) { m_slots[h.index].generation = generation; }
    }

private:
    struct Slot {
        T value{};
        std::uint32_t generation = 0;
        bool alive = false;
        bool retired = false; // generation wrapped: the slot is never handed out again
    };
    std::vector<Slot> m_slots;
    std::vector<std::uint32_t> m_free;
};

} // namespace macro
