#include <type_traits>
#include "macro/core/Replay.hpp"
#include "macro/core/Settings.hpp"
#include "macro/input/InputModule.hpp"
#include <utility>
#include "macro/core/FileSystem.hpp"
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
    m_files = ctx.files;
    LoadSavedBindings();

    // Raw platform events -> device state. (Edges are computed per frame in Update.)
    ctx.events->Subscribe<KeyEvent>([this](const KeyEvent& e) {
        if (e.key != Key::Unknown && e.key < Key::Count) {
            At(m_keys, e.key) = e.down;
            if (e.down && !e.repeat) { At(m_keyTapped, e.key) = true; } // auto-repeats are not new presses
        }
    }, ctx.owner);
    ctx.events->Subscribe<MouseButtonEvent>([this](const MouseButtonEvent& e) {
        if (e.button >= MouseButton::Count) { return; } // events come from platform backends: validate
        At(m_buttons, e.button) = e.down;
        if (e.down) { At(m_buttonTapped, e.button) = true; }
        if (e.button == MouseButton::Middle && e.down) { // flight-sim style mouse yoke toggle
            m_joystickActive = !m_joystickActive;
            m_joystickCenter = m_mouse;
        }
    }, ctx.owner);
    ctx.events->Subscribe<MouseMoveEvent>([this](const MouseMoveEvent& e) {
        m_pendingDelta += e.delta;
        m_mouse = e.position;
    }, ctx.owner);
    ctx.events->Subscribe<WindowResizedEvent>([this](const WindowResizedEvent& e) { m_windowSize = e.windowSize; }, ctx.owner);
    ctx.events->Subscribe<MouseWheelEvent>([this](const MouseWheelEvent& e) {
        m_pendingWheel += e.delta;
        // Trackpads scroll in small fractional steps; wheels in whole notches (for "invert vertical: auto").
        const float y = std::fabs(e.delta.y);
        if (y > 0.0f && std::fabs(y - std::round(y)) > 0.01f) { m_trackpadSeen = true; }
    }, ctx.owner);
    if (ctx.settings) { // mouse settings (engine-wide): every app reading MouseDelta gets them
        ctx.settings->Define({.key = "input.mouse_sensitivity", .label = "Mouse sensitivity", .category = "Mouse",
                              .help = "Scales mouse / trackpad movement for looking and orbiting", .kind = SettingKind::Number,
                              .defaultValue = 1.0, .min = 0.1, .max = 4.0, .step = 0.1, .unit = "x"});
        ctx.settings->Define({.key = "input.invert_y", .label = "Invert vertical", .category = "Mouse",
                              .help = "Auto: inverted on a trackpad (seen from its smooth scrolling), normal with a mouse",
                              .kind = SettingKind::Choice, .defaultValue = 0, .choices = {"Auto", "Off", "On"}});
        m_settings = ctx.settings;
    }
    ctx.events->Subscribe<TouchEvent>([this](const TouchEvent& e) { OnTouch(e); }, ctx.owner);
    ctx.events->Subscribe<MotionEvent>([this](const MotionEvent& e) {
        constexpr float g = 9.80665f;
        m_tilt = {std::clamp(-e.ax / g, -1.0f, 1.0f), std::clamp(e.ay / g, -1.0f, 1.0f)};
        m_hasMotion = true;
        m_deviceMotion.accel[0] = e.ax / g, m_deviceMotion.accel[1] = e.ay / g, m_deviceMotion.accel[2] = e.az / g;
        m_deviceMotion.gyro[0] = e.gx, m_deviceMotion.gyro[1] = e.gy, m_deviceMotion.gyro[2] = e.gz;
        m_deviceMotion.hasGyro = e.hasGyro;
    }, ctx.owner);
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

void InputModule::OnTouch(const TouchEvent& e) {
    auto it = std::find_if(m_touches.begin(), m_touches.end(), [&](const Touch& t) { return t.id == e.id; });
    if (e.phase == TouchEvent::Phase::Began) {
        if (it == m_touches.end()) {
            if (m_touches.size() >= kMaxTouches) { return; }
            Touch t;
            t.id = e.id, t.position = t.start = e.position, t.pressed = true;
            m_touches.push_back(t);
            it = m_touches.end() - 1;
        }
    } else if (it == m_touches.end()) {
        return;
    }
    it->position = e.position;
    if (e.phase == TouchEvent::Phase::Ended || e.phase == TouchEvent::Phase::Cancelled) { it->released = true; }
    // The first finger is also the mouse: hover, press and release (taps work in menus).
    if (it == m_touches.begin()) {
        m_pendingDelta += e.position - m_mouse;
        m_mouse = e.position;
        const bool down = !it->released;
        if (down != At(m_buttons, MouseButton::Left)) {
            At(m_buttons, MouseButton::Left) = down;
            if (down) { At(m_buttonTapped, MouseButton::Left) = true; }
        }
    }
}

void InputModule::Update(EngineContext& ctx, float dt) {
    // Touches: drop the ones released last frame, clear this frame's edges after the game has seen them.
    std::erase_if(m_touches, [](const Touch& t) { return t.releaseShown; });
    for (Touch& t : m_touches) {
        if (t.seen) { t.pressed = false; }
        t.seen = true;
        t.releaseShown = t.released; // one frame with released set, then gone
    }
    m_touchView.assign(m_touches.begin(), m_touches.end());
    m_prevKeys = m_currentKeysSnapshot;
    m_prevButtons = m_currentButtonsSnapshot;
    const auto tappedKeys = m_keyTapped;       // press edges seen since the last Update
    const auto tappedButtons = m_buttonTapped;
    // A press and release between two frames still counts as down for one frame (fast taps, injected input).
    for (std::size_t i = 0; i < m_keys.size(); ++i) { m_currentKeysSnapshot[i] = m_keys[i] || tappedKeys[i]; }
    for (std::size_t i = 0; i < m_buttons.size(); ++i) { m_currentButtonsSnapshot[i] = m_buttons[i] || tappedButtons[i]; }
    m_keyTapped.fill(false);
    m_buttonTapped.fill(false);
    m_mouseDelta = m_pendingDelta;
    if (m_settings) { // sensitivity and vertical inversion (raw positions are untouched)
        const int invert = int(m_settings->Get("input.invert_y"));
        m_mouseDelta = m_mouseDelta * float(m_settings->Get("input.mouse_sensitivity"));
        if (invert == 2 || (invert == 0 && m_trackpadSeen)) { m_mouseDelta.y = -m_mouseDelta.y; }
    }
    m_wheel = m_pendingWheel;
    m_pendingDelta = {};
    m_pendingWheel = {};
    m_gamepadBackend->Poll(m_pads, *ctx.events);
    m_clock += ctx.time ? ctx.time->unscaledDeltaTime : 0.0;
    for (int i = 0; i < kMaxGamepads; ++i) { // timed rumble runs out (also when the pad went away)
        if (m_rumbleUntil[std::size_t(i)] > 0.0 && (m_clock >= m_rumbleUntil[std::size_t(i)] || !m_pads[std::size_t(i)].connected)) {
            m_rumbleUntil[std::size_t(i)] = 0.0;
            m_gamepadBackend->SetRumble(i, 0.0f, 0.0f);
        }
    }
    // Replays: record the state the game will read this frame, or replace it with the recorded one.
    if (ctx.replay && ctx.replay->GetMode() != Replay::Mode::Off) {
        struct Recorded {
            std::array<bool, static_cast<std::size_t>(Key::Count)> keys;
            std::array<bool, static_cast<std::size_t>(MouseButton::Count)> buttons;
            Vec2 mouse, delta, wheel, window;
            std::array<GamepadState, kMaxGamepads> pads;
            std::array<IInput::Touch, kMaxTouches> touches;
            std::uint32_t touchCount;
            Vec2 tilt;
        };
        static_assert(std::is_trivially_copyable_v<Recorded>);
        Recorded r{};
        if (ctx.replay->Recording()) {
            r = {m_currentKeysSnapshot, m_currentButtonsSnapshot, m_mouse, m_mouseDelta, m_wheel, m_windowSize, m_pads, {}, 0, m_tilt};
            r.touchCount = std::uint32_t(std::min(m_touchView.size(), kMaxTouches));
            std::copy_n(m_touchView.begin(), r.touchCount, r.touches.begin());
            ctx.replay->WriteValue(ReplayTag("inpt"), r);
        } else if (ctx.replay->ReadValue(ReplayTag("inpt"), r)) {
            m_currentKeysSnapshot = m_keys = r.keys;
            m_currentButtonsSnapshot = m_buttons = r.buttons;
            m_mouse = r.mouse, m_mouseDelta = r.delta, m_wheel = r.wheel, m_windowSize = r.window, m_pads = r.pads, m_tilt = r.tilt;
            m_touchView.assign(r.touches.begin(), r.touches.begin() + std::min<std::uint32_t>(r.touchCount, kMaxTouches));
        }
    }
    // Press edges, after the replay block (a replayed frame's down state is an edge against the frame before it):
    // explicit taps this frame, or a down edge in the (possibly replayed) snapshot. Kept separate from the down
    // snapshot so a tap released within one frame cannot mask the next frame's tap of the same key.
    for (std::size_t i = 0; i < m_keyPressedEdge.size(); ++i) { m_keyPressedEdge[i] = tappedKeys[i] || (m_currentKeysSnapshot[i] && !m_prevKeys[i]); }
    for (std::size_t i = 0; i < m_buttonPressedEdge.size(); ++i) { m_buttonPressedEdge[i] = tappedButtons[i] || (m_currentButtonsSnapshot[i] && !m_prevButtons[i]); }
    // Actions stay idle from the start of a capture until its binding is taken, including the frame of the press
    // (or of the Escape that cancelled it), so the key never also drives the game or its menu.
    const bool capturing = m_capture != CaptureState::Off;
    if (m_capture == CaptureState::Waiting) { UpdateCapture(); }

    if (dt <= 0.0f) { dt = 1.0f / 60.0f; }
    if (m_combosDirty) { // every key + modifiers binding of every action
        m_combos.clear();
        for (const auto& [cid, ca] : m_actions) {
            for (const InputBinding& b : ca.desc.bindings) {
                if (b.modifiers == 0 || (b.source != InputBinding::Source::Key && b.source != InputBinding::Source::KeyAxis)) { continue; }
                m_combos.emplace_back(b.key, b.modifiers);
                if (b.source == InputBinding::Source::KeyAxis) { m_combos.emplace_back(b.negativeKey, b.modifiers); }
            }
        }
        m_combosDirty = false;
    }
    m_heldMods = ModifiersDown();
    m_heldCombos.clear();
    for (const auto& [k, m] : m_combos) { if ((m_heldMods & m) == m) { m_heldCombos.emplace_back(k, m); } }
    for (auto& [id, a] : m_actions) {
        float target = 0.0f;
        bool digital = false;
        if (capturing) {
            // The press being captured must not also drive the game.
        } else if (a.overridden) {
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

std::uint8_t InputModule::ModifiersDown() const {
    std::uint8_t m = 0;
    const bool ctrl = IsKeyDown(Key::LeftControl) || IsKeyDown(Key::RightControl), super = IsKeyDown(Key::LeftSuper) || IsKeyDown(Key::RightSuper);
    if (ctrl) { m |= KeyMod::Ctrl; }
    if (IsKeyDown(Key::LeftShift) || IsKeyDown(Key::RightShift)) { m |= KeyMod::Shift; }
    if (IsKeyDown(Key::LeftAlt) || IsKeyDown(Key::RightAlt)) { m |= KeyMod::Alt; }
    if (super) { m |= KeyMod::Super; }
#if defined(__APPLE__)
    if (super) { m |= KeyMod::Command; }
#else
    if (ctrl) { m |= KeyMod::Command; }
#endif
    return m;
}

bool InputModule::KeyBindingLive(const InputBinding& b, Key key) const {
    if (b.modifiers != 0) { return (m_heldMods & b.modifiers) == b.modifiers; }
    // A plain key yields while a combo on the same key is held (S waits while Ctrl+S is pressed). Modifiers alone
    // never block a plain binding: holding Ctrl to crouch while W walks still works.
    for (const auto& [k, m] : m_heldCombos) { if (k == key && m != 0) { return false; } }
    return true;
}

float InputModule::EvaluateBinding(const InputBinding& b, bool& isDigital) const {
    isDigital = false;
    switch (b.source) {
        case InputBinding::Source::Key:
            isDigital = true;
            return IsKeyDown(b.key) && KeyBindingLive(b, b.key) ? b.scale : 0.0f;
        case InputBinding::Source::KeyAxis:
            isDigital = true;
            return ((IsKeyDown(b.key) && KeyBindingLive(b, b.key) ? 1.0f : 0.0f) - (IsKeyDown(b.negativeKey) && KeyBindingLive(b, b.negativeKey) ? 1.0f : 0.0f)) * b.scale;
        case InputBinding::Source::MouseButton:
            isDigital = true;
            return IsMouseDown(b.mouseButton) ? b.scale : 0.0f;
        case InputBinding::Source::MouseWheelY:
            return m_wheel.y * b.scale;
        case InputBinding::Source::MouseJoystickX:
            return m_joystickActive ? ApplyDeadzone(MouseJoystick().x, b.deadzone) * b.scale : 0.0f;
        case InputBinding::Source::MouseJoystickY:
            return m_joystickActive ? ApplyDeadzone(MouseJoystick().y, b.deadzone) * b.scale : 0.0f;
        case InputBinding::Source::TiltX: return ApplyDeadzone(m_tilt.x, b.deadzone) * b.scale;
        case InputBinding::Source::TiltY: return ApplyDeadzone(m_tilt.y, b.deadzone) * b.scale;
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

bool InputModule::Rumble(int index, float lowFrequency, float highFrequency, float seconds) {
    if (index < 0 || index >= kMaxGamepads || !m_pads[std::size_t(index)].connected) { return false; }
    if (!m_gamepadBackend->SetRumble(index, std::clamp(lowFrequency, 0.0f, 1.0f), std::clamp(highFrequency, 0.0f, 1.0f))) { return false; }
    m_rumbleUntil[std::size_t(index)] = seconds > 0.0f ? m_clock + seconds : 0.0;
    return true;
}

bool InputModule::IsKeyDown(Key key) const { return key < Key::Count && At(m_currentKeysSnapshot, key); }
bool InputModule::WasKeyPressed(Key key) const { return key < Key::Count && At(m_keyPressedEdge, key); }
bool InputModule::WasKeyReleased(Key key) const { return key < Key::Count && !At(m_currentKeysSnapshot, key) && At(m_prevKeys, key); }
bool InputModule::IsMouseDown(MouseButton b) const { return At(m_currentButtonsSnapshot, b); }
bool InputModule::WasMousePressed(MouseButton b) const { return At(m_buttonPressedEdge, b); }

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
    const NameId id{Fnv1a64(desc.name)};
    if (!m_actions.contains(id)) { m_order.push_back(id); }
    ActionRuntime runtime{desc, {}};
    runtime.defaults = desc.bindings;
    if (auto saved = m_saved.find(desc.name); saved != m_saved.end()) { runtime.desc.bindings = saved->second; } // player's choice
    m_actions[id] = std::move(runtime);
    m_combosDirty = true;
}

std::vector<std::string> InputModule::ActionNames() const {
    std::vector<std::string> names;
    for (NameId id : m_order) {
        if (auto it = m_actions.find(id); it != m_actions.end()) { names.push_back(it->second.desc.name); }
    }
    return names;
}

const ActionDesc* InputModule::FindAction(NameId action) const {
    auto it = m_actions.find(action);
    return it == m_actions.end() ? nullptr : &it->second.desc;
}

bool InputModule::SetBindings(NameId action, std::vector<InputBinding> bindings) {
    auto it = m_actions.find(action);
    if (it == m_actions.end()) { return false; }
    it->second.desc.bindings = std::move(bindings);
    m_combosDirty = true;
    m_saved[it->second.desc.name] = it->second.desc.bindings;
    SaveBindings();
    return true;
}

void InputModule::ResetBindings(NameId action) {
    auto it = m_actions.find(action);
    if (it == m_actions.end()) { return; }
    it->second.desc.bindings = it->second.defaults;
    m_combosDirty = true;
    m_saved.erase(it->second.desc.name);
    SaveBindings();
}

void InputModule::ResetAllBindings() {
    for (auto& [id, a] : m_actions) { a.desc.bindings = a.defaults; }
    m_combosDirty = true;
    m_saved.clear();
    SaveBindings();
}

std::vector<std::string> InputModule::Conflicts(const InputBinding& binding, NameId except) const {
    std::vector<std::string> names;
    for (NameId id : m_order) {
        if (id == except) { continue; }
        auto it = m_actions.find(id);
        if (it == m_actions.end()) { continue; }
        for (const InputBinding& b : it->second.desc.bindings) {
            if (SameSource(binding, b)) { names.push_back(it->second.desc.name); break; }
        }
    }
    return names;
}

namespace {
#if defined(__APPLE__)
constexpr std::uint8_t kPlatformCommandKey = KeyMod::Super;
#else
constexpr std::uint8_t kPlatformCommandKey = KeyMod::Ctrl;
#endif
} // namespace

void InputModule::BeginCapture(CaptureDevices devices) {
    m_capture = CaptureState::Waiting;
    m_captureDevices = devices;
    m_captureRest = m_pads;
    m_captured.reset();
}

std::optional<InputBinding> InputModule::TakeCapture() {
    if (m_capture != CaptureState::Done) { return std::nullopt; }
    m_capture = CaptureState::Off;
    return std::exchange(m_captured, std::nullopt);
}

void InputModule::UpdateCapture() {
    auto finish = [&](std::optional<InputBinding> b) {
        m_captured = b;
        m_capture = b ? CaptureState::Done : CaptureState::Off;
    };
    if (WasKeyPressed(Key::Escape)) { finish(std::nullopt); return; } // cancel
    if (HasDevice(m_captureDevices, CaptureDevices::Keyboard)) {
        // A key with the modifiers held becomes a combo (Command for the platform's shortcut key, so a binding made on
        // Windows as Ctrl+S is Cmd+S on a Mac); a modifier pressed and released alone binds itself.
        auto isModifier = [](Key k) { return k >= Key::LeftShift && k <= Key::RightSuper; };
        for (std::size_t i = 1; i < m_keys.size(); ++i) {
            const Key k = static_cast<Key>(i);
            if (!WasKeyPressed(k)) { continue; }
            if (isModifier(k)) { m_captureModifier = true, m_captureModifierKey = k; continue; }
            std::uint8_t mods = ModifiersDown();
            if (mods & KeyMod::Command) { mods &= std::uint8_t(~kPlatformCommandKey); } // (Command alone stands for that key)
            m_captureModifier = false;
            finish(InputBinding::FromKey(k, mods));
            return;
        }
        if (m_captureModifier && !IsKeyDown(m_captureModifierKey)) {
            m_captureModifier = false;
            finish(InputBinding::FromKey(m_captureModifierKey));
            return;
        }
    }
    if (HasDevice(m_captureDevices, CaptureDevices::Mouse)) {
        for (std::size_t i = 0; i < m_buttons.size(); ++i) {
            if (WasMousePressed(static_cast<MouseButton>(i))) { finish(InputBinding::FromMouse(static_cast<MouseButton>(i))); return; }
        }
    }
    if (HasDevice(m_captureDevices, CaptureDevices::Gamepad)) {
        for (int p = 0; p < kMaxGamepads; ++p) {
            const GamepadState& pad = m_pads[static_cast<std::size_t>(p)];
            const GamepadState& rest = m_captureRest[static_cast<std::size_t>(p)];
            if (!pad.connected) { continue; }
            for (std::size_t i = 0; i < pad.buttons.size(); ++i) {
                if (pad.buttons[i] && !rest.buttons[i]) { finish(InputBinding::FromGamepadButton(static_cast<GamepadButton>(i))); return; }
            }
            // A stick or trigger pushed well past where it rested when the capture began; the direction becomes the sign.
            for (std::size_t i = 0; i < pad.axes.size(); ++i) {
                const float v = pad.axes[i], moved = v - rest.axes[i];
                if (std::abs(v) > 0.6f && std::abs(moved) > 0.5f) {
                    finish(InputBinding::FromGamepadAxis(static_cast<GamepadAxis>(i), v < 0.0f ? -1.0f : 1.0f));
                    return;
                }
            }
        }
    }
}

// Saved file: one line per changed action, "Name = binding, binding, ...". Unknown actions are kept (another game
// version may define them); malformed bindings are skipped.
void InputModule::LoadSavedBindings() {
    m_saved.clear();
    if (!m_files || bindingsUri.empty()) { return; }
    const auto text = m_files->ReadText(Uri(bindingsUri));
    if (!text) { return; }
    auto trim = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) { v.remove_prefix(1); }
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) { v.remove_suffix(1); }
        return v;
    };
    std::string_view rest(*text);
    while (!rest.empty()) {
        const std::size_t end = std::min(rest.find('\n'), rest.size());
        const std::string_view line = trim(rest.substr(0, end));
        rest = end < rest.size() ? rest.substr(end + 1) : std::string_view{};
        const std::size_t eq = line.find('=');
        if (line.empty() || line.front() == '#' || eq == std::string_view::npos) { continue; }
        const std::string name(trim(line.substr(0, eq)));
        std::vector<InputBinding> bindings;
        std::string_view list = line.substr(eq + 1);
        while (!list.empty()) {
            const std::size_t comma = std::min(list.find(','), list.size());
            // "keys:A,D" contains a comma itself: a part without ':' (and not "wheel") belongs to the previous one.
            std::string_view part = trim(list.substr(0, comma));
            list = comma < list.size() ? list.substr(comma + 1) : std::string_view{};
            if (part.starts_with("keys:")) {
                const std::size_t next = std::min(list.find(','), list.size());
                const std::string joined = std::string(part) + "," + std::string(trim(list.substr(0, next)));
                list = next < list.size() ? list.substr(next + 1) : std::string_view{};
                if (auto b = BindingFromText(joined)) { bindings.push_back(*b); }
                continue;
            }
            if (auto b = BindingFromText(part)) { bindings.push_back(*b); }
        }
        m_saved[name] = std::move(bindings);
    }
}

void InputModule::SaveBindings() const {
    if (!m_files || bindingsUri.empty()) { return; }
    std::string text = "# Controls changed in the game's settings (delete a line to restore the default)\n";
    for (const auto& [name, bindings] : m_saved) {
        text += name + " =";
        for (std::size_t i = 0; i < bindings.size(); ++i) { text += (i ? ", " : " ") + BindingToText(bindings[i]); }
        text += "\n";
    }
    m_files->WriteText(Uri(bindingsUri), text);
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
