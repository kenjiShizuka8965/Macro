#pragma once
#include <array>
#include <cstdint>
#include "macro/core/Math3D.hpp"
#include "macro/core/PlatformEvents.hpp"

namespace macro {

inline constexpr int kMaxGamepads = 4;

/// Positional naming (South = A on Xbox / Cross on PlayStation).
enum class GamepadButton : std::uint8_t {
    South, East, West, North, LeftShoulder, RightShoulder, Back, Start, Guide,
    LeftStick, RightStick, DpadUp, DpadDown, DpadLeft, DpadRight, Count
};
enum class GamepadAxis : std::uint8_t { LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger, Count };

struct GamepadState {
    bool connected = false;
    std::array<char, 64> name{};
    std::array<bool, static_cast<std::size_t>(GamepadButton::Count)> buttons{};
    std::array<float, static_cast<std::size_t>(GamepadAxis::Count)> axes{}; ///< sticks -1..1 (+Y up), triggers 0..1, raw (no deadzone)
    /// Motion sensors (DualSense, DualShock 4, Switch Pro ...), in the controller's frame: x to the right, y up out
    /// of the face, z towards the player. Gyro in radians per second (x pitch, y yaw, z roll); accelerometer in g
    /// (gravity included: lying flat reads about (0, 1, 0)). Zero without sensors.
    Vec3 gyro{}, accel{};
    bool hasMotion = false; ///< the backend reads this pad's motion sensors
    bool hasRumble = false; ///< IInput::Rumble reaches this pad

    bool Button(GamepadButton b) const noexcept { return buttons[static_cast<std::size_t>(b)]; }
    float Axis(GamepadAxis a) const noexcept { return axes[static_cast<std::size_t>(a)]; }
};

struct GamepadConnectedEvent { int index = 0; std::array<char, 64> name{}; };
struct GamepadDisconnectedEvent { int index = 0; };
struct GamepadButtonEvent { int index = 0; GamepadButton button{}; bool down = false; };

} // namespace macro
