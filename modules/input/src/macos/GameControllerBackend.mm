// macOS gamepad backend on Apple's GameController framework (Objective-C++).
//
// Raw IOKit HID (minigamepad) needs a per-controller mapping database and did not deliver DualSense input
// on macOS; GameController is the system's own controller layer and maps DualSense, DualShock 4, Xbox
// and MFi controllers to the same "extended gamepad" profile. Compiled without ARC: controllers kept in a
// slot are retained explicitly, and every poll runs in its own autorelease pool.
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <CoreHaptics/CoreHaptics.h>
#include <algorithm>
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
        for (int i = 0; i < kMaxGamepads; ++i) { ReleaseHaptics(i); }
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
                    ReleaseHaptics(i);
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
                // Motion (DualSense, DualShock 4, Switch Pro, Joy-Con): the sensors are off until asked for.
                if (GCMotion* motion = c.motion) {
                    if (@available(macOS 11.3, *)) {
                        if (motion.sensorsRequireManualActivation && !motion.sensorsActive) { motion.sensorsActive = YES; }
                    }
                    s.hasMotion = true;
                    s.gyro = {float(motion.rotationRate.x), float(motion.rotationRate.y), float(motion.rotationRate.z)};
                    if (@available(macOS 11.0, *)) {
                        const GCAcceleration a = motion.hasGravityAndUserAcceleration
                                                     ? GCAcceleration{motion.gravity.x + motion.userAcceleration.x, motion.gravity.y + motion.userAcceleration.y,
                                                                      motion.gravity.z + motion.userAcceleration.z}
                                                     : motion.acceleration;
                        s.accel = {float(a.x), float(a.y), float(a.z)};
                    }
                }
                if (@available(macOS 11.0, *)) { s.hasRumble = c.haptics != nil; }
                // Button edges as events (the minigamepad and web backends publish these too).
                auto& prev = m_previous[static_cast<std::size_t>(i)];
                for (std::size_t b = 0; b < s.buttons.size(); ++b) {
                    if (s.buttons[b] != prev[b]) { events.Publish(GamepadButtonEvent{i, static_cast<GamepadButton>(b), s.buttons[b]}); }
                }
                prev = s.buttons;
            }
        }
    }

    /// Core Haptics through the controller (macOS 11+): one continuous event whose intensity follows the stronger motor
    /// and whose sharpness leans towards the high-frequency one.
    bool SetRumble(int index, float low, float high) override {
        if (index < 0 || index >= kMaxGamepads) { return false; }
        GCController* c = m_slots[static_cast<std::size_t>(index)];
        if (!c) { return false; }
        if (@available(macOS 11.0, *)) {
            Haptics& h = m_haptics[static_cast<std::size_t>(index)];
            NSError* error = nil;
            const float intensity = std::max(low, high), sharpness = low + high > 0.0f ? high / (low + high) : 0.5f;
            if (intensity <= 0.0f) {
                if (h.player && h.playing) { [h.player stopAtTime:CHHapticTimeImmediate error:&error]; }
                h.playing = false;
                return true;
            }
            if (!h.engine) {
                if (!c.haptics) { return false; }
                CHHapticEngine* engine = [c.haptics createEngineWithLocality:GCHapticsLocalityDefault];
                if (!engine || ![engine startAndReturnError:&error]) { return false; }
                h.engine = [engine retain];
                CHHapticEventParameter* full = [[[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:1.0f] autorelease];
                CHHapticEvent* event = [[[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[ full ] relativeTime:0 duration:30.0] autorelease];
                CHHapticPattern* pattern = [[[CHHapticPattern alloc] initWithEvents:@[ event ] parameters:@[] error:&error] autorelease];
                id<CHHapticAdvancedPatternPlayer> player = pattern ? [h.engine createAdvancedPlayerWithPattern:pattern error:&error] : nil;
                if (!player) { ReleaseHaptics(index); return false; }
                player.loopEnabled = YES; // (renewed every 30 s while it runs)
                h.player = [player retain];
            }
            if (!h.playing) { h.playing = [h.player startAtTime:CHHapticTimeImmediate error:&error]; }
            CHHapticDynamicParameter* i = [[[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl value:intensity relativeTime:0] autorelease];
            CHHapticDynamicParameter* sh = [[[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticSharpnessControl value:sharpness - 0.5f relativeTime:0] autorelease];
            return [h.player sendParameters:@[ i, sh ] atTime:CHHapticTimeImmediate error:&error];
        }
        return false;
    }

private:
    struct Haptics {
        CHHapticEngine* engine = nil;
        id<CHHapticAdvancedPatternPlayer> player = nil;
        bool playing = false;
    };
    void ReleaseHaptics(int i) {
        Haptics& h = m_haptics[static_cast<std::size_t>(i)];
        if (h.player) { [h.player stopAtTime:CHHapticTimeImmediate error:nil]; [h.player release]; }
        if (h.engine) { [h.engine stopWithCompletionHandler:nil]; [h.engine release]; }
        h = Haptics{};
    }
    std::array<Haptics, kMaxGamepads> m_haptics{};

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
