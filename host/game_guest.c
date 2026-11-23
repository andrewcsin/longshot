/* Guest memory for the game's Rust (game/crates/guest): the lift's inline readers and writers (a64.h's recomp_load*,
   recomp_store*) as functions it can call, and the guest window's end. A store marks its pages as the lifted code's own
   do (A64_MARK), so the renderer's captures and the write watch see every write the Rust makes. The caller has checked
   the address (aligned, inside the window: guest::GuestPtr). Declared in host/game_host.h. */
#include "hos.h"

uint64_t hos_guest_end(void) { return (uint64_t)HOS_SPACE_END; }

uint64_t hos_guest_load(Ctx *c, uint64_t a, unsigned size) {
    switch (size) {
    case 1: return recomp_load8(c, a);
    case 2: return recomp_load16(c, a);
    case 4: return recomp_load32(c, a);
    case 8: return recomp_load64(c, a);
    default: return 0;
    }
}

void hos_guest_store(Ctx *c, uint64_t a, unsigned size, uint64_t v) {
    switch (size) {
    case 1: recomp_store8(c, a, v); break;
    case 2: recomp_store16(c, a, v); break;
    case 4: recomp_store32(c, a, v); break;
    case 8: recomp_store64(c, a, v); break;
    default: break;
    }
}
