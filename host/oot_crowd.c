/* (longshot) HOS_NATIVE_CROWD: routines of the game's Havok AI collision avoidance (the townspeople steering round each
   other and round obstacles) on host code, bit for bit. Off by default.

   The routines (the kernels are host/crowd_kernels.c):
     capsule  f_820e2520  scoreCapsuleObstacles' per-capsule routine (Solver::solve, called by f_820e2350): one capsule's
                          time to impact for each of the 128 quantized candidate velocities, kept as the minimum in the
                          score table, and the push-out vector when the character is inside it. A leaf: a hook first in
                          the function (nx2/oot_patches.py patch_crowd_native).
   They run on the collision avoidance worker (NavMeshCAStepDepWorker1, priority 22), off the frame's critical path in
   the profiles measured: what a native routine saves is CPU time, not frame time.

     HOS_NATIVE_CROWD unset / 0  every call runs as lifted (the hook asks the switch and returns at once)
     HOS_NATIVE_CROWD=1          a call on the host when the kernel can prove the game's bits; else the lifted routine
     HOS_NATIVE_CROWD=check      the kernel's answer into a copy, then the lifted routine for real, then both compared:
                                 the bytes the call writes, x0, FPSR (NZCV apart: the lift keeps only the flags a later
                                 instruction reads). The lifted result is the one kept. Slow: for a look in the game

   What a kernel takes: the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
   already set), and the rules in crowd_kernels.c (no tiny value anywhere, no NaN or subnormal stored, the float
   environment's flags read back). Every page the hook writes is marked (hos_guest_copy).

   The log: an "oot: crowd" line at most every 10 s while calls come (calls, native, lifted and why; in check mode also
   calls compared, NZCV differences (the lift's) and MISMATCHES), and the first mismatch's detail. */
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
        m = !env_on("HOS_NATIVE_CROWD") ? CROWD_MODE_OFF : (v && (v[0] | 0x20) == 'c') ? CROWD_MODE_CHECK : CROWD_MODE_ON;
        if (__atomic_compare_exchange_n(&crowd_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: crowd: collision avoidance routines on the host (HOS_NATIVE_CROWD%s)",
                    m == CROWD_MODE_CHECK ? "=check: each call compared with the lifted code, which is kept" : "=1");
        m = __atomic_load_n(&crowd_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { S_CALLS, S_NATIVE, S_CHECKED, S_NZCV, S_MISMATCH, S_WHY0, S_COUNT = S_WHY0 + CROWD_NREASONS };
static long crowd_total[S_COUNT];
static _Thread_local long crowd_local[S_COUNT];
static _Thread_local unsigned crowd_local_calls;
static _Thread_local int crowd_inside;   /* (check mode: the lifted routine runs with the hook at its head) */
static int64_t crowd_last_log;
static int crowd_first_logged;
#define CROWD_LOG_NS 10000000000LL
#define CROWD_FLUSH_CALLS 256

static void crowd_log_line(void) {
    static const char *const why[CROWD_NREASONS] = CROWD_REASON_NAMES;
    long s[S_COUNT];
    for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&crowd_total[i], __ATOMIC_RELAXED);
    const int check = crowd_mode() == CROWD_MODE_CHECK;
    char line[768];
    size_t at = (size_t)snprintf(line, sizeof line, "oot: crowd (HOS_NATIVE_CROWD=%s) capsule f_820e2520: calls %ld, native %ld, lifted:",
                                 check ? "check" : "1", s[S_CALLS], s[S_NATIVE]);
    for (int k = 1; k < CROWD_NREASONS && at < sizeof line; k++)
        if (s[S_WHY0 + k]) at += (size_t)snprintf(line + at, sizeof line - at, " %s %ld", why[k], s[S_WHY0 + k]);
    if (check && at < sizeof line)
        snprintf(line + at, sizeof line - at, "; compared %ld, NZCV (the lift's) %ld, MISMATCHES %ld", s[S_CHECKED], s[S_NZCV],
                 s[S_MISMATCH]);
    hos_log("%s", line);
}

static void crowd_flush(void) {
    for (int i = 0; i < S_COUNT; i++)
        if (crowd_local[i]) __atomic_fetch_add(&crowd_total[i], crowd_local[i], __ATOMIC_RELAXED), crowd_local[i] = 0;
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

static void *crowd_range(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }

/* ---- f_820e2520 --------------------------------------------------------------------------------------------------- */
static void crowd_set_regs(Ctx *c, const CrowdOut *o) {
    c->x[0] = o->w0;
    c->fpsr |= o->fpsr_or;
    c->n = (uint8_t)(o->nzcv >> 3 & 1), c->z = (uint8_t)(o->nzcv >> 2 & 1), c->c = (uint8_t)(o->nzcv >> 1 & 1), c->v = (uint8_t)(o->nzcv & 1);
}

/* check mode: the lifted routine has run; its bytes and registers against the kernel's */
static void crowd_compare(const Ctx *want, const Ctx *got, const CrowdOut *o) {
    crowd_local[S_CHECKED]++;
    const char *what = NULL;
    size_t off = 0;
    if (o->acc_w) {
        const uint8_t *p = (const uint8_t *)hos_guest_range(o->acc_at, 16);
        if (!p) what = "the accumulator's range";
        else if (memcmp(p, o->acc, 16)) {
            what = "the accumulator";
            while (off < 16 && p[off] == o->acc[off]) off++;
        }
    }
    if (!what && o->table_w) {
        const uint8_t *p = (const uint8_t *)hos_guest_range(o->table_at, 512);
        if (!p) what = "the score table's range";
        else if (memcmp(p, o->table, 512)) {
            what = "the score table";
            while (off < 512 && p[off] == o->table[off]) off++;
        }
    }
    if (!what && want->x[0] != got->x[0]) what = "x0";
    if (!what && want->fpsr != got->fpsr) what = "FPSR";
    if (what) {
        crowd_local[S_MISMATCH]++;
        if (!__atomic_exchange_n(&crowd_first_logged, 1, __ATOMIC_RELAXED))
            hos_log("oot: crowd: MISMATCH (the first) capsule f_820e2520 (path %d): %s differs (byte %zu; x0 %" PRIu64 "/%" PRIu64
                    ", FPSR %#" PRIx64 "/%#" PRIx64 ")", o->path, what, off, want->x[0], got->x[0], (uint64_t)want->fpsr,
                    (uint64_t)got->fpsr);
        return;
    }
    if (want->n != got->n || want->z != got->z || want->c != got->c || want->v != got->v) crowd_local[S_NZCV]++;
}

/* "if (hos_crowd_820e2520(c, f_820e2520)) return;" first in the lifted routine */
int hos_crowd_820e2520(Ctx *c, A64Fn lifted) {
    if (crowd_inside) return 0;
    const int mode = crowd_mode();
    if (!mode) return 0;
    crowd_local[S_CALLS]++;
    if (!RECOMP_FPX_OPEN(c)) return crowd_local[S_WHY0 + CROWD_FPX]++, crowd_call_done(), 0;
    CrowdOut o;
    int why = 0;
    if (!crowd_capsule_820e2520(c->x, c->x[31], (int)((c->fpcr >> 24) & 1), crowd_range, &o, &why))
        return crowd_local[S_WHY0 + why]++, crowd_call_done(), 0;
    crowd_local[S_NATIVE]++;
    if (mode == CROWD_MODE_CHECK) {
        Ctx want = *c;
        crowd_set_regs(&want, &o);
        crowd_inside = 1;
        lifted(c);
        crowd_inside = 0;
        crowd_compare(&want, c, &o);
        crowd_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    if (o.acc_w) hos_guest_copy(o.acc_at, o.acc, 16);   /* (the game stores the accumulator before the table) */
    if (o.table_w) hos_guest_copy(o.table_at, o.table, 512);
    crowd_set_regs(c, &o);
    crowd_call_done();
    return 1;
}
