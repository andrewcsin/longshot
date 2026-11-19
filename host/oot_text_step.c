/* (longshot) The Insert menu's Text speed and Text size, at the hook site textStep (nx2/sites/: the letters' block of
   f_80b1e140, a text pane's LetterAnimControl step, once its letter count is known to be nonzero).

   Text speed: the step's time argument (s0) moves the letters' clock (+0x60 += rate +0x4c * time, the rate from the
   message's speed tag) and the pauses' timer (+0x58 -= time); hos_text_scale (host/nn_vi.c) multiplies it, 1.0 as shipped,
   so at Normal the register is left as it is. The auto-advance timer (+0x5c, read before the site) keeps the game's time.
   A huge scale shows a page at once (one frame per pause), as the game's own skip on A without its flags.
   Text size: hos_oot_text_pane (host/oot_text_size.c) with the control, x19. */
#include "hook_sites.h"
#include <string.h>

extern volatile float hos_text_scale;
void hos_oot_text_pane(Ctx *c, uint64_t anim);

static int text_step(Ctx *c, void *user) {
    (void)user;
    if (hos_text_scale != 1.0f) {
        float t;
        uint32_t u;
        memcpy(&t, c->vreg[0], 4);
        t *= hos_text_scale;
        memcpy(&u, &t, 4);
        c->vreg[0][0] = u, c->vreg[0][1] = 0;   /* (an FMUL's scalar write: the rest of the register zeroed) */
    }
    hos_oot_text_pane(c, c->x[19]);
    return 0;
}
HOS_SITE("textStep", text_step)
