#pragma once
// Thread budgets: how many threads each consumer of the job pool may use.
//
// More threads are not free: waking workers, splitting work and sharing caches cost time and power, so small
// jobs get slower (Box2D with Turbo Racers' 6 cars: 0.023 ms on one thread, 2 ms spread over a pool) and big ones
// stop scaling long before the core count. One pool serves everybody; each consumer (the software renderer, ...)
// gets a named budget and calls ParallelFor through budget.Jobs(), which uses at most budget.Threads() threads
// (the caller included) and measures how long the work took.
//
// A budget's setting is a fixed count (game default, --threads-for name=N, or an edited threads.txt) or auto.
// Auto budgets are calibrated during normal play (runtime/ThreadCalibrator): starting from every thread, halve the
// count while the consumer's own time stays within 5% (or 0.05 ms) of the best seen, and keep the smallest such
// count - the fewest threads that are about as fast, for performance per watt. The result is saved per machine
// (config://threads.txt) so later runs start with it.
//
// Run()/Wait() tasks are not capped: Box2D's solver tasks wait for each other and must all run at once, so the
// physics thread count is fixed when the world is created (PhysicsWorldDesc::threads).
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/JobSystem.hpp"

namespace macro {

class ThreadBudget : public NonCopyable {
public:
    static constexpr int kAuto = -1;

    ThreadBudget(std::string name, int setting, IJobSystem& pool);
    ~ThreadBudget();

    const std::string& Name() const noexcept { return m_name; }
    /// "threads: <name>", the profiler value with the current count.
    const std::string& ThreadsLabel() const noexcept { return m_label; }
    /// kAuto, or a fixed count >= 1.
    int Setting() const noexcept { return m_setting; }
    /// Threads ParallelFor through Jobs() uses now (1 .. MaxThreads()).
    std::uint32_t Threads() const noexcept { return m_threads.load(std::memory_order_relaxed); }
    void SetThreads(std::uint32_t threads);
    /// The pool's workers + the caller.
    std::uint32_t MaxThreads() const noexcept { return m_max; }

    /// The pool, capped to Threads() and timed. Pass this to the consumer instead of the engine's job system.
    IJobSystem& Jobs() noexcept { return *m_jobs; }
    /// Time spent on the consumer's work outside Jobs().ParallelFor (thread-safe).
    void AddTime(double ms) noexcept;
    /// Work time since the previous call, in ms (calibrator; thread-safe).
    double TakeTime() noexcept;

    /// The calibrator settled the count (or it came from a fixed setting / threads.txt).
    bool Decided() const noexcept { return m_decided; }
    void SetDecided(bool decided) noexcept { m_decided = decided; }

private:
    friend class ThreadBudgets;
    std::string m_name, m_label;
    int m_setting;
    std::uint32_t m_max;
    std::atomic<std::uint32_t> m_threads;
    std::atomic<std::uint64_t> m_nanoseconds{0};
    bool m_decided = false;
    std::unique_ptr<IJobSystem> m_jobs;
};

/// All budgets of one engine. Created by the engine (EngineContext::threads); modules call Get() in Initialize.
class ThreadBudgets : public NonCopyable {
public:
    explicit ThreadBudgets(IJobSystem& pool) : m_pool(pool) {}

    /// The budget called `name` (made on the first call). A setting given with Configure (command line) wins over
    /// `defaultSetting` (the module's or game's choice); a saved calibration (Load) fills in auto settings.
    ThreadBudget& Get(std::string_view name, int defaultSetting = ThreadBudget::kAuto);
    /// Command-line settings, before the modules ask for their budgets: kAuto or a count >= 1.
    void Configure(std::string name, int setting);
    /// threads.txt from an earlier run: used only if it was written on the same machine (MachineKey()).
    void Load(std::string_view text);
    /// threads.txt for the decided auto budgets (and the counts loaded for budgets not used this run).
    std::string Save() const;
    /// CPU name + hardware threads + build type: a different machine or a changed CPU calibrates again.
    static std::string MachineKey();

    const std::vector<std::unique_ptr<ThreadBudget>>& All() const noexcept { return m_budgets; }
    IJobSystem& Pool() noexcept { return m_pool; }

private:
    struct Entry {
        std::string name;
        int value;
    };
    IJobSystem& m_pool;
    std::vector<std::unique_ptr<ThreadBudget>> m_budgets;
    std::vector<Entry> m_configured; ///< command line
    std::vector<Entry> m_saved;      ///< threads.txt (same machine)
};

} // namespace macro
