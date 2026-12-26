#pragma once
// Dependency-based barriers: which heap ranges a step reads and writes, and whether a step needs a barrier against
// the steps recorded since the last one. Backends that can leave barriers out (Vulkan: a pipeline barrier between
// dispatches; Metal: a memory barrier inside a concurrent compute encoder) share this. A barrier is needed for
// read-after-write, write-after-write and write-after-read on overlapping word ranges; storage buffers count whole,
// written when the kernel has stores or atomics. MACRO_GFX_FULL_BARRIERS=1: always a barrier (A/B, debugging).
#include <cstdint>
#include "macro/gfx/Switches.hpp"
#include <cstdlib>
#include <vector>

#include "HeapLayout.hpp"
#include "Plan.hpp"

namespace macro::gfx {

struct WordRange { std::uint64_t from = 0, to = 0; };

class BarrierTracker {
public:
    BarrierTracker() : m_full(GetSwitches().fullBarriers) {}

    /// The ranges `s` reads and writes (`slotOffset[slot]`: the slot's first word). Returns false for a step that is
    /// not a dispatch or an upload: the caller puts a full barrier before it (and after it, before the next step).
    template <class Offsets> bool Describe(const Plan& plan, const Step& s, const Offsets& slotOffset, bool uploadsToo) {
        m_reads.clear(), m_writes.clear();
        auto range = [&](std::uint32_t slot) { const std::uint64_t at = slotOffset[slot]; return WordRange{at, at + ImageWords(plan.buffers[slot])}; };
        if (uploadsToo && (s.kind == StepKind::Upload || s.kind == StepKind::Texture)) { // a copy from host-written staging
            if (s.output < plan.buffers.size()) { m_writes.push_back(range(s.output)); }
            return true;
        }
        if (s.kind != StepKind::Kernel && s.kind != StepKind::Compute) { return false; }
        const bool stores = (s.kernel.OpKinds() & 4u) != 0;
        for (std::size_t j = 0; j < s.inputs.size(); ++j) {
            if (s.inputs[j] >= plan.buffers.size()) { continue; }
            m_reads.push_back(range(s.inputs[j]));
            if (stores && j + s.storage >= s.inputs.size()) { m_writes.push_back(range(s.inputs[j])); }
        }
        if (s.output < plan.buffers.size()) { m_writes.push_back(range(s.output)); }
        return true;
    }
    /// After Describe: does this step need a barrier against the pending ones?
    bool Hazard() const {
        return m_full || Overlap(m_reads, m_pendingWrites) || Overlap(m_writes, m_pendingWrites) || Overlap(m_writes, m_pendingReads);
    }
    /// After Describe: the step is recorded (after a barrier if Hazard() said so: call Reset() first then).
    void Add() {
        m_pendingReads.insert(m_pendingReads.end(), m_reads.begin(), m_reads.end());
        m_pendingWrites.insert(m_pendingWrites.end(), m_writes.begin(), m_writes.end());
    }
    void Reset() { m_pendingReads.clear(), m_pendingWrites.clear(); }
    bool Full() const noexcept { return m_full; }

private:
    static bool Overlap(const std::vector<WordRange>& a, const std::vector<WordRange>& b) {
        for (const WordRange& x : a) { for (const WordRange& y : b) { if (x.from < y.to && y.from < x.to) { return true; } } }
        return false;
    }
    std::vector<WordRange> m_reads, m_writes, m_pendingReads, m_pendingWrites;
    bool m_full = false;
};

} // namespace macro::gfx
