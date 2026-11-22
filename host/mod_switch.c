/* (longshot) The mods' ExeFS patches, switched at a start without a build.

   A mod's ExeFS patches are written into the game's code before it is translated (nx2/exefs_patches.py), so the code a
   mod changes is fixed when the game is built. For the mods that were in the mods folder then, the build translates that
   code both ways (nx2/exefs_switch.py): each such mod is a switch, a byte of hos_patch_on[], and every function its
   patches change looks at its switches when it is entered and runs the version for their state. This file sets the
   switches, once, before any of the game's code runs:

   - hos_patch_switch_offer, before hos_mods_init: tells mods.c what the translated game made of each switch of the
     build's plan (hos_patch_plan: its byte, or built in for good, or left out). Which patch file is of which switch is
     not here: the build's list has it (exefs_patches.txt, "code+switch<n>"), which every build writes again, while the
     translated game is kept from one build to the next as long as the patches' bytes are the same;
   - hos_patch_switch_apply, after it: sets hos_patch_on[] as mods.c found the mods and writes the game's memory to
     match. image.bin holds main as with every switch on; the table has, for every byte a switch writes, first what is
     there with every switch off, then each byte written there in the mods' order, with its switch (or as always there:
     a mod built in for good). Code can read its own bytes (a table in a code cave, a literal), and a mod's data writes
     are bytes like any other.

   A switch is never changed after this: the mod's files are indexed at the start too, and what a mod wrote into the
   game's data cannot be taken back while it runs. The tables are in a64_switch.c, which every lift writes (no switches:
   hos_patch_count 0, and nothing here does anything). */
#include "hos.h"
#include <stdint.h>
#include <stdio.h>

extern const uint32_t hos_patch_count, hos_patch_plan_count, hos_patch_write_count;
extern uint8_t hos_patch_on[];
extern const uint8_t hos_patch_plan[];
extern const uint64_t hos_patch_base;          /* (main's guest address: the places are offsets from it, which fit 32 bits) */
extern const uint32_t hos_patch_write_off[];
extern const uint8_t hos_patch_write_byte[], hos_patch_write_set[];

void hos_mods_switches(int sets, int plans, const uint8_t *plan, uint32_t writes, const uint32_t *write_off,
                       const uint8_t *write_set);   /* mods.c */
int hos_mods_switch_on(int set);
const char *hos_mods_switch_mod(int set);

enum { SET_GAME = 0xFF, SET_ALWAYS = 0xFE };   /* (hos_patch_write_set, as nx2/exefs_switch.py writes it) */

void hos_patch_switch_offer(void) {
    /* (the bytes too: each place's writers are in the build's list order, which mods.c compares with the list's now) */
    if (hos_patch_plan_count)
        hos_mods_switches((int)hos_patch_count, (int)hos_patch_plan_count, hos_patch_plan, hos_patch_write_count, hos_patch_write_off,
                          hos_patch_write_set);
}

void hos_patch_switch_apply(void) {
    if (!hos_patch_write_count) return;
    int on = 0;
    for (uint32_t k = 0; k < hos_patch_count; k++) {
        const char *mod = hos_mods_switch_mod((int)k);
        hos_patch_on[k] = hos_mods_switch_on((int)k) ? 1 : 0;
        on += hos_patch_on[k];
        if (*mod)
            hos_log("mods: %s: its ExeFS patches are %s at this start (built in behind a switch)", mod, hos_patch_on[k] ? "on" : "off");
        else
            hos_log("mods: a mod the game was built with is not in the mods folder as it was: its ExeFS patches are off at this "
                    "start (built in behind a switch)");
    }
    uint32_t set = 0, outside = 0;
    for (uint32_t i = 0; i < hos_patch_write_count; i++) {
        const uint8_t s = hos_patch_write_set[i];
        if (s != SET_GAME && s != SET_ALWAYS && !(s < hos_patch_count && hos_patch_on[s])) continue;
        uint8_t *p = (uint8_t *)hos_guest_range(hos_patch_base + hos_patch_write_off[i], 1);
        if (!p) {
            outside++;
            continue;
        }
        *p = hos_patch_write_byte[i];
        set++;
    }
    hos_log("mods: ExeFS patches: %d of %u switched mods on; %u bytes of the game's code and data set to match%s", on,
            (unsigned)hos_patch_count, (unsigned)set, outside ? " (some lie outside the game's memory: left)" : "");
}
