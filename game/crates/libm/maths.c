/* The dispatcher is built for baseline x86-64. The vendored functions live in
   separate x86-64-v3 objects. Guest cumulative flags are never synthesized. */
#include "maths.h"
#include <immintrin.h>
#include <string.h>

float libm_or_powf(float, float), libm_or_expf(float), libm_or_exp2f(float);
float libm_or_sinf(float), libm_or_cosf(float), libm_or_logf(float), libm_or_log2f(float);
void libm_or_sincosf(float, float *, float *);
double libm_mu_acos(double);
float libm_mu_acosf(float), libm_mu_atan2f(float, float), libm_mu_log10f(float);
float libm_mu_atanf(float), libm_mu_tanf(float), libm_mu_asinf(float);

static float as_float(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static uint32_t as_uint(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static int trivial(unsigned id, uint64_t a, uint32_t b) {
    switch (id) {
    case LM_POWF: return (b & 0x7fffffffu) == 0x3f800000u;
    case LM_ACOS: return (a & INT64_MAX) == UINT64_C(0x3ff0000000000000);
    case LM_ACOSF: return ((uint32_t)a & INT32_MAX) == 0x3f800000u;
    case LM_ATAN2F: return ((uint32_t)a & INT32_MAX) == 0;
    case LM_LOGF: case LM_LOG2F: case LM_LOG10F: return (uint32_t)a == 0x3f800000u;
    default: return 0;
    }
}

static float one_float(unsigned id, float x, float y) {
    switch (id) {
    case LM_POWF: return libm_or_powf(x, y);
    case LM_EXPF: return libm_or_expf(x);
    case LM_EXP2F: return libm_or_exp2f(x);
    case LM_SINF: return libm_or_sinf(x);
    case LM_COSF: return libm_or_cosf(x);
    case LM_ACOSF: return libm_mu_acosf(x);
    case LM_ATAN2F: return libm_mu_atan2f(x, y);
    case LM_LOGF: return libm_or_logf(x);
    case LM_LOG2F: return libm_or_log2f(x);
    case LM_LOG10F: return libm_mu_log10f(x);
    case LM_ATANF: return libm_mu_atanf(x);
    case LM_TANF: return libm_mu_tanf(x);
    case LM_ASINF: return libm_mu_asinf(x);
    default: __builtin_unreachable();
    }
}

int ls_libm_eval(unsigned id, uint64_t fpcr, uint64_t a, uint64_t b, uint64_t out[2]) {
    if (!__builtin_cpu_supports("x86-64-v3")) return LM_CPU;
    const uint64_t fz = UINT64_C(1) << 24;
    if (fpcr & ~fz) return LM_FPCR;
    const int wide = id == LM_ACOS;
    const int pair = id == LM_ATAN2F || id == LM_POWF;
    const uint64_t mask = wide ? INT64_MAX : INT32_MAX;
    const uint64_t normal = wide ? UINT64_C(0x0010000000000000) : 0x00800000u;
    const uint64_t inf = wide ? UINT64_C(0x7ff0000000000000) : 0x7f800000u;
    const uint64_t x = a & mask, y = pair ? b & INT32_MAX : 0;
    if (x > inf || y > inf) return LM_NAN_INPUT;
    if (trivial(id, a, (uint32_t)b)) return LM_TRIVIAL;
    if (fpcr && ((x && x < normal) || (y && y < normal))) return LM_SUBNORMAL_INPUT;

    /* Mask all traps, round to nearest and set DAZ/FTZ together. Restore the
       caller's complete MXCSR, including any incoming exception flags. */
    const unsigned saved = _mm_getcsr();
    const unsigned mode = fpcr ? 0x9fc0u : 0x1f80u;
    if (saved != mode) _mm_setcsr(mode);
    uint64_t result = 0, second = 0;
    if (wide) {
        double arg, value;
        memcpy(&arg, &a, sizeof arg);
        value = libm_mu_acos(arg);
        memcpy(&result, &value, sizeof result);
    } else if (id == LM_SINCOSF) {
        float s, c;
        libm_or_sincosf(as_float((uint32_t)a), &s, &c);
        result = as_uint(s);
        second = as_uint(c);
    } else {
        result = as_uint(one_float(id, as_float((uint32_t)a), as_float((uint32_t)b)));
    }
    _mm_setcsr(saved);
    const uint64_t magnitude = result & mask, other = second & mask;
    if (magnitude > inf || other > inf) return LM_NAN_OUTPUT;
    if (fpcr && (magnitude < 2 * normal || (id == LM_SINCOSF && other < 2 * normal)))
        return LM_TINY_OUTPUT;
    out[0] = result;
    out[1] = second;
    return LM_ANSWER;
}
