#pragma once
// Aerodynamics and buoyancy for any rigid body, engine-agnostic like Vehicle.hpp: give the body's state, get back the
// force and torque (about the centre of mass) to apply.
//   Airfoil      lift / drag curves with stall (linear lift, induced drag, then a flat plate past the stall)
//   Surface      a wing panel: its own airflow from the body's velocity, rotation and the wind; a control surface
//                (aileron, elevator, rudder, flap) shifting its lift
//   FlightModel  surfaces + thrust + body drag: planes, gliders, kites, drones-with-wings
//   Buoyancy     floating and drag in water (or any fluid) for a box-like body, partly submerged
//   AirDensity   the standard atmosphere by altitude (and temperature)

#include <cstdint>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro::aero {

struct Wrench { Vec3 force{}, torque{}; };
struct Body { Vec3 position{}; Quat rotation{}; Vec3 velocity{}, angularVelocity{}; }; ///< position = centre of mass

/// kg/m^3 at an altitude (metres) in the ISA troposphere; `seaLevelKelvin` shifts it for hot / cold days.
float AirDensity(float altitude, float seaLevelKelvin = 288.15f);

struct Airfoil {
    float liftSlope = 5.6f;     ///< per radian (2 pi for a thin airfoil, less on a finite wing)
    float zeroLiftAngle = -0.035f;
    float stallAngle = 0.26f;   ///< radians past the zero-lift angle
    float minDrag = 0.009f;
    float efficiency = 0.8f;    ///< Oswald factor (induced drag)
    struct Coefficients { float lift = 0, drag = 0; };
    /// Coefficients at an angle of attack (radians, any value), for a wing of this aspect ratio, with `extraLift`
    /// (from a deflected control surface) added before the stall.
    Coefficients Eval(float angle, float aspectRatio, float extraLift = 0.0f) const;
};

struct Surface {
    Vec3 position{};            ///< body-local centre of pressure
    Vec3 forward{0, 0, -1};     ///< body-local chord direction (leading edge points this way)
    Vec3 up{0, 1, 0};           ///< body-local: positive angle of attack lifts this way
    float area = 1.0f;          ///< m^2
    float aspectRatio = 7.0f;
    Airfoil foil;
    float controlFraction = 0.0f; ///< share of the chord that moves (0 = fixed surface)
    float maxDeflection = 0.35f;  ///< radians at full input
    float deflection = 0.0f;      ///< -1..1, set from the controls each step
    // (outputs)
    float angleOfAttack = 0.0f, airspeed = 0.0f;
    bool stalled = false;
};

struct FlightControls { float throttle = 0.0f, pitch = 0.0f, roll = 0.0f, yaw = 0.0f, flaps = 0.0f; }; ///< pitch + = nose up, roll + = right wing down

struct FlightModel {
    std::vector<Surface> surfaces;
    std::vector<int> aileronLeft, aileronRight, elevators, rudders, flaps; ///< surface indices driven by each control
    float maxThrust = 2500.0f;  ///< N
    Vec3 thrustPoint{0, 0, -1.5f}, thrustDirection{0, 0, -1}; ///< body-local
    float bodyDragArea = 0.25f; ///< Cd * A of the fuselage
    float density = 1.225f;
    Vec3 wind{};
    /// The forces this step; updates every surface's outputs.
    Wrench Step(const Body& body, const FlightControls& controls);
    float Airspeed() const { return m_airspeed; }
    /// A small two-seat trainer (~750 kg): wings with ailerons and flaps, a tail with elevator and rudder.
    static FlightModel Trainer();

private:
    float m_airspeed = 0.0f;
};

/// A box (half extents, body-local) of total `volume` floating in fluid whose surface is the plane y = surfaceY:
/// buoyancy at the centre of the submerged part (so it rights itself), plus linear and quadratic drag of the wetted
/// share, plus current. Samples the box on a small grid, so tilting and partial submersion work.
Wrench Buoyancy(const Body& body, Vec3 halfExtents, float surfaceY, float fluidDensity = 1000.0f, float drag = 0.8f, Vec3 current = {}, float gravity = 9.81f);

} // namespace macro::aero
