#ifndef VFX_EMISSION_H
#define VFX_EMISSION_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum EmissionPass { EMISSION_COUNT, EMISSION_PACKET, EMISSION_RESCHEDULE, EMISSION_ADVANCE };
enum EmissionReason { EMISSION_DONE, EMISSION_RANGE, EMISSION_STORE, EMISSION_ALIAS, EMISSION_LIMIT,
    /* An FZ product, fused step or quotient in magnitude [2^-126 - 2^-150, 2^-126). */
    EMISSION_FZ_ROUNDUP };
enum EmissionNumericField {
    EMISSION_SINE_CELL, EMISSION_COSINE_CELL, EMISSION_FIRST_PAIR,
    EMISSION_SECOND_PAIR, EMISSION_SECOND_SIGNS, EMISSION_THIRD_SIGNS,
    EMISSION_NUMERIC_FIELD_COUNT
};
#define EMISSION_MAX_PERIODS 4096u
typedef const void *(*EmissionRead)(uint64_t address, uint64_t bytes);
typedef int (*EmissionWritable)(uint64_t address, uint64_t bytes);
typedef struct EmissionCall {
    uint64_t module, context, frame;
    uint32_t pass, fz, end_mode, step, clock, start, end, carry;
    uint32_t rate, rate_multiplier, sample, interval_base, emitted;
    uint32_t angle[3], translation[3];
    const uint64_t *numeric_addresses;
    EmissionRead read;
    EmissionWritable writable;
} EmissionCall;
typedef struct EmissionResult {
    uint32_t mark_started, increment, carry, credit, emitted, interval, time;
    uint8_t context_prefix[44];
    uint32_t basis[4][4], rows[3][4], translation[4];
} EmissionResult;
/* Float fields are raw binary32 words. A success supplies this pass's results.
   The caller commits them. A decline supplies only its reason. */
int vfx_emission(const EmissionCall *call, EmissionResult *result, int *reason);
#ifdef __cplusplus
}
#endif
#endif

#ifdef EMISSION_FLOAT_HELPERS
/* Single Arm single-precision operations, bit for bit, for every input: NaNs, infinities, subnormals and
   flush-to-zero included (C, header-only, static inline). From the Arm Architecture Reference Manual's pseudocode
   (FPAdd, FPSub, FPMul, FPMulAdd, FPRoundInt, FPCompareGT, FPNeg, FPUnpack, FPProcessNaNs, FPProcessNaNs3, FPRound);
   nothing here is taken from the game. Use them freely: as they are, as a slow exact path, or as the definition a
   faster path must agree with. They report no guest flags. Host arithmetic may set host sticky flags; restore the incoming host environment.

   The float control they implement: round to nearest even, default-NaN mode off, no alternate handling, no traps,
   flush-to-zero on (fz = 1) or off (fz = 0). They rely on the host's float environment the kernel is entered with
   (SSE arithmetic, round to nearest, the host's own flush-to-zero and denormals-are-zero modes clear) and on being
   compiled without contraction (-ffp-contract=off) and without -ffast-math.

   Every value is a binary32 bit pattern (uint32_t). */
#ifndef VFX_EMISSION_FLOAT_HELPERS_INCLUDED
#define VFX_EMISSION_FLOAT_HELPERS_INCLUDED
#include <stdint.h>
#include <string.h>

#if defined(__FAST_MATH__)
#error "binary32 helpers needs IEEE arithmetic: no -ffast-math"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#endif

#define PA_DEFAULT_NAN 0x7fc00000u

static inline float pa_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t pa_u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline int pa_isnan(uint32_t a) { return (a & 0x7fffffffu) > 0x7f800000u; }
static inline int pa_issnan(uint32_t a) { return pa_isnan(a) && !(a & 0x00400000u); }
static inline int pa_isinf(uint32_t a) { return (a & 0x7fffffffu) == 0x7f800000u; }
static inline int pa_iszero(uint32_t a) { return (a & 0x7fffffffu) == 0; }

/* FPNeg: the sign bit flipped. No flush, no NaN processing: a NaN keeps its payload with the other sign. */
static inline uint32_t pa_neg(uint32_t a) { return a ^ 0x80000000u; }

/* FPUnpack's flush: under flush-to-zero a nonzero subnormal reads as a zero of its sign */
static inline uint32_t pa_in(uint32_t a, int fz) {
    return (fz && (a & 0x7fffffffu) - 1u < 0x007fffffu) ? (a & 0x80000000u) : a;
}

/* FPProcessNaNs (two operands, default-NaN off; at least one is a NaN): the first signalling NaN in operand order,
   quieted (bit 22 set); else the first quiet NaN, as it is */
static inline uint32_t pa_nan2(uint32_t a, uint32_t b) {
    if (pa_issnan(a)) return a | 0x00400000u;
    if (pa_issnan(b)) return b | 0x00400000u;
    return pa_isnan(a) ? a : b;
}

/* FPRound of an exact nonzero value given as a binary64 that is either exact or rounded to odd (so that one more
   rounding to binary32 is correct): tiny (below 2^-126 in magnitude, judged before rounding) is, under flush-to-zero,
   a zero of its sign; else rounded once to nearest even (subnormals included); past the largest float, infinity. */
static inline uint32_t pa_round(double v, int fz) {
    const double m = v < 0 ? -v : v;
    if (m < 0x1p-126 && fz) {
#ifdef EMISSION_ON_FZ_ROUNDUP
        if (m >= 0x1.fffffep-127) EMISSION_ON_FZ_ROUNDUP();
#endif
        return v < 0 ? 0x80000000u : 0u;
    }
    return pa_u32((float)v);
}

/* FPAdd / FPSub */
static inline uint32_t pa_add_core(uint32_t a, uint32_t b, int fz) {   /* a, b flushed, neither a NaN */
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    if (ma == 0x7f800000u || mb == 0x7f800000u) {
        if (ma == mb && ((a ^ b) & 0x80000000u)) return PA_DEFAULT_NAN;   /* inf - inf */
        return ma == 0x7f800000u ? a : b;
    }
    if (!ma && !mb) return a & b;                    /* two zeros: +0 unless both are -0 */
    const double s = (double)pa_f32(a) + (double)pa_f32(b);   /* exact or correctly rounded twice: 53 >= 2*24 + 2 */
    if (s == 0.0) return 0u;                         /* an exact cancellation: +0 */
    return pa_round(s, fz);
}
static inline uint32_t pa_add(uint32_t a, uint32_t b, int fz) {
    a = pa_in(a, fz), b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b)) return pa_nan2(a, b);
    return pa_add_core(a, b, fz);
}
static inline uint32_t pa_sub(uint32_t a, uint32_t b, int fz) {
    a = pa_in(a, fz), b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b)) return pa_nan2(a, b);
    return pa_add_core(a, b ^ 0x80000000u, fz);
}

/* FPMul */
static inline uint32_t pa_mul(uint32_t a, uint32_t b, int fz) {
    a = pa_in(a, fz), b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b)) return pa_nan2(a, b);
    const uint32_t s = (a ^ b) & 0x80000000u;
    if (pa_isinf(a) || pa_isinf(b)) return (pa_iszero(a) || pa_iszero(b)) ? PA_DEFAULT_NAN : (s | 0x7f800000u);
    if (pa_iszero(a) || pa_iszero(b)) return s;
    return pa_round((double)pa_f32(a) * (double)pa_f32(b), fz);   /* the product is exact in binary64 */
}

/* FPMulAdd: addend + op1 * op2 with one rounding (a fused multiply-add).
   NaNs: the first signalling NaN in the order addend, op1, op2 (quieted); else, if the addend is a quiet NaN and the
   product is infinity times zero, the default NaN; else the first quiet NaN in that order. Without NaNs: infinity
   times zero, or an infinite addend and an infinite product of opposite signs, give the default NaN; then
   infinities; two zeros of the same sign give that zero; an exact zero result is +0; else the exact value rounded
   once (pa_round). */
static inline uint32_t pa_fma(uint32_t addend, uint32_t op1, uint32_t op2, int fz) {
    const uint32_t a = pa_in(addend, fz), b = pa_in(op1, fz), c = pa_in(op2, fz);
    const int inv_p = (pa_isinf(b) && pa_iszero(c)) || (pa_iszero(b) && pa_isinf(c));
    if (pa_isnan(a) || pa_isnan(b) || pa_isnan(c)) {
        if (pa_issnan(a)) return a | 0x00400000u;
        if (pa_issnan(b)) return b | 0x00400000u;
        if (pa_issnan(c)) return c | 0x00400000u;
        if (pa_isnan(a)) return inv_p ? PA_DEFAULT_NAN : a;
        return pa_isnan(b) ? b : c;
    }
    const uint32_t sa = a & 0x80000000u, product_sign = (b ^ c) & 0x80000000u;
    const int inf_a = pa_isinf(a), inf_p = pa_isinf(b) || pa_isinf(c);
    const int zero_a = pa_iszero(a), zero_p = pa_iszero(b) || pa_iszero(c);
    if (inv_p || (inf_a && inf_p && sa != product_sign)) return PA_DEFAULT_NAN;
    if (inf_a) return a;
    if (inf_p) return product_sign | 0x7f800000u;
    if (zero_a && zero_p && sa == product_sign) return sa;
    if (zero_p) return zero_a ? 0u : a;              /* (+0 and -0 summed: +0; x + 0 = x exactly) */
    const double p = (double)pa_f32(b) * (double)pa_f32(c);   /* exact */
    const double x = (double)pa_f32(a);
    double s = p + x;                                /* rounded; its error e exactly (two-sum: no overflow here) */
    const double bv = s - p;
    const double e = (p - (s - bv)) + (x - bv);
    if (s == 0.0) return 0u;                         /* an exact cancellation (s is 0 only then): +0 */
    if (e != 0.0) {                                  /* round to odd: then one more rounding to binary32 is exact */
        uint64_t u;
        memcpy(&u, &s, 8);
        if (!(u & 1u)) u += ((e > 0) == (s > 0)) ? 1 : (uint64_t)-1;
        memcpy(&s, &u, 8);
    }
    return pa_round(s, fz);
}

/* FPRoundInt to nearest, ties to even (the result keeps the operand's sign: -0.3 gives -0); a NaN as FPProcessNaN
   (a signalling NaN quieted); infinities and zeros as they are */
static inline uint32_t pa_rint(uint32_t a, int fz) {
    a = pa_in(a, fz);
    if (pa_isnan(a)) return a | 0x00400000u;
    const uint32_t m = a & 0x7fffffffu;
    if (m >= 0x4b000000u) return a;                  /* |a| >= 2^23 (or infinity): already an integer */
    const float f = pa_f32(m);
    float r = (float)(int32_t)f;                     /* truncated */
    const float d = f - r;                           /* exact */
    if (d > 0.5f || (d == 0.5f && ((int32_t)r & 1))) r += 1.0f;
    return pa_u32(r) | (a & 0x80000000u);
}

/* FPCompareGT: a > b. Operands flushed first; any NaN gives false */
static inline int pa_gt(uint32_t a, uint32_t b, int fz) {
    a = pa_in(a, fz), b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b)) return 0;
    return pa_f32(a) > pa_f32(b);
}

#endif
#endif
