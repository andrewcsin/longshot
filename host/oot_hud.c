/* The canvas hook reads the renderer's restart-tracked startup value, not the row saved for the next start. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

int rx_option(int id, int otherwise);

/* 1 when this run is Hidden. HUD mode takes a restart, so host/rx_backend.c rx_start sets it once, when the renderer is
   chosen (rx_option answers from then on). Before that, and without the Vulkan back end, it stays 0: Normal. The hooks
   (nx2/oot_wide.py HUD_HIDE, hos_oot_hud_screen) read only this, so Normal costs one load. */
volatile int hos_oot_hud_hide;

void hos_oot_hud_start(void) {
    hos_oot_hud_hide = rx_option(HOS_OPT_HUD_MODE, 1) == 0;
}

/* MapMenu_00's screen (UIMapMenuScreen, vtable 0x84c08300) is both the minimap and the pause menu's map. The game's
   SeqOneShotOpenMapMenu writes which form it opens at +0x2350 (IsMiniMap: 1 the minimap, 0 the pause menu's map; #711
   reads the same byte) before it asks the screen to open. Read at each update of the screen in the running supported
   build: 1 through play; 0 from the pause menu map's first update, through its opening slide (N_MapIcon_00's x runs
   from 80 to 0 then, so the icon pane's place would call it the minimap); 1 again from the minimap's reopening.
   Do not skip the screen update: it also advances the transition from minimap to full map. */
#define MAP_SCREEN_VTABLE 0x84c08300ULL
#define MAP_IS_MINI 0x2350
static uint64_t minimap_canvas(Ctx *c, uint64_t screen) {
    if (!screen || recomp_load64(c, screen) != MAP_SCREEN_VTABLE) return 0;
    return recomp_load8(c, screen + MAP_IS_MINI) == 1 ? screen + 0x1b8 + 8 : 0;
}

/* f_802f1380 emits this screen's UI while updating it. The two stored projection matrices begin at canvas+8 and
   canvas+72 (checked in the running supported build); the second has flipped Y. Collapse their X/Y coefficients
   only for this call, then restore them bit for bit. No retained pointers, cached visibility or saved-state writes. */
void hos_oot_hud_screen(Ctx *c, A64Fn update) {
    if (!hos_oot_hud_hide) { update(c); return; }   /* Normal: no guest reads or writes */
    const uint64_t canvas = minimap_canvas(c, c->x[0]);
    if (!canvas) { update(c); return; }
    static const unsigned indices[] = {0, 5, 16, 21};
    uint32_t saved[4];
    float f[4];
    for (unsigned i = 0; i < 4; i++) saved[i] = recomp_load32(c, canvas + 4 * indices[i]);
    memcpy(f, saved, sizeof f);
    if (!(f[0] > 0 && isfinite(f[0]) && f[0] == f[2] && f[1] > 0 && isfinite(f[1]) && f[3] == -f[1])) {
        update(c);   /* an unknown projection is not a gameplay HUD */
        return;
    }
    static atomic_int said;   /* (the readback that Hidden reached a gameplay canvas: once a run) */
    if (!atomic_exchange(&said, 1)) hos_log("hud: Hidden: the gameplay HUD's map hidden (the first time this run)");
    for (unsigned i = 0; i < 4; i++) recomp_store32(c, canvas + 4 * indices[i], 0);
    update(c);
    for (unsigned i = 0; i < 4; i++) recomp_store32(c, canvas + 4 * indices[i], saved[i]);
}
