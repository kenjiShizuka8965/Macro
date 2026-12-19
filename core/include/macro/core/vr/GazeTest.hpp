#pragma once
// A one-minute eye-tracking test: a dot to stare at (jitter and accuracy), to snap to (saccade latency) and to follow
// (smooth-pursuit lag). Every gaze sample is recorded raw and filtered, so the same run scores both and the CSV can
// tune a sampler offline. Pure logic: the app draws the dot at Target() and feeds Add() its gaze samples.
//
// Measures (the usual eye-tracker metrics, in degrees):
//   accuracy   mean angle between the gaze and the target while staring
//   precision  RMS of the angle between successive samples (sample-to-sample jitter), and RMS spread around the mean
//   latency    time from a dot jump until the gaze is within kSnapRadius of it and stays there for kSnapHold
//   lag        the delay that best lines the gaze up with the moving dot (pursuit)

#include "macro/core/Math3D.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace macro {

class GazeTest {
public:
    enum class Phase : std::uint8_t { Ready, Stare, Snap, Pursuit, Done };
    struct Sample {
        double time = 0;      ///< seconds since the test started
        Vec3 origin, raw, filtered;
        bool saccade = false; ///< the filter's saccade flag
    };
    struct Scores { ///< one set for the raw samples, one for the filtered
        float accuracy = 0, precisionS2S = 0, precisionSd = 0; ///< staring
        float snapLatencyMs = 0, snapAccuracy = 0;              ///< median jump-to-settled time; mean error once settled
        int snapsLanded = 0;
        float pursuitError = 0, pursuitLagMs = 0;               ///< mean error; best-fit delay
    };
    struct Result {
        Scores raw, filtered;
        std::size_t samples = 0;
        float rate = 0; ///< samples per second
        int saccades = 0; ///< filter saccade onsets during the snap phase (12 jumps: about 12 is right)
    };

    static constexpr double kDuration = 56.0;
    static constexpr float kDistance = 2.0f;  ///< metres from the head to the dot
    static constexpr float kSnapRadius = 3.0f; ///< degrees
    static constexpr double kSnapHold = 0.08;
    static constexpr int kJumps = 12;
    static constexpr double kJumpTime = 1.5;

    /// Starts the test with the dot in front of `headPosition`, turned with the head's yaw only (level).
    void Start(Vec3 headPosition, Quat headOrientation) {
        const Vec3 f = headOrientation.Rotate({0, 0, -1});
        m_yaw = std::atan2(-f.x, -f.z);
        m_anchor = headPosition;
        m_samples.clear();
        m_running = true;
    }
    void Stop() noexcept { m_running = false; }
    bool Running() const noexcept { return m_running; }

    /// The schedule: phase, and the dot's yaw / pitch (degrees, + right / up) at `t` seconds into the test.
    static Phase PhaseAt(double t) {
        return t < 3 ? Phase::Ready : t < 16 ? Phase::Stare : t < 16 + kJumps * kJumpTime ? Phase::Snap : t < kDuration ? Phase::Pursuit : Phase::Done;
    }
    static std::array<float, 2> AnglesAt(double t) {
        if (t < 11) { return {0, 0}; }
        if (t < 16) { return {15, 0}; }
        if (t < 16 + kJumps * kJumpTime) {
            static constexpr float kJumpsAt[kJumps][2] = {{-15, 8}, {12, -6}, {0, 10}, {-8, -10}, {16, 4}, {-14, -2},
                                                          {4, -8}, {-4, 6}, {14, 10}, {-16, -8}, {8, 2}, {0, 0}};
            const int i = std::min(int((t - 16) / kJumpTime), kJumps - 1);
            return {kJumpsAt[i][0], kJumpsAt[i][1]};
        }
        const double p = t - (16 + kJumps * kJumpTime);
        if (p < 14) { // slow Lissajous: 0.25 / 0.35 Hz, 12 x 8 degrees (eased in over the first second)
            const float e = float(std::min(p, 1.0));
            return {e * 12.0f * float(std::sin(6.2831853 * 0.25 * p)), e * 8.0f * float(std::sin(6.2831853 * 0.35 * p))};
        }
        return {10.0f * float(std::sin(6.2831853 * 0.6 * (p - 14))), 0}; // fast sideways sweep, 0.6 Hz
    }
    static std::string_view Instruction(Phase phase) {
        switch (phase) {
            case Phase::Ready: return "Gaze test: keep your head still and look at the dot";
            case Phase::Stare: return "Stare at the dot";
            case Phase::Snap: return "Look at the dot as soon as it jumps";
            case Phase::Pursuit: return "Follow the dot with your eyes";
            default: return "Gaze test done";
        }
    }

    /// The dot's world position at `t` seconds into the test.
    Vec3 Target(double t) const {
        const auto a = AnglesAt(t);
        const float yaw = a[0] * 0.0174533f, pitch = a[1] * 0.0174533f;
        const Vec3 local{std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        return m_anchor + Quat::AxisAngle({0, 1, 0}, m_yaw).Rotate(local) * kDistance;
    }

    void Add(const Sample& s) {
        if (m_running && s.time >= 0) { m_samples.push_back(s); }
        if (s.time >= kDuration) { m_running = false; }
    }
    const std::vector<Sample>& Samples() const noexcept { return m_samples; }
    /// Moves every sample in time (the eye-tracker clock's offset, known better at the end of the run).
    void ShiftTimes(double dt) { for (Sample& s : m_samples) { s.time += dt; } }

    static float Angle(Vec3 a, Vec3 b) noexcept { return std::atan2(Cross(a, b).Length(), Dot(a, b)) * 57.2957795f; }
    float Error(const Sample& s, bool filtered, double delay = 0) const {
        return Angle(filtered ? s.filtered : s.raw, Target(s.time - delay) - s.origin);
    }

    Result Score() const {
        Result r;
        r.samples = m_samples.size();
        if (m_samples.size() > 1) { r.rate = float(double(m_samples.size() - 1) / std::max(m_samples.back().time - m_samples.front().time, 1e-3)); }
        bool was = false;
        for (const Sample& s : m_samples) {
            if (PhaseAt(s.time) == Phase::Snap && s.saccade && !was) { ++r.saccades; }
            was = s.saccade;
        }
        r.raw = ScoreOne(false), r.filtered = ScoreOne(true);
        return r;
    }

private:
    Scores ScoreOne(bool filtered) const {
        Scores sc;
        auto dir = [&](const Sample& s) { return filtered ? s.filtered : s.raw; };
        // staring: the settled part of each stare (a second after the dot appears)
        double errSum = 0, s2s = 0, sd = 0;
        int n = 0, n2 = 0, nsd = 0;
        for (auto [from, to] : {std::pair{4.0, 11.0}, std::pair{12.0, 16.0}}) {
            Vec3 mean{};
            const Sample* prev = nullptr;
            for (const Sample& s : m_samples) {
                if (s.time < from || s.time >= to) { continue; }
                errSum += Error(s, filtered), ++n;
                mean += dir(s).Normalized();
                if (prev) { const float d = Angle(dir(*prev), dir(s)); s2s += double(d) * d, ++n2; }
                prev = &s;
            }
            if (mean.LengthSquared() == 0) { continue; }
            mean = mean.Normalized();
            for (const Sample& s : m_samples) {
                if (s.time >= from && s.time < to) { const float d = Angle(dir(s), mean); sd += double(d) * d, ++nsd; }
            }
        }
        sc.accuracy = n ? float(errSum / n) : 0, sc.precisionS2S = n2 ? float(std::sqrt(s2s / n2)) : 0, sc.precisionSd = nsd ? float(std::sqrt(sd / nsd)) : 0;
        // snaps: the first jump starts from the stare at 15 degrees right
        std::vector<float> latencies;
        double settled = 0;
        int nSettled = 0;
        for (int j = 0; j < kJumps; ++j) {
            const double t0 = 16 + j * kJumpTime, t1 = t0 + kJumpTime;
            double inside = -1, landed = -1;
            for (const Sample& s : m_samples) {
                if (s.time < t0 || s.time >= t1) { continue; }
                const bool in = Error(s, filtered) < kSnapRadius;
                if (in && inside < 0) { inside = s.time; }
                if (!in) { inside = -1; }
                if (inside >= 0 && landed < 0 && s.time - inside >= kSnapHold) { landed = inside; }
                if (s.time >= t0 + 0.6) { settled += Error(s, filtered), ++nSettled; }
            }
            if (landed >= 0) { latencies.push_back(float((landed - t0) * 1000.0)); }
        }
        sc.snapsLanded = int(latencies.size());
        if (!latencies.empty()) {
            std::nth_element(latencies.begin(), latencies.begin() + std::ptrdiff_t(latencies.size() / 2), latencies.end());
            sc.snapLatencyMs = latencies[latencies.size() / 2];
        }
        sc.snapAccuracy = nSettled ? float(settled / nSettled) : 0;
        // pursuit: the delay (0..300 ms) that lines the gaze up best with the dot
        const double p0 = 16 + kJumps * kJumpTime + 1;
        float best = 1e9f;
        for (int ms = 0; ms <= 300; ms += 5) {
            double e = 0;
            int m = 0;
            for (const Sample& s : m_samples) {
                if (s.time >= p0 && s.time < kDuration) { e += Error(s, filtered, ms * 0.001), ++m; }
            }
            if (m == 0) { break; }
            if (ms == 0) { sc.pursuitError = float(e / m); }
            if (float(e / m) < best) { best = float(e / m), sc.pursuitLagMs = float(ms); }
        }
        return sc;
    }

    std::vector<Sample> m_samples;
    Vec3 m_anchor{};
    float m_yaw = 0;
    bool m_running = false;
};

} // namespace macro
