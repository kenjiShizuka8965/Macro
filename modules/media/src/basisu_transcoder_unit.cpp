// Builds the vendored basisu transcoder with our prefix first (FLT_MIN, INFINITY / NAN: see basisu_prefix.h), so
// vendor/basisu stays unmodified and no forced-include path is needed (a relative -include broke games that build
// the engine as a dependency from their own folder).
#include "basisu_prefix.h"
#include "../../../vendor/basisu/transcoder/basisu_transcoder.cpp"
