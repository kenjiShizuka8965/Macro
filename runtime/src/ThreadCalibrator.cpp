#include "ThreadCalibrator.hpp"

#include <algorithm>
#include <cstdio>
#include "macro/core/Log.hpp"
#include "macro/core/ThreadBudget.hpp"

namespace macro {

void ThreadCalibrator::Start(ThreadBudget& budget) {
    m_current = &budget;
    m_results.clear();
    m_samples.clear();
    m_candidate = budget.MaxThreads();
    m_warm = 0, m_idle = 0;
    budget.SetThreads(m_candidate);
    (void)budget.TakeTime(); // drop work from before
}

bool ThreadCalibrator::Frame(ThreadBudgets& budgets, Logger& log) {
    if (!m_current) {
        for (const auto& b : budgets.All()) {
            const bool skipped = std::find(m_skipped.begin(), m_skipped.end(), b.get()) != m_skipped.end();
            if (b->Setting() == ThreadBudget::kAuto && !b->Decided() && !skipped) {
                if (b->MaxThreads() <= 1) { // nothing to choose
                    b->SetDecided(true);
                    continue;
                }
                Start(*b);
                log.Info("Engine", "Calibrating threads for '{}' during play: {} .. 1", b->Name(), b->MaxThreads());
                break;
            }
        }
        if (!m_current) { return false; }
    }
    ThreadBudget& b = *m_current;
    const double ms = b.TakeTime();
    if (ms <= 0.0) { // the consumer did nothing this frame
        if (++m_idle > kIdleFrames && m_results.empty() && m_samples.empty()) {
            log.Info("Engine", "Threads for '{}': not used for {} frames, calibrating on a later run", b.Name(), kIdleFrames);
            m_skipped.push_back(&b);
            m_current = nullptr;
        }
        return false;
    }
    if (m_warm < kWarmup) {
        ++m_warm;
        return false;
    }
    m_samples.push_back(ms);
    if (m_samples.size() < static_cast<std::size_t>(kSamples)) { return false; }

    std::nth_element(m_samples.begin(), m_samples.begin() + kSamples / 2, m_samples.end());
    const double median = m_samples[kSamples / 2];
    m_results.emplace_back(m_candidate, median);
    m_samples.clear();
    m_warm = 0;
    double best = median;
    for (const auto& r : m_results) { best = std::min(best, r.second); }
    const double tolerance = best * (1.0 + kRelative) + kAbsoluteMs;
    // Fewest threads measured so far that is within the tolerance, and the most that was not (0 = none yet).
    std::uint32_t good = 0, bad = 0;
    for (const auto& r : m_results) {
        if (r.second <= tolerance) { good = good ? std::min(good, r.first) : r.first; }
    }
    for (const auto& r : m_results) {
        if (r.second > tolerance && r.first < good) { bad = std::max(bad, r.first); }
    }
    std::uint32_t next = 0;
    if (bad == 0 && good > 1) {
        next = (good + 1) / 2; // halving phase: still about as fast, try half as many threads
    } else if (bad != 0 && good > bad + 1) {
        next = (good + bad) / 2; // too slow at `bad`: bisect between it and the fewest good count (10 good, 5 bad -> 7)
    }
    if (next != 0) {
        m_candidate = next;
        b.SetThreads(m_candidate);
        return false;
    }
    const std::uint32_t chosen = good ? good : b.MaxThreads();
    b.SetThreads(chosen);
    b.SetDecided(true);
    std::string detail;
    for (const auto& r : m_results) {
        char text[48];
        std::snprintf(text, sizeof(text), "%s%u: %.2f ms", detail.empty() ? "" : ", ", r.first, r.second);
        detail += text;
    }
    log.Info("Engine", "Threads for '{}': {} of {} ({})", b.Name(), chosen, b.MaxThreads(), detail);
    m_current = nullptr;
    return true;
}

} // namespace macro
