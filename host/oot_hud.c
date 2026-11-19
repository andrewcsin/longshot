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

static int hud_name(Ctx *c, uint64_t at, const char *name) {
    if (!at) return 0;
    for (unsigned i = 0; name[i]; i++)
        if (recomp_load8(c, at + i) != (unsigned char)name[i]) return 0;
    return recomp_load8(c, at + strlen(name)) == 0;
}

/* MapMenu_00 is both the minimap and the full map. #95 identifies the latter by N_MapIcon_00's origin at x=0.
   Its pane-array/name offsets come from that patch; screen+40 -> +128 is the layout path used by oot_menu.c.
   Checked in Market: the minimap's origin is (1490,-644); the full map's x stays 0 through its vertical slide.
   Do not skip the screen update: it also advances the transition from minimap to full map. */
static uint64_t minimap_canvas(Ctx *c, uint64_t screen) {
    if (!screen || recomp_load64(c, screen) != 0x84c08300ULL) return 0;
    const uint64_t wrapper = recomp_load64(c, screen + 40);
    const uint64_t layout = wrapper ? recomp_load64(c, wrapper + 128) : 0;
    const uint64_t res = layout ? recomp_load64(c, layout + 0xf8) : 0;
    if (!res || !hud_name(c, recomp_load64(c, res + 0x18), "MapMenu_00")) return 0;
    const uint32_t count = recomp_load32(c, layout + 0x13c) & 0xffff;
    const uint64_t names = recomp_load64(c, res + 0x20), panes = recomp_load64(c, layout + 0x100);
    if (!names || !panes || !count || count > 1024) return 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!hud_name(c, recomp_load64(c, names + 8ull * i), "N_MapIcon_00")) continue;
        const uint32_t bits = recomp_load32(c, panes + 0xb0ull * i + 0x4c);
        float x;
        memcpy(&x, &bits, sizeof x);
        return isfinite(x) && x > 1.0f ? screen + 0x1b8 + 8 : 0;
    }
    return 0;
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
