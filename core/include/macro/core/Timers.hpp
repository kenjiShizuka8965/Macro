#pragma once
// A small timer set for game loops: one-shot and repeating timers, several firings across one long frame, pause.
//
//   Timers timers;                       // ids are the caller's (an enum value, a spawn id, ...)
//   timers.Start(kSpawn, 2.0f, Timers::Once, [&] { SpawnWave(); });
//   timers.Start(kReload, 0.8f, 0.8f, [&] { UpdateAmmo(); });   // repeating every 0.8 s
//   timers.Tick(dt);                     // fires what elapsed this frame, callbacks included
//   timers.Pause(kReload);               // clock stops; Resume keeps the remaining time
//
// Semantics follow Bevy's Timer (bevy_time timer.rs, MIT/Apache): a repeating timer fires once per elapsed period
// even across a long frame (the overshoot carries into the next interval), a one-shot fires once and is done. A
// zero (or negative) duration fires on the next Tick - never an infinite loop (firings per Tick are capped, and a
// period far below the frame time then drops firings instead of spinning). Callbacks run inside Tick, so a callback
// may Start / Cancel / Pause timers safely: the firing list is snapshotted and re-checked per firing.
#include <algorithm>
#include <functional>
#include <vector>

namespace macro {

class Timers {
public:
    static constexpr float Once = 0.0f; ///< Start's `repeat` argument: fire once

    using Callback = std::function<void()>;

    /// A timer with id `id` (replacing any previous one): fires once at `duration` (repeat == Once), or every
    /// `repeat` seconds.
    void Start(int id, float duration, float repeat, Callback callback) {
        Cancel(id);
        m_timers.push_back(Timer{id, std::max(duration, 0.0f), std::max(repeat, 0.0f), std::move(callback), false});
    }
    void Cancel(int id) { std::erase_if(m_timers, [id](const Timer& t) { return t.id == id; }); }
    void Pause(int id) { for (Timer& t : m_timers) { if (t.id == id) { t.paused = true; } } }
    void Resume(int id) { for (Timer& t : m_timers) { if (t.id == id) { t.paused = false; } } }
    void PauseAll() { for (Timer& t : m_timers) { t.paused = true; } }
    void ResumeAll() { for (Timer& t : m_timers) { t.paused = false; } }
    void Clear() { m_timers.clear(); }
    std::size_t Size() const noexcept { return m_timers.size(); }
    /// Seconds left on the timer (0 when there is no such timer).
    float Remaining(int id) const {
        for (const Timer& t : m_timers) { if (t.id == id) { return t.remaining; } }
        return 0.0f;
    }

    /// Advances every running timer by dt (seconds) and fires what elapsed.
    void Tick(float dt) {
        if (dt <= 0.0f) { return; }
        std::vector<int> firing; // snapshotted: callbacks may Start / Cancel timers (and reallocate m_timers)
        for (Timer& t : m_timers) {
            if (t.paused) { continue; }
            t.remaining -= dt;
            if (t.remaining <= 0.0f) { firing.push_back(t.id); }
        }
        for (const int id : firing) {
            Timer* t = Find(id); // re-found per firing: an earlier callback may have cancelled or paused it
            if (!t || t->paused) { continue; }
            if (t->repeat <= Once) { // one-shot: fire once, then done (unless the callback restarted it)
                t->callback(); // (valid: nothing runs between Find and the call)
                if (Timer* after = Find(id); after && !after->paused && after->remaining <= 0.0f) { Cancel(id); }
                continue;
            }
            int fires = 0;
            while (fires < kMaxFiresPerTick) { // repeating: one call per elapsed period, the overshoot carries
                t = Find(id);
                if (!t || t->paused || t->remaining > 0.0f) { break; } // cancelled / paused / satisfied / restarted
                t->remaining += t->repeat;
                t->callback();
                ++fires;
            }
            if (fires == kMaxFiresPerTick) { // a period far below the frame time: drop the rest, do not spin
                if (Timer* left = Find(id); left && left->remaining <= 0.0f) { left->remaining = left->repeat; }
            }
        }
    }

private:
    static constexpr int kMaxFiresPerTick = 16;
    struct Timer {
        int id;
        float remaining;
        float repeat;   ///< Once, or the period in seconds
        Callback callback;
        bool paused;
    };
    Timer* Find(int id) {
        for (Timer& t : m_timers) { if (t.id == id) { return &t; } }
        return nullptr;
    }
    std::vector<Timer> m_timers;
};

} // namespace macro
