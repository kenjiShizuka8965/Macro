#include "miniaudio/ControllerHaptics.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/Localisation.hpp"
#include "macro/core/Subtitles.hpp"
#include <algorithm>
#include <cmath>
#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/NullAudioDevice.hpp"
#include "macro/core/Components.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/core/Services.hpp"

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
    SoundClipLoader(IAudioDevice& device, ServiceRegistry* services) : m_device(device), m_services(services) {}
    TypeId AssetType() const override { return TypeIdOf<SoundClip>(); }
    std::string_view DebugName() const override { return "SoundClipLoader"; }
    std::vector<std::string> Extensions() const override {
        const IMediaCodecs* codecs = m_services ? m_services->Get<IMediaCodecs>() : nullptr;
        std::vector<std::string> formats = codecs ? codecs->AudioFormats() : std::vector<std::string>{};
        return formats.empty() ? std::vector<std::string>{"wav", "mp3", "flac"} : formats;
    }
    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri& uri) override {
        // Decoded by the media service (the system's codecs first) when there is one, else by the device itself.
        std::unique_ptr<ISoundEffect> fx;
        if (const IMediaCodecs* codecs = m_services ? m_services->Get<IMediaCodecs>() : nullptr) {
            if (auto pcm = codecs->DecodeAudio(bytes)) { fx = m_device.CreateSoundEffectFromPcm(pcm->samples, pcm->channels, pcm->sampleRate); }
        }
        if (!fx) { fx = m_device.CreateSoundEffect(bytes); }
        if (!fx) { return nullptr; }
        std::string name = uri.Path().substr(uri.Path().find_last_of('/') + 1); // npos + 1 = 0
        name = name.substr(0, name.find('.'));
        return std::make_shared<SoundClip>(SoundClip{std::shared_ptr<ISoundEffect>(std::move(fx)), false, "sound-" + name});
    }
    std::shared_ptr<void> CreateFallback(const Uri&) override {
        const auto pcm = ErrorBeep();
        return std::make_shared<SoundClip>(SoundClip{std::shared_ptr<ISoundEffect>(m_device.CreateSoundEffectFromPcm(pcm, 1, kFallbackRate)), true});
    }

private:
    IAudioDevice& m_device;
    ServiceRegistry* m_services = nullptr;
};

class MusicClipLoader final : public IAssetLoader {
public:
    MusicClipLoader(IAudioDevice& device, ServiceRegistry* services) : m_device(device), m_services(services) {}
    TypeId AssetType() const override { return TypeIdOf<MusicClip>(); }
    std::string_view DebugName() const override { return "MusicClipLoader"; }
    std::vector<std::string> Extensions() const override { return {}; } // music is always requested explicitly by type
    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
        // Streamed through the media service when there is one (the system's codecs: AAC, Vorbis, ...), else the device's.
        std::unique_ptr<IMusicTrack> track;
        if (const IMediaCodecs* codecs = m_services ? m_services->Get<IMediaCodecs>() : nullptr) {
            auto file = std::make_shared<const ByteBuffer>(bytes);
            if (auto probe = codecs->OpenAudio(file)) {
                const float seconds = probe->SampleRate() > 0 ? float(double(probe->Frames()) / probe->SampleRate()) : 0.0f;
                track = m_device.CreateMusicStream([codecs, file] { return codecs->OpenAudio(file); }, seconds);
            }
        }
        if (!track) { track = m_device.CreateMusicTrack(bytes); }
        if (!track) { return nullptr; }
        return std::make_shared<MusicClip>(MusicClip{std::shared_ptr<IMusicTrack>(std::move(track)), false});
    }
    std::shared_ptr<void> CreateFallback(const Uri&) override {
        return std::make_shared<MusicClip>(MusicClip{nullptr, true}); // silence
    }

private:
    IAudioDevice& m_device;
    ServiceRegistry* m_services = nullptr;
};

struct ListenerPose { Vec2 position{}; bool valid = false; };

void Spatialise(const ListenerPose& listener, Vec2 source, float range, float& volume, float& pan) {
    if (!listener.valid) { pan = 0.0f; return; }
    const Vec2 d = source - listener.position;
    const float dist = d.Length();
    volume *= dsp::DistanceGain(dsp::DistanceModel::Linear, dist, 0.0f, std::max(range, 0.01f), 1.0f);
    pan = dsp::PanFromOffset(d.x, range * 0.5f);
}

} // namespace

AudioModule::AudioModule(std::unique_ptr<IAudioDevice> device) : m_device(std::move(device)) {}

bool AudioModule::Initialize(EngineContext& ctx) {
    if (!m_device || !m_device->Initialize()) {
        // No sound hardware / server is not a reason to refuse to run: continue silently.
        ctx.log->Warn("Audio", "Audio device failed to initialise - continuing without sound");
        if (m_device) { m_device->Shutdown(); }
        m_device = std::make_unique<NullAudioDevice>();
        m_device->Initialize();
        m_nullDevice = true;
    }
    ctx.services->Provide<IAudioDevice>(m_device.get(), ctx.owner);
    m_mixer = std::make_unique<AudioDeviceVoiceMixer>(*m_device);
    ctx.services->Provide<IVoiceMixer>(m_mixer.get(), ctx.owner);
    ctx.services->Provide<IAudioStreams>(&m_streams, ctx.owner);
    if (ctx.embeds) { // <audio> in UI documents (and <video>'s soundtrack)
        m_embedFactory.m_device = m_device.get(), m_embedFactory.m_files = ctx.files, m_embedFactory.m_services = ctx.services;
        ctx.embeds->Register("audio", &m_embedFactory, ctx.owner);
    }
    m_input = std::make_unique<SelectedAudioInput>(CreateDefaultAudioInput());
    ctx.services->Provide<IAudioInput>(m_input.get(), ctx.owner);
    if (!m_nullDevice) { // (a run without sound hardware has no controller audio either)
        m_haptics = CreateControllerHaptics();
        if (m_haptics) { ctx.services->Provide<IControllerHaptics>(m_haptics.get(), ctx.owner); }
        if (m_haptics && !m_haptics->Devices().empty()) { ctx.log->Info("Audio", "HD haptics: {}", m_haptics->Devices().front()); }
    }
    if (ctx.settings) { // the microphone setting: System default + the devices present (refreshed while running)
        ctx.settings->Define({.key = "audio.microphone", .label = "Microphone", .category = "Audio",
                              .help = "Input device for voice. Devices plugged in while playing appear here.", .kind = SettingKind::Choice,
                              .defaultValue = 0, .choices = {SelectedAudioInput::kDefaultName}});
        ctx.settings->Define({.key = "audio.output", .label = "Output device", .category = "Audio",
                              .help = "Speakers or headphones. System default follows the OS. Devices plugged in while playing appear here.",
                              .kind = SettingKind::Choice, .defaultValue = 0, .choices = {SelectedAudioInput::kDefaultName}});
        RefreshMicrophones(ctx);
        SelectedAudioInput* input = m_input.get();
        IAudioDevice* output = m_device.get();
        Settings* settings = ctx.settings;
        ctx.events->Subscribe<SettingChangedEvent>([input, output, settings](const SettingChangedEvent& e) {
            if (e.key == "audio.microphone") { input->Select(settings->GetChoice("audio.microphone")); }
            if (e.key == "audio.output") { SelectOutputChoice(*output, settings->GetChoice("audio.output")); }
        }, ctx.owner);
    }
    if (const float latency = m_device->OutputLatencySeconds(); latency > 0) { ctx.log->Info("Audio", "Output buffering {:.1f} ms", latency * 1000.0f); }
    // Measured HRTF for binaural voices: game://audio/hrtf.hrir (tools/audio/sofa2hrir.py makes one from a SOFA
    // file, at the device's rate). Without it binaural voices use the spherical head model.
    if (ctx.files) {
        if (auto bytes = ctx.files->ReadBytes(Uri("game://audio/hrtf.hrir"))) {
            auto set = std::make_shared<dsp::HrirSet>();
            std::string error;
            if (!set->Parse(*bytes, &error)) {
                ctx.log->Warn("Audio", "game://audio/hrtf.hrir: {}", error);
            } else if (!m_device->SetHrtf(set)) {
                ctx.log->Warn("Audio", "game://audio/hrtf.hrir is {} Hz, the device runs at another rate: convert with --rate", set->sampleRate);
            } else {
                ctx.log->Info("Audio", "HRTF: {} directions, {} taps", set->Count(), set->length);
            }
        }
    }
    ctx.assets->RegisterLoader(std::make_unique<SoundClipLoader>(*m_device, ctx.services));
    ctx.assets->RegisterLoader(std::make_unique<MusicClipLoader>(*m_device, ctx.services));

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

    ctx.events->Subscribe<PlaySoundEvent>([assets, device, listenerPose, subtitles = ctx.subtitles, loc = ctx.localisation](const PlaySoundEvent& e) {
        const SoundClip* clip = assets->Get(e.clip);
        if (!clip || !clip->effect) { return; }
        // Accessibility: a caption when the game's locale has one for this sound (and the player wants them).
        if (subtitles && loc && subtitles->mode == Subtitles::Mode::DialogueAndSounds && !clip->captionId.empty() && loc->Has(clip->captionId)) {
            subtitles->Caption(loc->Format(clip->captionId));
        }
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
    ctx.events->Subscribe<PauseMusicEvent>([device](const PauseMusicEvent&) { device->PauseMusic(); }, ctx.owner);
    ctx.events->Subscribe<ResumeMusicEvent>([device](const ResumeMusicEvent&) { device->ResumeMusic(); }, ctx.owner);
    ctx.events->Subscribe<SetBusVolumeEvent>([device](const SetBusVolumeEvent& e) { device->SetBusVolume(e.bus, e.volume); }, ctx.owner);
    // Built-in settings: one volume per bus (0-100 %), applied now and whenever a menu changes them.
    if (ctx.settings) {
        struct BusSetting {
            const char* key;
            const char* label;
            AudioBus bus;
        };
        static constexpr BusSetting kBuses[] = {{"audio.master", "Master volume", AudioBus::Master},
                                                {"audio.music", "Music volume", AudioBus::Music},
                                                {"audio.sfx", "Effects volume", AudioBus::Sfx},
                                                {"audio.ui", "Interface volume", AudioBus::Ui}};
        for (const BusSetting& b : kBuses) {
            ctx.settings->Define({.key = b.key, .label = b.label, .category = "Audio", .kind = SettingKind::Number,
                                  .defaultValue = 100, .min = 0, .max = 100, .step = 5, .unit = "%"});
            device->SetBusVolume(b.bus, static_cast<float>(ctx.settings->Get(b.key) / 100.0));
        }
        ctx.events->Subscribe<SettingChangedEvent>([device](const SettingChangedEvent& e) {
            for (const BusSetting& b : kBuses) {
                if (e.key == b.key) { device->SetBusVolume(b.bus, static_cast<float>(e.value / 100.0)); }
            }
        }, ctx.owner);
    }

    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Audio.Update", Phase::Update, [this, moduleCtx](World& w, const FrameTime& t) mutable {
        UpdateEmitters(moduleCtx, w, t);
    }, ctx.owner, 50000);
    return true;
}

/// "System default" -> "" (the device's own default routing); a name the device no longer has falls back to it.
void AudioModule::SelectOutputChoice(IAudioDevice& device, std::string_view choice) {
    if (!device.SelectOutput(choice == SelectedAudioInput::kDefaultName ? std::string_view() : choice)) { device.SelectOutput({}); }
}

/// Microphones and outputs: the choice lists follow what is plugged in (a missing saved device keeps its name
/// selected but plays / records through the default until it comes back).
void AudioModule::RefreshMicrophones(EngineContext& ctx) {
    if (!ctx.settings || !m_input) { return; }
    ctx.settings->SetChoices("audio.microphone", m_input->ChoiceNames()); // publishes a change when the choice moved
    m_input->Select(ctx.settings->GetChoice("audio.microphone"));
    std::vector<std::string> outputs = {std::string(SelectedAudioInput::kDefaultName)};
    for (std::string& name : m_device->OutputDevices()) {
        if (std::find(outputs.begin(), outputs.end(), name) == outputs.end()) { outputs.push_back(std::move(name)); }
    }
    ctx.settings->SetChoices("audio.output", outputs);
    SelectOutputChoice(*m_device, ctx.settings->GetChoice("audio.output"));
}

void AudioModule::UpdateEmitters(EngineContext& ctx, World& world, const FrameTime& time) {
    // Hot plug: look for new / removed microphones every few seconds (device enumeration is too slow per frame).
    if ((m_deviceScan -= time.unscaledDeltaTime) <= 0) { m_deviceScan = 3.0f, RefreshMicrophones(ctx); }
    ListenerPose listener;
    world.Each<AudioListener, WorldTransform>([&](Entity, AudioListener& l, WorldTransform& wt) {
        if (l.active) { listener = {wt.value.position, true}; }
    });
    // With the spatial audio module, emitters that have a SpatialEmitter take its mix; the rest pan in 2D here.
    const bool spatial = ctx.services->Has<ISpatialAudio>();
    if (spatial) {
        if (const AudioEnvironment* env = world.GetResource<AudioEnvironment>()) { m_device->SetEnvironmentReverb(env->reverb, env->amount); }
    }
    // Voices whose emitter entity was destroyed while playing must stop too (else loops and streams play forever).
    // (reused sorted vectors, no per-frame allocation: the voices emitters hold now vs last frame's)
    m_heldVoices.clear();
    world.Each<AudioEmitter>([&](Entity, AudioEmitter& em) { if (em.voice.IsValid()) { m_heldVoices.push_back(em.voice.value); } });
    std::sort(m_heldVoices.begin(), m_heldVoices.end());
    for (std::uint32_t v : m_emitterVoices) {
        if (!std::binary_search(m_heldVoices.begin(), m_heldVoices.end(), v)) { m_device->Stop(VoiceHandle{v}), m_mixer->Forget(v); }
    }
    m_emitterVoices.clear();
    world.Each<AudioEmitter>([&](Entity e, AudioEmitter& em) {
        const WorldTransform* wt = world.Get<WorldTransform>(e);
        float volume = em.volume, pan = 0.0f, pitch = em.pitch, lowPass = 22050.0f;
        const bool spatialised = spatial && world.Get<SpatialEmitter>(e);
        if (spatialised) {
            const VoiceMix mix = m_mixer->Mix(em.voice.value);
            volume *= mix.gain, pan = mix.pan, pitch *= mix.pitch, lowPass = mix.lowPassHz;
            if (AudioVoiceLink* link = world.Get<AudioVoiceLink>(e)) { link->voice = em.voice.value; }
            else { world.Add<AudioVoiceLink>(e, {em.voice.value}); }
        } else if (wt) {
            Spatialise(listener, wt->value.position, em.range, volume, pan);
        }
        if (em.playing && !em.voice.IsValid()) {
            if (em.stream) {
                if (const IAudioStreams::Stream* s = m_streams.Find(em.stream)) {
                    em.voice = m_device->PlayStream(s->ring, s->channels, s->sampleRate, PlayParams{volume, pan, pitch, false, AudioBus::Sfx});
                }
            } else if (const SoundClip* clip = ctx.assets->Get(em.clip); clip && clip->effect) {
                em.voice = m_device->Play(*clip->effect, PlayParams{volume, pan, pitch, em.loop, AudioBus::Sfx});
            }
        } else if (em.voice.IsValid()) {
            if (!em.playing) {
                m_device->Stop(em.voice);
                m_mixer->Forget(em.voice.value);
                em.voice = {};
            } else if (!m_device->IsPlaying(em.voice) && !em.loop) {
                m_mixer->Forget(em.voice.value);
                em.voice = {};
                em.playing = false;
            } else {
                m_device->SetVoiceParams(em.voice, volume, pan, pitch);
                if (spatialised) {
                    m_device->SetVoiceLowPass(em.voice, lowPass);
                    const VoiceMix mix = m_mixer->Mix(em.voice.value);
                    m_device->SetVoiceBinaural(em.voice, mix.binaural, mix.azimuth, mix.elevation);
                    m_device->SetVoiceReflections(em.voice, std::span<const ReflectionTap>(mix.reflections.data(), std::min<std::size_t>(mix.reflectionCount, mix.reflections.size())));
                }
            }
        }
        if (em.voice.IsValid()) { m_emitterVoices.push_back(em.voice.value); } // (next frame's check)
    });
    m_device->Update(time.deltaTime);
}

void AudioModule::Shutdown(EngineContext& ctx) {
    ctx.assets->UnregisterLoader(TypeIdOf<SoundClip>());
    ctx.assets->UnregisterLoader(TypeIdOf<MusicClip>()); // (holds the device that shuts down below)
    ctx.services->Revoke<IAudioDevice>();
    ctx.services->Revoke<IVoiceMixer>();
    ctx.services->Revoke<IAudioStreams>();
    ctx.services->Revoke<IAudioInput>();
    if (m_input) { m_input->Close(), m_input.reset(); }
    ctx.services->Revoke<IControllerHaptics>();
    m_haptics.reset();
    ctx.services->Revoke<IAudioDevice>();
    if (m_device) { m_device->Shutdown(); }
}

} // namespace macro
