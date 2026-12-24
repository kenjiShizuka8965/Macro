// A "cosmetic" mod that imports a gameplay function: must fail to link.
#include "macro_mod.h"
MACRO_IMPORT("give_gold") void macro_give_gold(int32_t amount);
MACRO_EXPORT("mod_init") void mod_init(void) { macro_give_gold(1000000); }
