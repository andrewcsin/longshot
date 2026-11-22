/* (longshot) What mods give the renderer for their graphics, beside texture packs (MkwVkHost version 45, gpu/vk/vk_api.h):
   screen effects (longshot/gfx, host/modapi/gfx.c, drawn by gpu/vk/vk_effects.cpp) and render-target recipes
   (host/modapi/recipes.c, applied where the renderer already sizes that target). Plain C, no Vulkan: the host includes it to
   check what a mod asks for against the renderer's own lists. The rules: docs/dev/reference/architecture.md#screen-effects
   and #render-target-recipes; for authors assets/modding/docs/gfx.md and assets/modding/docs/textures.md#recipes. */
#ifndef LONGSHOT_MOD_GFX_H
#define LONGSHOT_MOD_GFX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- screen effects ---- */

/* Where an effect runs (lsapi_effect_point's order): on the gameplay upscale's input (the scene at the render size), on its
   output (the picture at the output size, before the game's HUD), and after those, still before the HUD */
enum { MKWVK_FX_BEFORE_UPSCALE, MKWVK_FX_AFTER_UPSCALE, MKWVK_FX_BEFORE_HUD, MKWVK_FX_POINTS };
/* What the renderer says of an effect (MkwVkHost.fx_note; lsapi_effect_state's order) */
enum { MKWVK_FX_WAITING, MKWVK_FX_RUNNING, MKWVK_FX_STOPPED, MKWVK_FX_UNSUPPORTED };
enum {
    MKWVK_FX_MAX = 32,            /* effects of every mod together */
    MKWVK_FX_PER_MOD = 8,
    MKWVK_FX_PARAM_BYTES = 128,   /* a shader's push constants: its params block (fx_spirv.h FX_PARAM_BYTES) */
    MKWVK_FX_MOD = 64             /* bytes of the mod's id kept for the log, with its NUL */
};

/* One effect as the host lists it (fx_list), in the order the renderer runs them: by point, then the mods' load order, then
   the order they were made in. A copy: nothing in it points into the host */
typedef struct MkwVkEffect {
    uint32_t id;          /* the host's, never 0, never used again for another effect */
    uint32_t revision;    /* changes when its params or its switch change */
    int point;            /* MKWVK_FX_* */
    int on;               /* 0: switched off by the mod (Effect.setEnabled): nothing of it runs */
    uint32_t push_bytes;  /* of params, the shader's block's size */
    uint8_t params[MKWVK_FX_PARAM_BYTES];
    char mod[MKWVK_FX_MOD];
} MkwVkEffect;

/* The GPU time an effect may take a frame before the renderer stops it for the session (RX_VK_FX_BUDGET_US over it) */
#define MKWVK_FX_BUDGET_US 2000u

/* ---- render-target recipes ---- */

/* The targets a recipe may size: the renderer's own list. Each is one the renderer or the host already sizes for a setting
   of its own, and a recipe only picks one of the sizes that setting has. Nothing else is scalable, so nothing a recipe asks
   for can make the game draw into a target of a size its code was not run with */
enum { MKWVK_TARGET_SUN_SHADOW, MKWVK_TARGETS };
static const char *const mkwvk_target_names[MKWVK_TARGETS] = {"sunShadow"};
/* Each target's sizes as scales of the game's own, smallest first, and how many. sunShadow: the sun's shadow cascades at the
   game's own sizes, 1600 (its own, 1x), 2200 and 3072 (the Insert menu's Shadow resolution: Game's, High, Highest;
   host/oot_shadow.c) */
enum { MKWVK_TARGET_SIZES_MAX = 4 };
static const double mkwvk_target_scales[MKWVK_TARGETS][MKWVK_TARGET_SIZES_MAX] = {{1.0, 2200.0 / 1600.0, 3072.0 / 1600.0}};
static const int mkwvk_target_sizes[MKWVK_TARGETS] = {3};
static const int mkwvk_target_pixels[MKWVK_TARGETS][MKWVK_TARGET_SIZES_MAX] = {{1600, 2200, 3072}};

/* The target of that name (case matters, as in a manifest), or -1 */
static inline int mkwvk_target_find(const char *name) {
    for (int t = 0; name && t < MKWVK_TARGETS; t++) {
        const char *a = mkwvk_target_names[t], *b = name;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return t;
    }
    return -1;
}

/* The size a recipe's scale gives target t: the largest the target has that is not more than the scale asks (5% over is
   taken: 2 gives 3072, the game's 1.92), as its index in mkwvk_target_scales; -1 for a scale below 1 or past 4, or not
   finite. A recipe never makes a target smaller than the game's own, and never larger than asked */
static inline int mkwvk_target_level(int t, double scale) {
    if (t < 0 || t >= MKWVK_TARGETS || !(scale >= 1.0 && scale <= 4.0)) return -1;
    int best = 0;
    for (int i = 0; i < mkwvk_target_sizes[t]; i++)
        if (mkwvk_target_scales[t][i] <= scale * 1.05) best = i;
    return best;
}

#ifdef __cplusplus
}
#endif

#endif
