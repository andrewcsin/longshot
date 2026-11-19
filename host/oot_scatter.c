/* The Insert menu's Ground detail distance: how far the pebbles and small flowers on the ground are drawn, percent of
   the game's 35 m, its Auto resolved (gpu/vk/vk_menu.cpp menu_ground_detail). nx2/oot_scatter.py calls this after the
   foliage setup stored word 118, before the block from sp+0x168 reaches the GPU: word 37 (the fade's end, the culling
   compute's) scales by the setting, word 118 (the end squared, times word 119: the task and mesh stages') by its
   square, so the fade keeps its shape and moves out. Read each frame, so a change applies at once; at 100 nothing is
   written. The game's data is never written. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include <string.h>

int rx_option(int id, int otherwise);

static void scale_word(Ctx *c, uint64_t at, float by) {
    uint32_t bits = (uint32_t)recomp_load32(c, at);
    float v;
    memcpy(&v, &bits, sizeof v);
    if (!(v > 0.0f && v < 1e9f)) return;   /* (0 when the fade is off: left alone) */
    v *= by;
    memcpy(&bits, &v, sizeof bits);
    recomp_store32_sp(c, at, bits);
}

void hos_oot_scatter(Ctx *c) {
    const int percent = rx_option(HOS_OPT_GROUND_DETAIL, 100);
    if (percent <= 100 || percent > 400) return;
    const float s = (float)percent / 100.0f;
    scale_word(c, c->x[31] + 0x16c, s);       /* word 37 */
    scale_word(c, c->x[31] + 0x2b0, s * s);   /* word 118 */
}
