#pragma once
// Avatars over the network (docs/research/reports/2026-12-22-E-recommendations.md items 3-4; report D's layout):
// send what the player's body is tracked by, not the pose. Each client runs its own IK and animator on the targets,
// so any glTF / VRM rig can be shared and the wire stays small.
//
//   AvatarParameters      typed avatar parameters (bool / int / float), synced ones packed in a fixed order within a
//                         256-bit budget (enforced when they are added), saved ones flagged for the game to persist
//   AvatarSnapshot        root (origin-relative, 2 mm) + rotation (smallest three) + velocity + up to six tracked
//                         targets (head, hands, hip, feet; root-relative, ~1.2 mm) + the parameter block
//   AvatarSnapshotBuffer  the receiver's jitter buffer: plays snapshots `delay` behind (3x the send interval),
//                         interpolating (slerp for rotations), riding over lost ones, extrapolating briefly
//   AvatarSendInterval    distance-tiered send rates (10 / 5 / 1 Hz by default)
//   Osc                   OSC 1.0 messages (encode / decode, bundles) and an OscBus over UDP mapping
//                         /avatar/parameters/<Name> to AvatarParameters - for face trackers, controllers, overlays
//
// A snapshot with six tracked targets and 64 bits of parameters is about 75 bytes (a full 256-bit block: ~100):
// ~0.75-1 kB/s per avatar at 10 Hz.

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/net/Serialize.hpp"

namespace macro::net {

struct AvatarParam {
    enum class Type : std::uint8_t { Bool, Int, Float };
    std::string name;
    Type type = Type::Float;
    bool synced = true, saved = false;
    float value = 0;   ///< Bool 0 / 1, Int 0..255, Float -1..1 (the synced ranges)
};

class AvatarParameters {
public:
    static constexpr int kSyncBudgetBits = 256;
    static int Bits(AvatarParam::Type t) { return t == AvatarParam::Type::Bool ? 1 : 8; }
    /// False (with a reason) for a duplicate name or a synced parameter past the budget.
    bool Add(std::string name, AvatarParam::Type type, bool synced = true, bool saved = false, float initial = 0, std::string* error = nullptr);
    int SyncedBits() const { return m_syncedBits; }
    int Index(std::string_view name) const;
    /// Clamped to the type's range (Int rounded). Returns false for an unknown name.
    bool Set(std::string_view name, float value);
    bool Set(int index, float value);
    float Get(std::string_view name, float fallback = 0) const;
    const std::vector<AvatarParam>& All() const { return m_params; }
    /// Bumped whenever a value changes: send the block when it moved.
    std::uint64_t Version() const { return m_version; }
    void Write(BitWriter& w) const;  ///< the synced values, in the order they were added
    bool Read(BitReader& r);         ///< (both sides must have added the same synced parameters)

private:
    std::vector<AvatarParam> m_params;
    int m_syncedBits = 0;
    std::uint64_t m_version = 0;
};

struct AvatarTarget {
    Vec3 position;      ///< relative to the root, in the root's frame
    Quat rotation;
    bool tracked = false;
};

struct AvatarSnapshot {
    enum Target : std::uint8_t { Head, LeftHand, RightHand, Hip, LeftFoot, RightFoot, kTargets };
    std::uint16_t tick = 0;          ///< sender's tick (wraps); AvatarSnapshotBuffer::tickRate per second
    std::uint8_t trackingType = 3;   ///< 3 head + hands, 4 + hip, 6 + feet (full body); 0..7
    Vec3 rootPosition, velocity;
    Quat rootRotation;
    std::array<AvatarTarget, kTargets> targets{};
    bool hasParameters = false;      ///< the block follows (send when AvatarParameters::Version moved, or always)
};

/// Root positions are within +-1024 m of `origin` (both sides agree on it: a shard / room origin).
void WriteSnapshot(BitWriter& w, const AvatarSnapshot& s, const AvatarParameters* params, Vec3 origin);
bool ReadSnapshot(BitReader& r, AvatarSnapshot& s, AvatarParameters* params, Vec3 origin);

/// Seconds between snapshots for an avatar `distance` metres from the viewer (near / mid / far tiers).
float AvatarSendInterval(float distance, float nearDistance = 8, float midDistance = 25);

class AvatarSnapshotBuffer {
public:
    float tickRate = 60;      ///< the sender's ticks per second
    float delay = 0.3f;       ///< playback behind the newest snapshot (3x a 10 Hz send interval)
    float maxExtrapolate = 0.25f;
    /// `now`: the receiver's clock in seconds when it arrived. Late / duplicate snapshots are dropped.
    void Push(const AvatarSnapshot& s, double now);
    /// The avatar as it should be shown at receiver time `now`; false before anything arrived.
    bool Sample(double now, AvatarSnapshot& out) const;
    std::size_t Size() const { return m_snaps.size(); }

private:
    struct Entry { double senderTime; AvatarSnapshot s; };
    std::deque<Entry> m_snaps;
    double m_offset = 0;      ///< receiver time - sender time (the smallest seen: least delayed packet)
    double m_applied = 0, m_appliedAt = 0; ///< the offset playback uses, easing towards m_offset
    bool m_haveOffset = false;
    double AppliedOffset(double now) const;
    std::int64_t m_ticks = 0; ///< unwrapped tick of the newest
};

// ---- OSC -------------------------------------------------------------------------------------------------------

struct OscMessage {
    using Arg = std::variant<std::int32_t, float, std::string, bool>;
    std::string address;
    std::vector<Arg> args;
};
/// One message as an OSC packet (address, ",ifsTF" type tags, 4-byte aligned big-endian arguments).
std::vector<std::byte> EncodeOsc(const OscMessage& m);
/// A packet (a message or a #bundle, nested) into its messages; false if malformed.
bool DecodeOsc(std::span<const std::byte> packet, std::vector<OscMessage>& out);

class IDatagramSocket;
struct NetAddress;

/// OSC over UDP for avatar parameters: messages to /avatar/parameters/<Name> set that parameter; Publish sends the
/// parameters that changed since the last Publish (and anything else via Send). Native only (no UDP on the web).
class OscBus {
public:
    OscBus();
    ~OscBus();
    /// Listens on `inPort` (0: any) and sends to `out` ("127.0.0.1:9001"); false if the port is taken or out is bad.
    bool Open(std::uint16_t inPort, std::string_view out);
    std::uint16_t LocalPort() const;
    /// Reads what arrived: parameter messages go into `params` (if given), every message to onMessage.
    void Poll(AvatarParameters* params);
    void Publish(const AvatarParameters& params);
    void Send(const OscMessage& m);
    std::function<void(const OscMessage&)> onMessage;

private:
    std::unique_ptr<IDatagramSocket> m_socket;
    std::unique_ptr<NetAddress> m_out;
    std::vector<float> m_sent; ///< last published values (NaN: never)
};

} // namespace macro::net
