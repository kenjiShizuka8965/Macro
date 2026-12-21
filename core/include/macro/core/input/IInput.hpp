#pragma once
#include <span>
// Input service interface published by the InputModule. Games poll state or listen for ActionEvents.
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/input/ActionMap.hpp"

namespace macro {

class IInput {
public:
    virtual ~IInput() = default;
    // keyboard
    virtual bool IsKeyDown(Key key) const = 0;
    virtual bool WasKeyPressed(Key key) const = 0;
    virtual bool WasKeyReleased(Key key) const = 0;
    // mouse (window pixels, origin bottom-left)
    virtual Vec2 MousePosition() const = 0;
    virtual Vec2 MouseDelta() const = 0;
    virtual Vec2 MouseWheel() const = 0;
    virtual bool IsMouseDown(MouseButton button) const = 0;
    virtual bool WasMousePressed(MouseButton button) const = 0;
    /// Window size in the same units as MousePosition (points), e.g. to normalise the cursor.
    virtual Vec2 WindowSize() const = 0;
    /// Flight-sim style mouse yoke: toggled by middle click; returns -1..1 offset from the centre point.
    virtual bool IsMouseJoystickActive() const = 0;
    virtual Vec2 MouseJoystick() const = 0;
    // gamepads
    virtual const GamepadState& Gamepad(int index) const = 0;
    /// Rumble: the low-frequency (heavy, left) and high-frequency (light, right) motors 0..1 for `seconds`, then off
    /// (0 seconds: until changed). False when the pad can't rumble (GamepadState::hasRumble). For audio-driven HD
    /// haptics (DualSense voice-coil actuators) see IControllerHaptics, a service of the audio module.
    virtual bool Rumble(int index, float lowFrequency, float highFrequency, float seconds) {
        (void)index, (void)lowFrequency, (void)highFrequency, (void)seconds;
        return false;
    }
    // touch + motion (defaults: none)
    struct Touch {
        int id = 0;
        Vec2 position{}, start{};       ///< window units (like the mouse); where it went down
        bool pressed = false, released = false; ///< this frame
    };
    /// Fingers down this frame (and the ones lifted this frame, with released set). The first finger also drives
    /// the mouse (position + left button), so mouse-driven UI works on touch screens unchanged.
    virtual std::span<const Touch> Touches() const { return {}; }
    /// Tilt from the accelerometer: x = roll right, y = tilt towards the player (top edge down), each -1..1 at 90
    /// degrees; (0, 0) flat or without a sensor. Bindable as "tilt:X" / "tilt:Y".
    virtual Vec2 Tilt() const { return {}; }
    virtual bool HasMotion() const { return false; }
    /// The device's raw motion (phones and tablets; gamepads' sensors are in GamepadState): accelerometer in g with
    /// gravity, gyro in radians per second (zero without one), in the screen's frame (x right, y up, z out).
    struct DeviceMotionState { float accel[3]{}, gyro[3]{}; bool hasGyro = false; };
    virtual DeviceMotionState DeviceMotion() const { return {}; }
    virtual int ConnectedGamepads() const = 0;
    // actions
    virtual void DefineAction(const ActionDesc& desc) = 0;
    virtual void ClearActions() = 0;
    virtual ActionState Action(NameId action) const = 0;
    ActionState Action(std::string_view name) const { return Action(NameId{Fnv1a64(name)}); }
    /// Injects an action value from outside (AI controller, RL agent, replay). Overrides devices this frame.
    virtual void OverrideAction(NameId action, float value) = 0;

    // --- rebinding (what a game's Controls screen uses). Changes are saved by the input module (config://input.txt by
    // default) and applied again when the game defines its actions on the next start.
    /// Action names in definition order.
    virtual std::vector<std::string> ActionNames() const = 0;
    /// The action with its current bindings, or nullptr.
    virtual const ActionDesc* FindAction(NameId action) const = 0;
    /// Replaces the action's bindings (and saves). Returns false for an unknown action.
    virtual bool SetBindings(NameId action, std::vector<InputBinding> bindings) = 0;
    /// Back to the bindings the game defined (and saves).
    virtual void ResetBindings(NameId action) = 0;
    virtual void ResetAllBindings() = 0;
    /// Other actions already using this key / button / axis (for a "also bound to ..." warning).
    virtual std::vector<std::string> Conflicts(const InputBinding& binding, NameId except) const = 0;
    /// Listen for the next key, mouse button, gamepad button or stick / trigger movement. While capturing, actions
    /// read as idle so the press does not also drive the game; Escape cancels.
    virtual void BeginCapture(CaptureDevices devices = CaptureDevices::All) = 0;
    virtual void CancelCapture() = 0;
    virtual bool IsCapturing() const = 0;
    /// The captured binding, once (then capture ends). Empty while still waiting or after a cancel.
    virtual std::optional<InputBinding> TakeCapture() = 0;
};

} // namespace macro
