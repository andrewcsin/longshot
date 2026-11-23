/* (longshot) The renderer's features on the game's hook sites (game/sites/sites.toml, game/sites.def): the scene's
   format for Native HDR, the dynamic resolution's paths and the fixed path's scale. They read and write the host's own
   variables (host/nn_vi.c sets them at each present from the Insert menu's rows), so they are the host's C: the game
   side installs them as its engine callbacks on those sites (game/crates/oot's engine, through host-sys's
   host_sys::sites). Each is what the old builder's text patch put at that place, with the answer the site's form reads
   (docs/dev/reference/hooks.md). They were game/oot_sites.c's until the game side's C went. */
#include "game_host.h"

extern volatile int hos_scene_rgba16f;   /* (host/nn_vi.c: Native HDR with the PsychoV35 tone mapper) */

/* render.sceneFormat (replace mov w9, #0x1a): RGBA16F (44) in place of R11G11B10F (26) while the switch is on */
int hos_site_scene_format(Ctx *A64_NOESC c) {
    c->x[9] = hos_scene_rgba16f ? 0x2cULL : 0x1aULL;
    return 0;
}

extern volatile int hos_fixed_resolution, hos_dynres_runs;   /* (host/nn_vi.c) */
extern volatile uint32_t hos_fixed_scale_bits;

/* dynres.fixedPath (branch, before tbz w8, #0 to the fixed path): taken while the host holds the fixed path */
int hos_site_dynres_fixed_path(Ctx *A64_NOESC c) {
    (void)c;
    return hos_fixed_resolution;
}

/* dynres.dynamicFrame (before the instruction after the test: the dynamic path's frames) */
int hos_site_dynres_dynamic_frame(Ctx *A64_NOESC c) {
    (void)c;
    hos_dynres_runs++;
    return 0;
}

/* dynres.fixedScale (replace mov w9, #0x3f800000): w9 = the fixed path's scale, 1.0 as shipped */
int hos_site_dynres_fixed_scale(Ctx *A64_NOESC c) {
    c->x[9] = hos_fixed_scale_bits;
    c->x[9] &= 0xFFFFFFFFULL;
    return 0;
}

extern volatile uint64_t hos_res_module;   /* (host/nn_vi.c: f_831f3200's object, whose +0xe5c is the 3D's scale) */

/* render.fixedScaleApply (before the update of +0xe2c): on the fixed path, a recompute asked for (w8 bit 3) while the 3D's
   scale (+0xe5c) is not the chosen one (scale * +0xe58 / +0xe50): a recompute every frame remade the targets */
int hos_site_fixed_scale_apply(Ctx *A64_NOESC c) {
    if (hos_fixed_resolution) {
        union { uint32_t u; float f; } now = {(uint32_t)recomp_load32(c, c->x[20] + 3676)}, want = {hos_fixed_scale_bits},
            e50 = {(uint32_t)recomp_load32(c, c->x[20] + 3664)}, e58 = {(uint32_t)recomp_load32(c, c->x[20] + 3672)};
        const float d = now.f - (e50.f != 0 ? want.f * e58.f / e50.f : want.f);
        if (d > 1e-4f || d < -1e-4f) c->x[8] |= 8;
    }
    return 0;
}

/* render.fixedScaleFlags (after ldr x8, [x20, #0xe20]): the object for the host; on the fixed path the flags' bits 3/4 (a
   hardcoded 0.75 / 0.5) not looked at */
int hos_site_fixed_scale_flags(Ctx *A64_NOESC c) {
    hos_res_module = c->x[20];
    if (hos_fixed_resolution) c->x[8] &= ~0x18ULL;
    return 0;
}
