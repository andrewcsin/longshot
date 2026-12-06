/* Host kernels for three physics-glue leaves. Evaluation order follows SPEC.md.
   No fused multiply-add: every product is rounded before it is added.
   A call outside the routine's class is declined (nothing written), which also
   declines SPEC.md 0's flush-boundary class. The box's nudged zero bounds are
   the one outside-K case that is still done. */
#include "glue_kernels.h"

#include <immintrin.h>
#include <string.h>

#define GLUE_INLINE static inline __attribute__((always_inline))

GLUE_INLINE __m128 load_ps(const uint8_t *p)
{
    return _mm_loadu_ps((const float *)(const void *)p);
}

GLUE_INLINE void store_ps(uint8_t *p, __m128 v)
{
    _mm_storeu_ps((float *)(void *)p, v);
}

GLUE_INLINE float lf0(__m128 v) { return _mm_cvtss_f32(v); }
GLUE_INLINE float lf1(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1))); }
GLUE_INLINE float lf2(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2))); }

GLUE_INLINE __m128 pack4(float x, float y, float z, float w)
{
    return _mm_set_ps(w, z, y, x);
}

GLUE_INLINE uint32_t f2u(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

GLUE_INLINE float u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* Single in K: zero, or biased exponent 64..189 ([2^-63, 2^63)). */
GLUE_INLINE int k_f32(float f)
{
    uint32_t mag = f2u(f) & 0x7fffffffu;
    if (mag == 0u)
        return 1;
    uint32_t e = mag >> 23;
    return e >= 64u && e <= 189u;
}

/* Per-lane mask, 0 or -1. Signed compares are valid: magnitudes fit in int32.
   In K when the word is zero or its magnitude is in [2^-63, 2^63). */
GLUE_INLINE __m128i kmask_ps(__m128 v)
{
    __m128i mag = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i zero = _mm_cmpeq_epi32(mag, _mm_setzero_si128());
    __m128i ge = _mm_cmpgt_epi32(mag, _mm_set1_epi32(0x1fffffff)); /* >= 2^-63 */
    __m128i lt = _mm_cmplt_epi32(mag, _mm_set1_epi32(0x5f000000)); /* < 2^63 */
    return _mm_or_si128(zero, _mm_and_si128(ge, lt));
}

/* Lane 3 is unused by the check (matrix column padding, or a result that is not an operand). */
GLUE_INLINE __m128i kmask_lo3(__m128 v)
{
    return _mm_or_si128(kmask_ps(v), _mm_setr_epi32(0, 0, 0, -1));
}

GLUE_INLINE int mask_full(__m128i m)
{
    return _mm_movemask_epi8(m) == 0xFFFF;
}

GLUE_INLINE __m128 sel_ps(__m128 a, __m128 b, __m128 mask)
{
    return _mm_or_ps(_mm_and_ps(mask, a), _mm_andnot_ps(mask, b));
}

/* NaN or subnormal in any lane. Infinities and zeros are not. */
GLUE_INLINE int has_nan_or_sub(__m128 v)
{
    __m128i mag = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i subn = _mm_and_si128(_mm_cmpgt_epi32(mag, _mm_setzero_si128()),
                                 _mm_cmplt_epi32(mag, _mm_set1_epi32(0x00800000)));
    __m128i nan = _mm_cmpgt_epi32(mag, _mm_set1_epi32(0x7f800000));
    return _mm_movemask_epi8(_mm_or_si128(subn, nan)) != 0;
}

/* Double in K: zero, or biased exponent 960..1085. */
GLUE_INLINE int k_f64(uint64_t bits)
{
    uint64_t mag = bits & 0x7fffffffffffffffULL;
    return mag == 0ull || (mag >= 0x3C00000000000000ULL && mag < 0x43E0000000000000ULL);
}

/* After the outward nudge: in K, or the subnormal pattern of a nudged zero. */
GLUE_INLINE int k_f64_nudged(uint64_t bits)
{
    uint64_t mag = bits & 0x7fffffffffffffffULL;
    if (mag == 0x10000000ULL)
        return 1;
    return mag == 0ull || (mag >= 0x3C00000000000000ULL && mag < 0x43E0000000000000ULL);
}

GLUE_INLINE uint64_t nudge_lo(uint64_t bits)
{
    uint64_t mag = bits & 0x7fffffffffffffffULL;
    /* lo <= 0, both zeros included: step the pattern up (further out, or +0x10000000). */
    if ((bits >> 63) || mag == 0ull)
        return bits + 0x10000000ULL;
    return bits - 0x10000000ULL;
}

GLUE_INLINE uint64_t nudge_hi(uint64_t bits)
{
    uint64_t mag = bits & 0x7fffffffffffffffULL;
    /* hi >= 0, both zeros included. A negative nonzero steps down (towards +inf). */
    if ((bits >> 63) && mag != 0ull)
        return bits - 0x10000000ULL;
    return bits + 0x10000000ULL;
}

/* SPEC.md 3.2: eight-byte pieces, this read/write order, so a partial overlap is exact. */
GLUE_INLINE void copy_empty_box(const uint8_t *box, uint8_t *out)
{
    uint64_t p1, p3, p0, p2;
    memcpy(&p3, box + 24, 8);
    memcpy(&p1, box + 8, 8);
    memcpy(out + 8, &p1, 8);
    memcpy(out + 24, &p3, 8);
    __asm__ __volatile__("" ::: "memory");
    memcpy(&p0, box + 0, 8);
    memcpy(&p2, box + 16, 8);
    memcpy(out + 16, &p2, 8);
    memcpy(out + 0, &p0, 8);
}

GLUE_INLINE void pd_bits(__m128d v, uint64_t *lo, uint64_t *hi)
{
    _Alignas(16) uint64_t t[2];
    _mm_store_si128((__m128i *)t, _mm_castpd_si128(v));
    *lo = t[0];
    *hi = t[1];
}

/* ---- quaternion -------------------------------------------------------- */

int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, int fz, uint32_t *fpsr)
{
    (void)fz;
    (void)fpsr;

    __m128 col0 = load_ps(m);
    __m128 col1 = load_ps(m + 16);
    __m128 col2 = load_ps(m + 32);

    __m128i ok = kmask_lo3(col0);
    ok = _mm_and_si128(ok, kmask_lo3(col1));
    ok = _mm_and_si128(ok, kmask_lo3(col2));
    if (!mask_full(ok))
        return 0;

    float a0 = lf0(col0), a1 = lf1(col0), a2 = lf2(col0);
    float b0 = lf0(col1), b1 = lf1(col1), b2 = lf2(col1);
    float c0 = lf0(col2), c1 = lf1(col2), c2 = lf2(col2);

    /* Both Shepperd arms. Only the selected arm's values are stored; the other
       arm's results are discarded and do not reach the output. */
    float P = a0 + b1;
    float D = a1 - b0;
    float T = c2 + 1.0f;
    float M = a0 - b1;
    float S = a1 + b0;
    float U = 1.0f - c2;
    float azcx = a2 + c0;
    float bzcy = b2 + c1;
    float bz_cy = b2 - c1;
    float cx_az = c0 - a2;

    __m128 q_ge_lt = pack4(azcx, bzcy, T - P, D);
    __m128 q_ge_ge = pack4(bz_cy, cx_az, D, P + T);
    __m128 q_lt_gt = pack4(M + U, S, azcx, bz_cy);
    __m128 q_lt_le = pack4(S, U - M, bzcy, cx_az);

    __m128 nby = _mm_set1_ps(-b1);
    __m128 ax = _mm_set1_ps(a0);
    __m128 by = _mm_set1_ps(b1);
    __m128 cz = _mm_set1_ps(c2);
    __m128 m_lt = _mm_cmpgt_ps(nby, ax);              /* a.x < -b.y */
    __m128 m_gt = _mm_cmpgt_ps(ax, by);               /* a.x > b.y */
    __m128 m_cz = _mm_cmpgt_ps(_mm_setzero_ps(), cz); /* c.z < 0 */

    __m128 q_ge = sel_ps(q_ge_lt, q_ge_ge, m_lt);
    __m128 q_lt = sel_ps(q_lt_gt, q_lt_le, m_gt);
    __m128 q = sel_ps(q_lt, q_ge, m_cz);

    if (!mask_full(kmask_ps(q)))
        return 0;

    __m128 sq = _mm_mul_ps(q, q);
    __m128 sh = _mm_shuffle_ps(sq, sq, _MM_SHUFFLE(2, 3, 0, 1));
    __m128 pair = _mm_add_ps(sq, sh); /* lane0 = q0^2+q1^2, lane2 = q2^2+q3^2 */
    __m128 nvec = _mm_add_ss(pair, _mm_movehl_ps(pair, pair));
    uint32_t nb = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(nvec));
    if ((nb & 0x7f800000u) == 0x7f800000u)
        return 0;

    __m128 outv;
    if ((nb & 0x7f800000u) == 0u) {
        outv = _mm_mul_ps(q, _mm_setzero_ps());
    } else {
        __m128 r = _mm_sqrt_ss(nvec);
        if (!k_f32(lf0(r)))
            return 0;
        r = _mm_shuffle_ps(r, r, _MM_SHUFFLE(0, 0, 0, 0));
        outv = _mm_div_ps(q, r);
    }
    store_ps(out, outv);
    return 1;
}

/* ---- box --------------------------------------------------------------- */

GLUE_INLINE int bound_to_f(uint64_t bits, float *dst, int *zero_flag)
{
    uint64_t mag = bits & 0x7fffffffffffffffULL;
    if (mag == 0x10000000ULL) {
        *zero_flag = 1;
        *dst = u2f((uint32_t)(bits >> 32) & 0x80000000u);
        return 1;
    }
    double d;
    memcpy(&d, &bits, 8);
    *dst = (float)d;
    return 1;
}

int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out,
                       const uint8_t *half, const uint8_t *bias, int fz, uint32_t *fpsr)
{
    __m128 lo = load_ps(box);
    __m128 hi = load_ps(box + 16);

    /* 3.1: a NaN or a subnormal in any of the eight lanes is outside the class. */
    if (has_nan_or_sub(lo) || has_nan_or_sub(hi))
        return 0;

    int gt = _mm_movemask_ps(_mm_cmpgt_ps(lo, hi));
    if (gt & 7) {
        copy_empty_box(box, out);
        return 1;
    }

    __m128 A = load_ps(xf);
    __m128 B = load_ps(xf + 0x10);
    __m128 G = load_ps(xf + 0x20);
    __m128 t = load_ps(xf + 0x30);

    float o0, o1, o2, h0, h1, b0, b1;
    memcpy(&o0, xf + 0x40, 4);
    memcpy(&o1, xf + 0x44, 4);
    memcpy(&o2, xf + 0x48, 4);
    memcpy(&h0, half, 4);
    memcpy(&h1, half + 4, 4);
    memcpy(&b0, bias, 4);
    memcpy(&b1, bias + 4, 4);

    __m128 hv = pack4(h0, h1, h0, h1);
    __m128 bv = pack4(b0, b1, b0, b1);
    __m128 ov = pack4(o0, o1, o2, o2);

    __m128 s = _mm_add_ps(lo, hi);
    __m128 d = _mm_sub_ps(hi, lo);
    __m128 c = _mm_mul_ps(s, hv);
    __m128 e = _mm_mul_ps(d, hv);

    __m128 c0 = _mm_shuffle_ps(c, c, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 c1 = _mm_shuffle_ps(c, c, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 c2 = _mm_shuffle_ps(c, c, _MM_SHUFFLE(2, 2, 2, 2));
    __m128 e0 = _mm_shuffle_ps(e, e, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 e1 = _mm_shuffle_ps(e, e, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 e2 = _mm_shuffle_ps(e, e, _MM_SHUFFLE(2, 2, 2, 2));

    __m128 Ac = _mm_mul_ps(A, c0);
    __m128 Bc = _mm_mul_ps(B, c1);
    __m128 Gc = _mm_mul_ps(G, c2);
    __m128 sumAB = _mm_add_ps(Ac, Bc);
    __m128 C = _mm_add_ps(Gc, sumAB); /* G*c2 + (A*c0 + B*c1) */

    __m128 am = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    __m128 Ae = _mm_and_ps(_mm_mul_ps(A, e0), am);
    __m128 Be = _mm_and_ps(_mm_mul_ps(B, e1), am);
    __m128 Ge = _mm_and_ps(_mm_mul_ps(G, e2), am);
    __m128 sum_bv = _mm_add_ps(bv, Ae);
    __m128 sum_bg = _mm_add_ps(Be, Ge);
    __m128 E = _mm_add_ps(sum_bv, sum_bg); /* (bv + |A*e0|) + (|B*e1| + |G*e2|) */

    __m128i ok = kmask_ps(lo);
    ok = _mm_and_si128(ok, kmask_ps(hi));
    ok = _mm_and_si128(ok, kmask_ps(s));
    ok = _mm_and_si128(ok, kmask_ps(d));
    ok = _mm_and_si128(ok, kmask_ps(hv));
    ok = _mm_and_si128(ok, kmask_ps(bv));
    ok = _mm_and_si128(ok, kmask_lo3(c)); /* c3 is a result only */
    ok = _mm_and_si128(ok, kmask_lo3(e));
    ok = _mm_and_si128(ok, kmask_ps(A));
    ok = _mm_and_si128(ok, kmask_ps(B));
    ok = _mm_and_si128(ok, kmask_ps(G));
    ok = _mm_and_si128(ok, kmask_ps(Ac));
    ok = _mm_and_si128(ok, kmask_ps(Bc));
    ok = _mm_and_si128(ok, kmask_ps(Gc));
    ok = _mm_and_si128(ok, kmask_ps(sumAB));
    ok = _mm_and_si128(ok, kmask_ps(C));
    ok = _mm_and_si128(ok, kmask_ps(Ae));
    ok = _mm_and_si128(ok, kmask_ps(Be));
    ok = _mm_and_si128(ok, kmask_ps(Ge));
    ok = _mm_and_si128(ok, kmask_ps(sum_bv));
    ok = _mm_and_si128(ok, kmask_ps(sum_bg));
    ok = _mm_and_si128(ok, kmask_ps(E));
    ok = _mm_and_si128(ok, kmask_ps(t));
    ok = _mm_and_si128(ok, kmask_ps(ov));
    if (!mask_full(ok))
        return 0;

    __m128d base01 = _mm_add_pd(_mm_cvtps_pd(t), _mm_cvtps_pd(ov));
    __m128d X01 = _mm_add_pd(base01, _mm_cvtps_pd(C));
    __m128d Ed01 = _mm_cvtps_pd(E);
    __m128d lo01 = _mm_sub_pd(X01, Ed01);
    __m128d hi01 = _mm_add_pd(X01, Ed01);

    __m128 t23 = _mm_movehl_ps(t, t);
    __m128 o23 = _mm_movehl_ps(ov, ov);
    __m128 C23 = _mm_movehl_ps(C, C);
    __m128 E23 = _mm_movehl_ps(E, E);
    __m128d base23 = _mm_add_pd(_mm_cvtps_pd(t23), _mm_cvtps_pd(o23));
    __m128d X23 = _mm_add_pd(base23, _mm_cvtps_pd(C23));
    __m128d Ed23 = _mm_cvtps_pd(E23);
    __m128d lo23 = _mm_sub_pd(X23, Ed23);
    __m128d hi23 = _mm_add_pd(X23, Ed23);

    uint64_t base_b[4], X_b[4], lo_b[4], hi_b[4];
    pd_bits(base01, &base_b[0], &base_b[1]);
    pd_bits(base23, &base_b[2], &base_b[3]);
    pd_bits(X01, &X_b[0], &X_b[1]);
    pd_bits(X23, &X_b[2], &X_b[3]);
    pd_bits(lo01, &lo_b[0], &lo_b[1]);
    pd_bits(lo23, &lo_b[2], &lo_b[3]);
    pd_bits(hi01, &hi_b[0], &hi_b[1]);
    pd_bits(hi23, &hi_b[2], &hi_b[3]);

    float ob[8];
    int zero_flag = 0;
    for (int i = 0; i < 4; i++) {
        if (!k_f64(base_b[i]) || !k_f64(X_b[i]) || !k_f64(lo_b[i]) || !k_f64(hi_b[i]))
            return 0;
        uint64_t lp = nudge_lo(lo_b[i]);
        uint64_t hp = nudge_hi(hi_b[i]);
        if (!k_f64_nudged(lp) || !k_f64_nudged(hp))
            return 0;
        bound_to_f(lp, &ob[i], &zero_flag);
        bound_to_f(hp, &ob[4 + i], &zero_flag);
    }

    memcpy(out, ob, 32);
    if (zero_flag)
        *fpsr |= fz ? GLUE_FPSR_IDC : GLUE_FPSR_UFC;
    return 1;
}

/* ---- QsTransform point ------------------------------------------------- */

int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out,
                      const uint8_t *half, int fz, uint32_t *fpsr)
{
    (void)fz;
    (void)fpsr;

    __m128 t = load_ps(xf);
    __m128 qv = load_ps(xf + 16);
    __m128 sv = load_ps(xf + 32);
    __m128 pv = load_ps(p);

    float h0, h1;
    memcpy(&h0, half, 4);
    memcpy(&h1, half + 4, 4);

    __m128 sp = _mm_mul_ps(pv, sv);
    __m128 wdup = _mm_shuffle_ps(qv, qv, _MM_SHUFFLE(3, 3, 3, 3));
    float ww = lf0(wdup) * lf0(wdup);
    __m128 kv = pack4(ww - h0, ww - h1, ww - h0, ww - h1);

    /* dot = (x*sp0 + y*sp1) + z*sp2. Lane 3 of qp is w*sp3, a status-only result. */
    __m128 qp = _mm_mul_ps(qv, sp);
    __m128 sum01v = _mm_add_ss(qp, _mm_shuffle_ps(qp, qp, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 dotv = _mm_add_ss(sum01v, _mm_shuffle_ps(qp, qp, _MM_SHUFFLE(2, 2, 2, 2)));
    __m128 dotb = _mm_shuffle_ps(dotv, dotv, _MM_SHUFFLE(0, 0, 0, 0));

    __m128 spk = _mm_mul_ps(sp, kv);
    __m128 qdot = _mm_mul_ps(qv, dotb);
    __m128 a = _mm_add_ps(spk, qdot);

    /* X = q.xyz × sp.xyz, with the products kept so their class can be checked.
       Lane 3 of each product is w*sp3 and is not an operand; it is cleared before
       r3 = (+0) * w. */
    __m128 q_yzx = _mm_shuffle_ps(qv, qv, _MM_SHUFFLE(3, 0, 2, 1));
    __m128 s_zxy = _mm_shuffle_ps(sp, sp, _MM_SHUFFLE(3, 1, 0, 2));
    __m128 q_zxy = _mm_shuffle_ps(qv, qv, _MM_SHUFFLE(3, 1, 0, 2));
    __m128 s_yzx = _mm_shuffle_ps(sp, sp, _MM_SHUFFLE(3, 0, 2, 1));
    __m128 left = _mm_mul_ps(q_yzx, s_zxy);  /* y*sp2, z*sp0, x*sp1, w*sp3 */
    __m128 right = _mm_mul_ps(q_zxy, s_yzx); /* z*sp1, x*sp2, y*sp0, w*sp3 */
    __m128 X = _mm_sub_ps(left, right);
    __m128 Xz = _mm_and_ps(X, _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)));
    __m128 r = _mm_mul_ps(Xz, wdup);

    __m128 v = _mm_add_ps(a, r);
    __m128 vv = _mm_add_ps(v, v);
    __m128 result = _mm_add_ps(t, vv);

    /* Status-only operands w*sp1 and sp3*y. The difference itself is not an operand. */
    __m128 wsp1v = _mm_mul_ss(wdup, _mm_shuffle_ps(sp, sp, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 sp3yv = _mm_mul_ss(_mm_shuffle_ps(sp, sp, _MM_SHUFFLE(3, 3, 3, 3)),
                              _mm_shuffle_ps(qv, qv, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 tail = pack4(ww, lf0(sum01v), lf0(dotv), lf0(wsp1v));
    __m128 tail2 = pack4(h0, h1, lf0(sp3yv), 0.0f);

    __m128i ok = kmask_ps(t);
    ok = _mm_and_si128(ok, kmask_ps(qv));
    ok = _mm_and_si128(ok, kmask_ps(sv));
    ok = _mm_and_si128(ok, kmask_ps(pv));
    ok = _mm_and_si128(ok, kmask_ps(sp));
    ok = _mm_and_si128(ok, kmask_ps(kv));
    ok = _mm_and_si128(ok, kmask_lo3(qp));
    ok = _mm_and_si128(ok, kmask_ps(spk));
    ok = _mm_and_si128(ok, kmask_ps(qdot));
    ok = _mm_and_si128(ok, kmask_ps(a));
    ok = _mm_and_si128(ok, kmask_lo3(left));
    ok = _mm_and_si128(ok, kmask_lo3(right));
    ok = _mm_and_si128(ok, kmask_lo3(X));
    ok = _mm_and_si128(ok, kmask_ps(r));
    ok = _mm_and_si128(ok, kmask_ps(v));
    ok = _mm_and_si128(ok, kmask_ps(vv));
    ok = _mm_and_si128(ok, kmask_ps(tail));
    ok = _mm_and_si128(ok, kmask_ps(tail2));
    if (!mask_full(ok))
        return 0;

    store_ps(out, result);
    return 1;
}
