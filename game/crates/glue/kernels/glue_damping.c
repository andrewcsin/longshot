/* Cloth damping loop. Bit-exact to SPEC.md; plain mode runs the lanes together. */
#include "glue_damping.h"

#include <immintrin.h>
#include <string.h>

typedef union {
    uint32_t u;
    float f;
} Fu;
typedef union {
    uint64_t u;
    double d;
} Du;

static inline float u2f(uint32_t u) {
    Fu x;
    x.u = u;
    return x.f;
}
static inline uint32_t f2u(float f) {
    Fu x;
    x.f = f;
    return x.u;
}
static inline uint32_t ld32(const void *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static inline void st32(void *p, uint32_t v) { memcpy(p, &v, 4); }

static inline int special(uint32_t u) { return (u & 0x7f800000u) == 0x7f800000u; }
static inline int is_nan(uint32_t u) {
    return special(u) && (u & 0x007fffffu) != 0;
}
static inline int is_snan(uint32_t u) {
    return (u & 0x7fc00000u) == 0x7f800000u && (u & 0x007fffffu) != 0;
}
static inline int is_inf(uint32_t u) { return (u & 0x7fffffffu) == 0x7f800000u; }

static inline uint32_t flush_sub(uint32_t u, int ftz) {
    if (ftz && (u & 0x7f800000u) == 0) return u & 0x80000000u;
    return u;
}

static inline uint32_t nan2(uint32_t a, uint32_t b) {
    if (is_snan(a)) return a | 0x00400000u;
    if (is_snan(b)) return b | 0x00400000u;
    if (is_nan(a)) return a;
    return b;
}

static uint32_t soft_add(uint32_t a, uint32_t b) {
    if (is_nan(a) || is_nan(b)) return nan2(a, b);
    int ai = is_inf(a), bi = is_inf(b);
    if (ai && bi) return ((a ^ b) & 0x80000000u) ? 0x7fc00000u : a;
    if (ai) return a;
    if (bi) return b;
    return 0x7fc00000u;
}

static uint32_t soft_sub(uint32_t a, uint32_t b) {
    if (is_nan(a) || is_nan(b)) return nan2(a, b);
    int ai = is_inf(a), bi = is_inf(b);
    if (ai && bi) return ((a ^ b) & 0x80000000u) ? a : 0x7fc00000u;
    if (ai) return a;
    if (bi) return b ^ 0x80000000u;
    return 0x7fc00000u;
}

static uint32_t soft_mul(uint32_t a, uint32_t b) {
    if (is_nan(a) || is_nan(b)) return nan2(a, b);
    uint32_t sign = (a ^ b) & 0x80000000u;
    int az = (a & 0x7fffffffu) == 0, bz = (b & 0x7fffffffu) == 0;
    int ai = is_inf(a), bi = is_inf(b);
    if ((az && bi) || (bz && ai)) return 0x7fc00000u;
    if (ai || bi) return sign | 0x7f800000u;
    return 0x7fc00000u;
}

static uint32_t soft_div(uint32_t a, uint32_t b) {
    if (is_nan(a) || is_nan(b)) return nan2(a, b);
    uint32_t sign = (a ^ b) & 0x80000000u;
    int az = (a & 0x7fffffffu) == 0, bz = (b & 0x7fffffffu) == 0;
    int ai = is_inf(a), bi = is_inf(b);
    if ((az && bz) || (ai && bi)) return 0x7fc00000u;
    if (bi) return sign;
    if (ai || bz) return sign | 0x7f800000u;
    return 0x7fc00000u;
}

static uint32_t soft_fma(uint32_t c, uint32_t a, uint32_t b) {
    if (is_snan(c)) return c | 0x00400000u;
    if (is_snan(a)) return a | 0x00400000u;
    if (is_snan(b)) return b | 0x00400000u;
    int az = (a & 0x7fffffffu) == 0, bz = (b & 0x7fffffffu) == 0;
    int ai = is_inf(a), bi = is_inf(b);
    if (is_nan(c) && ((ai && bz) || (bi && az))) return 0x7fc00000u;
    if (is_nan(c)) return c;
    if (is_nan(a)) return a;
    if (is_nan(b)) return b;
    if ((ai && bz) || (bi && az)) return 0x7fc00000u;
    uint32_t ps = (a ^ b) & 0x80000000u;
    if (ai || bi) {
        if (is_inf(c)) return ((c & 0x80000000u) != ps) ? 0x7fc00000u : c;
        return ps | 0x7f800000u;
    }
    if (is_inf(c)) return c;
    return 0x7fc00000u;
}

static inline float fadd(float a, float b) {
    return _mm_cvtss_f32(_mm_add_ss(_mm_set_ss(a), _mm_set_ss(b)));
}
static inline float fsub(float a, float b) {
    return _mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(a), _mm_set_ss(b)));
}
static inline float fmul(float a, float b) {
    return _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(a), _mm_set_ss(b)));
}
static inline float fdiv(float a, float b) {
    return _mm_cvtss_f32(_mm_div_ss(_mm_set_ss(a), _mm_set_ss(b)));
}

static inline void two_sum(double a, double b, double *s, double *e) {
    double sum = a + b;
    double v = sum - a;
    *e = (a - (sum - v)) + (b - v);
    *s = sum;
}

/* |s + e| in [2^-126 - 2^-150, 2^-126). s + e is the exact value. */
static int dd_in_class(double s, double e) {
    if (s != s || e != e) return 0;
    if (s < 0.0 || (s == 0.0 && e < 0.0)) {
        s = -s;
        e = -e;
    }
    const double N = 0x1p-126;
    const double LO = N - 0x1p-150;
    if (s < LO || s > N) return 0;
    if (s == N) return e < 0.0;
    if (s == LO && e < 0.0) return 0;
    return 1;
}

static uint32_t round_dd_to_f32(double s, double e) {
    Du us;
    us.d = s;
    uint32_t sign = (uint32_t)(us.u >> 63);
    int ex = (int)((us.u >> 52) & 0x7ff);
    uint64_t frac = us.u & 0xfffffffffffffULL;
    if (ex == 0x7ff) return (sign << 31) | 0x7f800000u;
    if (ex == 0) return f2u((float)(s + e));

    uint64_t sig = frac | (1ULL << 52);
    int exp_unb = ex - 1023;
    int inc = 0, dec = 0;
    if (e != 0.0) {
        if ((e < 0.0) == (sign != 0)) inc = 1;
        else dec = 1;
    }
    if (exp_unb > 127) return (sign << 31) | 0x7f800000u;

    if (exp_unb >= -126) {
        uint32_t top = (uint32_t)(sig >> 29);
        int guard = (int)((sig >> 28) & 1ULL);
        int lower = (sig & ((1ULL << 28) - 1ULL)) != 0;
        int ru;
        if (guard && !lower) ru = inc ? 1 : (dec ? 0 : (int)(top & 1u));
        else ru = (guard && lower) ? 1 : 0;
        if (ru) {
            top += 1u;
            if (top == 0x1000000u) {
                top = 0x800000u;
                exp_unb += 1;
                if (exp_unb > 127) return (sign << 31) | 0x7f800000u;
            }
        }
        return (sign << 31) | ((uint32_t)(exp_unb + 127) << 23) | (top & 0x7fffffu);
    }

    int S = -97 - exp_unb;
    if (S >= 64) {
        if (exp_unb < -150 || (exp_unb == -150 && frac == 0 && !inc)) return sign << 31;
        if (exp_unb == -150) return (sign << 31) | 1u;
        return sign << 31;
    }
    if (S < 0) S = 0;
    uint32_t m = (uint32_t)(sig >> S);
    int guard = 0, lower = 0;
    if (S > 0) {
        guard = (int)((sig >> (S - 1)) & 1ULL);
        if (S > 1 && (sig & ((1ULL << (S - 1)) - 1ULL))) lower = 1;
    }
    int ru;
    if (guard && !lower) ru = inc ? 1 : (dec ? 0 : (int)(m & 1u));
    else ru = (guard && lower) ? 1 : 0;
    if (ru) {
        m += 1u;
        if (m >= 0x800000u) return (sign << 31) | 0x00800000u;
    }
    if (m == 0) return sign << 31;
    return (sign << 31) | (m & 0x7fffffu);
}

static int prod_in_class(uint32_t a, uint32_t b) {
    uint32_t ea = (a >> 23) & 255u;
    uint32_t eb = (b >> 23) & 255u;
    if ((ea - 1u) >= 126u || (eb - 1u) >= 126u) return 0;
    uint32_t sm = ea + eb;
    if (sm != 126u && sm != 127u) return 0;
    double p = (double)u2f(a) * (double)u2f(b);
    return dd_in_class(p, 0.0);
}

static uint32_t hadd(uint32_t a, uint32_t b, int ftz) {
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (special(a) || special(b)) return soft_add(a, b);
    return flush_sub(f2u(fadd(u2f(a), u2f(b))), ftz);
}
static uint32_t hsub(uint32_t a, uint32_t b, int ftz) {
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (special(a) || special(b)) return soft_sub(a, b);
    return flush_sub(f2u(fsub(u2f(a), u2f(b))), ftz);
}
static uint32_t hmul(uint32_t a, uint32_t b, int ftz, int *bad) {
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (ftz && prod_in_class(a, b)) *bad = 1;
    if (special(a) || special(b)) return soft_mul(a, b);
    return flush_sub(f2u(fmul(u2f(a), u2f(b))), ftz);
}
static uint32_t hdiv(uint32_t a, uint32_t b, int ftz) {
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (special(a) || special(b) || (b & 0x7fffffffu) == 0) return soft_div(a, b);
    return flush_sub(f2u(fdiv(u2f(a), u2f(b))), ftz);
}
static uint32_t hfma(uint32_t c, uint32_t a, uint32_t b, int ftz, int *bad) {
    c = flush_sub(c, ftz);
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (special(c) || special(a) || special(b)) return soft_fma(c, a, b);
    double s, e;
    two_sum((double)u2f(a) * (double)u2f(b), (double)u2f(c), &s, &e);
    if (ftz && dd_in_class(s, e)) *bad = 1;
    return flush_sub(round_dd_to_f32(s, e), ftz);
}
static uint32_t hmax(uint32_t a, uint32_t b, int ftz) {
    a = flush_sub(a, ftz);
    b = flush_sub(b, ftz);
    if (is_nan(a) || is_nan(b)) return nan2(a, b);
    if ((a & 0x7fffffffu) == 0 && (b & 0x7fffffffu) == 0)
        return (a & b & 0x80000000u) ? 0x80000000u : 0u;
    float fa = u2f(a), fb = u2f(b);
    if (fa > fb) return a;
    if (fb > fa) return b;
    return a;
}

static int w_is_zero(uint32_t w, int ftz) {
    if ((w & 0x7fffffffu) == 0) return 1;
    if (ftz && (w & 0x7f800000u) == 0) return 1;
    return 0;
}

enum { EV_OK = 0, EV_STOP = 1, EV_NARROW = 2 };

typedef struct {
    uint32_t ax, ay, az, inv, ns, floorv, d, nd;
    uint32_t k, Px, Py, Pz, Dx, Dy, Dz, Gx, Gy, Gz;
    uint32_t ga0, gb0;
    int blend, ftz, moves;
} Ctx;

static int eval_particle(Ctx *c, int first, unsigned char *vel, const unsigned char *wgt,
                         const unsigned char *pos, const unsigned char *prv) {
    uint32_t w = ld32(wgt);
    if (!first && w_is_zero(w, c->ftz)) return EV_OK;

    uint32_t X = hadd(c->ax, ld32(pos), c->ftz);
    uint32_t Y = hadd(c->ay, ld32(pos + 4), c->ftz);
    uint32_t Z = hadd(c->az, ld32(pos + 8), c->ftz);

    int bad = 0;
    uint32_t ga, gb;
    if (!c->blend) {
        ga = c->ga0;
        gb = c->gb0;
    } else {
        uint32_t m = hmax(ld32(wgt + 8), c->floorv, c->ftz);
        uint32_t ey = hsub(c->Py, Y, c->ftz);
        uint32_t exb = hsub(c->Px, X, c->ftz);
        uint32_t ez = hsub(c->Pz, Z, c->ftz);
        uint32_t s = hmul(ey, c->Dy, c->ftz, &bad);
        uint32_t s1 = hfma(s, c->Dx, exb, c->ftz, &bad);
        uint32_t s2 = hfma(s1, c->Dz, ez, c->ftz, &bad);
        uint32_t r = hdiv(hadd(m, s2, c->ftz), hadd(m, m, c->ftz), c->ftz);
        float rf = u2f(r);
        uint32_t t = (rf < 0.0f) ? 0u : ((rf > 1.0f) ? 0x3f800000u : r);
        ga = hsub(0x3f800000u, c->k, c->ftz);
        gb = hfma(0x3f800000u, c->ns, t, c->ftz, &bad);
    }
    if (first && c->blend) {
        c->ga0 = ga;
        c->gb0 = gb;
    }
    if (!first && (ga != c->ga0 || gb != c->gb0)) return EV_STOP;
    if (bad) return first ? EV_NARROW : EV_STOP;
    if (!c->moves) return EV_OK;

    uint32_t QX = hadd(c->ax, ld32(prv), c->ftz);
    uint32_t QZ = hadd(c->az, ld32(prv + 8), c->ftz);
    uint32_t QY = hadd(c->ay, ld32(prv + 4), c->ftz);
    uint32_t ex = hsub(X, QX, c->ftz);
    uint32_t ey = hsub(Y, QY, c->ftz);
    uint32_t ez = hsub(Z, QZ, c->ftz);
    uint32_t ux = hmul(c->d, hmul(c->inv, ex, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);
    uint32_t uy = hmul(c->d, hmul(c->inv, ey, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);
    uint32_t uz = hmul(c->d, hmul(c->inv, ez, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);

    uint32_t v0 = ld32(vel), v1 = ld32(vel + 4), v2 = ld32(vel + 8), v3 = ld32(vel + 12);
    uint32_t r0 = hadd(v0, hmul(v0, c->nd, c->ftz, &bad), c->ftz);
    uint32_t r1 = hadd(v1, hmul(v1, c->nd, c->ftz, &bad), c->ftz);
    uint32_t r2 = hadd(v2, hmul(v2, c->nd, c->ftz, &bad), c->ftz);
    uint32_t r3 = hadd(v3, hmul(v3, c->nd, c->ftz, &bad), c->ftz);

    r0 = hadd(r0, hmul(c->inv, hmul(w, ux, c->ftz, &bad), c->ftz, &bad), c->ftz);
    r1 = hadd(r1, hmul(c->inv, hmul(w, uy, c->ftz, &bad), c->ftz, &bad), c->ftz);
    r2 = hadd(r2, hmul(c->inv, hmul(w, uz, c->ftz, &bad), c->ftz, &bad), c->ftz);
    r3 = hadd(r3, 0, c->ftz);

    uint32_t hx = hmul(c->d, hmul(c->Gx, w, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);
    uint32_t hy = hmul(c->d, hmul(c->Gy, w, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);
    uint32_t hz = hmul(c->d, hmul(c->Gz, w, c->ftz, &bad) ^ 0x80000000u, c->ftz, &bad);
    r0 = hadd(r0, hx, c->ftz);
    r1 = hadd(r1, hy, c->ftz);
    r2 = hadd(r2, hz, c->ftz);
    r3 = hadd(r3, 0, c->ftz);

    if (bad) return first ? EV_NARROW : EV_STOP;
    st32(vel, r0);
    st32(vel + 4, r1);
    st32(vel + 8, r2);
    st32(vel + 12, r3);
    return EV_OK;
}

static inline int rbig(uint32_t r) { return ((r >> 23) & 255u) > 1u; }

static inline void dump4(__m128 v, uint32_t o[4]) {
    _mm_storeu_si128((__m128i *)o, _mm_castps_si128(v));
}

static inline int tiny3(__m128 v, __m128i absmsk, __m128i lim, __m128i lane3big) {
    __m128i ai = _mm_or_si128(_mm_and_si128(_mm_castps_si128(v), absmsk), lane3big);
    return _mm_movemask_epi8(_mm_cmpgt_epi32(ai, lim)) != 0xFFFF;
}
static inline int tiny4(__m128 v, __m128i absmsk, __m128i lim) {
    __m128i ai = _mm_and_si128(_mm_castps_si128(v), absmsk);
    return _mm_movemask_epi8(_mm_cmpgt_epi32(ai, lim)) != 0xFFFF;
}
static inline int any_nan4(__m128 v, __m128i absmsk, __m128i inflim) {
    __m128i ai = _mm_and_si128(_mm_castps_si128(v), absmsk);
    return _mm_movemask_epi8(_mm_cmpgt_epi32(ai, inflim)) != 0;
}

static int class3(uint32_t a0, uint32_t b0, uint32_t r0, uint32_t a1, uint32_t b1, uint32_t r1,
                  uint32_t a2, uint32_t b2, uint32_t r2) {
    if (!rbig(r0) && prod_in_class(a0, b0)) return 1;
    if (!rbig(r1) && prod_in_class(a1, b1)) return 1;
    if (!rbig(r2) && prod_in_class(a2, b2)) return 1;
    return 0;
}

static int plain_sse(Ctx *c, unsigned char *vel, const unsigned char *wgt, const unsigned char *pos,
                     const unsigned char *prv, uint32_t count, uint32_t *processed) {
    const int ftz = c->ftz;
    const __m128 vA = _mm_set_ps(0.0f, u2f(c->az), u2f(c->ay), u2f(c->ax));
    const __m128 vInv = _mm_set1_ps(u2f(c->inv));
    const __m128 vD = _mm_set1_ps(u2f(c->d));
    const __m128 vNd = _mm_set1_ps(u2f(c->nd));
    const __m128 vG = _mm_set_ps(0.0f, u2f(c->Gz), u2f(c->Gy), u2f(c->Gx));
    const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000));
    const __m128 xyz = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
    const __m128i absmsk = _mm_set1_epi32(0x7fffffff);
    const __m128i lim = _mm_set1_epi32(0x00ffffff);
    const __m128i inflim = _mm_set1_epi32(0x7f800000);
    const __m128i lane3big = _mm_set_epi32(0x3f800000, 0, 0, 0);

    for (uint32_t i = 0; i < count; i++) {
        uint32_t wb = ld32(wgt);
        if (i > 0 && w_is_zero(wb, ftz)) {
            vel += 16;
            wgt += 16;
            pos += 16;
            prv += 16;
            continue;
        }
        __m128 P = _mm_and_ps(_mm_loadu_ps((const float *)pos), xyz);
        __m128 Q = _mm_and_ps(_mm_loadu_ps((const float *)prv), xyz);
        __m128 X = _mm_add_ps(vA, P);
        __m128 Qw = _mm_add_ps(vA, Q);
        __m128 E = _mm_sub_ps(X, Qw);
        __m128 invE = _mm_mul_ps(vInv, E);
        __m128 nE = _mm_xor_ps(invE, sign);
        __m128 U = _mm_mul_ps(vD, nE);
        __m128 V = _mm_loadu_ps((const float *)vel);
        __m128 pV = _mm_mul_ps(V, vNd);
        __m128 R = _mm_add_ps(V, pV);
        __m128 vw = _mm_set1_ps(u2f(wb));
        __m128 wU = _mm_mul_ps(vw, U);
        __m128 Cw = _mm_mul_ps(vInv, wU);
        R = _mm_add_ps(R, _mm_and_ps(Cw, xyz));
        __m128 Gw = _mm_mul_ps(vG, vw);
        __m128 nG = _mm_xor_ps(Gw, sign);
        __m128 Hw = _mm_mul_ps(vD, nG);
        R = _mm_add_ps(R, _mm_and_ps(Hw, xyz));

        int bad = 0;
        if (ftz) {
            uint32_t t0[4], t1[4];
            if (tiny3(invE, absmsk, lim, lane3big)) {
                dump4(E, t0);
                dump4(invE, t1);
                bad |= class3(c->inv, t0[0], t1[0], c->inv, t0[1], t1[1], c->inv, t0[2], t1[2]);
            }
            if (tiny3(U, absmsk, lim, lane3big)) {
                dump4(nE, t0);
                dump4(U, t1);
                bad |= class3(c->d, t0[0], t1[0], c->d, t0[1], t1[1], c->d, t0[2], t1[2]);
            }
            if (tiny4(pV, absmsk, lim)) {
                dump4(V, t0);
                dump4(pV, t1);
                if ((!rbig(t1[0]) && prod_in_class(t0[0], c->nd)) ||
                    (!rbig(t1[1]) && prod_in_class(t0[1], c->nd)) ||
                    (!rbig(t1[2]) && prod_in_class(t0[2], c->nd)) ||
                    (!rbig(t1[3]) && prod_in_class(t0[3], c->nd)))
                    bad = 1;
            }
            if (tiny3(wU, absmsk, lim, lane3big)) {
                dump4(U, t0);
                dump4(wU, t1);
                bad |= class3(wb, t0[0], t1[0], wb, t0[1], t1[1], wb, t0[2], t1[2]);
            }
            if (tiny3(Cw, absmsk, lim, lane3big)) {
                dump4(wU, t0);
                dump4(Cw, t1);
                bad |= class3(c->inv, t0[0], t1[0], c->inv, t0[1], t1[1], c->inv, t0[2], t1[2]);
            }
            if (tiny3(Gw, absmsk, lim, lane3big)) {
                dump4(Gw, t1);
                bad |= class3(c->Gx, wb, t1[0], c->Gy, wb, t1[1], c->Gz, wb, t1[2]);
            }
            if (tiny3(Hw, absmsk, lim, lane3big)) {
                dump4(nG, t0);
                dump4(Hw, t1);
                bad |= class3(c->d, t0[0], t1[0], c->d, t0[1], t1[1], c->d, t0[2], t1[2]);
            }
        }
        if (bad) {
            if (i == 0) return GLUE_DAMPING_NARROW;
            *processed = i;
            return GLUE_DAMPING_DONE;
        }
        if (any_nan4(R, absmsk, inflim)) {
            int rc = eval_particle(c, i == 0, vel, wgt, pos, prv);
            if (rc == EV_NARROW) return GLUE_DAMPING_NARROW;
            if (rc == EV_STOP) {
                *processed = i;
                return GLUE_DAMPING_DONE;
            }
        } else {
            _mm_storeu_ps((float *)vel, R);
        }
        vel += 16;
        wgt += 16;
        pos += 16;
        prv += 16;
    }
    *processed = count;
    return GLUE_DAMPING_DONE;
}

static int general_loop(Ctx *c, unsigned char *vel, const unsigned char *wgt, const unsigned char *pos,
                        const unsigned char *prv, uint32_t count, uint32_t *processed) {
    for (uint32_t i = 0; i < count; i++) {
        int rc = eval_particle(c, i == 0, vel, wgt, pos, prv);
        if (rc == EV_NARROW) return GLUE_DAMPING_NARROW;
        if (rc == EV_STOP) {
            *processed = i;
            return GLUE_DAMPING_DONE;
        }
        vel += 16;
        wgt += 16;
        pos += 16;
        prv += 16;
    }
    *processed = count;
    return GLUE_DAMPING_DONE;
}

static int span_wraps(uint64_t a, uint64_t n) { return n > ~a; }

static int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
    return a < b + bn && b < a + an;
}

static int overlap_stack(uint64_t a, uint64_t an, uint64_t stack) {
    uint64_t slo = stack - 4096ull;
    uint64_t shi = stack + 400ull;
    if (slo < shi) return a < shi && slo < a + an;
    return (a + an > slo) || (a < shi);
}

static int execute(const GlueDampingCall *call, uint32_t *processed, unsigned char *vel,
                   const unsigned char *wgt, const unsigned char *pos, const unsigned char *prv,
                   const unsigned char *set) {
    Ctx c;
    c.ftz = call->flush_to_zero != 0;
    c.blend = call->blend != 0;
    c.ax = call->anchor[0];
    c.ay = call->anchor[1];
    c.az = call->anchor[2];
    c.inv = call->inv_step;
    c.ns = call->neg_strength;
    c.floorv = call->radius_floor;
    c.k = ld32(set);
    c.Px = ld32(set + 4);
    c.Py = ld32(set + 8);
    c.Pz = ld32(set + 12);
    c.Dx = ld32(set + 16);
    c.Dy = ld32(set + 20);
    c.Dz = ld32(set + 24);
    c.Gx = ld32(set + 40);
    c.Gy = ld32(set + 44);
    c.Gz = ld32(set + 48);

    int bad = 0;
    c.ga0 = hsub(0x3f800000u, c.k, c.ftz);
    c.gb0 = hfma(0x3f800000u, c.ns, 0u, c.ftz, &bad);
    c.d = hfma(0x3f800000u, call->power_a ^ 0x80000000u, call->power_b, c.ftz, &bad);
    c.nd = c.d ^ 0x80000000u;
    c.moves = u2f(c.d) > u2f(0x34000000u);
    if (bad) return GLUE_DAMPING_NARROW;

    if (!c.blend && !c.moves) {
        *processed = call->count;
        return GLUE_DAMPING_DONE;
    }
    if (!c.blend) return plain_sse(&c, vel, wgt, pos, prv, call->count, processed);
    return general_loop(&c, vel, wgt, pos, prv, call->count, processed);
}

int glue_damping(const GlueDampingCall *call, uint32_t *processed) {
    uint32_t count = call->count;
    if (count == 0 || count > 0x7fffffffu) return GLUE_DAMPING_COUNT;

    uint64_t n = (uint64_t)count << 4;
    uint64_t va = call->velocity, wa = call->weight, pa = call->position, qa = call->previous;
    if (span_wraps(va, n) || span_wraps(wa, n) || span_wraps(pa, n) || span_wraps(qa, n))
        return GLUE_DAMPING_RANGE;
    if (call->settings > ~28ull) return GLUE_DAMPING_RANGE;
    uint64_t sa = call->settings + 28ull;
    if (span_wraps(sa, 52)) return GLUE_DAMPING_RANGE;

    const void *wptr = call->read(wa, n);
    const void *pptr = call->read(pa, n);
    const void *qptr = call->read(qa, n);
    const void *sptr = call->read(sa, 52);
    void *vptr = call->write(va, n);
    if (!wptr || !pptr || !qptr || !sptr || !vptr) return GLUE_DAMPING_RANGE;

    if (overlap(va, n, wa, n) || overlap(va, n, pa, n) || overlap(va, n, qa, n) || overlap(va, n, sa, 52))
        return GLUE_DAMPING_ALIAS;
    uint64_t stack = call->stack;
    if (overlap_stack(va, n, stack) || overlap_stack(wa, n, stack) || overlap_stack(pa, n, stack) ||
        overlap_stack(qa, n, stack) || overlap_stack(sa, 52, stack))
        return GLUE_DAMPING_ALIAS;

    unsigned mx = 0;
    int setmx = 0;
    if (call->flush_to_zero) {
        mx = _mm_getcsr();
        _mm_setcsr(mx | 0x8040u);
        setmx = 1;
    }
    int rc = execute(call, processed, (unsigned char *)vptr, (const unsigned char *)wptr,
                     (const unsigned char *)pptr, (const unsigned char *)qptr, (const unsigned char *)sptr);
    if (setmx) _mm_setcsr(mx);
    return rc;
}
