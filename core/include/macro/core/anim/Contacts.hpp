#pragma once
// Contacts (report E item 5): touch between avatars and the world, as animation parameters. Senders and receivers
// are spheres or capsules with string tags; a receiver whose tags meet a sender's writes a parameter:
//
//   Constant   1 while touching, 0 otherwise                     (a boop on the nose holds a smile)
//   OnEnter    a trigger the frame a touch starts                (a high five plays a clap once)
//   Proximity  0 at the receiver's edge .. 1 at its centre line  (a hand near the head drives a lean)
//
// Self / others filters stop an avatar triggering its own receivers (or require it). StandardContacts makes the
// usual set from a humanoid rig (head, torso, hands, feet) so every avatar is touchable without authoring. Pairs are
// culled by bounding spheres first; this is the local evaluation - remote avatars' shapes come from their synced
// pose. World space, metres.

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "macro/core/anim/AnimGraph.hpp"
#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

struct ContactShape {
    Vec3 a, b;          ///< a sphere at `a` (b == a), or a capsule from a to b
    float radius = 0.05f;
};

struct ContactSender {
    ContactShape shape;
    std::vector<std::string> tags;   ///< case-sensitive ("Hand", "HandL", "Head", ...)
    std::uint32_t owner = 0;         ///< avatar id (0 = the world)
    Vec3 velocity;                   ///< for the receiver's relative velocity
    bool enabled = true;
};

struct ContactReceiver {
    enum class Mode : std::uint8_t { Constant, OnEnter, Proximity };
    ContactShape shape;
    std::vector<std::string> tags;   ///< any shared tag is a match
    std::uint32_t owner = 0;
    std::string param;               ///< written into the owner's Params
    Mode mode = Mode::Constant;
    bool allowSelf = false, allowOthers = true;
    bool enabled = true;
};

class ContactSystem {
public:
    struct State {
        bool touching = false;
        float proximity = 0;     ///< 0..1 (deepest sender)
        int sender = -1;         ///< the deepest touching sender
        Vec3 relativeVelocity;   ///< sender velocity (receivers do not move in this model: the game passes deltas)
    };
    int AddSender(ContactSender s) { m_senders.push_back(std::move(s)); return int(m_senders.size()) - 1; }
    int AddReceiver(ContactReceiver r) { m_receivers.push_back(std::move(r)), m_states.emplace_back(); return int(m_receivers.size()) - 1; }
    ContactSender& Sender(int i) { return m_senders[std::size_t(i)]; }
    ContactReceiver& Receiver(int i) { return m_receivers[std::size_t(i)]; }
    void RemoveOwner(std::uint32_t owner); ///< an avatar left
    /// Tests every receiver against every matching sender and writes the parameters (`params(owner)` may return
    /// null to skip an owner).
    void Update(const std::function<Params*(std::uint32_t owner)>& params);
    std::span<const State> States() const { return m_states; }
    std::uint32_t PairsTested() const { return m_pairs; } ///< shape tests after the bounding-sphere cull

private:
    std::vector<ContactSender> m_senders;
    std::vector<ContactReceiver> m_receivers;
    std::vector<State> m_states;
    std::uint32_t m_pairs = 0;
};

/// Closest distance between two shapes' core segments (subtract the radii for the gap).
float SegmentDistance(Vec3 a0, Vec3 a1, Vec3 b0, Vec3 b1);

/// The usual avatar senders from a posed rig: "Head", "Torso", "Hand"+"HandL"/"HandR", "Foot"+"FootL"/"FootR"
/// (sizes scale with the body). Ids of the added senders are returned in that order (absent bones skipped).
std::vector<int> StandardContacts(ContactSystem& contacts, const PoseEditor& pose, const HumanoidRig& rig, std::uint32_t owner, float scale = 1.0f);

} // namespace macro::anim
