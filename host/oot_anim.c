/* (longshot) HOS_NATIVE_ANIM: the game's skeletal animation maths on host code (host/anim_kernels.c). On by default.

   nx2/oot_patches.py (patch_anim) puts "if (hos_anim_<address>(c, f_<address>)) return;" first in the lifted routines:
   - f_814f6c60 (main+0x14d6c60; NintendoWare g3d's additive blend of one bone, its rotation as three angles; called by
     f_814f59a0 and f_814f63a0 for each bone of an animation: x0 the blender, whose byte +0xc bit 0 is its multiplicative
     scale mode; x1 the blended records, 80 bytes a bone; x2 the bone's animation result, 48 bytes; w3 the bone; s0 the
     weight). It writes the 0x48 bytes of the record x1 + 0x50 * w3 and calls powf only in the multiplicative mode.
   - f_814f7080 (main+0x14d7080; the same blend for results whose rotation may be a quaternion; called by f_814f5a60 for
     each bone, same arguments). Both blends are also entries of g3d's blend table (0x8489a8a8, through the slot
     0x84cb4e90), called from f_814f9000 at three places, none of which reads a scratch register or NZCV after the call.
   - f_814f5430 (main+0x14d5430; one bone's rotation to the three rows of its local matrix, for animations that are not
     blended; reached through the converter slot 0x84cb4e70 from f_802c8520 and f_814f5000, which read no scratch
     register after the call: x0 the 48 bytes out, x1 the bone's result). It writes the rows and returns 1 in x0.
   - f_81500200's two loops (main+0x14e0230 to +0x14e0530; the model's skinning matrix palette, under the render calc
     f_8009bb80): a hook just after the call that returns the palette buffer (x0; x19 the object, w20 its index), which
     on taking the loops sets x10 = sxtw(w20) (the one register the code after them reads) and jumps past them, and one
     at the label after them (check mode's compare). The calls before and after stay lifted.
   - f_814f0620 (main+0x14d0620; g3d's animation curves of one bone at a frame; called by the skeletal animation's calc
     routines f_814f3500, f_814f3620, f_814f3900, f_814f3d80 for each bone: x0 the bone's animation, x1 its result, x2
     its curves' cache records, s0 the frame). It writes each curve's value into the result and updates the cache
     records; below it run f_814ee4a0, f_814efd20, the frame wrap f_814efe40 and the key searches and cubic segments
     g3d's tables point at (anim_kernels.h says which the host takes).

     HOS_NATIVE_ANIM unset / 1  each on the host when it can be bit for bit the game's; anything else runs as lifted (a
                                decline writes nothing first)
     HOS_NATIVE_ANIM=0          every call runs as lifted, as on main (the hook asks the switch and returns at once)
     HOS_NATIVE_ANIM=check      both: the host kernel into a copy, then the lifted routine, then the two compared (the
                                lifted result is the one kept); a difference is logged. For a look in the game, slow

   What the host may take is anim_kernels.h's subset, under the lift's own gate for native float (a64_suyu.h FPX1,
   RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC already set): then the Arm routine raises no flag the guest has not
   seen, and the host leaves FPSR as it is. The routines return nothing: x0-x3 are as on entry (the game's do not write
   them), the other scratch registers and NZCV are the caller's to lose under the AArch64 calling convention (both direct
   callers read none of them after the call: they add, compare and branch on their own registers first). Every page a
   kernel wrote is marked for the GPU mirror (HOS_WRITTEN), as the lifted stores mark theirs. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "anim_kernels.h"
#include <stdlib.h>
#include <string.h>

enum { ANIM_OFF, ANIM_ON, ANIM_CHECK };

static int anim_mode(void) {
    static int mode = -1;
    int m = __atomic_load_n(&mode, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_ANIM");
        int unset = -1;
        m = !env_on_or("HOS_NATIVE_ANIM", 1) ? ANIM_OFF : (v && (v[0] | 0x20) == 'c') ? ANIM_CHECK : ANIM_ON;
        if (__atomic_compare_exchange_n(&mode, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("anim: the skeletal animation maths (f_814f6c60, f_814f7080, f_814f0620, f_814f5430, f_81500200) on the host%s "
                    "(HOS_NATIVE_ANIM)",
                    m == ANIM_CHECK ? ", each call checked against the lifted routine" : ", on by default; =0 runs them lifted");
    }
    return m;
}

/* the calls counted, and a line every ANIM_LOG_EVERY calls of a routine: how many the host took, and why the others ran
   lifted */
#define ANIM_LOG_EVERY 65536
enum { WHY_TAKEN, WHY_PATH, WHY_FLOAT_MODE, WHY_RANGE, WHY_OVERLAP, WHY_INPUT, WHY_DIFF, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = {"taken", "the other path", "FPCR/FPSR", "memory", "overlap", "inputs", "DIFFERENT"};
typedef struct AnimStats { const char *name; long counts[WHY_COUNT], calls; } AnimStats;
static AnimStats stats_blend = {.name = "f_814f6c60"}, stats_blend_quat = {.name = "f_814f7080"},
                 stats_curves = {.name = "f_814f0620"}, stats_rot = {.name = "f_814f5430"},
                 stats_palette = {.name = "f_81500200"};

static void anim_count(AnimStats *s, int why) {
    __atomic_fetch_add(&s->counts[why], 1, __ATOMIC_RELAXED);
    const long calls = __atomic_add_fetch(&s->calls, 1, __ATOMIC_RELAXED);
    if ((calls & (ANIM_LOG_EVERY - 1)) == 0) {
        long k[WHY_COUNT];
        for (int i = 0; i < WHY_COUNT; i++) k[i] = __atomic_load_n(&s->counts[i], __ATOMIC_RELAXED);
        const int check = anim_mode() == ANIM_CHECK;
        hos_log("anim: %s %ld calls: %s %ld, lifted for %s %ld, %s %ld, %s %ld, %s %ld, %s %ld%s%s %ld", s->name, calls,
                why_name[WHY_TAKEN], k[WHY_TAKEN], why_name[WHY_PATH], k[WHY_PATH], why_name[WHY_FLOAT_MODE], k[WHY_FLOAT_MODE],
                why_name[WHY_RANGE], k[WHY_RANGE], why_name[WHY_OVERLAP], k[WHY_OVERLAP], why_name[WHY_INPUT], k[WHY_INPUT],
                check ? ", checked: " : "", check ? why_name[WHY_DIFF] : "", check ? k[WHY_DIFF] : 0);
    }
}

static _Thread_local int anim_inside;   /* (check mode: the lifted routine called from here skips the hooks) */

/* (check mode: n bytes the host made against the lifted routine's, logged when they differ) */
static void anim_compare(AnimStats *s, int took, const uint8_t *mine, const uint8_t *game, size_t n) {
    if (took && memcmp(mine, game, n)) {
        size_t k = 0;
        while (mine[k] == game[k]) k++;
        hos_log("anim: %s DIFFERENT from the lifted routine: byte %#zx (host %02x, lifted %02x)", s->name, k, mine[k], game[k]);
        anim_count(s, WHY_DIFF);
    } else {
        anim_count(s, took ? WHY_TAKEN : WHY_INPUT);
    }
}

static int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/* A palette normally comes from a mapped GPU pool. With every page watched, the cheap host
   walk has exactly the same page set as the lifted groups; splitting it saves no copies. */
static int anim_all_watched(uint64_t a, uint64_t n) {
#ifdef A64_MARK_BITMAP
    uint64_t p = a >> 12, last = (a + n - 1) >> 12;
    while (p <= last) {
        const unsigned bit = (unsigned)(p & 7);
        const unsigned count = last - p + 1 < 8 - bit ? (unsigned)(last - p + 1) : 8 - bit;
        const uint8_t mask = (uint8_t)(((1u << count) - 1) << bit);
        if ((__atomic_load_n(&a64_gpu_pages[(p & (A64_DIRTY_PAGES - 1)) >> 3], __ATOMIC_ACQUIRE) & mask) != mask) return 0;
        p += count;
    }
#else
    (void)a, (void)n;
#endif
    return 1;
}

static void anim_palette_written(uint64_t a, uint64_t n, uint64_t obj) {
    if (!n) return;
    if (anim_all_watched(a, n)) {
        HOS_WRITTEN(hos_guest_range(a, n), n);
        return;
    }
    /* Mixed bitmap: preserve the lifted groups' start-page tests, including groups crossing
       into an unwatched page. The kernel has already validated these resource words. */
    uint64_t res;
    uint16_t counts[2];
    memcpy(&res, hos_guest_range(obj, 8), 8);
    memcpy(counts, hos_guest_range(res + 0x3a, 4), 4);
    unsigned smooth = counts[0], rigid = counts[1];
    for (; smooth >= 2; smooth -= 2, a += 96) A64_MARK(a, 96);
    if (smooth) { A64_MARK(a, 48); a += 48; }
    if (rigid & 1) { A64_MARK(a, 48); a += 48; rigid--; }
    for (; rigid; rigid -= 2, a += 96) {
        A64_MARK(a + 16, 16); A64_MARK(a + 32, 16); A64_MARK(a, 16);
        A64_MARK(a + 48, 4); A64_MARK(a + 52, 4); A64_MARK(a + 56, 4); A64_MARK(a + 60, 4);
        A64_MARK(a + 64, 16); A64_MARK(a + 80, 16);
    }
}

#define SINCOS_PTR 0x84cb4dc8ULL   /* (main's pointer to g3d's sine table) */

typedef int (*BlendKernel)(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w);

/* (both blends: the same arguments, the same memory, the same declines) */
static int blend_hook(Ctx *c, A64Fn lifted, AnimStats *s, BlendKernel kernel) {
    const int mode = anim_mode();
    if (!mode || anim_inside) return 0;
    const uint64_t blender = c->x[0], res = c->x[2];
    const uint64_t rec = c->x[1] + (uint64_t)((int64_t)(int32_t)c->x[3] * ANIM_RECORD);   /* (SMADDL) */
    const uint8_t *bl = (const uint8_t *)hos_guest_range(blender + 0xc, 1);
    if (!bl) return anim_count(s, WHY_RANGE), 0;
    if (bl[0] & 1) return anim_count(s, WHY_PATH), 0;   /* (the multiplicative scale mode, powf: lifted) */
    if (!RECOMP_FPX_OPEN(c)) return anim_count(s, WHY_FLOAT_MODE), 0;
    const uint8_t *tp = (const uint8_t *)hos_guest_range(SINCOS_PTR, 8);
    if (!tp) return anim_count(s, WHY_RANGE), 0;
    uint64_t table;
    memcpy(&table, tp, 8);
    const uint8_t *t = (const uint8_t *)hos_guest_range(table, ANIM_SINCOS_BYTES);
    const uint8_t *r = (const uint8_t *)hos_guest_range(res, ANIM_BLEND_RESULT);
    uint8_t *d = (uint8_t *)hos_guest_range(rec, ANIM_RECORD);
    if (!t || !r || !d) return anim_count(s, WHY_RANGE), 0;
    /* (the game reads the result and the blender's byte after it wrote the record's rows; the table and its pointer before
       any write: a record over any of them is left to it) */
    if (overlaps(rec, ANIM_RECORD, res, ANIM_BLEND_RESULT) || overlaps(rec, ANIM_RECORD, blender + 0xc, 1) ||
        overlaps(rec, ANIM_RECORD, table, ANIM_SINCOS_BYTES) || overlaps(rec, ANIM_RECORD, SINCOS_PTR, 8))
        return anim_count(s, WHY_OVERLAP), 0;
    float w;
    memcpy(&w, &c->vreg[0][0], 4);
    if (mode == ANIM_CHECK) {
        uint8_t mine[ANIM_RECORD];
        memcpy(mine, d, ANIM_RECORD);
        const int took = kernel(r, mine, t, w);
        anim_inside = 1;
        lifted(c);
        anim_inside = 0;
        anim_compare(s, took, mine, d, ANIM_RECORD);
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    if (!kernel(r, d, t, w)) return anim_count(s, WHY_INPUT), 0;
    if ((rec >> 12) == ((rec + 0x47) >> 12)) A64_MARK(rec, 0x48);
    else {
        /* The three lifted groups may start on different bitmap pages. */
        A64_MARK(rec + 32, 32); A64_MARK(rec, 32); A64_MARK(rec + 64, 8);
    }
    anim_count(s, WHY_TAKEN);
    return 1;
}

int hos_anim_814f6c60(Ctx *c, A64Fn lifted) { return blend_hook(c, lifted, &stats_blend, anim_blend_euler); }
int hos_anim_814f7080(Ctx *c, A64Fn lifted) { return blend_hook(c, lifted, &stats_blend_quat, anim_blend_7080); }

/* (the kernel's guest memory: the guest window) */
static void *anim_mem(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }

int hos_anim_814f0620(Ctx *c, A64Fn lifted) {
    AnimStats *const s = &stats_curves;
    const int mode = anim_mode();
    if (!mode || anim_inside) return 0;
    if (!RECOMP_FPX_OPEN(c)) return anim_count(s, WHY_FLOAT_MODE), 0;
    static _Thread_local AnimCurvesPlan plan;
    const uint64_t anim = c->x[0], result = c->x[1], cache = c->x[2];
    float frame;
    memcpy(&frame, &c->vreg[0][0], 4);
    const int took = anim_bone_curves(anim_mem, anim, result, cache, frame, &plan);
    if (mode == ANIM_CHECK) {
        anim_inside = 1;
        lifted(c);
        anim_inside = 0;
        if (took) {   /* (every record, and each result's last value, against what the lifted routine left) */
            for (uint32_t i = 0; i < plan.n; i++) {
                int last = 1;
                for (uint32_t j = i + 1; j < plan.n; j++) last &= plan.off[j] != plan.off[i];
                const uint8_t *g = (const uint8_t *)hos_guest_range(cache + 32ull * i, 32);
                const uint8_t *r = (const uint8_t *)hos_guest_range(result + plan.off[i], 4);
                if (!g || !r || memcmp(g, plan.rec[i], 32) || (last && memcmp(r, &plan.val[i], 4))) {
                    hos_log("anim: %s DIFFERENT from the lifted routine: curve %u of %u", s->name, i, plan.n);
                    anim_count(s, WHY_DIFF);
                    return 1;
                }
            }
        }
        anim_count(s, took ? WHY_TAKEN : WHY_INPUT);
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    if (!took) return anim_count(s, WHY_INPUT), 0;
    /* (the game's writes, in its order: a curve's record, then its value; no value lands on a record or on anything the
       routine reads, or the kernel declined; values may share bytes, and then the later one's stay, as in the game) */
    for (uint32_t i = 0; i < plan.n; i++) {
        if (plan.changed[i]) {
            uint8_t *const g = (uint8_t *)hos_guest_range(cache + 32ull * i, 32);
            memcpy(g, plan.rec[i], 32);
            A64_MARK(cache + 32ull * i, 32);
        }
        memcpy(hos_guest_range(result + plan.off[i], 4), &plan.val[i], 4);
        A64_MARK(result + plan.off[i], 4);
    }
    anim_count(s, WHY_TAKEN);
    return 1;
}

#define SIN_COEF_PTR 0x84ca2be8ULL   /* (main's pointers to g3d's sine and cosine polynomial coefficients) */
#define COS_COEF_PTR 0x84ca2bf0ULL

int hos_anim_814f5430(Ctx *c, A64Fn lifted) {
    AnimStats *const s = &stats_rot;
    const int mode = anim_mode();
    if (!mode || anim_inside) return 0;
    if (!RECOMP_FPX_OPEN(c)) return anim_count(s, WHY_FLOAT_MODE), 0;
    const uint64_t out = c->x[0], res = c->x[1];
    const uint8_t *sp = (const uint8_t *)hos_guest_range(SIN_COEF_PTR, 16);
    const uint8_t *r = (const uint8_t *)hos_guest_range(res, ANIM_BLEND_RESULT);
    uint8_t *d = (uint8_t *)hos_guest_range(out, 48);
    if (!sp || !r || !d) return anim_count(s, WHY_RANGE), 0;
    uint64_t sa, ca;
    memcpy(&sa, sp, 8), memcpy(&ca, sp + 8, 8);
    const uint8_t *sc = (const uint8_t *)hos_guest_range(sa, 20), *cc = (const uint8_t *)hos_guest_range(ca, 20);
    if (!sc || !cc) return anim_count(s, WHY_RANGE), 0;
    /* (the game reads everything before it writes the rows: no overlap matters) */
    if (mode == ANIM_CHECK) {
        uint8_t mine[48];
        memcpy(mine, d, 48);
        const int took = anim_rot_rows(r, mine, sc, cc);
        anim_inside = 1;
        lifted(c);
        anim_inside = 0;
        anim_compare(s, took, mine, d, 48);
        return 1;
    }
    if (!anim_rot_rows(r, d, sc, cc)) return anim_count(s, WHY_INPUT), 0;
    A64_MARK(out, 48);
    c->x[0] = 1;   /* (the game's return value) */
    anim_count(s, WHY_TAKEN);
    return 1;
}

/* f_81500200's loops. A thread's own scratch for the palette (1,024 matrices; more is left to the lifted loops), and in
   check mode what the kernel made, compared at the label after the loops with what they made */
#define PALETTE_MAX 1024
static _Thread_local uint8_t palette_scratch[PALETTE_MAX * 48];
static _Thread_local struct { int pending, took; uint64_t out; uint32_t bytes; } palette_check;

int hos_anim_81500200(Ctx *c) {
    AnimStats *const s = &stats_palette;
    const int mode = anim_mode();
    if (!mode || anim_inside) return 0;
    if (!RECOMP_FPX_OPEN(c)) return anim_count(s, WHY_FLOAT_MODE), 0;
    const uint64_t out = c->x[0];
    uint32_t bytes = 0;
    const int took = anim_skin_palette(anim_mem, c->x[19], out, palette_scratch, PALETTE_MAX * 48, &bytes);
    if (mode == ANIM_CHECK) {   /* (the lifted loops run; the label after them compares) */
        palette_check.pending = 1, palette_check.took = took, palette_check.out = out, palette_check.bytes = bytes;
        return 0;
    }
    if (!took) return anim_count(s, WHY_INPUT), 0;
    if (bytes) {
        uint8_t *const d = (uint8_t *)hos_guest_range(out, bytes);
        memcpy(d, palette_scratch, bytes);
        anim_palette_written(out, bytes, c->x[19]);
    }
    c->x[10] = (uint64_t)(int64_t)(int32_t)c->x[20];
    anim_count(s, WHY_TAKEN);
    return 1;
}

void hos_anim_81500200_exit(Ctx *c) {
    (void)c;
    if (!palette_check.pending) return;
    palette_check.pending = 0;
    const uint8_t *g = palette_check.bytes ? (const uint8_t *)hos_guest_range(palette_check.out, palette_check.bytes) : NULL;
    anim_compare(&stats_palette, palette_check.took && g, palette_scratch, g ? g : palette_scratch, palette_check.bytes);
}
