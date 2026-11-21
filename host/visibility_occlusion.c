/* (longshot) The game's occlusion depth grid built natively, bit for bit: see visibility_occlusion.h.

   The game's operations in the game's order: every Arm FMADD / FMSUB / FNMADD / FNMSUB is one fused multiply-add here
   (fmaf, which the build turns into the x86 FMA instruction: without one the build declines), every FADD, FSUB, FMUL,
   FDIV, FSQRT one IEEE operation, every FCMP + FCSEL pair the same comparison and choice, FMINNM / FMAXNM with Arm's
   rule for zeros, FCVTZS a truncation, SCVTF a rounded conversion, SDIV Arm's (0 for a zero divisor).

   The class (outside it the routine declines and puts every byte it wrote back): every operand of a float operation is
   zero or a normal finite number; every result is finite and either above the smallest normal in magnitude (strictly:
   Arm decides tininess before rounding) or an exact zero (a sum, any; a product or quotient, of a zero; a fused
   multiply-add, when the product is exactly the addend's negative); no division by zero, no square root of a negative,
   no conversion out of the 32-bit range. Then the host's IEEE single and double precision give Arm's bits, the guest's
   flush-to-zero changes nothing, and the only flag the game raises is IXC, which the caller found set (RECOMP_FPX_OPEN).
   The class is checked as the values are made; a failure sets a flag, and the flag is tested before every store, every
   loop and every conversion, so nothing outside the class is ever written or steers a loop.

   Memory: every region the routine writes (the object's own block, the depth grid, the tiles, the occluder bounds, the
   four plane-record arrays) is copied aside first and put back on a decline; they must not overlap each other or the
   blocks the routine reads (the source block, the heights and their flags, the level table, the image's constants), so
   the game's reloads after its own stores read what this code read once. */
#include "visibility_occlusion.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#ifdef __FAST_MATH__
#error "visibility_occlusion.c needs IEEE float: no -ffast-math"
#endif
#if defined(__FMA__) || defined(__aarch64__)
#define VIS_HAVE_FMA 1
#define VIS_FMA_OK 1
#else
#define VIS_FMA_OK 0   /* (every call declined: the build has no fused multiply-add instruction) */
#endif

/* ---- memory ---- */
static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint16_t ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline float ldf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static inline double ldd(const uint8_t *p) { double v; memcpy(&v, p, 8); return v; }
static inline void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void st64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void st16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void stf(uint8_t *p, float v) { memcpy(p, &v, 4); }
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline uint64_t dbits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* Furthest end of a nine-byte store STARTING on each guest page. Keeping the start
   matters: the lifted bitmap test also admits the tail on the next page. */
static inline void tile_written(uint16_t *ends, uint64_t at) {
    const uint16_t end = (uint16_t)((at & 0xfff) + 9);
    if (ends[at >> 12] < end) ends[at >> 12] = end;
}

/* ---- the class, single precision ---- */
static inline unsigned in_ok(float a) {   /* zero, or normal and finite */
    const uint32_t u = fbits(a) & 0x7fffffffu;
    return u == 0 || (u >= 0x00800000u && u < 0x7f800000u);
}
static inline unsigned big_ok(float r) {   /* finite and strictly above the smallest normal */
    const uint32_t u = fbits(r) & 0x7fffffffu;
    return u > 0x00800000u && u < 0x7f800000u;
}
static inline unsigned sum_ok(float r) {   /* a sum: zero (exact), or not tiny, and finite */
    const uint32_t u = fbits(r) & 0x7fffffffu;
    return u == 0 || (u >= 0x00800000u && u < 0x7f800000u);
}
static inline float f_add(unsigned *bad, float a, float b) {
    const float r = a + b;
    *bad |= !(in_ok(a) & in_ok(b) & sum_ok(r));
    return r;
}
static inline float f_sub(unsigned *bad, float a, float b) {
    const float r = a - b;
    *bad |= !(in_ok(a) & in_ok(b) & sum_ok(r));
    return r;
}
static inline float f_mul(unsigned *bad, float a, float b) {
    const float r = a * b;
    *bad |= !(in_ok(a) & in_ok(b) & (big_ok(r) | ((fbits(r) << 1) == 0 && (a == 0.0f || b == 0.0f))));
    return r;
}
/* Arm FMADD d = a + n*m, one rounding */
static inline float f_fma(unsigned *bad, float n, float m, float a) {
#ifdef VIS_HAVE_FMA
    const float r = __builtin_fmaf(n, m, a);
#else
    const float r = 0.0f;
    *bad = 1;
#endif
    *bad |= !(in_ok(n) & in_ok(m) & in_ok(a) & (big_ok(r) | ((fbits(r) << 1) == 0 && (double)n * (double)m == -(double)a)));
    return r;
}
#define FMSUB(bad, n, m, a) f_fma((bad), -(n), (m), (a))                 /* a - n*m */
#define FNMADD(bad, n, m, a) f_fma((bad), -(n), (m), -(a))               /* -a - n*m */
#define FNMSUB(bad, n, m, a) f_fma((bad), (n), (m), -(a))                /* n*m - a */
static inline float f_div(unsigned *bad, float a, float b) {
    const float r = a / b;
    *bad |= !(in_ok(a) & in_ok(b) & (b != 0.0f) & (big_ok(r) | ((fbits(r) << 1) == 0 && a == 0.0f)));
    return r;
}
static inline float f_sqrt(unsigned *bad, float a) {
    *bad |= !(in_ok(a) & !(a < 0.0f));
    return __builtin_sqrtf(a);
}
static inline void f_cmp(unsigned *bad, float a, float b) { *bad |= !(in_ok(a) & in_ok(b)); }
/* FCMP a, b + FCSEL: (a > b) ? x : y and (a < b) ? x : y, the operands in class */
static inline float sel_gt(unsigned *bad, float a, float b, float x, float y) { f_cmp(bad, a, b); return a > b ? x : y; }
static inline float sel_mi(unsigned *bad, float a, float b, float x, float y) { f_cmp(bad, a, b); return a < b ? x : y; }
/* the running minimum and maximum the game keeps: acc = (acc > v) ? v : acc, acc = (acc < v) ? v : acc */
static inline float acc_min(unsigned *bad, float acc, float v) { return sel_gt(bad, acc, v, v, acc); }
static inline float acc_max(unsigned *bad, float acc, float v) { return sel_mi(bad, acc, v, v, acc); }
static inline float f_minnm(unsigned *bad, float a, float b) {
    *bad |= !(in_ok(a) & in_ok(b));
    return a < b ? a : b < a ? b : bitsf(fbits(a) | fbits(b));   /* (equal: -0 wins) */
}
static inline float f_maxnm(unsigned *bad, float a, float b) {
    *bad |= !(in_ok(a) & in_ok(b));
    return a > b ? a : b > a ? b : bitsf(fbits(a) & fbits(b));   /* (equal: +0 wins) */
}
static inline int32_t f_cvtzs(unsigned *bad, float a) {
    const unsigned ok = in_ok(a) & (a >= -2147483648.0f) & (a < 2147483648.0f);
    *bad |= !ok;
    return ok ? (int32_t)a : 0;
}
static inline int32_t sdiv32(int32_t a, int32_t b) {   /* Arm SDIV */
    if (b == 0) return 0;
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}

/* ---- the class, double precision (the game's logf) ---- */
static inline unsigned in_okd(double a) {
    const uint64_t e = (dbits(a) >> 52) & 0x7ff;
    return (dbits(a) << 1) == 0 || (e != 0 && e != 0x7ff);
}
static inline unsigned big_okd(double r) {
    const uint64_t u = dbits(r) & 0x7fffffffffffffffull;
    return u > 0x0010000000000000ull && u < 0x7ff0000000000000ull;
}
/* a fused n*m + a that came out zero is an exact zero when the exact value's grain is no finer than the smallest
   subnormal: n*m is a multiple of 2^(en+em-104), a of 2^(ea-52) (en: n's exponent), so a nonzero exact value is at least
   that grain in magnitude and could not round to zero (logf's z*invc - 1 on its table's centres) */
static inline unsigned d_zero_exact(double n, double m, double a) {
    if (n == 0.0 || m == 0.0) return a == 0.0;
    const int en = (int)((dbits(n) >> 52) & 0x7ff) - 1023, em = (int)((dbits(m) >> 52) & 0x7ff) - 1023;
    const int ea = (int)((dbits(a) >> 52) & 0x7ff) - 1023;
    return en + em - 104 >= -1074 && (a == 0.0 || ea - 52 >= -1074);
}
static inline double d_fma(unsigned *bad, double n, double m, double a) {
#ifdef VIS_HAVE_FMA
    const double r = __builtin_fma(n, m, a);
#else
    const double r = 0.0;
    *bad = 1;
#endif
    *bad |= !(in_okd(n) & in_okd(m) & in_okd(a) & (big_okd(r) | ((dbits(r) << 1) == 0 && d_zero_exact(n, m, a))));
    return r;
}
static inline double d_mul(unsigned *bad, double a, double b) {
    const double r = a * b;
    *bad |= !(in_okd(a) & in_okd(b) & (big_okd(r) | ((dbits(r) << 1) == 0 && (a == 0.0 || b == 0.0))));
    return r;
}
static inline double d_add(unsigned *bad, double a, double b) {
    const double r = a + b;
    const uint64_t u = dbits(r) & 0x7fffffffffffffffull;
    *bad |= !(in_okd(a) & in_okd(b) & (u == 0 || (u >= 0x0010000000000000ull && u < 0x7ff0000000000000ull)));
    return r;
}

/* the game's logf (0x85750910, reached through 0x83c61db0): optimized-routines' logf on its own table at 0x85c7e6a0
   (16 pairs invc, logc, then ln2, A0, A1, A2 as the game reads them). Only the normal positive path; 1.0 gives +0 */
static float game_logf(unsigned *bad, float x, const uint8_t *tab) {
    const uint32_t ix = fbits(x);
    if (ix == 0x3f800000u) return 0.0f;
    if (ix + 0x80800000u < 0x81000000u) {   /* (zero, subnormal, negative, infinity, NaN: the game's other paths) */
        *bad = 1;
        return 0.0f;
    }
    const uint32_t tmp = ix + 0xc0cd0000u;   /* ix - 0x3f330000 */
    const uint32_t i = (tmp >> 19) & 15;
    const int32_t k = (int32_t)tmp >> 23;
    const float z = bitsf(ix - (tmp & 0xff800000u));
    const double invc = ldd(tab + 16 * i), logc = ldd(tab + 16 * i + 8);
    const double r = d_fma(bad, (double)z, invc, -1.0);
    const double y0 = d_fma(bad, (double)k, ldd(tab + 0x100), logc);
    double p = d_fma(bad, ldd(tab + 0x110), r, ldd(tab + 0x118));
    const double r2 = d_mul(bad, r, r);
    double y = d_add(bad, y0, r);
    p = d_fma(bad, ldd(tab + 0x108), r2, p);
    y = d_fma(bad, p, r2, y);
    /* FCVT s0, d0: the double is the exact value; tiny before rounding below 2^-126 */
    const float out = (float)y;
    *bad |= !((dbits(y) << 1) == 0 || (fabs(y) >= 0x1p-126 && (fbits(out) & 0x7f800000u) != 0x7f800000u));
    return out;
}

/* ---- f_80823e00: the plane records of a strip set ----
   R (O+0x4f0 or O+0x5a0): [R] / [R+8] the first records' room and array, [R+0x10] / [R+0x18] the second's, [R+0x20] /
   [R+0x24] the counts n and m; P (O+0x10 or O+0x280): the corner points and values it reads. t0 is s0 (0.0 both
   times). Each record is 48 bytes: a point, a point, a unit normal and its distance, a unit normal and its distance */
#define EPS_BITS 0x29cccccdu
/* |(a, b, c)| as the game sums it: b*b, then + a*a, then + c*c (fused), then the square root */
static float strip_len(unsigned *bad, float a, float b, float c) {
    float s = f_mul(bad, b, b);
    s = f_fma(bad, a, a, s);
    s = f_fma(bad, c, c, s);
    return f_sqrt(bad, s);
}

static void planes_80823e00(unsigned *bad, uint8_t *R, const uint8_t *P, uint8_t *rec1, uint8_t *rec2, const uint8_t *logtab) {
    const float eps = bitsf(EPS_BITS), one = 1.0f, zero = 0.0f, t0 = 0.0f;
    const int32_t n = (int32_t)ld32(R + 0x20), m0 = (int32_t)ld32(R + 0x24);
    int32_t m = m0;
    if (n >= 1) {
        const float nf = (float)n;
        const float step = f_div(bad, one, nf);
        const float off = f_mul(bad, t0, step);
        float s6 = step, s7 = 0.0f;
        for (int64_t i = 0; !*bad && i < (int64_t)(int32_t)ld32(R + 0x20); i++) {
            const float t = f_add(bad, off, s7);
            const float p4c = ldf(P + 0x4c), p54 = ldf(P + 0x54), p58 = ldf(P + 0x58), p7c = ldf(P + 0x7c);
            const float p84 = ldf(P + 0x84), p88 = ldf(P + 0x88), p8c = ldf(P + 0x8c), p90 = ldf(P + 0x90);
            float s17 = f_sub(bad, p58, p4c);
            const float s28 = f_sub(bad, p88, p7c), s30 = f_sub(bad, p90, p84);
            const float s7b = f_add(bad, p4c, s17);
            s17 = f_fma(bad, s17, zero, p4c);
            const float p5c = ldf(P + 0x5c), p60 = ldf(P + 0x60);
            float s20 = f_fma(bad, s28, zero, p7c);
            const float s26 = f_fma(bad, s30, t, p84);
            float s9 = f_sub(bad, s17, s20);
            s20 = f_sub(bad, s7b, s20);
            const float s24 = f_sub(bad, p60, p54), s29 = f_sub(bad, p5c, p8c);
            const float s18 = f_fma(bad, s24, t, p54);
            float s22 = -f_mul(bad, s20, s29);
            const float s31 = f_fma(bad, s9, s29, s22);
            float s21 = f_sub(bad, s18, s26);
            s22 = -f_mul(bad, s29, s21);
            const float s8 = f_fma(bad, s29, s21, s22);
            s22 = -f_mul(bad, s21, s9);
            s9 = f_fma(bad, s21, s20, s22);
            const float len = strip_len(bad, s31, s8, s9);   /* (s8*s8 + s31*s31 + s9*s9) */
            float nx = 0.0f, ny = 0.0f, nz = 0.0f;           /* (s20, s22, s21) */
            f_cmp(bad, len, eps);
            if (!(len <= eps)) {
                const float inv = f_div(bad, one, len);
                nx = f_mul(bad, s31, inv), ny = f_mul(bad, s8, inv), nz = f_mul(bad, s9, inv);
            }
            float t1 = f_sub(bad, s6, off);
            t1 = f_sub(bad, t1, t);
            t1 = f_add(bad, t, t1);
            const float s19 = f_fma(bad, s24, t1, p54);
            const float s27 = f_fma(bad, s30, t1, p84);
            float s23 = f_add(bad, p7c, s28);
            const float s24n = -s29;
            const float s31b = f_sub(bad, s17, s23), s30b = f_sub(bad, s7b, s23), s28b = f_sub(bad, s19, s27);
            s23 = -f_mul(bad, s31b, s29);
            s23 = f_fma(bad, s30b, s29, s23);
            float s24b = f_mul(bad, s28b, s24n);
            const float s25 = f_fma(bad, s29, s28b, s24b);
            s24b = -f_mul(bad, s28b, s30b);
            const float s28c = f_fma(bad, s28b, s31b, s24b);
            const float len2 = strip_len(bad, s23, s25, s28c);   /* (s25*s25 + s23*s23 + s28*s28) */
            float mx = 0.0f, my = 0.0f, mz = 0.0f;                /* (s24, s25, s23) */
            f_cmp(bad, len2, eps);
            if (!(len2 <= eps)) {
                const float inv = f_div(bad, one, len2);
                mx = f_mul(bad, s23, inv), my = f_mul(bad, s25, inv), mz = f_mul(bad, s28c, inv);
            }
            if (*bad) return;
            const uint32_t cap = ld32(R);
            uint8_t *rec = rec1 + 0x30 * ((uint64_t)i < cap ? (uint64_t)i : 0);
            stf(rec + 8, s26), stf(rec + 12, s27);
            stf(rec, s18), stf(rec + 4, s19);
            const float l3 = strip_len(bad, nx, ny, nz);   /* (s22*s22 + s20*s20 + s21*s21) */
            float s26b;
            f_cmp(bad, l3, eps);
            if (l3 <= eps) {
                st64(rec + 0x10, 0);
                s26b = 0.0f;
            } else {
                const float inv = f_div(bad, one, l3);
                const float a = f_mul(bad, nx, inv), b = f_mul(bad, ny, inv);
                s26b = f_mul(bad, nz, inv);
                if (*bad) return;
                stf(rec + 0x10, a), stf(rec + 0x14, b);
            }
            float d1 = f_mul(bad, s17, ny);
            d1 = f_fma(bad, s18, nx, d1);
            d1 = f_fma(bad, p5c, nz, d1);
            if (*bad) return;
            stf(rec + 0x18, s26b), stf(rec + 0x1c, d1);
            const float l4 = strip_len(bad, mx, my, mz);   /* (s25*s25 + s24*s24 + s23*s23) */
            float s17b;
            f_cmp(bad, l4, eps);
            if (l4 <= eps) {
                st64(rec + 0x20, 0);
                s17b = 0.0f;
            } else {
                const float inv = f_div(bad, one, l4);
                const float a = f_mul(bad, mx, inv), b = f_mul(bad, my, inv);
                s17b = f_mul(bad, mz, inv);
                if (*bad) return;
                stf(rec + 0x20, a), stf(rec + 0x24, b);
            }
            float d2 = f_mul(bad, s7b, my);
            d2 = f_fma(bad, s19, mx, d2);
            d2 = f_fma(bad, p5c, mz, d2);
            if (*bad) return;
            stf(rec + 0x28, s17b), stf(rec + 0x2c, d2);
            s7 = s6;
            s6 = f_add(bad, step, s6);
        }
        m = (int32_t)ld32(R + 0x24);
    }
    if (*bad) return;
    if (m >= 1) {
        const float mf = (float)m;
        const float step = f_div(bad, one, mf);
        const float off = f_mul(bad, t0, step);
        float s4 = 1.0f;
        for (int64_t i = 0; !*bad && i < (int64_t)(int32_t)ld32(R + 0x24); i++) {
            float s5 = f_sub(bad, s4, off);
            s4 = f_sub(bad, s4, step);
            const float p4c = ldf(P + 0x4c), p54 = ldf(P + 0x54), p58 = ldf(P + 0x58), p7c = ldf(P + 0x7c);
            const float s22 = f_add(bad, off, s4);
            s5 = f_sub(bad, s5, s22);
            const float s23 = f_sub(bad, p58, p4c);
            const float s20 = f_add(bad, s22, s5);
            const float s16 = f_fma(bad, s23, s20, p4c);
            const float p5c = ldf(P + 0x5c), p60 = ldf(P + 0x60);
            float s6 = f_sub(bad, p60, p54);
            const float s17 = f_fma(bad, s6, zero, p54);
            s6 = f_add(bad, p54, s6);
            const float p84 = ldf(P + 0x84), p88 = ldf(P + 0x88);
            const float s27 = f_sub(bad, p88, p7c);
            const float s24 = f_fma(bad, s27, s20, p7c);
            const float p8c = ldf(P + 0x8c), p90 = ldf(P + 0x90);
            const float s31 = f_sub(bad, s16, s24);
            const float s29 = f_sub(bad, p90, p84);
            const float s28 = f_sub(bad, p5c, p8c);
            float s19 = f_fma(bad, s29, zero, p84);
            float s30 = -f_mul(bad, s31, s28);
            const float s8 = f_fma(bad, s31, s28, s30);
            const float s21 = f_sub(bad, s17, s19);
            s19 = f_sub(bad, s6, s19);
            float t20 = -f_mul(bad, s28, s21);
            s30 = f_fma(bad, s28, s19, t20);
            s19 = -f_mul(bad, s19, s31);
            const float s31b = f_fma(bad, s21, s31, s19);
            const float len = strip_len(bad, s8, s30, s31b);   /* (s30*s30 + s8*s8 + s31*s31) */
            float nx = 0.0f, ny = 0.0f, nz = 0.0f;              /* (s19, s21, s20) */
            f_cmp(bad, len, eps);
            if (!(len <= eps)) {
                const float inv = f_div(bad, one, len);
                nx = f_mul(bad, s8, inv), ny = f_mul(bad, s30, inv), nz = f_mul(bad, s31b, inv);
            }
            const float s18 = f_fma(bad, s23, s22, p4c);
            const float s25 = f_fma(bad, s27, s22, p7c);
            float u22 = f_add(bad, p84, s29);
            float s27b = f_sub(bad, s6, u22);
            u22 = f_sub(bad, s17, u22);
            float s26 = -f_mul(bad, s28, s27b);
            const float s23b = f_sub(bad, s18, s25);
            s26 = f_fma(bad, s28, u22, s26);
            float s29b = -f_mul(bad, s23b, s28);
            u22 = -f_mul(bad, u22, s23b);
            s29b = f_fma(bad, s23b, s28, s29b);
            s27b = f_fma(bad, s27b, s23b, u22);
            const float len2 = strip_len(bad, s29b, s26, s27b);   /* (s26*s26 + s29*s29 + s27*s27) */
            float mx = 0.0f, my = 0.0f, mz = 0.0f;                 /* (s22, s23, s7) */
            f_cmp(bad, len2, eps);
            if (!(len2 <= eps)) {
                const float inv = f_div(bad, one, len2);
                mx = f_mul(bad, s29b, inv), my = f_mul(bad, s26, inv), mz = f_mul(bad, s27b, inv);
            }
            if (*bad) return;
            const uint32_t cap = ld32(R + 0x10);
            uint8_t *rec = rec2 + 0x30 * ((uint64_t)i < cap ? (uint64_t)i : 0);
            stf(rec + 8, s24), stf(rec + 12, s25);
            stf(rec, s16), stf(rec + 4, s18);
            const float l3 = strip_len(bad, nx, ny, nz);   /* (s21*s21 + s19*s19 + s20*s20) */
            float s24b;
            f_cmp(bad, l3, eps);
            if (l3 <= eps) {
                st64(rec + 0x10, 0);
                s24b = 0.0f;
            } else {
                const float inv = f_div(bad, one, l3);
                const float a = f_mul(bad, nx, inv), b = f_mul(bad, ny, inv);
                s24b = f_mul(bad, nz, inv);
                if (*bad) return;
                stf(rec + 0x10, a), stf(rec + 0x14, b);
            }
            float d1 = f_mul(bad, s16, ny);
            d1 = f_fma(bad, s17, nx, d1);
            d1 = f_fma(bad, p5c, nz, d1);
            if (*bad) return;
            stf(rec + 0x18, s24b), stf(rec + 0x1c, d1);
            const float l4 = strip_len(bad, mx, my, mz);   /* (s23*s23 + s22*s22 + s7*s7) */
            float s16b;
            f_cmp(bad, l4, eps);
            if (l4 <= eps) {
                st64(rec + 0x20, 0);
                s16b = 0.0f;
            } else {
                const float inv = f_div(bad, one, l4);
                const float a = f_mul(bad, mx, inv), b = f_mul(bad, my, inv);
                s16b = f_mul(bad, mz, inv);
                if (*bad) return;
                stf(rec + 0x20, a), stf(rec + 0x24, b);
            }
            float d2 = f_mul(bad, s18, my);
            d2 = f_fma(bad, s6, mx, d2);
            d2 = f_fma(bad, p5c, mz, d2);
            if (*bad) return;
            stf(rec + 0x28, s16b), stf(rec + 0x2c, d2);
        }
        if (*bad) return;
    }
    /* the strip set's header */
    const int32_t nn = (int32_t)ld32(R + 0x20);
    const int32_t mm = (int32_t)ld32(R + 0x24);
    const float half_n = (float)nn * 0.5f, half_m = (float)mm * 0.5f, mf = (float)mm;
    const float u = f_sub(bad, 1.0f, ldf(P + 0x150));
    const float a34 = f_mul(bad, ldf(P + 0x148), half_n);
    const float a38 = f_mul(bad, half_m, ldf(P + 0x15c));
    const float a3c = f_mul(bad, half_n, u);
    const float v = f_sub(bad, 1.0f, ldf(P + 0x160));
    const float a40 = f_mul(bad, half_m, v);
    float a8 = f_add(bad, ldf(P + 0x1dc), ldf(P + 0x1dc));
    a8 = f_div(bad, a8, mf);
    const float a4 = f_add(bad, a8, 1.0f);
    const float a9c = f_div(bad, -1.0f, ldf(P + 0x1c8));
    const float lg = game_logf(bad, a4, logtab);
    const float aa0 = f_div(bad, 1.0f, lg);
    if (*bad) return;
    st16(R + 0x30, (uint16_t)(nn - 1));
    st16(R + 0x32, (uint16_t)(mm - 1));
    stf(R + 0x34, a34), stf(R + 0x38, a38), stf(R + 0x3c, a3c), stf(R + 0x40, a40);
    memcpy(R + 0x44, P + 0x148, 0x40);
    memcpy(R + 0x28, P + 0x1c8, 4);
    memcpy(R + 0x2c, P + 0x1cc, 4);
    stf(R + 0xa8, a8), stf(R + 0xa4, a4), stf(R + 0x9c, a9c), stf(R + 0xa0, aa0);
}

/* ---- the grid builder ---- */
typedef struct Reg { uint64_t a, n; uint8_t *p; int w; } Reg;   /* a block read (w 0) or written (w 1) */
#define REGS 16
#define MAX_CELLS (1u << 22)

static uint8_t *span(VisGuestRange range, uint64_t a, uint64_t n) {
    if (!n) n = 1;
    if (n > 0x100000000ull || (a & 0xffffffffull) > 0x100000000ull - n) return 0;   /* (not across a 4 GB line) */
    return (uint8_t *)range(a, n);
}
static int add_reg(Reg *r, int *k, VisGuestRange range, uint64_t a, uint64_t n, int w) {
    if (*k == REGS || !(r[*k].p = span(range, a, n))) return 0;
    r[*k].a = a & 0xffffffffull, r[*k].n = n ? n : 1, r[*k].w = w;
    (*k)++;
    return 1;
}
/* one cell: its mask ORed, its flag byte ORed, its depth raised to d (the cell's own value and d in class) */
static inline void cell_put(unsigned *bad, uint8_t *cell, uint32_t mask, uint8_t fl, float d) {
    st16(cell + 4, (uint16_t)(ld16(cell + 4) | mask));
    const float f = ldf(cell);
    cell[7] |= fl;
    f_cmp(bad, f, d);
    if (!*bad && f < d) stf(cell, d);
}
/* a 4-lane FMUL by element, two FMLA by element, then FADD with (0, 0, 0, w): a row of the view's matrices */
static void mat_row(unsigned *bad, const float m0[4], const float m1[4], const float m2[4], const float r[4], float out[4]) {
    for (int i = 0; i < 4; i++) {
        float t = f_mul(bad, m0[i], r[0]);
        t = f_fma(bad, m1[i], r[1], t);
        t = f_fma(bad, m2[i], r[2], t);
        out[i] = f_add(bad, i == 3 ? r[3] : 0.0f, t);
    }
}
static void ldv(float v[4], const uint8_t *p) { memcpy(v, p, 16); }

/* the eight corners' screen bounds of one occluder column (min / max of x, y and depth) */
typedef struct Bounds { float mnX, mnY, mnD, mxX, mxY, mxD; } Bounds;
typedef struct View { float a[4], b[4], c[4], d[4]; } View;

/* a low occluder (height below 1): each corner with its own depth from the D row */
static void low_corners(unsigned *bad, const View *v, const float col[4], const float row[4], float rng, float nearv,
                        float h, float t2, Bounds *o) {
    const float a0 = v->a[0], a1 = v->a[1], a2 = v->a[2], a3 = v->a[3], b0 = v->b[0], b1 = v->b[1], b2 = v->b[2], b3 = v->b[3];
    const float c0 = v->c[0], c1 = v->c[1], c2 = v->c[2], c3 = v->c[3], d0 = v->d[0], d1 = v->d[1], d2 = v->d[2], d3 = v->d[3];
    const float span0 = f_sub(bad, col[2], col[0]);
    for (int it = 0; it < 2; it++) {
        const float t = it ? t2 : h;
        const float z = f_fma(bad, rng, t, nearv);
        const float A3 = FMSUB(bad, a2, z, a3), B3 = FMSUB(bad, b2, z, b3);
        const float C3 = FMSUB(bad, c2, z, c3), D3 = FMSUB(bad, d2, z, d3);
        const float x0 = f_fma(bad, span0, t, col[0]);
        const float PA = f_fma(bad, a0, x0, A3), PB = f_fma(bad, b0, x0, B3);
        const float PC = f_fma(bad, c0, x0, C3), PD = f_fma(bad, d0, x0, D3);
        const float y0 = f_fma(bad, f_sub(bad, row[2], row[0]), t, row[0]);
        const float y1 = f_fma(bad, f_sub(bad, row[3], row[1]), t, row[1]);
        const float W0 = f_fma(bad, c1, y0, PC), Y0 = f_fma(bad, b1, y0, PB), Y1 = f_fma(bad, b1, y1, PB);
        const float iW0 = f_div(bad, 1.0f, W0);
        const float X0 = f_fma(bad, a1, y0, PA), X1 = f_fma(bad, a1, y1, PA), W1 = f_fma(bad, c1, y1, PC);
        const float iW1 = f_div(bad, 1.0f, W1);
        const float sx0 = f_mul(bad, X0, iW0), sy0 = f_mul(bad, Y0, iW0);
        const float D0 = FNMADD(bad, d1, y0, PD), D1 = FNMADD(bad, d1, y1, PD);
        const float sx1 = f_mul(bad, X1, iW1), sy1 = f_mul(bad, Y1, iW1);
        const float x1 = f_fma(bad, f_sub(bad, col[3], col[1]), t, col[1]);
        const float QC = f_fma(bad, c0, x1, C3), QA = f_fma(bad, a0, x1, A3);
        const float QB = f_fma(bad, b0, x1, B3), QD = f_fma(bad, d0, x1, D3);
        const float W2 = f_fma(bad, c1, y0, QC), X2 = f_fma(bad, a1, y0, QA), Y2 = f_fma(bad, b1, y0, QB);
        const float D2 = FNMADD(bad, d1, y0, QD);
        const float iW2 = f_div(bad, 1.0f, W2);
        const float sx2 = f_mul(bad, X2, iW2), sy2 = f_mul(bad, Y2, iW2);
        const float D3v = FNMADD(bad, d1, y1, QD), W3 = f_fma(bad, c1, y1, QC);
        const float iW3 = f_div(bad, 1.0f, W3);
        const float Y3 = f_fma(bad, b1, y1, QB), X3 = f_fma(bad, a1, y1, QA);
        const float sy3 = f_mul(bad, Y3, iW3), sx3 = f_mul(bad, X3, iW3);
        const float px[4] = {sx0, sx1, sx2, sx3}, py[4] = {sy0, sy1, sy2, sy3}, pd[4] = {D0, D1, D2, D3v};
        for (int q = 0; q < 4; q++) {   /* (each running bound sees the corners in the game's order) */
            o->mnX = acc_min(bad, o->mnX, px[q]), o->mnY = acc_min(bad, o->mnY, py[q]), o->mnD = acc_min(bad, o->mnD, pd[q]);
            o->mxX = acc_max(bad, o->mxX, px[q]), o->mxY = acc_max(bad, o->mxY, py[q]), o->mxD = acc_max(bad, o->mxD, pd[q]);
        }
    }
}

/* a tall occluder (height 1 or more): the corners' x and y; its depth bounds are the view's value at [O+0x44c] */
static void tall_corners(unsigned *bad, const View *v, const float col[4], const float row[4], float rng, float nearv,
                         float h, float t2, float dc, Bounds *o) {
    const float a0 = v->a[0], a1 = v->a[1], a2 = v->a[2], a3 = v->a[3], b0 = v->b[0], b1 = v->b[1], b2 = v->b[2], b3 = v->b[3];
    const float c0 = v->c[0], c1 = v->c[1], c2 = v->c[2], c3 = v->c[3];
    for (int it = 0; it < 2; it++) {
        const float t = it ? t2 : h;
        const float z = f_fma(bad, rng, t, nearv);
        const float A3 = FMSUB(bad, a2, z, a3), B3 = FMSUB(bad, b2, z, b3), C3 = FMSUB(bad, c2, z, c3);
        const float xa = f_fma(bad, f_sub(bad, col[2], col[0]), t, col[0]);
        const float PA = f_fma(bad, a0, xa, A3), PB = f_fma(bad, b0, xa, B3), PC = f_fma(bad, c0, xa, C3);
        float QA = 0.0f, QB = 0.0f, QC = 0.0f;
        for (int q = 0; q < 4; q++) {
            if (q == 2) {
                const float xb = f_fma(bad, f_sub(bad, col[3], col[1]), t, col[1]);
                QA = f_fma(bad, a0, xb, A3), QB = f_fma(bad, b0, xb, B3), QC = f_fma(bad, c0, xb, C3);
            }
            const float y = q & 1 ? f_fma(bad, f_sub(bad, row[3], row[1]), t, row[1])
                                  : f_fma(bad, f_sub(bad, row[2], row[0]), t, row[0]);
            const float WA = q < 2 ? PA : QA, WB = q < 2 ? PB : QB, WC = q < 2 ? PC : QC;
            const float Wv = f_fma(bad, c1, y, WC), Xv = f_fma(bad, a1, y, WA), Yv = f_fma(bad, b1, y, WB);
            const float iW = f_div(bad, 1.0f, Wv);
            const float sx = f_mul(bad, Xv, iW), sy = f_mul(bad, Yv, iW);
            if (it == 0 && q == 0) {
                o->mnX = f_minnm(bad, sx, FLT_MAX), o->mxX = f_maxnm(bad, sx, -FLT_MAX);
                o->mnY = f_minnm(bad, sy, FLT_MAX), o->mxY = f_maxnm(bad, sy, -FLT_MAX);
            } else {
                o->mnX = acc_min(bad, o->mnX, sx), o->mnY = acc_min(bad, o->mnY, sy);
                o->mxX = acc_max(bad, o->mxX, sx), o->mxY = acc_max(bad, o->mxY, sy);
            }
        }
    }
    o->mnD = f_minnm(bad, dc, FLT_MAX), o->mxD = f_maxnm(bad, dc, -FLT_MAX);
}

int vis_occlusion_808226e0(uint64_t o, uint64_t s, VisGuestRange range, VisWritten written, void *wctx, int restore) {
    uint8_t *O = span(range, o, 0x740);
    if (!O) return VIS_OCC_RANGE;
    const uint32_t flags = ld32(O);
    if (flags & 0x100) return VIS_OCC_FLAGS;   /* (the cycle counter's path) */
    if ((flags & 0x21) != 1) {                 /* (off: the source's value into both depth bounds) */
        const uint8_t *sv = span(range, s + 0x1cc, 4);
        if (!sv) return VIS_OCC_RANGE;
        const uint32_t v = ld32(sv);
        uint8_t keep[9];
        memcpy(keep, O + 0x6a0, 9);
        O[0x6a8] = 0;
        st32(O + 0x6a4, v), st32(O + 0x6a0, v);
        if (written) written(O + 0x6a0, 9, wctx);
        if (restore) memcpy(O + 0x6a0, keep, 9);
        return VIS_OCC_OK;
    }
    if (flags & 0x80) return VIS_OCC_FLAGS;   /* (the grid's set-up) */
    if (!VIS_FMA_OK) return VIS_OCC_NO_FMA;
    /* ---- the blocks, their overlaps, the snapshot ---- */
    const int32_t gcols = (int32_t)ld32(O + 0x5c0), grows = (int32_t)ld32(O + 0x5c4);
    const int32_t ocols = (int32_t)ld32(O + 0x510), orows = (int32_t)ld32(O + 0x514);
    if (gcols < 0 || grows < 0 || ocols < 0 || orows < 0) return VIS_OCC_RANGE;
    const uint64_t grid_count = (uint64_t)gcols * (uint64_t)grows, occ_count = (uint64_t)ocols * (uint64_t)orows;
    if (grid_count > MAX_CELLS || occ_count > MAX_CELLS) return VIS_OCC_RANGE;
    const int32_t ncells = (int32_t)grid_count, nocc = (int32_t)occ_count;
    const uint8_t levels = O[0x6d8];
    const int bounds_fill = (ld16(O + 1) & 0x802) != 0, bounds_store = (O[1] & 2) != 0;
    const uint32_t tcap = ld32(O + 0x6b0), lcap = ld32(O + 0x6c0), bcap = ld32(O + 0x6e8);
    const uint32_t c1cap = ld32(O + 0x4f0), r1cap = ld32(O + 0x500), c2cap = ld32(O + 0x5a0), r2cap = ld32(O + 0x5b0);
    if (tcap > MAX_CELLS || lcap > 64 || bcap > MAX_CELLS || c1cap > 4096 || r1cap > 4096 || c2cap > 4096 || r2cap > 4096)
        return VIS_OCC_RANGE;
    Reg reg[REGS];
    int k = 0;
    int ok = add_reg(reg, &k, range, o, 0x740, 1) && add_reg(reg, &k, range, s, 0x26a, 0) &&
             add_reg(reg, &k, range, ld64(O + 0x4f8), 0x30 * (uint64_t)(c1cap ? c1cap : 1), 1) &&
             add_reg(reg, &k, range, ld64(O + 0x508), 0x30 * (uint64_t)(r1cap ? r1cap : 1), 1) &&
             add_reg(reg, &k, range, ld64(O + 0x5a8), 0x30 * (uint64_t)(c2cap ? c2cap : 1), 1) &&
             add_reg(reg, &k, range, ld64(O + 0x5b8), 0x30 * (uint64_t)(r2cap ? r2cap : 1), 1) &&
             add_reg(reg, &k, range, 0x83e60ac4ull, 4, 0) && add_reg(reg, &k, range, 0x85c7e6a0ull, 0x120, 0);
    enum { I_C1 = 2, I_R1 = 3, I_C2 = 4, I_R2 = 5, I_K = 6, I_LOG = 7 };
    int i_g = -1, i_t = -1, i_l = -1, i_b = -1, i_h = -1, i_f = -1;
    if (ok && ncells >= 1) i_g = k, ok = add_reg(reg, &k, range, ld64(O + 0x668), 8 * (uint64_t)(uint32_t)ncells, 1);
    if (ok && levels) {
        i_t = k, ok = add_reg(reg, &k, range, ld64(O + 0x6b8), 12 * (uint64_t)(tcap ? tcap : 1), 1);
        if (ok) i_l = k, ok = add_reg(reg, &k, range, ld64(O + 0x6c8), 6 * (uint64_t)(lcap ? lcap : 1), 0);
    }
    if (ok && (bounds_fill || bounds_store))
        i_b = k, ok = add_reg(reg, &k, range, ld64(O + 0x6f0), 32 * (uint64_t)(bcap ? bcap : 1), 1);
    if (ok && nocc >= 1 && ocols >= 1 && orows >= 1) {
        i_h = k, ok = add_reg(reg, &k, range, ld64(O + 0x650), 4 * (uint64_t)(uint32_t)nocc, 0);
        if (ok) i_f = k, ok = add_reg(reg, &k, range, ld64(O + 0x658), (uint64_t)(uint32_t)nocc, 0);
    }
    if (!ok) return VIS_OCC_RANGE;
    for (int a = 0; a < k; a++)   /* (a block written overlaps nothing else; the object and the source not each other) */
        for (int b = a + 1; b < k; b++)
            if ((reg[a].w || reg[b].w || (a == 0 && b == 1)) && reg[a].a < reg[b].a + reg[b].n && reg[b].a < reg[a].a + reg[a].n)
                return VIS_OCC_RANGE;
    uint64_t snap_n = 0;
    for (int a = 0; a < k; a++) snap_n += reg[a].w ? reg[a].n : 0;
    uint8_t *snap = (uint8_t *)malloc((size_t)snap_n);
    if (!snap) return VIS_OCC_RANGE;
    const uint64_t tbytes = i_t >= 0 ? reg[i_t].n : 0;
    /* Track guest pages, not chunks relative to T: T need not be page aligned. */
    const uint64_t tbias = ld64(O + 0x6b8) & 0xfff;
    const size_t ntpages = tbytes ? (size_t)((tbias + tbytes + 0xfff) >> 12) : 0;
    uint16_t *tpages = ntpages ? (uint16_t *)calloc(ntpages, sizeof *tpages) : 0;
    if (ntpages && !tpages) { free(snap); return VIS_OCC_RANGE; }
    for (uint64_t a = 0, at = 0; a < (uint64_t)k; a++)
        if (reg[a].w) memcpy(snap + at, reg[a].p, (size_t)reg[a].n), at += reg[a].n;
    unsigned bad = 0;
    const uint8_t *S = reg[1].p;
    uint8_t *G = i_g >= 0 ? reg[i_g].p : 0, *T = i_t >= 0 ? reg[i_t].p : 0, *B = i_b >= 0 ? reg[i_b].p : 0;
    const uint8_t *L = i_l >= 0 ? reg[i_l].p : 0, *HT = i_h >= 0 ? reg[i_h].p : 0, *FL = i_f >= 0 ? reg[i_f].p : 0;
    const uint8_t *C1 = reg[I_C1].p, *R1 = reg[I_R1].p;
    const float thr_k = ldf(reg[I_K].p);

    /* ---- the view, copied from the source block ---- */
    memcpy(O + 0x288, S + 0x08, 0x40);
    memcpy(O + 0x2c8, S + 0x48, 0x60);
    memcpy(O + 0x328, S + 0xa8, 0x60);
    memcpy(O + 0x388, S + 0x108, 0xc0);
    memcpy(O + 0x448, S + 0x1c8, 0xa2);
    /* ---- the grid and the first level's tiles cleared; the occluders' bounds reset ---- */
    if (ncells >= 1) memset(G, 0, 8 * (size_t)(uint32_t)ncells);
    if (levels) {
        const uint32_t cnt = (uint32_t)ld16(L) * (uint32_t)ld16(L + 2);
        for (uint64_t i = 0; i < cnt; i++) {
            uint8_t *t = T + 12 * (i < tcap ? i : 0);
            tile_written(tpages, tbias + (size_t)(t - T));
            t[8] = 0;
            st64(t, 0xbf800000bf800000ull);
        }
    }
    if (bounds_fill && nocc >= 1)
        for (int64_t i = 0; i < (int64_t)ocols * (int64_t)orows; i++) {
            uint8_t *e = B + 32 * ((uint64_t)i < bcap ? (uint64_t)i : 0);
            st64(e, 0x7f7fffff7f7fffffull), st64(e + 8, 0xff7fffff7f7fffffull), st64(e + 16, 0xff7fffffff7fffffull);
            st32(e + 24, 0), st32(e + 28, 0);
        }
    /* the view's rows, read before the plane records are made (as the game does) */
    float r348[4], r338[4], r328[4], m0[4], m1[4], m2[4], v6[4], v5[4], v4[4];
    ldv(r348, O + 0x348), ldv(r338, O + 0x338), ldv(r328, O + 0x328);
    ldv(m0, O + 0xe8), ldv(m1, O + 0xf8), ldv(m2, O + 0x108);
    ldv(v6, O + 0x3f8), ldv(v5, O + 0x3d8), ldv(v4, O + 0x3c8);
    const uint8_t sub = O[0x6dd];

    /* ---- the plane records: the occluders' columns and rows, then the grid's ---- */
    planes_80823e00(&bad, O + 0x4f0, O + 0x10, reg[I_C1].p, reg[I_R1].p, reg[I_LOG].p);
    if (!bad) planes_80823e00(&bad, O + 0x5a0, O + 0x280, reg[I_C2].p, reg[I_R2].p, reg[I_LOG].p);
    if (bad) goto decline;
    {
        const float range0 = f_sub(&bad, ldf(O + 0x1dc), ldf(O + 0x1d8));
        const float inv0 = f_div(&bad, 1.0f, range0);
        f_cmp(&bad, range0, 0.0f);
        float k1c = range0 > 0.0f ? inv0 : 1.0f;
        const float s3 = ldf(O + 0x448);
        const uint32_t fl2 = ld32(O);
        const float k20 = sel_mi(&bad, ldf(O + 0x678), 0.0f, s3, ldf(O + 0x678));
        const float k18 = sel_mi(&bad, ldf(O + 0x674), 0.0f, s3, ldf(O + 0x674));
        const float g670 = ldf(O + 0x670);
        f_cmp(&bad, g670, 0.0f);
        const float k14 = (g670 >= 0.0f && (fl2 & 0x4000)) ? g670 : s3;
        const float g680 = ldf(O + 0x680);
        k1c = f_mul(&bad, k1c, g680);
        k1c = sel_mi(&bad, g680, 0.0f, 1.0f, k1c);
        if (bad) goto decline;
        if (orows >= 1 && ocols >= 1) {
            /* the view's projection rows: A, B, C (screen x, y, w) and D (depth) */
            View v;
            float R2v[4], R3v[4];
            mat_row(&bad, m0, m1, m2, r348, v.d);
            mat_row(&bad, m0, m1, m2, r338, R2v);
            mat_row(&bad, m0, m1, m2, r328, R3v);
            mat_row(&bad, R3v, R2v, v.d, v6, v.c);
            mat_row(&bad, R3v, R2v, v.d, v5, v.b);
            mat_row(&bad, R3v, R2v, v.d, v4, v.a);
            const int32_t wpix = (int32_t)((uint32_t)gcols * sub), hpix = (int32_t)((uint32_t)grows * sub);
            const float W = (float)wpix, H = (float)hpix;
            const float wm1 = f_add(&bad, W, -1.0f), hm1 = f_add(&bad, H, -1.0f);
            const uint32_t k10 = (fl2 >> 12) & 2, k0c = (fl2 >> 12) & 3;
            const int fine = sub > 1 && ((fl2 >> 11) & 1);
            const uint32_t fullmask = ~(0xffffffffu << (((uint32_t)sub * sub) & 31));
            if (bad) goto decline;
            for (int64_t j = 0; j < (int64_t)(int32_t)ld32(O + 0x514); j++) {
                const int32_t oc = (int32_t)ld32(O + 0x510);
                if (oc < 1) continue;
                const uint32_t rowbase = (uint32_t)oc * (uint32_t)j;
                for (int64_t i = 0; i < (int64_t)(int32_t)ld32(O + 0x510); i++) {
                    const uint64_t idx = (uint64_t)i + rowbase;
                    if (idx >= (uint64_t)(uint32_t)nocc) goto decline;
                    const float h = ldf(HT + 4 * idx);
                    const uint8_t ofl = FL[idx];
                    const float t2 = f_add(&bad, k1c, h);
                    const float nearv = ldf(O + 0x1d8);
                    const float rng = f_sub(&bad, ldf(O + 0x1dc), nearv);
                    const uint8_t *rowp = R1 + ((uint64_t)j < (uint64_t)ld32(O + 0x500) ? 0x30 * (uint64_t)j : 0);
                    const uint8_t *colp = C1 + ((uint64_t)i < (uint64_t)ld32(O + 0x4f0) ? 0x30 * (uint64_t)i : 0);
                    float col[4], row[4];
                    ldv(col, colp), ldv(row, rowp);
                    f_cmp(&bad, h, 1.0f);
                    if (bad) goto decline;
                    Bounds bd = {FLT_MAX, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX};
                    if (!(h >= 1.0f)) low_corners(&bad, &v, col, row, rng, nearv, h, t2, &bd);
                    else tall_corners(&bad, &v, col, row, rng, nearv, h, t2, ldf(O + 0x44c), &bd);
                    if (bad) goto decline;
                    /* ---- the screen rectangle ---- */
                    f_cmp(&bad, bd.mnD, k20);
                    if (bad) goto decline;
                    if (bd.mnD < k20) continue;   /* (nearer than the limit: not drawn into the grid) */
                    f_cmp(&bad, bd.mnD, k18);
                    const uint32_t far_flag = bd.mnD > k18 ? 0 : k10;
                    const float depth = sel_gt(&bad, k14, bd.mxD, k14, bd.mxD);
                    const float off = ldf(O + 0x67c);
                    const float px0 = f_fma(&bad, f_mul(&bad, f_add(&bad, bd.mnX, 1.0f), 0.5f), W, off);
                    float cx0f = sel_gt(&bad, px0, wm1, wm1, px0);
                    cx0f = sel_mi(&bad, px0, 0.0f, 0.0f, cx0f);
                    const float py0 = FNMSUB(&bad, f_mul(&bad, f_add(&bad, bd.mxY, 1.0f), 0.5f), H, off);
                    float cy0f = sel_gt(&bad, py0, hm1, hm1, py0);
                    cy0f = sel_mi(&bad, py0, 0.0f, 0.0f, cy0f);
                    const float px1 = f_fma(&bad, f_mul(&bad, f_add(&bad, bd.mxX, 1.0f), 0.5f), W, -off);
                    float cx1f = sel_gt(&bad, px1, wm1, wm1, px1);
                    cx1f = sel_mi(&bad, px1, 0.0f, 0.0f, cx1f);
                    const float py1 = f_fma(&bad, f_mul(&bad, f_add(&bad, bd.mnY, 1.0f), 0.5f), H, off);
                    float cy1f = sel_gt(&bad, py1, hm1, hm1, py1);
                    cy1f = sel_mi(&bad, py1, 0.0f, 0.0f, cy1f);
                    const int32_t cx1 = f_cvtzs(&bad, cx1f), cy0 = f_cvtzs(&bad, cy0f), cx0 = f_cvtzs(&bad, cx0f);
                    const int32_t cy1 = f_cvtzs(&bad, cy1f);
                    if (bad) goto decline;
                    const uint8_t cfl = (uint8_t)(far_flag | (k0c & ofl));
                    const int32_t row0 = (int32_t)((uint32_t)hpix + ~(uint32_t)cy0), row1 = (int32_t)((uint32_t)hpix + ~(uint32_t)cy1);
                    const int32_t rowend = (int32_t)((uint32_t)hpix - (uint32_t)cy1), pxend = (int32_t)((uint32_t)cx1 + 1);
#define CELL(ix) ((ix) < 0 || (ix) >= (int64_t)ncells ? (uint8_t *)0 : G + 8 * (ix))
                    if (fine) {
                        const int32_t sb = O[0x6dd], sm1 = sb - 1;
                        const int32_t c1e = sdiv32(pxend, sb), c0s = sdiv32(sm1 + cx0, sb);
                        const int32_t r0s = sdiv32(sm1 + row0, sb), r1e = sdiv32(rowend, sb);
                        if (r0s < r1e && c1e - c0s > 0) {   /* (the cells wholly covered: the full mask) */
                            for (int32_t r = r0s; r != r1e; r++) {
                                const int32_t rc = (int32_t)((uint32_t)ld32(O + 0x5c0) * (uint32_t)r);
                                for (int64_t q = 0; q < (int64_t)c1e - (int64_t)c0s; q++) {
                                    uint8_t *cell = CELL((int64_t)c0s + rc + q);
                                    if (!cell) goto decline;
                                    cell_put(&bad, cell, fullmask, cfl, depth);
                                }
                                if (bad) goto decline;
                            }
                        }
                        if (row0 <= row1) {   /* (the edge pixels, one sub-cell bit each) */
                            for (int32_t rr = row0;; rr++) {
                                if (cx0 <= cx1) {
                                    const int32_t s1 = O[0x6dd], cr = sdiv32(rr, s1);
                                    const int32_t subrow = (int32_t)((uint32_t)rr - (uint32_t)cr * (uint32_t)s1);
                                    const int32_t rowoff = (int32_t)((uint32_t)ld32(O + 0x5c0) * (uint32_t)cr);
                                    const int fullrow = r1e > cr && cr >= r0s;
                                    for (int32_t p = cx0; p != pxend; p++) {
                                        const int32_t s2 = O[0x6dd], cc = sdiv32(p, s2);
                                        if (fullrow && cc >= c0s && c1e > cc) continue;
                                        uint8_t *cell = CELL((int64_t)(int32_t)((uint32_t)cc + (uint32_t)rowoff));
                                        if (!cell) goto decline;
                                        const uint32_t bit = (uint32_t)(subrow - cc) * (uint32_t)s2 + (uint32_t)p;
                                        cell_put(&bad, cell, 1u << (bit & 31), cfl, depth);
                                    }
                                    if (bad) goto decline;
                                }
                                if (rr + 1 == rowend) break;
                            }
                        }
                    } else if (row0 <= row1) {   /* (every pixel, one sub-cell bit each) */
                        for (int32_t rr = row0;; rr++) {
                            if (cx0 <= cx1) {
                                const int32_t s1 = O[0x6dd];
                                const uint32_t gc = ld32(O + 0x5c0);
                                const int32_t cr = sdiv32(rr, s1);
                                const int32_t subrow = (int32_t)((uint32_t)rr - (uint32_t)cr * (uint32_t)s1);
                                const int32_t rowoff = (int32_t)(gc * (uint32_t)cr);
                                for (int32_t p = cx0; p != pxend; p++) {
                                    const int32_t s2 = O[0x6dd], cc = sdiv32(p, s2);
                                    uint8_t *cell = CELL((int64_t)(int32_t)((uint32_t)cc + (uint32_t)rowoff));
                                    if (!cell) goto decline;
                                    const uint32_t bit = (uint32_t)(subrow - cc) * (uint32_t)s2 + (uint32_t)p;
                                    cell_put(&bad, cell, 1u << (bit & 31), cfl, depth);
                                }
                                if (bad) goto decline;
                            }
                            if (rr + 1 == rowend) break;
                        }
                    }
#undef CELL
                    if (O[1] & 2) {   /* (the occluder's screen bounds kept) */
                        const uint64_t e = idx < (uint64_t)ld32(O + 0x6e8) ? idx : 0;
                        uint8_t *bnd = B + 32 * e;
                        stf(bnd, bd.mnX), stf(bnd + 4, bd.mnY), stf(bnd + 8, bd.mnD);
                        stf(bnd + 12, bd.mxX), stf(bnd + 16, bd.mxY), stf(bnd + 20, bd.mxD);
                    }
                }
            }
        }
    }
    /* ---- the cells folded into the first tile level, the counts, the levels reduced ---- */
    {
        O[0x6a8] = 0;
        st64(O + 0x690, 0), st64(O + 0x698, 0);
        st64(O + 0x6a0, 0xbf800000bf800000ull);
        int32_t nrows = (int32_t)ld32(O + 0x5c4), ncols = (int32_t)ld32(O + 0x5c0);
        int32_t nfull = 0, npart = 0, nnear = 0;
        if (nrows >= 1 && ncols >= 1) {
            const uint32_t m13 = 0xffffffffu << (((uint32_t)O[0x6dd] * O[0x6dd]) & 31);
            const float thr = f_mul(&bad, ldf(O + 0x44c), thr_k);
            if (bad) goto decline;
            for (int32_t r = 0; r < (int32_t)ld32(O + 0x5c4); r++) {
                if (ncols < 1) continue;
                const uint32_t rbase = (uint32_t)ncols * (uint32_t)r;
                for (int64_t c = 0; c < (int64_t)(int32_t)ld32(O + 0x5c0); c++) {
                    const uint64_t ci = (uint64_t)rbase + (uint64_t)c;
                    if (ci >= (uint64_t)(uint32_t)ncells) goto decline;
                    uint8_t *cell = G + 8 * ci;
                    float val;
                    uint8_t f7;
                    if ((ld16(cell + 4) ^ m13) != 0xffffffffu) {   /* (not wholly covered: the far value) */
                        cell[6] |= 2;
                        npart++;
                        val = ldf(O + 0x44c);
                        stf(cell, val);
                        f7 = cell[7];
                    } else {
                        val = ldf(cell);
                        f_cmp(&bad, thr, val);
                        if (bad) goto decline;
                        if (thr <= val) cell[6] |= 1, nfull++;
                        f7 = cell[7];
                        if (!(f7 & 3)) nnear++;
                    }
                    float lo = ldf(O + 0x6a0), hi = ldf(O + 0x6a4);
                    f_cmp(&bad, hi, 0.0f), f_cmp(&bad, lo, 0.0f), f_cmp(&bad, lo, val), f_cmp(&bad, hi, val);
                    if (bad) goto decline;
                    int valid = hi >= 0.0f;
                    if (lo < 0.0f) valid = 0;
                    if (!(valid && !(lo >= val))) lo = val;
                    if (!(valid && !(hi <= val))) hi = val;
                    stf(O + 0x6a0, lo), stf(O + 0x6a4, hi);
                    O[0x6a8] |= f7;
                    if (O[0x6d8]) {
                        const uint32_t tc = ld32(O + 0x6b0);
                        const float d = ldf(cell);
                        uint32_t ti = ((uint32_t)r >> 1) * ld16(L) + ((uint32_t)c >> 1);
                        ti = ti < tc ? ti : 0;
                        uint8_t *t = T + 12 * (uint64_t)ti;
                        tile_written(tpages, tbias + (size_t)(t - T));
                        const float t0 = ldf(t), t1 = ldf(t + 4);
                        f_cmp(&bad, t0, 0.0f), f_cmp(&bad, t1, 0.0f), f_cmp(&bad, t0, d), f_cmp(&bad, t1, d);
                        if (bad) goto decline;
                        const int tv = t0 >= 0.0f && !(t1 < 0.0f);
                        const float n0 = (tv && t0 < d) ? t0 : d, n1 = (tv && t1 > d) ? t1 : d;
                        stf(t, n0), stf(t + 4, n1);
                        t[8] |= cell[7];
                    }
                }
                ncols = (int32_t)ld32(O + 0x5c0);
            }
            nrows = (int32_t)ld32(O + 0x5c4);
        }
        const float ffull = (float)nfull, fpart = (float)npart, fnear = (float)nnear;
        const float inv = f_div(&bad, 1.0f, (float)(int32_t)((uint32_t)nrows * (uint32_t)ncols));
        const float q0 = f_mul(&bad, ffull, inv), q1 = f_mul(&bad, fpart, inv), q2 = f_mul(&bad, inv, 0.0f);
        const float q3 = f_mul(&bad, fnear, inv);
        if (bad) goto decline;
        stf(O + 0x690, q0), stf(O + 0x694, q1), stf(O + 0x698, q2), stf(O + 0x69c, q3);
        uint8_t lv = O[0x6d8];
        if (lv >= 2) {   /* (each level's tiles into the next, two by two) */
            for (uint64_t lvl = 0;;) {
                const uint32_t lc = ld32(O + 0x6c0);
                const uint8_t *src = L + 6 * (lvl < lc ? lvl : 0);
                const uint64_t nxt = lvl + 1;
                const uint8_t *dst = L + 6 * (nxt < lc ? nxt : 0);
                lvl = nxt;
                if (ld16(src + 2)) {
                    for (uint32_t y = 0; y < ld16(src + 2); y++) {
                        if (!ld16(src)) continue;
                        const uint32_t dbase = (y >> 1) * ld16(dst) + ld16(dst + 4);
                        const uint32_t sbase = y * ld16(src) + ld16(src + 4);
                        for (uint64_t x = 0; x < ld16(src); x++) {
                            const uint32_t tc = ld32(O + 0x6b0);
                            const uint64_t si = (uint64_t)sbase + x;
                            uint32_t di = dbase + ((uint32_t)x >> 1);
                            di = di < tc ? di : 0;
                            uint8_t *dt = T + 12 * (uint64_t)di;
                            if (!((y | (uint32_t)x) & 1)) {
                                dt[8] = 0, st64(dt, 0xbf800000bf800000ull);
                                tile_written(tpages, tbias + (size_t)(dt - T));
                            }
                            const uint8_t *st = T + 12 * (si < tc ? si : 0);
                            const float s0 = ldf(st);
                            f_cmp(&bad, s0, 0.0f);
                            if (bad) goto decline;
                            if (s0 < 0.0f) continue;
                            const float s1 = ldf(st + 4);
                            f_cmp(&bad, s1, 0.0f);
                            if (bad) goto decline;
                            if (s1 < 0.0f) continue;
                            const float t0 = ldf(dt), t1 = ldf(dt + 4);
                            f_cmp(&bad, t0, 0.0f), f_cmp(&bad, t1, 0.0f), f_cmp(&bad, t0, s0), f_cmp(&bad, t1, s1);
                            if (bad) goto decline;
                            const int tv = t0 >= 0.0f && !(t1 < 0.0f);
                            const float n0 = (tv && t0 < s0) ? t0 : s0, n1 = (tv && t1 > s1) ? t1 : s1;
                            stf(dt, n0), stf(dt + 4, n1);
                            dt[8] |= st[8];
                            tile_written(tpages, tbias + (size_t)(dt - T));
                        }
                    }
                }
                lv = O[0x6d8];
                if (!((int64_t)lvl < (int64_t)lv - 1)) break;
            }
        }
        const uint8_t top = O[0x6d9];
        O[0x6da] = (uint8_t)((top < lv ? top : lv) - 1);
        if (O[1] & 1) goto decline;   /* (the cycle counter's path at the end: left to the game) */
    }
    if (written) {
        /* Exactly the successful path's stores. The old code reported every writable allocation at capacity, including
           unused plane records, tiles and bounds. */
        written(O + 0x288, 0x262, wctx);
        written(O + 0x518, 0x5c, wctx), written(O + 0x58c, 0x10, wctx);
        written(O + 0x5c8, 0x5c, wctx), written(O + 0x63c, 0x10, wctx);
        written(O + 0x690, 0x19, wctx), written(O + 0x6da, 1, wctx);
        const int32_t pn[4] = {(int32_t)ld32(O + 0x510), (int32_t)ld32(O + 0x514),
                               (int32_t)ld32(O + 0x5c0), (int32_t)ld32(O + 0x5c4)};
        const uint32_t pc[4] = {c1cap, r1cap, c2cap, r2cap};
        for (int a = 0; a < 4; a++)
            if (pn[a] > 0) {
                const uint64_t used = pc[a] ? ((uint64_t)pn[a] < pc[a] ? (uint64_t)pn[a] : pc[a]) : 1;
                written(reg[I_C1 + a].p, 0x30 * used, wctx);
            }
        if (ncells >= 1) written(G, 8 * (uint64_t)(uint32_t)ncells, wctx);
        for (size_t a = 0; a < ntpages; a++)
            if (tpages[a]) {
                const uint64_t first = a ? (a << 12) - tbias : 0;
                const uint64_t end = ((a + 1) << 12) - tbias;
                written(T + first, (end < tbytes ? end : tbytes) - first, wctx);
                if (tpages[a] > 0x1000) {
                    /* The exact crossing group, not a separate mark starting on its tail page.
                       Check mode also needs all nine bytes in its comparison snapshot. */
                    written(T + (a << 12) + tpages[a] - 9 - tbias, 9, wctx);
                }
            }
        if ((bounds_fill || bounds_store) && nocc >= 1) {
            const uint64_t used = bcap ? ((uint64_t)(uint32_t)nocc < bcap ? (uint64_t)(uint32_t)nocc : bcap) : 1;
            written(B, 32 * used, wctx);
        }
    }
    if (restore)
        for (uint64_t a = 0, at = 0; a < (uint64_t)k; a++)
            if (reg[a].w) memcpy(reg[a].p, snap + at, (size_t)reg[a].n), at += reg[a].n;
    free(tpages), free(snap);
    return VIS_OCC_OK;
decline:
    for (uint64_t a = 0, at = 0; a < (uint64_t)k; a++)
        if (reg[a].w) memcpy(reg[a].p, snap + at, (size_t)reg[a].n), at += reg[a].n;
    free(tpages), free(snap);
    return VIS_OCC_CLASS;
}
