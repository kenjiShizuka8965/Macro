/* Single compilation unit for the vendored minigamepad library (RGFW's companion gamepad library). */
#define MG_IMPLEMENTATION
/* Plain external functions. Left undefined, the header declares everything `inline`, and MSVC then emits no
   symbols for C code (unresolved externals); clang happened to. Must match in the .c and the .cpp that include it. */
#define MG_API
#include "minigamepad.h"
