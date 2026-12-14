// minigamepad backend for IGamepadBackend (XInput/DirectInput, evdev, IOKit, Web Gamepad API).
#include <cstring>
#include "macro/input/IGamepadBackend.hpp"
#define MG_NATIVE // expose struct layouts (mg_gamepads, mg_gamepad)
/* Plain external functions. Left undefined, the header declares everything `inline`, and MSVC then emits no
   symbols for C code (unresolved externals); clang happened to. Must match in the .c and the .cpp that include it. */
#define MG_API
#include "minigamepad.h"

namespace macro {
namespace {

GamepadButton Translate(mg_button b, bool& ok) {
    ok = true;
    switch (b) {
        case MG_BUTTON_SOUTH: return GamepadButton::South;
        case MG_BUTTON_EAST: return GamepadButton::East;
        case MG_BUTTON_WEST: return GamepadButton::West;
        case MG_BUTTON_NORTH: return GamepadButton::North;
        case MG_BUTTON_LEFT_SHOULDER: return GamepadButton::LeftShoulder;
        case MG_BUTTON_RIGHT_SHOULDER: return GamepadButton::RightShoulder;
        case MG_BUTTON_BACK: return GamepadButton::Back;
        case MG_BUTTON_START: return GamepadButton::Start;
        case MG_BUTTON_GUIDE: return GamepadButton::Guide;
        case MG_BUTTON_LEFT_STICK: return GamepadButton::LeftStick;
        case MG_BUTTON_RIGHT_STICK: return GamepadButton::RightStick;
        case MG_BUTTON_DPAD_UP: return GamepadButton::DpadUp;
        case MG_BUTTON_DPAD_DOWN: return GamepadButton::DpadDown;
        case MG_BUTTON_DPAD_LEFT: return GamepadButton::DpadLeft;
        case MG_BUTTON_DPAD_RIGHT: return GamepadButton::DpadRight;
        default: ok = false; return GamepadButton::South;
    }
}

class MinigamepadBackend final : public IGamepadBackend {
public:
    ~MinigamepadBackend() override { Shutdown(); } // RAII: the HID manager / device fds are released even without Shutdown()
    bool Initialize() override {
        m_pads = std::make_unique<mg_gamepads>();
        std::memset(m_pads.get(), 0, sizeof(mg_gamepads));
        mg_gamepads_init(m_pads.get());
        m_initialised = true;
        return true;
    }

    void Shutdown() override {
        if (m_initialised) { mg_gamepads_free(m_pads.get()); }
        m_initialised = false;
    }

    void Poll(std::span<GamepadState, kMaxGamepads> states, EventBus& events) override {
        if (!m_initialised) { return; }
        mg_gamepads_poll(m_pads.get());
        mg_event e;
        while (mg_gamepads_check_event(m_pads.get(), &e)) {
            const int index = e.gamepad ? static_cast<int>(e.gamepad->index) : -1;
            if (index < 0 || index >= kMaxGamepads) { continue; }
            if (e.type == MG_EVENT_GAMEPAD_CONNECT) {
                GamepadConnectedEvent ev{index, {}};
                std::strncpy(ev.name.data(), e.gamepad->name, ev.name.size() - 1);
                events.Publish(ev);
            } else if (e.type == MG_EVENT_GAMEPAD_DISCONNECT) {
                states[static_cast<std::size_t>(index)] = GamepadState{};
                events.Publish(GamepadDisconnectedEvent{index});
            } else if (e.type == MG_EVENT_BUTTON_PRESS || e.type == MG_EVENT_BUTTON_RELEASE) {
                bool ok = false;
                const GamepadButton b = Translate(e.button, ok);
                if (ok) { events.Publish(GamepadButtonEvent{index, b, e.type == MG_EVENT_BUTTON_PRESS}); }
            }
        }
        for (int i = 0; i < kMaxGamepads; ++i) {
            const mg_gamepad& pad = m_pads->gamepads[i];
            GamepadState& s = states[static_cast<std::size_t>(i)];
            s.connected = pad.connected;
            if (!pad.connected) { continue; }
            std::strncpy(s.name.data(), pad.name, s.name.size() - 1);
            for (int b = 0; b < MG_BUTTON_COUNT; ++b) {
                bool ok = false;
                const GamepadButton gb = Translate(static_cast<mg_button>(b), ok);
                if (ok) { s.buttons[static_cast<std::size_t>(gb)] = pad.buttons[b].current; }
            }
            auto axis = [&](mg_axis a) { return pad.axes[a].supported ? pad.axes[a].value : 0.0f; };
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftX)] = axis(MG_AXIS_LEFT_X);
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftY)] = -axis(MG_AXIS_LEFT_Y); // engine convention: +Y up
            s.axes[static_cast<std::size_t>(GamepadAxis::RightX)] = axis(MG_AXIS_RIGHT_X);
            s.axes[static_cast<std::size_t>(GamepadAxis::RightY)] = -axis(MG_AXIS_RIGHT_Y);
            // minigamepad reports triggers as -1 (released) .. 1 (pressed); engine uses 0..1.
            auto trigger = [&](mg_axis a) { return pad.axes[a].supported ? (pad.axes[a].value + 1.0f) * 0.5f : 0.0f; };
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)] = trigger(MG_AXIS_LEFT_TRIGGER);
            s.axes[static_cast<std::size_t>(GamepadAxis::RightTrigger)] = trigger(MG_AXIS_RIGHT_TRIGGER);
        }
    }

private:
    std::unique_ptr<mg_gamepads> m_pads;
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IGamepadBackend> CreateDefaultGamepadBackend() { return std::make_unique<MinigamepadBackend>(); }

} // namespace macro
