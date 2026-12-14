#pragma once
// Animation helpers for UI and 2D: easing functions, tweens and keyframe curves. Header-only, no allocation for
// tweens; pure functions of time, so they replay and rewind (no per-frame state to drift).
//
//   const Tween<float> fade{0.0f, 1.0f, 0.4f, Ease::OutCubic};
//   alpha = fade.At(timeSinceOpened);                     // clamps at the end
//   const Tween<Vec2> bob{{0, 0}, {0, 8}, 1.0f, Ease::InOutSine, 0.0f, Repeat::PingPong};
//   Curve<float> speed{{0, 0}, {0.5f, 1}, {2, 0.2f}};     // keyframes (time, value), smooth (Catmull-Rom) or linear
//
// Easing formulas are the standard set popularised by Robert Penner (2001) - in, out and in-out variants of
// quad, cubic, quart, sine, expo, back, elastic and bounce.
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "macro/core/Math.hpp" // Lerp

namespace macro {

enum class Ease : unsigned char {
    Linear,
    InQuad, OutQuad, InOutQuad,
    InCubic, OutCubic, InOutCubic,
    InQuart, OutQuart, InOutQuart,
    InSine, OutSine, InOutSine,
    InExpo, OutExpo, InOutExpo,
    InBack, OutBack, InOutBack,
    InElastic, OutElastic, InOutElastic,
    InBounce, OutBounce, InOutBounce,
};

namespace detail {
inline float OutBounce(float t) noexcept {
    constexpr float n = 7.5625f, d = 2.75f;
    if (t < 1.0f / d) { return n * t * t; }
    if (t < 2.0f / d) { t -= 1.5f / d; return n * t * t + 0.75f; }
    if (t < 2.5f / d) { t -= 2.25f / d; return n * t * t + 0.9375f; }
    t -= 2.625f / d;
    return n * t * t + 0.984375f;
}
} // namespace detail

/// Eases t in [0, 1] (clamped). Back and elastic overshoot outside [0, 1] on purpose.
inline float Apply(Ease ease, float t) noexcept {
    constexpr float pi = 3.14159265f, c1 = 1.70158f, c2 = c1 * 1.525f, c3 = c1 + 1.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    switch (ease) {
        case Ease::Linear: return t;
        case Ease::InQuad: return t * t;
        case Ease::OutQuad: return 1 - (1 - t) * (1 - t);
        case Ease::InOutQuad: return t < 0.5f ? 2 * t * t : 1 - std::pow(-2 * t + 2, 2.0f) / 2;
        case Ease::InCubic: return t * t * t;
        case Ease::OutCubic: return 1 - std::pow(1 - t, 3.0f);
        case Ease::InOutCubic: return t < 0.5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.0f) / 2;
        case Ease::InQuart: return t * t * t * t;
        case Ease::OutQuart: return 1 - std::pow(1 - t, 4.0f);
        case Ease::InOutQuart: return t < 0.5f ? 8 * t * t * t * t : 1 - std::pow(-2 * t + 2, 4.0f) / 2;
        case Ease::InSine: return 1 - std::cos(t * pi / 2);
        case Ease::OutSine: return std::sin(t * pi / 2);
        case Ease::InOutSine: return -(std::cos(pi * t) - 1) / 2;
        case Ease::InExpo: return t == 0 ? 0 : std::pow(2.0f, 10 * t - 10);
        case Ease::OutExpo: return t == 1 ? 1 : 1 - std::pow(2.0f, -10 * t);
        case Ease::InOutExpo:
            return t == 0 ? 0 : t == 1 ? 1 : t < 0.5f ? std::pow(2.0f, 20 * t - 10) / 2 : (2 - std::pow(2.0f, -20 * t + 10)) / 2;
        case Ease::InBack: return c3 * t * t * t - c1 * t * t;
        case Ease::OutBack: return 1 + c3 * std::pow(t - 1, 3.0f) + c1 * std::pow(t - 1, 2.0f);
        case Ease::InOutBack:
            return t < 0.5f ? (std::pow(2 * t, 2.0f) * ((c2 + 1) * 2 * t - c2)) / 2
                            : (std::pow(2 * t - 2, 2.0f) * ((c2 + 1) * (t * 2 - 2) + c2) + 2) / 2;
        case Ease::InElastic:
            return t == 0 ? 0 : t == 1 ? 1 : -std::pow(2.0f, 10 * t - 10) * std::sin((t * 10 - 10.75f) * (2 * pi / 3));
        case Ease::OutElastic:
            return t == 0 ? 0 : t == 1 ? 1 : std::pow(2.0f, -10 * t) * std::sin((t * 10 - 0.75f) * (2 * pi / 3)) + 1;
        case Ease::InOutElastic: {
            if (t == 0 || t == 1) { return t; }
            const float s = std::sin((20 * t - 11.125f) * (2 * pi / 4.5f));
            return t < 0.5f ? -(std::pow(2.0f, 20 * t - 10) * s) / 2 : (std::pow(2.0f, -20 * t + 10) * s) / 2 + 1;
        }
        case Ease::InBounce: return 1 - detail::OutBounce(1 - t);
        case Ease::OutBounce: return detail::OutBounce(t);
        case Ease::InOutBounce: return t < 0.5f ? (1 - detail::OutBounce(1 - 2 * t)) / 2 : (1 + detail::OutBounce(2 * t - 1)) / 2;
    }
    return t;
}

enum class Repeat : unsigned char { Once, Loop, PingPong };

/// From `from` to `to` over `duration` seconds after `delay`, eased. At(t) is a pure function of time.
template <typename T>
struct Tween {
    T from{}, to{};
    float duration = 1.0f;
    Ease ease = Ease::Linear;
    float delay = 0.0f;
    Repeat repeat = Repeat::Once;

    /// Progress in [0, 1] before easing.
    float Progress(float time) const noexcept {
        float t = time - delay;
        if (t <= 0 || duration <= 0) { return duration <= 0 && t > 0 ? 1.0f : 0.0f; }
        t /= duration;
        switch (repeat) {
            case Repeat::Once: return std::min(t, 1.0f);
            case Repeat::Loop: return t - std::floor(t);
            case Repeat::PingPong: {
                const float m = std::fmod(t, 2.0f);
                return m <= 1.0f ? m : 2.0f - m;
            }
        }
        return 1.0f;
    }
    T At(float time) const { return Lerp(from, to, Apply(ease, Progress(time))); }
    /// Finished (only Repeat::Once ever finishes).
    bool Done(float time) const noexcept { return repeat == Repeat::Once && time >= delay + duration; }
};

/// A chain of tweens on one value plus named cues - a small timeline for UI and effects:
///   Sequence<float> s{0.0f};
///   s.To(1.0f, 0.3f, Ease::OutBack).Hold(1.0f).Cue("ding").To(0.0f, 0.5f);
///   value = s.At(t);  for (auto& cue : s.CuesBetween(lastT, t)) { ... }  // fire each cue once
template <typename T>
class Sequence {
public:
    explicit Sequence(T start = T{}) : m_start(start) {}
    /// Tween from the previous end value to `to`.
    Sequence& To(const T& to, float duration, Ease ease = Ease::Linear) {
        m_steps.push_back({End(), to, std::max(duration, 0.0f), ease, m_length});
        m_length += std::max(duration, 0.0f);
        return *this;
    }
    /// Keep the current value for `duration`.
    Sequence& Hold(float duration) { return To(End(), duration); }
    /// A named point at the current end of the sequence.
    Sequence& Cue(std::string name) {
        m_cues.push_back({m_length, std::move(name)});
        return *this;
    }
    float Duration() const noexcept { return m_length; }
    T At(float time) const {
        if (m_steps.empty() || time <= 0) { return m_start; }
        for (const Step& s : m_steps) {
            if (time < s.begin + s.duration) { return Lerp(s.from, s.to, Apply(s.ease, s.duration > 0 ? (time - s.begin) / s.duration : 1.0f)); }
        }
        return m_steps.back().to;
    }
    /// Cues with from < time <= to (call with the previous and current time; each cue fires once).
    std::vector<std::string_view> CuesBetween(float from, float to) const {
        std::vector<std::string_view> out;
        for (const auto& [t, name] : m_cues) {
            if (t > from && t <= to) { out.push_back(name); }
        }
        return out;
    }

private:
    struct Step {
        T from, to;
        float duration;
        Ease ease;
        float begin;
    };
    T End() const { return m_steps.empty() ? m_start : m_steps.back().to; }
    T m_start;
    std::vector<Step> m_steps;
    std::vector<std::pair<float, std::string>> m_cues;
    float m_length = 0;
};

/// Keyframes (time, value) sorted by time; values are held before the first and after the last key.
template <typename T>
class Curve {
public:
    Curve() = default;
    Curve(std::initializer_list<std::pair<float, T>> keys, bool smooth = true) : m_keys(keys), m_smooth(smooth) {
        std::stable_sort(m_keys.begin(), m_keys.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    void Add(float time, const T& value) {
        const auto at = std::upper_bound(m_keys.begin(), m_keys.end(), time, [](float t, const auto& k) { return t < k.first; });
        m_keys.insert(at, {time, value});
    }
    bool Empty() const noexcept { return m_keys.empty(); }
    float Duration() const noexcept { return m_keys.empty() ? 0.0f : m_keys.back().first - m_keys.front().first; }

    /// Linear, or Catmull-Rom through the keys (uniform parameterisation per segment, end keys repeated).
    T At(float time) const {
        if (m_keys.empty()) { return T{}; }
        if (time <= m_keys.front().first) { return m_keys.front().second; }
        if (time >= m_keys.back().first) { return m_keys.back().second; }
        const auto hi = std::upper_bound(m_keys.begin(), m_keys.end(), time, [](float t, const auto& k) { return t < k.first; });
        const std::size_t i = std::size_t(hi - m_keys.begin()) - 1;
        const auto& k1 = m_keys[i];
        const auto& k2 = m_keys[i + 1];
        const float span = k2.first - k1.first;
        const float u = span > 0 ? (time - k1.first) / span : 1.0f;
        if (!m_smooth) { return Lerp(k1.second, k2.second, u); }
        const T& p0 = m_keys[i > 0 ? i - 1 : i].second;
        const T& p3 = m_keys[i + 2 < m_keys.size() ? i + 2 : i + 1].second;
        const T& p1 = k1.second;
        const T& p2 = k2.second;
        const float u2 = u * u, u3 = u2 * u;
        // 0.5 * (2 p1 + (-p0 + p2) u + (2 p0 - 5 p1 + 4 p2 - p3) u^2 + (-p0 + 3 p1 - 3 p2 + p3) u^3)
        return (p1 * 2.0f + (p2 - p0) * u + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * u2 + (p1 * 3.0f - p0 - p2 * 3.0f + p3) * u3) * 0.5f;
    }

private:
    std::vector<std::pair<float, T>> m_keys;
    bool m_smooth = true;
};

} // namespace macro
