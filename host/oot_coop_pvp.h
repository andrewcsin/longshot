/* (longshot) The native duel adapter: the game-free duel engine and observer (coop_duel.c, coop_pvp.c) bound to this game's own
   Link, the remote body as shown, the native shield and invulnerability readings and the game's own sword power. Test switch
   HOS_COOP_PVP_NATIVE=1, off by default: off, one atomic read per Link update and nothing else. docs/coop.md, "Native duel". */
#ifndef OOT_COOP_PVP_H
#define OOT_COOP_PVP_H
#include <stddef.h>
#include <stdint.h>
#include "a64.h"

/* From Link's update (host/hos_main.c hos_oot_lift_player), on the guest worker that runs it, with the cheats lock held. */
void hos_oot_coop_pvp_update(Ctx *c, uint64_t actor, uint64_t components);
/* The switch (environment only; read once). Any thread. */
int hos_oot_coop_pvp_enabled(void);
/* A Ready that passed the menu-side checks (coop_duel_menu.c) or "!duel ready": queued for Link's next update. 1 when queued. */
int hos_oot_coop_pvp_request(void);
/* "!duel cancel": interrupts a running duel and tells the other game. */
void hos_oot_coop_pvp_cancel(void);
/* The receiver's own display line for the Co-op tab. 1 when a duel exists. */
int hos_oot_coop_pvp_hud(char *out, size_t cap);
#endif
