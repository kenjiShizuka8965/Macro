#pragma once
// Input service interface published by the InputModule. Games poll state or listen for ActionEvents.
#include <string_view>
#include "macro/input/ActionMap.hpp"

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
    /// Flight-sim style mouse yoke: toggled by middle click; returns -1..1 offset from the centre point.
    virtual bool IsMouseJoystickActive() const = 0;
    virtual Vec2 MouseJoystick() const = 0;
    // gamepads
    virtual const GamepadState& Gamepad(int index) const = 0;
    virtual int ConnectedGamepads() const = 0;
    // actions
    virtual void DefineAction(const ActionDesc& desc) = 0;
    virtual void ClearActions() = 0;
    virtual ActionState Action(NameId action) const = 0;
    ActionState Action(std::string_view name) const { return Action(NameId{Fnv1a64(name)}); }
    /// Injects an action value from outside (AI controller, RL agent, replay). Overrides devices this frame.
    virtual void OverrideAction(NameId action, float value) = 0;
};

} // namespace macro
