#pragma once
// Action mapping: hardware-independent gameplay actions ("Throttle", "Steer", "Handbrake") bound to
// any mix of keyboard, mouse and gamepad inputs. Example:
//   Steer    = KeyAxis(A,D) | KeyAxis(Left,Right) | GamepadAxis(LeftX, deadzone .15) | MouseJoystickX
//   Throttle = Key(W) | GamepadAxis(RightTrigger) | MouseJoystickY(positive)
// Digital inputs can be smoothed (ramp up/down) so keyboard steering feels analogue.
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "macro/core/Hash.hpp"
#include "macro/core/input/InputTypes.hpp"

namespace macro {

enum class ActionType : std::uint8_t { Button, Axis };

/// Modifier keys a key binding needs held (bits; either side's key counts). `Command` is the platform's shortcut
/// key: Cmd on macOS, Ctrl elsewhere, so one binding ("Command+S") is right on every platform.
namespace KeyMod {
inline constexpr std::uint8_t Ctrl = 1, Shift = 2, Alt = 4, Super = 8, Command = 16;
}

struct InputBinding {
    enum class Source : std::uint8_t {
        Key, KeyAxis, MouseButton, MouseWheelY, MouseJoystickX, MouseJoystickY, GamepadButton, GamepadAxis, TiltX, TiltY
    };
    Source source = Source::Key;
    Key key = Key::Unknown;          ///< Key / KeyAxis positive
    Key negativeKey = Key::Unknown;  ///< KeyAxis negative
    std::uint8_t modifiers = 0;      ///< Key / KeyAxis: KeyMod bits that must be held (Ctrl+S). A binding with fewer
                                     ///< modifiers on the same key yields while a combo using it is held (S waits for Ctrl+S)
    MouseButton mouseButton = MouseButton::Left;
    GamepadButton gamepadButton = GamepadButton::South;
    GamepadAxis gamepadAxis = GamepadAxis::LeftX;
    int gamepadIndex = -1;           ///< -1 = any connected gamepad
    float scale = 1.0f;              ///< multiply (use -1 to invert)
    float deadzone = 0.15f;          ///< analogue sources: values inside are 0, outside rescaled to 0..1

    static InputBinding FromKey(Key k, std::uint8_t modifiers = 0) { InputBinding b; b.source = Source::Key; b.key = k; b.modifiers = modifiers; return b; }
    /// A key with modifiers: FromCombo(KeyMod::Command, Key::S) = Cmd+S on macOS, Ctrl+S elsewhere.
    static InputBinding FromCombo(std::uint8_t modifiers, Key k) { return FromKey(k, modifiers); }
    static InputBinding FromKeyAxis(Key negative, Key positive) {
        InputBinding b; b.source = Source::KeyAxis; b.negativeKey = negative; b.key = positive; return b;
    }
    static InputBinding FromMouse(MouseButton m) { InputBinding b; b.source = Source::MouseButton; b.mouseButton = m; return b; }
    static InputBinding FromGamepadButton(GamepadButton g) { InputBinding b; b.source = Source::GamepadButton; b.gamepadButton = g; return b; }
    static InputBinding FromGamepadAxis(GamepadAxis a, float scale = 1.0f, float deadzone = 0.15f) {
        InputBinding b; b.source = Source::GamepadAxis; b.gamepadAxis = a; b.scale = scale; b.deadzone = deadzone; return b;
    }
    static InputBinding FromMouseJoystickX(float scale = 1.0f) { InputBinding b; b.source = Source::MouseJoystickX; b.scale = scale; b.deadzone = 0.05f; return b; }
    /// Accelerometer tilt (IInput::Tilt), e.g. steering by tilting a phone.
    static InputBinding FromTiltX(float scale = 1.0f, float deadzone = 0.05f) { InputBinding b; b.source = Source::TiltX; b.scale = scale; b.deadzone = deadzone; return b; }
    static InputBinding FromTiltY(float scale = 1.0f, float deadzone = 0.05f) { InputBinding b; b.source = Source::TiltY; b.scale = scale; b.deadzone = deadzone; return b; }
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

/// Which devices a rebinding capture listens to (IInput::BeginCapture).
enum class CaptureDevices : std::uint8_t { Keyboard = 1, Mouse = 2, Gamepad = 4, All = 7 };
constexpr bool HasDevice(CaptureDevices set, CaptureDevices device) noexcept {
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(device)) != 0;
}

/// Bindings as text, for a Controls screen and the saved file:
///   DescribeBinding -> what the player reads: "W", "Ctrl+S", "A / D", "Mouse Right", "Pad South", "Pad Left Stick X -"
///   BindingToText / BindingFromText -> a stable, parseable form: "key:W", "keys:A,D", "mouse:Right",
///   "pad:South", "axis:LeftX*-1@0.15" (scale after *, deadzone after @), "wheel", "yoke:X"
/// Local multiplayer (split screen): which devices a player drives with.
struct PlayerDevices {
    int gamepad = -1;        ///< this player's gamepad index (-1: none)
    bool keyboard = false;   ///< keyboard (and mouse) bindings apply to this player
    /// Keyboard bindings moved to other keys (two players on one keyboard): pairs (from, to); keys not listed stay.
    std::vector<std::pair<Key, Key>> keyRemap;
};
/// WASD -> arrow keys (and Space -> Right Ctrl, Left Shift -> Right Shift): the second keyboard player's keys.
std::vector<std::pair<Key, Key>> ArrowKeysForWasd();
/// The base action for player `player` (0-based): named "p1.<name>", "p2.<name>"...; gamepad bindings pinned to the
/// player's gamepad (dropped without one), keyboard / mouse bindings kept only for a keyboard player (remapped).
ActionDesc PlayerAction(const ActionDesc& base, int player, const PlayerDevices& devices);
std::string PlayerActionName(int player, std::string_view action); ///< "p<player + 1>.<action>"

std::string DescribeBinding(const InputBinding& binding);
std::string BindingToText(const InputBinding& binding);
std::optional<InputBinding> BindingFromText(std::string_view text);
bool SameSource(const InputBinding& a, const InputBinding& b) noexcept; ///< the same physical key / button / axis direction

/// Published on every action edge.
struct ActionEvent {
    NameId action{};
    bool pressed = false;
    float value = 0.0f;
};

} // namespace macro
