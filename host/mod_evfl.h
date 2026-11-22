/* (longshot) Event flow patches: a mod's changes to one of the game's event flows (BFEVFL: Event/EventFlow/<name>.bfevfl.zs),
   named by the flow's own event names, applied by Longshot's own writer to the player's copy of the file at the start
   (host/romfs_merge.c, as the other typed patches). Nothing of the game's file is in the mod. assets/modding/docs/files.md
   "Event flows" has the format for authors; host/mod_patch.h reads the patch file ("flow").

   The ops, in order, each on what the ones before it made:

     { "op": "action", "id": "Tune", "actor": "GameSystemActor", "action": "EventTriggerPlayAutoFixedTune",
       "params": { "IsLearningWarpMelodyDemo": false }, "next": "Event245" }
         A new action event: an action of one of the flow's actors (an actor and action the flow already has), its params
         (a bool, a whole number: an int, another number: a float, text: a string; none: no params), then "next" (an
         event, or none: the end of the branch). Its name in the flow is "<mod>.<id>" (the mod's id, then the op's id).

     { "op": "branch", "before": "Event19", "flag": "M1a2b3c4d.Sung", "then": "Tune" }
         A check of a bool game flag put before an event: every event that went to "before" goes to the check instead
         (a fork's join is left alone: the fork still waits on its own join), and an entry point that started at it
         starts at the check. The flag set goes to "then", clear to "before". The check is a switch of the flow's
         GameDataActor on its query EventQueryIsGameDataBool, as the game's own flows check a flag. That query answers 0 for
         a flag that is set and 1 for one that is clear (the game's own checks: IsGet.Item_Melody_* sends case 0 to the
         lines for a song Link has), so the check's case 0 goes to "then" and its case 1 to "before".

   An event is named by its name in the flow ("Event19") or by an id an op of the same patch gave ("Tune"); an id is
   looked for first. An op that does not apply (an event, actor, action or query the flow does not have, an id used
   twice) is left out, the others are applied, and the log and the Mods tab say why. host/mod_patch.c checks each op's
   keys and their types as it reads the patch file; this, each against the flow.

   How the file is written: every byte of the game's file up to its relocation table is kept as it is. The events move to
   a longer array after it (the old one left unused), the new events' params (each with its name dictionary), case arrays
   and texts follow, then a new relocation table naming every pointer of the old one and the new ones. The flowchart's
   event count and pointer and the file's header (its table's offset, its size) are the only bytes of the game's changed,
   with the indices the ops redirect. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "mod_patch.h"   /* (its ModJson: the ops as the patch file reads them) */

#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_EVFL_MAX = 64 << 20, MOD_EVFL_NEW = 4096 };   /* (the largest flow read; new events a file at most) */

/* the patches' ops applied to the flow in bytes (len bytes, decompressed). prefix: the mod's id, for the new events' names.
   failed(op, why, ctx) is called for each op that does not apply (op: its index in ops). The new file (malloc'd) with
   *out_n, or NULL when the flow cannot be read or written (why says which), *done the ops applied */
typedef void (*ModEvflFailed)(int op, const char *why, void *ctx);
uint8_t *mod_evfl_apply(const uint8_t *bytes, size_t len, const ModJson *const *ops, int nops, const char *prefix,
                        ModEvflFailed failed, void *ctx, int *done, size_t *out_n, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
