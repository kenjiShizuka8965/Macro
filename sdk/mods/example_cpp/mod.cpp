// Example C++ mod using the header-only SDK (macro_mod.hpp): a little wandering spark that it logs about, and a few
// exports the engine's tests call to check the SDK's maths inside wasm against the native build. Build:
//   zig c++ -target wasm32-freestanding -O2 -nostdlib -fno-exceptions -fno-rtti -Wl,--no-entry -I../include mod.cpp -o mod.wasm
// (zig build also builds it: zig-out/mods/example_cpp/mod.wasm)
#include "macro_mod.hpp"

using namespace macro::mod;

namespace {
Vec3 spark{0, 1, 0};
float heading = 0;
Rng rng(42);
} // namespace

MACRO_EXPORT("mod_init") void mod_init() { Log("C++ mod: hello"); }

MACRO_EXPORT("mod_update") void mod_update(float dt) {
    heading += (Fbm(float(Time()) * 0.3f, 7.0f) * 2.0f) * dt; // wander with smooth noise
    const Quat q = Quat::Euler(heading, 0);
    spark = spark + q.Rotate({0, 0, -1}) * dt;
}

// checked by tests/wasm_tests.cpp (TestSdkMath)
MACRO_EXPORT("t_sin") float t_sin(float x) { return Sin(x); }
MACRO_EXPORT("t_cos") float t_cos(float x) { return Cos(x); }
MACRO_EXPORT("t_atan2") float t_atan2(float y, float x) { return Atan2(y, x); }
MACRO_EXPORT("t_exp") float t_exp(float x) { return Exp(x); }
MACRO_EXPORT("t_log") float t_log(float x) { return Log(x); }
MACRO_EXPORT("t_pow") float t_pow(float x, float y) { return Pow(x, y); }
MACRO_EXPORT("t_noise") float t_noise(float x, float y) { return Fbm(x, y, 4); }
MACRO_EXPORT("t_rotate_x") float t_rotate_x(float yaw, float pitch) { return Quat::Euler(yaw, pitch).Rotate({0, 0, -1}).x; }
MACRO_EXPORT("t_rng") unsigned t_rng() { return rng.Next(); }
MACRO_EXPORT("t_spark_z") float t_spark_z() { return spark.z; }
