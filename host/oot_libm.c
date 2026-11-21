/* The game's maths, on the host, for the functions proven bit for bit against the game's own
   (longshot-dev/libm-rewrite.md). Spliced at the SDK export (nx2/entry_hooks.py), the same way memcpy is.
   On by default (HOS_NATIVE_LIBM unset or 1): the host answer; =0 runs the game's own, as on main. A value
   starting with c: run the host answer and the lifted function, log the first result difference per function,
   and keep the lifted result.
   HOS_NATIVE_LIBM_LOG=1: one line per function every 10 s and at exit (calls, answered, declined by reason,
   compared and mismatches in check mode).

   Returning 0 runs the game's own routine. The host answers only when every one of these holds:
   - this CPU has every x86-64-v3 feature (AVX, AVX2, FMA, BMI1/2, LZCNT, MOVBE, F16C and v2's) and XCR0's XMM
     and YMM bits (the maths objects are x86-64-v3);
   - FPCR is 0, or only FZ (bit 24);
   - FPSR has IXC (0x10) set: the lift's own fast-path condition (RECOMP_FPX_OPEN);
   - no input is a NaN, and the host result is not a NaN;
   - when FZ is set, no input is denormal and the result's magnitude is at least twice the smallest normal
     (a double, for acos). Arm flushes a tiny result before rounding and x86 after, so those stay with the game;
   - when FPSR lacks any of IOC, DZC, OFC, UFC or IDC (anything short of 0x9F), the result is one the game's
     routine reaches raising IXC at most (libm_ixc1, libm_ixc2, libm_ixc64): no infinity from finite inputs
     (overflow, a pole) and no result below twice the smallest normal (underflow), but for sinf's +-0 from +-0
     (the sine of sincosf too). A caller with all of 0x9F set gets round 2's rules alone: an OR of a subset changes nothing then;
   - the input is not one the game's routine returns at once for, faster than the hook would answer
     (libm_trivial1, libm_trivial2: powf with |y| 1, the logs of 1, acosf and acos of +-1, atan2f with y 0).
   fmodf is compiled and proven but not hooked: it cannot beat the lifted routine by more than the hook costs.
   With HOS_NATIVE_LIBM=0 and HOS_NATIVE_LIBM_LOG unset each hook returns at its first line (LIBM_FRONT: a load and a branch).
   Anything else, including a check-mode call that would have been declined, returns 0 before the lifted body
   is entered here, so the splice runs that body once.

   When the host does answer, MXCSR is exactly 0x1F80, or 0x1F80|0x8040 when FZ is set (flush-to-zero and
   denormals-are-zero, the environment the compare used). MXCSR is written only when its mode bits differ from
   that, and then put back before the return. Its status flags are not put back: no result depends on them, and
   the game's code clears them before it reads them (nx2/fastfp.py, a64_ff_begin). FPSR and NZCV are left as the
   caller had them, which is what the game's routine leaves under the rules above (proven offline on every float
   for the one-argument functions, on a sample of 600,000,000 inputs a mode for powf, atan2f and acos:
   longshot-dev/libm-rewrite-tools/gate_ixc.py). Check mode still logs the first FPSR or NZCV change per function.

   The sources are host/libm (Arm optimized-routines 23.01 and musl 1.2.5), compiled with contraction on and
   -march=x86-64-v3. atanf is linked because atan2f calls it. The game's atanf, tanf, round, the hardware
   square roots and the unproven double exports stay lifted.

   Every function in this file is baseline x86-64. The v3 maths live in other objects and are called only
   after the CPU check, so a machine without those features takes the return-0 path instead of faulting. */
#include "hos.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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
    LM_FMODF, LM_ATAN2F, LM_ACOS, LM_ACOSF, LM_N
};
static const char *const libm_names[LM_N] = {
    "powf", "expf", "exp2f", "sinf", "cosf", "sincosf", "logf", "log2f", "log10f", "fmodf", "atan2f", "acos", "acosf"
};
/* Why a call was declined, for the counters. */
enum {
    LD_OFF, LD_CPU, LD_FPCR, LD_FPSR, LD_GUEST, LD_NAN_IN, LD_DENORM_IN, LD_TRIVIAL, LD_NAN_OUT, LD_TINY_OUT,
    LD_FLAG_OUT, LD_N
};
static const char *const libm_why[LD_N] = {
    "off", "cpu", "fpcr", "fpsr", "guest", "nan-in", "denormal-in", "trivial", "nan-out", "tiny-out", "flag-out"
};

/* IOC 0x01, DZC 0x02, OFC 0x04, UFC 0x08, IXC 0x10, IDC 0x80. The lifted soft-float ORs 1, 2, 4, 8, 16,
   20 (OFC|IXC) and 128, and the function bodies only OR. Nothing clears FPSR. With the whole set already set
   an OR leaves the register unchanged (round 2's gate). With IXC set the rules below keep to the calls that
   raise nothing else. longshot-dev/libm-rewrite.md has the scan and the sweeps. */
enum { LIBM_FPSR_ALL = 0x9f, LIBM_FPSR_IXC = 0x10 };

static int libm_mode_now = -1;
static int libm_cpu_now = -1;
static int libm_log_on;
/* 0 once the switches are read and both are off: every hook returns at its first line (LIBM_FRONT), a load and a
   branch, before the body (noinline, with its own prologue) is called. 1 until then, or when either is on. */
static int libm_go = 1;
/* 1 once the switches are read and the counters are off: LIBM_SKIP may decline at the front. */
static int libm_quiet;
#define LIBM_FRONT do { if (!__atomic_load_n(&libm_go, __ATOMIC_RELAXED)) return 0; } while (0)
#define LIBM_BODY LIBM_BASE __attribute__((noinline)) static
/* A trivial input (libm_trivial1/2, acos of +-1) is declined at the hook's first lines too, unless the counters are
   on (then the body counts it): the game's routine returns at once for those, so the hook should cost it little. */
#define LIBM_SKIP(cond) do { if ((cond) && __atomic_load_n(&libm_quiet, __ATOMIC_RELAXED)) return 0; } while (0)
static _Thread_local int libm_inside;
static _Thread_local unsigned libm_tick;
static uint32_t libm_said_diff, libm_said_flag;

/* The counters: written only when HOS_NATIVE_LIBM_LOG is set. With it unset a count costs a load of
   libm_log_on and a branch that is not taken. */
typedef struct {
    int64_t calls, answered, answered_ixc, compared, mismatches, flag_differs, declined[LD_N];
} LibmCount;
static LibmCount libm_count[LM_N];
#define LIBM_ADD(p) do { if (__builtin_expect(__atomic_load_n(&libm_log_on, __ATOMIC_RELAXED), 0)) __atomic_fetch_add((p), 1, __ATOMIC_RELAXED); } while (0)

LIBM_BASE static void libm_report(int force) {
    static int64_t last;
    const int64_t now = hos_now_ns();
    int64_t was = __atomic_load_n(&last, __ATOMIC_RELAXED);
    if (!force && (now - was < 10000000000LL ||
                   !__atomic_compare_exchange_n(&last, &was, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)))
        return;
    for (int i = 0; i < LM_N; i++) {
        const LibmCount *k = &libm_count[i];
        const int64_t calls = __atomic_load_n(&k->calls, __ATOMIC_RELAXED);
        if (!calls) continue;
        char line[512];
        int n = snprintf(line, sizeof line, "oot: libm: %s: calls %lld answered %lld (with IXC only %lld) declined",
                         libm_names[i], (long long)calls, (long long)__atomic_load_n(&k->answered, __ATOMIC_RELAXED),
                         (long long)__atomic_load_n(&k->answered_ixc, __ATOMIC_RELAXED));
        for (int w = 0; w < LD_N && n < (int)sizeof line; w++) {
            const int64_t d = __atomic_load_n(&k->declined[w], __ATOMIC_RELAXED);
            n += snprintf(line + n, sizeof line - n, " %s %lld", libm_why[w], (long long)d);
        }
        if (n < (int)sizeof line && __atomic_load_n(&libm_mode_now, __ATOMIC_RELAXED) == LIBM_CHECK)
            snprintf(line + n, sizeof line - n, "; compared %lld mismatches %lld fpsr-differs %lld",
                     (long long)__atomic_load_n(&k->compared, __ATOMIC_RELAXED),
                     (long long)__atomic_load_n(&k->mismatches, __ATOMIC_RELAXED),
                     (long long)__atomic_load_n(&k->flag_differs, __ATOMIC_RELAXED));
        hos_log("%s", line);
    }
}
LIBM_BASE static void libm_report_at_exit(void) { libm_report(1); }

LIBM_BASE static int libm_mode(void) {
    int m = __atomic_load_n(&libm_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_LIBM");
        int unset = -1;
        m = !env_on_or("HOS_NATIVE_LIBM", 1) ? LIBM_OFF : (v && (v[0] | 0x20) == 'c') ? LIBM_CHECK : LIBM_ON;
        const int log = env_on("HOS_NATIVE_LIBM_LOG");
        if (log) __atomic_store_n(&libm_log_on, 1, __ATOMIC_RELAXED);
        if (__atomic_compare_exchange_n(&libm_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            if (m) hos_log("oot: libm: host maths %s", m == LIBM_CHECK ? "check (lifted result kept)" :
                           "on (on by default; HOS_NATIVE_LIBM=0 runs the game's own)");
            if (log) atexit(libm_report_at_exit);
            if (!m && !log) __atomic_store_n(&libm_go, 0, __ATOMIC_RELAXED);
            if (!log) __atomic_store_n(&libm_quiet, 1, __ATOMIC_RELAXED);
        }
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
    /* Every feature -march=x86-64-v3 lets the compiler use in those objects, not only AVX2 and FMA: a VM can show
       those and hide BMI2, MOVBE or F16C, and a v3 object would then fault (the game itself is built for v2 there,
       nx2/host_cpu.py). CPUID.1:ECX SSSE3 bit 9, FMA 12, CX16 13, SSE4.1 19, SSE4.2 20, MOVBE 22, POPCNT 23,
       OSXSAVE 27, AVX 28, F16C 29; CPUID.7:EBX BMI1 bit 3, AVX2 5, BMI2 8; CPUID.80000001h:ECX LAHF/SAHF bit 0,
       LZCNT 5. */
    const unsigned need1 = (1u << 9) | (1u << 12) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 22) | (1u << 23) |
                           (1u << 27) | (1u << 28) | (1u << 29);
    const unsigned need7 = (1u << 3) | (1u << 5) | (1u << 8);
    const unsigned needx = (1u << 0) | (1u << 5);
    unsigned c1 = 0, b7 = 0, cx = 0;
    if (__get_cpuid(1, &a, &b, &c, &d)) c1 = c;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) b7 = b;
    if (__get_cpuid(0x80000001u, &a, &b, &c, &d)) cx = c;
    if ((c1 & need1) == need1 && (b7 & need7) == need7 && (cx & needx) == needx) {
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
LIBM_BASE static int libm_inf32(uint32_t u) { return (u & 0x7fffffffu) == 0x7f800000u; }
LIBM_BASE static int libm_inf64(uint64_t u) { return (u & 0x7fffffffffffffffULL) == 0x7ff0000000000000ULL; }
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
/* 0: decline (no IXC). 2: every sticky flag the family raises is already set, round 2's rules alone.
   1: IXC set but not the whole set: the IXC rules as well. */
LIBM_BASE static int libm_gate(const Ctx *c) {
    const uint32_t f = (uint32_t)c->fpsr;
    if ((f & LIBM_FPSR_ALL) == LIBM_FPSR_ALL) return 2;
    return (f & LIBM_FPSR_IXC) ? 1 : 0;
}

/* The IXC rules: 1 when the game's routine raises nothing beyond IXC for this input and result (the
   gate_ixc.py sweeps, longshot-dev/libm-rewrite.md). */
/* Declined: an infinity from finite inputs (overflow, or a pole such as logf(0): OFC or DZC), and a result
   below 2^-125, zero included (underflow: UFC; Arm detects tininess before rounding, so the bottom normal
   binade goes too). Kept: an infinity from an infinite input, and sinf's +-0 from +-0 (exact, no flag). */
LIBM_BASE static int libm_ixc1(int id, uint32_t x, uint32_t y) {
    if (libm_inf32(y)) return libm_inf32(x);
    if (libm_tiny32(y)) return id == LM_SINF && (y & 0x7fffffffu) == 0 && (x & 0x7fffffffu) == 0;
    return 1;
}
LIBM_BASE static int libm_ixc2(int id, uint32_t a, uint32_t b, uint32_t y) {
    (void)id;
    if (libm_inf32(y)) return libm_inf32(a) || libm_inf32(b);
    return !libm_tiny32(y);
}
LIBM_BASE static int libm_ixc64(uint64_t x, uint64_t y) {
    if (libm_inf64(y)) return libm_inf64(x);
    return !libm_tiny64(y);
}

/* MXCSR as the compare ran it. Returns the value to put back with bit 16 set (a reserved MXCSR bit, always 0),
   or 0 when the mode bits already matched and nothing was written. */
LIBM_BASE static unsigned libm_begin(const Ctx *c) {
    const unsigned old = _mm_getcsr(), need = 0x1F80u | (libm_fz(c) ? 0x8040u : 0u);
    if ((old & ~0x3Fu) == need) return 0;
    _mm_setcsr(need);
    return old | 0x10000u;
}
LIBM_BASE static void libm_end(unsigned saved) {
    if (saved) _mm_setcsr(saved & 0xFFFFu);
}

LIBM_BASE static void libm_put_f32(Ctx *c, uint32_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}
LIBM_BASE static void libm_put_f64(Ctx *c, uint64_t y) {
    c->vreg[0][0] = y;
    c->vreg[0][1] = 0;
}

/* The call is counted, and the counters are logged at most every 10 s (looked at every 1024 calls a thread). */
LIBM_BASE static void libm_enter(int id) {
    if (__builtin_expect(__atomic_load_n(&libm_log_on, __ATOMIC_RELAXED), 0)) {
        __atomic_fetch_add(&libm_count[id].calls, 1, __ATOMIC_RELAXED);
        if (!(++libm_tick & 1023u)) libm_report(0);
    }
}
LIBM_BASE static int libm_no(int id, int why) {
    LIBM_ADD(&libm_count[id].declined[why]);
    return 0;
}
LIBM_BASE static void libm_yes(int id, int gate) {
    if (__builtin_expect(__atomic_load_n(&libm_log_on, __ATOMIC_RELAXED), 0)) {
        __atomic_fetch_add(&libm_count[id].answered, 1, __ATOMIC_RELAXED);
        if (gate == 1) __atomic_fetch_add(&libm_count[id].answered_ixc, 1, __ATOMIC_RELAXED);
    }
}
/* The checks every hook makes first. 0: declined (counted), else the gate (1 or 2). The switch is looked at
   first, so with it off a call costs that load and branch (and the counters' load). The re-entry guard is
   a thread-local, read only in check mode, the one mode that runs the lifted body from here. */
LIBM_BASE static int libm_open(const Ctx *c, int id, int *m) {
    *m = libm_mode();
    if (*m == LIBM_CHECK && libm_inside) return 0;
    libm_enter(id);
    if (!*m) return libm_no(id, LD_OFF);
    if (!libm_cpu()) return libm_no(id, LD_CPU);
    if (!libm_fpcr_ok(c)) return libm_no(id, LD_FPCR);
    const int g = libm_gate(c);
    if (!g) return libm_no(id, LD_FPSR);
    return g;
}

LIBM_BASE static void libm_diff(int id, const char *name, uint64_t native, uint64_t lifted) {
    LIBM_ADD(&libm_count[id].mismatches);
    /* (an atomic OR: two threads' first mismatches, of one function or two, each claim their bit once) */
    if (__atomic_fetch_or(&libm_said_diff, 1u << id, __ATOMIC_RELAXED) & (1u << id)) return;
    hos_log("oot: libm: %s result differs: native %#" PRIx64 " lifted %#" PRIx64 " (the lifted result is kept)",
            name, native, lifted);
}
LIBM_BASE static void libm_flag(int id, const char *name, Ctx *c, uint64_t fpsr, uint8_t n, uint8_t z, uint8_t cv, uint8_t vv) {
    if (c->fpsr == fpsr && c->n == n && c->z == z && c->c == cv && c->v == vv) return;
    LIBM_ADD(&libm_count[id].flag_differs);
    if (__atomic_fetch_or(&libm_said_flag, 1u << id, __ATOMIC_RELAXED) & (1u << id)) return;
    hos_log("oot: libm: %s FPSR or NZCV differ and the result matched: FPSR %#" PRIx64 " then %#" PRIx64
            " NZCV %u%u%u%u then %u%u%u%u",
            name, fpsr, c->fpsr, n, z, cv, vv, c->n, c->z, c->c, c->v);
}

LIBM_BASE static int libm_check_f32(Ctx *c, A64Fn lifted, int id, const char *name, uint32_t out) {
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    LIBM_ADD(&libm_count[id].compared);
    libm_inside = 1;
    lifted(c);
    libm_inside = 0;
    uint32_t got = (uint32_t)c->vreg[0][0];
    if (got != out) libm_diff(id, name, out, got);
    else libm_flag(id, name, c, fpsr, n, z, cv, vv);
    return 1;
}

LIBM_BASE static uint32_t libm_call1(const Ctx *c, float (*fn)(float), uint32_t x) {
    const unsigned saved = libm_begin(c);
    float xf, yf;
    memcpy(&xf, &x, 4);
    yf = fn(xf);
    libm_end(saved);
    uint32_t y;
    memcpy(&y, &yf, 4);
    return y;
}

LIBM_BASE static uint32_t libm_call2(const Ctx *c, float (*fn)(float, float), uint32_t a, uint32_t b) {
    const unsigned saved = libm_begin(c);
    float af, bf, yf;
    memcpy(&af, &a, 4);
    memcpy(&bf, &b, 4);
    yf = fn(af, bf);
    libm_end(saved);
    uint32_t y;
    memcpy(&y, &yf, 4);
    return y;
}

/* The inputs the game's routine returns at once for, faster than the hook answers (bench_libm.py): declined
   before anything is computed. */
LIBM_BASE static int libm_trivial1(int id, uint32_t x) {
    switch (id) {
    case LM_LOGF: case LM_LOG2F: case LM_LOG10F: return x == 0x3f800000u;   /* the log of 1 */
    case LM_ACOSF: return (x & 0x7fffffffu) == 0x3f800000u;                 /* acos of 1 and -1 */
    default: return 0;
    }
}
LIBM_BASE static int libm_trivial2(int id, uint32_t a, uint32_t b) {
    switch (id) {
    case LM_POWF: return (b & 0x7fffffffu) == 0x3f800000u;   /* powf(x, 1) is x, powf(x, -1) 1/x */
    case LM_ATAN2F: return (a & 0x7fffffffu) == 0;           /* atan2f(0, x) is 0 or pi */
    default: return 0;
    }
}

LIBM_BODY int libm_unary(Ctx *c, A64Fn lifted, float (*fn)(float), int id) {
    int m;
    const int g = libm_open(c, id, &m);
    if (!g) return 0;
    uint32_t x = (uint32_t)c->vreg[0][0];
    int fz = libm_fz(c);
    if (libm_trivial1(id, x)) return libm_no(id, LD_TRIVIAL);
    if (libm_nan32(x)) return libm_no(id, LD_NAN_IN);
    if (fz && libm_denorm32(x)) return libm_no(id, LD_DENORM_IN);
    uint32_t y = libm_call1(c, fn, x);
    if (libm_nan32(y)) return libm_no(id, LD_NAN_OUT);
    if (fz && libm_tiny32(y)) return libm_no(id, LD_TINY_OUT);
    if (g == 1 && !libm_ixc1(id, x, y)) return libm_no(id, LD_FLAG_OUT);
    libm_yes(id, g);
    if (m == LIBM_ON) { libm_put_f32(c, y); return 1; }
    return libm_check_f32(c, lifted, id, libm_names[id], y);
}

LIBM_BODY int libm_binary(Ctx *c, A64Fn lifted, float (*fn)(float, float), int id) {
    int m;
    const int g = libm_open(c, id, &m);
    if (!g) return 0;
    /* s0 is v0's low 32 bits, s1 is v1's. ldp s0, s1 is how the game's pair calls were measured. */
    uint32_t a = (uint32_t)c->vreg[0][0], b = (uint32_t)c->vreg[1][0];
    int fz = libm_fz(c);
    if (libm_nan32(a) || libm_nan32(b)) return libm_no(id, LD_NAN_IN);
    if (libm_trivial2(id, a, b)) return libm_no(id, LD_TRIVIAL);
    if (fz && (libm_denorm32(a) || libm_denorm32(b))) return libm_no(id, LD_DENORM_IN);
    uint32_t y = libm_call2(c, fn, a, b);
    if (libm_nan32(y)) return libm_no(id, LD_NAN_OUT);
    if (fz && libm_tiny32(y)) return libm_no(id, LD_TINY_OUT);
    if (g == 1 && !libm_ixc2(id, a, b, y)) return libm_no(id, LD_FLAG_OUT);
    libm_yes(id, g);
    if (m == LIBM_ON) { libm_put_f32(c, y); return 1; }
    return libm_check_f32(c, lifted, id, libm_names[id], y);
}

/* fmodf is not hooked: its host copy (musl's bit loop, ~12 ns) cannot beat the lifted routine in main's form
   (~15 ns) by more than the hook's own cost (bench_libm.py, longshot-dev/libm-rewrite.md). Its proof stands. */
ENTRY_HOOK_SYM_FN(powf) { LIBM_FRONT; LIBM_SKIP(((uint32_t)c->vreg[1][0] & 0x7fffffffu) == 0x3f800000u); return libm_binary(c, fn, libm_or_powf, LM_POWF); }
ENTRY_HOOK_SYM_FN(expf) { LIBM_FRONT; return libm_unary(c, fn, libm_or_expf, LM_EXPF); }
ENTRY_HOOK_SYM_FN(exp2f) { LIBM_FRONT; return libm_unary(c, fn, libm_or_exp2f, LM_EXP2F); }
ENTRY_HOOK_SYM_FN(sinf) { LIBM_FRONT; return libm_unary(c, fn, libm_or_sinf, LM_SINF); }
ENTRY_HOOK_SYM_FN(cosf) { LIBM_FRONT; return libm_unary(c, fn, libm_or_cosf, LM_COSF); }
ENTRY_HOOK_SYM_FN(logf) { LIBM_FRONT; LIBM_SKIP((uint32_t)c->vreg[0][0] == 0x3f800000u); return libm_unary(c, fn, libm_or_logf, LM_LOGF); }
ENTRY_HOOK_SYM_FN(log2f) { LIBM_FRONT; LIBM_SKIP((uint32_t)c->vreg[0][0] == 0x3f800000u); return libm_unary(c, fn, libm_or_log2f, LM_LOG2F); }
ENTRY_HOOK_SYM_FN(log10f) { LIBM_FRONT; LIBM_SKIP((uint32_t)c->vreg[0][0] == 0x3f800000u); return libm_unary(c, fn, libm_mu_log10f, LM_LOG10F); }
ENTRY_HOOK_SYM_FN(atan2f) { LIBM_FRONT; LIBM_SKIP(((uint32_t)c->vreg[0][0] & 0x7fffffffu) == 0); return libm_binary(c, fn, libm_mu_atan2f, LM_ATAN2F); }
ENTRY_HOOK_SYM_FN(acosf) { LIBM_FRONT; LIBM_SKIP(((uint32_t)c->vreg[0][0] & 0x7fffffffu) == 0x3f800000u); return libm_unary(c, fn, libm_mu_acosf, LM_ACOSF); }

LIBM_BODY int libm_acos(Ctx *c, A64Fn fn) {
    int m;
    const int g = libm_open(c, LM_ACOS, &m);
    if (!g) return 0;
    uint64_t a = c->vreg[0][0];
    int fz = libm_fz(c);
    /* acos of 1 and -1: the game's routine returns at once */
    if ((a & 0x7fffffffffffffffULL) == 0x3ff0000000000000ULL) return libm_no(LM_ACOS, LD_TRIVIAL);
    if (libm_nan64(a)) return libm_no(LM_ACOS, LD_NAN_IN);
    if (fz && libm_denorm64(a)) return libm_no(LM_ACOS, LD_DENORM_IN);
    const unsigned saved = libm_begin(c);
    double ad, yd;
    memcpy(&ad, &a, 8);
    yd = libm_mu_acos(ad);
    libm_end(saved);
    uint64_t y;
    memcpy(&y, &yd, 8);
    if (libm_nan64(y)) return libm_no(LM_ACOS, LD_NAN_OUT);
    if (fz && libm_tiny64(y)) return libm_no(LM_ACOS, LD_TINY_OUT);
    if (g == 1 && !libm_ixc64(a, y)) return libm_no(LM_ACOS, LD_FLAG_OUT);
    libm_yes(LM_ACOS, g);
    if (m == LIBM_ON) { libm_put_f64(c, y); return 1; }
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    LIBM_ADD(&libm_count[LM_ACOS].compared);
    libm_inside = 1;
    fn(c);
    libm_inside = 0;
    if (c->vreg[0][0] != y) libm_diff(LM_ACOS, "acos", y, c->vreg[0][0]);
    else libm_flag(LM_ACOS, "acos", c, fpsr, n, z, cv, vv);
    return 1;
}

LIBM_BODY int libm_sincosf(Ctx *c, A64Fn fn) {
    int m;
    const int g = libm_open(c, LM_SINCOSF, &m);
    if (!g) return 0;
    float *sp = hos_guest_range(c->x[0], 4);
    float *cp = hos_guest_range(c->x[1], 4);
    if (!sp || !cp) return libm_no(LM_SINCOSF, LD_GUEST);
    uint32_t x = (uint32_t)c->vreg[0][0];
    int fz = libm_fz(c);
    if (libm_nan32(x)) return libm_no(LM_SINCOSF, LD_NAN_IN);
    if (fz && libm_denorm32(x)) return libm_no(LM_SINCOSF, LD_DENORM_IN);
    const unsigned saved = libm_begin(c);
    float xf, s, co;
    memcpy(&xf, &x, 4);
    libm_or_sincosf(xf, &s, &co);
    libm_end(saved);
    uint32_t sb, cb;
    memcpy(&sb, &s, 4);
    memcpy(&cb, &co, 4);
    if (libm_nan32(sb) || libm_nan32(cb)) return libm_no(LM_SINCOSF, LD_NAN_OUT);
    if (fz && (libm_tiny32(sb) || libm_tiny32(cb))) return libm_no(LM_SINCOSF, LD_TINY_OUT);
    /* the sine is checked as sinf, the cosine as cosf */
    if (g == 1 && !(libm_ixc1(LM_SINF, x, sb) && libm_ixc1(LM_COSF, x, cb))) return libm_no(LM_SINCOSF, LD_FLAG_OUT);
    libm_yes(LM_SINCOSF, g);
    if (m == LIBM_ON) {
        memcpy(sp, &sb, 4);
        A64_MARK(c->x[0], 4);
        memcpy(cp, &cb, 4);
        A64_MARK(c->x[1], 4);
        return 1;
    }
    uint64_t fpsr = c->fpsr;
    uint8_t n = c->n, z = c->z, cv = c->c, vv = c->v;
    LIBM_ADD(&libm_count[LM_SINCOSF].compared);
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

ENTRY_HOOK_SYM_FN(acos) { LIBM_FRONT; LIBM_SKIP((c->vreg[0][0] & 0x7fffffffffffffffULL) == 0x3ff0000000000000ULL); return libm_acos(c, fn); }
ENTRY_HOOK_SYM_FN(sincosf) { LIBM_FRONT; return libm_sincosf(c, fn); }
