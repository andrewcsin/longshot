/* (longshot) LONGSHOT_TRACY: the profiler's client started in the game (docs/dev/reference/profiling.md, Tracy).

   The zones of the lifted game code (a listed function's, an indirect call's) were the old builder's lift's wrappers,
   with their text made here; the Rust lifter writes none, so this file now only starts the client.

   Only a Tracy build compiles the file (rust/crates/build-compile leaves it out without LONGSHOT_TRACY). */
#ifdef TRACY_ENABLE
#include "hos.h"
#include "hos_tracy.h"

/* the profiler's client, started by the game's main once it knows it is the game (not the crash window's helper) */
int hos_tracy_started;
void hos_tracy_start(void) {
    ___tracy_startup_profiler();
    hos_tracy_started = 1;
}
#endif
