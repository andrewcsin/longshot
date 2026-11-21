/* (longshot) HOS_NATIVE_VISIBILITY: the game's visibility routines on host code (host/visibility_kernels.c), bit for bit.
   On by default (unset reads as 1); HOS_NATIVE_VISIBILITY=0 (or false, off, no) runs every call as lifted, as on main.

   nx2/oot_patches.py (patch_visibility, the supported build only) puts a gate first in each lifted routine:
     if (__builtin_expect(__atomic_load_n(&hos_vis_on_<address>, __ATOMIC_ACQUIRE), 0) && hos_vis_<address>(c, f_<address>)) return;
   hos_vis_on_<address> is 1 until the first call has read the switch, then 0 unless the switch is on, so off the gate
   costs one load and a branch not taken. Routines:
   - f_80029240 (main+0x9240): the box-against-view test of the render calc's per-model visibility job (f_8009bb80): x0
     the view's culling volume (a box, up to six planes, their count), x1 the model's world box; answers in w0 whether the
     model can be seen (1) or is culled (0). It writes no memory; the hook writes the registers it leaves (x0, x8, x9,
     x10, v0..v3, NZCV) as the game's routine leaves them, so nothing depends on which registers a caller reads after.
   - f_808226e0 (main+0x8026e0): the occlusion depth grid's build, once a frame from f_80822260 (x0 the occlusion object,
     x1 the view's source block; host/visibility_occlusion.h). It writes the object, the grid, the tiles, the occluders'
     bounds and the plane records; registers: the callee-saved ones as on entry (v8..v15's upper halves cleared, as its
     LDP d8.. restore leaves them); its one caller reads nothing else after the call (read: f_80822260 returns).

     HOS_NATIVE_VISIBILITY=0      every call runs as lifted, as on main (the gates read 0 after the first call)
     HOS_NATIVE_VISIBILITY=1      (and unset) on the host when the call is in visibility_kernels.h's class (the lift's
                                  own gate for native float, RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
                                  already set; every value ordinary); anything else runs as lifted (a decline writes
                                  nothing)
     HOS_NATIVE_VISIBILITY=check  both: the host kernel's result into a copy (registers; for the grid, every region it
                                  wrote, which is then put back), then the lifted routine, then the two compared (the
                                  lifted result is the one kept); a difference is logged. Slow, for a look in the game
     HOS_NATIVE_VISIBILITY_LOG=1  the counts (calls, taken, declined by reason) every 2^20 calls of a routine (always
                                  with check) */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "visibility_kernels.h"
#include "visibility_occlusion.h"
#include <stdlib.h>
#include <string.h>

#define VIS_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (nx2/oot_patches.py LIFE_BUILD_ID: the addresses' build) */

/* (nx2/oot_patches.py VIS_GATES: 1 until the first call has read the switch) */
int hos_vis_on_80029240 = 1, hos_vis_on_808226e0 = 1;

enum { VIS_OFF, VIS_ON, VIS_CHECK };
enum { WHY_TAKEN, WHY_FLOAT_MODE, WHY_RANGE, WHY_INPUT, WHY_PATH, WHY_DIFF, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = {"taken", "FPCR/FPSR", "memory", "inputs", "other path", "DIFFERENT"};
static int vis_mode = -1, vis_log;
typedef struct VisStats { const char *name; long every, counts[WHY_COUNT], calls; } VisStats;
static VisStats stats_box = {.name = "f_80029240", .every = 1L << 20}, stats_occ = {.name = "f_808226e0", .every = 1L << 12};

static int started;   /* 0: not yet, 2: being read, 1: read */
static void vis_start(void) {
    for (;;) {
        const int s = __atomic_load_n(&started, __ATOMIC_ACQUIRE);
        if (s == 1) return;
        int zero = 0;
        if (s == 0 && __atomic_compare_exchange_n(&started, &zero, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    const char *v = getenv("HOS_NATIVE_VISIBILITY");
    int m = !env_on_or("HOS_NATIVE_VISIBILITY", 1) ? VIS_OFF : (v && (v[0] | 0x20) == 'c') ? VIS_CHECK : VIS_ON;
    const int supported = !strcmp(hos_main_build_id, VIS_BUILD);
    if (m && !supported) {
        hos_log("visibility: HOS_NATIVE_VISIBILITY is for build %s, not %s: off", VIS_BUILD, hos_main_build_id);
        m = VIS_OFF;
    }
    vis_log = m == VIS_CHECK || (m && env_on("HOS_NATIVE_VISIBILITY_LOG"));
    if (m)
        hos_log("visibility: the box-against-view test (f_80029240) and the occlusion grid (f_808226e0) on the host%s "
                "(HOS_NATIVE_VISIBILITY%s)",
                m == VIS_CHECK ? ", each call checked against the lifted routine" : "",
                m == VIS_CHECK ? "=check" : ", on by default; =0 runs them lifted");
    vis_mode = m;
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&hos_vis_on_80029240, m != VIS_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&hos_vis_on_808226e0, m != VIS_OFF, __ATOMIC_RELEASE);
}

/* (the counts only when they are logged: the module workers calling this at once would share one cache line) */
static void vis_count(VisStats *st, int why) {
    if (!vis_log) return;
    __atomic_fetch_add(&st->counts[why], 1, __ATOMIC_RELAXED);
    const long n = __atomic_add_fetch(&st->calls, 1, __ATOMIC_RELAXED);
    if ((n & (st->every - 1)) == 0) {
        long k[WHY_COUNT];
        for (int i = 0; i < WHY_COUNT; i++) k[i] = __atomic_load_n(&st->counts[i], __ATOMIC_RELAXED);
        hos_log("visibility: %s %ld calls: %s %ld, lifted for %s %ld, %s %ld, %s %ld, %s %ld%s%s %ld", st->name, n,
                why_name[WHY_TAKEN], k[WHY_TAKEN], why_name[WHY_FLOAT_MODE], k[WHY_FLOAT_MODE], why_name[WHY_RANGE],
                k[WHY_RANGE], why_name[WHY_INPUT], k[WHY_INPUT], why_name[WHY_PATH], k[WHY_PATH],
                vis_mode == VIS_CHECK ? ", checked: " : "", vis_mode == VIS_CHECK ? why_name[WHY_DIFF] : "",
                vis_mode == VIS_CHECK ? k[WHY_DIFF] : 0);
    }
}

static _Thread_local int vis_inside;   /* (check mode: the lifted routine called from here skips the gate) */

/* host memory of n guest bytes at a, for a read the lifted code makes byte by byte at 32-bit addresses: NULL past the
   guest window or across a 4 GB line (the lifted loads wrap there, a host pointer would not) */
static const uint8_t *vis_range(uint64_t a, uint64_t n) {
    if (n > 0x100000000ULL || (a & 0xffffffffULL) > 0x100000000ULL - n) return 0;
    return (const uint8_t *)hos_guest_range(a, n);
}

static void regs_from(const Ctx *c, VisBoxRegs *r) {
    r->x0 = c->x[0], r->x8 = c->x[8], r->x9 = c->x[9], r->x10 = c->x[10];
    memcpy(r->q, c->vreg, sizeof r->q);
    r->nzcv = (uint32_t)c->n << 3 | (uint32_t)c->z << 2 | (uint32_t)c->c << 1 | c->v;
}
static void regs_to(Ctx *c, const VisBoxRegs *r) {
    c->x[0] = r->x0, c->x[8] = r->x8, c->x[9] = r->x9, c->x[10] = r->x10;
    memcpy(c->vreg, r->q, sizeof r->q);
    c->n = (uint8_t)(r->nzcv >> 3 & 1), c->z = (uint8_t)(r->nzcv >> 2 & 1), c->c = (uint8_t)(r->nzcv >> 1 & 1),
    c->v = (uint8_t)(r->nzcv & 1);
}

int hos_vis_80029240(Ctx *c, A64Fn lifted) {
    vis_start();
    if (vis_mode == VIS_OFF || (vis_mode == VIS_CHECK && vis_inside)) return 0;   /* (the thread-local only in check mode: it can be a call) */
    if (!RECOMP_FPX_OPEN(c)) return vis_count(&stats_box, WHY_FLOAT_MODE), 0;
    const uint64_t vol = c->x[0];
    const uint8_t *o = vis_range(vol, 0xe8), *b = vis_range(c->x[1], 0x20);
    if (!o || !b) return vis_count(&stats_box, WHY_RANGE), 0;
    int32_t n;
    memcpy(&n, o + 0xe0, 4);
    uint64_t obj_n = 0xe8;
    if (n > 6) {   /* (planes past the volume's six: the game reads on into what follows) */
        obj_n = 0x34 + 32 * (uint64_t)(n - 1);
        if (!(o = vis_range(vol, obj_n))) return vis_count(&stats_box, WHY_RANGE), 0;
    }
    VisBoxRegs r;
    regs_from(c, &r);
    if (!vis_box_80029240(o, obj_n, b, &r)) return vis_count(&stats_box, WHY_INPUT), 0;
    if (vis_mode == VIS_CHECK) {
        vis_inside = 1;
        lifted(c);
        vis_inside = 0;
        /* (what the lifted code writes: x0, x8, x9, x10, v0..v3; it keeps only the NZCV bits it needs) */
        VisBoxRegs g;
        regs_from(c, &g);
        if (g.x0 != r.x0 || g.x8 != r.x8 || g.x9 != r.x9 || g.x10 != r.x10 || memcmp(g.q, r.q, sizeof g.q)) {
            hos_log("visibility: f_80029240 DIFFERENT from the lifted routine: x0 %#llx/%#llx x8 %#llx/%#llx x9 %#llx/%#llx "
                    "x10 %#llx/%#llx v2 %#llx/%#llx (host/lifted), volume %#llx box %#llx",
                    (unsigned long long)r.x0, (unsigned long long)g.x0, (unsigned long long)r.x8, (unsigned long long)g.x8,
                    (unsigned long long)r.x9, (unsigned long long)g.x9, (unsigned long long)r.x10, (unsigned long long)g.x10,
                    (unsigned long long)r.q[2][0], (unsigned long long)g.q[2][0], (unsigned long long)vol,
                    (unsigned long long)c->x[1]);
            vis_count(&stats_box, WHY_DIFF);
        } else {
            vis_count(&stats_box, WHY_TAKEN);
        }
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    regs_to(c, &r);
    vis_count(&stats_box, WHY_TAKEN);
    return 1;
}

/* ---- f_808226e0 ---- */
static void *occ_range(uint64_t a, uint64_t n) {
    void *p = hos_guest_range(a, n);
    if (!p) return 0;
#ifdef A64_GPU_PAGE
    /* Bulk callbacks coalesce many lifted groups. Leave mixed-bitmap allocations to
       the lift rather than change which side of a crossing group gets marked.
       This conservatively checks read-only ranges too, before the kernel writes. */
    const int watched = A64_GPU_PAGE(a);
    for (uint64_t q = (a & ~0xfffull) + 0x1000; q < a + n; q += 0x1000)
        if (A64_GPU_PAGE(q) != watched) return 0;
#endif
    return p;
}
static void occ_mark(void *p, uint64_t n, void *ctx) {
    (void)ctx;
    if (!n) return;
#ifdef A64_GPU_PAGE
    const uint64_t a = (uint64_t)((uint8_t *)p - A64_MEM);
    int watched = A64_GPU_PAGE(a);
    for (uint64_t q = (a & ~0xfffull) + 0x1000; !watched && q < a + n; q += 0x1000)
        watched = A64_GPU_PAGE(q);
    if (!watched) return;
#endif
    HOS_WRITTEN(p, n);   /* a mapping can have appeared since occ_range checked the bitmap */
}

/* (check mode: the regions the host wrote, kept to compare with the lifted routine's) */
typedef struct OccRegion { uint8_t *p; uint64_t len; uint8_t *mine; } OccRegion;
typedef struct OccCopy { int n, cap, failed; OccRegion *r; } OccCopy;
static void occ_keep(void *p, uint64_t n, void *ctx) {
    OccCopy *k = (OccCopy *)ctx;
    if (k->failed) return;
    if (k->n == k->cap) {
        const int cap = k->cap ? 2 * k->cap : 32;
        OccRegion *r = (OccRegion *)realloc(k->r, (size_t)cap * sizeof *r);
        if (!r) { k->failed = 1; return; }
        k->r = r, k->cap = cap;
    }
    uint8_t *mine = (uint8_t *)malloc((size_t)n);
    if (!mine) { k->failed = 1; return; }
    memcpy(mine, p, (size_t)n);
    k->r[k->n].p = (uint8_t *)p, k->r[k->n].len = n, k->r[k->n].mine = mine;
    k->n++;
}
static void occ_free(OccCopy *k) {
    for (int i = 0; i < k->n; i++) free(k->r[i].mine);
    free(k->r);
}

int hos_vis_808226e0(Ctx *c, A64Fn lifted) {
    VisStats *const st = &stats_occ;
    vis_start();
    if (vis_mode == VIS_OFF || (vis_mode == VIS_CHECK && vis_inside)) return 0;
    if (!RECOMP_FPX_OPEN(c)) return vis_count(st, WHY_FLOAT_MODE), 0;
    static const int why_of[VIS_OCC_REASONS] = {WHY_TAKEN, WHY_PATH, WHY_RANGE, WHY_INPUT, WHY_FLOAT_MODE};
    if (vis_mode == VIS_CHECK) {
        OccCopy keep = {0};
        const int r = vis_occlusion_808226e0(c->x[0], c->x[1], occ_range, occ_keep, &keep, 1);
        if (r != VIS_OCC_OK) {
            occ_free(&keep);
            return vis_count(st, why_of[r]), 0;
        }
        if (keep.failed) {
            hos_log("visibility: f_808226e0 comparison incomplete: allocation failed; using lifted routine");
            occ_free(&keep);
            return vis_count(st, WHY_RANGE), 0;
        }
        vis_inside = 1;
        lifted(c);
        vis_inside = 0;
        int diff = -1;
        uint64_t at = 0;
        for (int i = 0; i < keep.n; i++) {
            if (diff < 0 && memcmp(keep.r[i].mine, keep.r[i].p, (size_t)keep.r[i].len)) {
                diff = i;
                while (keep.r[i].mine[at] == keep.r[i].p[at]) at++;
            }
        }
        if (diff >= 0) {
            hos_log("visibility: f_808226e0 DIFFERENT from the lifted routine: region %d byte %#llx (host %02x, lifted %02x), "
                    "object %#llx source %#llx", diff, (unsigned long long)at, keep.r[diff].mine[at], keep.r[diff].p[at],
                    (unsigned long long)c->x[0], (unsigned long long)c->x[1]);
            vis_count(st, WHY_DIFF);
        } else {
            vis_count(st, WHY_TAKEN);
        }
        occ_free(&keep);
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    const int r = vis_occlusion_808226e0(c->x[0], c->x[1], occ_range, occ_mark, 0, 0);
    if (r != VIS_OCC_OK) return vis_count(st, why_of[r]), 0;
    for (int i = 8; i <= 15; i++) c->vreg[i][1] = 0;   /* (its LDP d8..d15 restore clears their upper halves) */
    vis_count(st, WHY_TAKEN);
    return 1;
}
