#pragma once
// The audio module's side of core/AudioMix.hpp: keeps the latest VoiceMix per voice (written by the spatial audio
// module); the audio module applies it to its emitters' voices each frame (gain x volume, pan, pitch x pitch,
// low-pass).
#include <unordered_map>

#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/AudioMix.hpp"

namespace macro {

class AudioDeviceVoiceMixer final : public IVoiceMixer {
public:
    explicit AudioDeviceVoiceMixer(IAudioDevice& device) : m_device(&device) {}
    void SetVoiceMix(std::uint32_t voice, const VoiceMix& mix) override { m_mixes[voice] = mix; }
    bool IsVoiceActive(std::uint32_t voice) const override { return m_device->IsPlaying(VoiceHandle{voice}); }
    float SampleRate() const override { return 48000.0f; }
    /// The mix for a voice (unity when none was set); Forget when the voice ends.
    VoiceMix Mix(std::uint32_t voice) const {
        const auto it = m_mixes.find(voice);
        return it == m_mixes.end() ? VoiceMix{} : it->second;
    }
    void Forget(std::uint32_t voice) { m_mixes.erase(voice); }

private:
    IAudioDevice* m_device;
    std::unordered_map<std::uint32_t, VoiceMix> m_mixes;
};

} // namespace macro
