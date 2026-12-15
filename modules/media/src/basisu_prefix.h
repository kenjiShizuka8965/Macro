// Forced include for the vendored basisu transcoder (build.zig): FLT_MIN, which newer libc++ no longer pulls in
// transitively. Ours, so vendor/basisu stays unmodified.
#pragma once
#include <cfloat>
#include <cmath>
