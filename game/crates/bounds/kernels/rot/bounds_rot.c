/* Host kernel: relative rotation between two orientation matrices.
   Operation order and decline rules follow SPEC.md. Bits are IEEE binary64. */
#pragma clang fp contract(off)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#endif
#pragma STDC FP_CONTRACT OFF
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include "bounds_rot.h"
#include <string.h>

#if defined(__FMA__) || defined(__aarch64__)

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
static inline uint32_t csr_get(void) { return _mm_getcsr(); }
static inline void csr_put(uint32_t v) { _mm_setcsr(v); }
#else
static inline uint32_t csr_get(void) { return 0; }
static inline void csr_put(uint32_t v) { (void)v; }
#endif

/* 2^-480: a host fma zero is an exact zero when every operand is 0 or at least this large (SPEC.md 6). */
#define MAG_BIAS 543u /* 1023 - 480 */

static inline uint64_t dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static inline double dfrom(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static inline double f32_to_f64(uint32_t b) {
    float f;
    memcpy(&f, &b, sizeof f);
    return (double)f;
}

static inline int is_zero(double d) {
    return (dbits(d) & 0x7fffffffffffffffULL) == 0;
}

static inline int is_pos_inf(double d) {
    return dbits(d) == 0x7ff0000000000000ULL;
}

/* Pin a value so a later div or sqrt stays in its branch (no speculative flag). */
static inline double pin(double x) {
    volatile double v = x;
    return v;
}

static int inputs_bad(const uint32_t in[9], int fz) {
    int i;
    for (i = 0; i < 9; i++) {
        uint32_t b = in[i];
        uint32_t e = (b >> 23) & 0xffu;
        if (e == 0xffu) return 1;
        if (fz && e == 0u && (b & 0x7fffffu) != 0u) return 1;
    }
    return 0;
}

/* sNaN, or a subnormal while flush-to-zero is on: the compare with eps would flag. */
static int eps_bad(uint64_t eb, int fz) {
    uint32_t e = (uint32_t)((eb >> 52) & 0x7ffu);
    uint64_t f = eb & 0x000fffffffffffffULL;
    if (e == 0x7ffu && f != 0 && (f & 0x0008000000000000ULL) == 0) return 1;
    if (fz && e == 0u && f != 0) return 1;
    return 0;
}

static inline int add_bad(double r, int fz) {
    uint64_t u = dbits(r);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    if (e >= 1u && e < 0x7ffu) return 0;
    if (e == 0x7ffu) return 1;
    /* Zero is an exact cancellation. A subnormal sum of finite values is exact;
       flush-to-zero still raises underflow on any nonzero tiny result. */
    if ((u & 0x000fffffffffffffULL) == 0) return 0;
    return fz ? 1 : 0;
}

static int __attribute__((cold, noinline)) mul_exact_sub(double a, double b, double r) {
    uint64_t ua = dbits(a), ub = dbits(b), ur = dbits(r);
    uint64_t ma, mb, mr;
    int ea, eb, er, de;
    uint32_t ea_r, eb_r, er_r;
    __uint128_t prod;

    if (((ua >> 63) ^ (ub >> 63)) != (ur >> 63)) return 0;
    ea_r = (uint32_t)((ua >> 52) & 0x7ffu);
    eb_r = (uint32_t)((ub >> 52) & 0x7ffu);
    er_r = (uint32_t)((ur >> 52) & 0x7ffu);
    ma = ua & 0x000fffffffffffffULL;
    mb = ub & 0x000fffffffffffffULL;
    mr = ur & 0x000fffffffffffffULL;
    if (ea_r == 0) {
        ea = -1074;
    } else {
        ma |= 0x0010000000000000ULL;
        ea = (int)ea_r - 1023 - 52;
    }
    if (eb_r == 0) {
        eb = -1074;
    } else {
        mb |= 0x0010000000000000ULL;
        eb = (int)eb_r - 1023 - 52;
    }
    if (er_r == 0) {
        er = -1074;
    } else {
        mr |= 0x0010000000000000ULL;
        er = (int)er_r - 1023 - 52;
    }
    prod = (__uint128_t)ma * (__uint128_t)mb;
    de = er - (ea + eb);
    if (de >= 0) {
        if (de >= 128) return 0;
        return prod == ((__uint128_t)mr << de);
    }
    de = -de;
    if (de >= 128) return 0;
    return ((prod >> de) == mr) && ((prod & (((( __uint128_t)1) << de) - 1)) == 0);
}

/* Magnitude exactly 2^-1022. A tinier exact product can round up to it; Arm
   raises underflow on that (and flushes it when fz is on). Exact means safe. */
static int __attribute__((cold, noinline)) mul_boundary_bad(double a, double b, double r) {
    if (is_zero(a) || is_zero(b)) return 1;
    return !mul_exact_sub(a, b, r);
}

static int __attribute__((cold, noinline)) mul_slow(double a, double b, double r, int fz) {
    uint64_t u = dbits(r);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    if (e == 0x7ffu) return 1;
    if (e == 1u) {
        if (u & 0x000fffffffffffffULL) return 0;
        return mul_boundary_bad(a, b, r);
    }
    if (is_zero(a) || is_zero(b)) return 0;
    if ((u & 0x000fffffffffffffULL) == 0) return 1;
    if (fz) return 1;
    return !mul_exact_sub(a, b, r);
}

static inline int mul_bad(double a, double b, double r, int fz) {
    uint32_t e = (uint32_t)((dbits(r) >> 52) & 0x7ffu);
    /* 2 .. 2046: finite, strictly above 2^-1022. */
    if ((e - 2u) < 0x7fdu) return 0;
    return mul_slow(a, b, r, fz);
}

static inline int mag_ok(double x) {
    uint64_t u = dbits(x);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    return e >= MAG_BIAS || (u & 0x7fffffffffffffffULL) == 0;
}

static int ctz128(__uint128_t x) {
    uint64_t lo = (uint64_t)x;
    if (lo) return __builtin_ctzll(lo);
    return 64 + __builtin_ctzll((uint64_t)(x >> 64));
}

static void norm_odd(__int128 *m, int *e) {
    __uint128_t a;
    int c, neg;
    if (*m == 0) return;
    neg = *m < 0;
    a = neg ? (__uint128_t)(-*m) : (__uint128_t)*m;
    c = ctz128(a);
    a >>= c;
    *m = neg ? -(__int128)a : (__int128)a;
    *e += c;
}

static void decode_finite(double d, int64_t *mag, int *exp) {
    uint64_t u = dbits(d);
    uint64_t frac = u & 0x000fffffffffffffULL;
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    int64_t m;
    if (e == 0) {
        m = (int64_t)frac;
        *exp = -1074;
    } else {
        m = (int64_t)(frac | 0x0010000000000000ULL);
        *exp = (int)e - 1023 - 52;
    }
    if (u >> 63) m = -m;
    *mag = m;
}

/* Exact a*b+c == r, with r at ±2^-1022. After stripping factors of two, a
   product spans at most 106 bits and the addend at most 53. Their sum is that
   power of two only in the cases checked here. */
static int fma_is_exact(double a, double b, double c, double r) {
    int64_t ma, mb, mc, mr;
    int ea, eb, ec, er, shift, e_fine;
    __int128 prod, cm, rm, fine, coarse, sum, need;
    __uint128_t mag, mask;

    if (((dbits(a) >> 52) & 0x7ffu) == 0x7ffu) return 0;
    if (((dbits(b) >> 52) & 0x7ffu) == 0x7ffu) return 0;
    if (((dbits(c) >> 52) & 0x7ffu) == 0x7ffu) return 0;
    decode_finite(a, &ma, &ea);
    decode_finite(b, &mb, &eb);
    decode_finite(c, &mc, &ec);
    decode_finite(r, &mr, &er);

    prod = (__int128)ma * (__int128)mb;
    cm = mc;
    rm = mr;
    norm_odd(&prod, &ea);
    ea += eb;
    norm_odd(&cm, &ec);
    norm_odd(&rm, &er);
    if ((rm != 1 && rm != -1) || er != -1022) return 0;
    if (prod == 0) return cm == rm && ec == er;
    if (cm == 0) return prod == rm && ea == er;

    if (ea == ec) {
        sum = prod + cm;
        norm_odd(&sum, &ea);
        return sum == rm && ea == er;
    }

    if (ea < ec) {
        fine = prod;
        e_fine = ea;
        coarse = cm;
        shift = ec - ea;
    } else {
        fine = cm;
        e_fine = ec;
        coarse = prod;
        shift = ea - ec;
    }
    /* coarse is even at this scale, so the low bit of fine survives. */
    if (shift > 106 || e_fine != -1022) return 0;
    need = rm - fine;
    mask = ((__uint128_t)1 << shift) - 1;
    if (need < 0) {
        mag = (__uint128_t)(-need);
        if (mag & mask) return 0;
        return -(__int128)(mag >> shift) == coarse;
    }
    mag = (__uint128_t)need;
    if (mag & mask) return 0;
    return (__int128)(mag >> shift) == coarse;
}

static int __attribute__((cold, noinline)) fma_boundary_bad(double a, double b, double c, double r) {
    return !fma_is_exact(a, b, c, r);
}

static int __attribute__((cold, noinline)) fma_slow(double a, double b, double c, double r, int fz) {
    uint64_t u = dbits(r);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    if (e == 0x7ffu) return 1;
    if (e == 1u) {
        if (u & 0x000fffffffffffffULL) return 0;
        return fma_boundary_bad(a, b, c, r);
    }
    if ((u & 0x000fffffffffffffULL) != 0) {
        /* Nonzero subnormal. Flush-to-zero flags it. Otherwise accept only
           the exact case fma(0, x, c) == c (or fma(x, 0, c) == c). */
        if (fz) return 1;
        if (!(is_zero(a) || is_zero(b))) return 1;
        return dbits(r) != dbits(c);
    }
    /* Host zero. Exact when a product operand and the addend are zero, or when
       SPEC.md 6's magnitude test says a host zero cannot be a flushed tiny. */
    if ((is_zero(a) || is_zero(b)) && is_zero(c)) return 0;
    if (mag_ok(a) && mag_ok(b) && mag_ok(c)) return 0;
    if ((is_zero(a) || is_zero(b)) && dbits(c) == u) return 0;
    return 1;
}

static inline int fma_bad(double a, double b, double c, double r, int fz) {
    uint32_t e = (uint32_t)((dbits(r) >> 52) & 0x7ffu);
    if ((e - 2u) < 0x7fdu) return 0;
    return fma_slow(a, b, c, r, fz);
}

static inline int sqrt_arg_bad(double x, int fz) {
    uint64_t u = dbits(x);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    if (e == 0x7ffu) return 1;
    if (u & 0x8000000000000000ULL) {
        /* -0 is a valid square root argument. Any other negative is not. */
        return (e != 0u || (u & 0x000fffffffffffffULL) != 0);
    }
    if (fz && e == 0u && (u & 0x000fffffffffffffULL) != 0) return 1;
    return 0;
}

static int __attribute__((cold, noinline)) div_boundary_bad(double n, double d, double r) {
    /* n/d == r exactly iff d * r == n. */
    return !mul_exact_sub(d, r, n);
}

static int __attribute__((cold, noinline)) div_slow(double n, double d, double r) {
    uint64_t u = dbits(r);
    uint32_t e = (uint32_t)((u >> 52) & 0x7ffu);
    if (e == 1u && (u & 0x000fffffffffffffULL) != 0) return 0;
    if (e == 1u) return div_boundary_bad(n, d, r);
    return 1;
}

static inline int div_out_bad(double n, double d, double r) {
    uint32_t e = (uint32_t)((dbits(r) >> 52) & 0x7ffu);
    if ((e - 2u) < 0x7fdu) return 0;
    return div_slow(n, d, r);
}

static int __attribute__((cold, noinline)) give_up(uint32_t mx) {
    csr_put(mx);
    return 0;
}

/* Q(M). Returns 0 if this matrix's operations would raise a flag or a square root is NaN. */
static int q_of(const double m[9], double *ow, double *ox, double *oy, double *oz, int fz) {
    double d, s, s1, t, p, hx, hy, hz, sel, rv, k;
    double w, x, y, z;
    int cW, cX, cY;

    d = m[0] + m[4];
    if (add_bad(d, fz)) return 0;
    s = d + m[8];
    if (add_bad(s, fz)) return 0;
    s1 = s + 1.0;
    if (add_bad(s1, fz)) return 0;
    t = s1 * 0.25;
    if (mul_bad(s1, 0.25, t, fz)) return 0;

    p = m[4] + m[8];
    if (add_bad(p, fz)) return 0;
    hx = __builtin_fma(p, -0.5, t);
    if (fma_bad(p, -0.5, t, hx, fz)) return 0;

    p = m[0] + m[8];
    if (add_bad(p, fz)) return 0;
    hy = __builtin_fma(p, -0.5, t);
    if (fma_bad(p, -0.5, t, hy, fz)) return 0;

    hz = __builtin_fma(d, -0.5, t);
    if (fma_bad(d, -0.5, t, hz, fz)) return 0;

    cW = (t > hx) & (t > hy) & (t > hz);
    cX = (!(t > hx)) & (hx > hy) & (hx > hz);
    cY = (((t > hx) & !(t > hy)) | (!(t > hx) & !(hx > hy))) & (hy > hz);
    if (cW) sel = t;
    else if (cX) sel = hx;
    else if (cY) sel = hy;
    else sel = hz;

    if (sqrt_arg_bad(sel, fz) || !(sel > 0.0)) return 0;
    rv = __builtin_sqrt(pin(sel));
    k = 0.25 / pin(rv);
    if (div_out_bad(0.25, rv, k)) return 0;

    if (cW) {
        double a, b, c;
        w = rv;
        a = m[7] - m[5];
        if (add_bad(a, fz)) return 0;
        x = a * k;
        if (mul_bad(a, k, x, fz)) return 0;
        b = m[2] - m[6];
        if (add_bad(b, fz)) return 0;
        y = b * k;
        if (mul_bad(b, k, y, fz)) return 0;
        c = m[3] - m[1];
        if (add_bad(c, fz)) return 0;
        z = c * k;
        if (mul_bad(c, k, z, fz)) return 0;
    } else if (cX) {
        double a, b, c;
        a = m[7] - m[5];
        if (add_bad(a, fz)) return 0;
        w = a * k;
        if (mul_bad(a, k, w, fz)) return 0;
        x = rv;
        b = m[1] + m[3];
        if (add_bad(b, fz)) return 0;
        y = b * k;
        if (mul_bad(b, k, y, fz)) return 0;
        c = m[2] + m[6];
        if (add_bad(c, fz)) return 0;
        z = c * k;
        if (mul_bad(c, k, z, fz)) return 0;
    } else if (cY) {
        double a, b, c;
        a = m[2] - m[6];
        if (add_bad(a, fz)) return 0;
        w = a * k;
        if (mul_bad(a, k, w, fz)) return 0;
        b = m[1] + m[3];
        if (add_bad(b, fz)) return 0;
        x = b * k;
        if (mul_bad(b, k, x, fz)) return 0;
        y = rv;
        c = m[5] + m[7];
        if (add_bad(c, fz)) return 0;
        z = c * k;
        if (mul_bad(c, k, z, fz)) return 0;
    } else {
        double a, b, c;
        a = m[3] - m[1];
        if (add_bad(a, fz)) return 0;
        w = a * k;
        if (mul_bad(a, k, w, fz)) return 0;
        b = m[2] + m[6];
        if (add_bad(b, fz)) return 0;
        x = b * k;
        if (mul_bad(b, k, x, fz)) return 0;
        c = m[5] + m[7];
        if (add_bad(c, fz)) return 0;
        y = c * k;
        if (mul_bad(c, k, y, fz)) return 0;
        z = rv;
    }

    *ow = w;
    *ox = x;
    *oy = y;
    *oz = z;
    return 1;
}

static int kernel(const BoundsRotArgs *a, BoundsRotResult *r, int fz) {
    double p[9], l[9];
    double pw, px, py, pz, lw, lx, ly, lz;
    double n, s, iw, ix, iy, iz;
    double u, v, g, h, w, x, y, z;
    double len, axis_len, axis_inv, aw, ax, ay;
    double eps;
    uint32_t mx;
    int i, q_scaled, axis_scaled, negative, ends;
    const double TINY = 0x1p-52;

    if (inputs_bad(a->prev, fz) || inputs_bad(a->latest, fz) || eps_bad(a->eps, fz))
        return 0;

    mx = csr_get();
    for (i = 0; i < 9; i++) {
        p[i] = f32_to_f64(a->prev[i]);
        l[i] = f32_to_f64(a->latest[i]);
    }

    if (!q_of(p, &pw, &px, &py, &pz, fz)) return give_up(mx);
    if (!q_of(l, &lw, &lx, &ly, &lz, fz)) return give_up(mx);

    n = lx * lx;
    if (mul_bad(lx, lx, n, fz)) return give_up(mx);
    {
        double n1 = __builtin_fma(lw, lw, n);
        if (fma_bad(lw, lw, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    {
        double n1 = __builtin_fma(ly, ly, n);
        if (fma_bad(ly, ly, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    {
        double n1 = __builtin_fma(lz, lz, n);
        if (fma_bad(lz, lz, n, n1, fz)) return give_up(mx);
        n = n1;
    }

    if (n <= TINY) {
        iw = lw;
        ix = -lx;
        iy = -ly;
        iz = -lz;
    } else {
        if (!(n > 0.0) || is_pos_inf(n)) return give_up(mx);
        s = 1.0 / pin(n);
        if (div_out_bad(1.0, n, s)) return give_up(mx);
        iw = lw * s;
        if (mul_bad(lw, s, iw, fz)) return give_up(mx);
        {
            double t = lx * s;
            if (mul_bad(lx, s, t, fz)) return give_up(mx);
            ix = -t;
        }
        {
            double t = ly * s;
            if (mul_bad(ly, s, t, fz)) return give_up(mx);
            iy = -t;
        }
        {
            double t = lz * s;
            if (mul_bad(lz, s, t, fz)) return give_up(mx);
            iz = -t;
        }
    }

    {
        double prod = ix * px;
        if (mul_bad(ix, px, prod, fz)) return give_up(mx);
        u = -prod;
    }
    {
        double u1 = __builtin_fma(pw, iw, u);
        if (fma_bad(pw, iw, u, u1, fz)) return give_up(mx);
        u = u1;
    }
    {
        double npy = -py;
        double u1 = __builtin_fma(npy, iy, u);
        if (fma_bad(npy, iy, u, u1, fz)) return give_up(mx);
        u = u1;
    }
    {
        double npz = -pz;
        w = __builtin_fma(npz, iz, u);
        if (fma_bad(npz, iz, u, w, fz)) return give_up(mx);
    }

    v = px * iw;
    if (mul_bad(px, iw, v, fz)) return give_up(mx);
    {
        double v1 = __builtin_fma(pw, ix, v);
        if (fma_bad(pw, ix, v, v1, fz)) return give_up(mx);
        v = v1;
    }
    {
        double v1 = __builtin_fma(py, iz, v);
        if (fma_bad(py, iz, v, v1, fz)) return give_up(mx);
        v = v1;
    }
    {
        double npz = -pz;
        x = __builtin_fma(npz, iy, v);
        if (fma_bad(npz, iy, v, x, fz)) return give_up(mx);
    }

    {
        double prod = iz * px;
        if (mul_bad(iz, px, prod, fz)) return give_up(mx);
        g = -prod;
    }
    {
        double g1 = __builtin_fma(pw, iy, g);
        if (fma_bad(pw, iy, g, g1, fz)) return give_up(mx);
        g = g1;
    }
    {
        double g1 = __builtin_fma(py, iw, g);
        if (fma_bad(py, iw, g, g1, fz)) return give_up(mx);
        g = g1;
    }
    y = __builtin_fma(pz, ix, g);
    if (fma_bad(pz, ix, g, y, fz)) return give_up(mx);

    h = px * iy;
    if (mul_bad(px, iy, h, fz)) return give_up(mx);
    {
        double h1 = __builtin_fma(pw, iz, h);
        if (fma_bad(pw, iz, h, h1, fz)) return give_up(mx);
        h = h1;
    }
    {
        double npy = -py;
        double h1 = __builtin_fma(npy, ix, h);
        if (fma_bad(npy, ix, h, h1, fz)) return give_up(mx);
        h = h1;
    }
    z = __builtin_fma(pz, iw, h);
    if (fma_bad(pz, iw, h, z, fz)) return give_up(mx);

    /* Normalise q. */
    n = x * x;
    if (mul_bad(x, x, n, fz)) return give_up(mx);
    {
        double n1 = __builtin_fma(w, w, n);
        if (fma_bad(w, w, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    {
        double n1 = __builtin_fma(y, y, n);
        if (fma_bad(y, y, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    {
        double n1 = __builtin_fma(z, z, n);
        if (fma_bad(z, z, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    if (sqrt_arg_bad(n, fz)) return give_up(mx);
    len = __builtin_sqrt(pin(n));

    eps = dfrom(a->eps);
    if (is_pos_inf(len)) return give_up(mx);
    if (len <= eps) {
        q_scaled = 0;
    } else if (!(len > 0.0)) {
        return give_up(mx);
    } else {
        double ws, xs, ys, zs;
        s = 1.0 / pin(len);
        if (div_out_bad(1.0, len, s)) return give_up(mx);
        ws = w * s;
        if (mul_bad(w, s, ws, fz)) return give_up(mx);
        xs = x * s;
        if (mul_bad(x, s, xs, fz)) return give_up(mx);
        ys = y * s;
        if (mul_bad(y, s, ys, fz)) return give_up(mx);
        zs = z * s;
        if (mul_bad(z, s, zs, fz)) return give_up(mx);
        w = ws;
        x = xs;
        y = ys;
        z = zs;
        q_scaled = 1;
    }

    negative = (w < 0.0) ? 1 : 0;

    n = y * y;
    if (mul_bad(y, y, n, fz)) return give_up(mx);
    {
        double n1 = __builtin_fma(x, x, n);
        if (fma_bad(x, x, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    {
        double n1 = __builtin_fma(z, z, n);
        if (fma_bad(z, z, n, n1, fz)) return give_up(mx);
        n = n1;
    }
    if (sqrt_arg_bad(n, fz)) return give_up(mx);
    axis_len = __builtin_sqrt(pin(n));

    if (is_pos_inf(axis_len)) return give_up(mx);
    aw = 0.0;
    ax = 0.0;
    ay = 0.0;
    axis_scaled = 0;
    axis_inv = 0.0;
    if (axis_len <= eps) {
        /* axis stays +0 */
    } else if (!(axis_len > 0.0)) {
        return give_up(mx);
    } else {
        double inv = 1.0 / pin(axis_len);
        if (div_out_bad(1.0, axis_len, inv)) return give_up(mx);
        axis_inv = inv;
        axis_scaled = 1;
        if (!negative) {
            aw = x * inv;
            if (mul_bad(x, inv, aw, fz)) return give_up(mx);
            ax = y * inv;
            if (mul_bad(y, inv, ax, fz)) return give_up(mx);
            ay = z * inv;
            if (mul_bad(z, inv, ay, fz)) return give_up(mx);
        } else {
            double nx = -x, ny = -y, nz = -z;
            aw = inv * nx;
            if (mul_bad(inv, nx, aw, fz)) return give_up(mx);
            ax = inv * ny;
            if (mul_bad(inv, ny, ax, fz)) return give_up(mx);
            ay = inv * nz;
            if (mul_bad(inv, nz, ay, fz)) return give_up(mx);
        }
    }

    if (!negative) ends = (w > 1.0) ? 2 : 1;
    else ends = (w < -1.0) ? 2 : 1;

    r->w = dbits(w);
    r->x = dbits(x);
    r->y = dbits(y);
    r->z = dbits(z);
    r->axis[0] = dbits(aw);
    r->axis[1] = dbits(ax);
    r->axis[2] = dbits(ay);
    r->axis_len = dbits(axis_len);
    r->axis_inv = dbits(axis_inv);
    r->q_scaled = (uint32_t)q_scaled;
    r->axis_scaled = (uint32_t)axis_scaled;
    r->negative = (uint32_t)negative;
    r->ends = (uint32_t)ends;
    return 1;
}

int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r) {
    if (a->fz) return kernel(a, r, 1);
    return kernel(a, r, 0);
}

#else

int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r) {
    (void)a;
    (void)r;
    return 0;
}

#endif
