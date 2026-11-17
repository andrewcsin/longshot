/* (longshot) The Debug tools' Progress editor, the game side (host/oot_progress.c). The three calls are MkwVkHost's progress_read,
   progress_apply and progress_state (gpu/vk/vk_api.h, version 34; host/rx_backend.c gives them to the renderer): they run on
   the menu's thread. hos_oot_progress_update is Link's update's (host/hos_main.c oot_update_player_cheats). */
#pragma once
#include "hos.h"
#include "../gpu/vk/progress_api.h"

/* The live value of each of n flags (a Bool 0 or 1, an Int its value, a key its live byte 0 or 1; MKWVK_FLAG_NONE for a flag
   the game has none of), read from the game's memory on the caller's thread. n, or -1 while no save is loaded */
int hos_oot_progress_read(const MkwVkFlag *flags, int n, int32_t *values);
/* Queue a batch of changes, applied in order at Link's next updates. A ticket above 0, or 0 when refused: no save is loaded
   (or Link is not being updated: a load, a menu, the title), an earlier batch is still waiting, no change, more than
   MKWVK_PROGRESS_MAX_OPS, or a change that can never be made (an unknown op or flag type, a name that is not letters, digits
   and underscores, a Bool or key set to something but 0 or 1, a pouch change of 0) */
int hos_oot_progress_apply(const MkwVkProgressOp *ops, int n);
/* The last ticket's batch: 0 waiting, 1 every change made or skipped (a flag the game has none of is skipped), 2 stopped (a
   ring of the game or a travel stayed blocked for 120 updates, a setter of the game was not found, Link was not updated for
   5 s), -1 no such ticket (only the last batch is kept) */
int hos_oot_progress_state(int ticket);

/* What the game side of hos_main.c gives the update: the pouch change (oot_pouch_change: the event status, -1 when the pouch
   is not ready) and the map change to a named start (oot_travel: 1 sent, 0 not now, to be asked again at the next update) */
typedef struct OotProgressHooks {
    int (*pouch)(Ctx *c, const char *name, int delta);
    int (*travel)(Ctx *c, uint64_t actor, const char *banc, const char *start, const char *boot);
} OotProgressHooks;

/* Link's update (c: his thread's guest context, actor: Link, now: hos_now_ns): applies up to 32 changes of the waiting batch */
void hos_oot_progress_update(Ctx *c, uint64_t actor, int64_t now, const OotProgressHooks *game);
