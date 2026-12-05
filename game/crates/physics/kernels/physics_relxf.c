/* Relative placement of two transforms.
   Float contract stays off: every product and sum rounds on its own. */
#pragma STDC FP_CONTRACT OFF

#include "physics_relxf.h"

#include <emmintrin.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define RELXF_NOINLINE __attribute__((noinline))
#define RELXF_EXPECT(c, v) __builtin_expect((c), (v))
#else
#define RELXF_NOINLINE
#define RELXF_EXPECT(c, v) (c)
#endif

enum { RELXF_WIN = 39 };

static int span_in_window(uint64_t addr, uint64_t len) {
    const uint64_t limit = 1ull << RELXF_WIN;
    if (addr >= limit) return 0;
    if (len > limit - addr) return 0;
    return 1;
}

/* Both ends are inside the 39-bit window, so the sums do not wrap. */
static int spans_overlap(uint64_t a, uint64_t a_len, uint64_t b, uint64_t b_len) {
    return a < b + b_len && b < a + a_len;
}

static inline uint32_t load_u32(const void *p) {
    uint32_t u;
    memcpy(&u, p, 4);
    return u;
}

static inline float u2f(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static inline uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline double u2d(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static inline uint64_t d2u(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static inline int is_snan32(uint32_t u) {
    return (u & 0x7fc00000u) == 0x7f800000u && (u & 0x003fffffu) != 0u;
}

static inline int is_nan32(uint32_t u) {
    return (u & 0x7fffffffu) > 0x7f800000u;
}

static inline int is_inf32(uint32_t u) {
    return (u & 0x7fffffffu) == 0x7f800000u;
}

static inline int is_zero32(uint32_t u) {
    return (u & 0x7fffffffu) == 0u;
}

static inline uint32_t quiet32(uint32_t u) {
    return u | 0x00400000u;
}

static inline int is_snan64(uint64_t u) {
    return (u & 0x7ff8000000000000ull) == 0x7ff0000000000000ull &&
           (u & 0x0007ffffffffffffull) != 0ull;
}

static inline int is_nan64(uint64_t u) {
    return (u & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
}

static inline int is_inf64(uint64_t u) {
    return (u & 0x7fffffffffffffffull) == 0x7ff0000000000000ull;
}

static inline int is_zero64(uint64_t u) {
    return (u & 0x7fffffffffffffffull) == 0ull;
}

static inline uint64_t quiet64(uint64_t u) {
    return u | 0x0008000000000000ull;
}

/* Smallest positive normal: 2^-126 in binary32, same value in binary64.
   The flush-to-zero decline covers exact magnitudes in [N - 2^-150, N). */
enum { F32_MIN_NORM = 0x00800000u };
static const uint64_t F64_MIN_NORM32 = 0x3810000000000000ull;
static const uint64_t F64_CLASS_LO = 0x380fffffe0000000ull;

static inline uint32_t flush32(uint32_t u) {
    uint32_t exp0 = (uint32_t)((u & 0x7f800000u) == 0u);
    return u & (0xffffffffu ^ (exp0 * 0x007fffffu));
}

static inline __m128 load_ps(const uint8_t *p) {
    return _mm_loadu_ps((const float *)(const void *)p);
}

static inline __m128 flush_ps(__m128 v) {
    __m128i bits = _mm_castps_si128(v);
    __m128i exp = _mm_and_si128(bits, _mm_set1_epi32(0x7f800000));
    __m128i ze = _mm_cmpeq_epi32(exp, _mm_setzero_si128());
    __m128i kill = _mm_and_si128(ze, _mm_set1_epi32(0x007fffff));
    return _mm_castsi128_ps(_mm_andnot_si128(kill, bits));
}

static inline unsigned mxcsr_get(void) {
    unsigned v;
    __asm__ volatile("stmxcsr %0" : "=m"(v)::"memory");
    return v;
}

static inline void mxcsr_set(unsigned v) {
    __asm__ volatile("ldmxcsr %0" ::"m"(v) : "memory");
}

static uint64_t widen_bits(uint32_t a, int ftz) {
    uint32_t ab = a & 0x7fffffffu;
    if (ab > 0x7f800000u) {
        uint64_t sign = (uint64_t)(a & 0x80000000u) << 32;
        uint64_t frac = (uint64_t)(a & 0x007fffffu) << 29;
        return sign | 0x7ff8000000000000ull | frac;
    }
    if (ab == 0x7f800000u) {
        uint64_t sign = (uint64_t)(a & 0x80000000u) << 32;
        return sign | 0x7ff0000000000000ull;
    }
    if (ftz && ab < F32_MIN_NORM) {
        return (uint64_t)(a & 0x80000000u) << 32;
    }
    return d2u((double)u2f(a));
}

static uint32_t narrow_bits(uint64_t a, int ftz, int *dec) {
    uint64_t ab = a & 0x7fffffffffffffffull;
    if (ab > 0x7ff0000000000000ull) {
        uint32_t sign = (uint32_t)(a >> 63) << 31;
        uint32_t frac = (uint32_t)(ab >> 29) & 0x007fffffu;
        return sign | 0x7fc00000u | frac;
    }
    /* Before-rounding flush: anything under binary32 min-normal becomes signed zero.
       Magnitudes in [2^-126 - 2^-150, 2^-126) are the required FTZ decline. */
    if (ftz && ab < F64_MIN_NORM32) {
        if (ab >= F64_CLASS_LO) *dec = 1;
        return (uint32_t)(a >> 63) << 31;
    }
    return f2u((float)u2d(a));
}

static uint64_t add64(uint64_t a, uint64_t b) {
    if (is_snan64(a)) return quiet64(a);
    if (is_snan64(b)) return quiet64(b);
    if (is_nan64(a)) return a;
    if (is_nan64(b)) return b;
    if (is_inf64(a) && is_inf64(b) && ((a ^ b) >> 63) != 0ull)
        return 0x7ff8000000000000ull;
    return d2u(u2d(a) + u2d(b));
}

static uint64_t sub64(uint64_t a, uint64_t b) {
    if (is_snan64(a)) return quiet64(a);
    if (is_snan64(b)) return quiet64(b); /* sign of the right NaN stays */
    if (is_nan64(a)) return a;
    if (is_nan64(b)) return b;
    if (is_inf64(a) && is_inf64(b) && ((a ^ b) >> 63) == 0ull)
        return 0x7ff8000000000000ull;
    return d2u(u2d(a) - u2d(b));
}

static uint64_t mul64(uint64_t a, uint64_t b) {
    if (is_snan64(a)) return quiet64(a);
    if (is_snan64(b)) return quiet64(b);
    if (is_nan64(a)) return a;
    if (is_nan64(b)) return b;
    if ((is_inf64(a) && is_zero64(b)) || (is_inf64(b) && is_zero64(a)))
        return 0x7ff8000000000000ull;
    return d2u(u2d(a) * u2d(b));
}

/* Exact binary32 product, then one rounding. FTZ uses the pre-round magnitude. */
static uint32_t mul32(uint32_t a, uint32_t b, int ftz, int *dec) {
    if (is_snan32(a)) return quiet32(a);
    if (is_snan32(b)) return quiet32(b);
    if (is_nan32(a)) return a;
    if (is_nan32(b)) return b;
    if (ftz) {
        a = flush32(a);
        b = flush32(b);
    }
    if ((is_inf32(a) && is_zero32(b)) || (is_inf32(b) && is_zero32(a)))
        return 0x7fc00000u;
    double ex = (double)u2f(a) * (double)u2f(b);
    uint64_t eu = d2u(ex);
    uint64_t eab = eu & 0x7fffffffffffffffull;
    if (is_nan64(eu)) return 0x7fc00000u;
    if (ftz && eab < F64_MIN_NORM32) {
        /* Exact single product after input flush. The closed-open binade
           just below min-normal must decline; smaller tinies stay zero. */
        if (eab >= F64_CLASS_LO) *dec = 1;
        return (uint32_t)(eu >> 63) << 31;
    }
    return f2u((float)ex);
}

static uint32_t ftz_fix_add(uint32_t u, uint32_t a, uint32_t b) {
    uint32_t ab = u & 0x7fffffffu;
    if (ab - 1u <= 0x007ffffeu) return u & 0x80000000u;
    if (ab == F32_MIN_NORM) {
        /* Sum of two binary32 values near this binade is exact in binary64. */
        double ex = (double)u2f(a) + (double)u2f(b);
        uint64_t eu = d2u(ex);
        if ((eu & 0x7fffffffffffffffull) < F64_MIN_NORM32)
            return (uint32_t)(eu >> 63) << 31;
    }
    return u;
}

static uint32_t add32(uint32_t a, uint32_t b, int ftz) {
    if (is_snan32(a)) return quiet32(a);
    if (is_snan32(b)) return quiet32(b);
    if (is_nan32(a)) return a;
    if (is_nan32(b)) return b;
    if (ftz) {
        a = flush32(a);
        b = flush32(b);
    }
    if (is_inf32(a) && is_inf32(b) && ((a ^ b) & 0x80000000u) != 0u)
        return 0x7fc00000u;
    uint32_t u = f2u(u2f(a) + u2f(b));
    if (!ftz) return u;
    return ftz_fix_add(u, a, b);
}

static uint32_t dot32(uint32_t cx, uint32_t cy, uint32_t cz,
                      uint32_t bx, uint32_t by, uint32_t bz, int ftz, int *dec) {
    uint32_t px = mul32(cx, bx, ftz, dec);
    uint32_t py = mul32(cy, by, ftz, dec);
    uint32_t pz = mul32(cz, bz, ftz, dec);
    return add32(pz, add32(px, py, ftz), ftz);
}

RELXF_NOINLINE static int compute_slow(const uint8_t *ref, const uint8_t *sub,
                                       uint32_t *o, int ftz) {
    int dec = 0;
    uint32_t A[3][4], B[3][4];
    int j, k, i;
    for (j = 0; j < 3; j++) {
        for (k = 0; k < 4; k++) {
            A[j][k] = load_u32(ref + (unsigned)(j * 16 + k * 4));
            B[j][k] = load_u32(sub + (unsigned)(j * 16 + k * 4));
        }
    }
    for (j = 0; j < 3; j++) {
        for (i = 0; i < 3; i++) {
            o[j * 4 + i] = dot32(A[i][0], A[i][1], A[i][2],
                                 B[j][0], B[j][1], B[j][2], ftz, &dec);
        }
        o[j * 4 + 3] = dot32(A[2][1], A[2][3], A[2][3],
                             B[j][0], B[j][1], B[j][2], ftz, &dec);
    }

    uint64_t delta[3];
    for (i = 0; i < 3; i++) {
        uint64_t rh = widen_bits(load_u32(ref + 48 + i * 4), ftz);
        uint64_t rl = widen_bits(load_u32(ref + 64 + i * 4), ftz);
        uint64_t sh = widen_bits(load_u32(sub + 48 + i * 4), ftz);
        uint64_t sl = widen_bits(load_u32(sub + 64 + i * 4), ftz);
        delta[i] = sub64(add64(sh, sl), add64(rh, rl));
    }
    for (i = 0; i < 3; i++) {
        uint64_t px = mul64(delta[0], widen_bits(A[i][0], ftz));
        uint64_t py = mul64(delta[1], widen_bits(A[i][1], ftz));
        uint64_t pz = mul64(delta[2], widen_bits(A[i][2], ftz));
        uint64_t sum = add64(px, py);
        /* X is productZ + (productX + productY). Y and Z swap the outer pair. */
        uint64_t proj = (i == 0) ? add64(pz, sum) : add64(sum, pz);
        uint32_t high = narrow_bits(proj, ftz, &dec);
        uint64_t resid = sub64(proj, widen_bits(high, ftz));
        o[12 + i] = high;
        o[16 + i] = narrow_bits(resid, ftz, &dec);
    }
    o[15] = o[14];
    o[19] = 0u;
    return dec ? PHYSICS_RELXF_FLOAT : PHYSICS_RELXF_DONE;
}

static inline int lane_special(__m128 v, int nlanes) {
    __m128i exp = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7f800000));
    __m128i m = _mm_cmpeq_epi32(exp, _mm_set1_epi32(0x7f800000));
    return _mm_movemask_ps(_mm_castsi128_ps(m)) & ((1 << nlanes) - 1);
}

static inline int u32_special(uint32_t u) {
    return (u & 0x7f800000u) == 0x7f800000u;
}

typedef struct {
    __m128 r0, r1, r2;
    __m128 s0, s1, s2;
    __m128 rh, sh;
    uint32_t rlx, rly, rlz;
    uint32_t slx, sly, slz;
} Frames;

static int frames_special(const Frames *f) {
    if (lane_special(f->r0, 3) || lane_special(f->r1, 3) || lane_special(f->r2, 4))
        return 1;
    if (lane_special(f->s0, 3) || lane_special(f->s1, 3) || lane_special(f->s2, 3))
        return 1;
    if (lane_special(f->rh, 3) || lane_special(f->sh, 3)) return 1;
    if (u32_special(f->rlx) || u32_special(f->rly) || u32_special(f->rlz)) return 1;
    if (u32_special(f->slx) || u32_special(f->sly) || u32_special(f->slz)) return 1;
    return 0;
}

static Frames load_frames(const uint8_t *ref, const uint8_t *sub) {
    Frames f;
    f.r0 = load_ps(ref + 0);
    f.r1 = load_ps(ref + 16);
    f.r2 = load_ps(ref + 32);
    f.s0 = load_ps(sub + 0);
    f.s1 = load_ps(sub + 16);
    f.s2 = load_ps(sub + 32);
    f.rh = load_ps(ref + 48);
    f.sh = load_ps(sub + 48);
    f.rlx = load_u32(ref + 64);
    f.rly = load_u32(ref + 68);
    f.rlz = load_u32(ref + 72);
    f.slx = load_u32(sub + 64);
    f.sly = load_u32(sub + 68);
    f.slz = load_u32(sub + 72);
    return f;
}

static void flush_frames(Frames *f) {
    f->r0 = flush_ps(f->r0);
    f->r1 = flush_ps(f->r1);
    f->r2 = flush_ps(f->r2);
    f->s0 = flush_ps(f->s0);
    f->s1 = flush_ps(f->s1);
    f->s2 = flush_ps(f->s2);
    f->rh = flush_ps(f->rh);
    f->sh = flush_ps(f->sh);
    f->rlx = flush32(f->rlx);
    f->rly = flush32(f->rly);
    f->rlz = flush32(f->rlz);
    f->slx = flush32(f->slx);
    f->sly = flush32(f->sly);
    f->slz = flush32(f->slz);
}

#define BCAST(v, lane) _mm_shuffle_ps((v), (v), _MM_SHUFFLE((lane), (lane), (lane), (lane)))

static inline int any_min_normal(__m128 v) {
    __m128i ab = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i m = _mm_cmpeq_epi32(ab, _mm_set1_epi32((int)F32_MIN_NORM));
    return _mm_movemask_ps(_mm_castsi128_ps(m));
}

/* Biased exponents add to 127 only for a product that can sit in
   [2^-126 - 2^-150, 2^-126). The mantissa product then lies in
   [2^47 - 2^23, 2^47). */
static int class_pair(uint32_t a, uint32_t b) {
    uint32_t ea = (a >> 23) & 0xffu;
    uint32_t eb = (b >> 23) & 0xffu;
    uint32_t ma, mb;
    uint64_t prod;
    if (ea + eb != 127u) return 0;
    if (ea - 1u >= 254u || eb - 1u >= 254u) return 0;
    ma = (a & 0x7fffffu) | 0x800000u;
    mb = (b & 0x7fffffu) | 0x800000u;
    prod = (uint64_t)ma * (uint64_t)mb;
    return prod >= ((1ull << 47) - (1ull << 23)) && prod < (1ull << 47);
}

RELXF_NOINLINE static int any_class_product(__m128 a, __m128 b) {
    __m128i ia = _mm_castps_si128(a);
    __m128i ib = _mm_castps_si128(b);
    uint32_t aa[4], bb[4];
    int i;
    _mm_storeu_si128((__m128i *)aa, ia);
    _mm_storeu_si128((__m128i *)bb, ib);
    for (i = 0; i < 4; i++) {
        if (class_pair(aa[i], bb[i])) return 1;
    }
    return 0;
}

static inline int exp_sum_127(__m128 a, __m128 b) {
    __m128i ea = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(a), 23), _mm_set1_epi32(0xff));
    __m128i eb = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(b), 23), _mm_set1_epi32(0xff));
    __m128i eq = _mm_cmpeq_epi32(_mm_add_epi32(ea, eb), _mm_set1_epi32(127));
    return _mm_movemask_ps(_mm_castsi128_ps(eq));
}

/* x86 FTZ flushes after rounding, so a product in [2^-126 - 2^-150, 2^-126)
   stays at ±min-normal. That exact magnitude is the required decline. A
   smaller exact product cannot round to min-normal; zero it if one does. */
static inline __m128 repair_mul(__m128 r, __m128 a, __m128 b, int *dec) {
    float rf[4], af[4], bf[4];
    int i;
    _mm_storeu_ps(rf, r);
    _mm_storeu_ps(af, a);
    _mm_storeu_ps(bf, b);
    for (i = 0; i < 4; i++) {
        uint32_t u = f2u(rf[i]);
        if ((u & 0x7fffffffu) == F32_MIN_NORM) {
            double ex = (double)af[i] * (double)bf[i];
            uint64_t eu = d2u(ex);
            uint64_t eab = eu & 0x7fffffffffffffffull;
            if (eab < F64_MIN_NORM32) {
                uint32_t z;
                if (eab >= F64_CLASS_LO) *dec = 1;
                z = (uint32_t)(eu >> 63) << 31;
                memcpy(&rf[i], &z, 4);
            }
        }
    }
    return _mm_loadu_ps(rf);
}

static inline __m128 repair_add(__m128 r, __m128 a, __m128 b) {
    float rf[4], af[4], bf[4];
    int i;
    _mm_storeu_ps(rf, r);
    _mm_storeu_ps(af, a);
    _mm_storeu_ps(bf, b);
    for (i = 0; i < 4; i++) {
        uint32_t u = f2u(rf[i]);
        if ((u & 0x7fffffffu) == F32_MIN_NORM) {
            double ex = (double)af[i] + (double)bf[i];
            uint64_t eu = d2u(ex);
            if ((eu & 0x7fffffffffffffffull) < F64_MIN_NORM32) {
                uint32_t z = (uint32_t)(eu >> 63) << 31;
                memcpy(&rf[i], &z, 4);
            }
        }
    }
    return _mm_loadu_ps(rf);
}

static inline __m128 mul_ftz(__m128 a, __m128 b, int *dec) {
    __m128 r = _mm_mul_ps(a, b);
    __m128i ab = _mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7fffffff));
    __m128i is_min = _mm_cmpeq_epi32(ab, _mm_set1_epi32((int)F32_MIN_NORM));
    __m128i is_zero = _mm_cmpeq_epi32(ab, _mm_setzero_si128());
    int hot = _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(is_min, is_zero)));
    /* FTZ may already have flushed a class product to zero, so a min-normal
       result is not the only shape the required decline takes. */
    if (RELXF_EXPECT(hot, 0)) {
        if ((exp_sum_127(a, b) & hot) && any_class_product(a, b)) *dec = 1;
        if (_mm_movemask_ps(_mm_castsi128_ps(is_min))) r = repair_mul(r, a, b, dec);
    }
    return r;
}

static inline __m128 add_ftz(__m128 a, __m128 b) {
    __m128 r = _mm_add_ps(a, b);
    if (RELXF_EXPECT(any_min_normal(r), 0)) r = repair_add(r, a, b);
    return r;
}

static inline __m128 canon_nan(__m128 v) {
    __m128i bits = _mm_castps_si128(v);
    __m128i ab = _mm_and_si128(bits, _mm_set1_epi32(0x7fffffff));
    __m128i nan = _mm_cmpgt_epi32(ab, _mm_set1_epi32(0x7f800000));
    __m128i q = _mm_set1_epi32(0x7fc00000);
    bits = _mm_or_si128(_mm_and_si128(nan, q), _mm_andnot_si128(nan, bits));
    return _mm_castsi128_ps(bits);
}

static inline __m128 dot_grad(__m128 cx, __m128 cy, __m128 cz,
                              __m128 bx, __m128 by, __m128 bz) {
    __m128 px = _mm_mul_ps(cx, bx);
    __m128 py = _mm_mul_ps(cy, by);
    __m128 pz = _mm_mul_ps(cz, bz);
    return _mm_add_ps(pz, _mm_add_ps(px, py));
}

static inline __m128 dot_ftz(__m128 cx, __m128 cy, __m128 cz,
                             __m128 bx, __m128 by, __m128 bz, int *dec) {
    __m128 px = mul_ftz(cx, bx, dec);
    __m128 py = mul_ftz(cy, by, dec);
    __m128 pz = mul_ftz(cz, bz, dec);
    return add_ftz(pz, add_ftz(px, py));
}

static void store_basis(__m128 rx, __m128 ry, __m128 rz, __m128 rw, uint32_t *o) {
    __m128 t0 = _mm_unpacklo_ps(rx, ry);
    __m128 t1 = _mm_unpackhi_ps(rx, ry);
    __m128 t2 = _mm_unpacklo_ps(rz, rw);
    __m128 t3 = _mm_unpackhi_ps(rz, rw);
    _mm_storeu_ps((float *)(void *)(o + 0), _mm_movelh_ps(t0, t2));
    _mm_storeu_ps((float *)(void *)(o + 4), _mm_movehl_ps(t2, t0));
    _mm_storeu_ps((float *)(void *)(o + 8), _mm_movelh_ps(t1, t3));
}

static int basis_fast(const Frames *f, uint32_t *o, int ftz) {
    __m128 t0 = _mm_unpacklo_ps(f->s0, f->s1);
    __m128 t1 = _mm_unpackhi_ps(f->s0, f->s1);
    __m128 bx = _mm_shuffle_ps(t0, f->s2, _MM_SHUFFLE(0, 0, 1, 0));
    __m128 by = _mm_shuffle_ps(t0, f->s2, _MM_SHUFFLE(1, 1, 3, 2));
    __m128 bz = _mm_shuffle_ps(t1, f->s2, _MM_SHUFFLE(2, 2, 1, 0));
    __m128 rx, ry, rz, rw;
    int dec = 0;
    if (ftz) {
        rx = dot_ftz(BCAST(f->r0, 0), BCAST(f->r0, 1), BCAST(f->r0, 2), bx, by, bz, &dec);
        ry = dot_ftz(BCAST(f->r1, 0), BCAST(f->r1, 1), BCAST(f->r1, 2), bx, by, bz, &dec);
        rz = dot_ftz(BCAST(f->r2, 0), BCAST(f->r2, 1), BCAST(f->r2, 2), bx, by, bz, &dec);
        rw = dot_ftz(BCAST(f->r2, 1), BCAST(f->r2, 3), BCAST(f->r2, 3), bx, by, bz, &dec);
    } else {
        rx = dot_grad(BCAST(f->r0, 0), BCAST(f->r0, 1), BCAST(f->r0, 2), bx, by, bz);
        ry = dot_grad(BCAST(f->r1, 0), BCAST(f->r1, 1), BCAST(f->r1, 2), bx, by, bz);
        rz = dot_grad(BCAST(f->r2, 0), BCAST(f->r2, 1), BCAST(f->r2, 2), bx, by, bz);
        rw = dot_grad(BCAST(f->r2, 1), BCAST(f->r2, 3), BCAST(f->r2, 3), bx, by, bz);
    }
    /* Finite overflow can make opposite infinities; the invalid NaN is +default. */
    rx = canon_nan(rx);
    ry = canon_nan(ry);
    rz = canon_nan(rz);
    rw = canon_nan(rw);
    store_basis(rx, ry, rz, rw, o);
    return dec;
}

static inline double wid_f(float f) {
    return (double)f;
}

static int origin_fast(const Frames *f, uint32_t *o, int ftz) {
    float rh[4], sh[4], rb[12];
    double dx, dy, dz;
    int i;
    int dec = 0;
    _mm_storeu_ps(rh, f->rh);
    _mm_storeu_ps(sh, f->sh);
    _mm_storeu_ps(rb + 0, f->r0);
    _mm_storeu_ps(rb + 4, f->r1);
    _mm_storeu_ps(rb + 8, f->r2);
    {
        double rx = wid_f(rh[0]) + wid_f(u2f(f->rlx));
        double ry = wid_f(rh[1]) + wid_f(u2f(f->rly));
        double rz = wid_f(rh[2]) + wid_f(u2f(f->rlz));
        double sx = wid_f(sh[0]) + wid_f(u2f(f->slx));
        double sy = wid_f(sh[1]) + wid_f(u2f(f->sly));
        double sz = wid_f(sh[2]) + wid_f(u2f(f->slz));
        dx = sx - rx;
        dy = sy - ry;
        dz = sz - rz;
    }
    for (i = 0; i < 3; i++) {
        double px = dx * wid_f(rb[i * 4 + 0]);
        double py = dy * wid_f(rb[i * 4 + 1]);
        double pz = dz * wid_f(rb[i * 4 + 2]);
        double sum = px + py;
        double proj = (i == 0) ? (pz + sum) : (sum + pz);
        uint32_t high = narrow_bits(d2u(proj), ftz, &dec);
        double resid = proj - wid_f(u2f(high));
        o[12 + i] = high;
        o[16 + i] = narrow_bits(d2u(resid), ftz, &dec);
    }
    o[15] = o[14];
    o[19] = 0u;
    return dec;
}

static int compute_fast(const uint8_t *ref, const uint8_t *sub, uint32_t *o, int ftz) {
    Frames f = load_frames(ref, sub);
    unsigned mx = 0;
    int dec;
    if (RELXF_EXPECT(frames_special(&f), 0))
        return compute_slow(ref, sub, o, ftz);
    if (ftz) {
        flush_frames(&f);
        mx = mxcsr_get();
        mxcsr_set(mx | 0x8040u); /* FTZ | DAZ, leave rounding and masks alone */
    }
    dec = basis_fast(&f, o, ftz);
    /* A basis product already in the class declines the call. The origin
       can meet the class on its own when the basis does not. */
    if (RELXF_EXPECT(!dec, 1)) dec = origin_fast(&f, o, ftz);
    if (ftz) mxcsr_set(mx);
    return dec ? PHYSICS_RELXF_FLOAT : PHYSICS_RELXF_DONE;
}

int physics_relxf(const PhysicsRelXfCall *call, uint32_t *raised) {
    uint64_t ref, sub, out;
    void *rp;
    void *sp;
    void *dp;
    const uint8_t *rs;
    const uint8_t *ss;
    uint8_t ref_local[80];
    uint8_t sub_local[80];
    uint32_t words[20];
    int ftz;

    *raised = 0;
    ref = call->reference;
    sub = call->subject;
    out = call->result;
    if (!span_in_window(ref, 76) || !span_in_window(sub, 76) || !span_in_window(out, 80))
        return PHYSICS_RELXF_RANGE;

    rp = call->range(ref, 76);
    sp = (sub == ref) ? rp : call->range(sub, 76);
    dp = call->range(out, 80);
    if (!rp || !sp || !dp) return PHYSICS_RELXF_RANGE;

    /* Tail word overlaps are resumed in the translated routine. */
    if (spans_overlap(out + 76, 4, ref, 76) || spans_overlap(out + 76, 4, sub, 76))
        return PHYSICS_RELXF_OVERLAP;

    rs = (const uint8_t *)rp;
    ss = (const uint8_t *)sp;
    if (spans_overlap(out, 80, ref, 76)) {
        memcpy(ref_local, rp, 76);
        rs = ref_local;
    }
    if (spans_overlap(out, 80, sub, 76)) {
        if (sp == rp && rs == ref_local) {
            ss = ref_local;
        } else {
            memcpy(sub_local, sp, 76);
            ss = sub_local;
        }
    }

    ftz = call->flush_to_zero != 0;
    if (compute_fast(rs, ss, words, ftz) != PHYSICS_RELXF_DONE)
        return PHYSICS_RELXF_FLOAT;
    memcpy(dp, words, 80);
    return PHYSICS_RELXF_DONE;
}
