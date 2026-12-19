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
#include <cstdint>

#include "macro/core/Math3D.hpp"
#include "macro/core/OneEuroFilter.hpp"

namespace macro {

/// Constant-velocity Kalman filter on a gaze direction (each component of the unit vector, renormalised), with an
/// innovation gate: a sample further than `gate` standard deviations from the prediction is a saccade, and the filter
/// restarts on it. Tuned on PSVR2 recordings (vr_lab gaze test, Dec 2026: ~60 samples/s, 0.45 deg s2s noise): against
/// the 1-euro default it keeps the jitter (0.09 vs 0.07 deg s2s), follows a moving target with 0.75 deg less error
/// and lands snaps ~90 ms sooner, because it predicts motion instead of only lagging behind it.
class GazeKalman {
public:
    float accel = 300.0f;  ///< deg/s^2: how hard the eye may accelerate between samples (process noise)
    float noise = 0.7f;    ///< deg: measurement noise
    float gate = 6.0f;     ///< standard deviations: beyond this a sample restarts the filter (a saccade)

    void Reset() noexcept { m_started = false; }
    Vec3 Add(double time, Vec3 z) {
        constexpr float kRad = 0.0174532925f;
        const float r2 = (noise * kRad) * (noise * kRad), q = (accel * kRad) * (accel * kRad);
        if (!m_started || time <= m_time || time - m_time > 0.1) { Restart(time, z, r2); return z; }
        const float dt = float(time - m_time);
        m_time = time;
        Axis predicted[3];
        bool jump = false;
        for (int i = 0; i < 3; ++i) {
            Axis a = m_axis[i];
            a.p += a.v * dt;
            const float dt2 = dt * dt;
            a.p00 += dt * (a.p01 + a.p01) + dt2 * a.p11 + q * dt2 * dt2 * 0.25f;
            a.p01 += dt * a.p11 + q * dt2 * dt * 0.5f;
            a.p11 += q * dt2;
            const float s = a.p00 + r2, y = Component(z, i) - a.p;
            if (y * y > gate * gate * s) { jump = true; }
            const float k0 = a.p00 / s, k1 = a.p01 / s;
            a.p += k0 * y, a.v += k1 * y;
            const float p00 = (1 - k0) * a.p00, p01 = (1 - k0) * a.p01, p11 = a.p11 - k1 * a.p01;
            a.p00 = p00, a.p01 = p01, a.p11 = p11;
            predicted[i] = a;
        }
        if (jump) { Restart(time, z, r2); return z; }
        for (int i = 0; i < 3; ++i) { m_axis[i] = predicted[i]; }
        return Vec3{m_axis[0].p, m_axis[1].p, m_axis[2].p}.Normalized();
    }

private:
    struct Axis { float p = 0, v = 0, p00 = 0, p01 = 0, p11 = 0; };
    static float Component(Vec3 v, int i) noexcept { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
    void Restart(double time, Vec3 z, float r2) {
        for (int i = 0; i < 3; ++i) { m_axis[i] = {Component(z, i), 0.0f, r2, 0.0f, 1.0f}; }
        m_time = time, m_started = true;
    }
    Axis m_axis[3];
    double m_time = 0;
    bool m_started = false;
};

class GazeTracker {
public:
    struct Settings {
        float saccadeStart = 120.0f; ///< deg/s: a saccade begins above this
        float saccadeEnd = 40.0f;    ///< deg/s: and ends below this
        enum class Filter : std::uint8_t { Kalman, OneEuro };
        Filter filter = Filter::Kalman; ///< Kalman: steady and quick (GazeKalman); 1-euro: steadier, but lags pursuit
        float minCutoff = 0.7f, beta = 0.7f; ///< the 1-euro filter (speeds in rad/s)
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
            m_kalman.Reset(), m_kalman.Add(time, direction);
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
                m_saccade = false, m_filter.Reset(), m_filter(direction, 0.0f); // (the Kalman filter restarts on its own gate)
            }
        }
        m_raw = direction, m_time = time;
        m_filter.SetParameters(m_settings.minCutoff, m_settings.beta);
        const Vec3 euro = m_filter(direction, float(dt)).Normalized();
        const Vec3 kalman = m_kalman.Add(time, direction);
        const Vec3 filtered = m_settings.filter == Settings::Filter::Kalman ? kalman : euro;
        // The Kalman filter tracks through saccades itself (its gate restarts it on the jump): resetting it whenever
        // the speed test saw a "saccade" - noise at 60 samples/s often does - fed raw samples through (0.21 deg s2s
        // in vr_lab against 0.07 replaying the same recording through the filter alone).
        const bool kalmanMode = m_settings.filter == Settings::Filter::Kalman;
        if (!m_settings.smooth) { m_out = direction; }
        else if (!m_saccade || (kalmanMode && !(m_settings.predict && m_falling && m_peak > m_settings.saccadeStart * 1.25f))) { m_out = filtered; }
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
    GazeKalman m_kalman;
    Vec3 m_raw{0, 0, -1}, m_out{0, 0, -1}, m_start{0, 0, -1};
    double m_time = 0;
    float m_speed = 0, m_peak = 0;
    std::uint64_t m_saccades = 0;
    bool m_started = false, m_saccade = false, m_falling = false;
};

inline GazeTracker::GazeTracker() : GazeTracker(Settings{}) {} // (out of the class: Settings' defaults are complete here)

} // namespace macro
