// Bindings as text: what a Controls screen shows, and the saved form (see ActionMap.hpp).
#include <array>
#include <charconv>
#include <cmath>
#include "macro/core/Format.hpp"
#include "macro/core/input/ActionMap.hpp"

namespace macro {

namespace {

constexpr std::array<std::string_view, static_cast<std::size_t>(MouseButton::Count)> kMouse{"Left", "Right", "Middle", "X1", "X2"};
constexpr std::array<std::string_view, static_cast<std::size_t>(GamepadButton::Count)> kPadButtons{
    "South", "East", "West", "North", "LeftShoulder", "RightShoulder", "Back", "Start", "Guide",
    "LeftStick", "RightStick", "DpadUp", "DpadDown", "DpadLeft", "DpadRight"};
constexpr std::array<std::string_view, static_cast<std::size_t>(GamepadButton::Count)> kPadButtonLabels{
    "South", "East", "West", "North", "LB", "RB", "Back", "Start", "Guide", "L3", "R3", "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right"};
constexpr std::array<std::string_view, static_cast<std::size_t>(GamepadAxis::Count)> kPadAxes{
    "LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger"};
constexpr std::array<std::string_view, static_cast<std::size_t>(GamepadAxis::Count)> kPadAxisLabels{
    "Left Stick X", "Left Stick Y", "Right Stick X", "Right Stick Y", "LT", "RT"};

template <typename Enum, std::size_t N>
std::optional<Enum> Lookup(const std::array<std::string_view, N>& names, std::string_view text) {
    for (std::size_t i = 0; i < N; ++i) {
        if (names[i] == text) { return static_cast<Enum>(i); }
    }
    return std::nullopt;
}

std::optional<Key> KeyFromName(std::string_view name) {
    for (std::size_t i = 1; i < static_cast<std::size_t>(Key::Count); ++i) {
        if (ToString(static_cast<Key>(i)) == name) { return static_cast<Key>(i); }
    }
    return std::nullopt;
}

bool ParseFloat(std::string_view text, float& out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return error == std::errc{} && end == text.data() + text.size() && std::isfinite(out);
}

template <typename Enum, std::size_t N>
std::string_view NameOf(const std::array<std::string_view, N>& names, Enum value) {
    const auto i = static_cast<std::size_t>(value);
    return i < N ? names[i] : std::string_view{"?"};
}

} // namespace

std::string DescribeBinding(const InputBinding& b) {
    using S = InputBinding::Source;
    switch (b.source) {
        case S::Key: return std::string(ToString(b.key));
        case S::KeyAxis: return Format("{} / {}", ToString(b.negativeKey), ToString(b.key));
        case S::MouseButton: return Format("Mouse {}", NameOf(kMouse, b.mouseButton));
        case S::MouseWheelY: return "Mouse Wheel";
        case S::MouseJoystickX: return "Mouse Yoke X";
        case S::TiltX: return "Tilt Left/Right";
        case S::TiltY: return "Tilt Forward/Back";
        case S::MouseJoystickY: return "Mouse Yoke Y";
        case S::GamepadButton: return Format("Pad {}", NameOf(kPadButtonLabels, b.gamepadButton));
        case S::GamepadAxis: {
            const bool trigger = b.gamepadAxis == GamepadAxis::LeftTrigger || b.gamepadAxis == GamepadAxis::RightTrigger;
            return Format("Pad {}{}", NameOf(kPadAxisLabels, b.gamepadAxis), trigger ? "" : b.scale < 0.0f ? " -" : " +");
        }
    }
    return "?";
}

std::string BindingToText(const InputBinding& b) {
    using S = InputBinding::Source;
    switch (b.source) {
        case S::Key: return Format("key:{}", ToString(b.key));
        case S::KeyAxis: return Format("keys:{},{}", ToString(b.negativeKey), ToString(b.key));
        case S::MouseButton: return Format("mouse:{}", NameOf(kMouse, b.mouseButton));
        case S::MouseWheelY: return Format("wheel*{}", b.scale);
        case S::MouseJoystickX: return Format("yoke:X*{}@{}", b.scale, b.deadzone);
        case S::MouseJoystickY: return Format("yoke:Y*{}@{}", b.scale, b.deadzone);
        case S::TiltX: return Format("tilt:X*{}@{}", b.scale, b.deadzone);
        case S::TiltY: return Format("tilt:Y*{}@{}", b.scale, b.deadzone);
        case S::GamepadButton: return Format("pad:{}", NameOf(kPadButtons, b.gamepadButton));
        case S::GamepadAxis: return Format("axis:{}*{}@{}", NameOf(kPadAxes, b.gamepadAxis), b.scale, b.deadzone);
    }
    return "";
}

std::optional<InputBinding> BindingFromText(std::string_view text) {
    // kind:name[*scale][@deadzone]
    InputBinding b;
    float scale = 1.0f, deadzone = -1.0f;
    if (const auto at = text.find('@'); at != std::string_view::npos) {
        if (!ParseFloat(text.substr(at + 1), deadzone) || deadzone < 0.0f || deadzone >= 1.0f) { return std::nullopt; }
        text = text.substr(0, at);
    }
    if (const auto star = text.find('*'); star != std::string_view::npos) {
        if (!ParseFloat(text.substr(star + 1), scale) || std::abs(scale) > 100.0f) { return std::nullopt; }
        text = text.substr(0, star);
    }
    const auto colon = text.find(':');
    const std::string_view kind = text.substr(0, colon);
    const std::string_view name = colon == std::string_view::npos ? std::string_view{} : text.substr(colon + 1);
    using S = InputBinding::Source;
    if (kind == "key") {
        const auto k = KeyFromName(name);
        if (!k) { return std::nullopt; }
        b = InputBinding::FromKey(*k);
    } else if (kind == "keys") {
        const auto comma = name.find(',');
        if (comma == std::string_view::npos) { return std::nullopt; }
        const auto neg = KeyFromName(name.substr(0, comma)), pos = KeyFromName(name.substr(comma + 1));
        if (!neg || !pos) { return std::nullopt; }
        b = InputBinding::FromKeyAxis(*neg, *pos);
    } else if (kind == "mouse") {
        const auto m = Lookup<MouseButton>(kMouse, name);
        if (!m) { return std::nullopt; }
        b = InputBinding::FromMouse(*m);
    } else if (kind == "wheel") {
        b.source = S::MouseWheelY;
    } else if (kind == "yoke") {
        if (name != "X" && name != "Y") { return std::nullopt; }
        b = name == "X" ? InputBinding::FromMouseJoystickX() : InputBinding::FromMouseJoystickY();
    } else if (kind == "tilt") {
        if (name != "X" && name != "Y") { return std::nullopt; }
        b = name == "X" ? InputBinding::FromTiltX() : InputBinding::FromTiltY();
    } else if (kind == "pad") {
        const auto g = Lookup<GamepadButton>(kPadButtons, name);
        if (!g) { return std::nullopt; }
        b = InputBinding::FromGamepadButton(*g);
    } else if (kind == "axis") {
        const auto a = Lookup<GamepadAxis>(kPadAxes, name);
        if (!a) { return std::nullopt; }
        b = InputBinding::FromGamepadAxis(*a);
    } else {
        return std::nullopt;
    }
    b.scale = scale;
    if (deadzone >= 0.0f) { b.deadzone = deadzone; }
    return b;
}

bool SameSource(const InputBinding& a, const InputBinding& b) noexcept {
    using S = InputBinding::Source;
    auto keys = [](const InputBinding& x, Key k) { return (x.source == S::Key && x.key == k) || (x.source == S::KeyAxis && (x.key == k || x.negativeKey == k)); };
    switch (a.source) {
        case S::Key: return keys(b, a.key);
        case S::KeyAxis: return keys(b, a.key) || keys(b, a.negativeKey);
        case S::MouseButton: return b.source == S::MouseButton && b.mouseButton == a.mouseButton;
        case S::GamepadButton: return b.source == S::GamepadButton && b.gamepadButton == a.gamepadButton;
        case S::GamepadAxis:
            // Triggers only go one way; for sticks the direction matters (Steer left vs right on one stick is fine).
            return b.source == S::GamepadAxis && b.gamepadAxis == a.gamepadAxis && (b.scale > 0.0f) == (a.scale > 0.0f);
        default: return a.source == b.source;
    }
}

} // namespace macro
