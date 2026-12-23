#include "macro/core/anim/AvatarState.hpp"

#include <algorithm>
#include <cmath>

namespace macro::anim {

void AvatarState::Update(const AvatarStateInput& in, Params& out) {
    const bool hands = in.handsTracked[0] && in.handsTracked[1];
    m_type = !hands ? 1 : !in.hipTracked ? 3 : (in.feetTracked[0] && in.feetTracked[1]) ? 6 : 4;
    m_offFor = in.hmdPresent ? 0.0f : m_offFor + in.dt;
    if ((in.headPosition - m_anchor).Length() > stillDistance) { m_anchor = in.headPosition, m_stillFor = 0; }
    else { m_stillFor += in.dt; }
    m_afk = m_offFor >= afkDelay || (afkStillSeconds > 0 && m_stillFor >= afkStillSeconds);
    // root-local velocity: x right, z forward (facing yaw 0 = -z)
    const float s = std::sin(in.yaw), c = std::cos(in.yaw);
    const Vec3 forward{-s, 0, -c}, right{c, 0, -s};
    float angular = 0;
    if (m_haveYaw && in.dt > 0) {
        float d = in.yaw - m_lastYaw;
        while (d > 3.14159265f) { d -= 6.2831853f; }
        while (d < -3.14159265f) { d += 6.2831853f; }
        angular = d / in.dt;
    }
    m_lastYaw = in.yaw, m_haveYaw = true;
    out.SetFloat("TrackingType", float(m_type));
    out.SetBool("AFK", m_afk);
    out.SetBool("Seated", in.seated), out.SetBool("Grounded", in.grounded), out.SetBool("InStation", in.inStation);
    out.SetFloat("VelocityX", Dot(in.velocity, right)), out.SetFloat("VelocityY", in.velocity.y), out.SetFloat("VelocityZ", Dot(in.velocity, forward));
    out.SetFloat("VelocityMagnitude", in.velocity.Length());
    out.SetFloat("AngularY", angular);
    out.SetFloat("Upright", std::clamp(in.headPosition.y / std::max(standingEyeHeight, 0.1f), 0.0f, 1.5f));
}

} // namespace macro::anim
