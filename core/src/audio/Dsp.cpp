#include "macro/core/audio/Dsp.hpp"

#include <complex>

namespace macro::dsp {

// ---- Biquad --------------------------------------------------------------------------------------------

void Biquad::Set(Type type, float sampleRate, float frequency, float q, float gainDb) {
    const float w0 = 2.0f * kPi * std::clamp(frequency, 1.0f, sampleRate * 0.49f) / sampleRate;
    const float c = std::cos(w0), s = std::sin(w0), alpha = s / (2.0f * std::max(q, 1e-3f));
    const float A = std::pow(10.0f, gainDb / 40.0f), sqA2 = 2.0f * std::sqrt(A) * alpha;
    float b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (type) {
        case Type::LowPass: b0 = (1 - c) / 2, b1 = 1 - c, b2 = (1 - c) / 2, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha; break;
        case Type::HighPass: b0 = (1 + c) / 2, b1 = -(1 + c), b2 = (1 + c) / 2, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha; break;
        case Type::BandPass: b0 = alpha, b1 = 0, b2 = -alpha, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha; break; // 0 dB peak
        case Type::Notch: b0 = 1, b1 = -2 * c, b2 = 1, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha; break;
        case Type::AllPass: b0 = 1 - alpha, b1 = -2 * c, b2 = 1 + alpha, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha; break;
        case Type::Peak: b0 = 1 + alpha * A, b1 = -2 * c, b2 = 1 - alpha * A, a0 = 1 + alpha / A, a1 = -2 * c, a2 = 1 - alpha / A; break;
        case Type::LowShelf:
            b0 = A * ((A + 1) - (A - 1) * c + sqA2), b1 = 2 * A * ((A - 1) - (A + 1) * c), b2 = A * ((A + 1) - (A - 1) * c - sqA2);
            a0 = (A + 1) + (A - 1) * c + sqA2, a1 = -2 * ((A - 1) + (A + 1) * c), a2 = (A + 1) + (A - 1) * c - sqA2;
            break;
        case Type::HighShelf:
            b0 = A * ((A + 1) + (A - 1) * c + sqA2), b1 = -2 * A * ((A - 1) + (A + 1) * c), b2 = A * ((A + 1) + (A - 1) * c - sqA2);
            a0 = (A + 1) - (A - 1) * c + sqA2, a1 = 2 * ((A - 1) - (A + 1) * c), a2 = (A + 1) - (A - 1) * c - sqA2;
            break;
    }
    m_b0 = b0 / a0, m_b1 = b1 / a0, m_b2 = b2 / a0, m_a1 = a1 / a0, m_a2 = a2 / a0;
}

float Biquad::Magnitude(float frequency, float sampleRate) const {
    const std::complex<float> z = std::polar(1.0f, -2.0f * kPi * frequency / sampleRate); // z^-1
    const std::complex<float> num = m_b0 + m_b1 * z + m_b2 * z * z, den = 1.0f + m_a1 * z + m_a2 * z * z;
    return std::abs(num / den);
}

// ---- Reverb --------------------------------------------------------------------------------------------

void Reverb::Prepare(float sampleRate) {
    static constexpr int kCombs[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
    static constexpr int kAllPasses[4] = {556, 441, 341, 225};
    constexpr int kSpread = 23;
    m_sampleRate = sampleRate;
    const float scale = sampleRate / 44100.0f;
    for (int ch = 0; ch < 2; ++ch) {
        for (int i = 0; i < 8; ++i) { m_combs[ch][i] = {std::vector<float>(std::size_t(std::max(1.0f, float(kCombs[i] + ch * kSpread) * scale)), 0.0f)}; }
        for (int i = 0; i < 4; ++i) { m_allpasses[ch][i] = {std::vector<float>(std::size_t(std::max(1.0f, float(kAllPasses[i] + ch * kSpread) * scale)), 0.0f)}; }
    }
    m_preDelay.Prepare(std::size_t(sampleRate * 0.25f)); // up to 250 ms
    SetParams(m_params);
}

void Reverb::SetParams(const Params& p) {
    m_params = p;
    m_feedback = std::clamp(p.roomSize, 0.0f, 1.0f) * 0.28f + 0.7f; // Freeverb's scaleroom / offsetroom
    m_damp = std::clamp(p.damping, 0.0f, 1.0f) * 0.4f;             // scaledamp
}

void Reverb::Reset() {
    for (auto& side : m_combs) { for (Comb& c : side) { std::fill(c.buffer.begin(), c.buffer.end(), 0.0f), c.store = 0; } }
    for (auto& side : m_allpasses) { for (AllPass& a : side) { std::fill(a.buffer.begin(), a.buffer.end(), 0.0f); } }
    m_preDelay.Reset();
}

void Reverb::Process(std::span<float> interleaved, std::uint32_t channels) {
    if (channels == 0 || m_combs[0][0].buffer.empty()) { return; }
    const float wet1 = m_params.wet * (m_params.width * 0.5f + 0.5f), wet2 = m_params.wet * ((1.0f - m_params.width) * 0.5f);
    const float preDelay = m_params.preDelayMs * 0.001f * m_sampleRate;
    constexpr float kInputGain = 0.015f; // Freeverb's fixedgain: keeps the 8 summed combs in range
    for (std::size_t f = 0; f + channels <= interleaved.size(); f += channels) {
        const float inL = interleaved[f], inR = channels > 1 ? interleaved[f + 1] : inL;
        m_preDelay.Push((inL + inR) * kInputGain);
        const float in = preDelay > 0 ? m_preDelay.Read(preDelay) : (inL + inR) * kInputGain;
        float out[2] = {0, 0};
        for (int ch = 0; ch < 2; ++ch) {
            for (Comb& c : m_combs[ch]) { out[ch] += c.Process(in, m_feedback, m_damp); }
            for (AllPass& a : m_allpasses[ch]) { out[ch] = a.Process(out[ch]); }
        }
        if (channels > 1) {
            interleaved[f] = out[0] * wet1 + out[1] * wet2 + inL * m_params.dry;
            interleaved[f + 1] = out[1] * wet1 + out[0] * wet2 + inR * m_params.dry;
        } else {
            interleaved[f] = (out[0] + out[1]) * 0.5f * m_params.wet + inL * m_params.dry;
        }
    }
}

// ---- Compressor ----------------------------------------------------------------------------------------

void Compressor::SetParams(const Params& p) {
    m_params = p;
    m_attack = std::exp(-1.0f / (std::max(p.attackMs, 0.01f) * 0.001f * m_sampleRate));
    m_release = std::exp(-1.0f / (std::max(p.releaseMs, 0.01f) * 0.001f * m_sampleRate));
}

float Compressor::StaticCurve(float x) const {
    const float T = m_params.thresholdDb, R = std::max(m_params.ratio, 1.0f), W = std::max(m_params.kneeDb, 0.0f);
    const float over = x - T;
    if (2.0f * over < -W) { return x; }
    if (W > 0 && 2.0f * std::fabs(over) <= W) { return x + (1.0f / R - 1.0f) * (over + W / 2) * (over + W / 2) / (2.0f * W); }
    return T + over / R;
}

void Compressor::Process(std::span<float> interleaved, std::uint32_t channels) {
    if (channels == 0) { return; }
    const float makeup = m_params.makeupDb;
    for (std::size_t f = 0; f + channels <= interleaved.size(); f += channels) {
        float peak = 0;
        for (std::uint32_t c = 0; c < channels; ++c) { peak = std::max(peak, std::fabs(interleaved[f + c])); } // stereo-linked
        const float x = GainToDb(peak);
        const float reduction = StaticCurve(x) - x; // <= 0
        // Smooth the gain reduction: attack while it deepens, release while it recovers.
        const float a = reduction < m_envelopeDb ? m_attack : m_release;
        m_envelopeDb = a * m_envelopeDb + (1.0f - a) * reduction;
        const float gain = DbToGain(m_envelopeDb + makeup);
        for (std::uint32_t c = 0; c < channels; ++c) { interleaved[f + c] *= gain; }
    }
}

// ---- space -----------------------------------------------------------------------------------------------

float DistanceGain(DistanceModel model, float distance, float reference, float maximum, float rolloff) {
    reference = std::max(reference, 1e-4f), maximum = std::max(maximum, reference);
    const float d = std::clamp(distance, reference, maximum);
    // The audible range ends at `maximum`: inverse and exponential fall off fade to silence over its last 40%
    // (outdoors, without reflections, a voice is lost in the background noise at ~15 m).
    const float fadeFrom = reference + (maximum - reference) * 0.6f;
    float fade = 1.0f;
    if (distance >= maximum) { fade = 0.0f; }
    else if (distance > fadeFrom) { const float t = (distance - fadeFrom) / (maximum - fadeFrom); fade = 1.0f - t * t * (3.0f - 2.0f * t); }
    switch (model) {
        case DistanceModel::Inverse: return fade * reference / (reference + rolloff * (d - reference));
        case DistanceModel::Linear: return maximum > reference ? std::clamp(1.0f - rolloff * (d - reference) / (maximum - reference), 0.0f, 1.0f) : 1.0f;
        case DistanceModel::Exponential: return fade * std::pow(d / reference, -rolloff);
    }
    return 1.0f;
}

float DopplerFactor(float listenerSpeedTowardsSource, float sourceSpeedTowardsListener, float speedOfSound) {
    const float c = std::max(speedOfSound, 1.0f);
    const float vl = std::clamp(listenerSpeedTowardsSource, -0.9f * c, 0.9f * c), vs = std::clamp(sourceSpeedTowardsListener, -0.9f * c, 0.9f * c);
    return (c + vl) / (c - vs);
}

// ---- binaural ------------------------------------------------------------------------------------------

void SphericalHeadBinaural::HeadShadow::Set(float alpha, float sampleRate, float w0) {
    // Bilinear transform of (1 + alpha s / 2w0) / (1 + s / 2w0), with k = 2 fs / (2 w0).
    const float k = sampleRate / w0;
    b0 = (1 + alpha * k) / (1 + k), b1 = (1 - alpha * k) / (1 + k), a1 = (1 - k) / (1 + k);
}

void SphericalHeadBinaural::Prepare(float sampleRate, float headRadius) {
    m_sampleRate = sampleRate, m_radius = headRadius;
    for (int ear = 0; ear < 2; ++ear) {
        m_delay[ear].Prepare(std::size_t(sampleRate * 0.002f) + 4); // > the 0.7 ms maximum ITD
        m_delaySamples[ear].Prepare(sampleRate, 0.01f);             // glide 10 ms when the source moves
    }
    SetDirection(0, 0);
    for (auto& s : m_delaySamples) { s.Settle(); } // start at the initial direction, no glide
}

void SphericalHeadBinaural::SetDirection(float azimuth, float elevation) {
    constexpr float c = 343.0f;
    const float x = std::sin(azimuth) * std::cos(elevation); // component along the right-ear axis
    const float w0 = c / m_radius;
    for (int ear = 0; ear < 2; ++ear) {
        // theta: angle between the source and this ear's axis (left ear looks along -x).
        const float theta = std::acos(std::clamp(ear == 0 ? -x : x, -1.0f, 1.0f));
        // Brown-Duda ear delay (relative to the head centre), offset by a/c so it is never negative.
        const float t = theta < kPi / 2 ? -std::cos(theta) : (theta - kPi / 2);
        m_delaySamples[ear].SetTarget((t + 1.0f) * m_radius / c * m_sampleRate);
        // Head shadow: alpha(theta) = (1 + amin/2) + (1 - amin/2) cos(theta / thetamin * pi), amin 0.1, thetamin 150 deg.
        const float alpha = 1.05f + 0.95f * std::cos(theta / (150.0f / 180.0f * kPi) * kPi);
        m_shadow[ear].Set(std::max(alpha, 0.1f), m_sampleRate, w0);
    }
    m_itd = std::fabs((m_delaySamples[0].Value() - m_delaySamples[1].Value()) / m_sampleRate);
}

void SphericalHeadBinaural::Process(std::span<const float> in, std::span<float> out) {
    const std::size_t n = std::min(in.size(), out.size() / 2);
    for (std::size_t i = 0; i < n; ++i) {
        for (int ear = 0; ear < 2; ++ear) {
            m_delay[ear].Push(in[i]);
            out[i * 2 + std::size_t(ear)] = m_shadow[ear].Process(m_delay[ear].Read(m_delaySamples[ear].Next()));
        }
    }
    m_itd = std::fabs((m_delaySamples[0].Value() - m_delaySamples[1].Value()) / m_sampleRate);
}

} // namespace macro::dsp
