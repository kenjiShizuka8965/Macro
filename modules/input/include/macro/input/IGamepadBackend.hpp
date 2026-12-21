#pragma once
// Gamepad hardware abstraction (hot-plug + raw state). Backend: MinigamepadBackend (minigamepad.h,
// the companion of RGFW). NullGamepadBackend for platforms/runs without controllers.
#include "macro/core/NonCopyable.hpp"
#include <memory>
#include <span>
#include "macro/core/Events.hpp"
#include "macro/core/input/InputTypes.hpp"

namespace macro {

class IGamepadBackend : public NonCopyable {
public:
    virtual ~IGamepadBackend() = default;
    virtual bool Initialize() = 0;
    virtual void Shutdown() = 0;
    /// Refreshes `states` and publishes connect/disconnect/button events on `events`.
    virtual void Poll(std::span<GamepadState, kMaxGamepads> states, EventBus& events) = 0;
    /// Sets pad `index`'s motors (0..1) until changed; false when it can't rumble. Called from the main thread.
    virtual bool SetRumble(int index, float lowFrequency, float highFrequency) { (void)index, (void)lowFrequency, (void)highFrequency; return false; }
};

class NullGamepadBackend final : public IGamepadBackend {
public:
    bool Initialize() override { return true; }
    void Shutdown() override {}
    void Poll(std::span<GamepadState, kMaxGamepads>, EventBus&) override {}
};

std::unique_ptr<IGamepadBackend> CreateDefaultGamepadBackend();

} // namespace macro
