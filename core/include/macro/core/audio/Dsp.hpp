#pragma once
// Audio DSP building blocks (plain core code, no backend): filters, delay, reverb, dynamics, panning, distance
// models, Doppler and a binaural (spherical head) model. Real-time safe: Process() never allocates or locks;
// memory is reserved in Prepare()/constructors. Used by audio backends (bus effects, per-voice filters), the
// spatial audio module, synths and tools. Formulas cite their sources so they can be checked.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace macro::dsp {

inline constexpr float kPi = 3.14159265358979f;

inline float DbToGain(float db) { return std::pow(10.0f, db / 20.0f); }
inline float GainToDb(float gain) { return 20.0f * std::log10(std::max(gain, 1e-9f)); }

// ---- filters -------------------------------------------------------------------------------------------

/// Second-order IIR filter, RBJ "Audio EQ Cookbook" designs (Robert Bristow-Johnson), transposed direct form II.
class Biquad {
public:
    enum class Type : std::uint8_t { LowPass, HighPass, BandPass, Notch, Peak, LowShelf, HighShelf, AllPass };
    /// `q`: resonance (0.7071 = Butterworth); `gainDb`: Peak and shelves only.
    void Set(Type type, float sampleRate, float frequency, float q = 0.70710678f, float gainDb = 0.0f);
    float Process(float x) {
        const float y = m_b0 * x + m_z1;
        m_z1 = m_b1 * x - m_a1 * y + m_z2;
        m_z2 = m_b2 * x - m_a2 * y;
        return y;
    }
    void Process(std::span<float> samples) {
        for (float& s : samples) { s = Process(s); }
    }
    void Reset() { m_z1 = m_z2 = 0.0f; }
    /// Magnitude response at `frequency` (for tests and EQ curves).
    float Magnitude(float frequency, float sampleRate) const;

private:
    float m_b0 = 1, m_b1 = 0, m_b2 = 0, m_a1 = 0, m_a2 = 0;
    float m_z1 = 0, m_z2 = 0;
};

/// One-pole low-pass (6 dB/octave): smoothing, air absorption, head shadow, damping. y += a (x - y).
class OnePole {
public:
    void SetLowPass(float sampleRate, float cutoff) { m_a = 1.0f - std::exp(-2.0f * kPi * std::min(cutoff, sampleRate * 0.49f) / sampleRate); }
    void SetCoefficient(float a) { m_a = a; }
    float Process(float x) { return m_y += m_a * (x - m_y); }
    void Reset(float value = 0.0f) { m_y = value; }

private:
    float m_a = 1.0f, m_y = 0.0f;
};

/// Parameter smoother (one-pole towards a target, time constant in seconds): no zipper noise on gain changes.
class Smoother {
public:
    void Prepare(float sampleRate, float seconds) { m_a = seconds > 0 ? 1.0f - std::exp(-1.0f / (seconds * sampleRate)) : 1.0f; }
    void SetTarget(float target) { m_target = target; }
    void Jump(float value) { m_value = m_target = value; }
    void Settle() { m_value = m_target; }
    float Next() { return m_value += m_a * (m_target - m_value); }
    float Value() const { return m_value; }

private:
    float m_a = 1.0f, m_value = 0.0f, m_target = 0.0f;
};

// ---- delay ---------------------------------------------------------------------------------------------

/// Circular delay line with fractional (linear-interpolated) reads: echoes, chorus, ITD, Doppler.
class DelayLine {
public:
    void Prepare(std::size_t maxSamples) { m_buffer.assign(maxSamples + 2, 0.0f), m_write = 0; }
    void Push(float x) {
        m_buffer[m_write] = x;
        m_write = m_write + 1 == m_buffer.size() ? 0 : m_write + 1;
    }
    /// The sample pushed `delay` samples ago (0 = the latest), interpolated; clamped to the capacity.
    float Read(float delay) const {
        const float d = std::clamp(delay, 0.0f, float(m_buffer.size() - 2));
        const std::size_t whole = std::size_t(d);
        const float frac = d - float(whole);
        const std::size_t n = m_buffer.size();
        const std::size_t i0 = (m_write + n - 1 - whole) % n, i1 = (i0 + n - 1) % n;
        return m_buffer[i0] + (m_buffer[i1] - m_buffer[i0]) * frac;
    }
    void Reset() { std::fill(m_buffer.begin(), m_buffer.end(), 0.0f); }
    std::size_t Capacity() const { return m_buffer.empty() ? 0 : m_buffer.size() - 2; }

private:
    std::vector<float> m_buffer;
    std::size_t m_write = 0;
};

// ---- reverb --------------------------------------------------------------------------------------------

/// Stereo Schroeder/Moorer reverb in the Freeverb layout (Jezar, public domain): 8 damped feedback combs in
/// parallel then 4 allpasses in series per channel, the right channel's delays spread by 23 samples.
/// Lengths are Freeverb's (tuned at 44.1 kHz), scaled to the sample rate.
class Reverb {
public:
    struct Params {
        float roomSize = 0.5f; ///< 0..1 -> comb feedback 0.7..0.98 (decay time)
        float damping = 0.5f;  ///< 0..1: high frequencies die faster
        float wet = 0.3f, dry = 1.0f;
        float width = 1.0f;    ///< stereo spread of the wet signal
        float preDelayMs = 0.0f;
    };
    void Prepare(float sampleRate);
    void SetParams(const Params& p);
    /// In place on interleaved stereo (mono input: pass channels = 1, output stays mono).
    void Process(std::span<float> interleaved, std::uint32_t channels);
    void Reset();

private:
    struct Comb {
        std::vector<float> buffer;
        std::size_t index = 0;
        float store = 0;
        float Process(float in, float feedback, float damp) {
            const float out = buffer[index];
            store = out * (1.0f - damp) + store * damp;
            buffer[index] = in + store * feedback;
            index = index + 1 == buffer.size() ? 0 : index + 1;
            return out;
        }
    };
    struct AllPass {
        std::vector<float> buffer;
        std::size_t index = 0;
        float Process(float in) {
            const float buffered = buffer[index];
            buffer[index] = in + buffered * 0.5f;
            index = index + 1 == buffer.size() ? 0 : index + 1;
            return buffered - in;
        }
    };
    Comb m_combs[2][8];
    AllPass m_allpasses[2][4];
    DelayLine m_preDelay;
    Params m_params;
    float m_feedback = 0.84f, m_damp = 0.2f, m_sampleRate = 48000.0f;
};

// ---- dynamics ------------------------------------------------------------------------------------------

/// Feed-forward compressor / limiter with a soft knee (Giannoulis, Massberg & Reiss 2012, "Digital Dynamic Range
/// Compressor Design"): peak detector in the log domain with separate attack and release, stereo-linked.
class Compressor {
public:
    struct Params {
        float thresholdDb = -12.0f;
        float ratio = 4.0f;        ///< 1 = off, >= 20 behaves as a limiter
        float kneeDb = 6.0f;
        float attackMs = 5.0f, releaseMs = 120.0f;
        float makeupDb = 0.0f;
    };
    void Prepare(float sampleRate) { m_sampleRate = sampleRate, SetParams(m_params); }
    void SetParams(const Params& p);
    /// Gain computer: output level for an input level (dB), the static curve.
    float StaticCurve(float inputDb) const;
    void Process(std::span<float> interleaved, std::uint32_t channels);
    float GainReductionDb() const { return m_envelopeDb; }

private:
    Params m_params;
    float m_sampleRate = 48000.0f, m_attack = 0, m_release = 0, m_envelopeDb = 0;
};

// ---- space -----------------------------------------------------------------------------------------------

/// Equal-power pan law: -1 left .. 1 right -> per-channel gains with left^2 + right^2 = 1 (-3 dB centre).
inline void EqualPowerPan(float pan, float& left, float& right) {
    const float angle = (std::clamp(pan, -1.0f, 1.0f) + 1.0f) * kPi * 0.25f;
    left = std::cos(angle), right = std::sin(angle);
}

enum class DistanceModel : std::uint8_t { Inverse, Linear, Exponential };
/// Distance -> gain with the OpenAL / Web Audio models (clamped: full gain inside `reference`, nothing changes
/// beyond `maximum`; inverse / exponential fade to silence over the last 40% before `maximum`). rolloff = steepness.
float DistanceGain(DistanceModel model, float distance, float reference, float maximum, float rolloff);

/// Doppler pitch factor (Web Audio / OpenAL formula): velocities projected on the listener->source direction,
/// positive = moving towards the other. Clamped so a source near the speed of sound does not explode.
/// Speed of sound in air (m/s) at a temperature (kelvin): sqrt(gamma R T) for dry air, 343.2 at 20 C. The one
/// definition audio and ballistics share (Projectiles' Atmosphere::SpeedOfSound calls it).
inline float SpeedOfSound(float temperatureK = 293.15f) { return std::sqrt(1.4f * 287.058f * std::max(temperatureK, 1.0f)); }
float DopplerFactor(float listenerSpeedTowardsSource, float sourceSpeedTowardsListener, float speedOfSound = 343.0f);

/// Air absorption: a low-pass cutoff falling with distance (ISO 9613-1 trend: ~ -1 dB at 10 kHz per 10 m).
inline float AirAbsorptionCutoff(float distance) { return std::clamp(20000.0f * std::exp(-distance / 120.0f), 1500.0f, 20000.0f); }

/// Pan position for a source `sideways` metres to the listener's right (- = left): fully at `fullAt` metres, never
/// beyond +-maxPan (some sound always reaches the far ear, as with real heads).
inline float PanFromOffset(float sideways, float fullAt, float maxPan = 1.0f) {
    return std::clamp(sideways / std::max(fullAt, 1e-4f), -maxPan, maxPan);
}

/// Places a mono source in stereo from its 2D offset to the listener (voice chat rooms, top-down games): the
/// equal-power pan law, a distance model, and a one-pole low-pass that takes the highs off far sources. One per
/// source (the filter keeps state between blocks).
class Panner2D {
public:
    DistanceModel model = DistanceModel::Inverse;
    float reference = 1.0f, maximum = 40.0f, rolloff = 1.0f; ///< DistanceGain's parameters (metres)
    float fullPanAt = 4.0f, maxPan = 0.85f;                   ///< PanFromOffset's
    /// Appends interleaved L, R for `mono` to `stereo`. dx: + = to the listener's right; dx, dy in metres.
    void Process(std::span<const float> mono, float dx, float dy, std::vector<float>& stereo, float sampleRate = 48000.0f) {
        const float dist = std::sqrt(dx * dx + dy * dy);
        float l = 1, r = 1;
        EqualPowerPan(PanFromOffset(dx, fullPanAt, maxPan), l, r);
        const float gain = DistanceGain(model, dist, reference, maximum, rolloff);
        m_filter.SetLowPass(sampleRate, std::max(1500.0f, 16000.0f / (1.0f + 0.5f * dist))); // muffled with distance
        l *= gain, r *= gain;
        stereo.reserve(stereo.size() + mono.size() * 2);
        for (const float x : mono) { const float y = m_filter.Process(x); stereo.push_back(y * l), stereo.push_back(y * r); }
    }

private:
    OnePole m_filter;
};

/// Binaural rendering of a mono source with a spherical head model - interaural time difference by Woodworth's
/// formula and the head-shadow filter of Brown & Duda (1998, "A structural model for binaural sound synthesis") -
/// no measured HRTF data needed. Gives left/right placement, front/back cues are weak (a SOFA/HRIR convolution
/// panner is the upgrade, same interface). Azimuth: radians, 0 = ahead, + = right.
class SphericalHeadBinaural {
public:
    void Prepare(float sampleRate, float headRadius = 0.0875f);
    void SetDirection(float azimuth, float elevation = 0.0f);
    /// Mono in, stereo interleaved out (`out` holds 2 * in.size()).
    void Process(std::span<const float> in, std::span<float> out);
    float ItdSeconds() const { return m_itd; }

private:
    struct HeadShadow { // Brown-Duda one-pole/one-zero: H = (1 + j a w / 2w0) / (1 + j w / 2w0), a in 0.1..2
        float b0 = 1, b1 = 0, a1 = 0, x1 = 0, y1 = 0;
        void Set(float alpha, float sampleRate, float w0);
        float Process(float x) {
            const float y = b0 * x + b1 * x1 - a1 * y1;
            x1 = x, y1 = y;
            return y;
        }
    };
    float m_sampleRate = 48000.0f, m_radius = 0.0875f, m_itd = 0.0f;
    HeadShadow m_shadow[2];
    DelayLine m_delay[2];
    Smoother m_delaySamples[2];
};

} // namespace macro::dsp
