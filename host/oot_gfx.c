/* The Insert menu's view distances (Graphics > Detail): Foliage distance, Object detail, Shadow distance and Contact
   shadows. hotoni's Graphics-Menu mod for the console changes these from a hook in the render setup (main+0x31d3200);
   nx2/oot_gfx.py calls hos_oot_gfx there once a frame, and hos_oot_gfx_lod / hos_oot_gfx_dist at the eight places the
   game works out a model's level of detail.

   Each value is the game's times the row's percentage. The game's own value is kept and scaled every frame, so a change
   never compounds, a value the game writes again is taken as its own, and 100% gives the game's back. Every object is
   followed from its root through its vtables: one that is not what it should be is left alone. Until a row first leaves
   its default nothing of the game is read or written. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include <string.h>

int rx_option(int id, int otherwise);

#define MAIN(off) (0x80020000ULL + (off))
#define FOLIAGE_ROOT MAIN(0x4e22540)
#define SCENE_ROOT   MAIN(0x4e3e258)
#define VT_ROOT      MAIN(0x4b24800)
#define VT_ROOT_SUB  MAIN(0x4b24a70)
#define VT_HOLDER    MAIN(0x4bf9010)
#define VT_FOLIAGE   MAIN(0x4b23228)
#define VT_FOL_PARAM MAIN(0x4b235d0)
#define VT_SCENE     MAIN(0x4b895b0)
#define VT_RENDER    MAIN(0x4b8bc00)
#define VT_CHAR_SH   MAIN(0x4b8a3e8)
#define VT_CHAR_SH_P MAIN(0x4b86828)
#define VT_SHADOW    MAIN(0x4b8a0a8)

typedef struct {
    uint64_t at;
    int n;
    float orig[8];
    float last;
    int valid;
} Scaled;

static float getf(Ctx *c, uint64_t a) { uint32_t b = recomp_load32(c, a); float f; memcpy(&f, &b, 4); return f; }
static void putf(Ctx *c, uint64_t a, float f) { uint32_t b; memcpy(&b, &f, 4); recomp_store32(c, a, b); }

/* n floats at a, the game's times scale: taken again from the game when the object is another or the game wrote them */
static void scale_floats(Ctx *c, Scaled *s, uint64_t a, int n, float scale) {
    if (!s->valid || s->at != a || getf(c, a) != s->last) {
        s->at = a, s->n = n, s->valid = 1;
        for (int i = 0; i < n; i++) s->orig[i] = getf(c, a + 4 * i);
    }
    for (int i = 0; i < s->n; i++) {
        const float v = s->orig[i] * scale;
        if (getf(c, a + 4 * i) != v) putf(c, a + 4 * i, v);
    }
    s->last = getf(c, a);
}

/* the object a slot points to, if its vtable is vt */
static uint64_t linked(Ctx *c, uint64_t slot, uint64_t vt) {
    const uint64_t o = recomp_load64(c, slot);
    return o && recomp_load64(c, o) == vt ? o : 0;
}

static Scaled fol_a, fol_b, shadow, char_sh;
static int active, contact_off;

void hos_oot_gfx(Ctx *c) {
    const int fol = rx_option(HOS_OPT_GFX_FOLIAGE, 100), sha = rx_option(HOS_OPT_GFX_SHADOWS, 100);
    const int contact = rx_option(HOS_OPT_GFX_CONTACT_SHADOWS, 1);
    if (!active && fol == 100 && sha == 100 && contact) return;
    active = 1;
    const float F = fol / 100.0f, S = sha / 100.0f;

    const uint64_t root = linked(c, FOLIAGE_ROOT, VT_ROOT);
    const uint64_t sub = root ? linked(c, root + 0xf0, VT_ROOT_SUB) : 0;
    const uint64_t holder = sub ? linked(c, sub + 0x2a90, VT_HOLDER) : 0;
    const uint64_t foliage = holder ? linked(c, holder + 0x150, VT_FOLIAGE) : 0;
    if (foliage) {
        const uint64_t a = linked(c, foliage + 0x40, VT_FOL_PARAM), b = linked(c, foliage + 0x48, VT_FOL_PARAM);
        if (a) scale_floats(c, &fol_a, a + 0x38, 8, F); else fol_a.valid = 0;
        if (b) scale_floats(c, &fol_b, b + 0x38, 8, F); else fol_b.valid = 0;
    }

    const uint64_t scene = linked(c, SCENE_ROOT, VT_SCENE);
    const uint64_t render = scene ? linked(c, scene + 0x1e8, VT_RENDER) : 0;
    if (render) {
        const uint64_t ch = linked(c, render + 0xba8, VT_CHAR_SH);
        const uint64_t chh = ch ? linked(c, ch + 0xc18, VT_HOLDER) : 0;
        const uint64_t chp = chh ? linked(c, chh + 0x150, VT_CHAR_SH_P) : 0;
        if (chp) scale_floats(c, &char_sh, chp + 0x90, 2, S); else char_sh.valid = 0;   /* the game's 30 m and 25 m */
        const uint64_t sh = linked(c, render + 0xb30, VT_SHADOW);
        if (sh) scale_floats(c, &shadow, sh + 0xb4, 1, S); else shadow.valid = 0;   /* the game's 160 m */
        const uint64_t ss = recomp_load64(c, render + 0xc08);
        if (ss) {
            const uint64_t flags = recomp_load8(c, ss + 0x318);
            if (!contact && (flags & 1)) recomp_store8(c, ss + 0x318, flags & ~1ULL), contact_off = 1;
            else if (contact && contact_off) recomp_store8(c, ss + 0x318, flags | 1), contact_off = 0;
        }
    }
}

/* Object detail: the model's LOD scale in s<s>, which the game multiplies by LodStartDistCoefForConsole next */
void hos_oot_gfx_lod(Ctx *c, int s, uint64_t model) {
    const int obj = rx_option(HOS_OPT_GFX_OBJECTS, 100);
    if (obj == 100 || !model) return;
    float f;
    memcpy(&f, c->vreg[s], 4);
    f *= obj / 100.0f;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    a64_vset64(c->vreg[s], bits);
}

/* the same factor on MaxLevelDistScale, but not for models that fade between their levels (trees, +0x8b bit 0): those
   vanish when it is raised */
void hos_oot_gfx_dist(Ctx *c, int s, uint64_t model) {
    if (model && !(recomp_load8(c, model + 0x8b) & 1)) hos_oot_gfx_lod(c, s, model);
}
