#pragma once
// A ray-cast-wheel vehicle model that works with any physics engine: each step it reads the body's state, casts a
// ray per wheel, and returns the force and torque to apply to the body (ApplyForceToCenter / ApplyTorque).
//   suspension   spring + bump / rebound damping, travel limits, anti-roll bars per axle
//   tyres        Pacejka "magic formula" curves for slip ratio and slip angle, load sensitivity (grip grows slower
//                than load), a friction ellipse for combined slip, a relaxation length for the slip angle, surface grip
//   drivetrain   engine torque curve with engine braking, clutch slip at launch, gearbox (auto or manual) with shift
//                time, final drive, front / rear split, open / locked / limited-slip differentials
//   brakes       per-wheel brake torque, handbrake on the rear, front / rear bias
//   aero         drag, downforce split front / rear, rolling resistance
// RigidBody is a tiny integrator for tests and demos with no physics engine.

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro::vehicle {

/// F / (mu Fz) = D sin(C atan(Bx - E(Bx - atan(Bx)))): x is the slip ratio (longitudinal) or slip angle in radians.
struct Pacejka {
    float B = 10.0f, C = 1.9f, D = 1.0f, E = 0.97f;
    float Eval(float slip) const;
    float PeakSlip() const; ///< the slip of the largest force (searched numerically)
};

struct TyreDesc {
    float radius = 0.33f;
    float inertia = 1.2f;          ///< kg m^2 (wheel + tyre + brake disc)
    float mu = 1.05f;              ///< peak friction at nominal load
    float loadSensitivity = 0.12f; ///< grip coefficient lost per extra nominal load
    float nominalLoad = 3500.0f;   ///< N
    Pacejka longitudinal{11.0f, 1.65f, 1.0f, 0.95f};
    Pacejka lateral{9.0f, 1.35f, 1.0f, 0.95f};
    float relaxationLength = 0.25f;///< metres of travel for the slip angle to build up
    float rollingResistance = 0.012f;
};

struct WheelDesc {
    Vec3 mount{};                  ///< body-local top of the suspension travel
    float restLength = 0.35f, travel = 0.25f;
    float stiffness = 38000.0f;    ///< N/m
    float bumpDamping = 3200.0f, reboundDamping = 4200.0f; ///< N s/m
    bool steered = false, driven = false, handbrake = false;
    float brakeTorque = 1800.0f;   ///< N m at full brake
    int axle = 0;                  ///< 0 front, 1 rear (anti-roll bars, drive split, differentials)
    bool left = true;
    TyreDesc tyre;
};

struct EngineDesc {
    std::vector<std::pair<float, float>> torqueCurve = {{1000, 200}, {2500, 290}, {4500, 330}, {6000, 310}, {7000, 260}}; ///< rpm, N m
    float idleRpm = 900.0f, redlineRpm = 7000.0f, launchRpm = 2600.0f;
    float inertia = 0.18f;         ///< kg m^2
    float engineBrake = 45.0f;     ///< N m dragging at closed throttle (grows with rpm)
    float Torque(float rpm) const; ///< full-throttle torque
};

struct GearboxDesc {
    std::vector<float> ratios = {3.6f, 2.2f, 1.55f, 1.2f, 1.0f, 0.82f};
    float reverse = 3.3f, finalDrive = 3.9f, efficiency = 0.9f, shiftTime = 0.18f;
    bool automatic = true;
    float upRpm = 6400.0f, downRpm = 2400.0f;
};

enum class Differential : std::uint8_t { Open, Locked, LimitedSlip };

struct AeroDesc {
    float dragArea = 0.68f;        ///< Cd * frontal area (m^2)
    float downforceArea = 0.6f;    ///< Cl * area (m^2), positive pushes down
    float frontShare = 0.45f;      ///< of the downforce
    float airDensity = 1.225f;
};

struct VehicleDesc {
    float mass = 1350.0f;
    Vec3 inertia{2100, 2400, 600};  ///< body-local principal moments (x across, y up, z along)
    std::vector<WheelDesc> wheels;
    EngineDesc engine;
    GearboxDesc gearbox;
    float driveSplit = 0.0f;        ///< share of drive torque to the front axle (0 = rear drive, 1 = front drive)
    std::array<Differential, 2> diffs{Differential::Open, Differential::LimitedSlip};
    float lsdBias = 2.5f;           ///< limited slip: most torque ratio between the two sides
    std::array<float, 2> antiRoll{9000.0f, 6000.0f}; ///< N per m of compression difference, front / rear
    float brakeBias = 0.65f;        ///< front share of braking
    float maxSteer = 0.6f;          ///< radians at the wheels
    float steerSpeed = 2.5f;        ///< radians / second
    AeroDesc aero;
    /// A ready car: four wheels on a 2.6 m wheelbase, 1.55 m track (rear drive, LSD), COM at the origin.
    static VehicleDesc Sedan();
};

struct Controls {
    float throttle = 0.0f, brake = 0.0f, steer = 0.0f; ///< 0..1, 0..1, -1 left .. 1 right
    bool handbrake = false;
    bool reverse = false;          ///< select reverse (automatic)
    int shift = 0;                 ///< manual: +1 up, -1 down this step
};

struct BodyState { Vec3 position{}; Quat rotation{}; Vec3 velocity{}, angularVelocity{}; }; ///< position = centre of mass

struct Ground { float distance = 0.0f; Vec3 normal{0, 1, 0}; float grip = 1.0f; };
/// Cast from `from` along unit `dir` up to `length`: false when nothing is hit.
using Raycast = std::function<bool(Vec3 from, Vec3 dir, float length, Ground& hit)>;

struct WheelState {
    bool contact = false;
    float compression = 0.0f, load = 0.0f;  ///< m, N
    float angularVelocity = 0.0f;           ///< rad/s (positive rolls forward)
    float slipRatio = 0.0f, slipAngle = 0.0f;
    float steer = 0.0f;
    Vec3 contactPoint{}, force{};           ///< world
    float spin = 0.0f;                      ///< wheel rotation angle (for drawing)
};

class Vehicle {
public:
    explicit Vehicle(VehicleDesc desc);
    struct Output { Vec3 force{}, torque{}; };
    /// One physics step: the force and torque (world, about the centre of mass) to apply to the body.
    Output Step(const BodyState& body, const Controls& controls, float dt, const Raycast& ray);
    const VehicleDesc& Desc() const { return m_desc; }
    const std::vector<WheelState>& Wheels() const { return m_wheels; }
    float Rpm() const { return m_rpm; }
    int Gear() const { return m_gear; }      ///< -1 reverse, 0 neutral, 1.. forward
    float Speed() const { return m_speed; }  ///< m/s along the body's forward axis
    int substeps = 4;                        ///< wheel spin / tyre force iterations per step (stiff)
    /// Spins every wheel as if rolling at `speed` m/s (spawning a car already moving).
    void SetRolling(float speed);

private:
    float GearRatio() const;
    VehicleDesc m_desc;
    std::vector<WheelState> m_wheels;
    float m_rpm = 900.0f, m_shiftTimer = 0.0f, m_speed = 0.0f, m_steer = 0.0f;
    int m_gear = 1;
};

/// A minimal rigid body for driving a Vehicle without a physics engine (no collisions: the wheels hold it up).
struct RigidBody {
    BodyState state;
    float mass = 1350.0f;
    Vec3 inertia{2100, 2400, 600};
    Vec3 gravity{0, -9.81f, 0};
    void Step(const Vehicle::Output& applied, float dt);
};

} // namespace macro::vehicle
