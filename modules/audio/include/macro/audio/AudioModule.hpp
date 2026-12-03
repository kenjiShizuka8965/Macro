#pragma once
#include <memory>
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/Module.hpp"

namespace macro {

/// Owns the audio device, registers SoundClip/MusicClip loaders, publishes IAudioDevice,
/// handles audio events and updates AudioEmitters every frame.
class AudioModule final : public IModule {
public:
    explicit AudioModule(std::unique_ptr<IAudioDevice> device);
    std::string_view Name() const override { return "Audio"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    void UpdateEmitters(EngineContext& ctx, World& world, const FrameTime& time);
    std::unique_ptr<IAudioDevice> m_device;
};

} // namespace macro
