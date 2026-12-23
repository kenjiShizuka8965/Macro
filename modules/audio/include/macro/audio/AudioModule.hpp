#pragma once
#include "macro/core/UiEmbeds.hpp"
#include <memory>
#include <unordered_map>

#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/AudioInput.hpp"
#include "macro/audio/AudioVoiceMixer.hpp"
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/Module.hpp"

namespace macro {

/// Owns the audio device, registers SoundClip/MusicClip loaders, publishes IAudioDevice,
/// handles audio events and updates AudioEmitters every frame.
/// Serves <audio> in UI documents (AudioEmbed.cpp) and the soundtrack of <video>: streams through the IMediaCodecs
/// service into a live voice on `m_device`.
class AudioEmbedFactory final : public IEmbedFactory {
public:
    std::unique_ptr<IEmbed> Create(const EmbedRequest& request) override;
    IAudioDevice* m_device = nullptr;
    VirtualFileSystem* m_files = nullptr;
    ServiceRegistry* m_services = nullptr;
};

class AudioModule final : public IModule {
public:
    explicit AudioModule(std::unique_ptr<IAudioDevice> device);
    std::string_view Name() const override { return "Audio"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    void UpdateEmitters(EngineContext& ctx, World& world, const FrameTime& time);
    std::unique_ptr<IAudioDevice> m_device;
    std::unique_ptr<AudioDeviceVoiceMixer> m_mixer;
    bool m_nullDevice = false;
    std::unique_ptr<IControllerHaptics> m_haptics; ///< HD haptics over controllers' audio devices (IControllerHaptics service)
    std::unique_ptr<SelectedAudioInput> m_input; ///< microphones (IAudioInput service; opened only when the game asks)
    /// IAudioStreams: ids -> registered live streams.
    class Streams final : public IAudioStreams {
    public:
        std::uint32_t Create(std::shared_ptr<AudioRingBuffer> ring, int channels, int sampleRate) override {
            m_streams[++m_next] = {std::move(ring), channels, sampleRate};
            return m_next;
        }
        void Destroy(std::uint32_t id) override { m_streams.erase(id); }
        const Stream* Find(std::uint32_t id) const override {
            const auto it = m_streams.find(id);
            return it == m_streams.end() ? nullptr : &it->second;
        }

    private:
        std::unordered_map<std::uint32_t, Stream> m_streams;
        std::uint32_t m_next = 0;
    };
    Streams m_streams;
    AudioEmbedFactory m_embedFactory;
    std::vector<std::uint32_t> m_emitterVoices; ///< emitter voices last frame (to stop those whose entity vanished)
    std::vector<std::uint32_t> m_heldVoices;    ///< scratch: the voices emitters hold this frame (sorted)
    float m_deviceScan = 0;                      ///< seconds until the next microphone list refresh
    void RefreshMicrophones(EngineContext& ctx);
    static void SelectOutputChoice(IAudioDevice& device, std::string_view choice);
};

} // namespace macro
