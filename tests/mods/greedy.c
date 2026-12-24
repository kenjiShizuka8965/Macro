// Never returns from mod_update (the engine must stop it, not hang).
#include "macro_mod.h"
static volatile int spin;
MACRO_EXPORT("mod_update") void mod_update(float dt) { (void)dt; for (;;) { ++spin; } }
