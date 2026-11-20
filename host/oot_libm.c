/* The game's maths, on the host, for the functions proven bit for bit against the game's own
   (longshot-dev/libm-rewrite.md). Spliced at the SDK export (nx2/entry_hooks.py), the same way memcpy is.
   Off unless the switch is set. 1: the host answer. A value starting with c: run the host answer and the
   lifted function, log the first result difference per function, and keep the lifted result.

   Float state: FPCR.FZ becomes MXCSR flush-to-zero and denormals-are-zero (the compare used both; the fast
   float regions set flush-to-zero only). FPCR rounding is mapped onto MXCSR. A NaN the function made up
   (no NaN input) is rewritten to the Arm default NaN, except atan2f, whose made-up NaN already matches.
   powf, fmodf and atan2f also quiet a NaN input: a signalling second operand wins when the first is not
   signalling; otherwise the first NaN, quieted. powf does that only on its x + y arms. These bits match
   prove_harness.c; the two must stay the same. FPSR and NZCV are left as the caller had them; check mode
   logs when the lifted function changes them, apart from the result.

   The sources are host/libm (Arm optimized-routines 23.01 and musl 1.2.5), compiled with contraction on and
   -march=x86-64-v3. atanf is linked because atan2f calls it. The game's atanf, tanf, round, the hardware
   square roots and the unproven double exports stay lifted. */
#include "hos.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <xmmintrin.h>

float libm_or_sinf(float);
float libm_or_cosf(float);
void libm_or_sincosf(float, float *, float *);
float libm_or_powf(float, float);
float libm_or_expf(float);
float libm_or_exp2f(float);
float libm_or_logf(float);
float libm_or_log2f(float);
float libm_mu_fmodf(float, float);
float libm_mu_log10f(float);
float libm_mu_atan2f(float, float);
float libm_mu_acosf(float);
double libm_mu_acos(double);

enum { LIBM_OFF, LIBM_ON, LIBM_CHECK };
enum {
    LM_POWF, LM_EXPF, LM_EXP2F, LM_SINF, LM_COSF, LM_SINCOSF, LM_LOGF, LM_LOG2F, LM_LOG10F,
    LM_FMODF, LM_ATAN2F, LM_ACOS, LM_ACOSF
};

static int libm_mode_now = -1;
static _Thread_local int libm_inside;
static uint32_t libm_said_diff, libm_said_flag;

static int libm_mode(void) {
    int m = __atomic_load_n(&libm_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_LIBM");
        int unset = -1;
        m = !env_on("HOS_NATIVE_LIBM") ? LIBM_OFF : (v && (v[0] | 0x20) == 'c') ? LIBM_CHECK : LIBM_ON;
        if (__atomic_compare_exchange_n(&libm_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: libm: host maths %s", m == LIBM_CHECK ? "check (lifted result kept)" : "on");
        m = __atomic_load_n(&libm_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

static int libm_nan32(uint32_t u) { return (u & 0x7fffffffu) > 0x7f800000u; }
static int libm_nan64(uint64_t u) { return (u & 0x7fffffffffffffffULL) > 0x7ff0000000000000ULL; }
static int libm_sig32(uint32_t u) { return libm_nan32(u) && (u & 0x00400000u) == 0; }

/* Quiet a NaN input the way the measured pairs do. Same bits as prove_harness.c. */
static uint32_t libm_prop2(uint32_t a, uint32_t b) {
    if (libm_sig32(b) && !libm_sig32(a)) return b | 0x00400000u;
    if (libm_nan32(a)) return a | 0x00400000u;
    return b | 0x00400000u;
}
/* True only for the `return x + y` arms in or/powf.c. A NaN base with a finite exponent is x*x. */
static int libm_pow_add(uint32_t ix, uint32_t iy) {
    if ((2u * iy - 1u) >= (2u * 0x7f800000u - 1u)) {
        if (2u * iy == 0) return libm_sig32(ix);
        if (ix == 0x3f800000u) return libm_sig32(iy);
        if ((2u * ix > 2u * 0x7f800000u) || (2u * iy > 2u * 0x7f800000u)) return 1;
    }
    return 0;
}
static uint32_t libm_fix_pow(uint32_t y, uint32_t a, uint32_t b) {
    if (!libm_nan32(y)) return y;
    if (libm_nan32(a) || libm_nan32(b)) return libm_pow_add(a, b) ? libm_prop2(a, b) : y;
    return 0x7fc00000u;
}
static uint32_t libm_fix_fmod(uint32_t y, uint32_t a, uint32_t b) {
    if (!libm_nan32(y)) return y;
    if (libm_nan32(a) || libm_nan32(b)) return libm_prop2(a, b);
    return 0x7fc00000u;
}
static uint32_t libm_fix_atan(uint32_t y, uint32_t a, uint32_t b) {
    if (libm_nan32(y) && (libm_nan32(a) || libm_nan32(b))) return libm_prop2(a, b);
    return y;
}

/* Arm 00 nearest, 01 +inf, 10 -inf, 11 zero. x86 bits 14:13 are 00 nearest, 01 -inf, 10 +inf, 11 zero. */
static unsigned libm_begin(const Ctx *c) {
    unsigned old = _mm_getcsr();
    uint32_t arm = ((uint32_t)c->fpcr >> 22) & 3u;
    uint32_t x86 = arm == 1u ? 2u : arm == 2u ? 1u : arm;
    uint32_t fz = ((uint32_t)c->fpcr & 0x01000000u) ? 0x8040u : 0u;
    _mm_setcsr((old & ~0xE040u) | 0x1F80u | fz | (x86 << 13));
    return old;
}

static void libm_put_f32(Ctx *c, uint32_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}
static void libm_put_f64(Ctx *c, uint64_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}

static void libm_diff(int id, const char *name, uint64_t native, uint64_t lifted) {
    if (libm_said_diff & (1u << id)) return;
    libm_said_diff |= 1u << id;
    hos_log("oot: libm: %s result differs: native %#" PRIx64 " lifted %#" PRIx64 " (the lifted result is kept)",
            name, native, lifted);
}
static void libm_flag(int id, const char *name, Ctx *c, uint64_t fpsr, uint8_t n, uint8_t z, uint8_t cv, uint8_t vv) {
    if (c->fpsr == fpsr && c->n == n && c->z == z && c->c == cv && c->v == vv) return;
    if (libm_said_flag & (1u << id)) return;
    libm_said_flag |= 1u << id;
    hos_log("oot: libm: %s FPSR or NZCV differ and the result matched: FPSR %#" PRIx64 " then %#" PRIx64
            " NZCV %u%u%u%u then %u%u%u%u",
            name, fpsr, c->fpsr, n, z, cv, vv, c->n, c->z, c->c, c->v);
}

static int libm_check_f32(Ctx *c, A64Fn lifted, int id, const char *name, uint32_t out) {
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    libm_inside = 1;
    lifted(c);
    libm_inside = 0;
    uint32_t got = (uint32_t)c->vreg[0][0];
    if (got != out) libm_diff(id, name, out, got);
    else libm_flag(id, name, c, fpsr, n, z, cv, vv);
    return 1;
}

static uint32_t libm_call1(const Ctx *c, float (*fn)(float), uint32_t x) {
    unsigned old = libm_begin(c);
    float xf, yf;
    memcpy(&xf, &x, 4);
    yf = fn(xf);
    _mm_setcsr(old);
    uint32_t y;
    memcpy(&y, &yf, 4);
    if (libm_nan32(y) && !libm_nan32(x)) y = 0x7fc00000u;
    return y;
}

static uint32_t libm_call2(const Ctx *c, float (*fn)(float, float), uint32_t a, uint32_t b,
                           uint32_t (*fix)(uint32_t, uint32_t, uint32_t)) {
    unsigned old = libm_begin(c);
    float af, bf, yf;
    memcpy(&af, &a, 4);
    memcpy(&bf, &b, 4);
    yf = fn(af, bf);
    _mm_setcsr(old);
    uint32_t y;
    memcpy(&y, &yf, 4);
    return fix(y, a, b);
}

static int libm_unary(Ctx *c, A64Fn lifted, float (*fn)(float), int id, const char *name) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m) return 0;
    uint32_t out = libm_call1(c, fn, (uint32_t)c->vreg[0][0]);
    if (m == LIBM_ON) { libm_put_f32(c, out); return 1; }
    return libm_check_f32(c, lifted, id, name, out);
}

static int libm_binary(Ctx *c, A64Fn lifted, float (*fn)(float, float),
                       uint32_t (*fix)(uint32_t, uint32_t, uint32_t), int id, const char *name) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m) return 0;
    /* s0 is v0's low 32 bits, s1 is v1's. ldp s0, s1 is how the game's pair calls were measured. */
    uint32_t out = libm_call2(c, fn, (uint32_t)c->vreg[0][0], (uint32_t)c->vreg[1][0], fix);
    if (m == LIBM_ON) { libm_put_f32(c, out); return 1; }
    return libm_check_f32(c, lifted, id, name, out);
}

ENTRY_HOOK_SYM_FN(powf) { return libm_binary(c, fn, libm_or_powf, libm_fix_pow, LM_POWF, "powf"); }
ENTRY_HOOK_SYM_FN(expf) { return libm_unary(c, fn, libm_or_expf, LM_EXPF, "expf"); }
ENTRY_HOOK_SYM_FN(exp2f) { return libm_unary(c, fn, libm_or_exp2f, LM_EXP2F, "exp2f"); }
ENTRY_HOOK_SYM_FN(sinf) { return libm_unary(c, fn, libm_or_sinf, LM_SINF, "sinf"); }
ENTRY_HOOK_SYM_FN(cosf) { return libm_unary(c, fn, libm_or_cosf, LM_COSF, "cosf"); }
ENTRY_HOOK_SYM_FN(logf) { return libm_unary(c, fn, libm_or_logf, LM_LOGF, "logf"); }
ENTRY_HOOK_SYM_FN(log2f) { return libm_unary(c, fn, libm_or_log2f, LM_LOG2F, "log2f"); }
ENTRY_HOOK_SYM_FN(log10f) { return libm_unary(c, fn, libm_mu_log10f, LM_LOG10F, "log10f"); }
ENTRY_HOOK_SYM_FN(fmodf) { return libm_binary(c, fn, libm_mu_fmodf, libm_fix_fmod, LM_FMODF, "fmodf"); }
ENTRY_HOOK_SYM_FN(atan2f) { return libm_binary(c, fn, libm_mu_atan2f, libm_fix_atan, LM_ATAN2F, "atan2f"); }
ENTRY_HOOK_SYM_FN(acosf) { return libm_unary(c, fn, libm_mu_acosf, LM_ACOSF, "acosf"); }

ENTRY_HOOK_SYM_FN(acos) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m) return 0;
    uint64_t a = c->vreg[0][0];
    unsigned old = libm_begin(c);
    double ad, yd;
    memcpy(&ad, &a, 8);
    yd = libm_mu_acos(ad);
    _mm_setcsr(old);
    uint64_t y;
    memcpy(&y, &yd, 8);
    if (libm_nan64(y) && !libm_nan64(a)) y = 0x7ff8000000000000ULL;
    if (m == LIBM_ON) { libm_put_f64(c, y); return 1; }
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    libm_inside = 1;
    fn(c);
    libm_inside = 0;
    if (c->vreg[0][0] != y) libm_diff(LM_ACOS, "acos", y, c->vreg[0][0]);
    else libm_flag(LM_ACOS, "acos", c, fpsr, n, z, cv, vv);
    return 1;
}

ENTRY_HOOK_SYM_FN(sincosf) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m) return 0;
    float *sp = hos_guest_range(c->x[0], 4);
    float *cp = hos_guest_range(c->x[1], 4);
    if (!sp || !cp) return 0;
    uint32_t x = (uint32_t)c->vreg[0][0];
    unsigned old = libm_begin(c);
    float xf, s, co;
    memcpy(&xf, &x, 4);
    libm_or_sincosf(xf, &s, &co);
    _mm_setcsr(old);
    uint32_t sb, cb;
    memcpy(&sb, &s, 4);
    memcpy(&cb, &co, 4);
    if (libm_nan32(sb) && !libm_nan32(x)) sb = 0x7fc00000u;
    if (libm_nan32(cb) && !libm_nan32(x)) cb = 0x7fc00000u;
    if (m == LIBM_ON) {
        memcpy(sp, &sb, 4);
        HOS_WRITTEN(sp, 4);
        memcpy(cp, &cb, 4);
        HOS_WRITTEN(cp, 4);
        return 1;
    }
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    libm_inside = 1;
    fn(c);
    libm_inside = 0;
    uint32_t gs, gc;
    memcpy(&gs, sp, 4);
    memcpy(&gc, cp, 4);
    if (gs != sb || gc != cb) libm_diff(LM_SINCOSF, "sincosf", ((uint64_t)cb << 32) | sb, ((uint64_t)gc << 32) | gs);
    else libm_flag(LM_SINCOSF, "sincosf", c, fpsr, n, z, cv, vv);
    return 1;
}
