#include "macro/audio/AudioModule.hpp"
#include <cmath>
#include "macro/audio/AudioComponents.hpp"
#include "macro/core/Components.hpp"

namespace macro {
namespace {

constexpr int kFallbackRate = 48000;

/// Short descending "error" beep used whenever a sound file is missing or unreadable.
std::vector<float> ErrorBeep() {
    std::vector<float> pcm(kFallbackRate / 4);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        const float t = static_cast<float>(i) / kFallbackRate;
        const float env = 1.0f - static_cast<float>(i) / static_cast<float>(pcm.size());
        pcm[i] = 0.3f * env * (std::sin(kTau * (880.0f - 400.0f * t) * t) > 0 ? 1.0f : -1.0f);
    }
    return pcm;
}

class SoundClipLoader final : public IAssetLoader {
public:
    explicit SoundClipLoader(IAudioDevice& device) : m_device(device) {}
    TypeId AssetType() const override { return TypeIdOf<SoundClip>(); }
    std::string_view DebugName() const override { return "SoundClipLoader"; }
    std::vector<std::string> Extensions() const override { return {"wav", "mp3", "flac"}; }
    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
        auto fx = m_device.CreateSoundEffect(bytes);
        if (!fx) { return nullptr; }
        return std::make_shared<SoundClip>(SoundClip{std::shared_ptr<ISoundEffect>(std::move(fx)), false});
    }
    std::shared_ptr<void> CreateFallback(const Uri&) override {
        const auto pcm = ErrorBeep();
        return std::make_shared<SoundClip>(SoundClip{std::shared_ptr<ISoundEffect>(m_device.CreateSoundEffectFromPcm(pcm, 1, kFallbackRate)), true});
    }

private:
    IAudioDevice& m_device;
};

class MusicClipLoader final : public IAssetLoader {
public:
    explicit MusicClipLoader(IAudioDevice& device) : m_device(device) {}
    TypeId AssetType() const override { return TypeIdOf<MusicClip>(); }
    std::string_view DebugName() const override { return "MusicClipLoader"; }
    std::vector<std::string> Extensions() const override { return {}; } // music is always requested explicitly by type
    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
        auto track = m_device.CreateMusicTrack(bytes);
        if (!track) { return nullptr; }
        return std::make_shared<MusicClip>(MusicClip{std::shared_ptr<IMusicTrack>(std::move(track)), false});
    }
    std::shared_ptr<void> CreateFallback(const Uri&) override {
        return std::make_shared<MusicClip>(MusicClip{nullptr, true}); // silence
    }

private:
    IAudioDevice& m_device;
};

struct ListenerPose { Vec2 position{}; bool valid = false; };

void Spatialise(const ListenerPose& listener, Vec2 source, float range, float& volume, float& pan) {
    if (!listener.valid) { pan = 0.0f; return; }
    const Vec2 d = source - listener.position;
    const float dist = d.Length();
    volume *= Clamp01(1.0f - dist / std::max(range, 0.01f));
    pan = std::clamp(d.x / std::max(range * 0.5f, 0.01f), -1.0f, 1.0f);
}

} // namespace

AudioModule::AudioModule(std::unique_ptr<IAudioDevice> device) : m_device(std::move(device)) {}

bool AudioModule::Initialize(EngineContext& ctx) {
    if (!m_device || !m_device->Initialize()) {
        ctx.log->Error("Audio", "Audio device failed to initialise");
        return false;
    }
    ctx.services->Provide<IAudioDevice>(m_device.get(), ctx.owner);
    ctx.assets->RegisterLoader(std::make_unique<SoundClipLoader>(*m_device));
    ctx.assets->RegisterLoader(std::make_unique<MusicClipLoader>(*m_device));

    AssetManager* assets = ctx.assets;
    World* world = ctx.world;
    IAudioDevice* device = m_device.get();
    auto listenerPose = [world]() {
        ListenerPose pose;
        world->Each<AudioListener, WorldTransform>([&](Entity, AudioListener& l, WorldTransform& wt) {
            if (l.active) { pose = {wt.value.position, true}; }
        });
        return pose;
    };

    ctx.events->Subscribe<PlaySoundEvent>([assets, device, listenerPose](const PlaySoundEvent& e) {
        const SoundClip* clip = assets->Get(e.clip);
        if (!clip || !clip->effect) { return; }
        PlayParams p;
        p.volume = e.volume;
        p.pitch = e.pitch;
        p.bus = e.bus;
        if (e.positional) { Spatialise(listenerPose(), e.position, 60.0f, p.volume, p.pan); }
        device->Play(*clip->effect, p);
    }, ctx.owner);
    ctx.events->Subscribe<PlayMusicEvent>([assets, device](const PlayMusicEvent& e) {
        const MusicClip* music = assets->Get(e.music);
        if (music && music->track) { device->PlayMusic(*music->track, e.fadeInSeconds, e.loop); }
    }, ctx.owner);
    ctx.events->Subscribe<StopMusicEvent>([device](const StopMusicEvent& e) { device->StopMusic(e.fadeOutSeconds); }, ctx.owner);
    ctx.events->Subscribe<SetBusVolumeEvent>([device](const SetBusVolumeEvent& e) { device->SetBusVolume(e.bus, e.volume); }, ctx.owner);

    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Audio.Update", Phase::Update, [this, moduleCtx](World& w, const FrameTime& t) mutable {
        UpdateEmitters(moduleCtx, w, t);
    }, ctx.owner, 50000);
    return true;
}

void AudioModule::UpdateEmitters(EngineContext& ctx, World& world, const FrameTime& time) {
    ListenerPose listener;
    world.Each<AudioListener, WorldTransform>([&](Entity, AudioListener& l, WorldTransform& wt) {
        if (l.active) { listener = {wt.value.position, true}; }
    });
    world.Each<AudioEmitter>([&](Entity e, AudioEmitter& em) {
        const WorldTransform* wt = world.Get<WorldTransform>(e);
        float volume = em.volume, pan = 0.0f;
        if (wt) { Spatialise(listener, wt->value.position, em.range, volume, pan); }
        if (em.playing && !em.voice.IsValid()) {
            if (const SoundClip* clip = ctx.assets->Get(em.clip); clip && clip->effect) {
                em.voice = m_device->Play(*clip->effect, PlayParams{volume, pan, em.pitch, em.loop, AudioBus::Sfx});
            }
        } else if (em.voice.IsValid()) {
            if (!em.playing) {
                m_device->Stop(em.voice);
                em.voice = {};
            } else if (!m_device->IsPlaying(em.voice) && !em.loop) {
                em.voice = {};
                em.playing = false;
            } else {
                m_device->SetVoiceParams(em.voice, volume, pan, em.pitch);
            }
        }
    });
    m_device->Update(time.deltaTime);
}

void AudioModule::Shutdown(EngineContext& ctx) {
    ctx.assets->UnregisterLoader(TypeIdOf<SoundClip>());
    ctx.assets->UnregisterLoader(TypeIdOf<MusicClip>());
    ctx.services->Revoke<IAudioDevice>();
    if (m_device) { m_device->Shutdown(); }
}

} // namespace macro
