#pragma once
// Animation retargeting: plays a pose of one humanoid skeleton on another with different proportions, bone names and
// rest orientations (a Mixamo clip on a VRM avatar, an adult's walk on a child).
//
//   1. bones are matched by humanoid role (HumanoidRig::Detect), then by name with rig prefixes stripped (fingers,
//      twist bones, props)
//   2. each matched bone takes the source's rotation *relative to its rest pose*, in model space, applied on top of
//      the target's own rest pose: rest orientations and bone axis conventions may differ freely
//   3. the hips' movement is scaled by the ratio of hip heights (a shorter character takes shorter steps)
//   4. bone lengths stay the target's (only rotations and the hips' translation change)
//   5. foot contacts: where the source's foot is planted (low and slow), the target's foot is locked where it landed
//      and the leg is solved to it (two-bone IK), so feet do not slide when the legs' proportions differ
//
// Works on Pose (local transforms per bone); plain core code.

#include <array>
#include <vector>

#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

class Retargeter {
public:
    struct Settings {
        bool fixFeet = true;
        float contactHeight = 0.04f;  ///< metres (source, x its hip-height scale) above the rest ankle height
        float contactSpeed = 0.3f;    ///< metres per second (source): faster is a moving foot
        float releaseSeconds = 0.12f; ///< a lock blends out over this long when the contact ends
        Vec3 up{0, 1, 0};
    };
    Settings settings;

    /// Matches the skeletons; false when either lacks hips (nothing sensible to do).
    bool Bind(const Skeleton& source, const Skeleton& target);
    /// `source` (a pose of the source skeleton) onto `target` (resized to the target skeleton). dt: seconds since the
    /// previous call, for the foot-contact speeds (0 on a jump cut: contacts start over).
    void Apply(const Pose& source, Pose& target, float dt);

    const std::vector<int>& Map() const noexcept { return m_map; } ///< target bone -> source bone, -1 = unmatched
    float Scale() const noexcept { return m_scale; }               ///< target hip height / source hip height
    bool Contact(int side) const { return m_foot[std::size_t(side)].contact; }
    void Reset() { m_foot = {}; }

private:
    struct Foot {
        bool contact = false;
        float weight = 0;     ///< lock weight (1 while planted, fades after)
        Vec3 lock{};          ///< target model space
        Vec3 lastSource{};
        bool hasLast = false;
    };
    const Skeleton* m_source = nullptr;
    const Skeleton* m_target = nullptr;
    HumanoidRig m_srcRig, m_dstRig;
    std::vector<int> m_map;
    std::vector<Quat> m_srcRest, m_dstRest; ///< rest rotations in model space
    Vec3 m_srcHipsRest{}, m_dstHipsRest{};
    std::array<float, 2> m_srcAnkle{};
    float m_scale = 1;
    std::array<Foot, 2> m_foot{};
    std::vector<Mat4> m_srcMats, m_dstMats; ///< scratch
    std::vector<Quat> m_posed;
};

} // namespace macro::anim
