#pragma once
// Camera rigs: each takes the things it follows and the frame time and gives a pose (position, rotation, field of
// view) for a Camera3D / Camera2D. First person (head bob, lean, aim-down-sights, landing dip), third person (spring
// arm that collides, shoulder swap, lock-on), top-down / isometric follow (dead zone, look-ahead), 2D side-scroller
// (dead-zone window, look-ahead, platform snapping, level bounds), orbit / RTS, a spline rail, group framing, and
// trauma-based shake. Every rig honours a motion-comfort scale (accessibility: less bob, sway and shake).

#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::cam {

struct Pose {
    Vec3 position{};
    Quat rotation{};    ///< identity looks down -Z
    float fovY = 1.0f;  ///< radians
};

/// Rotation that looks along `direction` (up stays up; straight up / down keeps a level yaw).
Quat LookRotation(Vec3 direction);
/// Critically damped smoothing towards a target (Game Programming Gems 4): `smoothTime` ~ seconds to get there.
float SmoothDamp(float current, float target, float& velocity, float smoothTime, float dt);
Vec3 SmoothDamp(Vec3 current, Vec3 target, Vec3& velocity, float smoothTime, float dt);
Vec2 SmoothDamp(Vec2 current, Vec2 target, Vec2& velocity, float smoothTime, float dt);
/// Angle smoothing that takes the short way round (radians).
float SmoothDampAngle(float current, float target, float& velocity, float smoothTime, float dt);

/// Motion comfort (accessibility): 1 = full effects, 0 = no bob / sway / shake / lean roll.
struct Comfort { float motion = 1.0f; float shake = 1.0f; };

// --- shake ------------------------------------------------------------------------------------------------------------
/// Squirrel Eiserloh's trauma shake: add trauma on hits, the shake is trauma^2, it decays, smooth noise drives it.
class Shake {
public:
    float decay = 1.2f;                       ///< trauma lost per second
    float maxAngle = 0.08f, maxOffset = 0.15f;///< radians / metres at full trauma
    float frequency = 18.0f;                  ///< noise speed
    void Add(float trauma) { m_trauma = std::min(1.0f, m_trauma + trauma); }
    float Trauma() const { return m_trauma; }
    void Update(float dt);
    /// The pose shaken (rotation then a small offset in the camera's frame).
    Pose Apply(const Pose& pose, const Comfort& comfort = {}) const;

private:
    float m_trauma = 0.0f, m_time = 0.0f;
};

// --- first person -----------------------------------------------------------------------------------------------------
class FirstPersonRig {
public:
    float yaw = 0.0f, pitch = 0.0f;   ///< radians (pitch clamped to +-maxPitch)
    float maxPitch = 1.5f;
    float eyeHeight = 1.65f;
    float fov = 1.2f, aimFov = 0.7f;  ///< hip / aim-down-sights field of view
    float bobAmount = 0.04f, bobStride = 1.8f; ///< metres of bob; metres per step cycle
    float leanAngle = 0.25f, leanOffset = 0.35f;
    /// Mouse / stick look in radians.
    void Look(float dYaw, float dPitch);
    /// body: feet position; speed: ground speed (m/s); grounded: on the floor; lean: -1 left .. 1 right; aim: 0..1.
    Pose Update(Vec3 body, float speed, bool grounded, float lean, float aim, float dt, const Comfort& comfort = {});

private:
    float m_phase = 0.0f, m_lean = 0.0f, m_leanVel = 0.0f, m_aim = 0.0f, m_aimVel = 0.0f;
    float m_dip = 0.0f, m_dipVel = 0.0f, m_bobScale = 0.0f;
    bool m_wasGrounded = true;
};

// --- third person -----------------------------------------------------------------------------------------------------
/// Sphere cast from `from` to `to` with `radius`: the fraction 0..1 of the way that is free (1 = nothing hit).
using SphereCast = std::function<float(Vec3 from, Vec3 to, float radius)>;

class ThirdPersonRig {
public:
    float yaw = 0.0f, pitch = -0.25f, minPitch = -1.2f, maxPitch = 1.0f;
    float distance = 4.0f, minDistance = 0.6f;
    Vec3 pivotOffset{0, 1.6f, 0};   ///< from the character's feet to the point the camera orbits
    float shoulder = 0.6f;          ///< sideways offset (negative = left shoulder)
    float probeRadius = 0.25f;
    float followTime = 0.08f;       ///< pivot lag (seconds)
    float recoverTime = 0.35f;      ///< how slowly the arm extends back after a collision (pulls in at once)
    float fov = 1.1f;
    void Look(float dYaw, float dPitch);
    void SwapShoulder() { shoulder = -shoulder; }
    /// target: character feet; lockOn (optional): keeps both in view, the camera turning towards the target.
    Pose Update(Vec3 target, float dt, const SphereCast& cast = {}, const Vec3* lockOn = nullptr);
    float ArmLength() const { return m_arm; }

private:
    Vec3 m_pivot{}, m_pivotVel{};
    float m_arm = -1.0f, m_armVel = 0.0f, m_shoulder = 0.0f, m_shoulderVel = 0.0f, m_yawVel = 0.0f;
    bool m_started = false;
};

// --- top-down / isometric ---------------------------------------------------------------------------------------------
class TopDownRig {
public:
    float height = 14.0f;         ///< above the target
    float pitch = -1.0f;          ///< radians looking down (-pi/2 = straight down; ~-0.6 with yaw pi/4 = isometric-ish)
    float yaw = 0.0f;
    float deadZone = 0.75f;       ///< metres the target may wander before the camera follows
    float lookAhead = 0.6f;       ///< seconds of velocity to lead by
    float followTime = 0.25f;
    float fov = 0.8f;
    bool orthographic = false;    ///< (the caller sets Camera3D::orthographic; position math is the same)
    Pose Update(Vec3 target, Vec3 velocity, float dt);
    Vec3 Focus() const { return m_focus; }

private:
    Vec3 m_focus{}, m_focusVel{}, m_lead{}, m_leadVel{};
    bool m_started = false;
};

// --- 2D side-scroller -------------------------------------------------------------------------------------------------
class SideScrollerRig {
public:
    Vec2 window{1.5f, 1.0f};      ///< dead-zone half size (metres): no camera motion while the player stays inside
    float lookAhead = 2.0f;       ///< metres ahead in the facing direction
    float lookAheadTime = 0.5f;
    float followTime = 0.15f;
    bool snapToPlatforms = true;  ///< vertical follow only when grounded (or far outside the window)
    Rect bounds{{-1e9f, -1e9f}, {1e9f, 1e9f}}; ///< level limits for the camera centre
    Vec2 Update(Vec2 player, int facing, bool grounded, float dt, Vec2 viewHalfExtent = {0, 0});
    Vec2 Centre() const { return m_centre; }

private:
    Vec2 m_centre{}, m_target{}, m_vel{};
    float m_ahead = 0.0f, m_aheadVel = 0.0f;
    bool m_started = false;
};

// --- orbit / RTS ------------------------------------------------------------------------------------------------------
class OrbitRig {
public:
    Vec3 target{};
    float yaw = 0.6f, pitch = -0.6f, distance = 12.0f, minDistance = 2.0f, maxDistance = 120.0f;
    float smoothTime = 0.12f;
    float fov = 0.9f;
    void Orbit(float dYaw, float dPitch);
    void Zoom(float notches);          ///< + = closer (10% a notch)
    void Pan(Vec2 screenDelta);        ///< metres in the camera's ground plane (RTS: drag / edge scroll / WASD)
    Pose Update(float dt);

private:
    Vec3 m_target{}, m_targetVel{};
    float m_distance = -1.0f, m_distanceVel = 0.0f;
};

// --- rail -------------------------------------------------------------------------------------------------------------
class RailRig {
public:
    std::vector<Vec3> points;          ///< a Catmull-Rom spline through these
    float followTime = 0.3f;
    float fov = 1.0f;
    Vec3 PointAt(float t) const;       ///< t in 0..1 along the points
    float Closest(Vec3 p) const;       ///< t of the rail point nearest to p
    /// Rides the rail to the point nearest the target (smoothed) and looks at it.
    Pose Update(Vec3 target, float dt);

private:
    float m_t = -1.0f, m_tVel = 0.0f;
};

// --- framing ----------------------------------------------------------------------------------------------------------
/// Centre and camera distance that fit every point (with `margin` metres around them) in a view with fovY / aspect,
/// looking along `direction`.
struct Framing { Vec3 centre{}; float distance = 0.0f; };
Framing FrameGroup(std::span<const Vec3> points, Vec3 direction, float fovY, float aspect, float margin = 1.0f);

} // namespace macro::cam
