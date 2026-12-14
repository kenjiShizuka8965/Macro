#pragma once
// Local multiplayer (several players at one computer). DESIGNED INTERFACE - not implemented yet.
//
// Today every action reads every device ("the strongest source wins", FR-37). With local players,
// each player owns devices - the keyboard + mouse, or one gamepad - and has its own copy of the action
// map, so "Throttle" for player 2 reads only player 2's pad. A press of Start on an unassigned pad
// is a join request. Online, each local player is also a SessionPlayer (net/Session.hpp).
#include <array>
#include <cstdint>
#include <span>
#include <vector>
#include "macro/core/Hash.hpp"
#include "macro/core/NonCopyable.hpp"
#include "macro/core/input/ActionMap.hpp"

namespace macro {

struct InputDevice {
    enum class Kind : std::uint8_t { KeyboardMouse, Gamepad } kind = Kind::KeyboardMouse;
    std::uint8_t gamepad = 0; ///< index for Kind::Gamepad
    friend constexpr bool operator==(InputDevice, InputDevice) = default;
};

inline constexpr int kMaxLocalPlayers = 4;

/// Published when an unassigned device asks to join (e.g. Start on a free gamepad).
struct JoinRequestEvent { InputDevice device; };
struct LocalPlayerJoinedEvent { std::uint8_t player = 0; InputDevice device; };
struct LocalPlayerLeftEvent { std::uint8_t player = 0; };

class ILocalPlayers : public NonCopyable {
public:
    virtual ~ILocalPlayers() = default;
    /// Adds a player owning `device`; returns its index, or -1 if full or the device is taken.
    virtual int Join(InputDevice device) = 0;
    virtual void Leave(std::uint8_t player) = 0;
    virtual int Count() const = 0;
    virtual std::span<const InputDevice> Devices(std::uint8_t player) const = 0;
    /// The action as seen by one player (only that player's devices contribute).
    virtual ActionState Action(std::uint8_t player, NameId action) const = 0;
    /// AI/replay/network input for one player (same semantics as IInput::OverrideAction).
    virtual void OverrideAction(std::uint8_t player, NameId action, float value) = 0;
};

// ---- Planned backend (declared for the design; not implemented yet) -------------------------------
/// Part of InputModule: per-player device ownership and one ActionMap evaluation per player.
class LocalPlayerInput final : public ILocalPlayers {
public:
    int Join(InputDevice device) override;
    void Leave(std::uint8_t player) override;
    int Count() const override;
    std::span<const InputDevice> Devices(std::uint8_t player) const override;
    ActionState Action(std::uint8_t player, NameId action) const override;
    void OverrideAction(std::uint8_t player, NameId action, float value) override;
private:
    std::array<std::vector<InputDevice>, kMaxLocalPlayers> m_devices;
    int m_count = 0;
};
} // namespace macro
