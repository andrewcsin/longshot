/* (longshot) HOS_NATIVE_CROWD: routines of the game's Havok AI collision avoidance (the townspeople steering round each
   other and round obstacles) on host code, bit for bit. On by default; HOS_NATIVE_CROWD=0 runs them lifted.

   The routines (the kernels are host/crowd_kernels.c), both leaves of hkaiCollisionAvoidance::Solver::solve
   (f_820def60) with a hook first in the function (nx2/oot_patches.py patch_crowd_native):
     capsule  f_820e2520  scoreCapsuleObstacles' per-capsule routine (called by f_820e2350): one capsule's time to impact
                          for each of the 128 quantized candidate velocities, kept as the minimum in the score table, and
                          the push-out vector when the character is inside it
     agent    f_820e1d60  scoreAgentObstacles' per-neighbour routine: one neighbouring character's time to collision for
                          each candidate (the score table) and a penalty per candidate (the penalty table), or when the
                          two overlap the push-out vector and the score table from a constant
     choose   f_820e3140  chooseBestCandidate: its loop (0x820e33d4 to 0x820e35d4) scores the 128 candidates and keeps
                          the best of each lane with its index. A hook at the loop's head (the first entry, x26 == 0)
                          runs the 32 iterations while the Havok monitor stream is off (the loop then calls and stores
                          nothing) and jumps to the exit; the call before the loop (f_820e2d40), the choice after it
                          (f_81f33b18) and the monitor branch stay lifted. Check mode compares at the exit label.
   They run on the collision avoidance worker (NavMeshCAStepDepWorker1, priority 22), off the frame's critical path in
   the profiles measured: what a native routine saves is CPU time, not frame time.

     HOS_NATIVE_CROWD unset / 1  a call on the host when the kernel can prove the game's bits; else the lifted routine
     HOS_NATIVE_CROWD=0          every call runs as lifted, as on main (the hook asks the switch and returns at once)
     HOS_NATIVE_CROWD=check      the kernel's answer into a copy, then the lifted routine for real, then both compared:
                                 the bytes the call writes, x0, FPSR, v8 / v9 (NZCV apart: the lift keeps only the flags a
                                 later instruction reads). The lifted result is the one kept. Slow: for a look in the game

   What a kernel takes: the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
   already set), and the rules in crowd_kernels.c (no tiny value anywhere, no NaN or subnormal stored, the float
   environment's flags read back). Guest memory: a kernel reads only what the lifted routine reads on the same path
   (a pointer cell behind an early return is not read when the call returns early) and only once the range is known to
   be mapped (hos_mem_region); the ranges it stores to must be mapped and outside the image; else the lifted routine
   runs. Stores use the lifted code's GPU-page marking policy.

   The log: an "oot: crowd" line at most every 10 s while calls come (per routine: calls, native, lifted and why; in check
   mode also calls compared, NZCV differences (the lift's) and MISMATCHES), and the first mismatch's detail. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "crowd_kernels.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CROWD_MODE_OFF, CROWD_MODE_ON, CROWD_MODE_CHECK };
static int crowd_mode_now = -1;

static int crowd_mode(void) {
    int m = __atomic_load_n(&crowd_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_CROWD");
        int unset = -1;
        m = !env_on_or("HOS_NATIVE_CROWD", 1) ? CROWD_MODE_OFF : (v && (v[0] | 0x20) == 'c') ? CROWD_MODE_CHECK : CROWD_MODE_ON;
        if (__atomic_compare_exchange_n(&crowd_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: crowd: collision avoidance routines on the host (HOS_NATIVE_CROWD%s)",
                    m == CROWD_MODE_CHECK ? "=check: each call compared with the lifted code, which is kept" : ", on by default; =0 runs them lifted");
        m = __atomic_load_n(&crowd_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { K_CAPSULE, K_AGENT, K_CHOOSE, K_COUNT };
static const char *const crowd_name[K_COUNT] = {"capsule f_820e2520", "agent f_820e1d60", "choose f_820e3140"};
enum { S_CALLS, S_NATIVE, S_CHECKED, S_NZCV, S_MISMATCH, S_WHY0, S_COUNT = S_WHY0 + CROWD_NREASONS };
static long crowd_total[K_COUNT][S_COUNT];
static _Thread_local long crowd_local[K_COUNT][S_COUNT];
static _Thread_local unsigned crowd_local_calls;
static _Thread_local int crowd_inside;   /* (check mode: the lifted routine runs with the hook at its head) */
static int64_t crowd_last_log;
static int crowd_first_logged;
#define CROWD_LOG_NS 10000000000LL
#define CROWD_FLUSH_CALLS 256

static void crowd_log_line(void) {
    static const char *const why[CROWD_NREASONS] = CROWD_REASON_NAMES;
    const int check = crowd_mode() == CROWD_MODE_CHECK;
    char line[1536];
    size_t at = (size_t)snprintf(line, sizeof line, "oot: crowd (HOS_NATIVE_CROWD=%s)", check ? "check" : "1");
    for (int k = 0; k < K_COUNT && at < sizeof line; k++) {
        long s[S_COUNT];
        for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&crowd_total[k][i], __ATOMIC_RELAXED);
        at += (size_t)snprintf(line + at, sizeof line - at, "%s %s: calls %ld, native %ld, lifted:", k ? ";" : "", crowd_name[k],
                               s[S_CALLS], s[S_NATIVE]);
        for (int r = 1; r < CROWD_NREASONS && at < sizeof line; r++)
            if (s[S_WHY0 + r]) at += (size_t)snprintf(line + at, sizeof line - at, " %s %ld", why[r], s[S_WHY0 + r]);
        if (check && at < sizeof line)
            at += (size_t)snprintf(line + at, sizeof line - at, ", compared %ld, NZCV (the lift's) %ld, MISMATCHES %ld",
                                   s[S_CHECKED], s[S_NZCV], s[S_MISMATCH]);
    }
    hos_log("%s", line);
}

static void crowd_flush(void) {
    for (int k = 0; k < K_COUNT; k++)
        for (int i = 0; i < S_COUNT; i++)
            if (crowd_local[k][i]) __atomic_fetch_add(&crowd_total[k][i], crowd_local[k][i], __ATOMIC_RELAXED), crowd_local[k][i] = 0;
    crowd_local_calls = 0;
    const int64_t now = hos_now_ns();
    int64_t last = __atomic_load_n(&crowd_last_log, __ATOMIC_RELAXED);
    if (!last) {   /* (the first flush starts the clock) */
        __atomic_compare_exchange_n(&crowd_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now - last >= CROWD_LOG_NS && __atomic_compare_exchange_n(&crowd_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        crowd_log_line();
}

static inline void crowd_call_done(void) {
    if (++crowd_local_calls >= CROWD_FLUSH_CALLS) crowd_flush();
}

/* A range the kernels read: mapped guest memory only (the image, the system region in use, the heap or an address
   region), never merely inside the guest window, where a page nothing handed out may be reserved and not committed.
   hos_mem_region takes the address map's lock for anything outside the image. Measured with its body on its own
   (one thread, the lock free): about 2 ns an ask in the image (no lock), 5 ns in the heap or the system region, 42 ns
   in the last of 64 address regions; a call asks 10 to 16 times, most of them in the image or the heap. */
static void *crowd_range(uint64_t a, uint64_t n) { return hos_mem_region(a, n) ? GP(a) : NULL; }

/* The ranges a call stores to (the score table, the penalty table, the accumulator): mapped guest memory outside the
   image, which holds the game's code and read-only data. Checked before anything is written; a call that fails runs
   the lifted routine (counted as "range"). */
static int crowd_writable(uint64_t a, uint64_t n) {
    const int cls = hos_mem_region(a, n);
    return cls && cls != HOS_MEM_IMAGE;
}
static int crowd_out_writable(const CrowdOut *o) {
    return (!o->acc_w || crowd_writable(o->acc_at, 16)) && (!o->pen_w || crowd_writable(o->pen_at, 512)) &&
           (!o->table_w || crowd_writable(o->table_at, 512));
}

/* ---- the answers -------------------------------------------------------------------------------------------------- */
static void crowd_set_regs(Ctx *c, const CrowdOut *o) {
    c->x[0] = o->w0;
    c->fpsr |= o->fpsr_or;
    c->n = (uint8_t)(o->nzcv >> 3 & 1), c->z = (uint8_t)(o->nzcv >> 2 & 1), c->c = (uint8_t)(o->nzcv >> 1 & 1), c->v = (uint8_t)(o->nzcv & 1);
    if (o->clear_v89) c->vreg[8][1] = 0, c->vreg[9][1] = 0;   /* (f_820e1d60's ldp d9, d8) */
}

/* the stores, in the game's order (the accumulator before the loop; the penalty and score tables do not overlap) */
static void crowd_copy(uint64_t at, const uint8_t *src, size_t n) {
    memcpy(GP(at), src, n);
#ifdef A64_MARK
    /* The corresponding lifted stores are 16 bytes each, including across page boundaries. */
    for (size_t i = 0; i < n; i += 16) A64_MARK(at + i, 16);
#endif
}

static void crowd_store(const CrowdOut *o) {
    if (o->acc_w) crowd_copy(o->acc_at, o->acc, 16);
    if (o->pen_w) crowd_copy(o->pen_at, o->pen, 512);
    if (o->table_w) crowd_copy(o->table_at, o->table, 512);
}

static const char *crowd_differs(uint64_t at, const uint8_t *want, size_t n, size_t *off) {
    const uint8_t *p = (const uint8_t *)hos_guest_range(at, n);
    if (!p) return "a range";
    if (!memcmp(p, want, n)) return NULL;
    *off = 0;
    while (*off < n && p[*off] == want[*off]) ++*off;
    return "bytes";
}

/* check mode: the lifted routine has run; its bytes and registers against the kernel's */
typedef struct CrowdRegs {
    uint64_t x0, fpsr, v89[2][2];
    uint8_t n, z, c, v;
} CrowdRegs;

static void crowd_compare(int k, const CrowdRegs *want, const Ctx *got, const CrowdOut *o) {
    crowd_local[k][S_CHECKED]++;
    const char *what = NULL;
    size_t off = 0;
    if (o->acc_w && crowd_differs(o->acc_at, o->acc, 16, &off)) what = "the accumulator";
    if (!what && o->pen_w && crowd_differs(o->pen_at, o->pen, 512, &off)) what = "the penalty table";
    if (!what && o->table_w && crowd_differs(o->table_at, o->table, 512, &off)) what = "the score table";
    if (!what && want->x0 != got->x[0]) what = "x0";
    if (!what && want->fpsr != got->fpsr) what = "FPSR";
    if (!what && memcmp(want->v89, got->vreg[8], sizeof want->v89)) what = "v8 / v9";
    if (what) {
        crowd_local[k][S_MISMATCH]++;
        if (!__atomic_exchange_n(&crowd_first_logged, 1, __ATOMIC_RELAXED))
            hos_log("oot: crowd: MISMATCH (the first) %s (path %d): %s differs (byte %zu; x0 %" PRIu64 "/%" PRIu64
                    ", FPSR %#" PRIx64 "/%#" PRIx64 ")", crowd_name[k], o->path, what, off, want->x0, got->x[0],
                    (uint64_t)want->fpsr, (uint64_t)got->fpsr);
        return;
    }
    if (want->n != got->n || want->z != got->z || want->c != got->c || want->v != got->v) crowd_local[k][S_NZCV]++;
}

typedef int (*CrowdKernel)(const uint64_t *x, uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why);

static int crowd_answer(int k, CrowdKernel kernel, Ctx *c, A64Fn lifted) {
    if (crowd_inside) return 0;
    const int mode = crowd_mode();
    if (!mode) return 0;
    crowd_local[k][S_CALLS]++;
    if (!RECOMP_FPX_OPEN(c)) return crowd_local[k][S_WHY0 + CROWD_FPX]++, crowd_call_done(), 0;
    CrowdOut o;
    int why = 0;
    if (!kernel(c->x, c->x[31], (int)((c->fpcr >> 24) & 1), crowd_range, &o, &why))
        return crowd_local[k][S_WHY0 + why]++, crowd_call_done(), 0;
    if (!crowd_out_writable(&o)) return crowd_local[k][S_WHY0 + CROWD_RANGE]++, crowd_call_done(), 0;
    crowd_local[k][S_NATIVE]++;
    if (mode == CROWD_MODE_CHECK) {
        CrowdRegs want = { .x0 = o.w0, .fpsr = c->fpsr | o.fpsr_or,
                           .n = (uint8_t)(o.nzcv >> 3 & 1), .z = (uint8_t)(o.nzcv >> 2 & 1),
                           .c = (uint8_t)(o.nzcv >> 1 & 1), .v = (uint8_t)(o.nzcv & 1) };
        memcpy(want.v89, c->vreg[8], sizeof want.v89);
        if (o.clear_v89) want.v89[0][1] = 0, want.v89[1][1] = 0;
        crowd_inside = 1;
        lifted(c);
        crowd_inside = 0;
        crowd_compare(k, &want, c, &o);
        crowd_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    crowd_store(&o);
    crowd_set_regs(c, &o);
    crowd_call_done();
    return 1;
}

static int crowd_capsule(const uint64_t *x, uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why) {
    return crowd_capsule_820e2520(x, sp, fz, range, o, why);
}
static int crowd_agent(const uint64_t *x, uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why) {
    return crowd_agent_820e1d60(x, sp, fz, range, o, why);
}

/* "if (hos_crowd_820e2520(c, f_820e2520)) return;" first in the lifted routine, and the same for f_820e1d60 */
int hos_crowd_820e2520(Ctx *c, A64Fn lifted) { return crowd_answer(K_CAPSULE, crowd_capsule, c, lifted); }
int hos_crowd_820e1d60(Ctx *c, A64Fn lifted) { return crowd_answer(K_AGENT, crowd_agent, c, lifted); }

/* ---- f_820e3140's loop ------------------------------------------------------------------------------------------- */
/* check mode: the kernel's registers for the loop's exit, compared there by hos_crowd_820e3140_exit */
static _Thread_local struct { int armed; uint64_t fpsr; CrowdLoop o; } crowd_pending;

static void crowd_loop_regs(Ctx *c, const CrowdLoop *o) {
    memcpy(c->vreg, o->v, sizeof o->v);
    c->x[0] = o->x0, c->x[8] = o->x8, c->x[22] = o->x22, c->x[24] = o->x24, c->x[25] = o->x25, c->x[26] = o->x26;
    c->fpsr |= o->fpsr_or;
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* (cmp x26, #0x20 with x26 == 32) */
}

/* At the loop's head L_820e33d4: 1 = the loop done, the registers as it leaves them. The caller polls before the exit. */
int hos_crowd_820e3140(Ctx *c) {
    crowd_pending.armed = 0;
    const int mode = crowd_mode();
    if (!mode) return 0;
    crowd_local[K_CHOOSE][S_CALLS]++;
    if (!RECOMP_FPX_OPEN(c)) return crowd_local[K_CHOOSE][S_WHY0 + CROWD_FPX]++, crowd_call_done(), 0;
    int why = 0;
    if (!crowd_choose_820e3140(c->x, (const uint64_t (*)[2])c->vreg, (int)((c->fpcr >> 24) & 1), crowd_range,
                               &crowd_pending.o, &why))
        return crowd_local[K_CHOOSE][S_WHY0 + why]++, crowd_call_done(), 0;
    crowd_local[K_CHOOSE][S_NATIVE]++;
    if (mode == CROWD_MODE_CHECK) {   /* (the lifted loop runs; its exit compares) */
        crowd_pending.armed = 1, crowd_pending.fpsr = c->fpsr | crowd_pending.o.fpsr_or;
        return 0;
    }
    crowd_loop_regs(c, &crowd_pending.o);
    crowd_call_done();
    return 1;
}

/* "hos_crowd_820e3140_exit(c);" after the loop's exit label L_820e35d4 */
void hos_crowd_820e3140_exit(Ctx *c) {
    if (!crowd_pending.armed) return;
    crowd_pending.armed = 0;
    const CrowdLoop *o = &crowd_pending.o;
    crowd_local[K_CHOOSE][S_CHECKED]++;
    const char *what = NULL;
    if (memcmp(c->vreg, o->v, sizeof o->v)) what = "a vector register";
    else if (c->x[0] != o->x0 || c->x[8] != o->x8 || c->x[22] != o->x22 || c->x[24] != o->x24 || c->x[25] != o->x25 ||
             c->x[26] != o->x26)
        what = "an x register";
    else if (c->fpsr != crowd_pending.fpsr)
        what = "FPSR";
    if (what) {
        crowd_local[K_CHOOSE][S_MISMATCH]++;
        if (!__atomic_exchange_n(&crowd_first_logged, 1, __ATOMIC_RELAXED))
            hos_log("oot: crowd: MISMATCH (the first) %s: %s differs at the loop's exit (FPSR %#" PRIx64 "/%#" PRIx64 ")",
                    crowd_name[K_CHOOSE], what, (uint64_t)crowd_pending.fpsr, (uint64_t)c->fpsr);
    } else if (!c->z) {
        crowd_local[K_CHOOSE][S_NZCV]++;
    }
    crowd_call_done();
}
