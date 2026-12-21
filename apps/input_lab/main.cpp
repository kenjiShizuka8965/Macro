// input_lab: everything the input module sees, live, plus test patterns for rumble, HD haptics and generated audio.
// For checking a controller or keyboard on a new platform:
//   - keyboard: every key held (all 104 / 105 keys by name), modifiers, combo actions (Command+S, Command+Shift+Z)
//   - mouse, touch, the device's own motion sensors (phones / tablets in the browser)
//   - gamepads: buttons, sticks, triggers, gyro and accelerometer, whether they rumble
// Keys (or the first gamepad): R / South = rumble test (heavy motor, then light), H / East = next HD-haptics pattern
// (DualSense over USB), T / North = a generated test tone (the audio thread's callback). Everything is logged as
// "[InputLab] ..." so TAS scripts can check it.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include "macro/audio/AudioModule.hpp"
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/audio/IControllerHaptics.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"

using namespace macro;
using namespace macro::literals;

namespace {

/// HD-haptics test patterns (stereo: left, right actuator), generated on the audio thread.
enum class Pattern : int { Off, Buzz, Clicks, Sweep, LeftRight, Count };
const char* kPatternNames[] = {"off", "160 Hz buzz", "clicks (25 per second)", "sweep 60..320 Hz", "left / right alternating"};

class InputLab final : public IModule {
public:
    std::string_view Name() const override { return "Input lab"; }

    bool Initialize(EngineContext& ctx) override {
        m_ctx = ctx;
        m_input = ctx.services->Get<IInput>();
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_audio = ctx.services->Get<IAudioDevice>();
        m_haptics = ctx.services->Get<IControllerHaptics>();
        if (!m_input) { ctx.log->Error("InputLab", "needs the input module"); return false; }
        using B = InputBinding;
        m_input->DefineAction({.name = "Lab.Save", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::S)}});
        m_input->DefineAction({.name = "Lab.Redo", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command | KeyMod::Shift, Key::Z)}});
        m_input->DefineAction({.name = "Lab.Back", .type = ActionType::Button, .bindings = {B::FromKey(Key::S)}});
        m_input->DefineAction({.name = "Lab.Move", .type = ActionType::Axis,
                               .bindings = {B::FromKeyAxis(Key::A, Key::D), B::FromGamepadAxis(GamepadAxis::LeftX)}});
        ctx.events->Subscribe<KeyEvent>([this](const KeyEvent& e) {
            if (!e.repeat) { m_ctx.log->Info("InputLab", "key {} {}", ToString(e.key), e.down ? "down" : "up"); }
        }, ctx.owner);
        ctx.events->Subscribe<GamepadConnectedEvent>([this](const GamepadConnectedEvent& e) {
            m_ctx.log->Info("InputLab", "gamepad {} connected: {}", e.index, e.name.data());
        }, ctx.owner);
        ctx.events->Subscribe<GamepadButtonEvent>([this](const GamepadButtonEvent& e) {
            m_ctx.log->Info("InputLab", "pad {} button {} {}", e.index, int(e.button), e.down ? "down" : "up");
        }, ctx.owner);
        const std::vector<std::string> devices = m_haptics ? m_haptics->Devices() : std::vector<std::string>{};
        ctx.log->Info("InputLab", "ready; HD haptics devices: {}", devices.empty() ? std::string("none (plug a DualSense in by USB)") : devices.front());
        ctx.scheduler->Add("InputLab.Update", Phase::Update, [this](World&, const FrameTime& t) { Update(t.unscaledDeltaTime); }, ctx.owner);
        ctx.scheduler->Add("InputLab.Draw", Phase::Render, [this](World&, const FrameTime&) { Draw(); }, ctx.owner);
        return true;
    }

    void Shutdown(EngineContext&) override {
        if (m_haptics) { m_haptics->Stop(0); }
        if (m_audio && m_tone.IsValid()) { m_audio->Stop(m_tone); }
        m_input->Rumble(0, 0, 0, 0);
    }

private:
    void Update(float dt) {
        IInput& in = *m_input;
        for (const char* name : {"Lab.Save", "Lab.Redo", "Lab.Back"}) {
            if (in.Action(NameId{Fnv1a64(name)}).pressed) { m_ctx.log->Info("InputLab", "action {} pressed", name + 4); }
        }
        const GamepadState& pad = in.Gamepad(0);
        auto edge = [&](GamepadButton b, bool& was) { const bool now = pad.connected && pad.Button(b); const bool e = now && !was; was = now; return e; };
        if (in.WasKeyPressed(Key::R) || edge(GamepadButton::South, m_padDown[0])) { m_rumbleStep = 1, m_rumbleTimer = 0; }
        if (in.WasKeyPressed(Key::H) || edge(GamepadButton::East, m_padDown[1])) { NextPattern(); }
        if (in.WasKeyPressed(Key::T) || edge(GamepadButton::North, m_padDown[2])) { ToggleTone(); }
        // HD haptics that stopped by themselves (the user saw it go quiet): say so, and restart once a second.
        if (m_haptics && m_pattern != Pattern::Off && !m_haptics->Running(0)) {
            m_hapticsRetry -= dt;
            if (m_hapticsRetry <= 0) {
                m_hapticsRetry = 1.0f;
                m_ctx.log->Warn("InputLab", "HD haptics stopped by themselves: restarting ({})", kPatternNames[int(m_pattern)]);
                m_pattern = Pattern(int(m_pattern) - 1);
                NextPattern(); // (starts the same pattern again)
            }
        }
        // Rumble test: 0.4 s heavy motor, a pause, 0.4 s light motor.
        if (m_rumbleStep > 0) {
            m_rumbleTimer -= dt;
            if (m_rumbleTimer <= 0) {
                switch (m_rumbleStep++) {
                    case 1: Report(in.Rumble(0, 1.0f, 0.0f, 0.4f), "heavy motor"), m_rumbleTimer = 0.6f; break;
                    case 2: Report(in.Rumble(0, 0.0f, 1.0f, 0.4f), "light motor"), m_rumbleTimer = 0.6f; break;
                    default: m_rumbleStep = 0; break;
                }
            }
        }
    }

    void Report(bool ok, const char* what) { m_ctx.log->Info("InputLab", "rumble {}: {}", what, ok ? "sent" : "not supported by pad 0"); }

    void NextPattern() {
        m_pattern = Pattern((int(m_pattern) + 1) % int(Pattern::Count));
        if (!m_haptics || m_haptics->Devices().empty()) {
            if (m_haptics) { m_haptics->Refresh(); }
            if (!m_haptics || m_haptics->Devices().empty()) { m_ctx.log->Info("InputLab", "HD haptics: no device"); return; }
        }
        if (m_pattern == Pattern::Off) { m_haptics->Stop(0); m_ctx.log->Info("InputLab", "HD haptics off"); return; }
        const int pattern = int(m_pattern);
        const bool ok = m_haptics->Start(0, [pattern, t = 0.0, phase = 0.0](std::span<float> lr, int rate) mutable {
            const double dt = 1.0 / rate;
            for (std::size_t i = 0; i + 1 < lr.size(); i += 2, t += dt) {
                float l = 0, r = 0;
                switch (Pattern(pattern)) {
                    case Pattern::Buzz: phase += 160.0 * dt; l = r = 0.8f * float(std::sin(6.2831853 * phase)); break;
                    case Pattern::Clicks: { // a 4 ms half-sine every 40 ms
                        const double k = std::fmod(t, 0.04);
                        l = r = k < 0.004 ? float(std::sin(3.14159265 * k / 0.004)) : 0.0f;
                        break;
                    }
                    case Pattern::Sweep: phase += (60.0 + 260.0 * (0.5 + 0.5 * std::sin(t * 1.5))) * dt; l = r = 0.8f * float(std::sin(6.2831853 * phase)); break;
                    case Pattern::LeftRight: phase += 120.0 * dt; (std::fmod(t, 1.0) < 0.5 ? l : r) = 0.8f * float(std::sin(6.2831853 * phase)); break;
                    default: break;
                }
                lr[i] = l, lr[i + 1] = r;
            }
        }, 48000);
        m_ctx.log->Info("InputLab", "HD haptics: {}{}", kPatternNames[pattern], ok ? "" : " (could not open the device)");
    }

    void ToggleTone() {
        if (!m_audio) { return; }
        if (m_tone.IsValid()) { m_audio->Stop(m_tone), m_tone = {}; m_ctx.log->Info("InputLab", "tone off"); return; }
        m_tone = m_audio->PlayCallback([phase = 0.0f](std::span<float> out, int rate) mutable {
            for (std::size_t i = 0; i + 1 < out.size(); i += 2) {
                out[i] = out[i + 1] = 0.2f * std::sin(phase);
                phase = std::fmod(phase + 6.2831853f * 440.0f / float(rate), 6.2831853f);
            }
        }, 2, 48000, PlayParams{});
        m_ctx.log->Info("InputLab", "tone {}", m_tone.IsValid() ? "on (440 Hz, generated by a callback)" : "not supported");
    }

    void Line(const std::string& text, Color c = Color::White()) {
        m_r2->DrawText(text, {0.02f, m_y}, 0.022f, c);
        m_y -= 0.03f;
    }

    void Draw() {
        if (!m_r2) { return; }
        IInput& in = *m_input;
        m_y = 0.96f;
        const Color head{0.5f, 0.8f, 1, 1}, dim{0.65f, 0.65f, 0.7f, 1};
        Line("INPUT LAB   R / pad South: rumble test   H / pad East: HD haptics pattern   T / pad North: test tone", head);
        std::string keys;
        for (int k = 1; k < int(Key::Count); ++k) {
            if (in.IsKeyDown(Key(k))) { keys += std::string(keys.empty() ? "" : " ") + std::string(ToString(Key(k))); }
        }
        Line("Keys held: " + (keys.empty() ? std::string("-") : keys));
        auto action = [&](const char* name) { const ActionState s = in.Action(NameId{Fnv1a64(name)}); return Format("{}{}", name + 4, s.down ? "*" : ""); };
        Line(Format("Actions: {} (Command+S)  {} (Command+Shift+Z)  {} (S)   Move {:+.2f}", action("Lab.Save"), action("Lab.Redo"), action("Lab.Back"),
                    in.Action("Lab.Move"_id).value));
        const Vec2 m = in.MousePosition(), w = in.MouseWheel();
        Line(Format("Mouse ({:.0f}, {:.0f})  buttons {}{}{}  wheel {:+.1f}", m.x, m.y, in.IsMouseDown(MouseButton::Left) ? "L" : "-",
                    in.IsMouseDown(MouseButton::Middle) ? "M" : "-", in.IsMouseDown(MouseButton::Right) ? "R" : "-", w.y));
        Line(Format("Touches: {}", in.Touches().size()));
        if (in.HasMotion()) {
            const auto d = in.DeviceMotion();
            Line(Format("Device motion: accel ({:+.2f}, {:+.2f}, {:+.2f}) g   gyro {}", d.accel[0], d.accel[1], d.accel[2],
                        d.hasGyro ? Format("({:+.2f}, {:+.2f}, {:+.2f}) rad/s", d.gyro[0], d.gyro[1], d.gyro[2]) : std::string("none")));
        } else {
            Line("Device motion: none (phones and tablets in a browser)", dim);
        }
        m_y -= 0.01f;
        for (int i = 0; i < kMaxGamepads; ++i) {
            const GamepadState& p = in.Gamepad(i);
            if (!p.connected) { continue; }
            Line(Format("Gamepad {}: {}   rumble {}   motion {}", i, p.name.data(), p.hasRumble ? "yes" : "?", p.hasMotion ? "yes" : "no"), head);
            std::string buttons;
            for (int b = 0; b < int(GamepadButton::Count); ++b) { buttons += p.Button(GamepadButton(b)) ? "#" : "."; }
            Line(Format("  buttons {}   LS ({:+.2f}, {:+.2f})  RS ({:+.2f}, {:+.2f})  LT {:.2f}  RT {:.2f}", buttons, p.Axis(GamepadAxis::LeftX), p.Axis(GamepadAxis::LeftY),
                        p.Axis(GamepadAxis::RightX), p.Axis(GamepadAxis::RightY), p.Axis(GamepadAxis::LeftTrigger), p.Axis(GamepadAxis::RightTrigger)));
            if (p.hasMotion) {
                Line(Format("  gyro ({:+.2f}, {:+.2f}, {:+.2f}) rad/s   accel ({:+.2f}, {:+.2f}, {:+.2f}) g", p.gyro.x, p.gyro.y, p.gyro.z, p.accel.x, p.accel.y, p.accel.z));
            }
        }
        m_y -= 0.01f;
        const std::vector<std::string> hd = m_haptics ? m_haptics->Devices() : std::vector<std::string>{};
        Line(Format("HD haptics: {}   pattern: {}", hd.empty() ? std::string("no device (DualSense over USB)") : hd.front(), kPatternNames[int(m_pattern)]), dim);
        Line(Format("Test tone: {}", m_tone.IsValid() ? "on" : "off"), dim);
    }

    EngineContext m_ctx{};
    IInput* m_input = nullptr;
    IRenderer2D* m_r2 = nullptr;
    IAudioDevice* m_audio = nullptr;
    IControllerHaptics* m_haptics = nullptr;
    Pattern m_pattern = Pattern::Off;
    VoiceHandle m_tone{};
    int m_rumbleStep = 0;
    float m_rumbleTimer = 0, m_y = 0, m_hapticsRetry = 0;
    std::array<bool, 3> m_padDown{};
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Input lab";
    CommandLine cli("input_lab", "Shows everything the input module sees (keys, combos, mouse, touch, gamepads, gyro / accelerometer) and\n"
                                 "tests rumble, HD haptics (DualSense over USB) and generated audio. Keys: R rumble, H haptics pattern, T tone.");
    cli.Example("", "plug in a controller and press things")
        .Example("--renderer software", "without a GPU");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
    engine.AddModule(std::make_unique<InputLab>());
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
