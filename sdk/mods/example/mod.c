// Example mod: logs on start, counts frames, and shows the seeded random. Build:
//   zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry -I../include mod.c -o mod.wasm
// (zig build also builds it: zig-out/mods/example/mod.wasm)
#include "macro_mod.h"

static int frames;
static unsigned last_random;

static int length(const char* s) { int n = 0; while (s[n]) { ++n; } return n; }
static void log_text(const char* s) { macro_log(s, length(s)); }

MACRO_EXPORT("mod_init") void mod_init(void) { log_text("hello from a wasm mod"); }

MACRO_EXPORT("mod_update") void mod_update(float dt) {
    (void)dt;
    ++frames;
    last_random = macro_random();
}

MACRO_EXPORT("mod_shutdown") void mod_shutdown(void) { log_text("goodbye"); }

// for the engine's tests
MACRO_EXPORT("frames") int get_frames(void) { return frames; }
MACRO_EXPORT("last_random") unsigned get_last_random(void) { return last_random; }
MACRO_EXPORT("seconds") double get_seconds(void) { return macro_time(); }
