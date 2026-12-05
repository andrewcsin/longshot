/* Cloth damping loop. SPEC.md arithmetic, bit for bit; INTERFACE.md answers. */
#include "glue_damping.h"

#include <emmintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__FMA__)
#include <immintrin.h>
#endif

static uint32_t ld_u32(const void *p) {
    uint32_t u;
    memcpy(&u, p, 4);
    return u;
}

static float ld_f(const void *p) {
    float f;
    memcpy(&f, p, 4);
    return f;
}

static void st_f(void *p, float f) { memcpy(p, &f, 4); }

static float bits_f(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static uint32_t f_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static int is_nan_u(uint32_t u) {
    return (u & 0x7f800000u) == 0x7f800000u && (u & 0x007fffffu) != 0;
}

static int is_snan_u(uint32_t u) {
    return (u & 0x7f800000u) == 0x7f800000u && (u & 0x007fffffu) != 0 &&
           (u & 0x00400000u) == 0;
}

static int is_sub_u(uint32_t u) {
    return (u & 0x7f800000u) == 0 && (u & 0x007fffffu) != 0;
}

static float quiet_f(uint32_t u) { return bits_f(u | 0x00400000u); }

static float def_nan(void) { return bits_f(0x7fc00000u); }

static float fneg(float x) { return bits_f(f_bits(x) ^ 0x80000000u); }

static float nan2(uint32_t a, uint32_t b) {
    if (is_snan_u(a)) return quiet_f(a);
    if (is_snan_u(b)) return quiet_f(b);
    if (is_nan_u(a)) return bits_f(a);
    return bits_f(b);
}

/* x86 invalid ops yield a negative indefinite; the spec wants +default NaN. */
static float fadd(float a, float b) {
    uint32_t ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(ua) || is_nan_u(ub)) return nan2(ua, ub);
    float r = _mm_cvtss_f32(_mm_add_ss(_mm_set_ss(a), _mm_set_ss(b)));
    if (is_nan_u(f_bits(r))) return def_nan();
    return r;
}

static float fsub(float a, float b) {
    uint32_t ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(ua) || is_nan_u(ub)) return nan2(ua, ub);
    float r = _mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(a), _mm_set_ss(b)));
    if (is_nan_u(f_bits(r))) return def_nan();
    return r;
}

static float fmul(float a, float b) {
    uint32_t ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(ua) || is_nan_u(ub)) return nan2(ua, ub);
    float r = _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(a), _mm_set_ss(b)));
    if (is_nan_u(f_bits(r))) return def_nan();
    return r;
}

static float fdiv(float a, float b) {
    uint32_t ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(ua) || is_nan_u(ub)) return nan2(ua, ub);
    float r = _mm_cvtss_f32(_mm_div_ss(_mm_set_ss(a), _mm_set_ss(b)));
    if (is_nan_u(f_bits(r))) return def_nan();
    return r;
}

static float nmul(float a, float b) { return fneg(fmul(a, b)); }

/* Lane 3 adds +0. Keep the add: it canonicalises -0 and flushes. */
static float add_pzero(float a) {
    __m128 v = _mm_set_ss(a);
    __m128 z = _mm_setzero_ps();
    __asm__ volatile("addss %1, %0" : "+x"(v) : "x"(z));
    return _mm_cvtss_f32(v);
}

static int fgt(float a, float b, int ftz) {
    if (ftz) {
        uint32_t ua = f_bits(a), ub = f_bits(b);
        if (is_sub_u(ua)) a = bits_f(ua & 0x80000000u);
        if (is_sub_u(ub)) b = bits_f(ub & 0x80000000u);
    }
    return a > b;
}

static int flt(float a, float b, int ftz) {
    if (ftz) {
        uint32_t ua = f_bits(a), ub = f_bits(b);
        if (is_sub_u(ua)) a = bits_f(ua & 0x80000000u);
        if (is_sub_u(ub)) b = bits_f(ub & 0x80000000u);
    }
    return a < b;
}

static int w_is_zero(uint32_t u, int ftz) {
    if (ftz) return (u & 0x7f800000u) == 0;
    return (u & 0x7fffffffu) == 0;
}

static float fmax_s(float a, float b, int ftz) {
    if (ftz) {
        uint32_t ua = f_bits(a), ub = f_bits(b);
        if (is_sub_u(ua)) a = bits_f(ua & 0x80000000u);
        if (is_sub_u(ub)) b = bits_f(ub & 0x80000000u);
    }
    uint32_t ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(ua) || is_nan_u(ub)) return nan2(ua, ub);
    if (((ua | ub) & 0x7fffffffu) == 0) {
        if ((ua & ub) == 0x80000000u) return bits_f(0x80000000u);
        return bits_f(0);
    }
    return (a > b) ? a : b;
}

/* ---- correctly rounded binary32 fma for finite inputs (integer) ---- */

static void unpack_f(uint32_t u, int *sign, int *exp, uint32_t *mant) {
    *sign = (int)(u >> 31);
    int e = (int)((u >> 23) & 255);
    uint32_t m = u & 0x7fffffu;
    if (e == 0) {
        int sh = 0;
        while ((m & 0x800000u) == 0) {
            m <<= 1;
            sh++;
        }
        *mant = m;
        *exp = -126 - sh;
    } else {
        *mant = m | 0x800000u;
        *exp = e - 127;
    }
}

static int msb512(const uint64_t *a) {
    for (int i = 7; i >= 0; i--) {
        if (a[i]) return i * 64 + (63 - (int)__builtin_clzll(a[i]));
    }
    return -1;
}

static void big_place(uint64_t *a, uint64_t mag, int off) {
    memset(a, 0, 8 * sizeof(uint64_t));
    if (mag == 0 || off < 0 || off >= 512) return;
    int w = off >> 6;
    int s = off & 63;
    if (s == 0) {
        a[w] = mag;
        return;
    }
    a[w] = mag << s;
    if (w + 1 < 8) a[w + 1] = mag >> (64 - s);
}

static int big_cmp(const uint64_t *a, const uint64_t *b) {
    for (int i = 7; i >= 0; i--) {
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    }
    return 0;
}

static void big_add(uint64_t *d, const uint64_t *a, const uint64_t *b) {
    unsigned __int128 c = 0;
    for (int i = 0; i < 8; i++) {
        c += (unsigned __int128)a[i] + b[i];
        d[i] = (uint64_t)c;
        c >>= 64;
    }
}

static void big_sub(uint64_t *d, const uint64_t *a, const uint64_t *b) {
    unsigned __int128 br = 0;
    for (int i = 0; i < 8; i++) {
        unsigned __int128 ai = a[i];
        unsigned __int128 bi = (unsigned __int128)b[i] + br;
        br = ai < bi;
        d[i] = (uint64_t)(ai - bi);
    }
}

static uint64_t extract64(const uint64_t *a, int msb, int *sticky) {
    int word = msb >> 6;
    int bit = msb & 63;
    int sh = 63 - bit;
    *sticky = 0;
    if (sh == 0) {
        for (int i = 0; i < word; i++)
            if (a[i]) *sticky = 1;
        return a[word];
    }
    uint64_t window = a[word] << sh;
    if (word > 0) {
        window |= a[word - 1] >> (64 - sh);
        uint64_t mask = (64 - sh == 64) ? ~0ull : ((1ull << (64 - sh)) - 1ull);
        if (a[word - 1] & mask) *sticky = 1;
        for (int i = 0; i < word - 1; i++)
            if (a[i]) *sticky = 1;
    }
    return window;
}

static float pack_normal(int sign, int E, uint32_t sig) {
    if (E > 127) return bits_f(((uint32_t)sign << 31) | 0x7f800000u);
    if (E < -126) return bits_f((uint32_t)sign << 31);
    uint32_t bits = ((uint32_t)sign << 31) | ((uint32_t)(E + 127) << 23) | (sig & 0x7fffffu);
    return bits_f(bits);
}

static float round_acc(const uint64_t *acc, int base, int sign, int ftz) {
    int msb = msb512(acc);
    if (msb < 0) return bits_f(0); /* exact cancellation: +0 */
    int E = base + msb;
    int sticky = 0;
    uint64_t window = extract64(acc, msb, &sticky);

    if (E > 127) return bits_f(((uint32_t)sign << 31) | 0x7f800000u);
    if (E < -126) {
        /* Exact magnitude is below 2^-126. */
        if (ftz) return bits_f((uint32_t)sign << 31);
        if (E < -150) return bits_f((uint32_t)sign << 31);
        if (E == -150) {
            int only = (window == (1ull << 63)) && !sticky;
            if (only) return bits_f((uint32_t)sign << 31); /* tie to even: zero */
            return bits_f(((uint32_t)sign << 31) | 1u);
        }
        int dest = E + 149; /* bit position of MSB in a subnormal integer */
        int rsh = 63 - dest;
        uint64_t mant = window >> rsh;
        int round = (int)((window >> (rsh - 1)) & 1ull);
        uint64_t lowmask = (rsh >= 2) ? ((1ull << (rsh - 1)) - 1ull) : 0ull;
        int st = sticky || ((window & lowmask) != 0);
        if (round && (st || (mant & 1ull))) mant++;
        if (mant >= 0x800000ull) return bits_f(((uint32_t)sign << 31) | 0x00800000u);
        return bits_f(((uint32_t)sign << 31) | (uint32_t)mant);
    }

    uint32_t sig = (uint32_t)((window >> 40) & 0xffffffull);
    int round = (int)((window >> 39) & 1ull);
    int st = sticky || ((window & ((1ull << 39) - 1ull)) != 0);
    if (round && (st || (sig & 1u))) {
        sig++;
        if (sig == 0x1000000u) {
            sig >>= 1;
            E++;
        }
    }
    return pack_normal(sign, E, sig);
}

static float fma_finite(float c, float a, float b, int ftz) {
    uint32_t ua = f_bits(a), ub = f_bits(b), uc = f_bits(c);
    int sa = (int)(ua >> 31), sb = (int)(ub >> 31), sc = (int)(uc >> 31);
    int a0 = (ua & 0x7fffffffu) == 0;
    int b0 = (ub & 0x7fffffffu) == 0;
    int c0 = (uc & 0x7fffffffu) == 0;
    int sp = sa ^ sb;
    if (a0 || b0) {
        if (c0) {
            if (sp && sc) return bits_f(0x80000000u);
            return bits_f(0);
        }
        return c;
    }
    if (c0) {
        /* c is a zero; result is the product, one rounding, then FTZ. */
    }

    int ea, eb, ec, s1, s2, s3;
    uint32_t ma, mb, mc;
    unpack_f(ua, &s1, &ea, &ma);
    unpack_f(ub, &s2, &eb, &mb);
    (void)s1;
    (void)s2;
    uint64_t pm = (uint64_t)ma * (uint64_t)mb;
    int exp_p = ea + eb - 46; /* value = pm * 2^exp_p */
    int exp_c = 0;
    uint32_t mantc = 0;
    if (!c0) {
        unpack_f(uc, &s3, &ec, &mc);
        (void)s3;
        mantc = mc;
        exp_c = ec - 23;
    }

    int base = exp_p;
    if (!c0 && exp_c < base) base = exp_c;

    uint64_t Ap[8], Ac[8], sum[8];
    big_place(Ap, pm, exp_p - base);
    if (c0) memset(Ac, 0, sizeof Ac);
    else big_place(Ac, mantc, exp_c - base);

    int sign;
    if (c0 || sp == sc) {
        big_add(sum, Ap, Ac);
        sign = sp;
    } else {
        int cmp = big_cmp(Ap, Ac);
        if (cmp == 0) return bits_f(0);
        if (cmp > 0) {
            big_sub(sum, Ap, Ac);
            sign = sp;
        } else {
            big_sub(sum, Ac, Ap);
            sign = sc;
        }
    }
    return round_acc(sum, base, sign, ftz);
}

static float ffma(float c, float a, float b, int ftz) {
    uint32_t uc = f_bits(c), ua = f_bits(a), ub = f_bits(b);
    if (is_nan_u(uc) || is_nan_u(ua) || is_nan_u(ub)) {
        if (is_nan_u(uc) && !is_snan_u(uc)) {
            uint32_t za = ua, zb = ub;
            if (ftz) {
                if (is_sub_u(za)) za &= 0x80000000u;
                if (is_sub_u(zb)) zb &= 0x80000000u;
            }
            int a_zero = (za & 0x7fffffffu) == 0;
            int b_zero = (zb & 0x7fffffffu) == 0;
            int a_inf = (za & 0x7fffffffu) == 0x7f800000u;
            int b_inf = (zb & 0x7fffffffu) == 0x7f800000u;
            if ((a_inf && b_zero) || (b_inf && a_zero)) return def_nan();
        }
        if (is_snan_u(uc)) return quiet_f(uc);
        if (is_snan_u(ua)) return quiet_f(ua);
        if (is_snan_u(ub)) return quiet_f(ub);
        if (is_nan_u(uc)) return c;
        if (is_nan_u(ua)) return a;
        return b;
    }
    if (ftz) {
        if (is_sub_u(uc)) {
            c = bits_f(uc & 0x80000000u);
            uc = f_bits(c);
        }
        if (is_sub_u(ua)) {
            a = bits_f(ua & 0x80000000u);
            ua = f_bits(a);
        }
        if (is_sub_u(ub)) {
            b = bits_f(ub & 0x80000000u);
            ub = f_bits(b);
        }
    }
    int a0 = (ua & 0x7fffffffu) == 0;
    int b0 = (ub & 0x7fffffffu) == 0;
    int ai = (ua & 0x7fffffffu) == 0x7f800000u;
    int bi = (ub & 0x7fffffffu) == 0x7f800000u;
    int ci = (uc & 0x7fffffffu) == 0x7f800000u;
    if ((ai && b0) || (bi && a0)) return def_nan();
    if (ai || bi) {
        uint32_t sp = (ua ^ ub) & 0x80000000u;
        if (ci && ((uc & 0x80000000u) != sp)) return def_nan();
        return bits_f(sp | 0x7f800000u);
    }
#if defined(__FMA__)
    (void)ftz;
    float r = _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
    if (is_nan_u(f_bits(r))) return def_nan();
    return r;
#else
    return fma_finite(c, a, b, ftz);
#endif
}

/* Exact product in [2^-126 - 2^-150, 2^-126). Subnormal inputs flush first, so exponent 0 is out. */
static int prod_is_narrow(uint32_t ua, uint32_t ub) {
    uint32_t ea = (ua >> 23) & 255u;
    uint32_t eb = (ub >> 23) & 255u;
    if (ea - 1u > 125u || eb - 1u > 125u) return 0;
    if (ea + eb != 127u) return 0;
    uint32_t ma = (ua & 0x7fffffu) | 0x800000u;
    uint32_t mb = (ub & 0x7fffffu) | 0x800000u;
    uint64_t p = (uint64_t)ma * (uint64_t)mb;
    return (p >> 23) == 0xffffffu;
}

static int exp_pairable(uint32_t u) {
    uint32_t e = (u >> 23) & 255u;
    return e - 1u <= 125u;
}

/* |c| = 1 never lands in the window: a binary32 product near 1 sits on a grid no finer than 2^-47. */
static int fma_is_narrow(uint32_t uc, uint32_t ua, uint32_t ub) {
    if ((uc & 0x7fffffffu) == 0x3f800000u) return 0;
    if (is_sub_u(uc)) uc &= 0x80000000u;
    if (is_sub_u(ua)) ua &= 0x80000000u;
    if (is_sub_u(ub)) ub &= 0x80000000u;
    if (is_nan_u(ua) || is_nan_u(ub) || is_nan_u(uc)) return 0;
    if ((ua & 0x7fffffffu) == 0x7f800000u || (ub & 0x7fffffffu) == 0x7f800000u ||
        (uc & 0x7fffffffu) == 0x7f800000u)
        return 0;
    if ((ua & 0x7fffffffu) == 0 || (ub & 0x7fffffffu) == 0) return 0;
    if ((uc & 0x7fffffffu) == 0) return prod_is_narrow(ua, ub);
    if (((ua ^ ub) >> 31) == (uc >> 31)) return 0; /* same sign: |c| + |p| >= 2^-126 */

    int ea = (int)((ua >> 23) & 255u) - 127;
    int eb = (int)((ub >> 23) & 255u) - 127;
    int ec = (int)((uc >> 23) & 255u) - 127;
    uint64_t pm = (uint64_t)((ua & 0x7fffffu) | 0x800000u) * (uint64_t)((ub & 0x7fffffu) | 0x800000u);
    uint64_t cm = (uc & 0x7fffffu) | 0x800000u;
    int qp = ea + eb - 46;
    int qc = ec - 23;
    int q = qp < qc ? qp : qc;
    if (q > -150) q = -150;
    uint64_t C[8], P[8], Nv[8], Ev[8], lo[8], hi[8];
    big_place(C, cm, qc - q);
    big_place(P, pm, qp - q);
    big_place(Nv, 1, -126 - q);
    big_place(Ev, 1, -150 - q);
    big_sub(lo, C, Nv);
    big_add(hi, lo, Ev);
    if (big_cmp(P, lo) > 0 && big_cmp(P, hi) <= 0) return 1;
    big_add(hi, C, Nv);
    big_sub(lo, hi, Ev);
    return big_cmp(P, lo) >= 0 && big_cmp(P, hi) < 0;
}

static int mm_prod_narrow(__m128 a, __m128 b) {
    __m128i ia = _mm_castps_si128(a);
    __m128i ib = _mm_castps_si128(b);
    __m128i m255 = _mm_set1_epi32(255);
    __m128i ea = _mm_and_si128(_mm_srli_epi32(ia, 23), m255);
    __m128i eb = _mm_and_si128(_mm_srli_epi32(ib, 23), m255);
    __m128i ok = _mm_and_si128(_mm_cmpgt_epi32(ea, _mm_setzero_si128()),
                               _mm_cmpgt_epi32(_mm_set1_epi32(127), ea));
    ok = _mm_and_si128(ok, _mm_and_si128(_mm_cmpgt_epi32(eb, _mm_setzero_si128()),
                                          _mm_cmpgt_epi32(_mm_set1_epi32(127), eb)));
    ok = _mm_and_si128(ok, _mm_cmpeq_epi32(_mm_add_epi32(ea, eb), _mm_set1_epi32(127)));
    int mask = _mm_movemask_epi8(ok);
    if (mask == 0) return 0;
    __attribute__((aligned(16))) uint32_t as[4], bs[4];
    _mm_store_si128((__m128i *)as, ia);
    _mm_store_si128((__m128i *)bs, ib);
    if ((mask & 0x000f) && prod_is_narrow(as[0], bs[0])) return 1;
    if ((mask & 0x00f0) && prod_is_narrow(as[1], bs[1])) return 1;
    if ((mask & 0x0f00) && prod_is_narrow(as[2], bs[2])) return 1;
    if ((mask & 0xf000) && prod_is_narrow(as[3], bs[3])) return 1;
    return 0;
}

/* ---- spans ---- */

static int overlap(uint64_t a, uint64_t na, uint64_t b, uint64_t nb) {
    if (na == 0 || nb == 0) return 0;
    uint64_t ae = a + na;
    uint64_t be = b + nb;
    int aw = ae < a;
    int bw = be < b;
    if (!aw && !bw) return a < be && b < ae;
    if (aw && bw) return 1;
    if (aw) return b < ae || be > a;
    return a < be || ae > b;
}

static int exp_class(uint32_t u) {
    uint32_t e = (u >> 23) & 255u;
    if (e == 255u) return 2;
    if (e > 151u) return 1; /* unbiased exp > 24: an intermediate may overflow */
    return 0;
}

static void bump(int *m, uint32_t u) {
    int c = exp_class(u);
    if (c > *m) *m = c;
}

/* ---- velocity ---- */

/* 1: this particle is in the lift's flush class and nothing was stored. */
static int update_vel(uint8_t *vel, float w, float X, float Y, float Z, float Ax, float Ay, float Az,
                      float qx, float qy, float qz, float inv, float d, float nd, float Gx, float Gy,
                      float Gz, int ftz) {
    float QX = fadd(Ax, qx);
    float QZ = fadd(Az, qz);
    float QY = fadd(Ay, qy);
    float ex = fsub(X, QX);
    float ey = fsub(Y, QY);
    float ez = fsub(Z, QZ);
    float nx = nmul(inv, ex);
    float ny = nmul(inv, ey);
    float nz = nmul(inv, ez);
    if (ftz && (prod_is_narrow(f_bits(inv), f_bits(ex)) || prod_is_narrow(f_bits(inv), f_bits(ey)) ||
                prod_is_narrow(f_bits(inv), f_bits(ez))))
        return 1;
    float ux = fmul(d, nx);
    float uy = fmul(d, ny);
    float uz = fmul(d, nz);
    if (ftz && (prod_is_narrow(f_bits(d), f_bits(nx)) || prod_is_narrow(f_bits(d), f_bits(ny)) ||
                prod_is_narrow(f_bits(d), f_bits(nz))))
        return 1;
    float v0 = ld_f(vel + 0);
    float v1 = ld_f(vel + 4);
    float v2 = ld_f(vel + 8);
    float v3 = ld_f(vel + 12);
    float m0 = fmul(v0, nd);
    float m1 = fmul(v1, nd);
    float m2 = fmul(v2, nd);
    float m3 = fmul(v3, nd);
    if (ftz && (prod_is_narrow(f_bits(v0), f_bits(nd)) || prod_is_narrow(f_bits(v1), f_bits(nd)) ||
                prod_is_narrow(f_bits(v2), f_bits(nd)) || prod_is_narrow(f_bits(v3), f_bits(nd))))
        return 1;
    float r0 = fadd(v0, m0);
    float r1 = fadd(v1, m1);
    float r2 = fadd(v2, m2);
    float r3 = fadd(v3, m3);
    float wu0 = fmul(w, ux);
    float wu1 = fmul(w, uy);
    float wu2 = fmul(w, uz);
    if (ftz && (prod_is_narrow(f_bits(w), f_bits(ux)) || prod_is_narrow(f_bits(w), f_bits(uy)) ||
                prod_is_narrow(f_bits(w), f_bits(uz))))
        return 1;
    float cx = fmul(inv, wu0);
    float cy = fmul(inv, wu1);
    float cz = fmul(inv, wu2);
    if (ftz && (prod_is_narrow(f_bits(inv), f_bits(wu0)) || prod_is_narrow(f_bits(inv), f_bits(wu1)) ||
                prod_is_narrow(f_bits(inv), f_bits(wu2))))
        return 1;
    r0 = fadd(r0, cx);
    r1 = fadd(r1, cy);
    r2 = fadd(r2, cz);
    r3 = add_pzero(r3);
    float ngx = nmul(Gx, w);
    float ngy = nmul(Gy, w);
    float ngz = nmul(Gz, w);
    if (ftz && (prod_is_narrow(f_bits(Gx), f_bits(w)) || prod_is_narrow(f_bits(Gy), f_bits(w)) ||
                prod_is_narrow(f_bits(Gz), f_bits(w))))
        return 1;
    float hx = fmul(d, ngx);
    float hy = fmul(d, ngy);
    float hz = fmul(d, ngz);
    if (ftz && (prod_is_narrow(f_bits(d), f_bits(ngx)) || prod_is_narrow(f_bits(d), f_bits(ngy)) ||
                prod_is_narrow(f_bits(d), f_bits(ngz))))
        return 1;
    r0 = fadd(r0, hx);
    r1 = fadd(r1, hy);
    r2 = fadd(r2, hz);
    r3 = add_pzero(r3);
    st_f(vel + 0, r0);
    st_f(vel + 4, r1);
    st_f(vel + 8, r2);
    st_f(vel + 12, r3);
    return 0;
}

static __m128 fixnan(__m128 r, __m128 a, __m128 b, __m128 def) {
    __m128 rnan = _mm_cmpunord_ps(r, r);
    __m128 inan = _mm_or_ps(_mm_cmpunord_ps(a, a), _mm_cmpunord_ps(b, b));
    __m128 bad = _mm_andnot_ps(inan, rnan);
    return _mm_or_ps(_mm_and_ps(bad, def), _mm_andnot_ps(bad, r));
}

#define DAMP_LOOP(FIX)                                                                 \
    do {                                                                               \
        __m128 A = _mm_set_ps(0.f, Az, Ay, Ax);                                       \
        __m128 G = _mm_set_ps(0.f, Gz, Gy, Gx);                                       \
        __m128 invv = _mm_set1_ps(inv);                                               \
        __m128 dv = _mm_set1_ps(d);                                                   \
        __m128 ndv = _mm_set1_ps(nd);                                                 \
        __m128 sgn = _mm_set1_ps(-0.f);                                               \
        __m128 def = _mm_castsi128_ps(_mm_set1_epi32(0x7fc00000));                    \
        __m128 l3 = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));                   \
        int risk_inv = ftz && exp_pairable(f_bits(inv));                              \
        int risk_d = ftz && exp_pairable(f_bits(d));                                  \
        int risk_g = ftz && (exp_pairable(f_bits(Gx)) || exp_pairable(f_bits(Gy)) ||  \
                             exp_pairable(f_bits(Gz)));                               \
        for (uint32_t i = 0; i < count; i++) {                                        \
            const uint8_t *wp = wbase + (size_t)i * 16u;                              \
            uint32_t wb = ld_u32(wp);                                                 \
            if (w_is_zero(wb, ftz)) continue;                                         \
            const uint8_t *pp = pbase + (size_t)i * 16u;                              \
            const uint8_t *qp = qbase + (size_t)i * 16u;                              \
            uint8_t *vp = vbase + (size_t)i * 16u;                                    \
            __m128 p = _mm_and_ps(_mm_loadu_ps((const float *)pp), l3);               \
            __m128 q = _mm_and_ps(_mm_loadu_ps((const float *)qp), l3);               \
            __m128 XYZ = _mm_add_ps(A, p);                                            \
            __m128 Q = _mm_add_ps(A, q);                                              \
            __m128 e = _mm_sub_ps(XYZ, Q);                                            \
            if (FIX) e = fixnan(e, XYZ, Q, def);                                      \
            __m128 me = _mm_mul_ps(invv, e);                                          \
            if (FIX) me = fixnan(me, invv, e, def);                                   \
            __m128 ne = _mm_xor_ps(me, sgn);                                          \
            __m128 u = _mm_mul_ps(dv, ne);                                            \
            if (FIX) u = fixnan(u, dv, ne, def);                                      \
            __m128 wv = _mm_set1_ps(bits_f(wb));                                      \
            __m128 vel = _mm_loadu_ps((const float *)vp);                             \
            __m128 prod = _mm_mul_ps(vel, ndv);                                       \
            if (FIX) prod = fixnan(prod, vel, ndv, def);                              \
            __m128 r = _mm_add_ps(vel, prod);                                         \
            if (FIX) r = fixnan(r, vel, prod, def);                                   \
            __m128 wu = _mm_mul_ps(wv, u);                                            \
            if (FIX) wu = fixnan(wu, wv, u, def);                                     \
            __m128 c = _mm_mul_ps(invv, wu);                                          \
            if (FIX) c = fixnan(c, invv, wu, def);                                    \
            c = _mm_and_ps(c, l3);                                                    \
            __m128 r2 = _mm_add_ps(r, c);                                             \
            if (FIX) r2 = fixnan(r2, r, c, def);                                      \
            __m128 gw = _mm_mul_ps(G, wv);                                            \
            if (FIX) gw = fixnan(gw, G, wv, def);                                     \
            __m128 ng = _mm_xor_ps(gw, sgn);                                          \
            __m128 h = _mm_mul_ps(dv, ng);                                            \
            if (FIX) h = fixnan(h, dv, ng, def);                                      \
            h = _mm_and_ps(h, l3);                                                    \
            __m128 r3 = _mm_add_ps(r2, h);                                            \
            if (FIX) r3 = fixnan(r3, r2, h, def);                                     \
            if (ftz) {                                                                \
                int risk_w = ((wb >> 23) & 255u) - 1u <= 125u;                        \
                if ((risk_inv && mm_prod_narrow(invv, e)) ||                          \
                    (risk_d && (mm_prod_narrow(dv, ne) || mm_prod_narrow(vel, ndv) || \
                                mm_prod_narrow(dv, ng))) ||                           \
                    (risk_w && mm_prod_narrow(wv, u)) ||                              \
                    (risk_inv && mm_prod_narrow(invv, wu)) ||                         \
                    (risk_g && mm_prod_narrow(G, wv)))                                \
                    return i;                                                         \
            }                                                                         \
            _mm_storeu_ps((float *)vp, r3);                                           \
        }                                                                              \
    } while (0)

static uint32_t damp_fast(uint8_t *vbase, const uint8_t *wbase, const uint8_t *pbase, const uint8_t *qbase,
                          uint32_t count, float Ax, float Ay, float Az, float inv, float d, float nd, float Gx,
                          float Gy, float Gz, int ftz) {
    DAMP_LOOP(0);
    return count;
}

static uint32_t damp_fix(uint8_t *vbase, const uint8_t *wbase, const uint8_t *pbase, const uint8_t *qbase,
                         uint32_t count, float Ax, float Ay, float Az, float inv, float d, float nd, float Gx,
                         float Gy, float Gz, int ftz) {
    DAMP_LOOP(1);
    return count;
}

static uint32_t damp_scalar(uint8_t *vbase, const uint8_t *wbase, const uint8_t *pbase, const uint8_t *qbase,
                            uint32_t count, float Ax, float Ay, float Az, float inv, float d, float nd, float Gx,
                            float Gy, float Gz, int ftz) {
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *wp = wbase + (size_t)i * 16u;
        uint32_t wb = ld_u32(wp);
        if (w_is_zero(wb, ftz)) continue;
        const uint8_t *pp = pbase + (size_t)i * 16u;
        const uint8_t *qp = qbase + (size_t)i * 16u;
        float X = fadd(Ax, ld_f(pp + 0));
        float Y = fadd(Ay, ld_f(pp + 4));
        float Z = fadd(Az, ld_f(pp + 8));
        if (update_vel(vbase + (size_t)i * 16u, bits_f(wb), X, Y, Z, Ax, Ay, Az, ld_f(qp + 0), ld_f(qp + 4),
                       ld_f(qp + 8), inv, d, nd, Gx, Gy, Gz, ftz))
            return i;
    }
    return count;
}

static float blend_t(float rho, float floor, float X, float Y, float Z, float Px, float Py, float Pz, float Dx,
                     float Dy, float Dz, int ftz, int *narrow) {
    *narrow = 0;
    float m = fmax_s(rho, floor, ftz);
    float ey = fsub(Py, Y);
    float ex = fsub(Px, X);
    float ez = fsub(Pz, Z);
    float s = fmul(ey, Dy);
    if (ftz && prod_is_narrow(f_bits(ey), f_bits(Dy))) {
        *narrow = 1;
        return 0.f;
    }
    float s1 = ffma(s, Dx, ex, ftz);
    if (ftz && fma_is_narrow(f_bits(s), f_bits(Dx), f_bits(ex))) {
        *narrow = 1;
        return 0.f;
    }
    float s2 = ffma(s1, Dz, ez, ftz);
    if (ftz && fma_is_narrow(f_bits(s1), f_bits(Dz), f_bits(ez))) {
        *narrow = 1;
        return 0.f;
    }
    float den = fadd(m, m);
    float num = fadd(m, s2);
    float r = fdiv(num, den);
    if (flt(r, 0.f, ftz)) return 0.f;
    if (fgt(r, 1.f, ftz)) return 1.f;
    return r;
}

static void world_of(const uint8_t *pp, float Ax, float Ay, float Az, float *X, float *Y, float *Z) {
    *X = fadd(Ax, ld_f(pp + 0));
    *Y = fadd(Ay, ld_f(pp + 4));
    *Z = fadd(Az, ld_f(pp + 8));
}

int glue_damping(const GlueDampingCall *call, uint32_t *processed) {
    uint32_t count = call->count;
    if (count == 0 || count >= 0x80000000u) return GLUE_DAMPING_COUNT;

    uint64_t nbytes = (uint64_t)count << 4;
    const uint8_t *wbase = (const uint8_t *)call->read(call->weight, nbytes);
    const uint8_t *pbase = (const uint8_t *)call->read(call->position, nbytes);
    const uint8_t *qbase = (const uint8_t *)call->read(call->previous, nbytes);
    const uint8_t *sbase = (const uint8_t *)call->read(call->settings + 28u, 52u);
    uint8_t *vbase = (uint8_t *)call->write(call->velocity, nbytes);
    if (!wbase || !pbase || !qbase || !sbase || !vbase) return GLUE_DAMPING_RANGE;

    uint64_t set_a = call->settings + 28u;
    uint64_t stk_a = call->stack - 4096u;
    if (overlap(call->velocity, nbytes, call->weight, nbytes) ||
        overlap(call->velocity, nbytes, call->position, nbytes) ||
        overlap(call->velocity, nbytes, call->previous, nbytes) ||
        overlap(call->velocity, nbytes, set_a, 52u) ||
        overlap(call->velocity, nbytes, stk_a, 4496u) ||
        overlap(call->weight, nbytes, stk_a, 4496u) ||
        overlap(call->position, nbytes, stk_a, 4496u) ||
        overlap(call->previous, nbytes, stk_a, 4496u) || overlap(set_a, 52u, stk_a, 4496u))
        return GLUE_DAMPING_ALIAS;

    int ftz = call->flush_to_zero ? 1 : 0;
    uint32_t mx = _mm_getcsr();
    if (ftz) {
        uint32_t n = mx | 0x8040u;
        if (n != mx) _mm_setcsr(n);
    }

    float Ax = bits_f(call->anchor[0]);
    float Ay = bits_f(call->anchor[1]);
    float Az = bits_f(call->anchor[2]);
    float inv = bits_f(call->inv_step);
    float ns = bits_f(call->neg_strength);
    float floor = bits_f(call->radius_floor);
    float pa = bits_f(call->power_a);
    float pb = bits_f(call->power_b);
    float k = ld_f(sbase + 0);
    float Px = ld_f(sbase + 4);
    float Py = ld_f(sbase + 8);
    float Pz = ld_f(sbase + 12);
    float Dx = ld_f(sbase + 16);
    float Dy = ld_f(sbase + 20);
    float Dz = ld_f(sbase + 24);
    float Gx = ld_f(sbase + 40);
    float Gy = ld_f(sbase + 44);
    float Gz = ld_f(sbase + 48);

    const float one = 1.f;
    const float eps = bits_f(0x34000000u);
    float ga0 = fsub(one, k);
    uint32_t ga0b = f_bits(ga0);

    float d = ffma(one, fneg(pa), pb, ftz);
    if (ftz && fma_is_narrow(0x3f800000u, f_bits(pa) ^ 0x80000000u, f_bits(pb))) {
        _mm_setcsr(mx);
        return GLUE_DAMPING_NARROW;
    }
    int moves = fgt(d, eps, ftz);
    float nd = fneg(d);
    int blend = call->blend != 0;

    if (!blend) {
        uint32_t n = count;
        if (moves) {
            int mode = 0;
            bump(&mode, f_bits(Ax));
            bump(&mode, f_bits(Ay));
            bump(&mode, f_bits(Az));
            bump(&mode, f_bits(inv));
            bump(&mode, f_bits(d));
            bump(&mode, f_bits(Gx));
            bump(&mode, f_bits(Gy));
            bump(&mode, f_bits(Gz));
            for (uint32_t i = 0; i < count && mode < 2; i++) {
                uint32_t wb = ld_u32(wbase + (size_t)i * 16u);
                bump(&mode, wb);
                if (w_is_zero(wb, ftz)) continue;
                const uint8_t *pp = pbase + (size_t)i * 16u;
                const uint8_t *qp = qbase + (size_t)i * 16u;
                const uint8_t *vp = vbase + (size_t)i * 16u;
                bump(&mode, ld_u32(pp + 0));
                bump(&mode, ld_u32(pp + 4));
                bump(&mode, ld_u32(pp + 8));
                bump(&mode, ld_u32(qp + 0));
                bump(&mode, ld_u32(qp + 4));
                bump(&mode, ld_u32(qp + 8));
                bump(&mode, ld_u32(vp + 0));
                bump(&mode, ld_u32(vp + 4));
                bump(&mode, ld_u32(vp + 8));
                bump(&mode, ld_u32(vp + 12));
            }
            if (mode == 0)
                n = damp_fast(vbase, wbase, pbase, qbase, count, Ax, Ay, Az, inv, d, nd, Gx, Gy, Gz, ftz);
            else if (mode == 1)
                n = damp_fix(vbase, wbase, pbase, qbase, count, Ax, Ay, Az, inv, d, nd, Gx, Gy, Gz, ftz);
            else
                n = damp_scalar(vbase, wbase, pbase, qbase, count, Ax, Ay, Az, inv, d, nd, Gx, Gy, Gz, ftz);
        }
        _mm_setcsr(mx);
        if (n == 0) return GLUE_DAMPING_NARROW;
        *processed = n;
        return GLUE_DAMPING_DONE;
    }

    /* Blend: walk until ga/gb bits change, or a particle is in the flush class. */
    {
        uint32_t n = count;
        uint32_t gb0b = 0;
        int have = 0;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *wp = wbase + (size_t)i * 16u;
            uint32_t wb = ld_u32(wp);
            if (w_is_zero(wb, ftz)) continue;
            const uint8_t *pp = pbase + (size_t)i * 16u;
            float X, Y, Z;
            world_of(pp, Ax, Ay, Az, &X, &Y, &Z);
            int nr = 0;
            float t = blend_t(ld_f(wp + 8), floor, X, Y, Z, Px, Py, Pz, Dx, Dy, Dz, ftz, &nr);
            if (nr) {
                n = i;
                break;
            }
            float gb = ffma(one, ns, t, ftz);
            if (ftz && fma_is_narrow(0x3f800000u, f_bits(ns), f_bits(t))) {
                n = i;
                break;
            }
            if (!have) {
                gb0b = f_bits(gb);
                have = 1;
            } else if (ga0b != f_bits(fsub(one, k)) || f_bits(gb) != gb0b) {
                n = i;
                break;
            }
            if (moves) {
                const uint8_t *qp = qbase + (size_t)i * 16u;
                if (update_vel(vbase + (size_t)i * 16u, bits_f(wb), X, Y, Z, Ax, Ay, Az, ld_f(qp + 0),
                               ld_f(qp + 4), ld_f(qp + 8), inv, d, nd, Gx, Gy, Gz, ftz)) {
                    n = i;
                    break;
                }
            }
        }
        _mm_setcsr(mx);
        if (n == 0) return GLUE_DAMPING_NARROW;
        *processed = n;
        return GLUE_DAMPING_DONE;
    }
}
