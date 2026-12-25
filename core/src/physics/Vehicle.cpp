#include "macro/core/physics/Vehicle.hpp"

#include <algorithm>
#include <cmath>

namespace macro::vehicle {
namespace {
constexpr float kRpmPerRadS = 60.0f / (2.0f * 3.14159265f);
Vec3 Rotate(const Quat& q, Vec3 v) { return q.Rotate(v); }
} // namespace

float Pacejka::Eval(float x) const {
    const float bx = B * x;
    return D * std::sin(C * std::atan(bx - E * (bx - std::atan(bx))));
}

float Pacejka::PeakSlip() const {
    float best = 0.0f, bestF = 0.0f;
    for (int i = 1; i <= 400; ++i) {
        const float s = float(i) * 0.0025f, f = Eval(s);
        if (f > bestF) { bestF = f, best = s; }
    }
    return best;
}

float EngineDesc::Torque(float rpm) const {
    if (torqueCurve.empty()) { return 0.0f; }
    if (rpm <= torqueCurve.front().first) { return torqueCurve.front().second; }
    for (std::size_t i = 1; i < torqueCurve.size(); ++i) {
        if (rpm <= torqueCurve[i].first) {
            const auto& [r0, t0] = torqueCurve[i - 1];
            const auto& [r1, t1] = torqueCurve[i];
            return t0 + (t1 - t0) * (rpm - r0) / std::max(r1 - r0, 1.0f);
        }
    }
    return torqueCurve.back().second;
}

VehicleDesc VehicleDesc::Sedan() {
    VehicleDesc d;
    const float x = 0.775f, z = 1.3f, y = -0.1f;
    for (int i = 0; i < 4; ++i) {
        WheelDesc w;
        const bool front = i < 2, left = (i % 2) == 0;
        w.mount = {left ? -x : x, y, front ? -z : z};
        w.steered = front, w.driven = !front, w.handbrake = !front, w.axle = front ? 0 : 1, w.left = left;
        if (front) { w.stiffness = 42000.0f; }
        d.wheels.push_back(w);
    }
    return d;
}

Vehicle::Vehicle(VehicleDesc desc) : m_desc(std::move(desc)), m_wheels(m_desc.wheels.size()) { m_rpm = m_desc.engine.idleRpm; }

void Vehicle::SetRolling(float speed) {
    for (std::size_t i = 0; i < m_wheels.size(); ++i) { m_wheels[i].angularVelocity = speed / m_desc.wheels[i].tyre.radius; }
}

float Vehicle::GearRatio() const {
    if (m_shiftTimer > 0.0f || m_gear == 0) { return 0.0f; }
    const GearboxDesc& g = m_desc.gearbox;
    if (m_gear < 0) { return -g.reverse * g.finalDrive; }
    return g.ratios[std::size_t(std::min<int>(m_gear, int(g.ratios.size())) - 1)] * g.finalDrive;
}

Vehicle::Output Vehicle::Step(const BodyState& body, const Controls& c, float dt, const Raycast& ray) {
    Output out;
    if (dt <= 0.0f) { return out; }
    const Quat& q = body.rotation;
    const Vec3 up = Rotate(q, {0, 1, 0}), fwd = Rotate(q, {0, 0, -1}), right = Rotate(q, {1, 0, 0});
    m_speed = Dot(body.velocity, fwd);
    // steering: rate-limited, less lock at speed
    const float lock = m_desc.maxSteer / (1.0f + std::fabs(m_speed) / 25.0f);
    const float target = std::clamp(c.steer, -1.0f, 1.0f) * lock;
    m_steer += std::clamp(target - m_steer, -m_desc.steerSpeed * dt, m_desc.steerSpeed * dt);
    // gearbox
    const GearboxDesc& gb = m_desc.gearbox;
    const int top = int(gb.ratios.size());
    if (m_shiftTimer > 0.0f) { m_shiftTimer = std::max(0.0f, m_shiftTimer - dt); }
    auto shiftTo = [&](int g) { if (g != m_gear) { m_gear = g, m_shiftTimer = gb.shiftTime; } };
    if (gb.automatic) {
        if (c.reverse && m_speed < 1.0f && m_gear >= 0) { shiftTo(-1); }
        else if (!c.reverse && m_gear < 0 && m_speed > -1.0f) { shiftTo(1); }
        else if (m_gear >= 1 && m_shiftTimer <= 0.0f) {
            // decide on road speed, not wheel speed: wheelspin must not run the box up through the gears
            float radius = 0.33f;
            for (const WheelDesc& w : m_desc.wheels) { if (w.driven) { radius = w.tyre.radius; } }
            const float roadRpm = std::fabs(m_speed) / radius * GearRatio() * kRpmPerRadS;
            const float lower = m_gear > 1 ? roadRpm * gb.ratios[std::size_t(m_gear - 2)] / gb.ratios[std::size_t(m_gear - 1)] : 0.0f;
            if (roadRpm > gb.upRpm && m_gear < top) { shiftTo(m_gear + 1); }
            else if (roadRpm < gb.downRpm && m_gear > 1 && lower < gb.upRpm * 0.9f) { shiftTo(m_gear - 1); }
        }
    } else if (c.shift != 0) {
        shiftTo(std::clamp(m_gear + c.shift, -1, top));
    }
    // suspension: one ray per wheel per step
    const std::size_t n = m_wheels.size();
    std::vector<float> spring(n, 0.0f);
    std::vector<Vec3> fwdW(n), sideW(n), normal(n);
    std::vector<float> grip(n, 1.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const WheelDesc& wd = m_desc.wheels[i];
        WheelState& ws = m_wheels[i];
        const Vec3 mount = body.position + Rotate(q, wd.mount);
        Ground hit;
        const float reach = wd.restLength + wd.tyre.radius;
        const bool contact = ray && ray(mount, up * -1.0f, reach, hit);
        const float before = ws.compression;
        ws.contact = contact;
        ws.steer = wd.steered ? m_steer : 0.0f;
        if (!contact) { ws.compression = 0.0f, ws.load = 0.0f; continue; }
        ws.compression = std::clamp(reach - hit.distance, 0.0f, wd.travel);
        const float rate = (ws.compression - before) / dt;
        float f = wd.stiffness * ws.compression + (rate > 0 ? wd.bumpDamping : wd.reboundDamping) * rate;
        if (reach - hit.distance > wd.travel) { f += (reach - hit.distance - wd.travel) * wd.stiffness * 10.0f; } // (bump stop)
        spring[i] = std::max(0.0f, f);
        ws.contactPoint = mount + up * -hit.distance;
        normal[i] = hit.normal, grip[i] = hit.grip;
        Vec3 dir = fwd * std::cos(ws.steer) + right * std::sin(ws.steer);
        dir = (dir - hit.normal * Dot(dir, hit.normal)).Normalized();
        fwdW[i] = dir, sideW[i] = Cross(dir, hit.normal).Normalized();
    }
    // anti-roll bars: a compression difference across an axle moves load to the more compressed side
    for (int axle = 0; axle < 2; ++axle) {
        int l = -1, r = -1;
        for (std::size_t i = 0; i < n; ++i) { if (m_desc.wheels[i].axle == axle) { (m_desc.wheels[i].left ? l : r) = int(i); } }
        if (l < 0 || r < 0) { continue; }
        const float transfer = (m_wheels[std::size_t(l)].compression - m_wheels[std::size_t(r)].compression) * m_desc.antiRoll[std::size_t(axle)];
        if (m_wheels[std::size_t(l)].contact) { spring[std::size_t(l)] = std::max(0.0f, spring[std::size_t(l)] + transfer); }
        if (m_wheels[std::size_t(r)].contact) { spring[std::size_t(r)] = std::max(0.0f, spring[std::size_t(r)] - transfer); }
    }
    for (std::size_t i = 0; i < n; ++i) { m_wheels[i].load = spring[i]; }
    // tyres + drivetrain, in substeps (wheel spin is stiff)
    const int steps = std::max(1, substeps);
    const float h = dt / float(steps);
    std::vector<Vec3> tyreForce(n, Vec3{});
    int driven = 0;
    for (const WheelDesc& w : m_desc.wheels) { driven += w.driven ? 1 : 0; }
    const EngineDesc& eng = m_desc.engine;
    for (int s = 0; s < steps; ++s) {
        const float ratio = GearRatio();
        float avgW = 0.0f;
        for (std::size_t i = 0; i < n; ++i) { if (m_desc.wheels[i].driven) { avgW += m_wheels[i].angularVelocity; } }
        avgW = driven ? avgW / float(driven) : 0.0f;
        const float wheelRpm = std::fabs(avgW * ratio) * kRpmPerRadS;
        float engineTorque = 0.0f;
        bool locked = false;
        const float throttle = std::clamp(c.throttle, 0.0f, 1.0f);
        if (ratio == 0.0f) {
            m_rpm += ((eng.idleRpm + throttle * (eng.redlineRpm - eng.idleRpm)) - m_rpm) * std::min(1.0f, h * 4.0f);
        } else if (wheelRpm < eng.launchRpm && throttle > 0.0f) { // clutch slipping: the engine holds launch revs
            m_rpm = std::max(eng.idleRpm, eng.idleRpm + (eng.launchRpm - eng.idleRpm) * throttle);
            engineTorque = eng.Torque(m_rpm) * throttle;
        } else if (wheelRpm < eng.idleRpm) { // (rolling slower than idle with the clutch in: no drive)
            m_rpm = eng.idleRpm;
        } else {
            locked = true;
            m_rpm = wheelRpm;
            engineTorque = eng.Torque(m_rpm) * throttle - eng.engineBrake * (m_rpm / eng.redlineRpm) * (1.0f - throttle);
            if (m_rpm > eng.redlineRpm) { engineTorque = std::min(engineTorque, -eng.engineBrake); } // limiter
        }
        const float driveTorque = engineTorque * ratio * gb.efficiency;
        // per axle: split, then the differential shares it between left and right
        std::vector<float> wheelDrive(n, 0.0f);
        for (int axle = 0; axle < 2; ++axle) {
            int l = -1, r = -1, count = 0;
            for (std::size_t i = 0; i < n; ++i) {
                if (m_desc.wheels[i].axle != axle || !m_desc.wheels[i].driven) { continue; }
                (m_desc.wheels[i].left ? l : r) = int(i), ++count;
            }
            if (count == 0) { continue; }
            const bool frontDriven = axle == 0, rearDriven = axle == 1;
            bool otherAxle = false;
            for (const WheelDesc& w : m_desc.wheels) { otherAxle = otherAxle || (w.driven && w.axle != axle); }
            const float share = !otherAxle ? 1.0f : frontDriven ? m_desc.driveSplit : rearDriven ? 1.0f - m_desc.driveSplit : 0.0f;
            const float t = driveTorque * share;
            if (l < 0 || r < 0) { wheelDrive[std::size_t(l >= 0 ? l : r)] += t; continue; }
            float transfer = 0.0f; // torque moved from the faster wheel to the slower one
            const float dw = m_wheels[std::size_t(l)].angularVelocity - m_wheels[std::size_t(r)].angularVelocity;
            const Differential diff = m_desc.diffs[std::size_t(axle)];
            if (diff == Differential::LimitedSlip) {
                const float limit = std::fabs(t) * (m_desc.lsdBias - 1.0f) / (m_desc.lsdBias + 1.0f) + 50.0f;
                transfer = std::clamp(dw * 300.0f, -limit, limit);
            } else if (diff == Differential::Locked) {
                transfer = std::clamp(dw * m_desc.wheels[std::size_t(l)].tyre.inertia / h * 0.5f, -6000.0f, 6000.0f);
            }
            wheelDrive[std::size_t(l)] += t * 0.5f - transfer * 0.5f;
            wheelDrive[std::size_t(r)] += t * 0.5f + transfer * 0.5f;
        }
        for (std::size_t i = 0; i < n; ++i) {
            const WheelDesc& wd = m_desc.wheels[i];
            WheelState& ws = m_wheels[i];
            const TyreDesc& ty = wd.tyre;
            float fx = 0.0f, fy = 0.0f;
            if (ws.contact && ws.load > 0.0f) {
                const Vec3 r = ws.contactPoint - body.position;
                const Vec3 vc = body.velocity + Cross(body.angularVelocity, r);
                const float vLong = Dot(vc, fwdW[i]), vLat = Dot(vc, sideW[i]);
                const float mu = ty.mu * grip[i] * std::max(0.4f, 1.0f - ty.loadSensitivity * (ws.load / ty.nominalLoad - 1.0f));
                const float fz = ws.load;
                ws.slipRatio = std::clamp((ws.angularVelocity * ty.radius - vLong) / std::max(std::fabs(vLong), 2.0f), -2.0f, 2.0f);
                const float alpha = std::atan2(vLat, std::max(std::fabs(vLong), 1.0f));
                ws.slipAngle += (alpha - ws.slipAngle) * std::min(1.0f, (std::fabs(vLong) + 2.0f) * h / ty.relaxationLength);
                fx = mu * fz * ty.longitudinal.Eval(ws.slipRatio);
                fy = -mu * fz * ty.lateral.Eval(ws.slipAngle);
                const float nx = fx / (mu * fz), ny = fy / (mu * fz), mag = std::sqrt(nx * nx + ny * ny);
                if (mag > 1.0f) { fx /= mag, fy /= mag; } // friction ellipse
                fx -= ty.rollingResistance * fz * std::tanh(vLong * 2.0f);
                tyreForce[i] = tyreForce[i] + (fwdW[i] * fx + sideW[i] * fy) * (1.0f / float(steps));
            }
            // wheel spin: drive torque against the road's reaction; brakes oppose the spin without reversing it
            const float inertia = ty.inertia + (locked && wd.driven ? eng.inertia * (GearRatio() * GearRatio()) / float(std::max(driven, 1)) : 0.0f);
            ws.angularVelocity += (wheelDrive[i] - fx * ty.radius) / inertia * h;
            float brake = std::clamp(c.brake, 0.0f, 1.0f) * wd.brakeTorque * 2.0f * (wd.axle == 0 ? m_desc.brakeBias : 1.0f - m_desc.brakeBias);
            if (c.handbrake && wd.handbrake) { brake += 3000.0f; }
            const float dw = brake / inertia * h;
            ws.angularVelocity = std::fabs(ws.angularVelocity) <= dw ? 0.0f : ws.angularVelocity - std::copysign(dw, ws.angularVelocity);
            if (!ws.contact) { ws.angularVelocity *= std::max(0.0f, 1.0f - 0.2f * h); } // (bearing drag in the air)
            ws.spin = std::fmod(ws.spin + ws.angularVelocity * h, 6.2831853f);
        }
    }
    // forces on the body
    for (std::size_t i = 0; i < n; ++i) {
        WheelState& ws = m_wheels[i];
        if (!ws.contact) { ws.force = {}; continue; }
        ws.force = up * spring[i] + tyreForce[i];
        out.force = out.force + ws.force;
        out.torque = out.torque + Cross(ws.contactPoint - body.position, ws.force);
    }
    // aero: drag through the centre, downforce at the axles
    const AeroDesc& a = m_desc.aero;
    const float speed = body.velocity.Length();
    out.force = out.force - body.velocity * (0.5f * a.airDensity * a.dragArea * speed);
    const float down = 0.5f * a.airDensity * a.downforceArea * m_speed * m_speed;
    float frontZ = 0, rearZ = 0;
    int fc = 0, rc = 0;
    for (const WheelDesc& w : m_desc.wheels) { if (w.axle == 0) { frontZ += w.mount.z, ++fc; } else { rearZ += w.mount.z, ++rc; } }
    if (fc && rc) {
        const Vec3 pf = Rotate(q, {0, 0, frontZ / float(fc)}), pr = Rotate(q, {0, 0, rearZ / float(rc)});
        const Vec3 ff = up * (-down * a.frontShare), fr = up * (-down * (1.0f - a.frontShare));
        out.force = out.force + ff + fr;
        out.torque = out.torque + Cross(pf, ff) + Cross(pr, fr);
    }
    return out;
}

void RigidBody::Step(const Vehicle::Output& applied, float dt) {
    BodyState& s = state;
    s.velocity = s.velocity + (applied.force * (1.0f / mass) + gravity) * dt;
    const Quat inv = s.rotation.Conjugate();
    Vec3 wl = inv.Rotate(s.angularVelocity);
    const Vec3 tl = inv.Rotate(applied.torque);
    wl = wl + Vec3{tl.x / inertia.x, tl.y / inertia.y, tl.z / inertia.z} * dt;
    // gyroscopic term (keeps a spinning body honest): I dw/dt = -w x (I w)
    const Vec3 iw{inertia.x * wl.x, inertia.y * wl.y, inertia.z * wl.z};
    const Vec3 gyro = Cross(wl, iw);
    wl = wl - Vec3{gyro.x / inertia.x, gyro.y / inertia.y, gyro.z / inertia.z} * dt;
    s.angularVelocity = s.rotation.Rotate(wl);
    const Vec3 w = s.angularVelocity;
    const Quat dq = Quat{w.x, w.y, w.z, 0.0f} * s.rotation;
    s.rotation = Quat{s.rotation.x + 0.5f * dt * dq.x, s.rotation.y + 0.5f * dt * dq.y, s.rotation.z + 0.5f * dt * dq.z, s.rotation.w + 0.5f * dt * dq.w}.Normalized();
    s.position = s.position + s.velocity * dt;
}

} // namespace macro::vehicle
