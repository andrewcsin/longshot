/* (longshot) HOS_NATIVE_FXTRIGGERS: routines of the game's effect and sound trigger code on host code
   (host/fxt_kernels.c), bit for bit. Off by default.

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

     HOS_NATIVE_FXTRIGGERS=1      on the host when the call is in fxt_kernels.h's class (the lift's own gate for native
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

volatile int hos_fxt_on_8012ba70 = 1;   /* (nx2/oot_patches.py FXT_GATES: 1 until the first call has read the switch) */

enum { FXT_OFF, FXT_ON, FXT_CHECK };
enum { WHY_TAKEN, WHY_FLOAT_MODE, WHY_RANGE, WHY_ALIAS, WHY_INPUT, WHY_DIFF, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = {"taken", "FPCR/FPSR", "memory", "overlap", "inputs", "DIFFERENT"};
#define FXT_LOG_EVERY (1L << 16)
static int fxt_mode = -1, fxt_log;
static long counts[WHY_COUNT], calls;

static int started;   /* 0: not yet, 2: being read, 1: read */
static void fxt_start(void) {
    for (;;) {
        const int s = __atomic_load_n(&started, __ATOMIC_ACQUIRE);
        if (s == 1) return;
        int zero = 0;
        if (s == 0 && __atomic_compare_exchange_n(&started, &zero, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    const char *v = getenv("HOS_NATIVE_FXTRIGGERS");
    int m = !env_on("HOS_NATIVE_FXTRIGGERS") ? FXT_OFF : (v && (v[0] | 0x20) == 'c') ? FXT_CHECK : FXT_ON;
    const int supported = !strcmp(hos_main_build_id, FXT_BUILD);
    if (m && !supported) {
        hos_log("fxtriggers: HOS_NATIVE_FXTRIGGERS is for build %s, not %s: off", FXT_BUILD, hos_main_build_id);
        m = FXT_OFF;
    }
    fxt_log = m == FXT_CHECK || (m && env_on("HOS_NATIVE_FXTRIGGERS_LOG"));
    if (m)
        hos_log("fxtriggers: the effect link's emitter matrix (f_8012ba70) on the host%s (HOS_NATIVE_FXTRIGGERS)",
                m == FXT_CHECK ? ", each call checked against the lifted routine" : "");
    fxt_mode = m;
    hos_fxt_on_8012ba70 = m != FXT_OFF;
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
}

/* (the counts only when they are logged: the workers calling this at once would share one cache line) */
static void fxt_count(int why) {
    if (!fxt_log) return;
    __atomic_fetch_add(&counts[why], 1, __ATOMIC_RELAXED);
    const long n = __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    if ((n & (FXT_LOG_EVERY - 1)) == 0) {
        long k[WHY_COUNT];
        for (int i = 0; i < WHY_COUNT; i++) k[i] = __atomic_load_n(&counts[i], __ATOMIC_RELAXED);
        hos_log("fxtriggers: f_8012ba70 %ld calls: %s %ld, lifted for %s %ld, %s %ld, %s %ld, %s %ld%s%s %ld", n,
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

static void regs_from(const Ctx *c, FxtMtxRegs *r) {
    memcpy(r->x, &c->x[8], sizeof r->x);
    memcpy(r->v, c->vreg[0], sizeof r->v);
    memcpy(r->w, c->vreg[16], sizeof r->w);
    r->nzcv = (uint32_t)c->n << 3 | (uint32_t)c->z << 2 | (uint32_t)c->c << 1 | c->v;
}
static void regs_to(Ctx *c, const FxtMtxRegs *r) {
    memcpy(&c->x[8], r->x, sizeof r->x);
    memcpy(c->vreg[0], r->v, sizeof r->v);
    memcpy(c->vreg[16], r->w, sizeof r->w);
    c->n = (uint8_t)(r->nzcv >> 3 & 1), c->z = (uint8_t)(r->nzcv >> 2 & 1), c->c = (uint8_t)(r->nzcv >> 1 & 1),
    c->v = (uint8_t)(r->nzcv & 1);
}

int hos_fxt_8012ba70(Ctx *c, A64Fn lifted) {
    if (fxt_mode < 0) fxt_start();
    if (fxt_mode == FXT_OFF || (fxt_mode == FXT_CHECK && fxt_inside)) return 0;   /* (the thread-local only in check mode: it can be a call) */
    if (!RECOMP_FPX_OPEN(c)) return fxt_count(WHY_FLOAT_MODE), 0;
    const uint64_t obj = c->x[0], mtx = c->x[1];
    uint8_t *o = fxt_range(obj + 0x70, 0x250);        /* (the copy at +0x70 .. +0xb0, the results at +0x270 .. +0x2c0) */
    const uint8_t *s = fxt_range(mtx, 0x40);
    if (!o || !s) return fxt_count(WHY_RANGE), 0;
    /* the routine stores the copy's second word (at x0+0x78) before it has loaded words 0, 2, 4 and 6 of the matrix: a
       matrix that overlaps that word is read changed, unless it is the copy's own place (the same bytes). By the
       addresses' low 32 bits, as the lifted code reads memory (neither range crosses a 4 GB line: fxt_range) */
    const uint64_t early = (uint32_t)(obj + 0x78), m32 = (uint32_t)mtx;
    if (m32 != early - 8 && m32 < early + 8 && early < m32 + 0x40) return fxt_count(WHY_ALIAS), 0;
    uint8_t m[0x40];
    memcpy(m, s, sizeof m);   /* (every load of the matrix comes before the copy's other stores) */
    FxtMtxRegs r;
    regs_from(c, &r);         /* (v19 as it is: kept when the first axis is zero) */
    if (!fxt_mtx_8012ba70(m, &r)) return fxt_count(WHY_INPUT), 0;
    if (fxt_mode == FXT_CHECK) {
        const uint64_t fpsr = c->fpsr;
        fxt_inside = 1;
        lifted(c);
        fxt_inside = 0;
        /* (what the lifted code writes: the two blocks of memory, x8..x14, v0..v7, v16..v19; it keeps only the NZCV
           bits it needs, so the flags are not compared. The kernel's promise of no new FPSR flag is: FPSR as before) */
        FxtMtxRegs g;
        regs_from(c, &g);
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
            fxt_count(WHY_DIFF);
        } else {
            fxt_count(WHY_TAKEN);
        }
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    memcpy(o, m, sizeof m);
    memcpy(o + 0x200, r.out, sizeof r.out);
    HOS_WRITTEN(o, sizeof m);
    HOS_WRITTEN(o + 0x200, sizeof r.out);
    regs_to(c, &r);
    fxt_count(WHY_TAKEN);
    return 1;
}
