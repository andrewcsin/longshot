/* Host kernel: particle gravity and air resistance.
   Float ops follow SPEC.md. Explicit fma only for F(). FP_CONTRACT off. */
#pragma STDC FP_CONTRACT OFF

#include "vfx_gravity.h"

#include <string.h>

#if defined(__FMA__) && defined(__SSE2__)
#include <immintrin.h>
#define VG_FAST 1
#else
#define VG_FAST 0
#endif

#if defined(__GNUC__)
#define VG_INLINE static inline __attribute__((always_inline))
#define VG_NOINLINE __attribute__((noinline))
#define VG_EXPECT(c, v) __builtin_expect((c), (v))
#else
#define VG_INLINE static inline
#define VG_NOINLINE
#define VG_EXPECT(c, v) (c)
#endif

enum {
    C_ONE = 0x3f800000u,
    C_NZERO = 0x80000000u,
    C_TWO = 0x40000000u,
    C_PI = 0x40490fdbu,
    C_HALF_PI = 0x3fc90fdbu,
    C_TAU = 0x40c90fdbu,
    C_INV_TAU = 0x3e22f983u,
    C_RAD = 0x3c8efa35u,
    C_HUNDREDTH = 0x3c23d70au,
    C_DNAN = 0x7fc00000u,
    C_PINF = 0x7f800000u,
    C_MIN_NORMAL = 0x00800000u
};

/* 2^-126 as an f64 exponent field (1023 - 126). */
static const uint64_t D64_MIN32 = 897ULL << 52;

VG_INLINE uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

VG_INLINE float u2f(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

VG_INLINE uint32_t neg(uint32_t b) { return b ^ 0x80000000u; }

VG_INLINE int is_snan(uint32_t b) {
    return (b & 0x7fffffffu) > C_PINF && (b & 0x00400000u) == 0;
}

VG_INLINE int is_nan(uint32_t b) { return (b & 0x7fffffffu) > C_PINF; }

VG_INLINE int is_inf(uint32_t b) { return (b & 0x7fffffffu) == C_PINF; }

VG_INLINE int is_zero(uint32_t b) { return (b & 0x7fffffffu) == 0; }

VG_INLINE int is_finite(uint32_t b) { return (b & 0x7fffffffu) < C_PINF; }

VG_INLINE int is_sub(uint32_t b) {
    uint32_t m = b & 0x7fffffffu;
    return m != 0 && m < C_MIN_NORMAL;
}

VG_INLINE uint32_t quiet(uint32_t b) { return b | 0x00400000u; }

VG_INLINE uint32_t flush_in(uint32_t b, int ftz) {
    if (ftz && is_sub(b)) return b & 0x80000000u;
    return b;
}

VG_INLINE int mag_lt_min32(double x) {
    uint64_t u;
    memcpy(&u, &x, 8);
    return (u & 0x7fffffffffffffffULL) < D64_MIN32;
}

/* FTZ: subnormal results flush to a signed zero. A min-normal result whose
   exact magnitude is still below 2^-126 is the round-up boundary: decline. */
VG_INLINE uint32_t ftz_out(int ftz, int *bad, uint32_t rb, double exact) {
    if (!ftz) return rb;
    uint32_t m = rb & 0x7fffffffu;
    if (m < C_MIN_NORMAL) return rb & 0x80000000u;
    if (m == C_MIN_NORMAL && mag_lt_min32(exact)) *bad = 1;
    return rb;
}

static uint32_t mul_special(uint32_t a, uint32_t b) {
    if (is_snan(a)) return quiet(a);
    if (is_snan(b)) return quiet(b);
    if (is_nan(a)) return a;
    if (is_nan(b)) return b;
    int az = is_zero(a), bz = is_zero(b), ai = is_inf(a), bi = is_inf(b);
    if ((az && bi) || (bz && ai)) return C_DNAN;
    return f2u(u2f(a) * u2f(b));
}

static uint32_t add_special(uint32_t a, uint32_t b) {
    if (is_snan(a)) return quiet(a);
    if (is_snan(b)) return quiet(b);
    if (is_nan(a)) return a;
    if (is_nan(b)) return b;
    if (is_inf(a) && is_inf(b) && ((a ^ b) & 0x80000000u)) return C_DNAN;
    return f2u(u2f(a) + u2f(b));
}

static uint32_t sub_special(uint32_t a, uint32_t b) {
    if (is_snan(a)) return quiet(a);
    if (is_snan(b)) return quiet(b);
    if (is_nan(a)) return a;
    if (is_nan(b)) return b;
    if (is_inf(a) && is_inf(b) && ((a ^ b) & 0x80000000u) == 0) return C_DNAN;
    return f2u(u2f(a) - u2f(b));
}

static uint32_t fma_special(uint32_t z, uint32_t x, uint32_t y) {
    if (is_snan(z)) return quiet(z);
    if (is_snan(x)) return quiet(x);
    if (is_snan(y)) return quiet(y);
    int xz = is_zero(x), yz = is_zero(y), xi = is_inf(x), yi = is_inf(y);
    int inf0 = (xz && yi) || (yz && xi);
    if (is_nan(z) && inf0) return C_DNAN;
    if (is_nan(z)) return z;
    if (is_nan(x)) return x;
    if (is_nan(y)) return y;
    if (inf0) return C_DNAN;
    if ((xi || yi) && is_inf(z)) {
        uint32_t ps = (x ^ y) & 0x80000000u;
        if (ps != (z & 0x80000000u)) return C_DNAN;
    }
    return f2u(__builtin_fmaf(u2f(x), u2f(y), u2f(z)));
}

static uint32_t div_special(uint32_t a, uint32_t b) {
    if (is_snan(a)) return quiet(a);
    if (is_snan(b)) return quiet(b);
    if (is_nan(a)) return a;
    if (is_nan(b)) return b;
    uint32_t sign = (a ^ b) & 0x80000000u;
    int az = is_zero(a), bz = is_zero(b), ai = is_inf(a), bi = is_inf(b);
    if ((az && bz) || (ai && bi)) return C_DNAN;
    if (bz || ai) return sign | C_PINF;
    if (bi) return sign;
    return f2u(u2f(a) / u2f(b));
}

VG_INLINE uint32_t mul_f(int ftz, int *bad, uint32_t a, uint32_t b) {
    a = flush_in(a, ftz);
    b = flush_in(b, ftz);
    if (VG_EXPECT(!is_finite(a) || !is_finite(b), 0)) return mul_special(a, b);
    uint32_t rb = f2u(u2f(a) * u2f(b));
    uint32_t m = rb & 0x7fffffffu;
    if (VG_EXPECT(ftz && m <= C_MIN_NORMAL, 0)) {
        double ex = (double)u2f(a) * (double)u2f(b);
        return ftz_out(1, bad, rb, ex);
    }
    return rb;
}

VG_INLINE uint32_t add_f(int ftz, int *bad, uint32_t a, uint32_t b) {
    a = flush_in(a, ftz);
    b = flush_in(b, ftz);
    if (VG_EXPECT(!is_finite(a) || !is_finite(b), 0)) return add_special(a, b);
    uint32_t rb = f2u(u2f(a) + u2f(b));
    uint32_t m = rb & 0x7fffffffu;
    if (VG_EXPECT(ftz && m <= C_MIN_NORMAL, 0)) {
        double ex = (double)u2f(a) + (double)u2f(b);
        return ftz_out(1, bad, rb, ex);
    }
    return rb;
}

VG_INLINE uint32_t sub_f(int ftz, int *bad, uint32_t a, uint32_t b) {
    a = flush_in(a, ftz);
    b = flush_in(b, ftz);
    if (VG_EXPECT(!is_finite(a) || !is_finite(b), 0)) return sub_special(a, b);
    uint32_t rb = f2u(u2f(a) - u2f(b));
    uint32_t m = rb & 0x7fffffffu;
    if (VG_EXPECT(ftz && m <= C_MIN_NORMAL, 0)) {
        double ex = (double)u2f(a) - (double)u2f(b);
        return ftz_out(1, bad, rb, ex);
    }
    return rb;
}

/* F(addend, first, second) = addend + first * second, one rounding. */
VG_INLINE uint32_t fma_f(int ftz, int *bad, uint32_t z, uint32_t x, uint32_t y) {
    z = flush_in(z, ftz);
    x = flush_in(x, ftz);
    y = flush_in(y, ftz);
    if (VG_EXPECT(!is_finite(z) || !is_finite(x) || !is_finite(y), 0))
        return fma_special(z, x, y);
    uint32_t rb = f2u(__builtin_fmaf(u2f(x), u2f(y), u2f(z)));
    uint32_t m = rb & 0x7fffffffu;
    if (VG_EXPECT(ftz && m <= C_MIN_NORMAL, 0)) {
        double ex = __builtin_fma((double)u2f(x), (double)u2f(y), (double)u2f(z));
        return ftz_out(1, bad, rb, ex);
    }
    return rb;
}

VG_INLINE uint32_t div_f(int ftz, int *bad, uint32_t a, uint32_t b) {
    a = flush_in(a, ftz);
    b = flush_in(b, ftz);
    if (is_zero(a) && is_zero(b)) return C_DNAN;
    if (VG_EXPECT(!is_finite(a) || !is_finite(b) || is_zero(b), 0))
        return div_special(a, b);
    uint32_t rb = f2u(u2f(a) / u2f(b));
    uint32_t m = rb & 0x7fffffffu;
    if (VG_EXPECT(ftz && m <= C_MIN_NORMAL, 0)) {
        double ex = (double)u2f(a) / (double)u2f(b);
        return ftz_out(1, bad, rb, ex);
    }
    return rb;
}

VG_INLINE int cmp_gt(int ftz, uint32_t a, uint32_t b) {
    a = flush_in(a, ftz);
    b = flush_in(b, ftz);
    if (is_nan(a) || is_nan(b)) return 0;
    return u2f(a) > u2f(b);
}

/* Nearest-even binary32 integer. Sign of a zero result is kept. */
static uint32_t rint_ne(uint32_t b) {
    uint32_t sign = b & 0x80000000u;
    uint32_t ab = b & 0x7fffffffu;
    if (ab >= 0x4b000000u) {
        if (ab > C_PINF) return quiet(b);
        return b;
    }
    if (ab <= 0x3f000000u) return sign;
    int exp = (int)(ab >> 23) - 127;
    uint32_t mant = (ab & 0x7fffffu) | 0x800000u;
    int shift = 23 - exp;
    uint32_t half = 1u << (shift - 1);
    uint32_t frac = mant & ((1u << shift) - 1u);
    uint32_t ip = mant >> shift;
    if (frac > half || (frac == half && (ip & 1u))) ip += 1u;
    if (ip == 0) return sign;
    int bit = 31 - __builtin_clz(ip);
    uint32_t out_m = (ip << (23 - bit)) & 0x7fffffu;
    return sign | ((uint32_t)(bit + 127) << 23) | out_m;
}

static int is_odd_int(uint32_t b) {
    uint32_t ab = b & 0x7fffffffu;
    if (ab >= 0x4b800000u || ab < C_ONE) return 0;
    int exp = (int)(ab >> 23) - 127;
    uint32_t mant = (ab & 0x7fffffu) | 0x800000u;
    int shift = 23 - exp;
    if (shift > 0) {
        if (mant & ((1u << shift) - 1u)) return 0;
        mant >>= (unsigned)shift;
    }
    return (mant & 1u) != 0;
}

static int is_int_bits(uint32_t b) {
    uint32_t ab = b & 0x7fffffffu;
    if (ab >= 0x4b800000u) return ab <= C_PINF ? (ab != C_PINF) : 0;
    if (ab >= 0x4b000000u) return 1;
    if (ab < C_ONE) return 0;
    int exp = (int)(ab >> 23) - 127;
    uint32_t mant = (ab & 0x7fffffu) | 0x800000u;
    int shift = 23 - exp;
    if (shift > 0 && (mant & ((1u << shift) - 1u))) return 0;
    return 1;
}

/* Arm binary32 reciprocal estimate. Special cases win over the table. */
static uint32_t recpe(uint32_t d, int ftz) {
    if (ftz) d = flush_in(d, 1);
    uint32_t sign = d & 0x80000000u;
    uint32_t mag = d & 0x7fffffffu;
    if (mag == 0) return sign | C_PINF;
    if (mag > C_PINF) return d | 0x00400000u;
    if (mag == C_PINF) return sign;

    int e;
    uint32_t frac;
    if (mag < C_MIN_NORMAL) {
        uint32_t mant = mag;
        int leading = 31 - __builtin_clz(mant);
        e = leading - 149;
        if (e <= -129) return sign | C_PINF;
        int sh = 23 - leading;
        frac = (mant << sh) & 0x7fffffu;
    } else {
        e = (int)(mag >> 23) - 127;
        frac = mag & 0x7fffffu;
        if (ftz && e >= 126) return sign;
    }

    int j = 256 + (int)(frac >> 15);
    int denom = 2 * j + 1;
    int k = (524288 / denom + 1) / 2;
    int exp_field = 126 - e;
    if (exp_field >= 255) return sign | C_PINF;
    if (exp_field <= 0) {
        int sh = 140 - e;
        if (sh < 0 || sh > 23) return sign;
        return sign | ((uint32_t)k << sh);
    }
    return sign | ((uint32_t)exp_field << 23) | ((uint32_t)(k & 255) << 15);
}

static uint32_t correction(int ftz, int *bad, uint32_t r, uint32_t d) {
    uint32_t nr = neg(r);
    uint32_t nrf = flush_in(nr, ftz);
    uint32_t df = flush_in(d, ftz);
    int zinf = (is_zero(nrf) && is_inf(df)) || (is_inf(nrf) && is_zero(df));
    if (zinf) return C_TWO;
    return fma_f(ftz, bad, C_TWO, nr, d);
}

static int span_ok(uint64_t a, uint64_t n) {
    return n == 0 || a <= UINT64_MAX - n;
}

static int rd(const GravityCall *c, uint64_t a, uint64_t n, void *dst) {
    if (!span_ok(a, n)) return 0;
    const void *p = c->resolve(a, n);
    if (!p) return 0;
    if (n) memcpy(dst, p, (size_t)n);
    return 1;
}

/* base+off is the start of an n-byte span. Rejects unsigned wrap. */
static int at(uint64_t base, uint64_t off, uint64_t n, uint64_t *out) {
    if (base > UINT64_MAX - off) return 0;
    uint64_t a = base + off;
    if (!span_ok(a, n)) return 0;
    *out = a;
    return 1;
}

static int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
    if (an == 0 || bn == 0) return 0;
    return a < b + bn && b < a + an;
}

static uint32_t poly5(int ftz, int *bad, uint32_t z, const uint32_t k[5]) {
    uint32_t p = fma_f(ftz, bad, k[1], neg(z), k[0]);
    p = fma_f(ftz, bad, neg(k[2]), z, p);
    p = fma_f(ftz, bad, k[3], z, p);
    p = fma_f(ftz, bad, neg(k[4]), z, p);
    p = fma_f(ftz, bad, C_ONE, z, p);
    return p;
}

static void next_row(const uint32_t r[4], uint32_t o[4]) {
    o[0] = r[1];
    o[1] = r[2];
    o[2] = r[0];
    o[3] = r[3];
}

static void prev_row(const uint32_t r[4], uint32_t o[4]) {
    o[0] = r[2];
    o[1] = r[0];
    o[2] = r[1];
    o[3] = r[3];
}

static void mul_row(int ftz, int *bad, const uint32_t a[4], const uint32_t b[4], uint32_t o[4]) {
    for (int i = 0; i < 4; i++) o[i] = mul_f(ftz, bad, a[i], b[i]);
}

static void scale_row(int ftz, int *bad, const uint32_t a[4], uint32_t s, uint32_t o[4]) {
    for (int i = 0; i < 4; i++) o[i] = mul_f(ftz, bad, a[i], s);
}

static uint32_t det_of(int ftz, int *bad, const uint32_t A[4], const uint32_t B[4], const uint32_t C[4]) {
    uint32_t nB[4], pB[4], nC[4], pC[4], t1[4], t2[4], terms[4];
    next_row(B, nB);
    prev_row(B, pB);
    next_row(C, nC);
    prev_row(C, pC);
    mul_row(ftz, bad, A, nB, t1);
    mul_row(ftz, bad, t1, pC, t2);
    mul_row(ftz, bad, A, pB, t1);
    mul_row(ftz, bad, t1, nC, t1);
    for (int i = 0; i < 4; i++) terms[i] = sub_f(ftz, bad, t2[i], t1[i]);
    uint32_t xy = add_f(ftz, bad, terms[0], terms[1]);
    uint32_t zw = add_f(ftz, bad, terms[2], terms[3]);
    return add_f(ftz, bad, xy, zw);
}

static uint32_t recip_factor(int ftz, int *bad, uint32_t det) {
    uint32_t r = recpe(det, ftz);
    uint32_t c = correction(ftz, bad, r, det);
    r = mul_f(ftz, bad, r, c);
    c = correction(ftz, bad, r, det);
    return mul_f(ftz, bad, r, c);
}

static void cofactor_row(int ftz, int *bad, uint32_t r,
                         const uint32_t fp_a[4], const uint32_t fp_b[4],
                         const uint32_t neg1[4], const uint32_t neg2[4],
                         uint32_t o[4]) {
    uint32_t prod[4];
    mul_row(ftz, bad, fp_a, fp_b, prod);
    for (int i = 0; i < 4; i++) {
        uint32_t diff = fma_f(ftz, bad, prod[i], neg(neg1[i]), neg2[i]);
        o[i] = mul_f(ftz, bad, r, diff);
    }
}

static void inverse_basis(int ftz, int *bad, const uint32_t A[4], const uint32_t B[4],
                          const uint32_t C[4], int set_bias, const uint32_t origin[3],
                          uint32_t I[4], uint32_t J[4], uint32_t K[4], uint32_t bias[4]) {
    uint32_t det = det_of(ftz, bad, A, B, C);
    uint32_t rf = recip_factor(ftz, bad, det);

    uint32_t X[4] = {A[0], B[0], C[0], 0};
    uint32_t Y[4] = {A[1], B[1], C[1], 0};
    uint32_t Z[4] = {A[2], B[2], C[2], 0};
    uint32_t nX[4], pX[4], nY[4], pY[4], nZ[4], pZ[4];
    next_row(X, nX); prev_row(X, pX);
    next_row(Y, nY); prev_row(Y, pY);
    next_row(Z, nZ); prev_row(Z, pZ);

    cofactor_row(ftz, bad, rf, nY, pZ, pY, nZ, I);
    cofactor_row(ftz, bad, rf, nZ, pX, pZ, nX, J);
    cofactor_row(ftz, bad, rf, pY, nX, pX, nY, K);

    if (set_bias) {
        uint32_t t[4];
        scale_row(ftz, bad, I, C_NZERO, t);
        for (int i = 0; i < 4; i++) {
            t[i] = fma_f(ftz, bad, t[i], C_NZERO, J[i]);
            bias[i] = fma_f(ftz, bad, t[i], C_NZERO, K[i]);
        }
    } else {
        uint32_t nI[4], nJ[4], nK[4], t[4];
        for (int i = 0; i < 4; i++) {
            nI[i] = neg(I[i]);
            nJ[i] = neg(J[i]);
            nK[i] = neg(K[i]);
        }
        scale_row(ftz, bad, nI, origin[0], t);
        for (int i = 0; i < 4; i++) {
            t[i] = fma_f(ftz, bad, t[i], nJ[i], origin[1]);
            bias[i] = fma_f(ftz, bad, t[i], nK[i], origin[2]);
        }
    }

    uint32_t flushed = flush_in(det, ftz);
    if (is_zero(flushed)) {
        memset(I, 0, 16);
        memset(J, 0, 16);
        memset(K, 0, 16);
        memset(bias, 0, 16);
    }
}

static void transform3(int ftz, int *bad, const uint32_t I[4], const uint32_t J[4],
                       const uint32_t K[4], const uint32_t bias[4],
                       uint32_t px, uint32_t py, uint32_t pz, uint32_t out[4]) {
    for (int i = 0; i < 4; i++) {
        uint32_t t = mul_f(ftz, bad, I[i], px);
        t = fma_f(ftz, bad, t, J[i], py);
        t = fma_f(ftz, bad, t, K[i], pz);
        out[i] = add_f(ftz, bad, t, bias[i]);
    }
}

static void trig_axis(int ftz, int *bad, uint32_t base, uint32_t factor, uint32_t rate,
                      const uint32_t ks[5], const uint32_t kc[5],
                      uint32_t *s, uint32_t *c) {
    uint32_t angle = fma_f(ftz, bad, base, factor, rate);
    angle = mul_f(ftz, bad, angle, C_RAD);
    uint32_t turns = rint_ne(mul_f(ftz, bad, angle, C_INV_TAU));
    uint32_t wrapped = fma_f(ftz, bad, angle, neg(C_TAU), turns);
    uint32_t cand1 = sub_f(ftz, bad, C_PI, wrapped);
    int gt_half = cmp_gt(ftz, wrapped, C_HALF_PI);
    uint32_t first = gt_half ? cand1 : wrapped;
    uint32_t cand2 = sub_f(ftz, bad, neg(C_PI), first);
    int lt_nhalf = cmp_gt(ftz, neg(C_HALF_PI), first);
    uint32_t u = lt_nhalf ? cand2 : first;
    uint32_t z = mul_f(ftz, bad, u, u);
    uint32_t fs = poly5(ftz, bad, z, ks);
    uint32_t fc = poly5(ftz, bad, z, kc);
    *s = mul_f(ftz, bad, u, fs);
    *c = (gt_half || lt_nhalf) ? neg(fc) : fc;
}

static VG_NOINLINE int air_word(int ftz, int *bad, uint32_t a, uint32_t t, uint32_t *out, int *why) {
    if (t == C_ONE) {
        *out = a;
        return 1;
    }
    if (t == neg(C_ONE)) {
        *out = div_f(ftz, bad, C_ONE, a);
        if (*bad) { *why = GRAVITY_VALUE; return 0; }
        return 1;
    }
    /* pow(+1, t) is +1 except a signalling-NaN time, which quiets via the sum. */
    if (a == C_ONE) {
        *out = is_snan(t) ? quiet(t) : C_ONE;
        return 1;
    }
    /* Positive normal base and finite normal time: the ordinary power. */
    {
        uint32_t am = a & 0x7fffffffu;
        uint32_t tm = t & 0x7fffffffu;
        if ((a >> 31) == 0 && am >= C_MIN_NORMAL && am < C_PINF &&
            tm >= C_MIN_NORMAL && tm < C_PINF) {
            float rf = gravity_library_power(u2f(a), u2f(t));
            uint32_t rb = f2u(rf);
            uint32_t mag = rb & 0x7fffffffu;
            if (is_nan(rb)) { *why = GRAVITY_POWER; return 0; }
            if (ftz && mag == C_MIN_NORMAL) { *why = GRAVITY_VALUE; return 0; }
            if (ftz && mag != 0 && mag < C_MIN_NORMAL) {
                *out = rb & 0x80000000u;
                return 1;
            }
            *out = rb;
            return 1;
        }
    }
    if (is_zero(t)) {
        *out = is_snan(a) ? quiet(a) : C_ONE;
        return 1;
    }
    if (is_inf(t) && a == neg(C_ONE)) {
        *out = C_ONE;
        return 1;
    }
    if (is_inf(t) && !is_nan(a)) {
        uint32_t am = a & 0x7fffffffu;
        int neg_t = (t >> 31) != 0;
        int growth = (!neg_t && am > C_ONE) || (neg_t && am < C_ONE);
        *out = growth ? C_PINF : 0u;
        return 1;
    }
    if (is_nan(t) || (is_nan(a) && is_inf(t))) {
        *out = add_f(ftz, bad, a, t);
        if (*bad) { *why = GRAVITY_VALUE; return 0; }
        return 1;
    }
    if (is_zero(a) || is_inf(a) || is_nan(a)) {
        uint32_t sq = mul_f(ftz, bad, a, a);
        if ((a >> 31) && is_odd_int(t)) sq = neg(sq);
        if (t >> 31) *out = div_f(ftz, bad, C_ONE, sq);
        else *out = sq;
        if (*bad) { *why = GRAVITY_VALUE; return 0; }
        return 1;
    }

    /* Classification uses the input bits, before an ordinary-path flush. */
    if ((a >> 31) && !is_int_bits(t)) {
        *out = C_DNAN;
        return 1;
    }
    if (a == neg(C_ONE)) {
        *out = is_odd_int(t) ? neg(C_ONE) : C_ONE;
        return 1;
    }
    /* Ordinary finite power. Subnormal base is outside the proven domain. */
    if (is_sub(a)) { *why = GRAVITY_POWER; return 0; }
    if (is_sub(t)) {
        if (ftz) {
            /* Flushed exponent is a zero, so the ordinary power is +1. */
            *out = C_ONE;
            return 1;
        }
        *why = GRAVITY_POWER;
        return 0;
    }

    float rf = gravity_library_power(u2f(a), u2f(t));
    uint32_t rb = f2u(rf);
    uint32_t mag = rb & 0x7fffffffu;
    if (is_nan(rb)) { *why = GRAVITY_POWER; return 0; }
    if (ftz && mag == C_MIN_NORMAL) { *why = GRAVITY_VALUE; return 0; }
    if (ftz && mag != 0 && mag < C_MIN_NORMAL) {
        *out = rb & 0x80000000u;
        return 1;
    }
    *out = rb;
    return 1;
}

static const uint8_t k_cycle[16] = {
    4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15
};
static const uint8_t k_reverse[16] = {
    8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15
};

static int map_is_ordinary(const uint8_t *got, const uint8_t *exp) {
    return memcmp(got, exp, 16) == 0;
}

static int rot_ordinary(const uint32_t p[2], const uint32_t q[2],
                        const uint32_t u[4], const uint32_t v[4]) {
    if (p[0] != neg(C_ONE) || p[1] != 0) return 0;
    if (q[0] != C_ONE || q[1] != 0) return 0;
    if (u[0] != neg(C_ONE) || u[1] != C_ONE || u[2] != 0 || u[3] != 0) return 0;
    if (v[0] != C_ONE || v[1] != neg(C_ONE) || v[2] != 0 || v[3] != 0) return 0;
    return 1;
}

static int fail(int *reason, int why) {
    *reason = why;
    return 0;
}

/* Finite normals and both zeros. Subnormals, infinities and NaNs stay on the scalar path. */
static int ordinary(uint32_t b) {
    uint32_t m = b & 0x7fffffffu;
    uint32_t e = m >> 23;
    return m == 0 || (e > 0u && e < 255u);
}

/* Drop back to scalar for a non-finite result, or under FTZ for a subnormal / min-normal. */
static int leave_fast(uint32_t b, int ftz) {
    uint32_t m = b & 0x7fffffffu;
    if (m >= C_PINF) return 1;
    if (ftz && m != 0 && m <= C_MIN_NORMAL) return 1;
    return 0;
}

VG_INLINE int fast_local_steps(int ftz, uint32_t time, uint32_t strength, const uint32_t dir[3],
                            uint32_t step[3]) {
    if (!ordinary(time) || !ordinary(strength) || !ordinary(dir[0]) || !ordinary(dir[1]) ||
        !ordinary(dir[2]))
        return 0;
    float h = u2f(strength) * u2f(C_HUNDREDTH);
    float s = u2f(time) * h;
    float x = s * u2f(dir[0]);
    float y = s * u2f(dir[1]);
    float z = s * u2f(dir[2]);
    uint32_t hb = f2u(h), sb = f2u(s), xb = f2u(x), yb = f2u(y), zb = f2u(z);
    if (leave_fast(hb, ftz) || leave_fast(sb, ftz) || leave_fast(xb, ftz) || leave_fast(yb, ftz) ||
        leave_fast(zb, ftz))
        return 0;
    step[0] = xb;
    step[1] = yb;
    step[2] = zb;
    return 1;
}

#if VG_FAST
VG_INLINE __m128 splat_bits(uint32_t b) {
    return _mm_castsi128_ps(_mm_set1_epi32((int)b));
}

VG_INLINE uint32_t lane0(__m128 v) {
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v));
}

VG_INLINE __m128 vmul(__m128 a, __m128 b) { return _mm_mul_ps(a, b); }
VG_INLINE __m128 vadd(__m128 a, __m128 b) { return _mm_add_ps(a, b); }
VG_INLINE __m128 vsub(__m128 a, __m128 b) { return _mm_sub_ps(a, b); }

/* F(addend, first, second). */
VG_INLINE __m128 vfma(__m128 z, __m128 x, __m128 y) { return _mm_fmadd_ps(x, y, z); }

VG_INLINE __m128 vnext(__m128 r) { return _mm_shuffle_ps(r, r, _MM_SHUFFLE(3, 0, 2, 1)); }
VG_INLINE __m128 vprev(__m128 r) { return _mm_shuffle_ps(r, r, _MM_SHUFFLE(3, 1, 0, 2)); }
VG_INLINE __m128 vneg(__m128 r) {
    return _mm_xor_ps(r, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000)));
}

VG_INLINE __m128 load2(const uint32_t p[2]) {
    double d;
    memcpy(&d, p, 8);
    return _mm_castpd_ps(_mm_load_sd(&d));
}

static void poly_both(__m128 z, const uint32_t ks[5], const uint32_t kc[5], __m128 *fs, __m128 *fc) {
    __m128 nz = vneg(z);
    __m128 ps = vfma(splat_bits(ks[1]), nz, splat_bits(ks[0]));
    __m128 pc = vfma(splat_bits(kc[1]), nz, splat_bits(kc[0]));
    ps = vfma(splat_bits(neg(ks[2])), z, ps);
    pc = vfma(splat_bits(neg(kc[2])), z, pc);
    ps = vfma(splat_bits(ks[3]), z, ps);
    pc = vfma(splat_bits(kc[3]), z, pc);
    ps = vfma(splat_bits(neg(ks[4])), z, ps);
    pc = vfma(splat_bits(neg(kc[4])), z, pc);
    *fs = vfma(splat_bits(C_ONE), z, ps);
    *fc = vfma(splat_bits(C_ONE), z, pc);
}

/* Two Newton steps on the reciprocal estimate. Exceptions stick in MXCSR. */
static __m128 fast_recip_v(uint32_t det, int ftz) {
    __m128 rv = _mm_castsi128_ps(_mm_cvtsi32_si128((int)recpe(det, ftz)));
    __m128 dv = _mm_castsi128_ps(_mm_cvtsi32_si128((int)det));
    __m128 two = _mm_castsi128_ps(_mm_cvtsi32_si128((int)C_TWO));
    __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000));
    for (int i = 0; i < 2; i++) {
        __m128 c = _mm_fmadd_ss(_mm_xor_ps(rv, sign), dv, two);
        rv = _mm_mul_ss(rv, c);
    }
    return rv;
}

static int fast_screen(uint32_t time, uint32_t strength, const uint32_t dir[3],
                       const uint32_t A0[4], const uint32_t B0[4], const uint32_t C0[4],
                       const uint32_t scale[3], const uint32_t base[3], const uint32_t rate[3],
                       const uint32_t factor[3], const uint32_t origin[3], const uint32_t ks[5],
                       const uint32_t kc[5]) {
    const uint32_t *in[] = {dir, scale, base, rate, factor, origin, A0, B0, C0, ks, kc};
    const int nfloat[] = {3, 3, 3, 3, 3, 3, 4, 4, 4, 5, 5};
    for (int g = 0; g < 11; g++) {
        for (int i = 0; i < nfloat[g]; i++) {
            if (!ordinary(in[g][i])) return 0;
        }
    }
    (void)time;
    (void)strength;
    return 1;
}

/* SSE arithmetic under the caller's MXCSR. *fl is that register at each return. */
static VG_NOINLINE int fast_world_math(int ftz, uint32_t time, uint32_t strength, const uint32_t dir[3],
                           const uint32_t A0[4], const uint32_t B0[4], const uint32_t C0[4],
                           const uint32_t scale[3], const uint32_t base[3], const uint32_t rate[3],
                           const uint32_t factor[3], const uint32_t origin[3], const uint32_t ks[5],
                           const uint32_t kc[5], const uint32_t P[2], const uint32_t Q[2],
                           const uint32_t U[4], const uint32_t V[4], uint32_t step[3],
                           unsigned int *fl) {
    __m128 b = _mm_setr_ps(u2f(base[0]), u2f(base[1]), u2f(base[2]), 0.f);
    __m128 f = _mm_setr_ps(u2f(factor[0]), u2f(factor[1]), u2f(factor[2]), 0.f);
    __m128 rt = _mm_setr_ps(u2f(rate[0]), u2f(rate[1]), u2f(rate[2]), 0.f);
    __m128 angle = _mm_fmadd_ps(f, rt, b);
    angle = _mm_mul_ps(angle, splat_bits(C_RAD));
    __m128 scaled = _mm_mul_ps(angle, splat_bits(C_INV_TAU));

    /* |x| <= 0.5 rounds to a signed zero. Larger values use the hardware nearest-even convert. */
    __m128 sign = splat_bits(0x80000000u);
    __m128 tiny = _mm_cmple_ps(_mm_andnot_ps(sign, scaled), splat_bits(0x3f000000u));
    __m128 as_int = _mm_cvtepi32_ps(_mm_cvtps_epi32(scaled));
    __m128 turns = _mm_or_ps(_mm_and_ps(tiny, _mm_and_ps(scaled, sign)), _mm_andnot_ps(tiny, as_int));
    __m128 wrapped = _mm_fmadd_ps(splat_bits(neg(C_TAU)), turns, angle);
    __m128 cand1 = _mm_sub_ps(splat_bits(C_PI), wrapped);
    __m128 gt = _mm_cmpgt_ps(wrapped, splat_bits(C_HALF_PI));
    __m128 first = _mm_or_ps(_mm_and_ps(gt, cand1), _mm_andnot_ps(gt, wrapped));
    __m128 cand2 = _mm_sub_ps(splat_bits(neg(C_PI)), first);
    __m128 lt = _mm_cmpgt_ps(splat_bits(neg(C_HALF_PI)), first);
    __m128 u = _mm_or_ps(_mm_and_ps(lt, cand2), _mm_andnot_ps(lt, first));
    __m128 refl = _mm_or_ps(gt, lt);
    /* Lane 3 repeats lane 0 so a zero lane cannot take its own exception. */
    u = _mm_shuffle_ps(u, u, _MM_SHUFFLE(0, 2, 1, 0));
    __m128 z2 = _mm_mul_ps(u, u);
    __m128 fs, fc;
    poly_both(z2, ks, kc, &fs, &fc);
    __m128 s = _mm_mul_ps(u, fs);
    __m128 c = _mm_xor_ps(fc, _mm_and_ps(refl, splat_bits(0x80000000u)));

    __m128 sy = _mm_shuffle_ps(s, s, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 sz = _mm_shuffle_ps(s, s, _MM_SHUFFLE(2, 2, 2, 2));
    __m128 cy = _mm_shuffle_ps(c, c, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 cz = _mm_shuffle_ps(c, c, _MM_SHUFFLE(2, 2, 2, 2));
    __m128 sx = _mm_shuffle_ps(s, s, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 cx = _mm_shuffle_ps(c, c, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 z0 = _mm_setzero_ps();
    __m128 m2 = _mm_castsi128_ps(_mm_set_epi32(0, -1, 0, 0));
    __m128 lane3clr = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
    __m128 czsz = _mm_unpacklo_ps(cz, sz);
    __m128 tilt_a = _mm_or_ps(_mm_andnot_ps(m2, sy), _mm_and_ps(cy, m2));
    tilt_a = _mm_and_ps(tilt_a, lane3clr);
    __m128 tilt = vmul(tilt_a, _mm_movelh_ps(czsz, load2(Q)));
    __m128 side = _mm_movelh_ps(_mm_unpacklo_ps(sz, cz), z0);
    __m128 a_a = _mm_or_ps(_mm_andnot_ps(m2, cy), _mm_and_ps(sy, m2));
    a_a = _mm_and_ps(a_a, lane3clr);
    __m128 Uv = _mm_loadu_ps((const float *)U);
    __m128 Vv = _mm_loadu_ps((const float *)V);
    __m128 A = vmul(vmul(a_a, _mm_movelh_ps(czsz, load2(P))), splat_bits(scale[0]));
    __m128 B = vmul(vadd(vmul(tilt, sx), vmul(vmul(side, cx), Uv)), splat_bits(scale[1]));
    __m128 Cc = vmul(vadd(vmul(tilt, cx), vmul(vmul(side, sx), Vv)), splat_bits(scale[2]));

    __m128 src0 = _mm_loadu_ps((const float *)A0);
    __m128 src1 = _mm_loadu_ps((const float *)B0);
    __m128 src2 = _mm_loadu_ps((const float *)C0);
    __m128 basis[2][3] = {{src0, src1, src2}, {A, B, Cc}};
    __m128 nzero = splat_bits(C_NZERO);
    __m128 org0 = splat_bits(origin[0]);
    __m128 org1 = splat_bits(origin[1]);
    __m128 org2 = splat_bits(origin[2]);
    __m128 cur = _mm_setr_ps(u2f(dir[0]), u2f(dir[1]), u2f(dir[2]), 0.f);

    for (int pass = 0; pass < 2; pass++) {
        __m128 Ra = basis[pass][0], Rb = basis[pass][1], Rc = basis[pass][2];
        __m128 nB = vnext(Rb), pB = vprev(Rb), nC = vnext(Rc), pC = vprev(Rc);
        __m128 terms = vsub(vmul(vmul(Ra, nB), pC), vmul(vmul(Ra, pB), nC));
        __m128 xy = _mm_add_ss(terms, _mm_shuffle_ps(terms, terms, 1));
        __m128 hi = _mm_movehl_ps(terms, terms);
        __m128 zw = _mm_add_ss(hi, _mm_shuffle_ps(hi, hi, 1));
        __m128 detv = _mm_add_ss(xy, zw);
        uint32_t db = lane0(detv);
        if (is_zero(db)) {
            *fl = _mm_getcsr();
            return 0;
        }
        __m128 recip = fast_recip_v(db, ftz);
        __m128 rfs = _mm_shuffle_ps(recip, recip, 0);
        __m128 ab_lo = _mm_unpacklo_ps(Ra, Rb);
        __m128 ab_hi = _mm_unpackhi_ps(Ra, Rb);
        __m128 c_lo = _mm_unpacklo_ps(Rc, z0);
        __m128 c_hi = _mm_unpackhi_ps(Rc, z0);
        __m128 X = _mm_movelh_ps(ab_lo, c_lo);
        __m128 Y = _mm_movehl_ps(c_lo, ab_lo);
        __m128 Z = _mm_movelh_ps(ab_hi, c_hi);
        __m128 nX = vnext(X), pX = vprev(X);
        __m128 nY = vnext(Y), pY = vprev(Y);
        __m128 nZ = vnext(Z), pZ = vprev(Z);
        __m128 I = vmul(rfs, vfma(vmul(nY, pZ), vneg(pY), nZ));
        __m128 J = vmul(rfs, vfma(vmul(nZ, pX), vneg(pZ), nX));
        __m128 K = vmul(rfs, vfma(vmul(pY, nX), vneg(pX), nY));
        __m128 bs;
        if (pass == 0) {
            bs = vfma(vfma(vmul(I, nzero), nzero, J), nzero, K);
        } else {
            bs = vfma(vfma(vmul(vneg(I), org0), vneg(J), org1), vneg(K), org2);
        }
        __m128 px = _mm_shuffle_ps(cur, cur, 0);
        __m128 py = _mm_shuffle_ps(cur, cur, 0x55);
        __m128 pz = _mm_shuffle_ps(cur, cur, 0xAA);
        __m128 acc = vmul(I, px);
        acc = vfma(acc, J, py);
        acc = vfma(acc, K, pz);
        cur = vadd(acc, bs);
    }

    if (!ordinary(time) || !ordinary(strength)) {
        /* Geometry is independent of time. Scale it with the scalar contract. */
        *fl = _mm_getcsr();
        step[0] = lane0(cur);
        step[1] = lane0(_mm_shuffle_ps(cur, cur, 1));
        step[2] = lane0(_mm_shuffle_ps(cur, cur, 2));
        return 2;
    }
    __m128 hv = _mm_mul_ss(_mm_castsi128_ps(_mm_cvtsi32_si128((int)strength)), splat_bits(C_HUNDREDTH));
    __m128 sc = _mm_mul_ss(_mm_castsi128_ps(_mm_cvtsi32_si128((int)time)), hv);
    __m128 yv = _mm_shuffle_ps(cur, cur, 1);
    __m128 zv = _mm_shuffle_ps(cur, cur, 2);
    __m128 xv = _mm_mul_ss(sc, cur);
    yv = _mm_mul_ss(sc, yv);
    zv = _mm_mul_ss(sc, zv);
    *fl = _mm_getcsr();
    step[0] = lane0(xv);
    step[1] = lane0(yv);
    step[2] = lane0(zv);
    return 1;
}

static VG_NOINLINE int fast_world(int ftz, uint32_t time, uint32_t strength, const uint32_t dir[3],
                      const uint32_t A0[4], const uint32_t B0[4], const uint32_t C0[4],
                      const uint32_t scale[3], const uint32_t base[3], const uint32_t rate[3],
                      const uint32_t factor[3], const uint32_t origin[3], const uint32_t ks[5],
                      const uint32_t kc[5], const uint32_t P[2], const uint32_t Q[2],
                      const uint32_t U[4], const uint32_t V[4], uint32_t step[3]) {
    if (!fast_screen(time, strength, dir, A0, B0, C0, scale, base, rate, factor, origin, ks, kc))
        return 0;
    unsigned int fl = 0;
    /* Flags are sampled inside the math. FTZ is enabled only while that leaf runs. */
    unsigned int mx = _mm_getcsr();
    _mm_setcsr((mx & ~0x3fu) | (ftz ? 0x8000u : 0u));
    int ok = fast_world_math(ftz, time, strength, dir, A0, B0, C0, scale, base, rate, factor, origin,
                             ks, kc, P, Q, U, V, step, &fl);
    _mm_setcsr(mx);
    if (!ok || (fl & 0x1du)) return 0;
    return ok;
}
#endif

typedef struct { uint64_t a, n; } Span;

static int inputs_alias(int *reason, uint64_t frame, uint64_t out_a, uint64_t module,
                        uint64_t res_a, uint64_t str_a, uint64_t dir_a, const Span *later, int nl) {
    Span early[2];
    early[0].a = module + 0x30u;
    early[0].n = 0x19u;
    early[1].a = res_a;
    early[1].n = 4u;
    if (!span_ok(res_a, 4u) || !span_ok(str_a, 4u) || !span_ok(dir_a, 12u))
        return fail(reason, GRAVITY_RANGE);
    if (overlap(frame, 512u, out_a, 16u)) return fail(reason, GRAVITY_ALIAS);
    for (int i = 0; i < 2; i++) {
        if (!span_ok(early[i].a, early[i].n)) return fail(reason, GRAVITY_RANGE);
        if (overlap(frame, 512u, early[i].a, early[i].n)) return fail(reason, GRAVITY_ALIAS);
    }
    for (int i = 0; i < nl; i++) {
        if (overlap(frame, 512u, later[i].a, later[i].n)) return fail(reason, GRAVITY_ALIAS);
        if (overlap(out_a, 4u, later[i].a, later[i].n)) return fail(reason, GRAVITY_ALIAS);
    }
    return 1;
}

static VG_NOINLINE int local_scalar(int ftz, uint32_t time, uint32_t strength, const uint32_t dir[3],
                        uint32_t step[3]) {
    int bad = 0;
    uint32_t scaled = mul_f(ftz, &bad, strength, C_HUNDREDTH);
    uint32_t scale_f = mul_f(ftz, &bad, time, scaled);
    step[0] = mul_f(ftz, &bad, scale_f, dir[0]);
    step[1] = mul_f(ftz, &bad, scale_f, dir[1]);
    step[2] = mul_f(ftz, &bad, scale_f, dir[2]);
    return !bad;
}

static VG_NOINLINE int scalar_world(int ftz, uint32_t time, uint32_t strength, const uint32_t dir[3],
                        const uint32_t setA[4], const uint32_t setB[4], const uint32_t setC[4],
                        const uint32_t scale[3], const uint32_t base[3], const uint32_t rate[3],
                        const uint32_t factor[3], const uint32_t origin[3], const uint32_t ks[5],
                        const uint32_t kc[5], const uint32_t P[2], const uint32_t Q[2],
                        const uint32_t U[4], const uint32_t V[4], uint32_t step[3]) {
    int bad = 0;
    uint32_t sx, sy, sz, cx, cy, cz;
    trig_axis(ftz, &bad, base[0], factor[0], rate[0], ks, kc, &sx, &cx);
    trig_axis(ftz, &bad, base[1], factor[1], rate[1], ks, kc, &sy, &cy);
    trig_axis(ftz, &bad, base[2], factor[2], rate[2], ks, kc, &sz, &cz);

    uint32_t tilt[4], side[4], A[4], B[4], C[4], tmp[4];
    uint32_t vx[4] = {sy, sy, cy, 0};
    uint32_t vy[4] = {cz, sz, Q[0], Q[1]};
    mul_row(ftz, &bad, vx, vy, tilt);
    side[0] = sz;
    side[1] = cz;
    side[2] = 0;
    side[3] = 0;

    uint32_t axv[4] = {cy, cy, sy, 0};
    uint32_t ayv[4] = {cz, sz, P[0], P[1]};
    mul_row(ftz, &bad, axv, ayv, tmp);
    scale_row(ftz, &bad, tmp, scale[0], A);

    uint32_t us[4], ss[4];
    scale_row(ftz, &bad, tilt, sx, us);
    scale_row(ftz, &bad, side, cx, ss);
    mul_row(ftz, &bad, ss, U, ss);
    for (int i = 0; i < 4; i++) tmp[i] = add_f(ftz, &bad, us[i], ss[i]);
    scale_row(ftz, &bad, tmp, scale[1], B);

    scale_row(ftz, &bad, tilt, cx, us);
    scale_row(ftz, &bad, side, sx, ss);
    mul_row(ftz, &bad, ss, V, ss);
    for (int i = 0; i < 4; i++) tmp[i] = add_f(ftz, &bad, us[i], ss[i]);
    scale_row(ftz, &bad, tmp, scale[2], C);

    uint32_t sI[4], sJ[4], sK[4], sBias[4], rI[4], rJ[4], rK[4], rBias[4];
    inverse_basis(ftz, &bad, setA, setB, setC, 1, origin, sI, sJ, sK, sBias);
    inverse_basis(ftz, &bad, A, B, C, 0, origin, rI, rJ, rK, rBias);

    uint32_t mid[4];
    transform3(ftz, &bad, sI, sJ, sK, sBias, dir[0], dir[1], dir[2], mid);
    transform3(ftz, &bad, rI, rJ, rK, rBias, mid[0], mid[1], mid[2], mid);

    uint32_t scaled = mul_f(ftz, &bad, strength, C_HUNDREDTH);
    uint32_t scale_f = mul_f(ftz, &bad, time, scaled);
    step[0] = mul_f(ftz, &bad, scale_f, mid[0]);
    step[1] = mul_f(ftz, &bad, scale_f, mid[1]);
    step[2] = mul_f(ftz, &bad, scale_f, mid[2]);
    return !bad;
}

static VG_NOINLINE int local_finish(const GravityCall *call, GravityResult *result, int *reason, int ftz,
                        uint32_t resistance, uint32_t strength, const uint32_t dir[3]) {
    int bad = 0;
    int why = GRAVITY_DONE;
    uint32_t air;
    uint32_t time = call->time_bits;
    if (!air_word(ftz, &bad, resistance, time, &air, &why)) return fail(reason, why);
    uint32_t step[3];
    if (!fast_local_steps(ftz, time, strength, dir, step) &&
        !local_scalar(ftz, time, strength, dir, step))
        return fail(reason, GRAVITY_VALUE);
    result->air_multiplier = air;
    result->step[0] = step[0];
    result->step[1] = step[1];
    result->step[2] = step[2];
    *reason = GRAVITY_DONE;
    return 1;
}

static VG_NOINLINE int world_go(const GravityCall *call, GravityResult *result, int *reason, int ftz,
                    uint64_t frame, uint64_t out_a, uint64_t res_a, uint64_t str_a, uint64_t dir_a,
                    uint32_t resistance, uint32_t strength, const uint32_t dir[3]) {
    uint64_t ctx_fields, set_rows, em_fields, origin_v;
    if (!at(call->context, 0x08u, 16u, &ctx_fields)) return fail(reason, GRAVITY_RANGE);
    unsigned char cbuf[16];
    if (!rd(call, ctx_fields, 16u, cbuf)) return fail(reason, GRAVITY_RANGE);
    uint64_t set_a, em_a;
    memcpy(&set_a, cbuf, 8);
    memcpy(&em_a, cbuf + 8, 8);

    if (!at(set_a, 0x70u, 48u, &set_rows)) return fail(reason, GRAVITY_RANGE);
    uint32_t basis[12];
    if (!rd(call, set_rows, 48u, basis)) return fail(reason, GRAVITY_RANGE);
    uint32_t setA[4], setB[4], setC[4];
    memcpy(setA, basis + 0, 16);
    memcpy(setB, basis + 4, 16);
    memcpy(setC, basis + 8, 16);

    if (!at(em_a, 0x530u, 0x24u, &em_fields)) return fail(reason, GRAVITY_RANGE);
    unsigned char eb[0x24];
    if (!rd(call, em_fields, 0x24u, eb)) return fail(reason, GRAVITY_RANGE);
    uint64_t sc_a, ba_a, rt_a;
    uint32_t scale[3], base[3], rate[3], factor[3];
    memcpy(&sc_a, eb + 0x00, 8);
    memcpy(&ba_a, eb + 0x08, 8);
    memcpy(&rt_a, eb + 0x10, 8);
    memcpy(factor, eb + 0x18, 12);

    if (!rd(call, sc_a, 12u, scale)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, ba_a, 12u, base)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, rt_a, 12u, rate)) return fail(reason, GRAVITY_RANGE);

    uint32_t origin[3];
    uint64_t origin_obj;
    if (!rd(call, GRAVITY_ORIGIN_CELL, 8u, &origin_obj)) return fail(reason, GRAVITY_RANGE);
    if (!at(origin_obj, 0x30u, 12u, &origin_v)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, origin_v, 12u, origin)) return fail(reason, GRAVITY_RANGE);

    uint32_t ks[5], kc[5];
    uint64_t sine_p, cosine_p;
    if (!rd(call, GRAVITY_SINE_CELL, 8u, &sine_p)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_COSINE_CELL, 8u, &cosine_p)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, sine_p, 20u, ks)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, cosine_p, 20u, kc)) return fail(reason, GRAVITY_RANGE);

    unsigned char cyc[16], rev[16];
    uint32_t P[2], Q[2], U[4], V[4];
    if (!rd(call, GRAVITY_CYCLE_LOW, 8u, cyc)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_CYCLE_HIGH, 8u, cyc + 8)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_REVERSE_LOW, 8u, rev)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_REVERSE_HIGH, 8u, rev + 8)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_ROTATION_P, 8u, P)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_ROTATION_Q, 8u, Q)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_ROTATION_C, 16u, U)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, GRAVITY_ROTATION_D, 16u, V)) return fail(reason, GRAVITY_RANGE);

    int const_bad = !map_is_ordinary(cyc, k_cycle) || !map_is_ordinary(rev, k_reverse) ||
                    !rot_ordinary(P, Q, U, V);

    Span later[32];
    int nl = 0;
    later[nl].a = str_a;
    later[nl].n = 4;
    nl++;
    later[nl].a = dir_a;
    later[nl].n = 12;
    nl++;
    Span w[24];
    int nw = 0;
#define ADDW(A, N) do { w[nw].a = (A); w[nw].n = (N); nw++; } while (0)
    ADDW(ctx_fields, 16u);
    ADDW(set_rows, 48u);
    ADDW(em_fields, 0x24u);
    ADDW(sc_a, 12u);
    ADDW(ba_a, 12u);
    ADDW(rt_a, 12u);
    ADDW(GRAVITY_ORIGIN_CELL, 8u);
    ADDW(origin_v, 12u);
    ADDW(GRAVITY_SINE_CELL, 8u);
    ADDW(GRAVITY_COSINE_CELL, 8u);
    ADDW(sine_p, 20u);
    ADDW(cosine_p, 20u);
    ADDW(GRAVITY_CYCLE_LOW, 8u);
    ADDW(GRAVITY_CYCLE_HIGH, 8u);
    ADDW(GRAVITY_REVERSE_LOW, 8u);
    ADDW(GRAVITY_REVERSE_HIGH, 8u);
    ADDW(GRAVITY_ROTATION_P, 8u);
    ADDW(GRAVITY_ROTATION_Q, 8u);
    ADDW(GRAVITY_ROTATION_C, 16u);
    ADDW(GRAVITY_ROTATION_D, 16u);
#undef ADDW
    for (int i = 0; i < nw; i++) {
        if (!span_ok(w[i].a, w[i].n)) return fail(reason, GRAVITY_RANGE);
        later[nl++] = w[i];
    }
    if (!inputs_alias(reason, frame, out_a, call->module, res_a, str_a, dir_a, later, nl)) return 0;
    if (const_bad) return fail(reason, GRAVITY_CONSTANT);

    uint32_t time = call->time_bits;
    uint32_t air;
    if (time == C_ONE) {
        air = resistance;
    } else {
        int bad = 0;
        int why = GRAVITY_DONE;
        if (!air_word(ftz, &bad, resistance, time, &air, &why)) return fail(reason, why);
    }

    uint32_t step[3];
    int solved = 0;
#if VG_FAST
    solved = fast_world(ftz, time, strength, dir, setA, setB, setC, scale, base, rate, factor, origin,
                        ks, kc, P, Q, U, V, step);
#endif
    if (solved == 2 && !local_scalar(ftz, time, strength, step, step)) solved = 0;
    if (!solved && !scalar_world(ftz, time, strength, dir, setA, setB, setC, scale, base, rate, factor,
                                 origin, ks, kc, P, Q, U, V, step))
        return fail(reason, GRAVITY_VALUE);

    result->air_multiplier = air;
    result->step[0] = step[0];
    result->step[1] = step[1];
    result->step[2] = step[2];
    *reason = GRAVITY_DONE;
    return 1;
}

int vfx_gravity(const GravityCall *call, GravityResult *result, int *reason) {
    const int ftz = call->flush_to_zero != 0;
    const uint64_t module = call->module;
    const uint64_t stack_top = call->stack_top;

    if (stack_top < 512u) return fail(reason, GRAVITY_RANGE);
    uint64_t frame = stack_top - 512u;
    if (!span_ok(frame, 512u)) return fail(reason, GRAVITY_RANGE);
    if (!call->resolve(frame, 512u)) return fail(reason, GRAVITY_RANGE);
    if (!call->writable(frame, 512u)) return fail(reason, GRAVITY_RANGE);

    if (!span_ok(module, 0xA8u)) return fail(reason, GRAVITY_RANGE);
    uint64_t out_a = module + 0x98u;
    if (!call->writable(out_a, 16u)) return fail(reason, GRAVITY_STORE);

    unsigned char mod[0x19];
    if (!rd(call, module + 0x30u, 0x19u, mod)) return fail(reason, GRAVITY_RANGE);
    uint64_t dir_a, str_a, res_a;
    memcpy(&dir_a, mod + 0x00, 8);
    memcpy(&str_a, mod + 0x08, 8);
    memcpy(&res_a, mod + 0x10, 8);
    unsigned space = mod[0x18];

    uint32_t resistance, strength, dir[3];
    if (!rd(call, res_a, 4u, &resistance)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, str_a, 4u, &strength)) return fail(reason, GRAVITY_RANGE);
    if (!rd(call, dir_a, 12u, dir)) return fail(reason, GRAVITY_RANGE);

    if (space == 1u)
        return world_go(call, result, reason, ftz, frame, out_a, res_a, str_a, dir_a, resistance,
                        strength, dir);

    Span later[2];
    later[0].a = str_a;
    later[0].n = 4u;
    later[1].a = dir_a;
    later[1].n = 12u;
    if (!inputs_alias(reason, frame, out_a, module, res_a, str_a, dir_a, later, 2)) return 0;

    if (call->time_bits == C_ONE) {
        uint32_t step[3];
        if (fast_local_steps(ftz, call->time_bits, strength, dir, step)) {
            result->air_multiplier = resistance;
            result->step[0] = step[0];
            result->step[1] = step[1];
            result->step[2] = step[2];
            *reason = GRAVITY_DONE;
            return 1;
        }
    }
    return local_finish(call, result, reason, ftz, resistance, strength, dir);
}
