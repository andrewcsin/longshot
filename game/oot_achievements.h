/* OoT-specific achievement catalog and live evaluator (game/oot_achievements.c). */
#ifndef LONGSHOT_GAME_OOT_ACHIEVEMENTS_H
#define LONGSHOT_GAME_OOT_ACHIEVEMENTS_H

#include <stdint.h>

struct GuestContext;

void oot_achievements_tick(struct GuestContext *c, uint64_t actor);
void oot_achievements_mark_tainted(void);

/* Helpers exposed by game/oot_tools.c and game/cheats.c inside game/ */
int oot_tools_item_count(struct GuestContext *c, const char *name);
int oot_tools_pouch_count(struct GuestContext *c, const char *name);
int hos_cheats_any_active(void);

#endif
