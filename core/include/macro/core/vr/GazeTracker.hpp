#pragma once
// Turns raw eye-tracker samples into the gaze foveated rendering should use. Feed it every sample, with its own time
// (IVrSystem::TakeGazeSamples), and read Direction() once per frame.
//
//   - Fixations and saccades are told apart by angular speed (I-VT: Salvucci and Goldberg 2000). Onset above
//     `saccadeStart` deg/s, end below `saccadeEnd`.
//   - While fixating, a 1-euro filter (OneEuroFilter.hpp) steadies the gaze. The tracker's noise is mostly here, and
//     it is what makes a fovea wobble.
//   - During a saccade the raw gaze is followed, and the filter starts again at the landing point.
//   - Optionally the landing point is predicted (after Arabadzhiyska et al. 2017, "Saccade landing position prediction
//     for gaze-contingent rendering"). Once past the peak speed, the amplitude follows from the peak by the saccadic
//     main sequence, V_peak = V_max (1 - exp(-A / C)) (Bahill et al. 1975). The fovea moves there before the eye
//     arrives, hiding tens of milliseconds of tracker and render latency during saccadic suppression.
//
// Samples in degrees per second; directions are unit vectors (any one space, used consistently).
#include <algorithm>
#include <cmath>

#include "macro/core/Math3D.hpp"
#include "macro/core/OneEuroFilter.hpp"

namespace macro {

class GazeTracker {
public:
    struct Settings {
        float saccadeStart = 120.0f; ///< deg/s: a saccade begins above this
        float saccadeEnd = 40.0f;    ///< deg/s: and ends below this
        float minCutoff = 0.7f, beta = 0.7f; ///< the fixation filter (1-euro; speeds in rad/s)
        bool smooth = true;          ///< false: the raw samples
        bool predict = true;         ///< predict saccade landings
        float mainSequenceMax = 560.0f, mainSequenceC = 14.0f; ///< V_max (deg/s) and C (deg) of the main sequence
        double speedWindow = 0.02;   ///< seconds the speed is measured over
    };

    GazeTracker();
    explicit GazeTracker(Settings settings) : m_settings(settings), m_filter(settings.minCutoff, settings.beta) {}
    Settings& settings() noexcept { return m_settings; }

    /// One sample at `time` seconds.
    void Add(double time, Vec3 direction) {
        direction = direction.Normalized();
        const double dt = time - m_time;
        if (!m_started || dt > 0.1 || dt <= 0.0) { // first sample, a gap (blink, tracking loss), or out of order
            if (m_started && dt <= 0.0) { return; }
            m_started = true, m_saccade = false, m_time = time, m_raw = m_out = direction, m_filter.Reset(), m_filter(direction, 0.0f);
            m_history[0] = {time, direction}, m_head = 1, m_count = 1;
            return;
        }
        // speed over a ~20 ms baseline: sample-to-sample angles are mostly tracker noise at 100-250 Hz (0.5 deg of
        // noise between samples 5 ms apart reads as 100 deg/s - a false saccade)
        m_history[m_head] = {time, direction}, m_head = (m_head + 1) % kHistory, m_count = std::min(m_count + 1, kHistory);
        const History* base = nullptr;
        for (int k = 1; k < m_count; ++k) {
            const History& h = m_history[(m_head - 1 - k + kHistory) % kHistory];
            base = &h;
            if (time - h.time >= m_settings.speedWindow) { break; }
        }
        const float speed = base && time > base->time ? Angle(base->direction, direction) / float(time - base->time) : 0.0f; // deg/s
        m_speed = speed;
        // in a saccade the noise is small against the motion: a short baseline (~10 ms) tracks the peak without the lag
        const float fast = SpeedOver(time, direction, m_settings.speedWindow * 0.5);
        if (!m_saccade && speed > m_settings.saccadeStart) {
            m_saccade = true, m_start = base ? base->direction : m_raw, m_peak = std::max(speed, fast), m_falling = false, ++m_saccades; // (from where the eye left)
        }
        if (m_saccade) {
            m_falling = fast < m_peak * 0.97f && m_peak > 0;
            m_peak = std::max(m_peak, fast);
            if (speed < m_settings.saccadeEnd) { // landed: the filter starts here
                m_saccade = false, m_filter.Reset(), m_filter(direction, 0.0f);
            }
        }
        m_raw = direction, m_time = time;
        m_filter.SetParameters(m_settings.minCutoff, m_settings.beta);
        const Vec3 filtered = m_filter(direction, float(dt)).Normalized();
        if (!m_settings.smooth) { m_out = direction; }
        else if (!m_saccade) { m_out = filtered; }
        else if (m_settings.predict && m_falling && m_peak > m_settings.saccadeStart * 1.25f) { m_out = PredictLanding(direction); } // (past the peak: the amplitude is known)
        else { m_out = direction; }
    }

    /// The gaze to use now.
    Vec3 Direction() const noexcept { return m_out; }
    Vec3 Raw() const noexcept { return m_raw; }
    bool InSaccade() const noexcept { return m_saccade; }
    float Speed() const noexcept { return m_speed; } ///< deg/s, the last sample's
    std::uint64_t Saccades() const noexcept { return m_saccades; }
    void Reset() noexcept { m_started = false; }

    /// Degrees between two unit vectors (atan2 of cross and dot: accurate for small angles too).
    static float Angle(Vec3 a, Vec3 b) noexcept { return std::atan2(Cross(a, b).Length(), Dot(a, b)) * 57.2957795f; }

private:
    /// Degrees per second from the newest sample at least `window` seconds before `time` (or the oldest kept).
    float SpeedOver(double time, Vec3 direction, double window) const {
        const History* base = nullptr;
        for (int k = 1; k < m_count; ++k) {
            const History& h = m_history[(m_head - 1 - k + kHistory) % kHistory];
            base = &h;
            if (time - h.time >= window) { break; }
        }
        return base && time > base->time ? Angle(base->direction, direction) / float(time - base->time) : 0.0f;
    }

    /// The landing point: the saccade's start turned toward the eye's current direction by the main-sequence amplitude.
    Vec3 PredictLanding(Vec3 now) const {
        const float ratio = std::min(m_peak / m_settings.mainSequenceMax, 0.98f);
        const float amplitude = std::clamp(-m_settings.mainSequenceC * std::log(1.0f - ratio), 0.5f, 60.0f);
        const float sofar = Angle(m_start, now);
        if (sofar < 0.3f || amplitude <= sofar) { return now; } // (too early to know the axis, or already there)
        const Vec3 axis = Cross(m_start, now) * (1.0f / std::max(Cross(m_start, now).Length(), 1e-6f));
        return Quat::AxisAngle(axis, amplitude / 57.2957795f).Rotate(m_start).Normalized();
    }

    struct History { double time = 0; Vec3 direction{0, 0, -1}; };
    static constexpr int kHistory = 16;
    History m_history[kHistory];
    int m_head = 0, m_count = 0;
    Settings m_settings;
    OneEuroFilter3 m_filter;
    Vec3 m_raw{0, 0, -1}, m_out{0, 0, -1}, m_start{0, 0, -1};
    double m_time = 0;
    float m_speed = 0, m_peak = 0;
    std::uint64_t m_saccades = 0;
    bool m_started = false, m_saccade = false, m_falling = false;
};

inline GazeTracker::GazeTracker() : GazeTracker(Settings{}) {} // (out of the class: Settings' defaults are complete here)

} // namespace macro
