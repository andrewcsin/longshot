#include "bounds_rot.h"

#include <float.h>
#include <string.h>

#if defined(__FMA__) || defined(__aarch64__)

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

typedef struct {
    double w, x, y, z;
} Quaternion;

static inline double root(double x)
{
#if defined(__SSE2__)
    return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(x)));
#else
    return __builtin_sqrt(x);
#endif
}

static inline double entry(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static inline uint64_t bits_of(double x)
{
    uint64_t bits;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

static inline int valid_entries(const uint32_t m[9], int fz)
{
    unsigned invalid = 0;
    for (int i = 0; i < 9; ++i) {
        uint32_t mag = m[i] & UINT32_C(0x7fffffff);
        invalid |= mag >= UINT32_C(0x7f800000);
        invalid |= fz && mag - 1u < UINT32_C(0x007fffff);
    }
    return !invalid;
}

static inline int matrix_quaternion(const uint32_t m[9], Quaternion *q)
{
    double m00 = entry(m[0]), m11 = entry(m[4]), m22 = entry(m[8]);
    double d = m00 + m11;
    double t = ((d + m22) + 1.0) * 0.25;
    double hx = __builtin_fma(m11 + m22, -0.5, t);
    double hy = __builtin_fma(m00 + m22, -0.5, t);
    double hz = __builtin_fma(d, -0.5, t);

    /* The later component wins each tie, including ties for the maximum. */
    double best = t > hx ? t : hx;
    if (hy >= best) best = hy;
    if (hz >= best) best = hz;
    if (best <= 0.0) return 0;
    double r = root(best);
    double k = 0.25 / r;
    double m01 = entry(m[1]), m02 = entry(m[2]), m10 = entry(m[3]);
    double m12 = entry(m[5]), m20 = entry(m[6]), m21 = entry(m[7]);
    if (best == hz) {
        *q = (Quaternion){(m10 - m01) * k, (m02 + m20) * k, (m12 + m21) * k, r};
    } else if (best == hy) {
        *q = (Quaternion){(m02 - m20) * k, (m01 + m10) * k, r, (m12 + m21) * k};
    } else if (best == hx) {
        *q = (Quaternion){(m21 - m12) * k, r, (m01 + m10) * k, (m02 + m20) * k};
    } else {
        *q = (Quaternion){r, (m21 - m12) * k, (m02 - m20) * k, (m10 - m01) * k};
    }
    return 1;
}

static inline double norm_squared(Quaternion q)
{
    double n = __builtin_fma(q.w, q.w, q.x * q.x);
    n = __builtin_fma(q.y, q.y, n);
    return __builtin_fma(q.z, q.z, n);
}

static inline Quaternion inverse(Quaternion q)
{
    double n = norm_squared(q);
    if (n > 0x1p-52) {
        double s = 1.0 / n;
        q.w *= s;
        q.x *= s;
        q.y *= s;
        q.z *= s;
    }
    return (Quaternion){q.w, -q.x, -q.y, -q.z};
}

static inline Quaternion compose(Quaternion p, Quaternion i)
{
    double w = __builtin_fma(p.w, i.w, -(i.x * p.x));
    double x = __builtin_fma(p.w, i.x, p.x * i.w);
    double y = __builtin_fma(p.w, i.y, -(i.z * p.x));
    double z = __builtin_fma(p.w, i.z, p.x * i.y);
    w = __builtin_fma(-p.y, i.y, w);
    x = __builtin_fma(p.y, i.z, x);
    y = __builtin_fma(p.y, i.w, y);
    z = __builtin_fma(-p.y, i.x, z);
    return (Quaternion){
        __builtin_fma(-p.z, i.z, w), __builtin_fma(-p.z, i.y, x),
        __builtin_fma(p.z, i.x, y), __builtin_fma(p.z, i.w, z)
    };
}

/* Here x*y is positive, add >= 0, and rounded = RN(x*y + add) <= DBL_MIN.
   Both add and rounded are multiples of 2^-1074 in [0, DBL_MIN], so their
   difference is exact. Scale the rounding residual by 2^1200: its exact
   value is then a multiple of 2^-948. The FMA therefore preserves its sign
   and can only give zero for an exact result. Each scaled factor fits since
   the other nonzero factor was at least 2^-1074 and the product is tiny. */
static int valid_tiny_rounding(double x, double y, double add, double rounded, int fz)
{
    const double lift = 0x1p600;
    double correction = ((add - rounded) * lift) * lift;
    double residual = __builtin_fma(x * lift, y * lift, correction);
    if (rounded == DBL_MIN && residual >= 0.0) return 1;
    return !fz && residual == 0.0;
}

static inline int safe_squares(double a, double b, double c, double d, int fz)
{
    /* Once a nonnegative accumulator reaches DBL_MIN no later FMA can
       underflow, regardless of the size of its square. */
    double first = a;
    if (first == 0.0) first = b;
    if (first == 0.0) first = c;
    if (first == 0.0) first = d;
    if (__builtin_fabs(first) >= 0x1p-511 || first == 0.0) return 1;
    if (fz) return 0;

    double terms[4] = {a, b, c, d};
    double sum = 0.0;
    for (int j = 0; j < 4; ++j) {
        double x = terms[j];
        if (x == 0.0) continue;
        double next = __builtin_fma(x, x, sum);
        if (next > DBL_MIN) break;
        if (!valid_tiny_rounding(x, x, sum, next, 0)) return 0;
        if (next == DBL_MIN) break;
        sum = next;
    }
    return 1;
}

static inline int safe_scale(double component, double scale, double product, int fz)
{
    double mag = __builtin_fabs(product);
    if (mag > DBL_MIN || component == 0.0) return 1;
    return valid_tiny_rounding(__builtin_fabs(component), scale, 0.0, mag, fz);
}

int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r)
{
    uint64_t eps_mag = a->eps & UINT64_C(0x7fffffffffffffff);
    if (eps_mag > UINT64_C(0x7ff0000000000000) ||
        (a->fz && eps_mag - 1 < UINT64_C(0x000fffffffffffff))) return 0;
    if (!valid_entries(a->prev, a->fz) || !valid_entries(a->latest, a->fz)) return 0;
    double eps;
    memcpy(&eps, &a->eps, sizeof eps);

    /* Finite float entries are multiples of 2^-149 of magnitude < 2^128.
       The four candidates are multiples of 2^-151 of magnitude <= 2^130.
       Thus r is in [2^-76,2^65], and k in [2^-67,2^74]. Each nonzero
       quaternion component is in [2^-216,2^203] in absolute value. */
    Quaternion p, l;
    if (!matrix_quaternion(a->prev, &p) || !matrix_quaternion(a->latest, &l)) return 0;

    /* The inverse uses a reciprocal in [2^-408,2^52] or no scale.
       A nonzero product in compose is therefore >= 2^-840 in magnitude.
       All exact products and sums in its chains are multiples of 2^-944
       (two binary64 significands). Cancellation down to zero is safe.
       Each resulting magnitude is <= 2^460, so squaring cannot overflow. */
    Quaternion q = compose(p, inverse(l));
    if (!safe_squares(q.x, q.w, q.y, q.z, a->fz)) return 0;
    double length = root(norm_squared(q));
    int q_scaled = length > eps;
    if (q_scaled) {
        if (length == 0.0) return 0;
        double s = 1.0 / length;
        Quaternion scaled = {q.w * s, q.x * s, q.y * s, q.z * s};
        if (s < 0x1p-76 &&
            !(safe_scale(q.w, s, scaled.w, a->fz) && safe_scale(q.x, s, scaled.x, a->fz) &&
              safe_scale(q.y, s, scaled.y, a->fz) && safe_scale(q.z, s, scaled.z, a->fz))) return 0;
        q = scaled;
    }

    if (!safe_squares(q.y, q.x, q.z, 0.0, a->fz)) return 0;
    double a2 = __builtin_fma(q.x, q.x, q.y * q.y);
    double axis_len = root(__builtin_fma(q.z, q.z, a2));
    int negative = q.w < 0.0;
    int axis_scaled = axis_len > eps;
    double x = 0.0, y = 0.0, z = 0.0;
    if (axis_scaled) {
        if (axis_len == 0.0) return 0;
        double s = 1.0 / axis_len;
        x = negative ? s * (-q.x) : q.x * s;
        y = negative ? s * (-q.y) : q.y * s;
        z = negative ? s * (-q.z) : q.z * s;
        if (!(safe_scale(q.x, s, x, a->fz) && safe_scale(q.y, s, y, a->fz) &&
              safe_scale(q.z, s, z, a->fz))) return 0;
        r->axis_inv = bits_of(s);
    }

    r->w = bits_of(q.w);
    r->x = bits_of(q.x);
    r->y = bits_of(q.y);
    r->z = bits_of(q.z);
    r->axis[0] = bits_of(x);
    r->axis[1] = bits_of(y);
    r->axis[2] = bits_of(z);
    r->axis_len = bits_of(axis_len);
    r->q_scaled = q_scaled;
    r->axis_scaled = axis_scaled;
    r->negative = negative;
    r->ends = 1u + (__builtin_fabs(q.w) > 1.0);
    return 1;
}

#else

int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r)
{
    (void)a;
    (void)r;
    return 0;
}

#endif
