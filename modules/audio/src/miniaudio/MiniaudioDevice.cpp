// miniaudio backend for IAudioDevice. miniaudio types never leave this file.
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <list>
#include <memory>
#include <vector>
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/Math.hpp"
#include "macro/core/Random.hpp"
#include "miniaudio.h"

namespace macro {
namespace {

class MaSoundEffect final : public ISoundEffect {
public:
    std::vector<float> pcm; // interleaved f32
    ma_uint32 channels = 1;
    ma_uint32 sampleRate = 48000;
    float DurationSeconds() const override {
        return static_cast<float>(pcm.size() / channels) / static_cast<float>(sampleRate);
    }
};

class MaMusicTrack final : public IMusicTrack {
public:
    ByteBuffer file;
    float duration = 0.0f;
    float DurationSeconds() const override { return duration; }
};

/// One playing SFX: a cursor into shared PCM + a sound node.
struct Voice {
    std::uint32_t id = 0;
    ma_audio_buffer_ref ref{};
    ma_sound sound{};
    bool active = false;
};

/// Generated voice: custom miniaudio data source producing samples on the audio thread.
struct SynthSource {
    ma_data_source_base base{};
    ma_uint32 sampleRate = 48000;
    std::atomic<float> targetFrequency{110.0f};
    std::atomic<float> targetNoise{0.0f};
    std::atomic<float> targetLowPass{2000.0f};
    SynthPatch patch{};
    // audio-thread state
    float frequency = 110.0f, noise = 0.0f, lowPass = 2000.0f;
    double phaseA = 0.0, phaseB = 0.0;
    float filterState = 0.0f;
    Random rng{0x5eed};

    static float Osc(Waveform w, double phase, Random& rng) {
        const float p = static_cast<float>(phase - std::floor(phase));
        switch (w) {
            case Waveform::Sine: return std::sin(kTau * p);
            case Waveform::Square: return p < 0.5f ? 1.0f : -1.0f;
            case Waveform::Saw: return 2.0f * p - 1.0f;
            case Waveform::Triangle: return 4.0f * std::abs(p - 0.5f) - 1.0f;
            case Waveform::Noise: return rng.Range(-1.0f, 1.0f);
        }
        return 0.0f;
    }

    static ma_result OnRead(ma_data_source* ds, void* out, ma_uint64 frameCount, ma_uint64* framesRead) {
        auto* s = static_cast<SynthSource*>(ds);
        auto* samples = static_cast<float*>(out);
        const float smoothing = 0.002f;
        const float tf = s->targetFrequency.load(std::memory_order_relaxed);
        const float tn = s->targetNoise.load(std::memory_order_relaxed);
        const float tl = s->targetLowPass.load(std::memory_order_relaxed);
        for (ma_uint64 i = 0; i < frameCount; ++i) {
            s->frequency += (tf - s->frequency) * smoothing;
            s->noise += (tn - s->noise) * smoothing;
            s->lowPass += (tl - s->lowPass) * smoothing;
            const float a = Osc(s->patch.oscA, s->phaseA, s->rng);
            const float b = Osc(s->patch.oscB, s->phaseB, s->rng);
            float v = Lerp(a, b, s->patch.oscBMix);
            v = Lerp(v, s->rng.Range(-1.0f, 1.0f), Clamp01(s->noise));
            const float alpha = std::clamp(kTau * s->lowPass / static_cast<float>(s->sampleRate), 0.0f, 1.0f);
            s->filterState += alpha * (v - s->filterState);
            samples[i] = s->filterState * 0.5f;
            s->phaseA += s->frequency / s->sampleRate;
            s->phaseB += s->frequency * s->patch.oscBRatio / s->sampleRate;
            if (s->phaseA > 1e6) { s->phaseA -= std::floor(s->phaseA); }
            if (s->phaseB > 1e6) { s->phaseB -= std::floor(s->phaseB); }
        }
        if (framesRead) { *framesRead = frameCount; }
        return MA_SUCCESS;
    }
    static ma_result OnSeek(ma_data_source*, ma_uint64) { return MA_SUCCESS; }
    static ma_result OnFormat(ma_data_source* ds, ma_format* f, ma_uint32* ch, ma_uint32* rate, ma_channel*, size_t) {
        *f = ma_format_f32; *ch = 1; *rate = static_cast<SynthSource*>(ds)->sampleRate;
        return MA_SUCCESS;
    }
    static ma_result OnCursor(ma_data_source*, ma_uint64* c) { *c = 0; return MA_SUCCESS; }
    static ma_result OnLength(ma_data_source*, ma_uint64* l) { *l = 0; return MA_NOT_IMPLEMENTED; }
};

const ma_data_source_vtable kSynthVTable = {SynthSource::OnRead, SynthSource::OnSeek, SynthSource::OnFormat,
                                            SynthSource::OnCursor, SynthSource::OnLength, nullptr, 0};

class MaSynthVoice final : public ISynthVoice {
public:
    MaSynthVoice(ma_engine* engine, ma_sound_group* group, const SynthPatch& patch) {
        m_source = std::make_unique<SynthSource>();
        m_source->sampleRate = ma_engine_get_sample_rate(engine);
        m_source->patch = patch;
        m_source->frequency = patch.frequency;
        m_source->targetFrequency = patch.frequency;
        m_source->noise = patch.noiseMix;
        m_source->targetNoise = patch.noiseMix;
        m_source->lowPass = patch.lowPassHz;
        m_source->targetLowPass = patch.lowPassHz;
        ma_data_source_config cfg = ma_data_source_config_init();
        cfg.vtable = &kSynthVTable;
        m_ok = ma_data_source_init(&cfg, &m_source->base) == MA_SUCCESS &&
               ma_sound_init_from_data_source(engine, m_source.get(), MA_SOUND_FLAG_NO_SPATIALIZATION, group, &m_sound) == MA_SUCCESS;
        if (m_ok) { ma_sound_set_volume(&m_sound, patch.volume); }
    }
    ~MaSynthVoice() override {
        if (m_ok) { ma_sound_uninit(&m_sound); }
        ma_data_source_uninit(&m_source->base);
    }
    void SetFrequency(float hz) override { m_source->targetFrequency.store(hz, std::memory_order_relaxed); }
    void SetVolume(float volume) override { if (m_ok) { ma_sound_set_volume(&m_sound, volume); } }
    void SetPan(float pan) override { if (m_ok) { ma_sound_set_pan(&m_sound, pan); } }
    void SetNoiseMix(float mix) override { m_source->targetNoise.store(mix, std::memory_order_relaxed); }
    void SetLowPass(float hz) override { m_source->targetLowPass.store(hz, std::memory_order_relaxed); }
    void Start() override { if (m_ok) { ma_sound_start(&m_sound); } }
    void Stop() override { if (m_ok) { ma_sound_stop(&m_sound); } }

private:
    std::unique_ptr<SynthSource> m_source;
    ma_sound m_sound{};
    bool m_ok = false;
};

class MiniaudioDevice final : public IAudioDevice {
public:
    ~MiniaudioDevice() override { Shutdown(); }

    bool Initialize() override {
        if (ma_engine_init(nullptr, &m_engine) != MA_SUCCESS) { return false; }
        for (auto& g : m_groups) {
            if (ma_sound_group_init(&m_engine, 0, nullptr, &g) != MA_SUCCESS) { return false; }
        }
        m_initialised = true;
        return true;
    }

    void Shutdown() override {
        if (!m_initialised) { return; }
        StopAll();
        StopMusicNow();
        for (auto& g : m_groups) { ma_sound_group_uninit(&g); }
        ma_engine_uninit(&m_engine);
        m_initialised = false;
    }

    std::unique_ptr<ISoundEffect> CreateSoundEffect(const ByteBuffer& encoded) override {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, ma_engine_get_sample_rate(&m_engine));
        ma_uint64 frames = 0;
        void* pcm = nullptr;
        if (ma_decode_memory(encoded.data(), encoded.size(), &cfg, &frames, &pcm) != MA_SUCCESS) { return nullptr; }
        auto effect = std::make_unique<MaSoundEffect>();
        effect->channels = cfg.channels;
        effect->sampleRate = cfg.sampleRate;
        const auto* samples = static_cast<const float*>(pcm);
        effect->pcm.assign(samples, samples + frames * cfg.channels);
        ma_free(pcm, nullptr);
        return effect;
    }

    std::unique_ptr<ISoundEffect> CreateSoundEffectFromPcm(std::span<const float> interleaved, int channels, int sampleRate) override {
        auto effect = std::make_unique<MaSoundEffect>();
        effect->pcm.assign(interleaved.begin(), interleaved.end());
        effect->channels = static_cast<ma_uint32>(channels);
        effect->sampleRate = static_cast<ma_uint32>(sampleRate);
        return effect;
    }

    std::unique_ptr<IMusicTrack> CreateMusicTrack(ByteBuffer encoded) override {
        ma_decoder probe;
        if (ma_decoder_init_memory(encoded.data(), encoded.size(), nullptr, &probe) != MA_SUCCESS) { return nullptr; }
        auto track = std::make_unique<MaMusicTrack>();
        ma_uint64 length = 0;
        ma_decoder_get_length_in_pcm_frames(&probe, &length);
        track->duration = probe.outputSampleRate ? static_cast<float>(length) / static_cast<float>(probe.outputSampleRate) : 0.0f;
        ma_decoder_uninit(&probe);
        track->file = std::move(encoded);
        return track;
    }

    std::unique_ptr<ISynthVoice> CreateSynthVoice(const SynthPatch& patch) override {
        return std::make_unique<MaSynthVoice>(&m_engine, Group(patch.bus), patch);
    }

    VoiceHandle Play(const ISoundEffect& sound, const PlayParams& params) override {
        const auto& fx = static_cast<const MaSoundEffect&>(sound);
        if (fx.pcm.empty()) { return {}; }
        Voice& v = AcquireVoice();
        if (ma_audio_buffer_ref_init(ma_format_f32, fx.channels, fx.pcm.data(), fx.pcm.size() / fx.channels, &v.ref) != MA_SUCCESS) { return {}; }
        v.ref.sampleRate = fx.sampleRate;
        if (ma_sound_init_from_data_source(&m_engine, &v.ref, MA_SOUND_FLAG_NO_SPATIALIZATION, Group(params.bus), &v.sound) != MA_SUCCESS) {
            ma_audio_buffer_ref_uninit(&v.ref);
            return {};
        }
        v.active = true;
        v.id = ++m_nextVoiceId;
        ma_sound_set_volume(&v.sound, params.volume);
        ma_sound_set_pan(&v.sound, params.pan);
        ma_sound_set_pitch(&v.sound, params.pitch);
        ma_sound_set_looping(&v.sound, params.loop);
        ma_sound_start(&v.sound);
        return VoiceHandle{v.id};
    }

    void Stop(VoiceHandle handle) override {
        if (Voice* v = Find(handle)) { Release(*v); }
    }

    void SetVoiceParams(VoiceHandle handle, float volume, float pan, float pitch) override {
        if (Voice* v = Find(handle)) {
            ma_sound_set_volume(&v->sound, volume);
            ma_sound_set_pan(&v->sound, pan);
            ma_sound_set_pitch(&v->sound, pitch);
        }
    }

    bool IsPlaying(VoiceHandle handle) const override {
        for (const auto& v : m_voices) { if (v.active && v.id == handle.value) { return !ma_sound_at_end(&v.sound); } }
        return false;
    }

    void StopAll() override {
        for (auto& v : m_voices) { if (v.active) { Release(v); } }
    }

    void PlayMusic(IMusicTrack& track, float fadeInSeconds, bool loop) override {
        StopMusicNow();
        auto& t = static_cast<MaMusicTrack&>(track);
        m_music = std::make_unique<MusicState>();
        if (ma_decoder_init_memory(t.file.data(), t.file.size(), nullptr, &m_music->decoder) != MA_SUCCESS) { m_music.reset(); return; }
        if (ma_sound_init_from_data_source(&m_engine, &m_music->decoder, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_STREAM,
                                           Group(AudioBus::Music), &m_music->sound) != MA_SUCCESS) {
            ma_decoder_uninit(&m_music->decoder);
            m_music.reset();
            return;
        }
        ma_sound_set_looping(&m_music->sound, loop);
        ma_sound_set_fade_in_milliseconds(&m_music->sound, 0.0f, 1.0f, static_cast<ma_uint64>(fadeInSeconds * 1000.0f));
        ma_sound_start(&m_music->sound);
    }

    void StopMusic(float fadeOutSeconds) override {
        if (!m_music) { return; }
        if (fadeOutSeconds <= 0.0f) { StopMusicNow(); return; }
        const ma_uint64 frames = static_cast<ma_uint64>(fadeOutSeconds * ma_engine_get_sample_rate(&m_engine));
        ma_sound_stop_with_fade_in_pcm_frames(&m_music->sound, frames);
        m_music->stopping = true;
    }

    void PauseMusic() override { if (m_music) { ma_sound_stop(&m_music->sound); } }
    void ResumeMusic() override { if (m_music) { ma_sound_start(&m_music->sound); } }

    void SetBusVolume(AudioBus bus, float volume) override {
        if (bus == AudioBus::Master) { ma_engine_set_volume(&m_engine, volume); m_masterVolume = volume; }
        else { ma_sound_group_set_volume(Group(bus), volume); }
    }
    float GetBusVolume(AudioBus bus) const override {
        return bus == AudioBus::Master ? m_masterVolume : ma_sound_group_get_volume(&m_groups[static_cast<std::size_t>(bus)]);
    }

    void Update(float) override {
        for (auto& v : m_voices) {
            if (v.active && ma_sound_at_end(&v.sound)) { Release(v); }
        }
        if (m_music && m_music->stopping && !ma_sound_is_playing(&m_music->sound)) { StopMusicNow(); }
    }

private:
    struct MusicState {
        ma_decoder decoder{};
        ma_sound sound{};
        bool stopping = false;
    };

    ma_sound_group* Group(AudioBus bus) {
        return bus == AudioBus::Master ? nullptr : &m_groups[static_cast<std::size_t>(bus)];
    }
    Voice& AcquireVoice() {
        for (auto& v : m_voices) { if (!v.active) { return v; } }
        return m_voices.emplace_back(); // std::list: stable addresses (miniaudio keeps pointers)
    }
    Voice* Find(VoiceHandle h) {
        for (auto& v : m_voices) { if (v.active && v.id == h.value) { return &v; } }
        return nullptr;
    }
    void Release(Voice& v) {
        ma_sound_uninit(&v.sound);
        ma_audio_buffer_ref_uninit(&v.ref);
        v.active = false;
    }
    void StopMusicNow() {
        if (!m_music) { return; }
        ma_sound_uninit(&m_music->sound);
        ma_decoder_uninit(&m_music->decoder);
        m_music.reset();
    }

    ma_engine m_engine{};
    std::array<ma_sound_group, static_cast<std::size_t>(AudioBus::Count)> m_groups{};
    std::list<Voice> m_voices;
    std::unique_ptr<MusicState> m_music;
    std::uint32_t m_nextVoiceId = 0;
    float m_masterVolume = 1.0f;
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IAudioDevice> CreateDefaultAudioDevice() { return std::make_unique<MiniaudioDevice>(); }

} // namespace macro
