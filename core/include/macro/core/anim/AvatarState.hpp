#pragma once
// Built-in avatar parameters (report E item 8): what the player's tracking and movement are doing, written into the
// animation graph's Params every frame so graphs pick fallbacks - procedural legs when the feet are not tracked,
// an AFK pose when the headset is off, seated states, locomotion blend spaces from local velocity:
//
//   TrackingType  1 head only, 3 head + hands, 4 + hip, 6 + hip + feet (full body)
//   AFK           headset off (after afkDelay), or no head movement for afkStillSeconds (0 = off)
//   Seated, Grounded, InStation   as the game reports them
//   VelocityX / VelocityY / VelocityZ   root-local metres per second (x right, z forward), VelocityMagnitude
//   AngularY      turn rate, radians per second (positive left)
//   Upright       head height over the calibrated standing eye height (crouch / prone below ~0.65 / 0.4)

#include <array>

#include "macro/core/anim/AnimGraph.hpp"

namespace macro::anim {

struct AvatarStateInput {
    bool hmdPresent = true;           ///< the runtime's user-presence / proximity sensor
    Vec3 headPosition;                ///< world (relative to the floor: y = height)
    std::array<bool, 2> handsTracked{};
    bool hipTracked = false;
    std::array<bool, 2> feetTracked{};
    Vec3 velocity;                    ///< root, world
    float yaw = 0;                    ///< root facing about +y (0 = -z, positive left)
    bool grounded = true, seated = false, inStation = false;
    float dt = 1.0f / 90.0f;
};

class AvatarState {
public:
    float afkDelay = 1.0f;            ///< headset off this long = AFK (taking it off briefly to adjust is not)
    float afkStillSeconds = 0;        ///< also AFK after this long without head movement (0 = off)
    float stillDistance = 0.01f;      ///< head moving less than this (metres) counts as still
    float standingEyeHeight = 1.6f;   ///< calibration (BodyMetrics / the player's measured height)
    void Update(const AvatarStateInput& in, Params& out);
    int TrackingType() const { return m_type; }
    bool Afk() const { return m_afk; }

private:
    int m_type = 1;
    bool m_afk = false, m_haveYaw = false;
    float m_offFor = 0, m_stillFor = 0, m_lastYaw = 0;
    Vec3 m_anchor;                    ///< where the head was when it last moved
};

} // namespace macro::anim
