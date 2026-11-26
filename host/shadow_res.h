/* (issue 2274) The sun's shadow cascades on Highest, shared by the render targets' pool (host/nn_applet.c
   hos_rt_pool_size) and the Shadows system mod's Shadow resolution and cascade splits, which keep a copy of it in Rust
   (game/mods/shadows/src/wide.rs): the two must agree.

   The game fits each cascade around its slice of the view, and its view is wider at the sides on a picture wider than
   16:9 (host/hos_main.c): the nearest cascade covers more ground with the same texels, and its shadows come out coarse
   and flickering, worst at 32:9. On Highest (the game's 3072) the size is 4096 at 16:9 and narrower, and grows with a
   wider picture's shape: 4096 x (shape / 16:9)^0.3219 (the power that makes 32:9 5120), rounded up to a multiple of 8,
   at most 5120: 4512 at 3440 x 1440, 5120 at 32:9. Three layers of 4-byte depth: 3072 is 113 MB, 4096 201 MB, 4512 244
   MB, 5120 315 MB. The splits: cascade 1 ends at 45 m, and cascade 0 at 15 m at 16:9 and narrower, 12 m at 32:9 and
   wider, along the shape in between (13.97 m at 3440 x 1440): the wider view's nearest cascade kept shorter.
   HOS_SHADOW_RES=0 (or off) keeps the game's 3072; HOS_SHADOW_RES=<texels> (64 to 8192, rounded up to a multiple of 8)
   sets that size at every Shadow resolution. */
#ifndef HOS_SHADOW_RES_H
#define HOS_SHADOW_RES_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define HOS_SHADOW_RES_GAME 3072u      /* the game's highest */
#define HOS_SHADOW_RES_HIGHEST 4096u   /* Highest at 16:9 */
#define HOS_SHADOW_RES_WIDE 5120u      /* the most a wide picture's Highest takes, at 32:9 */
#define HOS_SHADOW_SPLIT1 45.0         /* where cascade 1 ends, in metres */

/* HOS_SHADOW_RES's text: -1 off (0, off, false, no), a size forced (64 to 8192, rounded up to a multiple of 8), or 0:
   unset, or not understood (*bad then 1). */
static inline int hos_shadow_res_switch(const char *e, int *bad) {
    if (bad) *bad = 0;
    if (!e || !*e) return 0;
    if (!strcmp(e, "0") || !strcmp(e, "off") || !strcmp(e, "false") || !strcmp(e, "no")) return -1;
    char *end;
    const unsigned long v = strtoul(e, &end, 10);
    if (end != e && !*end && v >= 64 && v <= 8192) return (int)((v + 7) & ~7UL);
    if (bad) *bad = 1;
    return 0;
}

/* A picture w x h's shape over 16:9's: 1 for 16:9 within 1 % (host/hos_main.c's), narrower, or none known (0 x 0). */
static inline double hos_shadow_shape(uint32_t w, uint32_t h) {
    if (!w || !h) return 1.0;
    const double shape = (double)w / (double)h / (16.0 / 9.0);
    return shape <= 1.01 ? 1.0 : shape;
}

/* Highest's size for a picture w x h. */
static inline uint32_t hos_shadow_res_wide(uint32_t w, uint32_t h) {
    const double shape = hos_shadow_shape(w, h);
    if (shape <= 1.0) return HOS_SHADOW_RES_HIGHEST;
    const double power = log(1.25) / log(2.0);   /* (5120 / 4096 at twice 16:9's width) */
    const uint32_t n = (uint32_t)ceil(HOS_SHADOW_RES_HIGHEST * pow(shape, power) / 8.0) * 8u;
    return n > HOS_SHADOW_RES_WIDE ? HOS_SHADOW_RES_WIDE : n < HOS_SHADOW_RES_HIGHEST ? HOS_SHADOW_RES_HIGHEST : n;
}

/* Where cascade 0 ends by default for a picture w x h, in metres: 15 at 16:9, 12 at 32:9, linear in the shape between. */
static inline double hos_shadow_split0(uint32_t w, uint32_t h) {
    const double shape = hos_shadow_shape(w, h);
    return shape >= 2.0 ? 12.0 : 15.0 - 3.0 * (shape - 1.0);
}

/* What a sun map of n texels a side takes over 3072's, rounded up to a MB: 0 for 3072 and less. */
static inline uint64_t hos_shadow_res_extra(uint32_t n) {
    if (n <= HOS_SHADOW_RES_GAME) return 0;
    const uint64_t more = (uint64_t)n * n * 12 - (uint64_t)HOS_SHADOW_RES_GAME * HOS_SHADOW_RES_GAME * 12;
    return (more + 0xfffff) & ~0xfffffULL;
}
#endif
