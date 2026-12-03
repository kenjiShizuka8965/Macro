#pragma once
#include <memory>
#include <unordered_map>
#include "macro/core/Module.hpp"
#include "macro/input/IGamepadBackend.hpp"
#include "macro/input/IInput.hpp"

namespace macro {

/// Consumes raw platform events + gamepad backend, maintains device state, evaluates the action map
/// in the Input phase and publishes IInput + ActionEvents.
class InputModule final : public IModule, public IInput {
public:
    explicit InputModule(std::unique_ptr<IGamepadBackend> gamepads);
    std::string_view Name() const override { return "Input"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

    bool IsKeyDown(Key key) const override;
    bool WasKeyPressed(Key key) const override;
    bool WasKeyReleased(Key key) const override;
    Vec2 MousePosition() const override { return m_mouse; }
    Vec2 MouseDelta() const override { return m_mouseDelta; }
    Vec2 MouseWheel() const override { return m_wheel; }
    bool IsMouseDown(MouseButton button) const override;
    bool WasMousePressed(MouseButton button) const override;
    bool IsMouseJoystickActive() const override { return m_joystickActive; }
    Vec2 MouseJoystick() const override;
    const GamepadState& Gamepad(int index) const override;
    int ConnectedGamepads() const override;
    void DefineAction(const ActionDesc& desc) override;
    void ClearActions() override { m_actions.clear(); }
    ActionState Action(NameId action) const override;
    void OverrideAction(NameId action, float value) override;

    float mouseJoystickRadiusPixels = 200.0f;

private:
    struct ActionRuntime { ActionDesc desc; ActionState state; bool overridden = false; float overrideValue = 0.0f; };
    void Update(EngineContext& ctx, float dt);
    float EvaluateBinding(const InputBinding& b, bool& isDigital) const;
    static float ApplyDeadzone(float v, float deadzone);

    std::unique_ptr<IGamepadBackend> m_gamepadBackend;
    std::array<GamepadState, kMaxGamepads> m_pads{};
    std::array<bool, static_cast<std::size_t>(Key::Count)> m_keys{}, m_prevKeys{}, m_currentKeysSnapshot{};
    std::array<bool, static_cast<std::size_t>(MouseButton::Count)> m_buttons{}, m_prevButtons{}, m_currentButtonsSnapshot{};
    Vec2 m_mouse{}, m_mouseDelta{}, m_wheel{}, m_pendingDelta{}, m_pendingWheel{};
    bool m_joystickActive = false;
    Vec2 m_joystickCenter{};
    std::unordered_map<NameId, ActionRuntime> m_actions;
};

} // namespace macro
