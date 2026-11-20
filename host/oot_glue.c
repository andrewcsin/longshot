/* (longshot) HOS_NATIVE_GLUE: leaf routines of the game's physics glue (its own side of Havok) on host code, bit for bit.
   Off by default.

   The routines (the kernels are host/glue_kernels.c, which says what each computes and the proof rule), and f_8003d320's
   two powf calls, which give the same answer again (the memo at the end of this file):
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
enum { K_QUAT, K_QUAT2, K_AABB, K_QST, K_POWF0, K_POWF1, K_COUNT };
static const char *const glue_name[K_COUNT] = {"quat f_801c0d7c", "quat2 f_804f8990", "aabb f_80825860", "qst f_80171890",
                                               "powf at 0x8003d8cc", "powf at 0x8003d8e0"};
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

/* ---- f_8003d320's two powf calls: the same answer again ------------------------------------------------------------------
   f_8003d320 is the game's per-particle damping after its cloth wind callback: for each particle it calls powf twice, as
   powf(1 - k, 60 dt) at 0x8003d8cc and powf(1 + c s12, 60 dt) at 0x8003d8e0, where k, dt and c are the same for every
   particle of the call and s12 is 0 unless the cloth's mode bits are 0x60 (then the second argument varies). Those calls
   were 0.82 % of all game code in the Market profile. nx2/oot_patches.py (patch_glue_powf) makes each call
   `hos_glue_powf_memo(c, f_85751000, site)`.

   What a call of the lifted powf does to the context depends only on s0, s1 and FPCR (its arguments and the float mode;
   it saves and restores the callee-saved registers it uses). So a call with the same three as the thread's last call at
   that site leaves the same bytes in every register it writes, and leaves the others alone: the memo replays exactly
   that. Which bytes it writes is measured, not assumed, on the call that fills the memo: the lifted powf is run on the
   real context and on two copies whose every register but s0, s1 and SP holds a pattern and its complement (FPSR = IXC
   only, FPCR as called). A byte is written when either copy's byte changed; it must then be the same in both copies
   and in the real call, and every byte neither copy changed must be unchanged in the real call too; SP, FPCR, PC and
   the rest of the context must not move; and no FPSR flag but IXC may be raised. Otherwise that key is not memoised
   and every such call runs as lifted. A replay needs FPSR.IXC set (so the IXC powf raises changes nothing). The
   raised-flags rule also keeps out every call on powf's error paths (overflow, underflow, invalid: the ones that would
   set errno), so the memo never skips a memory write but powf's own stack frame below SP, which is dead once it has
   returned (as the particle kernels leave theirs, vfx-rewrite.md). */
#define GLUE_POWF_SITES 2
#define GLUE_REG_WORDS 96   /* x0..x30 (31), v0..v31 (64), NZCV (1) */
typedef struct GluePowfMemo {
    int state;   /* 0 empty, 1 cached, 2 this key does not qualify */
    uint32_t a, b;
    uint64_t fpcr;
    int n;                                        /* words written */
    uint16_t at[GLUE_REG_WORDS];
    uint64_t mask[GLUE_REG_WORDS], val[GLUE_REG_WORDS];
} GluePowfMemo;
static _Thread_local GluePowfMemo glue_powf[GLUE_POWF_SITES];

static inline uint64_t *glue_word(Ctx *c, int i, uint64_t *tmp) {
    if (i < 31) return &c->x[i];
    if (i < 95) return &c->vreg[(i - 31) >> 1][(i - 31) & 1];
    *tmp = (uint64_t)c->n | (uint64_t)c->z << 8 | (uint64_t)c->c << 16 | (uint64_t)c->v << 24;
    return tmp;
}
static inline void glue_set_nzcv(Ctx *c, uint64_t w) {
    c->n = (uint8_t)w, c->z = (uint8_t)(w >> 8), c->c = (uint8_t)(w >> 16), c->v = (uint8_t)(w >> 24);
}
static inline uint64_t glue_bytes_differ(uint64_t a, uint64_t b) {   /* 0xff in each byte where a and b differ */
    uint64_t d = a ^ b, m = 0;
    for (int k = 0; k < 8; k++)
        if ((d >> (8 * k)) & 0xff) m |= 0xffull << (8 * k);
    return m;
}
static void glue_poison(Ctx *c, uint64_t p) {   /* every register but s0, s1 (the arguments) and SP */
    for (int r = 0; r < 31; r++) c->x[r] = p ^ (0x0101010101010101ull * (uint64_t)r);
    for (int r = 0; r < 32; r++) {
        const uint64_t lo = p ^ (0x0202020202020202ull * (uint64_t)r), hi = ~lo;
        c->vreg[r][0] = r < 2 ? (c->vreg[r][0] & 0xffffffffull) | (lo & ~0xffffffffull) : lo;
        c->vreg[r][1] = hi;
    }
    const uint8_t f = (uint8_t)(p & 1);
    c->n = c->z = c->c = c->v = f;
    c->fpsr = 0x10;
}

/* the memo's fill: the real call on c, the two pattern copies, the rules above. 1: memoised */
static int glue_powf_fill(GluePowfMemo *m, Ctx *c, A64Fn powf) {
    Ctx pre = *c, a = *c, b = *c;
    glue_poison(&a, 0x5a3cc3a5f00f6996ull), glue_poison(&b, ~0x5a3cc3a5f00f6996ull);
    Ctx pa = a, pb = b;
    powf(c);
    powf(&a);
    powf(&b);
    m->n = 0;
    int ok = c->x[31] == pre.x[31] && a.x[31] == pa.x[31] && b.x[31] == pb.x[31] && c->fpcr == pre.fpcr && a.fpcr == pa.fpcr &&
             b.fpcr == pb.fpcr && c->pc == pre.pc && a.pc == pa.pc && b.pc == pb.pc && c->halted == pre.halted &&
             a.fpsr == 0x10 && b.fpsr == 0x10 && (pre.fpsr & 0x10) && c->fpsr == pre.fpsr;
    for (int i = 0; ok && i < GLUE_REG_WORDS; i++) {
        uint64_t t[5];
        const uint64_t ra = *glue_word(&pa, i, &t[0]), oa = *glue_word(&a, i, &t[1]), rb = *glue_word(&pb, i, &t[2]),
                       ob = *glue_word(&b, i, &t[3]), rr = *glue_word(&pre, i, &t[4]);
        uint64_t t5;
        const uint64_t orr = *glue_word(c, i, &t5);
        const uint64_t w = glue_bytes_differ(ra, oa) | glue_bytes_differ(rb, ob);
        if (((oa ^ ob) & w) || ((orr ^ oa) & w) || ((orr ^ rr) & ~w)) ok = 0;
        else if (w) m->at[m->n] = (uint16_t)i, m->mask[m->n] = w, m->val[m->n] = oa & w, m->n++;
    }
    m->state = ok ? 1 : 2;
    return ok;
}

static inline void glue_powf_replay(const GluePowfMemo *m, Ctx *c) {
    for (int j = 0; j < m->n; j++) {
        const int i = m->at[j];
        if (i < 95) {
            uint64_t *w = i < 31 ? &c->x[i] : &c->vreg[(i - 31) >> 1][(i - 31) & 1];
            *w = (*w & ~m->mask[j]) | m->val[j];
        } else {
            uint64_t t;
            const uint64_t w = *glue_word(c, i, &t);
            glue_set_nzcv(c, (w & ~m->mask[j]) | m->val[j]);
        }
    }
}

/* "c->x[30] = 0x8003d8d0ULL; hos_glue_powf_memo(c, f_85751000, 0);" in place of the call (and site 1 at 0x8003d8e4) */
void hos_glue_powf_memo(Ctx *c, A64Fn powf, int site) {
    const int k = site ? K_POWF1 : K_POWF0;
    int mode = __atomic_load_n(&glue_mode_now, __ATOMIC_RELAXED);
    if (__builtin_expect(mode < 0, 0)) mode = glue_mode();
    /* (y = 1, the exact 60 FPS step: the game's powf returns x at its entry, cheaper than a replay; not counted) */
    if (mode == GLUE_OFF || glue_inside || (unsigned)site >= GLUE_POWF_SITES || (uint32_t)c->vreg[1][0] == 0x3f800000u) {
        powf(c);
        return;
    }
    GluePowfMemo *m = &glue_powf[site];
    const uint32_t a = (uint32_t)c->vreg[0][0], b = (uint32_t)c->vreg[1][0];
    glue_count(k, S_CALLS);
    const int same = m->state && m->a == a && m->b == b && m->fpcr == c->fpcr;
    if (!(c->fpsr & 0x10)) {   /* (a replay needs IXC set) */
        glue_count(k, S_GATE);
        powf(c);
    } else if (!same) {   /* (a new key: fill) */
        m->a = a, m->b = b, m->fpcr = c->fpcr;
        glue_inside = 1;
        if (!glue_powf_fill(m, c, powf)) glue_count(k, S_VALUES);
        glue_inside = 0;
    } else if (m->state != 1) {
        glue_count(k, S_VALUES);
        powf(c);
    } else if (mode == GLUE_CHECK) {
        Ctx want = *c;
        glue_powf_replay(m, &want);
        glue_inside = 1;
        powf(c);
        glue_inside = 0;
        glue_count(k, S_NATIVE), glue_count(k, S_CHECKED);
        char what[160] = "";
        if (glue_ctx_diff(&want, c, what, sizeof what)) {   /* (NZCV too: the replay writes the lift's own) */
            __atomic_fetch_add(&glue_total[k][S_MISMATCH], 1, __ATOMIC_RELAXED);
            int no = 0;
            if (__atomic_compare_exchange_n(&glue_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                hos_log("oot: glue: MISMATCH (the first) in %s: %s", glue_name[k], what);
        }
    } else {
        glue_powf_replay(m, c);
        glue_count(k, S_NATIVE);
    }
    glue_call_done();
}
