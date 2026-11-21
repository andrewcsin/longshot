/* (longshot) HOS_NATIVE_VFX: the game's particle effect routines (NintendoWare vfx3) that have a host version, on host
   code (host/vfx_kernels.c, host/vfx_create.c, host/vfx_emitter.c), bit for bit the game's. On by default.

   nx2/oot_patches.py (patch_vfx) splices the hooks into the lifted code:
   - f_81281850, the gravity module's per-emitter step (called through the emitter module table, slot 0x338, from the
     emitter update f_8125f0e0; x0 the module, x1 the update context, s0 the frame's time factor): powf(air resistance,
     s0) to [x0+0x98] and the gravity step, turned into world coordinates when the module says so, to [x0+0x9c..0xa8).
     First in the function: "if (hos_vfx_81281850(c, f_81281850)) return;".
   - f_81260600, an emitter's per-frame buffer update and draw constants (called from f_81270c20 for each emitter: x0 the
     emitter, x1 the caller's context {system, emitter set, ., buffer index}): three buffer copies, two int triples, the
     0x1d0-byte draw constant block, then the emitter's module calls through four tables and f_812ad6a0. The whole
     routine is done here in the game's order: its stack frame as the game's (the saved registers; x30 unsigned, as the
     lift stores it), the copies, the block, the context struct in the frame, the module calls as lifted code
     (a64_icall, with x0 / x1 / x29 / x30 / SP as the game's), the epilogue loaded from the frame, NZCV = Z C (the game's
     last flag setter is the end check's cmp of 0 or f_812ad6a0's loop count). First in the function.
   - f_812eed00, the effect resources' u16 placement arrays (an effect's resource set up: area loads, first spawns;
     host/vfx_create.c): the allocator's calls lifted, the two searches by a hash table (they are quadratic in the
     game), the same bytes. First in the function. Check mode: the lifted routine, then its array against the
     host's from the same list.
   - f_812ef8c0, the effect resources' entry arrays (the same pattern, beside f_812eed00 in EmitterSetResource::Initialize;
     host/vfx_create.c): the allocator's calls lifted, the search by a hash table, the sort on the host; with a kept
     count already set or another stride the game's loop and its own sort run as they are. First in the function. Check
     mode: the lifted routine, then its entries and count against the host's from the same list (a new object's).
   - f_8127a980, the initial-velocity module's per-particle emit callback (host/vfx_velocity.c: every path, the random
     generator's draws on a copy of its state for the image's TinyMt class, the output store absorbed; declined before
     any write otherwise), first in the function. Check mode: what it writes kept aside, the host's routine run and its
     bytes set aside, everything put back, the lifted routine run (kept), compared.
   - f_8128b800, an emitter's time-based emission step (host/vfx_emission.c: the whole routine, fmodf and five getters
     absorbed, the generator's draws and the per-particle loop f_812618c0 as lifted code; its rotation block by a
     kernel, else by the lift's own statements, cut by nx2/oot_patches.py and handed to the hook), first in the function.
     Check mode: the routine on the host (it calls the game's code, which must run once), and each rotation block by
     the kernel aside, then by the lift's statements (kept), compared; the rest of the routine is proven offline.
   - f_8125f0e0, an emitter's per-frame update (host/vfx_emitter.c: the whole routine, its 34 calls as lifted code), with
     its matrix block (0x8125f840..0x8125fad8, and the twin at 0x8125fc7c: the emitter's rotation-scale rows to
     x20+0xa80.., the matrix at x24 copied to x20+0xb00..) by host/vfx_kernels.c where that is the game's bits, else by
     the lift's own statements of the block, which nx2/oot_patches.py cuts out of f_8125f0e0 at build time and hands to
     the hook: "if (hos_vfx_8125f0e0(c, f_8125f0e0, vfx_lifted_rows_8125f840)) return;", first in the function.

     HOS_NATIVE_VFX unset / 1  each on the host where it is the game's bits; anything else runs as lifted (a decline
                               writes nothing first)
     HOS_NATIVE_VFX=0          every call runs as lifted, as on main (the hook asks the switch and returns at once)
     HOS_NATIVE_VFX=check      each call checked against the lifted code (whose result is kept); a difference is
                               logged. f_81260600: its block, triples, word and copies planned, then the lifted routine
                               run and its block and triples compared (the module calls run once, lifted). f_8125f0e0:
                               the host's routine, each matrix block by the kernel kept aside, then by the lift's
                               statements (kept), compared. For a look in the game, slow

   The gate is the lift's own for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC already set); the
   kernels' rule is in host/vfx_kernels.c. A `vfx:` line every 65536 calls of each counts the calls taken and why the
   others ran lifted. Every page written is marked for the GPU mirror (HOS_WRITTEN), as the lifted stores mark theirs. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "vfx_kernels.h"
#include "vfx_emitter.h"
#include "vfx_velocity.h"
#include "vfx_emission.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VFX_MODE_OFF, VFX_MODE_ON, VFX_MODE_CHECK };

static int vfx_mode_now = -1;

static __attribute__((noinline)) int vfx_mode_first(void) {
    const char *v = getenv("HOS_NATIVE_VFX");
    int unset = -1;
    const int m = !env_on_or("HOS_NATIVE_VFX", 1) ? VFX_MODE_OFF : (v && (v[0] | 0x20) == 'c') ? VFX_MODE_CHECK : VFX_MODE_ON;
    if (__atomic_compare_exchange_n(&vfx_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
        hos_log("vfx: the particle routines f_81281850, f_81260600, f_812eed00, f_812ef8c0, f_8127a980, f_8128b800 and f_8125f0e0 on the host%s "
                "(HOS_NATIVE_VFX)", m == VFX_MODE_CHECK ? ", each call checked against the lifted code" : ", on by default; =0 runs them lifted");
    return m;
}

static inline int vfx_mode(void) {
    const int m = __atomic_load_n(&vfx_mode_now, __ATOMIC_RELAXED);
    return m >= 0 ? m : vfx_mode_first();
}

static void *vfx_range(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }

/* the counts: VFX_OK = taken, the kernels' reasons, and a difference found in check mode.
   Each thread keeps its own counts and adds them to the shared ones every VFX_FLUSH_EVERY calls (a shared add on
   every call, across the worker threads, took about a tenth of the hooked routines' time), and at once for a
   difference; the line is logged when the shared total passes a multiple of VFX_LOG_EVERY. A thread's last few calls
   may stay uncounted: the counts are a report, never a decision. */
#define VFX_LOG_EVERY 65536
#define VFX_FLUSH_EVERY 4096
enum { VFX_DIFF = VFX_NREASONS, VFX_NCOUNTS };
static const char *const vfx_why_name[VFX_NCOUNTS] = {"taken", "no FMA", "memory", "overlap", "constants", "values",
                                                       "powf", "FPCR/FPSR", "DIFFERENT"};
enum { VS_GRAV, VS_DRAW, VS_ROWS, VS_EMIT, VS_CREATE, VS_ENTRIES, VS_VEL, VS_EMISSION, VS_EMISSION_BLOCK, VS_N };
typedef struct VfxStats { const char *name; int id; long counts[VFX_NCOUNTS], calls; } VfxStats;
static VfxStats st_grav = {.name = "f_81281850", .id = VS_GRAV}, st_draw = {.name = "f_81260600", .id = VS_DRAW},
                st_rows = {.name = "f_8125f0e0 block", .id = VS_ROWS}, st_emit = {.name = "f_8125f0e0", .id = VS_EMIT};
static _Thread_local struct { long counts[VFX_NCOUNTS], calls; } vfx_mine[VS_N];

static __attribute__((noinline)) void vfx_flush(VfxStats *s) {
    long *const m = vfx_mine[s->id].counts;
    const long n = vfx_mine[s->id].calls;
    for (int i = 0; i < VFX_NCOUNTS; i++)
        if (m[i]) __atomic_fetch_add(&s->counts[i], m[i], __ATOMIC_RELAXED), m[i] = 0;
    vfx_mine[s->id].calls = 0;
    const long calls = __atomic_add_fetch(&s->calls, n, __ATOMIC_RELAXED);
    if (calls / VFX_LOG_EVERY != (calls - n) / VFX_LOG_EVERY) {
        char line[512];
        int at = snprintf(line, sizeof line, "vfx: %s %ld calls: taken %ld; lifted for", s->name, calls,
                          __atomic_load_n(&s->counts[VFX_OK], __ATOMIC_RELAXED));
        for (int i = VFX_OK + 1; i < VFX_NCOUNTS && at > 0 && at < (int)sizeof line; i++)
            at += snprintf(line + at, sizeof line - (size_t)at, "%s %s %ld", i == VFX_OK + 1 ? "" : ",", vfx_why_name[i],
                           __atomic_load_n(&s->counts[i], __ATOMIC_RELAXED));
        hos_log("%s", line);
    }
}

static inline void vfx_count_n(VfxStats *s, int why, long n) {
    vfx_mine[s->id].counts[why] += n;
    if ((vfx_mine[s->id].calls += n) >= VFX_FLUSH_EVERY || why == VFX_DIFF) vfx_flush(s);
}

static inline void vfx_count(VfxStats *s, int why) { vfx_count_n(s, why, 1); }

static _Thread_local int vfx_inside;   /* (check mode: the lifted routine called from here skips the hooks) */

static int vfx_same(VfxStats *s, const uint8_t *mine, const uint8_t *game, size_t n, const char *what) {
    if (!memcmp(mine, game, n)) return 1;
    size_t k = 0;
    while (mine[k] == game[k]) k++;
    hos_log("vfx: %s DIFFERENT from the lifted code: %s byte %#zx (host %02x, lifted %02x)", s->name, what, k, mine[k], game[k]);
    vfx_count(s, VFX_DIFF);
    return 0;
}

/* ==== f_81281850 ==================================================================================================== */
int hos_vfx_81281850(Ctx *c, A64Fn lifted) {
    VfxStats *const s = &st_grav;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    if (!RECOMP_FPX_OPEN(c)) return vfx_count(s, VFX_FPX), 0;
    uint32_t fp = 0, nzcv = 0;
    int why = 0;
    const uint64_t out = c->x[0] + 0x98;
    uint8_t *o = (uint8_t *)hos_guest_range(out, 16);
    uint8_t before[16], mine[16];
    if (mode == VFX_MODE_CHECK && o) memcpy(before, o, 16);
    if (!vfx_gravity_81281850(c->x[0], c->x[1], (uint32_t)c->vreg[0][0], (int)((c->fpcr >> 24) & 1), vfx_range, &fp,
                              &nzcv, &why))
        return vfx_count(s, why), 0;
    if (mode == VFX_MODE_CHECK) {   /* (a done call wrote exactly these 16 bytes; its FPSR flags against the lifted run's;
                                       not NZCV: the lift leaves out flags nothing reads) */
        memcpy(mine, o, 16), memcpy(o, before, 16);
        const uint32_t fpsr0 = (uint32_t)c->fpsr;
        vfx_inside = 1;
        lifted(c);
        vfx_inside = 0;
        const uint32_t game = (uint32_t)c->fpsr, host = fpsr0 | fp;
        if (vfx_same(s, mine, o, 16, "[x0+0x98..0xa8)") &&
            vfx_same(s, (const uint8_t *)&host, (const uint8_t *)&game, 4, "FPSR"))
            vfx_count(s, VFX_OK);
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    HOS_WRITTEN(o, 16);
    c->fpsr |= fp;
    c->n = (uint8_t)(nzcv >> 3 & 1), c->z = (uint8_t)(nzcv >> 2 & 1), c->c = (uint8_t)(nzcv >> 1 & 1), c->v = (uint8_t)(nzcv & 1);
    for (int r = 8; r <= 13; r++) c->vreg[r][1] = 0;   /* (the routine's ldp d8..d13 clear the upper halves) */
    vfx_count(s, VFX_OK);
    return 1;
}

/* ==== f_81260600 ==================================================================================================== */
static int ov(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return an && bn && a < b + bn && b < a + an; }
static uint64_t g64(const uint8_t *p, size_t o) { uint64_t v; memcpy(&v, p + o, 8); return v; }
static uint32_t g32(const uint8_t *p, size_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static void s64(uint8_t *p, size_t o, uint64_t v) { memcpy(p + o, &v, 8); }
static void s32(uint8_t *p, size_t o, uint32_t v) { memcpy(p + o, &v, 4); }

/* what the routine will do, settled before it writes anything */
typedef struct VfxDrawPlan {
    uint64_t x0, x1, x21, x23, x25, F;
    uint32_t w22;
    uint8_t *E, *fr;
    struct { uint64_t d, s, n; uint8_t *dp; const uint8_t *sp; } cp[3];
    int doP, doClamp, doF;
    uint8_t *Pp;
    uint32_t Pv;
    int32_t tri[6];
    uint8_t *Bp;
    uint8_t buf[0x1d0], spill[0x90];
} VfxDrawPlan;

static int vfx_draw_plan(Ctx *c, VfxDrawPlan *p) {
    p->x0 = c->x[0], p->x1 = c->x[1], p->F = c->x[31] - 0x150;
    const uint8_t *arg = (const uint8_t *)hos_guest_range(p->x1, 0x1c);
    p->E = (uint8_t *)hos_guest_range(p->x0, 0x600), p->fr = (uint8_t *)hos_guest_range(p->F, 0x150);
    if (!arg || !p->E || !p->fr) return VFX_RANGE;
    uint8_t *const E = p->E;
    p->x21 = g64(arg, 0), p->x23 = g64(arg, 8), p->x25 = g64(arg, 0x10), p->w22 = g32(arg, 0x18);
    const int64_t x26 = (int64_t)(int32_t)p->w22;
    struct { uint64_t a, n; } R[24];   /* what is read after the writes start */
    int nr = 0;
#define VFX_READS(A, N) (R[nr].a = (A), R[nr].n = (N), nr++)
    VFX_READS(p->x0, 0x600), VFX_READS(p->x1, 0x1c), VFX_READS(p->F, 0x150);
    memset(p->cp, 0, sizeof p->cp);
    p->doP = 0, p->Pp = NULL, p->Pv = 0;
    uint64_t P = 0;
    if (E[0x1b8] == 1) {   /* 81260668 */
        P = g64(E, 0x108);
        if (P) p->doP = 1, p->Pv = g32(E, 0xe8);
        const uint32_t w9 = g32(E, 0x144), w8 = g32(E, 0x140);
        if (w9 > w8)
            p->cp[0].d = g64(E, 0x1d8) + g64(E, 0x1c0) * (uint64_t)x26 + w8, p->cp[0].s = g64(E, 0x128) + w8, p->cp[0].n = w9 - w8;
    }
    memcpy(p->tri, E + 0x110, 24);   /* x0+0x110 (lo[3]) and x0+0x11c (hi[3]) */
    p->doClamp = g32(E, 0x20) == 1 && E[0x288] == 1;
    if (p->doClamp) {   /* 812606d4 */
        const uint8_t *cnt = (const uint8_t *)hos_guest_range(p->x21 + 0x568, 4);
        if (!cnt) return VFX_RANGE;
        VFX_READS(p->x21 + 0x568, 4);
        const int32_t n = (int32_t)g32(cnt, 0);
        if (n > 3 || x26 < 0 || x26 > 2) return VFX_RANGE;   /* (3-int arrays: beyond, the game reads its own fields) */
        const int32_t w24 = (int32_t)g32(E, 0x218), w27 = (int32_t)g32(E, 0x21c);
        for (int32_t i = 0; i < n; i++) {
            p->tri[i] = w24 < p->tri[i] ? w24 : p->tri[i];
            p->tri[3 + i] = p->tri[3 + i] > w27 ? p->tri[3 + i] : w27;
        }
        const uint64_t xb = g64(E, 0x2a8) + g64(E, 0x290) * (uint64_t)x26;
        if ((int32_t)g32(E, 0x220) <= 1) {
            p->cp[1].d = xb, p->cp[1].s = g64(E, 0x1f8), p->cp[1].n = g64(E, 0x200);
        } else {
            const int32_t lo = p->tri[x26], hi = p->tri[3 + x26];
            if (hi >= lo) {
                const uint64_t st = g64(E, 0x208), off = st * (uint64_t)(int64_t)lo;
                p->cp[1].d = xb + off, p->cp[1].s = g64(E, 0x1f8) + off;
                p->cp[1].n = st * (uint64_t)((uint32_t)hi - (uint32_t)lo + 1u);
            }
        }
        p->tri[x26] = 0x7fffffff, p->tri[3 + x26] = -1;
    }
    if (E[0x2e0] == 1 && (int32_t)g32(E, 0xd0) >= 1)   /* 81260860 */
        p->cp[2].d = g64(E, 0x300) + g64(E, 0x2e8) * (uint64_t)x26, p->cp[2].s = g64(E, 0x2c8),
        p->cp[2].n = (uint64_t)((int64_t)(int32_t)g32(E, 0xd0) << 4);
    for (int i = 0; i < 3; i++) {
        if (!p->cp[i].n) continue;
        p->cp[i].dp = (uint8_t *)hos_guest_range(p->cp[i].d, p->cp[i].n);
        p->cp[i].sp = (const uint8_t *)hos_guest_range(p->cp[i].s, p->cp[i].n);
        if (!p->cp[i].dp || !p->cp[i].sp) return VFX_RANGE;
        if (ov(p->cp[i].d, p->cp[i].n, p->cp[i].s, p->cp[i].n)) return VFX_ALIAS;   /* (memcpy onto its own source) */
    }
    if (p->doP && !(p->Pp = (uint8_t *)hos_guest_range(P, 4))) return VFX_RANGE;
    p->doF = E[0x4f0] == 1;   /* 812608a4 */
    uint64_t B = 0;
    p->Bp = NULL;
    if (p->doF) {
        B = g64(E, 0x508) + g64(E, 0x520) * (uint64_t)x26;
        p->Bp = (uint8_t *)hos_guest_range(B, 0x1d0);
        const uint8_t *s23a = (const uint8_t *)hos_guest_range(p->x23 + 0x70, 0x40),
                      *s23b = (const uint8_t *)hos_guest_range(p->x23 + 0x270, 0x50),
                      *s23c = (const uint8_t *)hos_guest_range(p->x23 + 0x300, 0x40),
                      *s21 = (const uint8_t *)hos_guest_range(p->x21 + 0xea0, 16),
                      *ts = (const uint8_t *)hos_guest_range(0x84ca2be8ull, 16);
        if (!p->Bp || !s23a || !s23b || !s23c || !s21 || !ts) return VFX_RANGE;
        if (!vfx_kernels_consts_ok(vfx_range)) return VFX_CONST;
        const uint64_t T1 = g64(ts, 0), T2 = g64(ts, 8);
        const uint64_t pp[5] = {g64(E, 0x538), g64(E, 0x540), g64(E, 0x558), g64(E, 0x560), g64(E, 0x530)};
        const uint8_t *pv[5], *t1 = (const uint8_t *)hos_guest_range(T1, 20), *t2 = (const uint8_t *)hos_guest_range(T2, 20);
        if (!t1 || !t2) return VFX_RANGE;
        for (int i = 0; i < 5; i++)
            if (!(pv[i] = (const uint8_t *)hos_guest_range(pp[i], 12))) return VFX_RANGE;
        VfxDrawIn in;
        in.e4 = g32(E, 0xe4), in.dc = g32(E, 0xdc), in.e0 = g32(E, 0xe0), in.d4 = g32(E, 0xd4), in.d8 = g32(E, 0xd8);
        memcpy(in.base, pv[0], 12), memcpy(in.rate, pv[1], 12), memcpy(in.k, E + 0x548, 12);
        memcpy(in.base2, pv[2], 12), memcpy(in.rate2, pv[3], 12), memcpy(in.k2, E + 0x568, 12);
        memcpy(in.scale, pv[4], 12);
        memcpy(in.m70, s23a, 0x40), memcpy(in.m270, s23b, 0x40), memcpy(in.q2b0, s23b + 0x40, 16);
        memcpy(in.q300, s23c, 16), memcpy(in.g320, s23c + 0x20, 32), memcpy(in.ea0, s21, 16);
        in.c1 = g32(t1, 0), memcpy(in.t1, t1 + 4, 16), in.c2 = g32(t2, 0), memcpy(in.t2, t2 + 4, 16);
        int why = 0;
        if (!vfx_draw_block_81260600(&in, p->buf, p->spill, &why)) return why;
        VFX_READS(p->x23 + 0x70, 0x40), VFX_READS(p->x23 + 0x270, 0x50), VFX_READS(p->x23 + 0x300, 0x40);
        VFX_READS(p->x21 + 0xea0, 16), VFX_READS(0x84ca2be8ull, 16), VFX_READS(T1, 20), VFX_READS(T2, 20);
        for (int i = 0; i < 5; i++) VFX_READS(pp[i], 12);
    }
#undef VFX_READS
    /* no write may reach what is read after it (the frame only against the others) */
    struct { uint64_t a, n; } W[6];
    int nw = 0;
    if (p->doP) W[nw].a = P, W[nw].n = 4, nw++;
    for (int i = 0; i < 3; i++)
        if (p->cp[i].n) W[nw].a = p->cp[i].d, W[nw].n = p->cp[i].n, nw++;
    if (p->doF) W[nw].a = B, W[nw].n = 0x1d0, nw++;
    W[nw].a = p->F, W[nw].n = 0x150, nw++;
    for (int i = 0; i < nw; i++)
        for (int j = 0; j < nr; j++)
            if (!(W[i].a == p->F && R[j].a == p->F) && ov(W[i].a, W[i].n, R[j].a, R[j].n)) return VFX_ALIAS;
    for (int i = 0; i < 3; i++)   /* (a copy's source must not be the frame or the block, written before it) */
        if (p->cp[i].n && (ov(p->cp[i].s, p->cp[i].n, p->F, 0x150) || (p->doF && ov(p->cp[i].s, p->cp[i].n, B, 0x1d0))))
            return VFX_ALIAS;
    return VFX_OK;
}

/* a module call loop: count = sxtw [x0+cnt_off], bytes from [x0+list_off], objects from [[x0+tab_off] + byte * 8] */
static inline __attribute__((always_inline)) void vfx_module_loop(Ctx *c, uint64_t x0, uint32_t cnt_off, uint32_t list_off, uint32_t tab_off, uint32_t slot,
                            int arg_is_w22, uint64_t x1v, uint64_t ret) {
    int64_t n = (int64_t)(int32_t)(uint32_t)recomp_load32(c, x0 + cnt_off);
    if (!n) return;
    uint64_t p = recomp_load64(c, x0 + list_off);
    do {
        const uint64_t b = recomp_load8(c, p);
        p++;
        const uint64_t tab = recomp_load64(c, x0 + tab_off);
        const uint64_t m = recomp_load64(c, tab + b * 8);
        const uint64_t f = recomp_load64(c, recomp_load64(c, m) + slot);
        c->x[0] = m, c->x[1] = arg_is_w22 ? (uint32_t)x1v : x1v, c->x[30] = ret;
        A64_ICALL(c, f);   /* (the lift's per-site cache, as its own BLR) */
    } while (--n);
}

int hos_vfx_81260600(Ctx *c, A64Fn lifted) {
    VfxStats *const s = &st_draw;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    if (!RECOMP_FPX_OPEN(c)) return vfx_count(s, VFX_FPX), 0;
    VfxDrawPlan plan;
    VfxDrawPlan *const p = &plan;
    const int why = vfx_draw_plan(c, p);
    if (why != VFX_OK) return vfx_count(s, why), 0;
    if (mode == VFX_MODE_CHECK) {   /* the lifted routine does it all; its block and triples against the plan's */
        vfx_inside = 1;
        lifted(c);
        vfx_inside = 0;
        int same = 1;
        if (p->doClamp) same &= vfx_same(s, (const uint8_t *)p->tri, p->E + 0x110, 24, "the triples at x0+0x110");
        if (same && p->doF) same &= vfx_same(s, p->buf, p->Bp, 0x1d0, "the draw constants");
        if (same) vfx_count(s, VFX_OK);
        return 1;
    }
    uint8_t *const fr = p->fr;
    const uint64_t F = p->F, sp0 = c->x[31];
    /* 1. the frame's saved registers, as the prologue stores them */
    for (int r = 8; r <= 15; r++) s64(fr, 0xe8 - 8 * (r - 8), c->vreg[r][0]);   /* d8 at 0xe8 .. d15 at 0xb0 */
    s64(fr, 0xf0, c->x[29]), s64(fr, 0xf8, c->x[30]);
    for (int r = 19; r <= 28; r++) s64(fr, 0x148 - 8 * (r - 19), c->x[r]);     /* x19 at 0x148 .. x28 at 0x100 */
    HOS_WRITTEN(fr, 0x150);
    /* 2. the word, the copies, the triples */
    if (p->doP) s32(p->Pp, 0, p->Pv), HOS_WRITTEN(p->Pp, 4);
    if (p->cp[0].n) memcpy(p->cp[0].dp, p->cp[0].sp, p->cp[0].n), HOS_WRITTEN(p->cp[0].dp, p->cp[0].n);
    if (p->doClamp) memcpy(p->E + 0x110, p->tri, 24), HOS_WRITTEN(p->E + 0x110, 24);
    if (p->cp[1].n) memcpy(p->cp[1].dp, p->cp[1].sp, p->cp[1].n), HOS_WRITTEN(p->cp[1].dp, p->cp[1].n);
    if (p->cp[2].n) memcpy(p->cp[2].dp, p->cp[2].sp, p->cp[2].n), HOS_WRITTEN(p->cp[2].dp, p->cp[2].n);
    /* 3. the draw constants and the frame's spills */
    if (p->doF) {
        memcpy(p->Bp, p->buf, 0x1d0), HOS_WRITTEN(p->Bp, 0x1d0);
        memcpy(fr, p->spill, 0x90);
        s64(fr, 0xa8, 0);
    }
    /* 4. the context struct and the module calls */
    const uint64_t x0 = p->x0, x1 = p->x1, x21 = p->x21;
    c->x[31] = F, c->x[29] = F + 0xf0;
    s64(fr, 0x80, x21), s64(fr, 0x88, p->x23), s64(fr, 0x90, x0), s64(fr, 0x98, p->x25), s32(fr, 0xa0, p->w22);
    vfx_module_loop(c, x0, 0x5b0, 0x5a8, 0x38, 0x378, 0, F + 0x80, 0x81260ea4ull);
    s64(fr, 0x80, x21), s64(fr, 0x88, p->x23), s32(fr, 0xa0, p->w22), s64(fr, 0x90, x0), s64(fr, 0x98, p->x25);
    vfx_module_loop(c, x0, 0x580, 0x578, 0x50, 0x2b0, 1, p->w22, 0x81260ee0ull);
    vfx_module_loop(c, x0, 0x5c8, 0x5c0, 0x50, 0x398, 0, F + 0x80, 0x81260f1cull);
    vfx_module_loop(c, x0, 0x598, 0x590, 0x50, 0x4f0, 0, F + 0x80, 0x81260f5cull);
    if ((uint32_t)recomp_load32(c, x21 + 0xc48) != 0) {   /* f_812ac7a0, then f_812ad6a0(x21, x20, x19) */
        c->x[0] = x21, c->x[1] = x0, c->x[2] = x1, c->x[30] = 0x81260f80ull;
        A64_ICALL(c, 0x812ad6a0ull);
    } else {
        c->x[0] = 0;
    }
    /* 5. the epilogue, from the frame */
    for (int r = 8; r <= 15; r++) c->vreg[r][0] = recomp_load64(c, F + 0xe8 - 8 * (r - 8)), c->vreg[r][1] = 0;
    c->x[29] = recomp_load64(c, F + 0xf0), c->x[30] = recomp_load64(c, F + 0xf8);
    for (int r = 19; r <= 28; r++) c->x[r] = recomp_load64(c, F + 0x148 - 8 * (r - 19));
    c->x[31] = sp0;
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;
    vfx_count(s, VFX_OK);
    return 1;
}

/* ==== f_812eed00: the effect resources' u16 placement arrays (host/vfx_create.c) ====================================== */
int vfx_create_812eed00(Ctx *c);
int vfx_create_expect(uint64_t x2, uint16_t *out, uint32_t cap);
static VfxStats st_create = {.name = "f_812eed00", .id = VS_CREATE};

int hos_vfx_812eed00(Ctx *c, A64Fn lifted) {
    VfxStats *const s = &st_create;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    if (mode == VFX_MODE_CHECK) {   /* the lifted routine, then its array against the host's from the same list */
        const uint64_t x0 = c->x[0], x2 = c->x[2];
        vfx_inside = 1;
        lifted(c);
        vfx_inside = 0;
        static _Thread_local uint16_t mine[4096];
        const int u = c->x[0] == 1 ? vfx_create_expect(x2, mine, 4096) : -1;
        const uint8_t *hd = (const uint8_t *)hos_guest_range(x0, 8);
        uint64_t data = 0;
        if (hd) memcpy(&data, hd, 8);
        const uint8_t *game = u > 0 && hd ? (const uint8_t *)hos_guest_range(data, (uint64_t)u * 2) : NULL;
        if (!game) vfx_count(s, VFX_RANGE);
        else if (vfx_same(s, (const uint8_t *)mine, game, (size_t)u * 2, "the u16 array")) vfx_count(s, VFX_OK);
        return 1;
    }
    if (!vfx_create_812eed00(c)) return vfx_count(s, VFX_RANGE), 0;
    vfx_count(s, VFX_OK);
    return 1;
}

/* ==== f_812ef8c0: the effect resources' entry arrays (host/vfx_create.c) ============================================== */
int vfx_create_812ef8c0(Ctx *c);
int vfx_create_ef8c0_expect(uint64_t x2, uint8_t *out, uint32_t cap);
static VfxStats st_entries = {.name = "f_812ef8c0", .id = VS_ENTRIES};

int hos_vfx_812ef8c0(Ctx *c, A64Fn lifted) {
    VfxStats *const s = &st_entries;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    if (mode == VFX_MODE_CHECK) {   /* the lifted routine, then its entry array against the host's from the same list */
        const uint64_t x0 = c->x[0], x2 = c->x[2];
        const uint8_t *ob = (const uint8_t *)hos_guest_range(x0, 0x78);
        uint32_t kept0 = 1;
        if (ob) memcpy(&kept0, ob + 0x70, 4);
        vfx_inside = 1;
        lifted(c);
        vfx_inside = 0;
        enum { CAP = 1024 };
        static _Thread_local uint8_t mine[CAP * 0x30];
        const int u = c->x[0] == 1 && ob && !kept0 ? vfx_create_ef8c0_expect(x2, mine, CAP) : -1;
        uint64_t data = 0;
        uint32_t count = 0;
        if (u > 0) memcpy(&data, ob + 0x58, 8), memcpy(&count, ob + 0x70, 4);
        const uint8_t *game = u > 0 ? (const uint8_t *)hos_guest_range(data, (uint64_t)u * 0x30) : NULL;
        if (!game) vfx_count(s, VFX_RANGE);
        else if (vfx_same(s, (const uint8_t *)&u, (const uint8_t *)&count, 4, "the kept count at x0+0x70") &&
                 vfx_same(s, mine, game, (size_t)u * 0x30, "the entry array")) vfx_count(s, VFX_OK);
        return 1;
    }
    if (!vfx_create_812ef8c0(c)) return vfx_count(s, VFX_RANGE), 0;
    vfx_count(s, VFX_OK);
    return 1;
}

/* ==== f_8127a980, the initial-velocity module's emit callback (host/vfx_velocity.c) ================================== */
static VfxStats st_vel = {.name = "f_8127a980", .id = VS_VEL};

/* check mode: what the routine writes (its frame, the generator's state, the output through the binding and, for the
   attribute stream, its dirty range: host/vfx_velocity.c's writes) kept aside, the host's routine run, its bytes and
   registers set aside, everything put back, the lifted routine run (kept), the two compared. 1 when it did that. */
static int vfx_velocity_check(Ctx *c, A64Fn lifted) {
    enum { NR = 4 };
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], sp = c->x[31];
    const uint8_t *self = (const uint8_t *)hos_guest_range(x0 + 0x78, 0x10), *cx = (const uint8_t *)hos_guest_range(x1, 0x30),
                  *xb = (const uint8_t *)hos_guest_range(x2 + 0x18, 8);
    if (!self || !cx || !xb) return 0;
    uint64_t bind_off, A, rec, rng;
    uint32_t type;
    int32_t idx;
    memcpy(&bind_off, self, 8), memcpy(&type, self + 0xc, 4), memcpy(&idx, cx, 4), memcpy(&A, cx + 8, 8);
    memcpy(&rec, cx + 0x28, 8), memcpy(&rng, xb, 8);
    uint64_t at[NR] = {sp - 0x120, rng + 8, 0, 0}, n[NR] = {0x120, 16, 12, 0};
    if (type == 3 || type == 4 || type == 5) {
        at[2] = rec + (type == 3 ? 0 : type == 4 ? 0xc : 0x28);
    } else {
        const uint8_t *ad = (const uint8_t *)hos_guest_range(A, 0x28);
        if (!ad) return 0;
        uint64_t base, stride;
        memcpy(&base, ad, 8), memcpy(&stride, ad + 0x10, 8);
        at[2] = base + stride * (uint64_t)(int64_t)idx + bind_off, at[3] = A + 0x20, n[3] = 8;
    }
    uint8_t *p[NR], before[NR][0x120], mine[NR][0x120];
    for (int i = 0; i < NR; i++)
        if (n[i] && !(p[i] = (uint8_t *)hos_guest_range(at[i], n[i]))) return 0;
    for (int i = 0; i < NR; i++)
        if (n[i]) memcpy(before[i], p[i], n[i]);
    const Ctx c0 = *c;
    int why = VV_OK;
    if (!vfx_velocity_8127a980(c, &why, NULL)) {   /* (declined: nothing written; the lifted routine, counted) */
        vfx_inside = 1, lifted(c), vfx_inside = 0;
        vfx_count(&st_vel, why == VV_RANGE || why == VV_OVERLAP ? VFX_RANGE : why == VV_FPX ? VFX_FPX : VFX_CLASS);
        return 1;
    }
    for (int i = 0; i < NR; i++)
        if (n[i]) memcpy(mine[i], p[i], n[i]), memcpy(p[i], before[i], n[i]);
    const Ctx cm = *c;
    *c = c0;
    vfx_inside = 1, lifted(c), vfx_inside = 0;
    static const char *const what[NR] = {"the frame", "the generator's state", "the output", "the stream's dirty range"};
    int same = 1;
    for (int i = 0; i < NR && same; i++)
        if (n[i]) same = vfx_same(&st_vel, mine[i], p[i], (size_t)n[i], what[i]);
    if (same) {   /* (x0 and FPSR; not NZCV: the lift leaves out flags nothing reads, and none are read after it) */
        const uint64_t a[2] = {cm.x[0], cm.fpsr}, b[2] = {c->x[0], c->fpsr};
        same = vfx_same(&st_vel, (const uint8_t *)a, (const uint8_t *)b, sizeof a, "x0 and FPSR");
    }
    if (same) vfx_count(&st_vel, VFX_OK);
    return 1;
}

int hos_vfx_8127a980(Ctx *c, A64Fn lifted) {
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    if (mode == VFX_MODE_CHECK) return vfx_velocity_check(c, lifted);
    int why = VV_OK;
    if (vfx_velocity_8127a980(c, &why, NULL)) return vfx_count(&st_vel, VFX_OK), 1;
    /* (its reasons in the counts' names: the generator's class and the fallback's zero length under "constants" and
       "values") */
    static const int map[VV_NREASONS] = {[VV_OK] = VFX_OK, [VV_NO_FMA] = VFX_NO_FMA, [VV_FPX] = VFX_FPX,
                                         [VV_RANGE] = VFX_RANGE, [VV_OVERLAP] = VFX_ALIAS, [VV_CONST] = VFX_CONST,
                                         [VV_RNG] = VFX_CONST, [VV_CLASS] = VFX_CLASS, [VV_ZERO_LEN] = VFX_CLASS};
    vfx_count(&st_vel, why >= 0 && why < VV_NREASONS ? map[why] : VFX_RANGE);
    return 0;
}

/* ==== f_8128b800, an emitter's emission step (host/vfx_emission.c) ================================================== */
static VfxStats st_emission = {.name = "f_8128b800", .id = VS_EMISSION},
                st_emission_block = {.name = "f_8128b800 block", .id = VS_EMISSION_BLOCK};

int hos_vfx_8128b800(Ctx *c, A64Fn lifted, A64Fn block) {
    (void)lifted;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    VfxEmissionStats e;
    memset(&e, 0, sizeof e);
    e.check = mode == VFX_MODE_CHECK;
    if (!vfx_emission_8128b800(c, block, &e)) return vfx_count(&st_emission, VFX_RANGE), 0;
    if (e.block_native + e.block_same) vfx_count_n(&st_emission_block, VFX_OK, e.block_native + e.block_same);
    for (int w = 0; w < VFX_NREASONS; w++)
        if (e.block_why[w]) vfx_count_n(&st_emission_block, w == VFX_OK ? VFX_FPX : w, e.block_why[w]);
    if (e.block_diff) {
        hos_log("vfx: %s DIFFERENT from the lifted code (the rotation block's struct)", st_emission_block.name);
        vfx_count_n(&st_emission_block, VFX_DIFF, e.block_diff);
    }
    vfx_count(&st_emission, VFX_OK);
    return 1;
}

/* ==== f_8125f0e0, the emitter update (host/vfx_emitter.c) ============================================================= */
int hos_vfx_8125f0e0(Ctx *c, A64Fn lifted, A64Fn rows) {
    (void)lifted;
    const int mode = vfx_mode();
    if (!mode || vfx_inside) return 0;
    VfxEmitterStats e;
    memset(&e, 0, sizeof e);
    e.check = mode == VFX_MODE_CHECK;
    if (!vfx_emitter_8125f0e0(c, rows, &e)) return vfx_count(&st_emit, VFX_RANGE), 0;
    if (e.rows_native + e.rows_same) vfx_count_n(&st_rows, VFX_OK, e.rows_native + e.rows_same);
    for (int w = 0; w < VFX_NREASONS; w++)
        if (e.rows_why[w]) vfx_count_n(&st_rows, w == VFX_OK ? VFX_FPX : w, e.rows_why[w]);
    if (e.rows_diff) {
        hos_log("vfx: %s DIFFERENT from the lifted code: the rows at x20+0xa80 / +0xb00 byte %#x (host %02x, lifted %02x)",
                st_rows.name, e.diff_at, e.diff_mine, e.diff_game);
        vfx_count_n(&st_rows, VFX_DIFF, e.rows_diff);
    }
    vfx_count(&st_emit, VFX_OK);
    return 1;
}
