#pragma once
// Frame-time analytics: what every frame spent its time on, kept for the last ~17 seconds (1024 frames).
//
//   profiler.BeginFrame();                          // the engine, once per frame
//   { FrameProfiler::Scope s(profiler, "Physics"); ... }     // CPU time of a block
//   profiler.Add("shapes 3", FrameProfiler::Kind::Gpu, ms);  // a measured GPU step
//   profiler.Add("GPU power", FrameProfiler::Kind::Value, watts);
//   profiler.EndFrame();
//
// A frame's time is the interval from its BeginFrame to the next one: everything, including waits (vsync, the
// frame limiter) - which are recorded as Kind::Wait so the work can be told apart from the waiting. Summaries give
// the averages, percentiles (the "1% low" is the 99th-percentile frame time) and the cost of every named sample.
// ToJson() writes a recording that tools/profiler/viewer.html opens and compares.
//
// Cheap enough to leave on: no allocation once the ring has warmed up, names are interned to 16-bit ids.
// Thread-safe for Add() (the render thread reports its own times); queries take the same lock.
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "macro/core/NonCopyable.hpp"
#include "macro/core/SpinLock.hpp"

namespace macro {
#ifndef MACRO_STRING_HASH_DEFINED
#define MACRO_STRING_HASH_DEFINED
/// Hash / equality that accept string_view keys without constructing a std::string - hot-path lookups
/// (per-frame profiler names, per-request file paths) stop allocating (std::unordered_map transparent lookup).
struct StringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
};
struct StringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};
#endif


/// Resident memory of this process in bytes (0 where unknown): Linux /proc, macOS task_info, Windows
/// GetProcessMemoryInfo. For the resource monitor.
std::size_t ProcessResidentBytes();

/// Budgets as data (game://budgets.txt): limits for profiler rows, checked live (overlay, log) and by
/// tools/budgets/check_budgets.py against recordings and the asset folder. One per line:
///   frame = 16.7              average frame interval (ms)
///   cpu = 8                   average main-thread work (ms)
///   render: draw calls = 2000 any row by name: its average (times are ms, values in their own unit)
///   peak frame = 33.3         "peak": the worst frame instead of the average
///   asset .png = 64 MB        (asset lines are for the build tool; the runtime skips them)
/// '#' starts a comment.
struct Budget {
    std::string name;
    double limit = 0.0;
    bool peak = false;
};
struct BudgetOverrun {
    std::string name;
    double value = 0.0, limit = 0.0;
    bool peak = false;
};
/// Parses budget lines; malformed lines are reported in `errors` ("line N: ...").
std::vector<Budget> ParseBudgets(std::string_view text, std::vector<std::string>* errors = nullptr);

class FrameProfiler : public NonCopyable {
public:
    /// Steady-clock milliseconds (in Profiler.cpp, so this header does not pull <chrono> into every module).
    static double NowMs();
    static constexpr std::size_t kFrames = 1024;
    /// Cpu: main-thread work. Wait: the main thread waiting (vsync, limiter, another thread) - not counted as its work.
    /// Thread: time on another thread (render thread), in parallel. Gpu: GPU time. Value: not a time (watts, counts).
    enum class Kind : std::uint8_t { Cpu, Gpu, Wait, Value, Thread };

    struct Sample {
        std::uint16_t name = 0;
        Kind kind = Kind::Cpu;
        float value = 0.0f; ///< milliseconds, or the value of a Kind::Value sample
    };
    struct Frame {
        std::uint64_t index = 0;
        double start = 0.0;   ///< seconds since the profiler was made
        float ms = 0.0f;      ///< frame interval (to the next BeginFrame; 0 while it is the current frame)
        float cpuMs = 0.0f;   ///< BeginFrame -> EndFrame minus the Wait samples in between: main-thread work
        std::vector<Sample> samples;
    };
    struct Row {
        std::string name; Kind kind; double average = 0.0, max = 0.0; std::uint32_t frames = 0;
        double budget = 0.0;  ///< the average's budget (0: none)
        bool overBudget = false; ///< average or peak over its budget
    };
    struct Summary {
        std::uint32_t frames = 0;
        double averageMs = 0.0, fps = 0.0;
        double p50Ms = 0.0, p99Ms = 0.0, p999Ms = 0.0, maxMs = 0.0; ///< "1% low" fps = 1000 / p99Ms
        double cpuAverageMs = 0.0;
        std::vector<Row> rows; ///< per name, most expensive first (Values after the times)
        std::vector<BudgetOverrun> overruns; ///< budgets broken over these frames
    };

    /// A scoped CPU timing. Nested scopes are fine (each records its own total).
    class Scope {
    public:
        Scope(FrameProfiler* profiler, std::string_view name) : m_profiler(profiler), m_name(name) {
            if (m_profiler && m_profiler->enabled) { m_start = NowMs(); }
        }
        ~Scope() {
            if (m_profiler && m_profiler->enabled) {
                m_profiler->Add(m_name, Kind::Cpu, NowMs() - m_start);
            }
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        FrameProfiler* m_profiler;
        std::string_view m_name;
        double m_start = 0.0;
    };

    bool enabled = true;

    FrameProfiler();
    void BeginFrame();
    void EndFrame();
    void Add(std::string_view name, Kind kind, double value);

    /// Frames ended so far that are still kept (oldest first); `count` of the newest.
    std::vector<Frame> Recent(std::size_t count) const;
    Summary Summarize(std::size_t count) const;
    /// A recording of the newest `count` frames as JSON (format: see tools/profiler/viewer.html).
    std::string ToJson(std::size_t count, std::string_view title) const;
    std::string NameOf(std::uint16_t id) const;
    /// Context saved with recordings ("display" -> "1920x1080 px, windowed, 60 Hz, vsync on"; "threads" -> ...):
    /// modules set it when it changes. Thread-safe.
    void SetInfo(std::string_view key, std::string value);
    /// "display: ...; threads: ..." (empty when nothing was set).
    std::string Info() const;
    /// Budgets that Summarize checks (and recordings carry, for the viewer and the build tool). Thread-safe.
    void SetBudgets(std::vector<Budget> budgets);
    std::vector<Budget> Budgets() const;

private:
    std::uint16_t Intern(std::string_view name);

    mutable SpinLock m_mutex; // (std::mutex is unavailable in the single-threaded Web build)
    std::vector<Frame> m_frames;            ///< ring of kFrames
    std::uint64_t m_next = 0;               ///< index of the current frame
    bool m_open = false;                    ///< BeginFrame called at least once
    bool m_ended = false;                   ///< EndFrame of the current frame called
    double m_waitedMs = 0.0;                ///< Wait samples between BeginFrame and EndFrame
    std::vector<std::string> m_names;
    std::vector<std::pair<std::string, std::string>> m_info;
    std::vector<Budget> m_budgets;
    std::unordered_map<std::string, std::uint16_t, StringHash, StringEqual> m_ids; // (transparent: string_view lookups, no allocation per Add)
    double m_origin = 0.0, m_frameStart = 0.0; ///< NowMs()
};

const char* ToString(FrameProfiler::Kind kind);

} // namespace macro
