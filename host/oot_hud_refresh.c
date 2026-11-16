/* (longshot) The HUD's refresh of a dungeon's map, compass and boss key, on every platform (Windows and Linux run this same file).

   The game's minimap and its Map page draw from the HUD screen's own copy of whether the dungeon Link stands in has its map, its compass and its boss
   key: three bytes at +0x1538 of the HUD screen (the object of vtable 0x84c08300, which runs through the play; host/oot_menu.c keeps it as the
   screens are seen). The screen fills the copy at its init and in its refresh, f_83404200 (x0 the screen), which reads the three flags of the
   dungeon again, opens the map widget (or closes it outside a dungeon) and sets the floor widget's state. The game runs the refresh after its own
   get scene, on the Map page and at a room load, and in no other place: a map, compass or boss key that co-op sets during play (host/oot_coop.c
   progress_write) skipped all of them, so the receiver's flag arrived and its minimap stayed blank until the Map page or a room load.

   The refresh is asked for the way the game asks for it: by the HUD screen's own update, on the thread that runs it. hos_oot_menu_tick, which
   nx2/oot_patches.py patch_menu_tick puts first in every menu screen's update (f_802f1380), calls hos_oot_hud_tick with the screen; for the HUD
   screen alone it asks co-op whether the refresh is owed (hos_oot_coop_hud_due: once, 300 ms after the last such write, in play, outside events;
   it takes the debt) and runs the game's routine on that screen. So the refresh runs only on a screen that is running at this moment, never on a
   pointer kept from before (a screen freed at the title screen or a reload is not asked), never from another thread, and only for a game that has
   the routine (a build other than the supported one is left alone). Nothing else of the screen is read or written here; the copy is read before
   and after, for one log line.

   The cause (the copy, its two readers and the missing refresh) is daurosk's finding in oot-remake-multiplayer; this file is Longshot's own and
   takes no code of his (docs/coop.md, "Credits and ports"). The game's routine is at 0x83404200: his offset into the main module is 0x33e4200, and an
   offset becomes our address with 0x80020000 added. */
#include <stdint.h>

#include "hos.h"

#define HUD_SCREEN_VTABLE 0x84c08300ULL   /* the HUD screen's vtable (the one host/oot_menu.c tracks) */
#define HUD_REFRESH_FN 0x83404200ULL      /* the game's refresh of the HUD's dungeon map state: x0 the HUD screen */
#define HUD_COPY 0x1538ULL                /* the screen's own copy: bytes map, compass, boss key of the dungeon Link stands in */

int hos_oot_coop_hud_due(Ctx *c);   /* (oot_coop.c) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }

/* A menu screen's update (hos_oot_menu_tick, first in it, on the game's thread that runs the update): for the HUD screen, the game's refresh when co-op
   owes it. The guest's registers are as they were afterwards. */
void hos_oot_hud_tick(Ctx *c, uint64_t screen) {
    if (!rd_ok(screen, 8) || recomp_load64(c, screen) != HUD_SCREEN_VTABLE || !rd_ok(screen + HUD_COPY, 3)) return;
    A64Fn refresh = a64_lookup(HUD_REFRESH_FN);
    if (!refresh || !hos_oot_coop_hud_due(c)) return;
    unsigned before[3], after[3];
    for (unsigned i = 0; i < 3; i++) before[i] = recomp_load8(c, screen + HUD_COPY + i) != 0;
    const Ctx saved = *c;
    c->x[0] = screen, c->x[30] = 0;
    refresh(c);
    *c = saved;
    for (unsigned i = 0; i < 3; i++) after[i] = recomp_load8(c, screen + HUD_COPY + i) != 0;
    hos_log("coop: sync: the game's HUD refresh ran at the HUD screen's update: the screen's copy of the map, compass and boss key %u %u %u -> %u %u %u",
            before[0], before[1], before[2], after[0], after[1], after[2]);
}
