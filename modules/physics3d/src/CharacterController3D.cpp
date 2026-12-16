#include "macro/physics3d/CharacterController3D.hpp"

#include <algorithm>
#include <cmath>

namespace macro {

namespace {
constexpr float kSlop = 0.005f; // (Box3D's linear slop: keeps the mover a hair off surfaces, no jitter)
constexpr Vec3 kUp{0, 1, 0};
float Len(Vec3 v) { return std::sqrt(Dot(v, v)); }
Vec3 Flat(Vec3 v) { return {v.x, 0, v.z}; }
Vec3 Towards(Vec3 v, Vec3 target, float step) {
    const Vec3 d = target - v;
    const float l = Len(d);
    return l <= step || l < 1e-6f ? target : v + d * (step / l);
}
} // namespace

Vec3 SolveMoverPlanes(Vec3 target, std::span<MoverPlane3D> planes) {
    for (MoverPlane3D& p : planes) { p.push = 0; }
    Vec3 delta = target;
    for (int iteration = 0; iteration < 20; ++iteration) {
        float total = 0;
        for (MoverPlane3D& p : planes) {
            const float separation = Dot(p.normal, delta) - p.offset + kSlop;
            const float before = p.push;
            p.push = std::clamp(p.push - separation, 0.0f, p.pushLimit);
            const float push = p.push - before;
            delta = delta + p.normal * push;
            total += std::fabs(push);
        }
        if (total < kSlop) { break; }
    }
    return delta;
}

Vec3 ClipMoverVelocity(Vec3 v, std::span<const MoverPlane3D> planes) {
    for (const MoverPlane3D& p : planes) {
        if (p.push > 0 && p.clip) { v = v - p.normal * std::min(0.0f, Dot(v, p.normal)); }
    }
    return v;
}

CharacterController3D::CharacterController3D(IPhysicsWorld3D& world, const CharacterDesc3D& desc, Vec3 feet) : m_world(&world), m_desc(desc), m_feet(feet) {}

MoverCapsule3D CharacterController3D::Capsule() const { // relative to the feet
    const float r = m_desc.radius;
    return {{0, r, 0}, {0, std::max(r, m_desc.height - r), 0}, r};
}

bool CharacterController3D::ProbeGround(float reach, float& distance, Vec3& normal, BodyId& body, float* surfaceY) const {
    const float f = m_world->CastMover(m_feet, Capsule(), kUp * -reach, m_desc.filter);
    if (f >= 1.0f) { return false; }
    distance = f * reach;
    // the surface under the capsule's centre: its normal and body (at a ledge the ray can miss: flat ground then)
    const Vec3 from = m_feet + kUp * m_desc.radius;
    if (const auto hit = m_world->RayCast(from, kUp * -(m_desc.radius + reach + 0.1f), m_desc.filter)) {
        normal = hit->normal, body = hit->body;
        if (surfaceY) { *surfaceY = hit->point.y; }
    } else {
        normal = kUp, body = {};
        if (surfaceY) { *surfaceY = -3.0e38f; }
    }
    return true;
}

Vec3 CharacterController3D::Slide(Vec3 delta, bool) {
    const float cosMax = std::cos(m_desc.maxSlopeDegrees * 0.017453293f);
    const Vec3 start = m_feet;
    Vec3 target = m_feet + delta;
    for (int iteration = 0; iteration < 5; ++iteration) {
        m_planes.clear();
        m_world->CollideMover(m_feet, Capsule(), m_desc.filter, m_planes);
        for (MoverPlane3D& p : m_planes) {
            const float up = Dot(p.normal, kUp);
            if (up > 0.0f && up < cosMax) { // too steep to walk: a wall (pushes sideways, never up) - gravity slides you off it
                const Vec3 h = Flat(p.normal);
                const float hl = std::max(Len(h), 0.1f);
                p.normal = h * (1.0f / hl), p.offset /= hl;
            }
            if (m_desc.pushStrength > 0 && p.body.value && m_world->GetMass(p.body) > 0) { p.pushLimit = 0.02f, p.clip = false; } // soft: we push it instead
        }
        const Vec3 move = SolveMoverPlanes(target - m_feet, m_planes);
        const float f = m_world->CastMover(m_feet, Capsule(), move, m_desc.filter);
        const Vec3 step = move * f;
        m_feet = m_feet + step;
        if (Dot(step, step) < 1e-4f) { break; }
    }
    m_velocity = ClipMoverVelocity(m_velocity, m_planes);
    for (const MoverPlane3D& p : m_planes) { // shove dynamic bodies we lean on
        if (!p.body.value || p.clip || m_desc.pushStrength <= 0) { continue; }
        const float into = -Dot(m_velocity, p.normal);
        const float mass = m_world->GetMass(p.body);
        if (into > 0 && mass > 0) { m_world->ApplyLinearImpulseToCenter(p.body, p.normal * (-into * std::min(mass, m_desc.mass) * m_desc.pushStrength * 0.25f)); }
    }
    return m_feet - start;
}

void CharacterController3D::Update(const CharacterInput3D& input, float dt) {
    if (dt <= 0) { return; }
    const CharacterDesc3D& d = m_desc;
    m_jumped = m_landed = false;
    m_coyote = m_grounded ? d.coyoteTime : m_coyote - dt;
    m_buffer = input.jumpPressed ? d.jumpBuffer : m_buffer - dt;

    // horizontal: accelerate towards the wish velocity (decelerate faster when letting go)
    Vec3 wish = Flat(input.move);
    if (const float l = Len(wish); l > 1) { wish = wish * (1 / l); }
    const Vec3 targetH = wish * d.walkSpeed;
    const float accel = m_grounded ? (Dot(wish, wish) > 1e-4f ? d.groundAcceleration : d.groundDeceleration) : d.airAcceleration;
    const Vec3 h = Towards(Flat(m_velocity), targetH, accel * dt);
    float vy = m_velocity.y;

    // jump (coyote time + buffer), variable height, gravity
    if (m_buffer > 0 && m_coyote > 0) {
        vy = std::sqrt(2 * d.gravity * d.jumpHeight);
        m_buffer = m_coyote = 0, m_grounded = false, m_jumped = true, m_rising = true;
    }
    if (m_rising && !input.jumpHeld && vy > 0) { vy *= d.jumpCut, m_rising = false; }
    if (vy <= 0) { m_rising = false; }
    if (!m_grounded) { vy = std::max(vy - d.gravity * (vy < 0 ? d.fallGravityScale : 1.0f) * dt, -d.maxFallSpeed); }
    else if (!m_jumped) { vy = 0; }
    m_velocity = {h.x, vy, h.z};

    // carried by the ground (moving platforms)
    Vec3 carry{};
    if (m_grounded && m_ground.value && m_world->IsValid(m_ground)) { carry = m_world->GetLinearVelocity(m_ground); }

    const bool wasGrounded = m_grounded;
    const Vec3 delta = (m_velocity + carry) * dt;
    const Vec3 before = m_feet;
    const Vec3 done = Slide(delta, m_grounded);

    // step up: walking into something low - lift, move, put down, keep it if it got further
    const Vec3 wantH = Flat(delta), doneH = Flat(done);
    if (wasGrounded && !m_jumped && Dot(wantH, wantH) > 1e-8f && Dot(doneH, doneH) < 0.5f * Dot(wantH, wantH)) {
        const Vec3 saved = m_feet, savedV = m_velocity;
        const float up = m_world->CastMover(m_feet, Capsule(), kUp * d.stepHeight, d.filter) * d.stepHeight;
        m_feet = m_feet + kUp * up;
        const Vec3 rest = wantH - doneH;
        m_feet = m_feet + rest * m_world->CastMover(m_feet, Capsule(), rest, d.filter);
        float dist = 0;
        Vec3 n{};
        BodyId b{};
        // landed: the capsule comes down higher than before, and just ahead of it (where the leading edge of the
        // capsule is) there is walkable ground within the step height - not a corner it would hang on
        bool landed = ProbeGround(up + kSlop * 4, dist, n, b) && m_feet.y - dist > saved.y + 0.005f;
        if (landed) {
            const Vec3 dir = rest * (1.0f / std::max(Len(rest), 1e-6f));
            const auto front = m_world->RayCast(m_feet + kUp * up + dir * (d.radius * 0.9f), kUp * -(up + d.stepHeight + 0.1f), d.filter);
            landed = front && front->point.y > saved.y + 0.01f && front->point.y <= saved.y + d.stepHeight + 0.01f &&
                     Dot(front->normal, kUp) >= std::cos(d.maxSlopeDegrees * 0.017453293f);
        }
        if (landed && Dot(Flat(m_feet - saved), Flat(m_feet - saved)) > Dot(doneH, doneH) * 0.25f + 1e-8f) {
            m_feet = m_feet - kUp * std::max(0.0f, dist - kSlop), m_velocity = savedV;
        } else {
            m_feet = saved, m_velocity = savedV;
        }
    }

    // ground: snap down while walking (not after a jump), then decide grounded from the surface's slope
    float dist = 0;
    Vec3 normal{};
    BodyId body{};
    const float reach = (wasGrounded && !m_jumped && m_velocity.y <= 0) ? d.snapDistance : kSlop * 4;
    const float cosMax = std::cos(d.maxSlopeDegrees * 0.017453293f);
    if (m_velocity.y <= 0.01f && ProbeGround(reach, dist, normal, body) && Dot(normal, kUp) >= cosMax) {
        m_feet = m_feet - kUp * std::max(0.0f, dist - kSlop);
        m_grounded = true, m_groundNormal = normal, m_ground = body;
        if (m_velocity.y < 0) { m_velocity.y = 0; }
    } else {
        m_grounded = false, m_ground = {}, m_groundNormal = kUp;
    }
    m_landed = m_grounded && !wasGrounded;
    (void)before;
}

} // namespace macro
