#pragma once
// Ready-made bus effects (IAudioEffect, AudioMix.hpp) over the DSP blocks in Dsp.hpp: reverb, compressor/limiter
// and a parametric EQ. Hand them to IAudioDevice::SetBusEffects. Parameters may change from the game thread while
// the audio thread runs: they are handed over without blocking it (an atomic flag; a busy moment keeps the old values
// for one buffer).

#include <array>
#include <atomic>
#include <memory>

#include "macro/core/AudioMix.hpp"
#include "macro/core/audio/Dsp.hpp"

namespace macro {

/// Parameters written by the game thread, picked up by the audio thread at the start of a buffer.
template <typename T>
class AudioParams {
public:
    explicit AudioParams(const T& initial = T{}) : m_pending(initial) {}
    void Set(const T& value) {
        while (m_busy.test_and_set(std::memory_order_acquire)) {} // the audio thread holds it for one struct copy at most
        m_pending = value, m_dirty.store(true, std::memory_order_release);
        m_busy.clear(std::memory_order_release);
    }
    /// Audio thread: true (and `out` updated) when new parameters were taken. Never waits.
    bool Take(T& out) {
        if (!m_dirty.load(std::memory_order_acquire) || m_busy.test_and_set(std::memory_order_acquire)) { return false; }
        out = m_pending, m_dirty.store(false, std::memory_order_relaxed);
        m_busy.clear(std::memory_order_release);
        return true;
    }

private:
    std::atomic_flag m_busy = ATOMIC_FLAG_INIT;
    T m_pending;
    std::atomic<bool> m_dirty{true};
};

class ReverbEffect final : public IAudioEffect {
public:
    explicit ReverbEffect(const dsp::Reverb::Params& p = {}) : m_params(p) {}
    void SetParams(const dsp::Reverb::Params& p) { m_params.Set(p); }
    void Prepare(float sampleRate, std::uint32_t) override { m_reverb.Prepare(sampleRate); }
    void Process(std::span<float> interleaved, std::uint32_t channels) override {
        if (dsp::Reverb::Params p; m_params.Take(p)) { m_reverb.SetParams(p); }
        m_reverb.Process(interleaved, channels);
    }

private:
    AudioParams<dsp::Reverb::Params> m_params;
    dsp::Reverb m_reverb;
};

/// Compressor; a limiter is the same with ratio >= 20, a fast attack and threshold near 0 dB (Limiter()).
class CompressorEffect final : public IAudioEffect {
public:
    explicit CompressorEffect(const dsp::Compressor::Params& p = {}) : m_params(p) {}
    static dsp::Compressor::Params Limiter(float ceilingDb = -1.0f) { return {ceilingDb, 50.0f, 1.0f, 0.5f, 80.0f, 0.0f}; }
    void SetParams(const dsp::Compressor::Params& p) { m_params.Set(p); }
    void Prepare(float sampleRate, std::uint32_t) override { m_compressor.Prepare(sampleRate); }
    void Process(std::span<float> interleaved, std::uint32_t channels) override {
        if (dsp::Compressor::Params p; m_params.Take(p)) { m_compressor.SetParams(p); }
        m_compressor.Process(interleaved, channels);
    }
    float GainReductionDb() const { return m_compressor.GainReductionDb(); }

private:
    AudioParams<dsp::Compressor::Params> m_params;
    dsp::Compressor m_compressor;
};

/// One band of EqualizerEffect.
struct EqBand {
    dsp::Biquad::Type type = dsp::Biquad::Type::Peak;
    float frequency = 1000.0f, q = 0.7071f, gainDb = 0.0f;
    bool enabled = false;
};

/// Up to 8 biquad bands (peaks, shelves, cuts) per channel, up to 8 channels.
class EqualizerEffect final : public IAudioEffect {
public:
    using Bands = std::array<EqBand, 8>;
    explicit EqualizerEffect(const Bands& bands = Bands{}) : m_params(bands) {}
    void SetBands(const Bands& bands) { m_params.Set(bands); }
    void Prepare(float sampleRate, std::uint32_t) override { m_sampleRate = sampleRate; }
    void Process(std::span<float> interleaved, std::uint32_t channels) override {
        if (m_params.Take(m_bands)) {
            for (auto& channel : m_filters) {
                for (std::size_t b = 0; b < m_bands.size(); ++b) { channel[b].Set(m_bands[b].type, m_sampleRate, m_bands[b].frequency, m_bands[b].q, m_bands[b].gainDb); }
            }
        }
        const std::uint32_t n = std::min<std::uint32_t>(channels, 8);
        for (std::size_t f = 0; channels > 0 && f + channels <= interleaved.size(); f += channels) {
            for (std::uint32_t c = 0; c < n; ++c) {
                float s = interleaved[f + c];
                for (std::size_t b = 0; b < m_bands.size(); ++b) {
                    if (m_bands[b].enabled) { s = m_filters[c][b].Process(s); }
                }
                interleaved[f + c] = s;
            }
        }
    }

private:
    AudioParams<Bands> m_params;
    Bands m_bands{};
    std::array<std::array<dsp::Biquad, 8>, 8> m_filters{};
    float m_sampleRate = 48000.0f;
};

/// Shared between a SidechainSendEffect (measures a bus) and a DuckingEffect (lowers another bus by it).
struct SidechainLevel {
    std::atomic<float> level{0.0f}; ///< linear envelope of the measured bus
};

/// Passes its bus through unchanged and measures it (peak envelope: 2 ms attack, 150 ms release).
class SidechainSendEffect final : public IAudioEffect {
public:
    explicit SidechainSendEffect(std::shared_ptr<SidechainLevel> level) : m_level(std::move(level)) {}
    void Prepare(float sampleRate, std::uint32_t) override {
        m_attack = std::exp(-1.0f / (0.002f * sampleRate)), m_release = std::exp(-1.0f / (0.150f * sampleRate));
    }
    void Process(std::span<float> interleaved, std::uint32_t channels) override {
        for (std::size_t f = 0; channels > 0 && f + channels <= interleaved.size(); f += channels) {
            float peak = 0;
            for (std::uint32_t c = 0; c < channels; ++c) { peak = std::max(peak, std::fabs(interleaved[f + c])); }
            const float a = peak > m_envelope ? m_attack : m_release;
            m_envelope = a * m_envelope + (1.0f - a) * peak;
        }
        m_level->level.store(m_envelope, std::memory_order_relaxed);
    }

private:
    std::shared_ptr<SidechainLevel> m_level;
    float m_envelope = 0, m_attack = 0, m_release = 0;
};

/// DuckingEffect settings.
struct DuckingParams {
    float thresholdDb = -36.0f, depthDb = -10.0f, attackMs = 40.0f, releaseMs = 500.0f;
};

/// Ducking: lowers its bus (music) by `depthDb` while the sidechain (effects, dialogue) is above `thresholdDb`,
/// gliding down in `attackMs` and back up in `releaseMs`.
class DuckingEffect final : public IAudioEffect {
public:
    using Params = DuckingParams;
    DuckingEffect(std::shared_ptr<SidechainLevel> level, const Params& p = Params{}) : m_level(std::move(level)), m_pending(p), m_params(p) {}
    void SetParams(const Params& p) { m_pending.Set(p); }
    void Prepare(float sampleRate, std::uint32_t) override { m_sampleRate = sampleRate; }
    void Process(std::span<float> interleaved, std::uint32_t channels) override {
        m_pending.Take(m_params);
        const bool duck = dsp::GainToDb(m_level->level.load(std::memory_order_relaxed)) > m_params.thresholdDb;
        const float target = duck ? m_params.depthDb : 0.0f;
        const float ms = duck ? m_params.attackMs : m_params.releaseMs;
        const float a = std::exp(-1.0f / (std::max(ms, 1.0f) * 0.001f * m_sampleRate));
        for (std::size_t f = 0; channels > 0 && f + channels <= interleaved.size(); f += channels) {
            m_gainDb = a * m_gainDb + (1.0f - a) * target;
            const float g = dsp::DbToGain(m_gainDb);
            for (std::uint32_t c = 0; c < channels; ++c) { interleaved[f + c] *= g; }
        }
    }
    float CurrentDb() const { return m_gainDb; }

private:
    std::shared_ptr<SidechainLevel> m_level;
    AudioParams<Params> m_pending;
    Params m_params;
    float m_gainDb = 0, m_sampleRate = 48000.0f;
};

} // namespace macro
