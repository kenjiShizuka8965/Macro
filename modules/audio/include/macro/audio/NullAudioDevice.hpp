#pragma once
#include "macro/audio/IAudioDevice.hpp"

namespace macro {

/// Silent device: every call succeeds and does nothing (headless simulation, CI, servers).
class NullAudioDevice final : public IAudioDevice {
public:
    struct Silent final : ISoundEffect, IMusicTrack {
        float DurationSeconds() const override { return 0.0f; }
    };
    struct SilentSynth final : ISynthVoice {
        void SetFrequency(float) override {}
        void SetVolume(float) override {}
        void SetPan(float) override {}
        void SetNoiseMix(float) override {}
        void SetLowPass(float) override {}
        void Start() override {}
        void Stop() override {}
    };
    bool Initialize() override { return true; }
    void Shutdown() override {}
    std::unique_ptr<ISoundEffect> CreateSoundEffect(const ByteBuffer&) override { return std::make_unique<Silent>(); }
    std::unique_ptr<ISoundEffect> CreateSoundEffectFromPcm(std::span<const float>, int, int) override { return std::make_unique<Silent>(); }
    std::unique_ptr<IMusicTrack> CreateMusicTrack(ByteBuffer) override { return std::make_unique<Silent>(); }
    std::unique_ptr<ISynthVoice> CreateSynthVoice(const SynthPatch&) override { return std::make_unique<SilentSynth>(); }
    VoiceHandle Play(const ISoundEffect&, const PlayParams&) override { return VoiceHandle{++m_next}; }
    void Stop(VoiceHandle) override {}
    void SetVoiceParams(VoiceHandle, float, float, float) override {}
    bool IsPlaying(VoiceHandle) const override { return false; }
    void StopAll() override {}
    void PlayMusic(IMusicTrack&, float, bool) override {}
    void StopMusic(float) override {}
    void PauseMusic() override {}
    void ResumeMusic() override {}
    void SetBusVolume(AudioBus, float) override {}
    float GetBusVolume(AudioBus) const override { return 1.0f; }
    void Update(float) override {}

private:
    std::uint32_t m_next = 0;
};

} // namespace macro
