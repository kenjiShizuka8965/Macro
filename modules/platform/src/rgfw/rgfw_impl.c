/* Single compilation unit for the vendored RGFW windowing library (C). */
#define RGFW_IMPLEMENTATION
#define RGFW_OPENGL
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#define RGFW_USE_XDL /* load X11 at runtime: no link-time X11 dependency */
#include "XDL.h"
#endif
#include "RGFW.h"
