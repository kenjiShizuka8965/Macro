#include "macro/core/physics/Aero.hpp"

#include <algorithm>
#include <cmath>

namespace macro::aero {
namespace {
constexpr float kPi = 3.14159265f;
float Smooth(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
} // namespace

float AirDensity(float altitude, float seaLevelKelvin) {
    const float h = std::clamp(altitude, -500.0f, 11000.0f);
    const float temperature = seaLevelKelvin - 0.0065f * h;
    const float pressure = 101325.0f * std::pow(temperature / seaLevelKelvin, 5.2559f);
    return pressure / (287.05f * temperature);
}

Airfoil::Coefficients Airfoil::Eval(float angle, float aspectRatio, float extraLift) const {
    const float a = std::remainder(angle, 2.0f * kPi);
    const float rel = a - zeroLiftAngle;
    const float linLift = liftSlope * rel + extraLift;
    const float linDrag = minDrag + linLift * linLift / (kPi * efficiency * std::max(aspectRatio, 0.5f));
    const float plateLift = 1.05f * std::sin(2.0f * a), plateDrag = minDrag + 1.25f * std::sin(a) * std::sin(a);
    const float s = Smooth((std::fabs(rel) - stallAngle) / 0.12f); // 0 before the stall, 1 a few degrees past it
    return {linLift + (plateLift - linLift) * s, linDrag + (plateDrag - linDrag) * s};
}

Wrench FlightModel::Step(const Body& body, const FlightControls& c) {
    Wrench out;
    for (Surface& s : surfaces) { s.deflection = 0.0f; }
    auto drive = [&](const std::vector<int>& list, float v) { for (int i : list) { if (i >= 0 && std::size_t(i) < surfaces.size()) { surfaces[std::size_t(i)].deflection = std::clamp(v, -1.0f, 1.0f); } } };
    drive(aileronLeft, c.roll), drive(aileronRight, -c.roll), drive(elevators, -c.pitch), drive(rudders, -c.yaw), drive(flaps, c.flaps);
    const Quat& q = body.rotation;
    m_airspeed = (body.velocity - wind).Length();
    for (Surface& s : surfaces) {
        const Vec3 r = q.Rotate(s.position);
        const Vec3 air = wind - (body.velocity + Cross(body.angularVelocity, r)); // the air's velocity relative to the panel
        const Vec3 fwd = q.Rotate(s.forward), up = q.Rotate(s.up), span = Cross(fwd, up).Normalized();
        const Vec3 flow = air - span * Dot(air, span); // (span-wise flow makes no lift)
        const float speed = flow.Length();
        s.airspeed = speed;
        if (speed < 0.05f) { s.angleOfAttack = 0.0f, s.stalled = false; continue; }
        s.angleOfAttack = std::atan2(Dot(flow, up), -Dot(flow, fwd));
        float extra = 0.0f;
        if (s.controlFraction > 0.0f) { // thin-airfoil flap effectiveness
            const float theta = std::acos(std::clamp(2.0f * s.controlFraction - 1.0f, -1.0f, 1.0f));
            extra = s.foil.liftSlope * (1.0f - (theta - std::sin(theta)) / kPi) * s.deflection * s.maxDeflection;
        }
        const Airfoil::Coefficients k = s.foil.Eval(s.angleOfAttack, s.aspectRatio, extra);
        s.stalled = std::fabs(s.angleOfAttack - s.foil.zeroLiftAngle) > s.foil.stallAngle;
        const float dynamic = 0.5f * density * speed * speed * s.area;
        const Vec3 dragDir = flow * (1.0f / speed), liftDir = Cross(flow, span).Normalized();
        const Vec3 f = liftDir * (k.lift * dynamic) + dragDir * (k.drag * dynamic);
        out.force = out.force + f;
        out.torque = out.torque + Cross(r, f);
    }
    const Vec3 thrust = q.Rotate(thrustDirection) * (std::clamp(c.throttle, 0.0f, 1.0f) * maxThrust);
    out.force = out.force + thrust;
    out.torque = out.torque + Cross(q.Rotate(thrustPoint), thrust);
    const Vec3 rel = body.velocity - wind;
    out.force = out.force - rel * (0.5f * density * bodyDragArea * rel.Length());
    return out;
}

FlightModel FlightModel::Trainer() {
    FlightModel m;
    Airfoil wing;
    wing.zeroLiftAngle = -0.05f; // (cambered: lifts at zero angle)
    auto add = [&](Vec3 pos, float area, float ar, Airfoil foil, float control, Vec3 up = {0, 1, 0}) {
        Surface s;
        s.position = pos, s.area = area, s.aspectRatio = ar, s.foil = foil, s.controlFraction = control, s.up = up;
        m.surfaces.push_back(s);
        return int(m.surfaces.size()) - 1;
    };
    const int innerL = add({-1.3f, 0.0f, 0.2f}, 4.5f, 7.5f, wing, 0.25f), innerR = add({1.3f, 0.0f, 0.2f}, 4.5f, 7.5f, wing, 0.25f);
    const int outerL = add({-3.4f, 0.1f, 0.25f}, 3.5f, 7.5f, wing, 0.25f), outerR = add({3.4f, 0.1f, 0.25f}, 3.5f, 7.5f, wing, 0.25f);
    Airfoil tail;
    tail.zeroLiftAngle = 0.0f, tail.liftSlope = 4.0f, tail.stallAngle = 0.3f;
    const int elevator = add({0, 0.2f, 4.6f}, 2.6f, 4.0f, tail, 0.4f);
    const int rudder = add({0, 0.8f, 4.8f}, 1.4f, 1.6f, tail, 0.4f, {1, 0, 0});
    m.flaps = {innerL, innerR}, m.aileronLeft = {outerL}, m.aileronRight = {outerR}, m.elevators = {elevator}, m.rudders = {rudder};
    return m;
}

Wrench Buoyancy(const Body& body, Vec3 he, float surfaceY, float fluidDensity, float drag, Vec3 current, float gravity) {
    Wrench out;
    constexpr int N = 3; // 27 sample cells
    const float cellVolume = 8.0f * he.x * he.y * he.z / float(N * N * N);
    const float cellArea = std::cbrt(cellVolume) * std::cbrt(cellVolume);
    for (int i = 0; i < N; ++i) {
        for (int j = 0; j < N; ++j) {
            for (int k = 0; k < N; ++k) {
                const Vec3 local{he.x * (2.0f * (float(i) + 0.5f) / N - 1.0f), he.y * (2.0f * (float(j) + 0.5f) / N - 1.0f), he.z * (2.0f * (float(k) + 0.5f) / N - 1.0f)};
                const Vec3 r = body.rotation.Rotate(local);
                const Vec3 p = body.position + r;
                // the share of this cell under the surface (cells as vertical slabs of their own height)
                const float cellHalf = he.y / N * 1.2f;
                const float wet = std::clamp((surfaceY - p.y) / (2.0f * cellHalf) + 0.5f, 0.0f, 1.0f);
                if (wet <= 0.0f) { continue; }
                Vec3 f{0, fluidDensity * gravity * cellVolume * wet, 0};
                const Vec3 v = body.velocity + Cross(body.angularVelocity, r) - current;
                f = f - v * (0.5f * fluidDensity * drag * cellArea * wet * v.Length()) - v * (fluidDensity * cellVolume * wet * 0.4f); // quadratic + a little linear
                out.force = out.force + f;
                out.torque = out.torque + Cross(r, f);
            }
        }
    }
    return out;
}

} // namespace macro::aero
