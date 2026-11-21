/* (longshot) HOS_NATIVE_FXTRIGGERS: routines of the game's effect and sound trigger code on host code
   (host/fxt_kernels.c), bit for bit. On by default; HOS_NATIVE_FXTRIGGERS=0 runs them lifted, as on main.

   Only routines that compute are taken: one that decides which sound or effect starts, or when (a call into the audio
   library or the particle library, a queue, a lock), stays lifted unless its whole sequence of calls out is reproduced
   and compared; none of those is here.

   nx2/oot_patches.py (patch_fxtriggers, the supported build only) puts a gate first in each lifted routine:
     if (__builtin_expect(hos_fxt_on_<address>, 0) && hos_fxt_<address>(c, f_<address>)) return;
   hos_fxt_on_<address> is 1 until the first call has read the switch, then 0 unless the switch is on, so off the gate
   costs one load and a branch not taken. Routines:
   - f_8012ba70 (main+0x12ba70): the effect link's "set the emitter's matrix" (fxt_kernels.h): x0 the object, x1 the
     matrix. A leaf: it calls nothing, so its sequence of calls out is empty in both versions. The hook writes what the
     game's routine writes: the 64 bytes at [x0+0x70), the 80 bytes at [x0+0x270), x8..x14, v0..v7, v16..v19 and NZCV.
   - f_806fe5f0 (main+0x6fe5f0): a sound's angle against an axis as a fraction between two limits (fxt_kernels.h): x0
     a position, x1 a 3x4 matrix, s0, w2..w5. A leaf too. The hook writes what the game's routine writes: its frame
     of 0x60 bytes below SP (dead once it has returned, written all the same), x8..x11, v0..v7, v16..v24 and NZCV.

     HOS_NATIVE_FXTRIGGERS=0      every call runs as lifted, as on main (the gate reads 0 after the first call)
     HOS_NATIVE_FXTRIGGERS unset / 1  on the host when the call is in fxt_kernels.h's class (the lift's own gate for native
                                  float, RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC already set; every value
                                  ordinary); anything else runs as lifted (a decline writes nothing)
     HOS_NATIVE_FXTRIGGERS=check  both: the host kernel into a copy, then the lifted routine, then the two compared
                                  (memory, registers, and FPSR unchanged by the lifted run; the lifted result is the
                                  one kept); a difference is logged. Slow, for a look in the game
     HOS_NATIVE_FXTRIGGERS_LOG=1  the counts (calls, taken, declined by reason) every 2^16 calls of a routine (always
                                  with check) */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "fxt_kernels.h"
#include <string.h>

#define FXT_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (nx2/oot_patches.py LIFE_BUILD_ID: the addresses' build) */

/* (nx2/oot_patches.py FXT_GATES: 1 until the first call has read the switch) */
int hos_fxt_on_8012ba70 = 1;
int hos_fxt_on_806fe5f0 = 1;

enum { FXT_OFF, FXT_ON, FXT_CHECK };
enum { R_MTX, R_ANGLE, R_COUNT };
static const char *const routine_name[R_COUNT] = {"f_8012ba70", "f_806fe5f0"};
enum { WHY_TAKEN, WHY_FLOAT_MODE, WHY_RANGE, WHY_ALIAS, WHY_INPUT, WHY_DIFF, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = {"taken", "FPCR/FPSR", "memory", "overlap", "inputs", "DIFFERENT"};
#define FXT_LOG_EVERY (1L << 16)
static int fxt_mode = -1, fxt_log;
static long counts[R_COUNT][WHY_COUNT], calls[R_COUNT];

static int started;   /* 0: not yet, 2: being read, 1: read */
static void fxt_start(void) {
    for (;;) {
        const int s = __atomic_load_n(&started, __ATOMIC_ACQUIRE);
        if (s == 1) return;
        int zero = 0;
        if (s == 0 && __atomic_compare_exchange_n(&started, &zero, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    const char *v = getenv("HOS_NATIVE_FXTRIGGERS");
    int m = !env_on_or("HOS_NATIVE_FXTRIGGERS", 1) ? FXT_OFF : (v && (v[0] | 0x20) == 'c') ? FXT_CHECK : FXT_ON;
    const int supported = !strcmp(hos_main_build_id, FXT_BUILD);
    if (m && !supported) {
        hos_log("fxtriggers: HOS_NATIVE_FXTRIGGERS is for build %s, not %s: off", FXT_BUILD, hos_main_build_id);
        m = FXT_OFF;
    }
    fxt_log = m == FXT_CHECK || (m && env_on("HOS_NATIVE_FXTRIGGERS_LOG"));
    if (m)
        hos_log("fxtriggers: the effect link's emitter matrix (f_8012ba70) and the sounds' angle fraction (f_806fe5f0) on "
                "the host%s (HOS_NATIVE_FXTRIGGERS%s)", m == FXT_CHECK ? ", each call checked against the lifted routine" : "",
                m == FXT_CHECK ? "=check" : ", on by default; =0 runs them lifted");
    fxt_mode = m;
    __atomic_store_n(&hos_fxt_on_8012ba70, m != FXT_OFF, __ATOMIC_RELAXED);
    __atomic_store_n(&hos_fxt_on_806fe5f0, m != FXT_OFF, __ATOMIC_RELAXED);
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
}

/* (the counts only when they are logged: the workers calling this at once would share one cache line) */
static void fxt_count(int routine, int why) {
    if (!fxt_log) return;
    __atomic_fetch_add(&counts[routine][why], 1, __ATOMIC_RELAXED);
    const long n = __atomic_add_fetch(&calls[routine], 1, __ATOMIC_RELAXED);
    if ((n & (FXT_LOG_EVERY - 1)) == 0) {
        long k[WHY_COUNT];
        for (int i = 0; i < WHY_COUNT; i++) k[i] = __atomic_load_n(&counts[routine][i], __ATOMIC_RELAXED);
        hos_log("fxtriggers: %s %ld calls: %s %ld, lifted for %s %ld, %s %ld, %s %ld, %s %ld%s%s %ld", routine_name[routine], n,
                why_name[WHY_TAKEN], k[WHY_TAKEN], why_name[WHY_FLOAT_MODE], k[WHY_FLOAT_MODE], why_name[WHY_RANGE],
                k[WHY_RANGE], why_name[WHY_ALIAS], k[WHY_ALIAS], why_name[WHY_INPUT], k[WHY_INPUT],
                fxt_mode == FXT_CHECK ? ", checked: " : "", fxt_mode == FXT_CHECK ? why_name[WHY_DIFF] : "",
                fxt_mode == FXT_CHECK ? k[WHY_DIFF] : 0);
    }
}

static _Thread_local int fxt_inside;   /* (check mode: the lifted routine called from here skips the gate) */

/* host memory of n guest bytes at a, for bytes the lifted code reads and writes at 32-bit addresses: NULL past the
   guest window or across a 4 GB line (the lifted accesses wrap there, a host pointer would not) */
static uint8_t *fxt_range(uint64_t a, uint64_t n) {
    if (n > 0x100000000ULL || (a & 0xffffffffULL) > 0x100000000ULL - n) return 0;
    return (uint8_t *)hos_guest_range(a, n);
}
/* do [a, a+an) and [b, b+bn) share a byte, by the addresses' low 32 bits (neither crosses a 4 GB line) */
static int fxt_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
    const uint64_t a32 = (uint32_t)a, b32 = (uint32_t)b;
    return a32 < b32 + bn && b32 < a32 + an;
}
static uint32_t nzcv_of(const Ctx *c) { return (uint32_t)c->n << 3 | (uint32_t)c->z << 2 | (uint32_t)c->c << 1 | c->v; }
static void nzcv_to(Ctx *c, uint32_t f) {
    c->n = (uint8_t)(f >> 3 & 1), c->z = (uint8_t)(f >> 2 & 1), c->c = (uint8_t)(f >> 1 & 1), c->v = (uint8_t)(f & 1);
}

/* ---- f_8012ba70 ---- */
static void mtx_from(const Ctx *c, FxtMtxRegs *r) {
    memcpy(r->x, &c->x[8], sizeof r->x);
    memcpy(r->v, c->vreg[0], sizeof r->v);
    memcpy(r->w, c->vreg[16], sizeof r->w);
    r->nzcv = nzcv_of(c);
}
static void mtx_to(Ctx *c, const FxtMtxRegs *r) {
    memcpy(&c->x[8], r->x, sizeof r->x);
    memcpy(c->vreg[0], r->v, sizeof r->v);
    memcpy(c->vreg[16], r->w, sizeof r->w);
    nzcv_to(c, r->nzcv);
}

int hos_fxt_8012ba70(Ctx *c, A64Fn lifted) {
    fxt_start();
    if (fxt_mode == FXT_OFF || (fxt_mode == FXT_CHECK && fxt_inside)) return 0;   /* (the thread-local only in check mode: it can be a call) */
    if (!RECOMP_FPX_OPEN(c)) return fxt_count(R_MTX, WHY_FLOAT_MODE), 0;
    const uint64_t obj = c->x[0], mtx = c->x[1];
    uint8_t *o = fxt_range(obj + 0x70, 0x250);        /* (the copy at +0x70 .. +0xb0, the results at +0x270 .. +0x2c0) */
    const uint8_t *s = fxt_range(mtx, 0x40);
    if (!o || !s) return fxt_count(R_MTX, WHY_RANGE), 0;
    /* the routine stores the copy's second word (at x0+0x78) before it has loaded words 0, 2, 4 and 6 of the matrix: a
       matrix that overlaps that word is read changed, unless it is the copy's own place (the same bytes). By the
       addresses' low 32 bits, as the lifted code reads memory (neither range crosses a 4 GB line: fxt_range) */
    const uint64_t early = (uint32_t)(obj + 0x78), m32 = (uint32_t)mtx;
    if (m32 != early - 8 && m32 < early + 8 && early < m32 + 0x40) return fxt_count(R_MTX, WHY_ALIAS), 0;
    uint8_t m[0x40];
    memcpy(m, s, sizeof m);   /* (every load of the matrix comes before the copy's other stores) */
    FxtMtxRegs r;
    mtx_from(c, &r);          /* (v19 as it is: kept when the first axis is zero) */
    if (!fxt_mtx_8012ba70(m, &r)) return fxt_count(R_MTX, WHY_INPUT), 0;
    if (fxt_mode == FXT_CHECK) {
        const uint64_t fpsr = c->fpsr;
        fxt_inside = 1;
        lifted(c);
        fxt_inside = 0;
        /* (what the lifted code writes: the two blocks of memory, x8..x14, v0..v7, v16..v19; it keeps only the NZCV
           bits it needs, so the flags are not compared. The kernel's promise of no new FPSR flag is: FPSR as before) */
        FxtMtxRegs g;
        mtx_from(c, &g);
        const int dm = memcmp(o, m, sizeof m) != 0, dr = memcmp(o + 0x200, r.out, sizeof r.out) != 0;
        const int dx = memcmp(g.x, r.x, sizeof g.x) != 0, dv = memcmp(g.v, r.v, sizeof g.v) || memcmp(g.w, r.w, sizeof g.w);
        const int df = c->fpsr != fpsr;
        if (dm || dr || dx || dv || df) {
            hos_log("fxtriggers: f_8012ba70 DIFFERENT from the lifted routine:%s%s%s%s%s object %#llx matrix %#llx, lengths "
                    "%#x %#x %#x (host) %#x %#x %#x (lifted)", dm ? " the copy," : "", dr ? " the axes," : "",
                    dx ? " x8..x14," : "", dv ? " v registers," : "", df ? " FPSR," : "", (unsigned long long)obj,
                    (unsigned long long)mtx,
                    (unsigned)r.v[0][0], (unsigned)(r.v[0][0] >> 32), (unsigned)r.v[0][1], (unsigned)g.v[0][0],
                    (unsigned)(g.v[0][0] >> 32), (unsigned)g.v[0][1]);
            fxt_count(R_MTX, WHY_DIFF);
        } else {
            fxt_count(R_MTX, WHY_TAKEN);
        }
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    memcpy(o, m, sizeof m);
    memcpy(o + 0x200, r.out, sizeof r.out);
    A64_MARK(obj + 0x70, sizeof m);
    A64_MARK(obj + 0x270, sizeof r.out);
    mtx_to(c, &r);
    fxt_count(R_MTX, WHY_TAKEN);
    return 1;
}

/* ---- f_806fe5f0 ---- */
#define ANGLE_TABLE_SLOT 0x84cb4a78ULL   /* (the routine's ADRP + LDR: a pointer to the engine's arctangent table) */
#define ANGLE_TABLE_ROWS 129
#define ANGLE_EPS 0x83e604acULL          /* (the routine's ADRP + LDR: the length below which the spread's ratio is 0) */

static void angle_from(const Ctx *c, FxtAngleRegs *r) {
    memcpy(r->x, &c->x[8], sizeof r->x);
    memcpy(r->v, c->vreg[0], sizeof r->v);
    memcpy(r->w, c->vreg[16], sizeof r->w);
    r->nzcv = nzcv_of(c);
}

int hos_fxt_806fe5f0(Ctx *c, A64Fn lifted) {
    fxt_start();
    if (fxt_mode == FXT_OFF || (fxt_mode == FXT_CHECK && fxt_inside)) return 0;
    if (!RECOMP_FPX_OPEN(c)) return fxt_count(R_ANGLE, WHY_FLOAT_MODE), 0;
    const uint64_t pos = c->x[0], mtx = c->x[1], sp = c->x[31];
    const uint8_t *p = fxt_range(pos, 12), *m = fxt_range(mtx, 0x30), *slot = fxt_range(ANGLE_TABLE_SLOT, 8);
    const uint8_t *eps = fxt_range(ANGLE_EPS, 4);
    uint8_t *f = fxt_range(sp - 0x60, 0x60);
    if (!p || !m || !slot || !eps || !f) return fxt_count(R_ANGLE, WHY_RANGE), 0;
    uint64_t tab_addr;
    memcpy(&tab_addr, slot, 8);
    const uint8_t *tab = fxt_range(tab_addr, 8 * ANGLE_TABLE_ROWS);
    if (!tab) return fxt_count(R_ANGLE, WHY_RANGE), 0;
    /* the routine reads the position while it writes its frame: neither it nor the matrix may lie in the frame (the
       table and the constant are the image's; a caller's data is above SP) */
    if (fxt_overlap(pos, 12, sp - 0x60, 0x60) || fxt_overlap(mtx, 0x30, sp - 0x60, 0x60) ||
        fxt_overlap(tab_addr, 8 * ANGLE_TABLE_ROWS, sp - 0x60, 0x60) || fxt_overlap(ANGLE_EPS, 4, sp - 0x60, 0x60) ||
        fxt_overlap(ANGLE_TABLE_SLOT, 8, sp - 0x60, 0x60))
        return fxt_count(R_ANGLE, WHY_ALIAS), 0;
    FxtAngleRegs r;
    angle_from(c, &r);
    memcpy(r.frame, f, sizeof r.frame);
    if (!fxt_angle_806fe5f0(p, m, tab, tab_addr, eps, sp, (uint32_t)c->x[2], (uint32_t)c->x[3], (uint32_t)c->x[4],
                            (uint32_t)c->x[5], &r))
        return fxt_count(R_ANGLE, WHY_INPUT), 0;
    if (fxt_mode == FXT_CHECK) {
        const uint64_t fpsr = c->fpsr;
        fxt_inside = 1;
        lifted(c);
        fxt_inside = 0;
        /* (what the lifted code writes: its frame, x8..x11, v0..v7, v16..v24; NZCV is not comparable, FPSR must be
           as before) */
        FxtAngleRegs g;
        angle_from(c, &g);
        const int dm = memcmp(f, r.frame, sizeof r.frame) != 0, dx = memcmp(g.x, r.x, sizeof g.x) != 0;
        const int da = g.v[0][0] != r.v[0][0] || g.v[0][1] != r.v[0][1];
        const int dv = memcmp(g.v, r.v, sizeof g.v) || memcmp(g.w, r.w, sizeof g.w), df = c->fpsr != fpsr;
        if (dm || dx || dv || df) {
            hos_log("fxtriggers: f_806fe5f0 DIFFERENT from the lifted routine:%s%s%s%s%s position %#llx matrix %#llx, answer "
                    "%#x (host) %#x (lifted)", da ? " THE ANSWER," : "", dm ? " the frame," : "", dx ? " x8..x11," : "",
                    dv ? " v registers," : "", df ? " FPSR," : "", (unsigned long long)pos, (unsigned long long)mtx,
                    (unsigned)r.v[0][0], (unsigned)g.v[0][0]);
            fxt_count(R_ANGLE, WHY_DIFF);
        } else {
            fxt_count(R_ANGLE, WHY_TAKEN);
        }
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    memcpy(f, r.frame, sizeof r.frame);
    /* The scalar stack stores are unmarked, but the lifted STP s5,s4 uses recomp_stp32. */
    A64_MARK(sp - 0x10, 8);
    memcpy(&c->x[8], r.x, sizeof r.x);
    memcpy(c->vreg[0], r.v, sizeof r.v);
    memcpy(c->vreg[16], r.w, sizeof r.w);
    nzcv_to(c, r.nzcv);
    fxt_count(R_ANGLE, WHY_TAKEN);
    return 1;
}
