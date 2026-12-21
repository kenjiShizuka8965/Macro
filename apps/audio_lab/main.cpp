// audio_lab: listen to the spatial audio and DSP. A humming source circles you (top-down map in the window); keys
// switch features on and off so each can be heard on its own. Headphones recommended (binaural).
//   1  orbit on/off            B  binaural (headphones) / stereo pan      W  wall behind you (occlusion)
//   R  reverb zone (a hall)    M  music on/off (ducks under effects)       Space  a loud blip (effects bus)
//   G  geometry room: a 16 x 5 x 16 m concrete hall as triangles; the reverb is estimated by ray tracing (no zone)
//   F  fly-by at 40 m/s (Doppler)   Up/Down  orbit radius                  C  master compressor (limiter)
//   V  microphone on/off (level meter; the OS / browser asks for permission the first time)
//   T  talk: your microphone plays from a second source on the far side of the orbit (spatial voice chat test;
//      headphones, or you hear the loop). Needs V on.
//   D  next microphone (the "audio.microphone" setting: System default + devices; plug one in, it appears in ~3 s)
//   O  next output device (the "audio.output" setting, same rules; the mix moves at once)
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "macro/core/Utf8Path.hpp"
#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/core/Assets.hpp"
#include "macro/core/Components.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/audio/Effects.hpp"
#include "macro/core/audio/IAudioInput.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/PauseMenu.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/spatial_audio/SpatialAudioModule.hpp"
#include "macro/core/audio/Acoustics.hpp"

using namespace macro;

namespace {

constexpr int kRate = 48000;

/// 16-bit mono WAV in memory (the lab makes its own sounds, so it needs no asset files).
std::vector<std::byte> Wav(const std::vector<float>& samples) {
    std::vector<std::byte> out(44 + samples.size() * 2);
    auto put = [&](std::size_t at, const void* p, std::size_t n) { std::memcpy(out.data() + at, p, n); };
    const std::uint32_t dataBytes = std::uint32_t(samples.size() * 2), riff = 36 + dataBytes, fmtSize = 16, rate = kRate, byteRate = kRate * 2;
    const std::uint16_t pcm = 1, channels = 1, align = 2, bits = 16;
    put(0, "RIFF", 4), put(4, &riff, 4), put(8, "WAVEfmt ", 8), put(16, &fmtSize, 4), put(20, &pcm, 2), put(22, &channels, 2), put(24, &rate, 4);
    put(28, &byteRate, 4), put(32, &align, 2), put(34, &bits, 2), put(36, "data", 4), put(40, &dataBytes, 4);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto s = std::int16_t(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f);
        put(44 + i * 2, &s, 2);
    }
    return out;
}

/// A rich hum (saw + sub + filtered noise: enough high frequencies for left/right/behind and muffling to be heard),
/// a short blip, and a 4-chord pad for the music bus. All loop seamlessly (whole periods).
std::vector<float> MakeHum() {
    std::vector<float> s(kRate * 2);
    std::uint32_t seed = 7;
    float noise = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const float t = float(i) / kRate;
        const float saw = 2.0f * std::fmod(t * 110.0f, 1.0f) - 1.0f;
        seed = seed * 1664525u + 1013904223u;
        noise += 0.2f * ((float(seed >> 8) / 8388608.0f - 1.0f) - noise);
        s[i] = 0.35f * saw + 0.25f * std::sin(2 * dsp::kPi * 55.0f * t) + 0.25f * noise;
    }
    return s;
}
std::vector<float> MakeBlip() {
    std::vector<float> s(kRate / 4);
    for (std::size_t i = 0; i < s.size(); ++i) {
        const float t = float(i) / kRate;
        s[i] = 0.9f * std::sin(2 * dsp::kPi * 880.0f * t) * std::exp(-t * 12.0f);
    }
    return s;
}
std::vector<float> MakePad() {
    const float chords[4][3] = {{220.0f, 277.18f, 329.63f}, {196.0f, 246.94f, 293.66f}, {174.61f, 220.0f, 261.63f}, {196.0f, 246.94f, 311.13f}};
    std::vector<float> s(kRate * 8);
    for (std::size_t i = 0; i < s.size(); ++i) {
        const float t = float(i) / kRate;
        const auto& c = chords[std::min<std::size_t>(i / (kRate * 2), 3)];
        const float local = std::fmod(t, 2.0f), env = std::min(local * 4.0f, 1.0f) * std::min((2.0f - local) * 4.0f, 1.0f);
        s[i] = 0.12f * env * (std::sin(2 * dsp::kPi * c[0] * t) + std::sin(2 * dsp::kPi * c[1] * t) + std::sin(2 * dsp::kPi * c[2] * t));
    }
    return s;
}

/// The wall: blocks sources behind the listener (+z) while it is up.
class LabWall final : public IOcclusionQuery {
public:
    bool up = false;
    // Behind you (+z): blocked, fading in over the first 0.5 m past your ears (sound bends round the wall's edge), the
    // same going in and coming out.
    float Occlusion(Vec3 listener, Vec3 emitter) const override { return up ? std::clamp((emitter.z - listener.z) / 0.5f, 0.0f, 1.0f) : 0.0f; }
};

class LabModule final : public IModule {
public:
    std::string_view Name() const override { return "Audio lab"; }
    bool Initialize(EngineContext& ctx) override {
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_input = ctx.services->Get<IInput>();
        m_device = ctx.services->Get<IAudioDevice>();
        m_spatial = ctx.services->Get<ISpatialAudio>();
        m_mic = ctx.services->Get<IAudioInput>();
        m_settings = ctx.settings;
        if (auto* streams = ctx.services->Get<IAudioStreams>()) {
            m_voiceRing = std::make_shared<AudioRingBuffer>(48000);
            m_voiceStream = streams->Create(m_voiceRing, 1, 48000);
        }
        if (!m_device || !m_spatial) { ctx.log->Error("Lab", "needs the audio and spatial audio modules"); return false; }
        m_spatial->SetOcclusionQuery(&m_wall);
        ctx.files->Mount("lab", std::make_unique<MemoryMount>());
        auto write = [&](const char* uri, const std::vector<float>& pcm) {
            const auto bytes = Wav(pcm);
            ctx.files->Write(Uri(uri), bytes.data(), bytes.size());
        };
        write("lab://hum.wav", MakeHum()), write("lab://blip.wav", MakeBlip()), write("lab://pad.wav", MakePad());
        m_blip = ctx.assets->Load<SoundClip>("lab://blip.wav");
        m_pad = ctx.assets->Load<MusicClip>("lab://pad.wav");
        World& w = *ctx.world;
        m_listener = w.Create();
        w.Add<Transform3D>(m_listener);
        w.Add<SpatialListener>(m_listener);
        m_voice = w.Create();
        m_source = w.Create();
        w.Add<Transform3D>(m_source, {{0, 0, -3}, {}, {1, 1, 1}});
        AudioEmitter hum;
        hum.clip = ctx.assets->Load<SoundClip>("lab://hum.wav"), hum.volume = 0.8f, hum.loop = true, hum.playing = true;
        w.Add<AudioEmitter>(m_source, hum);
        SpatialEmitter se;
        se.minDistance = 1.0f, se.maxDistance = 15.0f; // a speaking voice in open space
        w.Add<SpatialEmitter>(m_source, se);
        m_side = std::make_shared<SidechainLevel>();
        m_events = ctx.events;
        EngineContext c = ctx;
        ctx.scheduler->Add("Lab.Update", Phase::Update, [this, c](World& world, const FrameTime& t) { Update(c, world, t.deltaTime); }, ctx.owner, 0);
        ctx.scheduler->Add("Lab.Draw", Phase::Render, [this](World& world, const FrameTime&) { Draw(world); }, ctx.owner, 0);
        ApplyBusEffects();
        return true;
    }
    void Shutdown(EngineContext&) override {}

private:
    void ApplyBusEffects() {
        // Effects bus measures itself for ducking; music ducks under it; optional limiter on everything.
        m_device->SetBusEffects(AudioBus::Sfx, {std::make_shared<SidechainSendEffect>(m_side)});
        m_device->SetBusEffects(AudioBus::Music, {std::make_shared<DuckingEffect>(m_side, DuckingParams{-30.0f, -12.0f, 30.0f, 600.0f})});
        m_device->SetBusEffects(AudioBus::Master, m_limiter ? std::vector<std::shared_ptr<IAudioEffect>>{std::make_shared<CompressorEffect>(dsp::Compressor::Params{-18.0f, 8.0f, 6.0f, 3.0f, 150.0f, 6.0f})}
                                                            : std::vector<std::shared_ptr<IAudioEffect>>{});
    }
    void Update(const EngineContext& ctx, World& w, float dt) {
        if (m_input) {
            if (m_input->WasKeyPressed(Key::Num1)) { m_orbit = !m_orbit; }
            if (m_input->WasKeyPressed(Key::B)) { m_binaural = !m_binaural, w.Get<SpatialListener>(m_listener)->binaural = m_binaural; }
            if (m_input->WasKeyPressed(Key::W)) { m_wall.up = !m_wall.up; }
            if (m_input->WasKeyPressed(Key::G)) {
                m_geometry = !m_geometry;
                if (m_geometry && m_scene.TriangleCount() == 0) { // the hall's six faces, listener 1.7 m above the floor
                    const auto concrete = m_scene.AddMaterial({0.03f, 0.01f});
                    const Vec3 lo{-8, -1.7f, -8}, hi{8, 3.3f, 8};
                    std::vector<Vec3> p;
                    for (int i = 0; i < 8; ++i) { p.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z}); }
                    const std::vector<std::uint32_t> idx{0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5};
                    m_scene.AddMesh(p, idx, concrete);
                    m_scene.Build();
                }
                m_spatial->SetAcoustics(m_geometry ? &m_scene : nullptr);
            }
            if (m_input->WasKeyPressed(Key::C)) { m_limiter = !m_limiter, ApplyBusEffects(); }
            if (m_input->WasKeyPressed(Key::R)) {
                m_hall = !m_hall;
                if (m_hall) {
                    m_zone = w.Create();
                    w.Add<Transform3D>(m_zone);
                    w.Add<ReverbZone>(m_zone, ReverbZone{{12, 6, 12}, 3.0f, 0, dsp::Reverb::Params{0.9f, 0.35f, 0.45f, 1.0f, 1.0f, 25.0f}});
                } else {
                    w.Destroy(m_zone);
                }
            }
            if (m_input->WasKeyPressed(Key::M)) {
                m_music = !m_music;
                if (m_music) { m_events->Publish(PlayMusicEvent{m_pad, 1.0f, true}); }
                else { m_events->Publish(StopMusicEvent{1.0f}); }
            }
            if (m_input->WasKeyPressed(Key::Space)) {
                PlaySoundEvent e;
                e.clip = m_blip, e.volume = 1.0f;
                m_events->Publish(e);
            }
            if (m_input->WasKeyPressed(Key::F)) { m_flyBy = -45.0f; }
            if (m_voiceStream && m_input->WasKeyPressed(Key::T)) {
                m_talk = !m_talk;
                if (!w.Get<AudioEmitter>(m_voice)) {
                    w.Add<Transform3D>(m_voice);
                    AudioEmitter e;
                    e.stream = m_voiceStream, e.volume = 1.0f;
                    w.Add<AudioEmitter>(m_voice, e);
                    SpatialEmitter se;
                    se.minDistance = 1.0f;
                    w.Add<SpatialEmitter>(m_voice, se);
                }
                w.Get<AudioEmitter>(m_voice)->playing = m_talk; // the audio module starts / stops the stream voice
                if (!m_talk) { m_voiceRing->Clear(); }
            }
            for (auto [key, setting] : {std::pair{Key::D, "audio.microphone"}, std::pair{Key::O, "audio.output"}}) {
                if (!ctx.settings || !m_input->WasKeyPressed(key)) { continue; }
                if (const SettingInfo* info = ctx.settings->Info(setting)) {
                    const double next = std::fmod(ctx.settings->Get(setting) + 1.0, double(info->choices.size()));
                    ctx.settings->Set(setting, next);
                }
            }
            if (m_mic && m_input->WasKeyPressed(Key::V)) {
                if (m_mic->State() == AudioInputState::Running || m_mic->State() == AudioInputState::WaitingForPermission) {
                    m_mic->Stop(), m_mic->Close();
                } else if (m_mic->Open({})) {
                    m_mic->Start();
                    const auto devices = m_mic->Devices();
                    for (const auto& d : devices) { ctx.log->Info("Lab", "microphone: {}{}", d.name, d.isDefault ? " (default)" : ""); }
                }
            }
            if (m_input->WasKeyPressed(Key::Up)) { m_radius = std::min(m_radius * 1.4f, 60.0f); }
            if (m_input->WasKeyPressed(Key::Down)) { m_radius = std::max(m_radius / 1.4f, 0.5f); }
        }
        if (m_mic) { // captured audio: to the talking voice (T), else dropped (a game would send it over the network)
            float block[4096];
            for (std::size_t n; (n = m_mic->Read(block)) > 0;) {
                if (m_talk && m_mic->Config().channels == 1) { m_voiceRing->Write(std::span<const float>(block, n)); }
                if (n < std::size(block)) { break; }
            }
            m_micPeak = std::max(m_mic->Level(), m_micPeak * std::exp(-dt * 3.0f)); // meter with a falling peak
        }
        Vec3& p = w.Get<Transform3D>(m_source)->position;
        if (m_flyBy < 45.0f) { // a straight pass 4 m in front at 40 m/s
            m_flyBy += 40.0f * dt;
            p = {m_flyBy, 0, -4};
        } else {
            if (m_orbit) { m_angle += dt * 0.6f; }
            p = {std::sin(m_angle) * m_radius, 0, -std::cos(m_angle) * m_radius};
        }
        if (w.Get<Transform3D>(m_voice)) { w.Get<Transform3D>(m_voice)->position = {-std::sin(m_angle) * m_radius, 0, std::cos(m_angle) * m_radius}; }
        (void)ctx;
    }
    void Draw(World& w) {
        if (!m_r2) { return; }
        const Vec3 p = w.Get<Transform3D>(m_source)->position;
        const float scale = 0.4f / std::max(m_radius * 1.3f, 5.0f); // fit the orbit in the window's height
        auto at = [&](Vec3 v) { return Vec2{0.5f + v.x * scale * 0.5625f, 0.55f + v.z * scale}; };
        m_r2->DrawText("L", at({0, 0, 0}), 0.04f, Color{0.4f, 1, 0.5f, 1}, 100, DrawSpace::Canvas);
        m_r2->DrawText("o", at(p), 0.05f, Color{1, 0.6f, 0.2f, 1}, 100, DrawSpace::Canvas);
        if (m_talk) { m_r2->DrawText("you", at(w.Get<Transform3D>(m_voice)->position), 0.03f, Color{0.5f, 0.8f, 1, 1}, 100, DrawSpace::Canvas); }
        if (m_wall.up) { m_r2->DrawText("================ wall ================", {0.5f - 0.17f, 0.55f + 0.6f * scale + 0.01f}, 0.02f, Color{0.7f, 0.7f, 0.8f, 1}, 90, DrawSpace::Canvas); }
        auto onOff = [](bool b) { return b ? "on " : "off"; };
        m_r2->DrawText(Format("[1] orbit {}  [B] binaural {}  [W] wall {}  [R] hall reverb {}  [G] ray-traced room {}  [M] music {}  [C] limiter {}", onOff(m_orbit),
                              onOff(m_binaural), onOff(m_wall.up), onOff(m_hall), onOff(m_geometry), onOff(m_music), onOff(m_limiter)),
                       {0.02f, 0.03f}, 0.022f, Color::White(), 100, DrawSpace::Canvas);
        m_r2->DrawText(Format("[Space] blip (music ducks)  [F] fly-by 40 m/s (Doppler)  [Up/Down] radius {:.1f} m   You face up the screen.", m_radius),
                       {0.02f, 0.07f}, 0.022f, Color::White().WithAlpha(0.8f), 100, DrawSpace::Canvas);
        if (m_mic) {
            const AudioInputState s = m_mic->State();
            const char* state = s == AudioInputState::Running ? "on" : s == AudioInputState::WaitingForPermission ? "waiting for permission"
                              : s == AudioInputState::Denied ? "denied / no device" : "off";
            const int bars = int(std::clamp(1.0f + dsp::GainToDb(std::max(m_micPeak, 1e-5f)) / 60.0f, 0.0f, 1.0f) * 40.0f); // -60..0 dB
            m_r2->DrawText(Format("[T] talk (your voice from the blue source): {}", m_talk ? "on" : "off"), {0.02f, 0.19f}, 0.022f, Color{0.5f, 0.8f, 1, 1}, 100, DrawSpace::Canvas);
            m_r2->DrawText(Format("[D] device: {}  ({} available)", m_settings ? std::string(m_settings->GetChoice("audio.microphone")) : std::string("-"),
                                  m_settings && m_settings->Info("audio.microphone") ? m_settings->Info("audio.microphone")->choices.size() - 1 : 0),
                           {0.02f, 0.15f}, 0.022f, Color{0.6f, 1, 0.7f, 1}, 100, DrawSpace::Canvas);
            m_r2->DrawText(Format("[O] output: {}  ({} available)", m_settings ? std::string(m_settings->GetChoice("audio.output")) : std::string("-"),
                                  m_settings && m_settings->Info("audio.output") ? m_settings->Info("audio.output")->choices.size() - 1 : 0),
                           {0.02f, 0.23f}, 0.022f, Color{0.6f, 1, 0.7f, 1}, 100, DrawSpace::Canvas);
            m_r2->DrawText(Format("[V] microphone {}  {}{}  {:.0f} dB  (dropped {})", state, std::string(std::size_t(bars), '|'), std::string(std::size_t(40 - bars), '.'),
                                  dsp::GainToDb(std::max(m_micPeak, 1e-5f)), m_mic->Dropped()),
                           {0.02f, 0.11f}, 0.022f, Color{0.6f, 1, 0.7f, 1}, 100, DrawSpace::Canvas);
        }
    }

    IRenderer2D* m_r2 = nullptr;
    IInput* m_input = nullptr;
    IAudioDevice* m_device = nullptr;
    ISpatialAudio* m_spatial = nullptr;
    IAudioInput* m_mic = nullptr;
    Settings* m_settings = nullptr;
    std::shared_ptr<AudioRingBuffer> m_voiceRing;
    std::uint32_t m_voiceStream = 0;
    Entity m_voice{};
    bool m_talk = false;
    float m_micPeak = 0;
    EventBus* m_events = nullptr;
    LabWall m_wall;
    dsp::AcousticScene m_scene;
    bool m_geometry = false;
    std::shared_ptr<SidechainLevel> m_side;
    SoundHandle m_blip;
    MusicHandle m_pad;
    Entity m_listener{}, m_source{}, m_zone{};
    float m_angle = 0, m_radius = 3, m_flyBy = 45.0f;
    bool m_orbit = true, m_binaural = false, m_hall = false, m_music = false, m_limiter = false;
};

} // namespace

int main(int argc, char** argv) {
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Audio lab";
    CommandLine cli("audio_lab", "Listen to the spatial audio and DSP: a humming source circles you; keys switch features on and off.\n"
                                 "Headphones recommended. Keys: 1 orbit, B binaural/stereo, W wall, R reverb, G ray-traced room, F fly-by,\n"
                                 "M music, C compressor, V microphone, T talk, D / O next input / output device, Space a blip.");
    cli.Example("", "start listening (the window shows a top-down map)")
        .Example("--list-settings", "the audio settings (volumes, devices) you can --set");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
    engine.AddModule(std::make_unique<SpatialAudioModule>());
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ui::PauseMenuModule>()); // Esc: Resume / Settings / Controls / Quit
    engine.AddModule(std::make_unique<LabModule>());
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode(); // (a failed TAS script: 1)
}
