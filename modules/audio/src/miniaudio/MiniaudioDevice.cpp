// miniaudio backend for IAudioDevice. miniaudio types never leave this file.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/audio/Effects.hpp"
#include "macro/core/audio/RingBuffer.hpp"
#include "macro/core/Math.hpp"
#include "macro/core/Random.hpp"
#include "miniaudio.h"

namespace macro {
namespace {

class MaSoundEffect final : public ISoundEffect {
public:
    // Interleaved f32, shared with every voice playing it: a voice keeps the samples alive even if the
    // asset is hot-reloaded or released while it is still playing on the audio thread.
    std::shared_ptr<const std::vector<float>> pcm = std::make_shared<std::vector<float>>();
    ma_uint32 channels = 1;
    ma_uint32 sampleRate = 48000;
    float DurationSeconds() const override {
        return channels && sampleRate ? static_cast<float>(pcm->size() / channels) / static_cast<float>(sampleRate) : 0.0f;
    }
};

class MaMusicTrack final : public IMusicTrack {
public:
    ByteBuffer file;
    std::function<std::unique_ptr<IAudioStream>()> open; ///< set: decoded by the media service's stream, not ma_decoder
    float duration = 0.0f;
    float DurationSeconds() const override { return duration; }
};

/// One playing SFX: a cursor into shared PCM + a sound node.
/// A miniaudio node running an IAudioEffect in place (bus effect chains).
struct EffectNode {
    ma_node_base base{}; // first: miniaudio treats the struct as a node
    IAudioEffect* effect = nullptr;
    ma_uint32 channels = 2;
};
void ProcessEffectNode(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount) {
    auto* n = static_cast<EffectNode*>(node);
    const ma_uint32 frames = std::min(*inCount, *outCount);
    std::memcpy(out[0], in[0], sizeof(float) * frames * n->channels);
    n->effect->Process(std::span<float>(out[0], std::size_t(frames) * n->channels), n->channels);
    *outCount = frames;
}
ma_node_vtable g_effectVtable = {ProcessEffectNode, nullptr, 1, 1, 0};

/// Per-voice binaural renderer: the voice's (unpanned) output downmixed to mono, then dsp::SphericalHeadBinaural.
struct BinauralNode {
    ma_node_base base{};
    dsp::SphericalHeadBinaural head;
    dsp::HrtfBinaural hrtf;                    ///< used instead of `head` when `hrir` is set
    std::shared_ptr<const dsp::HrirSet> hrir;  ///< keeps the set alive while this voice uses it
    std::atomic<float> azimuth{0}, elevation{0};
    float appliedAzimuth = 1e9f, appliedElevation = 1e9f;
    ma_uint32 inChannels = 2;
    std::array<float, 4096> mono{};
};
void ProcessBinauralNode(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount) {
    auto* n = static_cast<BinauralNode*>(node);
    const float az = n->azimuth.load(std::memory_order_relaxed), el = n->elevation.load(std::memory_order_relaxed);
    if (az != n->appliedAzimuth || el != n->appliedElevation) {
        if (n->hrir) { n->hrtf.SetDirection(az, el); } else { n->head.SetDirection(az, el); }
        n->appliedAzimuth = az, n->appliedElevation = el;
    }
    ma_uint32 done = 0;
    const ma_uint32 frames = std::min(*inCount, *outCount);
    while (done < frames) {
        const ma_uint32 chunk = std::min<ma_uint32>(frames - done, ma_uint32(n->mono.size()));
        for (ma_uint32 i = 0; i < chunk; ++i) {
            float sum = 0;
            for (ma_uint32 c = 0; c < n->inChannels; ++c) { sum += in[0][(done + i) * n->inChannels + c]; }
            n->mono[i] = sum / float(n->inChannels);
        }
        const std::span<const float> mono(n->mono.data(), chunk);
        const std::span<float> stereo(out[0] + std::size_t(done) * 2, std::size_t(chunk) * 2);
        if (n->hrir) { n->hrtf.Process(mono, stereo); } else { n->head.Process(mono, stereo); }
        done += chunk;
    }
    *outCount = frames;
}
ma_node_vtable g_binauralVtable = {ProcessBinauralNode, nullptr, 1, 1, 0};

/// Early reflections: the input plus up to 4 delayed (<= 200 ms), panned, quieter copies of its mono mix. Taps are set
/// from the game thread (atomics); gains glide per block and delays move gradually so changes do not click.
struct ReflectionsNode {
    ma_node_base base{};
    static constexpr std::size_t kRing = 16384; // (> 200 ms at 48 kHz, a power of two)
    std::unique_ptr<float[]> ring; ///< allocated with the node (only voices with reflections pay for it)
    std::size_t write = 0;
    float sampleRate = 48000.0f;
    struct Tap { std::atomic<float> delay{0}, gain{0}, pan{0}; float curDelay = 0, curGain = 0; };
    std::array<Tap, 4> taps{};
    std::atomic<int> count{0};
};
void ProcessReflectionsNode(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount) {
    auto* n = static_cast<ReflectionsNode*>(node);
    const ma_uint32 frames = std::min(*inCount, *outCount);
    const int count = std::clamp(n->count.load(std::memory_order_relaxed), 0, 4);
    for (ma_uint32 i = 0; i < frames; ++i) { // stereo in -> the same stereo out, mono history into the ring
        const float l = in[0][i * 2], r = in[0][i * 2 + 1];
        out[0][i * 2] = l, out[0][i * 2 + 1] = r;
        n->ring[(n->write + i) & (ReflectionsNode::kRing - 1)] = (l + r) * 0.5f;
    }
    for (int t = 0; t < 4; ++t) {
        ReflectionsNode::Tap& tap = n->taps[std::size_t(t)];
        const float targetGain = t < count ? tap.gain.load(std::memory_order_relaxed) : 0.0f;
        const float targetDelay = std::clamp(tap.delay.load(std::memory_order_relaxed) * n->sampleRate / 1000.0f, 1.0f, float(ReflectionsNode::kRing - 2));
        if (tap.curGain == 0.0f && targetGain == 0.0f) { tap.curDelay = targetDelay; continue; }
        if (tap.curGain == 0.0f) { tap.curDelay = targetDelay; } // (starting from silence: jump)
        const float pan = std::clamp(tap.pan.load(std::memory_order_relaxed), -1.0f, 1.0f);
        const float gl = std::sqrt(0.5f * (1.0f - pan)), gr = std::sqrt(0.5f * (1.0f + pan));
        const float g0 = tap.curGain, d0 = tap.curDelay;
        const float maxMove = 0.05f * float(frames); // delay glides at most 5 % pitch shift
        const float d1 = d0 + std::clamp(targetDelay - d0, -maxMove, maxMove);
        for (ma_uint32 i = 0; i < frames; ++i) {
            const float f = float(i) / float(frames);
            const float delay = d0 + (d1 - d0) * f, gain = g0 + (targetGain - g0) * f;
            const float pos = float(n->write + i) - delay;
            const float fl = std::floor(pos);
            const std::size_t a = std::size_t(std::int64_t(fl)) & (ReflectionsNode::kRing - 1), b = (a + 1) & (ReflectionsNode::kRing - 1);
            const float s = n->ring[a] + (n->ring[b] - n->ring[a]) * (pos - fl);
            out[0][i * 2] += s * gain * gl, out[0][i * 2 + 1] += s * gain * gr;
        }
        tap.curGain = targetGain, tap.curDelay = d1;
    }
    n->write = (n->write + frames) & (ReflectionsNode::kRing - 1);
    *outCount = frames;
}
ma_node_vtable g_reflectionsVtable = {ProcessReflectionsNode, nullptr, 1, 1, 0};

/// Optional per-voice nodes between the sound and its bus: [binaural] -> [low-pass] -> [reflections] -> group.
struct VoiceNodes {
    ma_lpf_node lowPass{};
    bool hasLowPass = false;
    float cutoff = 22050.0f;
    BinauralNode binaural{};
    bool hasBinaural = false, binauralOn = false;
    ReflectionsNode reflections{};
    bool hasReflections = false;
};

struct StreamSource;

struct Voice {
    std::uint32_t id = 0;
    std::shared_ptr<const std::vector<float>> samples; ///< keeps the PCM alive while playing
    ma_audio_buffer_ref ref{};
    ma_sound sound{};
    std::unique_ptr<StreamSource> stream; ///< live stream voices (PlayStream) instead of samples
    ma_node* destination = nullptr; ///< the bus's group (or the endpoint)
    std::unique_ptr<VoiceNodes> nodes;
    float pan = 0.0f;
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

/// A live stream (voice chat, microphone monitoring, generated audio): reads what the game pushed into a ring buffer;
/// silence while it is empty. Keeps latency bounded: when more than `maxLatency` seconds wait, the oldest is skipped.
struct StreamSource {
    ma_data_source_base base{};
    std::shared_ptr<AudioRingBuffer> ring;
    AudioFill fill; ///< PlayCallback: the game's function fills each block instead of the ring
    ma_uint32 channels = 1, sampleRate = 48000;
    float maxLatency = 0.25f;
    static ma_result OnRead(ma_data_source* ds, void* out, ma_uint64 frameCount, ma_uint64* framesRead) {
        auto* s = static_cast<StreamSource*>(ds);
        if (s->fill) {
            auto* f = static_cast<float*>(out);
            const std::span<float> block(f, std::size_t(frameCount) * s->channels);
            std::fill(block.begin(), block.end(), 0.0f);
            s->fill(block, int(s->sampleRate));
            if (framesRead) { *framesRead = frameCount; }
            return MA_SUCCESS;
        }
        const std::size_t samples = std::size_t(frameCount) * s->channels;
        const std::size_t limit = std::size_t(s->maxLatency * float(s->sampleRate * s->channels));
        if (s->ring->Available() > limit + samples) { // catch up: drop the oldest beyond the latency limit
            float skip[1024];
            std::size_t extra = s->ring->Available() - limit - samples;
            while (extra > 0) { extra -= s->ring->Read(std::span(skip, std::min(extra, std::size(skip)))); }
        }
        auto* f = static_cast<float*>(out);
        const std::size_t got = s->ring->Read(std::span(f, samples));
        std::fill(f + got, f + samples, 0.0f); // underrun: silence, never stop
        if (framesRead) { *framesRead = frameCount; }
        return MA_SUCCESS;
    }
    static ma_result OnSeek(ma_data_source*, ma_uint64) { return MA_SUCCESS; }
    static ma_result OnFormat(ma_data_source* ds, ma_format* f, ma_uint32* ch, ma_uint32* rate, ma_channel*, size_t) {
        auto* s = static_cast<StreamSource*>(ds);
        *f = ma_format_f32, *ch = s->channels, *rate = s->sampleRate;
        return MA_SUCCESS;
    }
    static ma_result OnCursor(ma_data_source*, ma_uint64* c) { *c = 0; return MA_SUCCESS; }
    static ma_result OnLength(ma_data_source*, ma_uint64* l) { *l = 0; return MA_NOT_IMPLEMENTED; }
};
/// Music from an IAudioStream (the media service decodes; miniaudio resamples and mixes it).
struct CodecSource {
    ma_data_source_base base{};
    std::unique_ptr<IAudioStream> stream;
    static ma_result OnRead(ma_data_source* ds, void* out, ma_uint64 frameCount, ma_uint64* framesRead) {
        auto* s = static_cast<CodecSource*>(ds);
        const std::size_t got = s->stream->Read(static_cast<float*>(out), std::size_t(frameCount));
        if (framesRead) { *framesRead = got; }
        return got == 0 && frameCount > 0 ? MA_AT_END : MA_SUCCESS;
    }
    static ma_result OnSeek(ma_data_source* ds, ma_uint64 frame) { return static_cast<CodecSource*>(ds)->stream->Seek(frame) ? MA_SUCCESS : MA_ERROR; }
    static ma_result OnFormat(ma_data_source* ds, ma_format* f, ma_uint32* ch, ma_uint32* rate, ma_channel*, size_t) {
        auto* s = static_cast<CodecSource*>(ds);
        *f = ma_format_f32, *ch = ma_uint32(s->stream->Channels()), *rate = ma_uint32(s->stream->SampleRate());
        return MA_SUCCESS;
    }
    static ma_result OnCursor(ma_data_source*, ma_uint64* c) { *c = 0; return MA_NOT_IMPLEMENTED; }
    static ma_result OnLength(ma_data_source* ds, ma_uint64* l) {
        *l = static_cast<CodecSource*>(ds)->stream->Frames();
        return *l ? MA_SUCCESS : MA_NOT_IMPLEMENTED;
    }
};
const ma_data_source_vtable kCodecVTable = {CodecSource::OnRead, CodecSource::OnSeek, CodecSource::OnFormat, CodecSource::OnCursor,
                                            CodecSource::OnLength, nullptr, 0};

const ma_data_source_vtable kStreamVTable = {StreamSource::OnRead, StreamSource::OnSeek, StreamSource::OnFormat, StreamSource::OnCursor,
                                             StreamSource::OnLength, nullptr, 0};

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

#if defined(__wasm__)
IAudioDevice* g_webDevice = nullptr;
ma_engine* g_webEngine = nullptr;
float g_webAudioBuffer[4096 * 2];
#endif

class MiniaudioDevice final : public IAudioDevice {
public:
    explicit MiniaudioDevice(bool offline = false, bool nullBackend = false) : m_offline(offline), m_nullBackend(nullBackend) {}
    ~MiniaudioDevice() override { Shutdown(); }

    bool RenderOffline(std::span<float> stereo) override {
        if (!m_offline || !m_initialised) { return false; }
        ma_engine_read_pcm_frames(&m_engine, stereo.data(), stereo.size() / 2, nullptr);
        return true;
    }

    bool Initialize() override {
#if defined(__wasm__)
        // Web: no device I/O inside WebAssembly. miniaudio still mixes everything; the page's Web Audio
        // callback pulls the mixed frames through macro_web_audio_render().
        ma_engine_config cfg = ma_engine_config_init();
        cfg.noDevice = MA_TRUE;
        cfg.channels = 2;
        cfg.sampleRate = 48000;
        if (ma_engine_init(&cfg, &m_engine) != MA_SUCCESS) { return false; }
        g_webEngine = &m_engine;
        g_webDevice = this;
#else
        if (m_offline) {
            ma_engine_config cfg = ma_engine_config_init();
            cfg.noDevice = MA_TRUE, cfg.channels = 2, cfg.sampleRate = 48000;
            if (ma_engine_init(&cfg, &m_engine) != MA_SUCCESS) { return false; }
        } else if (!InitNativeOutput()) {
            return false;
        }
#endif
        // Group 0 (Master) is a submix every other bus feeds, so master effects see everything.
        static_assert(std::size_t(AudioBus::Master) == 0);
        for (std::size_t i = 0; i < m_groups.size(); ++i) {
            if (ma_sound_group_init(&m_engine, 0, i == 0 ? nullptr : &m_groups[0], &m_groups[i]) != MA_SUCCESS) {
                for (std::size_t k = i; k-- > 0;) { ma_sound_group_uninit(&m_groups[k]); } // undo partial init (children first)
#if defined(__wasm__)
                g_webEngine = nullptr;
                g_webDevice = nullptr;
#endif
                CloseOutputDevice();
                ma_engine_uninit(&m_engine);
                CloseContext();
                return false;
            }
        }
#if !defined(__wasm__)
        if (m_haveDevice) { ma_device_start(&m_device); } // the engine is complete: start pulling mixed frames
#endif
        m_initialised = true;
        return true;
    }

#if !defined(__wasm__) // the web page owns output (Web Audio): no device list here
    /// Output devices by name (playback); "" in SelectOutput = the system default, which follows the OS default.
    std::vector<std::string> OutputDevices() override {
        std::vector<std::string> out;
        if (!m_haveContext) { return out; }
        ma_device_info* infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&m_context, &infos, &count, nullptr, nullptr) != MA_SUCCESS) { return out; }
        m_outputInfos.assign(infos, infos + count);
        for (ma_uint32 i = 0; i < count; ++i) { out.emplace_back(infos[i].name); }
        return out;
    }

    bool SelectOutput(std::string_view name) override {
        if (!m_haveContext) { return name.empty(); }
        if (m_haveDevice && name == m_outputName) { return true; }
        std::optional<ma_device_id> id;
        if (!name.empty()) {
            OutputDevices(); // fresh ids (a replugged device gets a new one)
            for (const ma_device_info& info : m_outputInfos) {
                if (name == info.name) { id = info.id; break; }
            }
            if (!id) { return false; }
        }
        const ma_uint32 rate = ma_engine_get_sample_rate(&m_engine); // the engine's rate is fixed: the device converts
        CloseOutputDevice();
        bool ok = OpenOutputDevice(id ? &*id : nullptr, rate);
        if (!ok && id) { ok = OpenOutputDevice(nullptr, rate), id.reset(); } // fall back to the default rather than silence
        if (ok && m_initialised) { ma_device_start(&m_device); }
        m_outputName = id ? std::string(name) : std::string();
        return ok && (id.has_value() || name.empty());
    }
#endif

    void Shutdown() override {
        if (!m_initialised) { return; }
        CloseOutputDevice(); // stop the audio thread first: it reads the engine
        StopAll();
        StopMusicNow();
        m_envReverbOn = false;
        for (std::size_t b = 0; b < m_busEffects.size(); ++b) {
            if (!m_busEffects[b].empty()) { SetBusEffects(AudioBus(b), {}); }
        }
        for (std::size_t g = m_groups.size(); g-- > 0;) { ma_sound_group_uninit(&m_groups[g]); } // Master (the parent) last
#if defined(__wasm__)
        g_webEngine = nullptr;
        g_webDevice = nullptr;
#endif
        ma_engine_uninit(&m_engine);
        CloseContext();
        m_initialised = false;
    }

    std::unique_ptr<ISoundEffect> CreateSoundEffect(const ByteBuffer& encoded) override {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, ma_engine_get_sample_rate(&m_engine));
        ma_uint64 frames = 0;
        void* raw = nullptr;
        if (ma_decode_memory(encoded.data(), encoded.size(), &cfg, &frames, &raw) != MA_SUCCESS) { return nullptr; }
        const std::unique_ptr<void, void (*)(void*)> pcm(raw, [](void* p) { ma_free(p, nullptr); }); // freed on every path
        if (cfg.channels == 0 || frames == 0) { return nullptr; }
        auto effect = std::make_unique<MaSoundEffect>();
        effect->channels = cfg.channels;
        effect->sampleRate = cfg.sampleRate;
        const auto* samples = static_cast<const float*>(pcm.get());
        effect->pcm = std::make_shared<const std::vector<float>>(samples, samples + frames * cfg.channels);
        return effect;
    }

    std::unique_ptr<ISoundEffect> CreateSoundEffectFromPcm(std::span<const float> interleaved, int channels, int sampleRate) override {
        if (channels < 1 || channels > 8 || sampleRate < 1) { return nullptr; }
        auto effect = std::make_unique<MaSoundEffect>();
        effect->pcm = std::make_shared<const std::vector<float>>(interleaved.begin(), interleaved.end());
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

    std::unique_ptr<IMusicTrack> CreateMusicStream(std::function<std::unique_ptr<IAudioStream>()> open, float durationSeconds) override {
        if (!open) { return nullptr; }
        auto track = std::make_unique<MaMusicTrack>();
        track->open = std::move(open), track->duration = durationSeconds;
        return track;
    }

    std::unique_ptr<ISynthVoice> CreateSynthVoice(const SynthPatch& patch) override {
        return std::make_unique<MaSynthVoice>(&m_engine, Group(patch.bus), patch);
    }

    VoiceHandle Play(const ISoundEffect& sound, const PlayParams& params) override {
        const auto& fx = static_cast<const MaSoundEffect&>(sound);
        if (!fx.pcm || fx.pcm->empty() || fx.channels == 0) { return {}; }
        Voice& v = AcquireVoice();
        v.samples = fx.pcm;
        if (ma_audio_buffer_ref_init(ma_format_f32, fx.channels, v.samples->data(), v.samples->size() / fx.channels, &v.ref) != MA_SUCCESS) {
            v.samples.reset();
            return {};
        }
        v.ref.sampleRate = fx.sampleRate;
        if (ma_sound_init_from_data_source(&m_engine, &v.ref, MA_SOUND_FLAG_NO_SPATIALIZATION, Group(params.bus), &v.sound) != MA_SUCCESS) {
            ma_audio_buffer_ref_uninit(&v.ref);
            v.samples.reset();
            return {};
        }
        v.active = true;
        v.id = ++m_nextVoiceId;
        v.destination = Group(params.bus) ? static_cast<ma_node*>(Group(params.bus)) : ma_engine_get_endpoint(&m_engine);
        v.pan = params.pan;
        ma_sound_set_volume(&v.sound, params.volume);
        ma_sound_set_pan(&v.sound, params.pan);
        ma_sound_set_pitch(&v.sound, params.pitch);
        ma_sound_set_looping(&v.sound, params.loop);
        ma_sound_start(&v.sound);
        return VoiceHandle{v.id};
    }

    VoiceHandle PlayCallback(AudioFill fill, int channels, int sampleRate, const PlayParams& params) override {
        if (!fill) { return {}; }
        return StartLiveVoice(nullptr, std::move(fill), channels, sampleRate, params);
    }

    VoiceHandle PlayStream(std::shared_ptr<AudioRingBuffer> source, int channels, int sampleRate, const PlayParams& params) override {
        if (!source) { return {}; }
        return StartLiveVoice(std::move(source), {}, channels, sampleRate, params);
    }

    VoiceHandle StartLiveVoice(std::shared_ptr<AudioRingBuffer> source, AudioFill fill, int channels, int sampleRate, const PlayParams& params) {
        if (channels < 1 || channels > 2 || sampleRate <= 0) { return {}; }
        Voice& v = AcquireVoice();
        v.stream = std::make_unique<StreamSource>();
        v.stream->ring = std::move(source), v.stream->fill = std::move(fill);
        v.stream->channels = ma_uint32(channels), v.stream->sampleRate = ma_uint32(sampleRate);
        ma_data_source_config dsc = ma_data_source_config_init();
        dsc.vtable = &kStreamVTable;
        if (ma_data_source_init(&dsc, &v.stream->base) != MA_SUCCESS ||
            ma_sound_init_from_data_source(&m_engine, &v.stream->base, MA_SOUND_FLAG_NO_SPATIALIZATION, Group(params.bus), &v.sound) != MA_SUCCESS) {
            v.stream.reset();
            return {};
        }
        v.active = true;
        v.id = ++m_nextVoiceId;
        v.destination = Group(params.bus);
        v.pan = params.pan;
        ma_sound_set_volume(&v.sound, params.volume);
        ma_sound_set_pan(&v.sound, params.pan);
        ma_sound_start(&v.sound);
        return VoiceHandle{v.id};
    }

    void Stop(VoiceHandle handle) override {
        if (Voice* v = Find(handle)) { Release(*v); }
    }

    void SetVoiceParams(VoiceHandle handle, float volume, float pan, float pitch) override {
        if (Voice* v = Find(handle)) {
            v->pan = pan;
            ma_sound_set_volume(&v->sound, volume);
            ma_sound_set_pan(&v->sound, v->nodes && v->nodes->binauralOn ? 0.0f : pan); // binaural places it instead
            ma_sound_set_pitch(&v->sound, pitch);
        }
    }

    void SetVoiceLowPass(VoiceHandle handle, float cutoffHz) override {
        Voice* v = Find(handle);
        if (!v) { return; }
        cutoffHz = std::clamp(cutoffHz, 50.0f, 22050.0f);
        if (!v->nodes && cutoffHz >= 20000.0f) { return; } // nothing to do: no filter
        VoiceNodes& n = Nodes(*v);
        if (!n.hasLowPass) {
            const ma_uint32 ch = ma_engine_get_channels(&m_engine);
            ma_lpf_node_config cfg = ma_lpf_node_config_init(ch, ma_engine_get_sample_rate(&m_engine), cutoffHz, 2);
            if (ma_lpf_node_init(ma_engine_get_node_graph(&m_engine), &cfg, nullptr, &n.lowPass) != MA_SUCCESS) { return; }
            n.hasLowPass = true, n.cutoff = cutoffHz;
            Rewire(*v);
        } else if (std::fabs(cutoffHz - n.cutoff) > n.cutoff * 0.03f) { // retune on audible changes only
            ma_lpf_config cfg = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&m_engine), ma_engine_get_sample_rate(&m_engine), cutoffHz, 2);
            ma_lpf_node_reinit(&cfg, &n.lowPass);
            n.cutoff = cutoffHz;
        }
    }

    void SetVoiceReflections(VoiceHandle handle, std::span<const ReflectionTap> taps) override {
        Voice* v = Find(handle);
        if (!v || (taps.empty() && (!v->nodes || !v->nodes->hasReflections))) { return; }
        VoiceNodes& n = Nodes(*v);
        if (!n.hasReflections) {
            const ma_uint32 ch = ma_engine_get_channels(&m_engine);
            if (ch != 2) { return; } // (stereo mixes only)
            n.reflections.sampleRate = float(ma_engine_get_sample_rate(&m_engine));
            n.reflections.ring = std::make_unique<float[]>(ReflectionsNode::kRing);
            ma_node_config cfg = ma_node_config_init();
            cfg.vtable = &g_reflectionsVtable, cfg.pInputChannels = &ch, cfg.pOutputChannels = &ch;
            if (ma_node_init(ma_engine_get_node_graph(&m_engine), &cfg, nullptr, &n.reflections.base) != MA_SUCCESS) { return; }
            n.hasReflections = true;
            Rewire(*v);
        }
        const std::size_t count = std::min<std::size_t>(taps.size(), 4);
        for (std::size_t i = 0; i < count; ++i) {
            n.reflections.taps[i].delay.store(std::clamp(taps[i].delayMs, 0.0f, 200.0f), std::memory_order_relaxed);
            n.reflections.taps[i].gain.store(std::clamp(taps[i].gain, 0.0f, 1.0f), std::memory_order_relaxed);
            n.reflections.taps[i].pan.store(taps[i].pan, std::memory_order_relaxed);
        }
        n.reflections.count.store(int(count), std::memory_order_relaxed);
    }

    void SetVoiceBinaural(VoiceHandle handle, bool enabled, float azimuth, float elevation) override {
        Voice* v = Find(handle);
        if (!v || (!enabled && (!v->nodes || !v->nodes->binauralOn))) { return; }
        VoiceNodes& n = Nodes(*v);
        if (enabled && !n.hasBinaural) {
            const ma_uint32 inCh = ma_engine_get_channels(&m_engine), outCh = 2;
            if (outCh != inCh) { return; } // the engine mixes stereo here; other layouts: TODO
            n.binaural.inChannels = inCh;
            n.binaural.head.Prepare(float(ma_engine_get_sample_rate(&m_engine)));
            n.binaural.hrir = m_hrtf;
            if (m_hrtf) { n.binaural.hrtf.Prepare(m_hrtf.get(), 64), n.binaural.appliedAzimuth = 1e9f; }
            ma_node_config cfg = ma_node_config_init();
            cfg.vtable = &g_binauralVtable, cfg.pInputChannels = &inCh, cfg.pOutputChannels = &outCh;
            if (ma_node_init(ma_engine_get_node_graph(&m_engine), &cfg, nullptr, &n.binaural.base) != MA_SUCCESS) { return; }
            n.hasBinaural = true;
        }
        n.binaural.azimuth.store(azimuth, std::memory_order_relaxed), n.binaural.elevation.store(elevation, std::memory_order_relaxed);
        if (n.binauralOn != enabled) {
            n.binauralOn = enabled;
            ma_sound_set_pan(&v->sound, enabled ? 0.0f : v->pan);
            Rewire(*v);
        }
    }

    float OutputLatencySeconds() const override {
#if !defined(__wasm__)
        if (m_haveDevice && m_device.sampleRate > 0) {
            return float(m_device.playback.internalPeriodSizeInFrames) * float(m_device.playback.internalPeriods) / float(m_device.sampleRate);
        }
#endif
        return 0.0f;
    }

    bool SetHrtf(std::shared_ptr<const dsp::HrirSet> set) override {
        if (set && std::fabs(set->sampleRate - float(ma_engine_get_sample_rate(&m_engine))) > 0.5f) { return false; }
        m_hrtf = std::move(set);
        return true;
    }

    void SetBusEffects(AudioBus bus, std::vector<std::shared_ptr<IAudioEffect>> chain) override {
        if (!m_initialised) { return; }
        for (auto& e : chain) {
            if (e) { e->Prepare(float(ma_engine_get_sample_rate(&m_engine)), ma_engine_get_channels(&m_engine)); }
        }
        m_busEffectRefs[static_cast<std::size_t>(bus)] = std::move(chain);
        BuildChain(bus);
    }

    void SetEnvironmentReverb(const dsp::Reverb::Params& params, float amount) override {
        if (!m_initialised) { return; }
        const bool on = amount > 0.001f;
        if (on) {
            if (!m_envReverb) {
                m_envReverb = std::make_shared<ReverbEffect>();
                m_envReverb->Prepare(float(ma_engine_get_sample_rate(&m_engine)), ma_engine_get_channels(&m_engine));
            }
            dsp::Reverb::Params p = params;
            p.wet *= std::clamp(amount, 0.0f, 1.0f), p.dry = 1.0f;
            m_envReverb->SetParams(p);
        }
        if (on != m_envReverbOn) { m_envReverbOn = on, BuildChain(AudioBus::Sfx); }
    }

    /// bus group -> the game's effects -> (Sfx: the environment reverb) -> Master submix (or the endpoint for Master).
    void BuildChain(AudioBus bus) {
        const std::size_t b = static_cast<std::size_t>(bus);
        auto& nodes = m_busEffects[b];
        ma_sound_group* group = Group(bus);
        ma_node* destination = bus == AudioBus::Master ? ma_engine_get_endpoint(&m_engine) : static_cast<ma_node*>(&m_groups[0]);
        ma_node_attach_output_bus(group, 0, destination, 0); // straight through while rebuilding
        for (auto& n : nodes) { ma_node_uninit(&n->base, nullptr); }
        nodes.clear();
        std::vector<IAudioEffect*> chain;
        for (auto& e : m_busEffectRefs[b]) {
            if (e) { chain.push_back(e.get()); }
        }
        if (bus == AudioBus::Sfx && m_envReverbOn && m_envReverb) { chain.push_back(m_envReverb.get()); }
        const ma_uint32 ch = ma_engine_get_channels(&m_engine);
        for (IAudioEffect* effect : chain) {
            auto node = std::make_unique<EffectNode>();
            node->effect = effect, node->channels = ch;
            ma_node_config cfg = ma_node_config_init();
            cfg.vtable = &g_effectVtable, cfg.pInputChannels = &ch, cfg.pOutputChannels = &ch;
            if (ma_node_init(ma_engine_get_node_graph(&m_engine), &cfg, nullptr, &node->base) != MA_SUCCESS) { continue; }
            nodes.push_back(std::move(node));
        }
        // group -> e1 -> e2 -> ... -> destination (attach the tail first so audio never reaches a dangling node)
        ma_node* next = destination;
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            ma_node_attach_output_bus(&(*it)->base, 0, next, 0);
            next = &(*it)->base;
        }
        ma_node_attach_output_bus(group, 0, next, 0);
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
        ma_data_source* source = nullptr;
        if (t.open) { // the media service's stream
            auto stream = t.open();
            if (!stream || stream->Channels() < 1 || stream->SampleRate() < 1) { m_music.reset(); return; }
            m_music->codec = std::make_unique<CodecSource>();
            m_music->codec->stream = std::move(stream);
            ma_data_source_config cfg = ma_data_source_config_init();
            cfg.vtable = &kCodecVTable;
            if (ma_data_source_init(&cfg, &m_music->codec->base) != MA_SUCCESS) { m_music.reset(); return; }
            source = &m_music->codec->base;
        } else {
            if (ma_decoder_init_memory(t.file.data(), t.file.size(), nullptr, &m_music->decoder) != MA_SUCCESS) { m_music.reset(); return; }
            m_music->hasDecoder = true;
            source = &m_music->decoder;
        }
        if (ma_sound_init_from_data_source(&m_engine, source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_STREAM,
                                           Group(AudioBus::Music), &m_music->sound) != MA_SUCCESS) {
            ReleaseMusicSource();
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
        bool hasDecoder = false;
        std::unique_ptr<CodecSource> codec; ///< or: an IAudioStream (CreateMusicStream)
        ma_sound sound{};
        bool stopping = false;
    };
    void ReleaseMusicSource() {
        if (m_music->hasDecoder) { ma_decoder_uninit(&m_music->decoder), m_music->hasDecoder = false; }
        if (m_music->codec) { ma_data_source_uninit(&m_music->codec->base), m_music->codec.reset(); }
    }

    ma_sound_group* Group(AudioBus bus) { return &m_groups[static_cast<std::size_t>(bus)]; }
    Voice& AcquireVoice() {
        for (auto& v : m_voices) { if (!v.active) { return v; } }
        if (m_voices.size() >= kMaxVoices) {
            // Pool full: steal the oldest voice instead of growing without bound.
            Voice* oldest = &m_voices.front();
            for (auto& v : m_voices) { if (v.id < oldest->id) { oldest = &v; } }
            Release(*oldest);
            return *oldest;
        }
        return m_voices.emplace_back(); // std::list: stable addresses (miniaudio keeps pointers)
    }
    static constexpr std::size_t kMaxVoices = 64;
    Voice* Find(VoiceHandle h) {
        for (auto& v : m_voices) { if (v.active && v.id == h.value) { return &v; } }
        return nullptr;
    }
    void Release(Voice& v) {
        ma_sound_uninit(&v.sound);           // stops reading on the audio thread first...
        if (v.stream) {
            ma_data_source_uninit(&v.stream->base);
            v.stream.reset();
        } else {
            ma_audio_buffer_ref_uninit(&v.ref);
        }
        v.samples.reset();                   // ...then the samples may go
        if (v.nodes) {
            if (v.nodes->hasBinaural) { ma_node_uninit(&v.nodes->binaural.base, nullptr); }
            if (v.nodes->hasLowPass) { ma_lpf_node_uninit(&v.nodes->lowPass, nullptr); }
            if (v.nodes->hasReflections) { ma_node_uninit(&v.nodes->reflections.base, nullptr); }
            v.nodes.reset();
        }
        v.active = false;
    }
    VoiceNodes& Nodes(Voice& v) {
        if (!v.nodes) { v.nodes = std::make_unique<VoiceNodes>(); }
        return *v.nodes;
    }
    /// sound -> [binaural] -> [low-pass] -> [reflections] -> bus, for the nodes that are on.
    void Rewire(Voice& v) {
        VoiceNodes& n = *v.nodes;
        ma_node* next = v.destination;
        if (n.hasReflections) { ma_node_attach_output_bus(&n.reflections.base, 0, next, 0), next = &n.reflections.base; }
        if (n.hasLowPass) { ma_node_attach_output_bus(&n.lowPass, 0, next, 0), next = &n.lowPass; }
        if (n.hasBinaural && n.binauralOn) { ma_node_attach_output_bus(&n.binaural.base, 0, next, 0), next = &n.binaural.base; }
        else if (n.hasBinaural) { ma_node_detach_output_bus(&n.binaural.base, 0); }
        ma_node_attach_output_bus(&v.sound, 0, next, 0);
    }
    void StopMusicNow() {
        if (!m_music) { return; }
        ma_sound_uninit(&m_music->sound);
        ReleaseMusicSource();
        m_music.reset();
    }

    ma_engine m_engine{};
    std::shared_ptr<const dsp::HrirSet> m_hrtf;
    std::array<ma_sound_group, static_cast<std::size_t>(AudioBus::Count)> m_groups{};
    std::list<Voice> m_voices;
    std::array<std::vector<std::unique_ptr<EffectNode>>, static_cast<std::size_t>(AudioBus::Count)> m_busEffects;
    std::array<std::vector<std::shared_ptr<IAudioEffect>>, static_cast<std::size_t>(AudioBus::Count)> m_busEffectRefs;
    std::shared_ptr<ReverbEffect> m_envReverb;
    bool m_envReverbOn = false;
    std::unique_ptr<MusicState> m_music;
    std::uint32_t m_nextVoiceId = 0;
    float m_masterVolume = 1.0f;
    bool m_initialised = false;
    bool m_offline = false;
    bool m_nullBackend = false; ///< tests: miniaudio's null backend (a timer, no hardware)

#if defined(__wasm__)
    void CloseOutputDevice() {}
    void CloseContext() {}
#else
    // Native output: our own playback device pulling from an engine without one, so the output can be switched.
    bool InitNativeOutput() {
        const ma_backend nullBackend = ma_backend_null;
        if (ma_context_init(m_nullBackend ? &nullBackend : nullptr, m_nullBackend ? 1 : 0, nullptr, &m_context) != MA_SUCCESS) { return false; }
        m_haveContext = true;
        if (!OpenOutputDevice(nullptr, 0)) { return CloseContext(), false; } // 0 = the device's native rate
        ma_engine_config cfg = ma_engine_config_init();
        cfg.noDevice = MA_TRUE, cfg.channels = 2, cfg.sampleRate = m_device.sampleRate;
        if (ma_engine_init(&cfg, &m_engine) != MA_SUCCESS) { return CloseOutputDevice(), CloseContext(), false; }
        return true;
    }
    bool OpenOutputDevice(const ma_device_id* id, ma_uint32 sampleRate) {
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32, cfg.playback.channels = 2, cfg.sampleRate = sampleRate, cfg.playback.pDeviceID = id;
        // Latency: sound reaches the speaker ~(period x periods) after it is mixed. miniaudio's default (conservative,
        // 10 ms x 3) is replaced by 5 ms x 3; the OS may round up (WASAPI shared mode: ~10 ms period). The real value
        // is logged at start (OutputLatencySeconds). Gunshot-to-ear budget: see TODO "Latency".
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.periodSizeInMilliseconds = 5, cfg.periods = 3;
        cfg.dataCallback = [](ma_device* device, void* output, const void*, ma_uint32 frames) {
            ma_engine_read_pcm_frames(static_cast<ma_engine*>(device->pUserData), output, frames, nullptr);
        };
        cfg.pUserData = &m_engine;
        if (ma_device_init(&m_context, &cfg, &m_device) != MA_SUCCESS) { return false; }
        m_haveDevice = true;
        return true;
    }
    void CloseOutputDevice() {
        if (m_haveDevice) { ma_device_uninit(&m_device), m_haveDevice = false; }
    }
    void CloseContext() {
        if (m_haveContext) { ma_context_uninit(&m_context), m_haveContext = false; }
    }
    ma_context m_context{};
    ma_device m_device{};
    std::vector<ma_device_info> m_outputInfos;
    std::string m_outputName;
    bool m_haveContext = false, m_haveDevice = false;
#endif
};

} // namespace

std::unique_ptr<IAudioDevice> CreateDefaultAudioDevice() { return std::make_unique<MiniaudioDevice>(); }
std::unique_ptr<IAudioDevice> CreateOfflineAudioDevice() { return std::make_unique<MiniaudioDevice>(true); }
std::unique_ptr<IAudioDevice> CreateTestAudioDevice() { return std::make_unique<MiniaudioDevice>(false, true); }

} // namespace macro

#if defined(__wasm__)
/// Debug/tooling: set a bus volume from the page (0 = Master, 1 = Sfx, 2 = Music, 3 = Ui).
extern "C" __attribute__((export_name("macro_web_set_bus_volume"))) void macro_web_set_bus_volume(int bus, float volume) {
    if (macro::g_webDevice && bus >= 0 && bus < static_cast<int>(macro::AudioBus::Count)) {
        macro::g_webDevice->SetBusVolume(static_cast<macro::AudioBus>(bus), volume);
    }
}

/// Called by the Web Audio callback: mixes `frames` stereo frames and returns the interleaved buffer.
extern "C" __attribute__((export_name("macro_web_audio_render"))) float* macro_web_audio_render(int frames) {
    frames = frames < 0 ? 0 : (frames > 4096 ? 4096 : frames);
    if (macro::g_webEngine) {
        ma_engine_read_pcm_frames(macro::g_webEngine, macro::g_webAudioBuffer, static_cast<ma_uint64>(frames), nullptr);
    } else {
        std::memset(macro::g_webAudioBuffer, 0, sizeof(float) * 2 * static_cast<std::size_t>(frames));
    }
    return macro::g_webAudioBuffer;
}
#endif
