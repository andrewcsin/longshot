/* (longshot) The Insert menu's Text speed (0 Normal, 1 2x, 2 4x, 3 Instant), HOS_TEXT_SPEED=<0..3> over it. A feature module
   (host/features/, nx2/features.py): its handler, text_speed_step, is on the hook site textStep (nx2/sites/), the letters'
   block of f_80b1e140, a text pane's LetterAnimControl step, once its letter count is known to be nonzero.

   The step's time argument (s0) moves the letters' clock (+0x60 += rate +0x4c * time, the rate from the message's speed tag)
   and the pauses' timer (+0x58 -= time); the menu's choice multiplies it, so at Normal the register is left as it is. The
   auto-advance timer (+0x5c, read before the site) keeps the game's time. Instant's huge scale shows a page at once (one
   frame per pause), as the game's own skip on A without its flags. */
#include "hook_sites.h"
#include <stdlib.h>
#include <string.h>

int rx_option(int id, int otherwise);

enum { OPTION_TEXT_SPEED = 5 };   /* (rx_option 5: the menu's opts.text_speed, gpu/vk/vk_replay.cpp) */

/* A Text speed choice's scale: 1 for Normal and for anything out of range */
static float text_speed_scale(int v) {
    return v == 1 ? 2.0f : v == 2 ? 4.0f : v >= 3 ? 1e6f : 1.0f;
}

/* (textStep: host/features/text-speed/feature.toml) */
int text_speed_step(Ctx *c, void *user) {
    (void)user;
    static const char *volatile env;
    static volatile int looked;
    if (!looked) env = getenv("HOS_TEXT_SPEED"), looked = 1;   /* (game threads: env before looked; two first calls both read it) */
    const float scale = text_speed_scale(env && *env ? atoi(env) : rx_option(OPTION_TEXT_SPEED, 0));
    if (scale != 1.0f) {
        float t;
        uint32_t u;
        memcpy(&t, c->vreg[0], 4);
        t *= scale;
        memcpy(&u, &t, 4);
        c->vreg[0][0] = u, c->vreg[0][1] = 0;   /* (an FMUL's scalar write: the rest of the register zeroed) */
    }
    return 0;
}
