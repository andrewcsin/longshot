/* The Insert menu's Field of view, as a percentage of the game's current vertical
   angle. The hook site camera.lens calls this after the angle load, before the game builds its
   projection (including the cached half-angle tangent used by CPU culling).

   Only camera zero's gameplay view is adjusted. Event cameras keep their authored
   angle. The source camera is never written: zooms still vary with the game, each
   update starts from its own angle, and 100% restores it on the next update. */
#include "hos.h"
#include "game/camera.h"   /* (a script mod's camera: the angle recorded, and an override's put in its place) */
#include "../gpu/vk/vk_api.h"
#include <math.h>
#include <string.h>

int rx_option(int id, int otherwise);

void hos_oot_fov(Ctx *c, uint64_t camera) {
    int percent = rx_option(HOS_OPT_FOV, 100);
    if (percent < 50 || percent > 150) percent = 100;
    /* (a mod's camera: host/game/camera.h; with no mod watching, one relaxed load) */
    const int mods = game_camera_active();
    if ((percent == 100 && !mods) || !camera) return;

    const uint64_t views = recomp_load64(c, camera + 0x18);
    const uint64_t view = views ? recomp_load64(c, views + 8) : 0;
    if (!view || recomp_load64(c, view) != 0x84c18a88ULL) return;   /* sead::LookAtCamera */

    /* CameraMgr's first camera supplies the gameplay view (hos_main.c's free view
       uses the same ownership check). Portraits, reflections and UI stay alone. */
    const uint64_t singleton = recomp_load64(c, 0x84ca6bc0ULL);
    const uint64_t manager = singleton ? recomp_load64(c, singleton) : 0;
    const uint64_t cameras = manager && recomp_load32(c, manager + 32) ? recomp_load64(c, manager + 40) : 0;
    const uint64_t main_camera = cameras ? recomp_load64(c, cameras) : 0;
    if (!main_camera || recomp_load64(c, main_camera + 120) != view) return;

    const uint64_t event_singleton = recomp_load64(c, 0x84c9e090ULL);
    const uint64_t events = event_singleton ? recomp_load64(c, event_singleton) : 0;
    if (events && recomp_load64(c, events + 104)) return;

    float angle;
    memcpy(&angle, c->vreg[0], sizeof angle);
    if (!isfinite(angle) || angle <= 0.0f || angle >= 3.141592654f) return;
    /* Keep the vertical lens within 5..140 degrees even during an extreme zoom. */
    if (percent != 100) angle = fminf(2.443460953f, fmaxf(0.087266463f, angle * ((float)percent / 100.0f)));
    /* (a mod's camera.override with a field of view puts its own here, 5..140 degrees already: host/modapi/camera.c) */
    const int replaced = mods && game_camera_fov_hook(&angle);
    if (percent == 100 && !replaced) return;   /* (only seen: the register is the game's, untouched) */
    uint32_t bits;
    memcpy(&bits, &angle, sizeof bits);
    a64_vset64(c->vreg[0], bits);
}
