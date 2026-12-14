#pragma once
// Low-latency frame pacing (the idea behind NVIDIA Reflex / "just in time" frames): with vsync, a frame that polls
// input right after the previous vsync and finishes early waits in Present until the next one, so the input it
// shows is almost a whole refresh old. The pacer learns how long frames take (input poll -> present call) and how
// long a refresh is (present -> present), then sleeps *before* the next input poll so the frame finishes just
// before vsync:  sleep = refresh - (95th percentile of the recent work) - margin.  A frame that comes in late
// raises the estimate at once, so a missed vsync is not repeated. Pure logic (times in seconds): the render module
// feeds it and does the sleep.
#include <array>
#include <cstddef>

namespace macro {

class FramePacer {
public:
    /// One frame: input poll time, when Present was called, when it returned (the vsync).
    void Record(double inputSeconds, double presentCall, double presentReturn);
    /// How long to sleep now, before the next frame's input poll (0 = don't: no vsync wait seen, too little data,
    /// or the frame budget is full).
    double SleepSeconds() const { return m_sleep; }
    double RefreshSeconds() const { return m_refresh; }
    double WorkP95() const { return m_workP95; }
    double margin = 0.0015; ///< safety before vsync (sleep timer slop, compositor)

private:
    static constexpr std::size_t kHistory = 64;
    std::array<double, kHistory> m_work{};
    std::array<double, kHistory> m_interval{};
    std::size_t m_count = 0, m_next = 0;
    double m_lastReturn = 0.0, m_refresh = 0.0, m_workP95 = 0.0, m_sleep = 0.0;
    int m_waitedFrames = 0; ///< recent frames whose Present blocked (vsync is on)
};

} // namespace macro
