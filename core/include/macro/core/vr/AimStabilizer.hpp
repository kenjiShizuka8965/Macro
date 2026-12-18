#pragma once
// Trigger-pull aim stabilisation for VR laser pointers. Squeezing the trigger bends the wrist and the index finger
// pulls the controller: the ray kicks up (and a little sideways) just as the click lands, so it misses small targets.
// The fix is the one runtimes use for "click stabilisation": when the trigger starts moving, keep the ray where it
// was a moment before the pull began, hold it through the click, then ease back to the live pose. A large deliberate
// move (dragging a slider) breaks the hold at once. A fixed pitch offset tunes controllers whose aim pose sits high.
//
//     AimStabilizer aim;
//     const Quat ray = aim.Update(time, controller.aim.orientation, controller.trigger);

#include "macro/core/Math3D.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace macro {

class AimStabilizer {
public:
    struct Settings {
        float pullStart = 0.06f;    ///< trigger travel that counts as the pull starting
        float release = 0.04f;      ///< below this (after a pull) the trigger is back at rest
        double lookBack = 0.05;     ///< seconds before the pull began: the ray the user had aimed
        double hold = 0.12;         ///< keep holding this long after the trigger is let go
        double easeBack = 0.15;     ///< then blend to the live pose over this long
        float breakDegrees = 8.0f;  ///< a move this large while held is deliberate: follow it
        float pitchOffsetDeg = 0;   ///< + tilts the ray down (aim poses that point high)
    };
    AimStabilizer() : AimStabilizer(Settings{}) {}
    explicit AimStabilizer(Settings settings) : m_settings(settings) {}
    Settings& settings() noexcept { return m_settings; }

    /// The ray orientation to use this frame. `time` in seconds, `trigger` 0..1.
    Quat Update(double time, Quat live, float trigger) {
        live = live * Quat::AxisAngle({1, 0, 0}, -m_settings.pitchOffsetDeg * 0.0174533f);
        m_history[m_head] = {time, live}, m_head = (m_head + 1) % m_history.size();
        if (!m_pulling && trigger >= m_settings.pullStart && trigger > m_lastTrigger) { // the pull begins
            m_pulling = true, m_held = Before(time - m_settings.lookBack), m_holding = true;
        }
        if (m_pulling && trigger < m_settings.release) { m_pulling = false, m_releasedAt = time; }
        m_lastTrigger = trigger;
        if (!m_holding) { return live; }
        if (Angle(m_held, live) > m_settings.breakDegrees) { m_holding = false; return live; } // a drag: follow it
        if (m_pulling) { return m_held; }
        const double since = time - m_releasedAt - m_settings.hold;
        if (since <= 0) { return m_held; }
        if (since >= m_settings.easeBack) { m_holding = false; return live; }
        return Slerp(m_held, live, float(since / m_settings.easeBack));
    }
    bool Holding() const noexcept { return m_holding; }
    void Reset() noexcept { m_holding = m_pulling = false, m_lastTrigger = 0, m_history = {}; }

    static float Angle(Quat a, Quat b) noexcept {
        const Vec3 x = a.Rotate({0, 0, -1}), y = b.Rotate({0, 0, -1});
        return std::atan2(Cross(x, y).Length(), Dot(x, y)) * 57.2957795f;
    }

private:
    struct Entry { double time = -1e9; Quat orientation; };
    /// The newest recorded orientation at or before `time` (the oldest kept if none is that old).
    Quat Before(double time) const {
        const Entry* best = nullptr;
        const Entry* oldest = nullptr;
        for (const Entry& e : m_history) {
            if (e.time < -1e8) { continue; }
            if (!oldest || e.time < oldest->time) { oldest = &e; }
            if (e.time <= time && (!best || e.time > best->time)) { best = &e; }
        }
        return best ? best->orientation : oldest ? oldest->orientation : Quat{};
    }

    Settings m_settings;
    std::array<Entry, 32> m_history{}; ///< ~0.25 s at 120 Hz
    std::size_t m_head = 0;
    Quat m_held;
    double m_releasedAt = 0;
    float m_lastTrigger = 0;
    bool m_pulling = false, m_holding = false;
};

} // namespace macro
