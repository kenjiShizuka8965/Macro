// Web Gamepad API backend. JavaScript copies navigator.getGamepads() (standard mapping) into the
// shared buffer returned by macro_web_gamepad_buffer() once per frame; Poll() turns it into
// GamepadState + hot-plug events exactly like the native minigamepad backend.
#include <array>
#include <cstring>
#include "macro/input/IGamepadBackend.hpp"

namespace macro {
namespace {

// Per pad: [connected, 17 standard buttons, 4 axes]; name sent separately.
constexpr int kStride = 1 + 17 + 4;
std::array<float, kMaxGamepads * kStride> g_padBuffer{};
std::array<std::array<char, 64>, kMaxGamepads> g_padNames{};

// W3C "standard" gamepad mapping -> engine buttons (index = standard button index).
constexpr int kStandardToEngine[17] = {
    static_cast<int>(GamepadButton::South), static_cast<int>(GamepadButton::East), static_cast<int>(GamepadButton::West),
    static_cast<int>(GamepadButton::North), static_cast<int>(GamepadButton::LeftShoulder), static_cast<int>(GamepadButton::RightShoulder),
    -1, -1, // 6,7 = analogue triggers, handled as axes
    static_cast<int>(GamepadButton::Back), static_cast<int>(GamepadButton::Start), static_cast<int>(GamepadButton::LeftStick),
    static_cast<int>(GamepadButton::RightStick), static_cast<int>(GamepadButton::DpadUp), static_cast<int>(GamepadButton::DpadDown),
    static_cast<int>(GamepadButton::DpadLeft), static_cast<int>(GamepadButton::DpadRight), static_cast<int>(GamepadButton::Guide),
};

extern "C" __attribute__((import_module("webgl"), import_name("macro_web_rumble"))) int macro_web_rumble(int index, float low, float high);

class WebGamepadBackend final : public IGamepadBackend {
public:
    bool Initialize() override { return true; }
    /// The Gamepad API's dual-rumble effect (Chrome, Edge, Safari; up to 5 s per call, InputModule renews / stops it).
    bool SetRumble(int index, float low, float high) override { return macro_web_rumble(index, low, high) != 0; }
    void Shutdown() override {}
    void Poll(std::span<GamepadState, kMaxGamepads> states, EventBus& events) override {
        for (int i = 0; i < kMaxGamepads; ++i) {
            const float* p = &g_padBuffer[static_cast<std::size_t>(i * kStride)];
            GamepadState& s = states[static_cast<std::size_t>(i)];
            const bool connected = p[0] > 0.5f;
            if (connected != s.connected) {
                if (connected) {
                    GamepadConnectedEvent ev{i, g_padNames[static_cast<std::size_t>(i)]};
                    events.Publish(ev);
                } else {
                    events.Publish(GamepadDisconnectedEvent{i});
                }
            }
            if (!connected) { s = GamepadState{}; continue; }
            s.connected = true;
            s.name = g_padNames[static_cast<std::size_t>(i)];
            for (int b = 0; b < 17; ++b) {
                const int engine = kStandardToEngine[b];
                if (engine < 0) { continue; }
                const bool down = p[1 + b] > 0.5f;
                bool& cur = s.buttons[static_cast<std::size_t>(engine)];
                if (down != cur) { events.Publish(GamepadButtonEvent{i, static_cast<GamepadButton>(engine), down}); }
                cur = down;
            }
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftX)] = p[18];
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftY)] = -p[19]; // browser +Y is down
            s.axes[static_cast<std::size_t>(GamepadAxis::RightX)] = p[20];
            s.axes[static_cast<std::size_t>(GamepadAxis::RightY)] = -p[21];
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)] = p[1 + 6];  // triggers are analogue buttons 6/7
            s.axes[static_cast<std::size_t>(GamepadAxis::RightTrigger)] = p[1 + 7];
        }
    }
};

} // namespace

std::unique_ptr<IGamepadBackend> CreateDefaultGamepadBackend() { return std::make_unique<WebGamepadBackend>(); }

} // namespace macro

extern "C" __attribute__((export_name("macro_web_gamepad_buffer"))) float* macro_web_gamepad_buffer() { return macro::g_padBuffer.data(); }
extern "C" __attribute__((export_name("macro_web_gamepad_name"))) char* macro_web_gamepad_name(int index) {
    return (index >= 0 && index < macro::kMaxGamepads) ? macro::g_padNames[static_cast<std::size_t>(index)].data() : nullptr;
}
