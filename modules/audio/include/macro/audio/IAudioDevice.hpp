#pragma once
// Audio module public interfaces. Two pipelines:
//  * SFX   - short clips decoded fully into memory (ISoundEffect), played polyphonically on voices with
//            per-voice volume / pan / pitch.
//  * Music - long tracks streamed & decoded on the fly (IMusicTrack), one active at a time with
//            looping, fade-in/out and pause/resume.
// plus procedural synth voices (ISynthVoice) for generated sounds such as engine noise.
// Backend: MiniaudioDevice (miniaudio); NullAudioDevice for headless runs.
#include "macro/core/audio/IControllerHaptics.hpp" // AudioFill
#include "macro/core/NonCopyable.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/AudioMix.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/audio/Hrtf.hpp"
#include "macro/core/audio/RingBuffer.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/media/IMediaCodecs.hpp" // IAudioStream
#include <functional>

namespace macro {

enum class AudioBus : std::uint8_t { Master, Sfx, Music, Ui, Count };

struct VoiceHandle {
    std::uint32_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const VoiceHandle&) const noexcept = default;
};

struct PlayParams {
    float volume = 1.0f;
    float pan = 0.0f;   ///< -1 left .. +1 right
    float pitch = 1.0f; ///< playback-rate multiplier
    bool loop = false;
    AudioBus bus = AudioBus::Sfx;
};

/// Decoded, in-memory sound effect (immutable; many voices may play it at once).
class ISoundEffect : public NonCopyable {
public:
    virtual ~ISoundEffect() = default;
    virtual float DurationSeconds() const = 0;
};

/// Streamed music track.
class IMusicTrack : public NonCopyable {
public:
    virtual ~IMusicTrack() = default;
    virtual float DurationSeconds() const = 0;
};

enum class Waveform : std::uint8_t { Sine, Square, Saw, Triangle, Noise };

/// Two-oscillator synth patch with a one-pole low-pass filter.
struct SynthPatch {
    Waveform oscA = Waveform::Saw;
    Waveform oscB = Waveform::Square;
    float oscBMix = 0.5f;       ///< 0 = only A, 1 = only B
    float oscBRatio = 0.5f;     ///< frequency of B relative to A (0.5 = sub-octave)
    float noiseMix = 0.0f;
    float frequency = 110.0f;   ///< Hz
    float volume = 0.5f;
    float lowPassHz = 2000.0f;
    AudioBus bus = AudioBus::Sfx;
};

/// A continuously running generated voice; parameters can change every frame (smoothed internally).
class ISynthVoice : public NonCopyable {
public:
    virtual ~ISynthVoice() = default;
    virtual void SetFrequency(float hz) = 0;
    virtual void SetVolume(float volume) = 0;
    virtual void SetPan(float pan) = 0;
    virtual void SetNoiseMix(float mix) = 0;
    virtual void SetLowPass(float hz) = 0;
    virtual void Start() = 0;
    virtual void Stop() = 0;
};

class IAudioDevice : public NonCopyable {
public:
    virtual ~IAudioDevice() = default;
    virtual bool Initialize() = 0;
    virtual void Shutdown() = 0;

    // --- resources
    virtual std::unique_ptr<ISoundEffect> CreateSoundEffect(const ByteBuffer& encodedFile) = 0;
    virtual std::unique_ptr<ISoundEffect> CreateSoundEffectFromPcm(std::span<const float> interleaved, int channels, int sampleRate) = 0;
    virtual std::unique_ptr<IMusicTrack> CreateMusicTrack(ByteBuffer encodedFile) = 0;
    virtual std::unique_ptr<ISynthVoice> CreateSynthVoice(const SynthPatch& patch) = 0;

    // --- SFX pipeline
    virtual VoiceHandle Play(const ISoundEffect& sound, const PlayParams& params) = 0;
    virtual void Stop(VoiceHandle voice) = 0;
    /// A live voice fed by the game (voice chat, a microphone, generated audio): it plays what is pushed into
    /// `source` (interleaved, `channels` 1-2 at `sampleRate`), silence while empty, latency kept under ~0.25 s. A normal
    /// voice otherwise: volume, pan, low-pass, binaural and the spatial module all apply. Stop() ends it.
    virtual VoiceHandle PlayStream(std::shared_ptr<AudioRingBuffer> source, int channels, int sampleRate, const PlayParams& params) {
        (void)source, (void)channels, (void)sampleRate, (void)params;
        return {};
    }
    /// A live voice the audio thread fills: `fill` is called with each block it needs (interleaved, `channels` 1-2 at
    /// `sampleRate`) - the lowest-latency way to play generated audio (synths, procedural engines). It runs on the
    /// audio thread: no locks, no allocation, no blocking. Otherwise a normal voice; Stop() ends it.
    virtual VoiceHandle PlayCallback(AudioFill fill, int channels, int sampleRate, const PlayParams& params) {
        (void)fill, (void)channels, (void)sampleRate, (void)params;
        return {};
    }
    virtual void SetVoiceParams(VoiceHandle voice, float volume, float pan, float pitch) = 0;
    /// Per-voice low-pass (occlusion, distance); >= 20 kHz = off. Backends without filters ignore it.
    virtual void SetVoiceLowPass(VoiceHandle voice, float cutoffHz) { (void)voice, (void)cutoffHz; }
    /// Binaural placement (headphones / VR) instead of the pan: azimuth/elevation in radians (0 = ahead, + = right /
    /// up). Backends without it keep panning.
    virtual void SetVoiceBinaural(VoiceHandle voice, bool enabled, float azimuth, float elevation) { (void)voice, (void)enabled, (void)azimuth, (void)elevation; }
    /// Early reflections for a voice (up to 4 delayed, panned copies up to 200 ms; empty = off). Backends without
    /// them ignore it.
    virtual void SetVoiceReflections(VoiceHandle voice, std::span<const ReflectionTap> taps) { (void)voice, (void)taps; }
    /// Measured HRIRs for binaural voices (HRTF convolution); null = the spherical head model. Applies to voices
    /// made binaural after the call. The set's sample rate must match the device's, else it is refused (false).
    virtual bool SetHrtf(std::shared_ptr<const dsp::HrirSet> set) { (void)set; return false; }
    /// Output buffering between the mix and the speaker (period x periods as the OS granted), 0 = unknown.
    virtual float OutputLatencySeconds() const { return 0.0f; }
    /// Effects run in order on a bus's mix (Master: everything, after the other buses' own chains). Empty = none.
    /// The device keeps them alive.
    virtual void SetBusEffects(AudioBus bus, std::vector<std::shared_ptr<IAudioEffect>> chain) { (void)bus, (void)chain; }
    /// The room the listener is in (reverb zones): a reverb at the end of the Sfx bus, `amount` 0 = off .. 1 = the
    /// params' wet level. Separate from the game's own bus effects.
    virtual void SetEnvironmentReverb(const dsp::Reverb::Params& params, float amount) { (void)params, (void)amount; }
    /// Output (playback) devices by name, for a settings list. Default: none (only the system default).
    virtual std::vector<std::string> OutputDevices() { return {}; }
    /// Moves playback to the named output at once; "" = the system default (which follows the OS default device).
    /// False when the name is not present (playback then stays on / falls back to the default).
    virtual bool SelectOutput(std::string_view name) { return name.empty(); }
    virtual bool IsPlaying(VoiceHandle voice) const = 0;
    virtual void StopAll() = 0;

    // --- Music pipeline
    virtual void PlayMusic(IMusicTrack& track, float fadeInSeconds, bool loop) = 0;
    virtual void StopMusic(float fadeOutSeconds) = 0;
    virtual void PauseMusic() = 0;
    virtual void ResumeMusic() = 0;

    // --- mixing
    virtual void SetBusVolume(AudioBus bus, float volume) = 0;
    virtual float GetBusVolume(AudioBus bus) const = 0;
    /// Advances fades and recycles finished voices. Called once per frame by the AudioModule.
    virtual void Update(float deltaTime) = 0;
    /// Offline devices (no hardware: tests, rendering a mix to a file) produce the mix here: interleaved stereo at
    /// the device's rate. False on devices that play to hardware.
    virtual bool RenderOffline(std::span<float> stereo) { (void)stereo; return false; }
    /// Music decoded by `open` each time it plays (the media service's streams: IMediaCodecs::OpenAudio). Null on
    /// devices without it (then CreateMusicTrack decodes the file itself).
    virtual std::unique_ptr<IMusicTrack> CreateMusicStream(std::function<std::unique_ptr<IAudioStream>()> open, float durationSeconds) {
        (void)open, (void)durationSeconds;
        return nullptr;
    }
};

std::unique_ptr<IAudioDevice> CreateDefaultAudioDevice();
/// The same mixer with no output device, 48 kHz stereo: pull the mix with RenderOffline.
std::unique_ptr<IAudioDevice> CreateOfflineAudioDevice();
/// Tests: a real-time device on miniaudio's null backend (no hardware; output switching works on its one device).
std::unique_ptr<IAudioDevice> CreateTestAudioDevice();

} // namespace macro
