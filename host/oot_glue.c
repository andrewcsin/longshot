/* (longshot) HOS_NATIVE_GLUE: leaf routines of the game's physics glue (its own side of Havok) on host code, bit for bit.
   Off by default.

   The routines (the kernels are host/glue_kernels.c, which says what each computes and the proof rule):
     quat   f_801c0d7c  a rotation matrix to a normalised quaternion (called from Havok cloth and the cloth jobs)
     quat2  f_804f8990  the same routine, a byte-for-byte copy elsewhere in the image (the same kernel)
     aabb   f_80825860  a box under a transform, rounded outwards in double
     qst    f_80171890  a point under a QsTransform (translation, rotation quaternion, scale)
   Each is a leaf (no calls, no stack); nx2/oot_patches.py (patch_glue_native) puts one hook first in each lifted
   function; this file answers them.

     HOS_NATIVE_GLUE unset / 0  every call runs as lifted (each hook asks the switch and returns at once)
     HOS_NATIVE_GLUE=1          a call on the host when the kernel can prove the game's bits (the lift's gate for native
                                float, RECOMP_FPX_OPEN, and every float operand in the kernels' class), otherwise lifted
     HOS_NATIVE_GLUE=check      the kernel into a copy of the bytes the call writes and a copy of the registers, then the
                                lifted routine for real, then both compared: the bytes, every x and v register, FPSR and
                                NZCV. The lifted result is the one kept. A call the kernel declined is not compared
                                (counted); nor is an empty box whose input and output overlap (the copy could not see
                                what the routine sees). An NZCV difference alone is the lift's (it keeps only the flags a
                                later instruction of the routine reads) and is counted apart. Slow: for a look in the game

   Pages a kernel wrote are marked (HOS_WRITTEN), as the lifted stores mark theirs. The log: an "oot: glue" line at most
   every 10 s while calls come (per routine: calls, native, lifted and why; in check mode also compared, not compared,
   lift-only flag differences and MISMATCHES), and the first mismatch's detail. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "glue_kernels.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GLUE_OFF, GLUE_ON, GLUE_CHECK };
static int glue_mode_now = -1;

static int glue_mode(void) {
    int m = __atomic_load_n(&glue_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_GLUE");
        int unset = -1;
        m = !env_on("HOS_NATIVE_GLUE") ? GLUE_OFF : (v && (v[0] | 0x20) == 'c') ? GLUE_CHECK : GLUE_ON;
        if (__atomic_compare_exchange_n(&glue_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: glue: four physics glue routines on the host (HOS_NATIVE_GLUE%s)",
                    m == GLUE_CHECK ? "=check: each call compared with the lifted code, which is kept" : "=1");
        m = __atomic_load_n(&glue_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { K_QUAT, K_QUAT2, K_AABB, K_QST, K_COUNT };
static const char *const glue_name[K_COUNT] = {"quat f_801c0d7c", "quat2 f_804f8990", "aabb f_80825860", "qst f_80171890"};
enum { S_CALLS, S_NATIVE, S_GATE, S_RANGE, S_VALUES, S_CHECKED, S_UNCHECKED, S_FLAGS, S_MISMATCH, S_COUNT };
static long glue_total[K_COUNT][S_COUNT];
static _Thread_local long glue_local[K_COUNT][S_COUNT];
static _Thread_local unsigned glue_local_calls;
static int64_t glue_last_log;
static int glue_reported;   /* (the first mismatch's detail is logged; the count says the rest) */
#define GLUE_LOG_NS 10000000000LL
#define GLUE_FLUSH_CALLS 1024

static void glue_log_line(void) {
    char line[1400];
    size_t at = 0;
    const int check = glue_mode() == GLUE_CHECK;
    long mism = 0;
    at += (size_t)snprintf(line + at, sizeof line - at, "oot: glue (HOS_NATIVE_GLUE=%s)", check ? "check" : "1");
    for (int k = 0; k < K_COUNT && at < sizeof line; k++) {
        long s[S_COUNT];
        for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&glue_total[k][i], __ATOMIC_RELAXED);
        mism += s[S_MISMATCH];
        at += (size_t)snprintf(line + at, sizeof line - at,
                               "%s %s: calls %ld (native %ld; lifted: FPCR/FPSR %ld, memory %ld, values %ld)",
                               k ? ";" : "", glue_name[k], s[S_CALLS], s[S_NATIVE], s[S_GATE], s[S_RANGE], s[S_VALUES]);
        if (check && at < sizeof line)
            at += (size_t)snprintf(line + at, sizeof line - at, ", compared %ld, not compared %ld, lift's flags %ld, MISMATCHES %ld",
                                   s[S_CHECKED], s[S_UNCHECKED], s[S_FLAGS], s[S_MISMATCH]);
    }
    if (check && at < sizeof line) snprintf(line + at, sizeof line - at, "; MISMATCHES in all %ld", mism);
    hos_log("%s", line);
}

/* the thread's counts into the totals, and the line when 10 s have passed since the last */
static void glue_flush(void) {
    for (int k = 0; k < K_COUNT; k++)
        for (int i = 0; i < S_COUNT; i++)
            if (glue_local[k][i]) __atomic_fetch_add(&glue_total[k][i], glue_local[k][i], __ATOMIC_RELAXED), glue_local[k][i] = 0;
    glue_local_calls = 0;
    const int64_t now = hos_now_ns();
    int64_t last = __atomic_load_n(&glue_last_log, __ATOMIC_RELAXED);
    if (!last) {   /* (the first flush starts the clock) */
        __atomic_compare_exchange_n(&glue_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now - last >= GLUE_LOG_NS && __atomic_compare_exchange_n(&glue_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        glue_log_line();
}

static inline void glue_count(int k, int s) { glue_local[k][s]++; }
static inline void glue_call_done(void) {
    if (++glue_local_calls >= GLUE_FLUSH_CALLS) glue_flush();
}

/* ---- check mode ------------------------------------------------------------------------------------------------------ */
typedef struct GlueCopy {   /* the bytes a call writes: where they are, and the kernel's copy of them */
    uint8_t *real;
    size_t n;
    uint8_t buf[32];
} GlueCopy;

/* the host's registers against the lifted code's: 0 equal, 1 equal but NZCV, 2 different (what: the first) */
static int glue_ctx_diff(const Ctx *want, const Ctx *got, char *what, size_t what_n) {
    for (int r = 0; r < 32; r++)
        if (want->x[r] != got->x[r]) {
            snprintf(what, what_n, "x%d host %#" PRIx64 " lifted %#" PRIx64, r, want->x[r], got->x[r]);
            return 2;
        }
    for (int r = 0; r < 32; r++)
        if (want->vreg[r][0] != got->vreg[r][0] || want->vreg[r][1] != got->vreg[r][1]) {
            snprintf(what, what_n, "v%d host %016" PRIx64 "%016" PRIx64 " lifted %016" PRIx64 "%016" PRIx64, r, want->vreg[r][1],
                     want->vreg[r][0], got->vreg[r][1], got->vreg[r][0]);
            return 2;
        }
    if (want->fpsr != got->fpsr) {
        snprintf(what, what_n, "FPSR host %#" PRIx64 " lifted %#" PRIx64, want->fpsr, got->fpsr);
        return 2;
    }
    if (want->n != got->n || want->z != got->z || want->c != got->c || want->v != got->v) {
        snprintf(what, what_n, "NZCV host %d%d%d%d lifted %d%d%d%d", want->n, want->z, want->c, want->v, got->n, got->z, got->c, got->v);
        return 1;
    }
    return 0;
}

static void glue_compare(int k, const Ctx *want, const Ctx *got, const GlueCopy *cp) {
    char what[160] = "";
    int d = glue_ctx_diff(want, got, what, sizeof what);
    if (d < 2 && cp->n && memcmp(cp->buf, cp->real, cp->n)) {
        size_t i = 0;
        while (cp->buf[i] == cp->real[i]) i++;
        snprintf(what, sizeof what, "byte %zu: host %02x lifted %02x", i, cp->buf[i], cp->real[i]);
        d = 2;
    }
    glue_count(k, S_CHECKED);
    if (d == 1) {
        glue_count(k, S_FLAGS);
        return;
    }
    if (d) {
        __atomic_fetch_add(&glue_total[k][S_MISMATCH], 1, __ATOMIC_RELAXED);
        int no = 0;
        if (__atomic_compare_exchange_n(&glue_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            hos_log("oot: glue: MISMATCH (the first) in %s: %s", glue_name[k], what);
    }
}

static inline int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }
static inline GlueRegs regs_of(Ctx *c) { GlueRegs r = {c->x, c->vreg, &c->n, &c->fpsr}; return r; }
#define GLUE_TABLE_PTR 0x84ca4680ull   /* (adrp + ldr in f_80825860 and f_80171890: Havok's vector constants; +0x50 (0, 0),
                                          +0x150 (1/2, 1/2) in the image) */

/* The answers: 1 done, 0 declined (the reason counted), -1 check mode cannot compare the call. With cp the kernel writes
   the copy and nothing is marked. */
static uint8_t *glue_out(GlueCopy *cp, uint8_t *real, size_t n) {
    if (!cp) return real;
    cp->real = real, cp->n = n;
    memcpy(cp->buf, real, n);
    return cp->buf;
}

/* f_801c0d7c and its copy f_804f8990: x0 the quaternion out (16 bytes), x1 the matrix (48 bytes) */
static inline __attribute__((always_inline)) int quat_answer(int k, Ctx *c, GlueCopy *cp) {
    if (!RECOMP_FPX_OPEN(c)) return glue_count(k, S_GATE), 0;
    const uint8_t *m = (const uint8_t *)hos_guest_range(c->x[1], 48);
    uint8_t *out = (uint8_t *)hos_guest_range(c->x[0], 16);
    if (!m || !out) return glue_count(k, S_RANGE), 0;
    if (!glue_quat_801c0d7c(m, glue_out(cp, out, 16), regs_of(c))) return glue_count(k, S_VALUES), 0;
    if (!cp) HOS_WRITTEN(out, 16);
    return 1;
}
static int quat1_answer(Ctx *c, GlueCopy *cp) { return quat_answer(K_QUAT, c, cp); }
static int quat2_answer(Ctx *c, GlueCopy *cp) { return quat_answer(K_QUAT2, c, cp); }

/* f_80825860: x0 the transform (0x4c bytes), x1 the box (32), x2 the box out (32) */
static int aabb_answer(Ctx *c, GlueCopy *cp) {
    if (!RECOMP_FPX_OPEN(c)) return glue_count(K_AABB, S_GATE), 0;
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];
    const uint8_t *tp = (const uint8_t *)hos_guest_range(GLUE_TABLE_PTR, 8);
    const uint8_t *xf = (const uint8_t *)hos_guest_range(x0, 0x4c), *box = (const uint8_t *)hos_guest_range(x1, 32);
    uint8_t *out = (uint8_t *)hos_guest_range(x2, 32);
    if (!tp || !xf || !box || !out) return glue_count(K_AABB, S_RANGE), 0;
    uint64_t t;
    memcpy(&t, tp, 8);
    const uint8_t *bias = (const uint8_t *)hos_guest_range(t + 0x50, 8), *half = (const uint8_t *)hos_guest_range(t + 0x150, 8);
    if (!bias || !half) return glue_count(K_AABB, S_RANGE), 0;
    if (cp && overlaps(x1, 32, x2, 32)) return -1;   /* (the empty box's copy reads its input after its first stores) */
    if (!glue_aabb_80825860(xf, box, glue_out(cp, out, 32), half, bias, (int)(c->fpcr >> 24 & 1), regs_of(c))) return glue_count(K_AABB, S_VALUES), 0;
    if (!cp) HOS_WRITTEN(out, 32);
    return 1;
}

/* f_80171890: x0 the point out (16 bytes), x1 the transform (48: translation, rotation, scale), x2 the point (16) */
static int qst_answer(Ctx *c, GlueCopy *cp) {
    if (!RECOMP_FPX_OPEN(c)) return glue_count(K_QST, S_GATE), 0;
    const uint8_t *tp = (const uint8_t *)hos_guest_range(GLUE_TABLE_PTR, 8);
    const uint8_t *xf = (const uint8_t *)hos_guest_range(c->x[1], 48), *p = (const uint8_t *)hos_guest_range(c->x[2], 16);
    uint8_t *out = (uint8_t *)hos_guest_range(c->x[0], 16);
    if (!tp || !xf || !p || !out) return glue_count(K_QST, S_RANGE), 0;
    uint64_t t;
    memcpy(&t, tp, 8);
    const uint8_t *half = (const uint8_t *)hos_guest_range(t + 0x150, 8);
    if (!half) return glue_count(K_QST, S_RANGE), 0;
    if (!glue_qst_80171890(xf, p, glue_out(cp, out, 16), half, regs_of(c))) return glue_count(K_QST, S_VALUES), 0;
    c->x[8] = t;   /* (ldr x8, [x8, #0x680]) */
    if (!cp) HOS_WRITTEN(out, 16);
    return 1;
}

/* ---- the hooks: "if (hos_glue_<addr>(c, f_<addr>)) return;" first in each lifted routine ----------------------------- */
static _Thread_local int glue_inside;   /* (the lifted routine called from check mode: its hook must not answer again) */

static __attribute__((noinline)) int glue_check(int k, int (*answer)(Ctx *, GlueCopy *), Ctx *c, A64Fn lifted) {
    if (glue_inside) return 0;
    glue_count(k, S_CALLS);
    Ctx want = *c;
    GlueCopy cp = {0};
    const int h = answer(&want, &cp);
    glue_inside = 1;
    lifted(c);
    glue_inside = 0;
    if (h == 1) glue_count(k, S_NATIVE), glue_compare(k, &want, c, &cp);
    else glue_count(k, S_UNCHECKED);
    glue_call_done();
    return 1;   /* (the lifted routine ran: its result stays) */
}

/* (inlined into each hook, so the answer is a direct call; the switch is one relaxed load) */
static inline __attribute__((always_inline)) int glue_hook(int k, int (*answer)(Ctx *, GlueCopy *), Ctx *c, A64Fn lifted) {
    int mode = __atomic_load_n(&glue_mode_now, __ATOMIC_RELAXED);
    if (__builtin_expect(mode < 0, 0)) mode = glue_mode();
    if (mode == GLUE_OFF) return 0;
    if (mode == GLUE_CHECK) return glue_check(k, answer, c, lifted);
    const int h = answer(c, NULL);
    glue_local[k][S_CALLS]++, glue_local[k][S_NATIVE] += h == 1;
    glue_call_done();
    return h == 1;
}

int hos_glue_801c0d7c(Ctx *c, A64Fn lifted) { return glue_hook(K_QUAT, quat1_answer, c, lifted); }
int hos_glue_804f8990(Ctx *c, A64Fn lifted) { return glue_hook(K_QUAT2, quat2_answer, c, lifted); }
int hos_glue_80825860(Ctx *c, A64Fn lifted) { return glue_hook(K_AABB, aabb_answer, c, lifted); }
int hos_glue_80171890(Ctx *c, A64Fn lifted) { return glue_hook(K_QST, qst_answer, c, lifted); }
