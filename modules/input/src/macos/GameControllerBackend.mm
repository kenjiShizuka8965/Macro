// macOS gamepad backend on Apple's GameController framework (Objective-C++).
//
// Raw IOKit HID (minigamepad) needs a per-controller mapping database and did not deliver DualSense input
// on macOS; GameController is the system's own controller layer and maps DualSense, DualShock 4, Xbox
// and MFi controllers to the same "extended gamepad" profile. Compiled without ARC: controllers kept in a
// slot are retained explicitly, and every poll runs in its own autorelease pool.
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#include <array>
#include <cstring>
#include "macro/input/IGamepadBackend.hpp"

namespace macro {
namespace {

class GameControllerBackend final : public IGamepadBackend {
public:
    ~GameControllerBackend() override { Shutdown(); }

    bool Initialize() override {
        if (@available(macOS 11.3, *)) {
            GCController.shouldMonitorBackgroundEvents = YES; // keep reading while another window has focus
        }
        m_initialised = true;
        return true;
    }

    void Shutdown() override {
        for (GCController*& c : m_slots) {
            if (c) { [c release]; }
            c = nil;
        }
        m_initialised = false;
    }

    void Poll(std::span<GamepadState, kMaxGamepads> states, EventBus& events) override {
        if (!m_initialised) { return; }
        @autoreleasepool {
            NSArray<GCController*>* controllers = [GCController controllers];
            // Disconnections: a slot whose controller is no longer listed.
            for (int i = 0; i < kMaxGamepads; ++i) {
                GCController* c = m_slots[static_cast<std::size_t>(i)];
                if (c && ![controllers containsObject:c]) {
                    [c release];
                    m_slots[static_cast<std::size_t>(i)] = nil;
                    states[static_cast<std::size_t>(i)] = GamepadState{};
                    m_previous[static_cast<std::size_t>(i)] = {};
                    events.Publish(GamepadDisconnectedEvent{i});
                }
            }
            // Connections: listed controllers with a full gamepad profile that have no slot yet.
            for (GCController* c in controllers) {
                if (!c.extendedGamepad || SlotOf(c) >= 0) { continue; }
                const int slot = FreeSlot();
                if (slot < 0) { break; }
                m_slots[static_cast<std::size_t>(slot)] = [c retain];
                GamepadConnectedEvent ev{slot, {}};
                const char* name = c.vendorName ? [c.vendorName UTF8String] : "Game controller";
                std::strncpy(ev.name.data(), name ? name : "Game controller", ev.name.size() - 1);
                events.Publish(ev);
            }
            for (int i = 0; i < kMaxGamepads; ++i) {
                GamepadState& s = states[static_cast<std::size_t>(i)];
                GCController* c = m_slots[static_cast<std::size_t>(i)];
                GCExtendedGamepad* pad = c ? c.extendedGamepad : nil;
                s.connected = pad != nil;
                if (!pad) { continue; }
                if (c.vendorName) { std::strncpy(s.name.data(), [c.vendorName UTF8String], s.name.size() - 1); }
                auto set = [&](GamepadButton b, GCControllerButtonInput* input) {
                    s.buttons[static_cast<std::size_t>(b)] = input != nil && input.isPressed;
                };
                set(GamepadButton::South, pad.buttonA); // Cross on PlayStation pads
                set(GamepadButton::East, pad.buttonB);  // Circle
                set(GamepadButton::West, pad.buttonX);  // Square
                set(GamepadButton::North, pad.buttonY); // Triangle
                set(GamepadButton::LeftShoulder, pad.leftShoulder);
                set(GamepadButton::RightShoulder, pad.rightShoulder);
                set(GamepadButton::Start, pad.buttonMenu);       // Options
                set(GamepadButton::Back, pad.buttonOptions);     // Create / Share
                set(GamepadButton::Guide, pad.buttonHome);       // PS button (may be reserved by the system)
                set(GamepadButton::LeftStick, pad.leftThumbstickButton);
                set(GamepadButton::RightStick, pad.rightThumbstickButton);
                set(GamepadButton::DpadUp, pad.dpad.up);
                set(GamepadButton::DpadDown, pad.dpad.down);
                set(GamepadButton::DpadLeft, pad.dpad.left);
                set(GamepadButton::DpadRight, pad.dpad.right);
                // GameController already uses +Y up for sticks and 0..1 for triggers, like the engine.
                s.axes[static_cast<std::size_t>(GamepadAxis::LeftX)] = pad.leftThumbstick.xAxis.value;
                s.axes[static_cast<std::size_t>(GamepadAxis::LeftY)] = pad.leftThumbstick.yAxis.value;
                s.axes[static_cast<std::size_t>(GamepadAxis::RightX)] = pad.rightThumbstick.xAxis.value;
                s.axes[static_cast<std::size_t>(GamepadAxis::RightY)] = pad.rightThumbstick.yAxis.value;
                s.axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)] = pad.leftTrigger.value;
                s.axes[static_cast<std::size_t>(GamepadAxis::RightTrigger)] = pad.rightTrigger.value;
                // Button edges as events (the minigamepad and web backends publish these too).
                auto& prev = m_previous[static_cast<std::size_t>(i)];
                for (std::size_t b = 0; b < s.buttons.size(); ++b) {
                    if (s.buttons[b] != prev[b]) { events.Publish(GamepadButtonEvent{i, static_cast<GamepadButton>(b), s.buttons[b]}); }
                }
                prev = s.buttons;
            }
        }
    }

private:
    int SlotOf(GCController* c) const {
        for (int i = 0; i < kMaxGamepads; ++i) {
            if (m_slots[static_cast<std::size_t>(i)] == c) { return i; }
        }
        return -1;
    }
    int FreeSlot() const { return SlotOf(nil); }

    std::array<GCController*, kMaxGamepads> m_slots{};
    std::array<std::array<bool, static_cast<std::size_t>(GamepadButton::Count)>, kMaxGamepads> m_previous{};
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IGamepadBackend> CreateDefaultGamepadBackend() { return std::make_unique<GameControllerBackend>(); }

} // namespace macro
