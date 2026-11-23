/* (longshot) The Insert menu's Text speed and Text size, at the hook sites in game/sites/sites.toml.

   f_80b1e140 steps the LetterAnimControl (x19) of text panes with "LetterAnimOn" user data (dialogue, Navi, signs).
   text.paneSize updates the pane before its animation can skip advancing the letters.

   text.letterStep runs after the pane's letter count is loaded (w9, +0x6e). With letters, hos_text_scale multiplies s0,
   the step's time. This affects the letters' clock and pauses' timer. The auto-advance timer keeps the game's time.
   With no letters the game returns without using s0. */
#include "game_host.h"   /* (what the host gives the game: host/game_host.h) */
#include "sites.h"
#include <string.h>

extern volatile float hos_text_scale;
void hos_oot_text_pane(Ctx *c, uint64_t anim);

int hos_text_pane_size(Ctx *A64_NOESC c) {
    hos_oot_text_pane(c, c->x[19]);
    return 0;   /* (a before site does not read the answer) */
}

int hos_text_letter_step(Ctx *A64_NOESC c) {
    if ((uint32_t)c->x[9] == 0) return 0;   /* (no letters: the game goes to its return, past the letters' block) */
    if (hos_text_scale != 1.0f) {   /* (s0: the low 32 bits of v0, the rest of the register zeroed, as the lift writes s0) */
        float t;
        uint32_t u;
        memcpy(&t, c->vreg[0], 4);
        t *= hos_text_scale;
        memcpy(&u, &t, 4);
        c->vreg[0][0] = u;
        c->vreg[0][1] = 0;
    }
    return 0;   /* (an after site does not read the answer) */
}
