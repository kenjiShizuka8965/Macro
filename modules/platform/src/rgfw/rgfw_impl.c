/* Single compilation unit for the vendored RGFW windowing library (C). */
#define RGFW_IMPLEMENTATION
#if !defined(MACRO_GRAPHICS_OPENGL) || MACRO_GRAPHICS_OPENGL /* (build.zig -Dgraphics: without OpenGL, no GL context code) */
#define RGFW_OPENGL
#endif
#if defined(_WIN32)
#define RGFW_ADVANCED_SMOOTH_RESIZE /* timer during the modal move/size loop -> refresh events (RgfwWindow runs frames) */
#endif
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#define RGFW_USE_XDL /* load X11 at runtime: no link-time X11 dependency */
#include "XDL.h"
#endif
/* Plain external functions. Left undefined, the header declares everything `inline`, and MSVC then emits no
   symbols for C code (unresolved externals); clang happened to. Must match in the .c and the .cpp that include it. */
#define RGFWDEF
#include "RGFW.h"
