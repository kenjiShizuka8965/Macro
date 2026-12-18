#pragma once
// The 1€ filter (Casiez, Roussel and Vogel, CHI 2012): a low-pass filter whose cut-off rises with the signal's
// speed, so it is steady while the signal holds still (fixations, a resting hand) and follows quickly when it moves
// fast (saccades, swings). For noisy tracking: eye gaze, hand poses, mouse or touch.
//
//   OneEuroFilter3 gaze{1.0f, 4.0f};        // min cut-off 1 Hz, speed coefficient 4
//   const Vec3 steady = gaze(rawDirection, dt);
//
// Tuning (from the paper): set beta = 0, lower minCutoff until the jitter at rest is acceptable, then raise beta
// until fast movements no longer lag.
#include <cmath>

#include "macro/core/Math3D.hpp"

namespace macro {

namespace detail {
/// The smoothing factor of an exponential filter with cut-off `cutoff` Hz at time step `dt` seconds.
inline float OneEuroAlpha(float cutoff, float dt) noexcept {
    const float tau = 1.0f / (6.2831853f * cutoff);
    return 1.0f / (1.0f + tau / dt);
}
} // namespace detail

/// One value.
class OneEuroFilter {
public:
    explicit OneEuroFilter(float minCutoff = 1.0f, float beta = 0.0f, float derivativeCutoff = 1.0f) noexcept
        : m_minCutoff(minCutoff), m_beta(beta), m_dCutoff(derivativeCutoff) {}
    float operator()(float x, float dt) noexcept {
        if (!m_started || !(dt > 0)) { m_x = x, m_dx = 0, m_started = true; return x; }
        const float dx = (x - m_x) / dt;
        m_dx += detail::OneEuroAlpha(m_dCutoff, dt) * (dx - m_dx);
        m_x += detail::OneEuroAlpha(m_minCutoff + m_beta * std::fabs(m_dx), dt) * (x - m_x);
        return m_x;
    }
    void Reset() noexcept { m_started = false; }
    void SetParameters(float minCutoff, float beta) noexcept { m_minCutoff = minCutoff, m_beta = beta; }

private:
    float m_minCutoff, m_beta, m_dCutoff;
    float m_x = 0, m_dx = 0;
    bool m_started = false;
};

/// A 3D value (a position, or a direction: renormalise the result). The speed is the vector's, so all three
/// components share one cut-off.
class OneEuroFilter3 {
public:
    explicit OneEuroFilter3(float minCutoff = 1.0f, float beta = 0.0f, float derivativeCutoff = 1.0f) noexcept
        : m_minCutoff(minCutoff), m_beta(beta), m_dCutoff(derivativeCutoff) {}
    Vec3 operator()(Vec3 x, float dt) noexcept {
        if (!m_started || !(dt > 0)) { m_x = x, m_dx = {}, m_started = true; return x; }
        const Vec3 dx = (x - m_x) * (1.0f / dt);
        m_dx = m_dx + (dx - m_dx) * detail::OneEuroAlpha(m_dCutoff, dt);
        m_x = m_x + (x - m_x) * detail::OneEuroAlpha(m_minCutoff + m_beta * m_dx.Length(), dt);
        return m_x;
    }
    void Reset() noexcept { m_started = false; }
    void SetParameters(float minCutoff, float beta) noexcept { m_minCutoff = minCutoff, m_beta = beta; }

private:
    float m_minCutoff, m_beta, m_dCutoff;
    Vec3 m_x{}, m_dx{};
    bool m_started = false;
};

} // namespace macro
