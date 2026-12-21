#pragma once
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "macro/core/Module.hpp"
#include "macro/input/IGamepadBackend.hpp"
#include "macro/core/input/IInput.hpp"

namespace macro {
class Settings;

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
    Vec2 WindowSize() const override { return m_windowSize; }
    Vec2 MouseDelta() const override { return m_mouseDelta; }
    /// A trackpad has been used (fractional scrolling seen): "input.invert_y" Auto inverts then.
    bool TrackpadSeen() const { return m_trackpadSeen; }
    Vec2 MouseWheel() const override { return m_wheel; }
    bool IsMouseDown(MouseButton button) const override;
    bool WasMousePressed(MouseButton button) const override;
    bool IsMouseJoystickActive() const override { return m_joystickActive; }
    Vec2 MouseJoystick() const override;
    std::span<const IInput::Touch> Touches() const override { return {m_touchView.data(), m_touchView.size()}; }
    Vec2 Tilt() const override { return m_tilt; }
    bool HasMotion() const override { return m_hasMotion; }
    DeviceMotionState DeviceMotion() const override { return m_deviceMotion; }
    const GamepadState& Gamepad(int index) const override;
    bool Rumble(int index, float lowFrequency, float highFrequency, float seconds) override;
    int ConnectedGamepads() const override;
    void DefineAction(const ActionDesc& desc) override;
    void ClearActions() override { m_actions.clear(); m_order.clear(); m_combosDirty = true; }
    ActionState Action(NameId action) const override;
    void OverrideAction(NameId action, float value) override;
    std::vector<std::string> ActionNames() const override;
    const ActionDesc* FindAction(NameId action) const override;
    bool SetBindings(NameId action, std::vector<InputBinding> bindings) override;
    void ResetBindings(NameId action) override;
    void ResetAllBindings() override;
    std::vector<std::string> Conflicts(const InputBinding& binding, NameId except) const override;
    void BeginCapture(CaptureDevices devices) override;
    void CancelCapture() override { m_capture = CaptureState::Off; }
    bool IsCapturing() const override { return m_capture == CaptureState::Waiting; }
    std::optional<InputBinding> TakeCapture() override;

    /// Where changed bindings are saved and read from (only actions that differ from the game's defaults are
    /// written). Empty = no persistence.
    std::string bindingsUri = "config://input.txt";

    float mouseJoystickRadiusPixels = 200.0f;

private:
    struct ActionRuntime {
        ActionDesc desc;
        ActionState state;
        bool overridden = false;
        float overrideValue = 0.0f;
        std::vector<InputBinding> defaults; ///< as the game defined them (ResetBindings)
    };
    enum class CaptureState : std::uint8_t { Off, Waiting, Done };
    void LoadSavedBindings();
    void SaveBindings() const;
    void UpdateCapture();
    void Update(EngineContext& ctx, float dt);
    float EvaluateBinding(const InputBinding& b, bool& isDigital) const;
    /// KeyMod bits of the modifier keys held now (Command = Cmd on macOS, Ctrl elsewhere, set along with its key).
    std::uint8_t ModifiersDown() const;
    /// Whether a key binding's modifiers hold and no longer combo on its key is being pressed instead.
    bool KeyBindingLive(const InputBinding& b, Key key) const;
    /// Combos (key + modifiers) of every defined action, rebuilt when bindings change; and which hold this frame.
    std::vector<std::pair<Key, std::uint8_t>> m_combos, m_heldCombos;
    bool m_combosDirty = true;
    std::uint8_t m_heldMods = 0;
    bool m_captureModifier = false; ///< capturing: a modifier went down alone (it binds on release if no key follows)
    Key m_captureModifierKey = Key::Unknown;
    static float ApplyDeadzone(float v, float deadzone);

    void OnTouch(const TouchEvent& e);
    static constexpr std::size_t kMaxTouches = 10;
    struct Touch : IInput::Touch {
        bool seen = false;         ///< the game had a frame with it (edges are cleared after that)
        bool releaseShown = false; ///< the frame with released set has been shown
    };
    std::vector<Touch> m_touches;
    std::vector<IInput::Touch> m_touchView; ///< what Touches() returns this frame
    Vec2 m_tilt{};
    bool m_hasMotion = false;
    DeviceMotionState m_deviceMotion{};
    std::unique_ptr<IGamepadBackend> m_gamepadBackend;
    std::array<GamepadState, kMaxGamepads> m_pads{};
    std::array<double, kMaxGamepads> m_rumbleUntil{}; ///< when a timed rumble stops (0 = no timer); seconds of m_clock
    double m_clock = 0.0;
    std::array<bool, static_cast<std::size_t>(Key::Count)> m_keys{}, m_prevKeys{}, m_currentKeysSnapshot{}, m_keyTapped{}, m_keyPressedEdge{};
    std::array<bool, static_cast<std::size_t>(MouseButton::Count)> m_buttons{}, m_prevButtons{}, m_currentButtonsSnapshot{}, m_buttonTapped{}, m_buttonPressedEdge{};
    Vec2 m_windowSize{1.0f, 1.0f};
    Vec2 m_mouse{}, m_mouseDelta{}, m_wheel{}, m_pendingDelta{}, m_pendingWheel{};
    Settings* m_settings = nullptr;
    bool m_trackpadSeen = false;
    bool m_joystickActive = false;
    Vec2 m_joystickCenter{};
    std::unordered_map<NameId, ActionRuntime> m_actions;
    std::vector<NameId> m_order;                                         ///< definition order (Controls screens)
    std::unordered_map<std::string, std::vector<InputBinding>> m_saved;  ///< from bindingsUri, applied on DefineAction
    VirtualFileSystem* m_files = nullptr;
    CaptureState m_capture = CaptureState::Off;
    CaptureDevices m_captureDevices = CaptureDevices::All;
    std::array<GamepadState, kMaxGamepads> m_captureRest{};  ///< pads when the capture began: only changes count
    std::optional<InputBinding> m_captured;
};

} // namespace macro
