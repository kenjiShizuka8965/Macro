#pragma once
// Calibrates auto thread budgets during normal play, one budget at a time (see core ThreadBudget.hpp).
//
// For a budget: start at every thread, then halve (16, 8, 4, 2, 1; 10, 5, 3, 2, 1) while the count stays within
// best * 1.05 + 0.05 ms; after the first count that is slower, bisect between it and the fewest good count
// (10 good, 5 slow -> 7 -> 8 or 6 ...). Each count gets 5 warm-up frames and 20 measured frames in which the consumer
// did work; the median of its own time (not the frame time, which includes everything else) is the score. The
// result is the fewest threads within the tolerance of the best. A consumer idle for 600 frames is left for a later
// run (another renderer, a menu that never draws, ...).
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace macro {

class ThreadBudget;
class ThreadBudgets;
class Logger;

class ThreadCalibrator {
public:
    /// Once per frame on the main thread. True on the frame a budget was decided (save threads.txt then).
    bool Frame(ThreadBudgets& budgets, Logger& log);
    /// The budget being measured, or null.
    const ThreadBudget* Current() const noexcept { return m_current; }

    static constexpr int kWarmup = 5, kSamples = 20, kIdleFrames = 600;
    static constexpr double kRelative = 0.05, kAbsoluteMs = 0.05;

private:
    void Start(ThreadBudget& budget);
    ThreadBudget* m_current = nullptr;
    std::vector<const ThreadBudget*> m_skipped;
    std::vector<std::pair<std::uint32_t, double>> m_results; ///< (threads, median ms)
    std::vector<double> m_samples;
    std::uint32_t m_candidate = 0;
    int m_warm = 0, m_idle = 0;
};

} // namespace macro
