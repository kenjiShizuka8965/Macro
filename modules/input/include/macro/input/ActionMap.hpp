#pragma once
// Action mapping: hardware-independent gameplay actions ("Throttle", "Steer", "Handbrake") bound to
// any mix of keyboard, mouse and gamepad inputs. Example:
//   Steer    = KeyAxis(A,D) | KeyAxis(Left,Right) | GamepadAxis(LeftX, deadzone .15) | MouseJoystickX
//   Throttle = Key(W) | GamepadAxis(RightTrigger) | MouseJoystickY(positive)
// Digital inputs can be smoothed (ramp up/down) so keyboard steering feels analogue.
#include <string>
#include <vector>
#include "macro/core/Hash.hpp"
#include "macro/input/InputTypes.hpp"

namespace macro {

enum class ActionType : std::uint8_t { Button, Axis };

struct InputBinding {
    enum class Source : std::uint8_t {
        Key, KeyAxis, MouseButton, MouseWheelY, MouseJoystickX, MouseJoystickY, GamepadButton, GamepadAxis
    };
    Source source = Source::Key;
    Key key = Key::Unknown;          ///< Key / KeyAxis positive
    Key negativeKey = Key::Unknown;  ///< KeyAxis negative
    MouseButton mouseButton = MouseButton::Left;
    GamepadButton gamepadButton = GamepadButton::South;
    GamepadAxis gamepadAxis = GamepadAxis::LeftX;
    int gamepadIndex = -1;           ///< -1 = any connected gamepad
    float scale = 1.0f;              ///< multiply (use -1 to invert)
    float deadzone = 0.15f;          ///< analogue sources: values inside are 0, outside rescaled to 0..1

    static InputBinding FromKey(Key k) { InputBinding b; b.source = Source::Key; b.key = k; return b; }
    static InputBinding FromKeyAxis(Key negative, Key positive) {
        InputBinding b; b.source = Source::KeyAxis; b.negativeKey = negative; b.key = positive; return b;
    }
    static InputBinding FromMouse(MouseButton m) { InputBinding b; b.source = Source::MouseButton; b.mouseButton = m; return b; }
    static InputBinding FromGamepadButton(GamepadButton g) { InputBinding b; b.source = Source::GamepadButton; b.gamepadButton = g; return b; }
    static InputBinding FromGamepadAxis(GamepadAxis a, float scale = 1.0f, float deadzone = 0.15f) {
        InputBinding b; b.source = Source::GamepadAxis; b.gamepadAxis = a; b.scale = scale; b.deadzone = deadzone; return b;
    }
    static InputBinding FromMouseJoystickX(float scale = 1.0f) { InputBinding b; b.source = Source::MouseJoystickX; b.scale = scale; b.deadzone = 0.05f; return b; }
    static InputBinding FromMouseJoystickY(float scale = 1.0f) { InputBinding b; b.source = Source::MouseJoystickY; b.scale = scale; b.deadzone = 0.05f; return b; }
};

struct ActionDesc {
    std::string name;
    ActionType type = ActionType::Button;
    std::vector<InputBinding> bindings;
    float minValue = -1.0f;
    float maxValue = 1.0f;
    float rampUpPerSecond = 0.0f;   ///< 0 = instant (used only when the strongest source is digital)
    float rampDownPerSecond = 0.0f;
    float pressThreshold = 0.5f;    ///< |value| above this counts as "down" for Axis actions
};

struct ActionState {
    float value = 0.0f;
    bool down = false;
    bool pressed = false;   ///< went down this frame
    bool released = false;  ///< went up this frame
};

/// Published on every action edge.
struct ActionEvent {
    NameId action{};
    bool pressed = false;
    float value = 0.0f;
};

} // namespace macro
