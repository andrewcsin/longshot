/* (longshot) Down but not out's HUD, the host's side: what this player sees of it (docs/coop.md, "Down but not out"): "You are down 0:41" and the ring of the friend who helps him up, "Watching <name>"
   while he watches, "Hold A to revive <name>" and the ring while he is beside a downed friend. host/oot_coop_downed.c gives it the numbers of each frame (publish); the renderer asks for the result
   (hos_coop_downed_hud, the MkwVkHost callback: gpu/vk/vk_coop_downed_hud.cpp draws it). Co-op off, or the rule not signed with 1: nothing is published and the callback is one atomic read.
   Credit: the idea and the three situations follow daurosk/oot-remake-multiplayer's coop_dbno_draw (docs/coop.md, "Credits for ported work"); the code is Longshot's own. */
#pragma once
#include <stdint.h>
#include "../gpu/vk/vk_api.h"

enum { OOT_HUD_MEMBERS = 8 };

typedef struct {
    int live;                                   /* the layer is on and this game's Link is read */
    uint8_t state;                              /* this player's own state: the engine's numbers, 0 up, 1 down, 2 out, 3 watching */
    uint64_t left_us;                           /* down: the bleed-out time left */
    uint8_t reviver, progress;                  /* down: the member who is helping him up (0 nobody) and how far the ring is, 0 to 255 */
    uint8_t watching;                           /* watching: the member whose view he has (0 nobody) */
    uint8_t revive_target, target_progress;     /* up: the downed member he stands beside with the button his (0 none), and that member's ring as he last said it */
    char names[OOT_HUD_MEMBERS + 1][32];        /* each member's name by number (row 0 unused) */
} OotCoopDownedHudIn;

/* What the numbers mean for the screen. */
void oot_coop_downed_hud_make(const OotCoopDownedHudIn *in, MkwVkCoopDownedHud *out);
/* One frame's numbers, from Link's update; NULL when the layer is off: the callback then says nothing at once. */
void oot_coop_downed_hud_publish(const OotCoopDownedHudIn *in);
/* The renderer's callback: 1 with what to draw, 0 and a zeroed *out for nothing (also when the last publish is older than a moment). */
int hos_coop_downed_hud(MkwVkCoopDownedHud *out);
