/* The game's maths, on the host, for the functions proven bit for bit against the game's own
   (longshot-dev/libm-rewrite.md). Spliced at the SDK export (nx2/entry_hooks.py), the same way memcpy is.
   Off unless the switch is set. 1: the host answer. A value starting with c: run the host answer and the
   lifted function, log the first result difference per function, and keep the lifted result.

   Returning 0 runs the game's own routine. The host answers only when every one of these holds:
   - this CPU has FMA, AVX, AVX2, OSXSAVE, and XCR0's XMM and YMM bits (the maths objects are x86-64-v3);
   - FPCR is 0, or only FZ (bit 24);
   - FPSR already has every sticky flag the lifted family can raise (LIBM_FPSR_NEED);
   - no input is a NaN, and the host result is not a NaN;
   - when FZ is set, no input is denormal and the result's magnitude is at least twice the smallest normal
     (a double, for acos). Arm flushes a tiny result before rounding and x86 after, so those stay with the game.
   Anything else, including a check-mode call that would have been declined, returns 0 before the lifted body
   is entered here, so the splice runs that body once.

   When the host does answer, MXCSR is exactly 0x1F80, or 0x1F80|0x8040 when FZ is set (flush-to-zero and
   denormals-are-zero, the environment the compare used), and it is restored before the return. FPSR and NZCV
   are left as the caller had them. With LIBM_FPSR_NEED already set that matches the game: the lifted bodies
   and the soft-float only OR those bits. Check mode still logs the first FPSR or NZCV change per function.

   The sources are host/libm (Arm optimized-routines 23.01 and musl 1.2.5), compiled with contraction on and
   -march=x86-64-v3. atanf is linked because atan2f calls it. The game's atanf, tanf, round, the hardware
   square roots and the unproven double exports stay lifted.

   Every function in this file is baseline x86-64. The v3 maths live in other objects and are called only
   after the CPU check, so a machine without those features takes the return-0 path instead of faulting. */
#include "hos.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <cpuid.h>
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <xmmintrin.h>

#if defined(__clang__) || defined(__GNUC__)
#define LIBM_BASE __attribute__((target("arch=x86-64")))
#else
#define LIBM_BASE
#endif

/* The line has to start with the hook macro: nx2/entry_hooks.py matches that. The attribute stays on the
   definition so the CPU check itself never uses an AVX instruction. */
#undef ENTRY_HOOK_SYM_FN
#define ENTRY_HOOK_SYM_FN(sym) LIBM_BASE int entry_sym_##sym(Ctx *c, A64Fn fn)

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

/* IOC 0x01, DZC 0x02, OFC 0x04, UFC 0x08, IXC 0x10, IDC 0x80. The lifted soft-float ORs 1, 2, 4, 8, 16,
   20 (OFC|IXC) and 128, and the function bodies only OR. Nothing clears FPSR. Requiring the whole set
   already be set means an OR leaves the register unchanged. longshot-dev/libm-rewrite.md has the scan. */
enum { LIBM_FPSR_NEED = 0x9f };

static int libm_mode_now = -1;
static int libm_cpu_now = -1;
static _Thread_local int libm_inside;
static uint32_t libm_said_diff, libm_said_flag;

LIBM_BASE static int libm_mode(void) {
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

/* 1 when the CPU can run the x86-64-v3 maths objects. Cached. 0 means every later call returns 0. */
LIBM_BASE static int libm_cpu(void) {
    int ok = __atomic_load_n(&libm_cpu_now, __ATOMIC_RELAXED);
    if (ok >= 0) return ok;
    unsigned a, b, c, d;
    int pass = 0;
    /* CPUID.1:ECX — FMA bit 12, OSXSAVE bit 27, AVX bit 28. CPUID.7:EBX — AVX2 bit 5. */
    if (__get_cpuid(1, &a, &b, &c, &d) &&
        (c & ((1u << 12) | (1u << 27) | (1u << 28))) == ((1u << 12) | (1u << 27) | (1u << 28)) &&
        __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & (1u << 5))) {
        unsigned lo, hi;
        __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
        /* XCR0 bit 1 is XMM, bit 2 is YMM. Both have to be enabled or an AVX instruction faults. */
        if ((lo & 6u) == 6u) pass = 1;
    }
    int unset = -1;
    __atomic_compare_exchange_n(&libm_cpu_now, &unset, pass, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    return __atomic_load_n(&libm_cpu_now, __ATOMIC_RELAXED);
}

LIBM_BASE static int libm_nan32(uint32_t u) { return (u & 0x7fffffffu) > 0x7f800000u; }
LIBM_BASE static int libm_nan64(uint64_t u) { return (u & 0x7fffffffffffffffULL) > 0x7ff0000000000000ULL; }
/* Exponent field 0 and a nonzero fraction. A zero is not a denormal. */
LIBM_BASE static int libm_denorm32(uint32_t u) {
    u &= 0x7fffffffu;
    return u != 0 && u < 0x00800000u;
}
LIBM_BASE static int libm_denorm64(uint64_t u) {
    u &= 0x7fffffffffffffffULL;
    return u != 0 && u < 0x0010000000000000ULL;
}
/* |x| < 2 * smallest normal. That threshold is included: f32 2^-125 is 0x01000000, f64 2^-1021 is
   0x0020000000000000. A zero result is below it. */
LIBM_BASE static int libm_tiny32(uint32_t u) { return (u & 0x7fffffffu) < 0x01000000u; }
LIBM_BASE static int libm_tiny64(uint64_t u) { return (u & 0x7fffffffffffffffULL) < 0x0020000000000000ULL; }

LIBM_BASE static int libm_fz(const Ctx *c) { return ((uint32_t)c->fpcr & 0x01000000u) != 0; }

/* FPCR 0, or exactly bit 24. Rounding, default-NaN, AH, FIZ, and any other bit decline. */
LIBM_BASE static int libm_fpcr_ok(const Ctx *c) {
    return ((uint32_t)c->fpcr & ~0x01000000u) == 0;
}
LIBM_BASE static int libm_fpsr_ok(const Ctx *c) {
    return ((uint32_t)c->fpsr & LIBM_FPSR_NEED) == LIBM_FPSR_NEED;
}

LIBM_BASE static unsigned libm_begin(const Ctx *c) {
    unsigned old = _mm_getcsr();
    _mm_setcsr(0x1F80u | (libm_fz(c) ? 0x8040u : 0u));
    return old;
}

LIBM_BASE static void libm_put_f32(Ctx *c, uint32_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}
LIBM_BASE static void libm_put_f64(Ctx *c, uint64_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}

LIBM_BASE static void libm_diff(int id, const char *name, uint64_t native, uint64_t lifted) {
    if (libm_said_diff & (1u << id)) return;
    libm_said_diff |= 1u << id;
    hos_log("oot: libm: %s result differs: native %#" PRIx64 " lifted %#" PRIx64 " (the lifted result is kept)",
            name, native, lifted);
}
LIBM_BASE static void libm_flag(int id, const char *name, Ctx *c, uint64_t fpsr, uint8_t n, uint8_t z, uint8_t cv, uint8_t vv) {
    if (c->fpsr == fpsr && c->n == n && c->z == z && c->c == cv && c->v == vv) return;
    if (libm_said_flag & (1u << id)) return;
    libm_said_flag |= 1u << id;
    hos_log("oot: libm: %s FPSR or NZCV differ and the result matched: FPSR %#" PRIx64 " then %#" PRIx64
            " NZCV %u%u%u%u then %u%u%u%u",
            name, fpsr, c->fpsr, n, z, cv, vv, c->n, c->z, c->c, c->v);
}

LIBM_BASE static int libm_check_f32(Ctx *c, A64Fn lifted, int id, const char *name, uint32_t out) {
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

LIBM_BASE static uint32_t libm_call1(const Ctx *c, float (*fn)(float), uint32_t x) {
    unsigned old = libm_begin(c);
    float xf, yf;
    memcpy(&xf, &x, 4);
    yf = fn(xf);
    _mm_setcsr(old);
    uint32_t y;
    memcpy(&y, &yf, 4);
    return y;
}

LIBM_BASE static uint32_t libm_call2(const Ctx *c, float (*fn)(float, float), uint32_t a, uint32_t b) {
    unsigned old = libm_begin(c);
    float af, bf, yf;
    memcpy(&af, &a, 4);
    memcpy(&bf, &b, 4);
    yf = fn(af, bf);
    _mm_setcsr(old);
    uint32_t y;
    memcpy(&y, &yf, 4);
    return y;
}

LIBM_BASE static int libm_unary(Ctx *c, A64Fn lifted, float (*fn)(float), int id, const char *name) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m || !libm_cpu() || !libm_fpcr_ok(c) || !libm_fpsr_ok(c)) return 0;
    uint32_t x = (uint32_t)c->vreg[0][0];
    int fz = libm_fz(c);
    if (libm_nan32(x) || (fz && libm_denorm32(x))) return 0;
    uint32_t y = libm_call1(c, fn, x);
    if (libm_nan32(y) || (fz && libm_tiny32(y))) return 0;
    if (m == LIBM_ON) { libm_put_f32(c, y); return 1; }
    return libm_check_f32(c, lifted, id, name, y);
}

LIBM_BASE static int libm_binary(Ctx *c, A64Fn lifted, float (*fn)(float, float), int id, const char *name) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m || !libm_cpu() || !libm_fpcr_ok(c) || !libm_fpsr_ok(c)) return 0;
    /* s0 is v0's low 32 bits, s1 is v1's. ldp s0, s1 is how the game's pair calls were measured. */
    uint32_t a = (uint32_t)c->vreg[0][0], b = (uint32_t)c->vreg[1][0];
    int fz = libm_fz(c);
    if (libm_nan32(a) || libm_nan32(b) || (fz && (libm_denorm32(a) || libm_denorm32(b)))) return 0;
    uint32_t y = libm_call2(c, fn, a, b);
    if (libm_nan32(y) || (fz && libm_tiny32(y))) return 0;
    if (m == LIBM_ON) { libm_put_f32(c, y); return 1; }
    return libm_check_f32(c, lifted, id, name, y);
}

ENTRY_HOOK_SYM_FN(powf) { return libm_binary(c, fn, libm_or_powf, LM_POWF, "powf"); }
ENTRY_HOOK_SYM_FN(expf) { return libm_unary(c, fn, libm_or_expf, LM_EXPF, "expf"); }
ENTRY_HOOK_SYM_FN(exp2f) { return libm_unary(c, fn, libm_or_exp2f, LM_EXP2F, "exp2f"); }
ENTRY_HOOK_SYM_FN(sinf) { return libm_unary(c, fn, libm_or_sinf, LM_SINF, "sinf"); }
ENTRY_HOOK_SYM_FN(cosf) { return libm_unary(c, fn, libm_or_cosf, LM_COSF, "cosf"); }
ENTRY_HOOK_SYM_FN(logf) { return libm_unary(c, fn, libm_or_logf, LM_LOGF, "logf"); }
ENTRY_HOOK_SYM_FN(log2f) { return libm_unary(c, fn, libm_or_log2f, LM_LOG2F, "log2f"); }
ENTRY_HOOK_SYM_FN(log10f) { return libm_unary(c, fn, libm_mu_log10f, LM_LOG10F, "log10f"); }
ENTRY_HOOK_SYM_FN(fmodf) { return libm_binary(c, fn, libm_mu_fmodf, LM_FMODF, "fmodf"); }
ENTRY_HOOK_SYM_FN(atan2f) { return libm_binary(c, fn, libm_mu_atan2f, LM_ATAN2F, "atan2f"); }
ENTRY_HOOK_SYM_FN(acosf) { return libm_unary(c, fn, libm_mu_acosf, LM_ACOSF, "acosf"); }

ENTRY_HOOK_SYM_FN(acos) {
    if (libm_inside) return 0;
    int m = libm_mode();
    if (!m || !libm_cpu() || !libm_fpcr_ok(c) || !libm_fpsr_ok(c)) return 0;
    uint64_t a = c->vreg[0][0];
    int fz = libm_fz(c);
    if (libm_nan64(a) || (fz && libm_denorm64(a))) return 0;
    unsigned old = libm_begin(c);
    double ad, yd;
    memcpy(&ad, &a, 8);
    yd = libm_mu_acos(ad);
    _mm_setcsr(old);
    uint64_t y;
    memcpy(&y, &yd, 8);
    if (libm_nan64(y) || (fz && libm_tiny64(y))) return 0;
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
    if (!m || !libm_cpu() || !libm_fpcr_ok(c) || !libm_fpsr_ok(c)) return 0;
    float *sp = hos_guest_range(c->x[0], 4);
    float *cp = hos_guest_range(c->x[1], 4);
    if (!sp || !cp) return 0;
    uint32_t x = (uint32_t)c->vreg[0][0];
    int fz = libm_fz(c);
    if (libm_nan32(x) || (fz && libm_denorm32(x))) return 0;
    unsigned old = libm_begin(c);
    float xf, s, co;
    memcpy(&xf, &x, 4);
    libm_or_sincosf(xf, &s, &co);
    _mm_setcsr(old);
    uint32_t sb, cb;
    memcpy(&sb, &s, 4);
    memcpy(&cb, &co, 4);
    if (libm_nan32(sb) || libm_nan32(cb) || (fz && (libm_tiny32(sb) || libm_tiny32(cb)))) return 0;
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
