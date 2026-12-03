#include "macro/input/InputModule.hpp"
#include <algorithm>
#include <cmath>

namespace macro {

namespace {
template <typename Array, typename Enum>
auto& At(Array& a, Enum e) { return a[static_cast<std::size_t>(e)]; }
} // namespace

InputModule::InputModule(std::unique_ptr<IGamepadBackend> gamepads) : m_gamepadBackend(std::move(gamepads)) {
    if (!m_gamepadBackend) { m_gamepadBackend = std::make_unique<NullGamepadBackend>(); }
}

bool InputModule::Initialize(EngineContext& ctx) {
    if (!m_gamepadBackend->Initialize()) {
        ctx.log->Warn("Input", "Gamepad backend unavailable - continuing without controllers");
        m_gamepadBackend = std::make_unique<NullGamepadBackend>();
    }
    ctx.services->Provide<IInput>(this, ctx.owner);

    // Raw platform events -> device state. (Edges are computed per frame in Update.)
    ctx.events->Subscribe<KeyEvent>([this](const KeyEvent& e) {
        if (e.key != Key::Unknown && e.key < Key::Count) { At(m_keys, e.key) = e.down; }
    }, ctx.owner);
    ctx.events->Subscribe<MouseButtonEvent>([this](const MouseButtonEvent& e) {
        At(m_buttons, e.button) = e.down;
        if (e.button == MouseButton::Middle && e.down) { // flight-sim style mouse yoke toggle
            m_joystickActive = !m_joystickActive;
            m_joystickCenter = m_mouse;
        }
    }, ctx.owner);
    ctx.events->Subscribe<MouseMoveEvent>([this](const MouseMoveEvent& e) {
        m_pendingDelta += e.delta;
        m_mouse = e.position;
    }, ctx.owner);
    ctx.events->Subscribe<MouseWheelEvent>([this](const MouseWheelEvent& e) { m_pendingWheel += e.delta; }, ctx.owner);
    ctx.events->Subscribe<WindowFocusEvent>([this](const WindowFocusEvent& e) {
        if (!e.focused) { m_keys.fill(false); m_buttons.fill(false); } // avoid stuck keys after alt-tab
    }, ctx.owner);
    ctx.events->Subscribe<GamepadConnectedEvent>([log = ctx.log](const GamepadConnectedEvent& e) {
        log->Info("Input", "Gamepad {} connected: {}", e.index, e.name.data());
    }, ctx.owner);
    ctx.events->Subscribe<GamepadDisconnectedEvent>([log = ctx.log](const GamepadDisconnectedEvent& e) {
        log->Info("Input", "Gamepad {} disconnected", e.index);
    }, ctx.owner);

    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Input.Update", Phase::Input, [this, moduleCtx](World&, const FrameTime& t) mutable {
        Update(moduleCtx, t.deltaTime);
    }, ctx.owner, -1000);
    return true;
}

void InputModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IInput>();
    m_gamepadBackend->Shutdown();
}

void InputModule::Update(EngineContext& ctx, float dt) {
    m_prevKeys = m_currentKeysSnapshot;
    m_prevButtons = m_currentButtonsSnapshot;
    m_currentKeysSnapshot = m_keys;
    m_currentButtonsSnapshot = m_buttons;
    m_mouseDelta = m_pendingDelta;
    m_wheel = m_pendingWheel;
    m_pendingDelta = {};
    m_pendingWheel = {};
    m_gamepadBackend->Poll(m_pads, *ctx.events);

    if (dt <= 0.0f) { dt = 1.0f / 60.0f; }
    for (auto& [id, a] : m_actions) {
        float target = 0.0f;
        bool digital = false;
        if (a.overridden) {
            target = a.overrideValue;
            a.overridden = false;
        } else {
            for (const auto& b : a.desc.bindings) {
                bool isDigital = false;
                const float v = EvaluateBinding(b, isDigital);
                if (std::abs(v) > std::abs(target)) { target = v; digital = isDigital; }
            }
        }
        target = std::clamp(target, a.desc.minValue, a.desc.maxValue);
        float value = target;
        if (digital) { // ramp digital inputs so keyboard steering/throttle behaves like an analogue axis
            const bool rising = std::abs(target) > std::abs(a.state.value);
            const float rate = rising ? a.desc.rampUpPerSecond : a.desc.rampDownPerSecond;
            if (rate > 0.0f) { value = MoveTowards(a.state.value, target, rate * dt); }
        }
        const bool wasDown = a.state.down;
        a.state.value = value;
        a.state.down = a.desc.type == ActionType::Button ? std::abs(value) >= 0.5f : std::abs(value) >= a.desc.pressThreshold;
        a.state.pressed = a.state.down && !wasDown;
        a.state.released = !a.state.down && wasDown;
        if (a.state.pressed || a.state.released) {
            ctx.events->Publish(ActionEvent{id, a.state.pressed, a.state.value});
        }
    }
}

float InputModule::ApplyDeadzone(float v, float deadzone) {
    const float mag = std::abs(v);
    if (mag <= deadzone) { return 0.0f; }
    return std::copysign((mag - deadzone) / (1.0f - deadzone), v); // rescale so output still reaches 1
}

float InputModule::EvaluateBinding(const InputBinding& b, bool& isDigital) const {
    isDigital = false;
    switch (b.source) {
        case InputBinding::Source::Key:
            isDigital = true;
            return IsKeyDown(b.key) ? b.scale : 0.0f;
        case InputBinding::Source::KeyAxis:
            isDigital = true;
            return ((IsKeyDown(b.key) ? 1.0f : 0.0f) - (IsKeyDown(b.negativeKey) ? 1.0f : 0.0f)) * b.scale;
        case InputBinding::Source::MouseButton:
            isDigital = true;
            return IsMouseDown(b.mouseButton) ? b.scale : 0.0f;
        case InputBinding::Source::MouseWheelY:
            return m_wheel.y * b.scale;
        case InputBinding::Source::MouseJoystickX:
            return m_joystickActive ? ApplyDeadzone(MouseJoystick().x, b.deadzone) * b.scale : 0.0f;
        case InputBinding::Source::MouseJoystickY:
            return m_joystickActive ? ApplyDeadzone(MouseJoystick().y, b.deadzone) * b.scale : 0.0f;
        case InputBinding::Source::GamepadButton:
        case InputBinding::Source::GamepadAxis: {
            float best = 0.0f;
            for (int i = 0; i < kMaxGamepads; ++i) {
                if (b.gamepadIndex >= 0 && b.gamepadIndex != i) { continue; }
                const GamepadState& pad = m_pads[static_cast<std::size_t>(i)];
                if (!pad.connected) { continue; }
                float v;
                if (b.source == InputBinding::Source::GamepadButton) {
                    v = pad.Button(b.gamepadButton) ? b.scale : 0.0f;
                    isDigital = true;
                } else {
                    v = ApplyDeadzone(pad.Axis(b.gamepadAxis), b.deadzone) * b.scale;
                }
                if (std::abs(v) > std::abs(best)) { best = v; }
            }
            return best;
        }
    }
    return 0.0f;
}

bool InputModule::IsKeyDown(Key key) const { return key < Key::Count && At(m_currentKeysSnapshot, key); }
bool InputModule::WasKeyPressed(Key key) const { return IsKeyDown(key) && !At(m_prevKeys, key); }
bool InputModule::WasKeyReleased(Key key) const { return key < Key::Count && !At(m_currentKeysSnapshot, key) && At(m_prevKeys, key); }
bool InputModule::IsMouseDown(MouseButton b) const { return At(m_currentButtonsSnapshot, b); }
bool InputModule::WasMousePressed(MouseButton b) const { return At(m_currentButtonsSnapshot, b) && !At(m_prevButtons, b); }

Vec2 InputModule::MouseJoystick() const {
    if (!m_joystickActive) { return {}; }
    return ((m_mouse - m_joystickCenter) / std::max(mouseJoystickRadiusPixels, 1.0f)).ClampedLength(1.0f);
}

const GamepadState& InputModule::Gamepad(int index) const {
    static const GamepadState kDisconnected{};
    return (index >= 0 && index < kMaxGamepads) ? m_pads[static_cast<std::size_t>(index)] : kDisconnected;
}

int InputModule::ConnectedGamepads() const {
    return static_cast<int>(std::ranges::count_if(m_pads, [](const GamepadState& p) { return p.connected; }));
}

void InputModule::DefineAction(const ActionDesc& desc) {
    m_actions[NameId{Fnv1a64(desc.name)}] = ActionRuntime{desc, {}};
}

ActionState InputModule::Action(NameId action) const {
    auto it = m_actions.find(action);
    return it == m_actions.end() ? ActionState{} : it->second.state;
}

void InputModule::OverrideAction(NameId action, float value) {
    if (auto it = m_actions.find(action); it != m_actions.end()) {
        it->second.overridden = true;
        it->second.overrideValue = value;
    }
}

} // namespace macro
