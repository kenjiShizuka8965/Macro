// Forced include for the vendored basisu transcoder (build.zig): FLT_MIN, which newer libc++ no longer pulls in
// transitively. Ours, so vendor/basisu stays unmodified.
#pragma once
#include <cfloat>
#include <cmath>
// (macOS + -Ofast: the SDK math.h leaves INFINITY / NAN undefined, which libc++ <random> needs)
#ifndef INFINITY
#define INFINITY __builtin_inff()
#endif
#ifndef NAN
#define NAN __builtin_nanf("")
#endif
