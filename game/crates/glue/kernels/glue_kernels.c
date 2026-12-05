/* Host kernels for three physics-glue leaves. Byte-exact inside the spec's classes. */
#include "glue_kernels.h"
#include <immintrin.h>
#include <string.h>

#define GLUE_NO(n) return 0

#if defined(__GNUC__)
#define GLUE_LIKELY(x) __builtin_expect(!!(x), 1)
#else
#define GLUE_LIKELY(x) (x)
#endif

static inline void glue_barrier(void) {
    __asm__ __volatile__("" ::: "memory");
}

static inline int f32_in_k(uint32_t u) {
    uint32_t a = u & 0x7fffffffu;
    uint32_t exp = a >> 23;
    if (exp == 0u)
        return a == 0u;
    return exp >= 64u && exp <= 189u;
}

static inline int f64_in_k(uint64_t u) {
    uint64_t a = u & 0x7fffffffffffffffULL;
    uint32_t exp = (uint32_t)(a >> 52);
    if (exp == 0u)
        return a == 0ull;
    return exp >= 960u && exp <= 1085u;
}

static inline int all4_in_k(__m128 v) {
    __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i exp = _mm_srli_epi32(a, 23);
    __m128i is0 = _mm_cmpeq_epi32(a, _mm_setzero_si128());
    __m128i ge = _mm_cmpgt_epi32(exp, _mm_set1_epi32(63));
    __m128i le = _mm_cmpgt_epi32(_mm_set1_epi32(190), exp);
    __m128i ok = _mm_or_si128(is0, _mm_and_si128(ge, le));
    return _mm_movemask_epi8(ok) == 0xffff;
}

/* Lane 3 is forced to +0 so only lanes 0..2 are tested. */
static inline int lanes3_in_k(__m128 v) {
    __m128i m = _mm_set_epi32(0, -1, -1, -1);
    return all4_in_k(_mm_and_ps(v, _mm_castsi128_ps(m)));
}

/* Lane 3 raises no IDC, UFC, OFC or IOC when it is zero or an ordinary normal. */
static inline int lane3_quiet(__m128 v) {
    uint32_t bits = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(_mm_shuffle_ps(v, v, 3)));
    uint32_t exp = (bits >> 23) & 255u;
    uint32_t man = bits & 0x7fffffu;
    if (exp == 255u)
        return 0;
    if (exp == 0u && man != 0u)
        return 0;
    return 1;
}

static inline int ss_in_k(__m128 v) {
    return f32_in_k((uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v)));
}

static inline int f32s_in_k(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return f32_in_k(u);
}

static inline int cmp4_ok(__m128 v) {
    __m128i bits = _mm_castps_si128(v);
    __m128i exp = _mm_and_si128(_mm_srli_epi32(bits, 23), _mm_set1_epi32(255));
    __m128i man = _mm_and_si128(bits, _mm_set1_epi32(0x7fffff));
    __m128i zero = _mm_setzero_si128();
    __m128i man0 = _mm_cmpeq_epi32(man, zero);
    __m128i exp0 = _mm_cmpeq_epi32(exp, zero);
    __m128i expF = _mm_cmpeq_epi32(exp, _mm_set1_epi32(255));
    __m128i mann = _mm_cmpeq_epi32(man0, zero);
    __m128i bad = _mm_and_si128(mann, _mm_or_si128(exp0, expF));
    return _mm_movemask_epi8(bad) == 0;
}

static inline int pd2_in_k(__m128d v) {
    __m128i b = _mm_castpd_si128(v);
    uint64_t u0 = (uint64_t)_mm_cvtsi128_si64(b);
    uint64_t u1 = (uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(b, b));
    return f64_in_k(u0) && f64_in_k(u1);
}

static inline float lane_f(__m128 v, int lane) {
    float s[4];
    _mm_storeu_ps(s, v);
    return s[lane];
}

/* 8-byte piece order of an empty box, including a partial overlap of out and box. */
static void copy_empty(const uint8_t *box, uint8_t *out) {
    uint64_t p0, p1, p2, p3;
    memcpy(&p1, box + 8, 8);
    memcpy(&p3, box + 24, 8);
    glue_barrier();
    memcpy(out + 8, &p1, 8);
    memcpy(out + 24, &p3, 8);
    glue_barrier();
    memcpy(&p0, box, 8);
    memcpy(&p2, box + 16, 8);
    glue_barrier();
    memcpy(out + 16, &p2, 8);
    memcpy(out, &p0, 8);
}

/* Move one double bound outward by 2^28 ulps and round to single.
   A zero bound becomes a same-sign zero and raises IDC (fz) or UFC. */
static int map_bound(double v, int is_lo, uint32_t *dst, int *zb) {
    uint64_t bits;
    uint64_t mag;
    int neg;
    double nudged;
    float f;
    memcpy(&bits, &v, 8);
    if (!f64_in_k(bits))
        GLUE_NO(16);
    mag = bits & 0x7fffffffffffffffULL;
    if (mag == 0ull) {
        *zb = 1;
        *dst = (uint32_t)(bits >> 32) & 0x80000000u;
        return 1;
    }
    neg = (int)(bits >> 63);
    if (is_lo ? neg : !neg)
        bits += 1ull << 28;
    else
        bits -= 1ull << 28;
    if (!f64_in_k(bits))
        GLUE_NO(17);
    memcpy(&nudged, &bits, 8);
    f = _mm_cvtss_f32(_mm_cvtsd_ss(_mm_setzero_ps(), _mm_set_sd(nudged)));
    memcpy(dst, &f, 4);
    return 1;
}

int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, int fz, uint32_t *fpsr) {
    __m128 col0, col1, col2, q, sq, sum01, hi, sum23, nv, r, rb, outv;
    float ax, ay, az, bx, by, bz, cx, cy, cz;
    float P, D, T, M, S, U;
    float q0, q1, q2, q3;
    uint32_t nb, nmag, nexp;
    (void)fz;
    (void)fpsr;

    col0 = _mm_loadu_ps((const float *)m);
    col1 = _mm_loadu_ps((const float *)(m + 16));
    col2 = _mm_loadu_ps((const float *)(m + 32));
    if (!GLUE_LIKELY(lanes3_in_k(col0) && lanes3_in_k(col1) && lanes3_in_k(col2)))
        return 0;

    ax = lane_f(col0, 0);
    ay = lane_f(col0, 1);
    az = lane_f(col0, 2);
    bx = lane_f(col1, 0);
    by = lane_f(col1, 1);
    bz = lane_f(col1, 2);
    cx = lane_f(col2, 0);
    cy = lane_f(col2, 1);
    cz = lane_f(col2, 2);

    if (!(cz < 0.f)) {
        P = ax + by;
        D = ay - bx;
        T = cz + 1.f;
        if (ax < -by) {
            q0 = az + cx;
            q1 = bz + cy;
            q2 = T - P;
            q3 = D;
        } else {
            q0 = bz - cy;
            q1 = cx - az;
            q2 = D;
            q3 = P + T;
        }
    } else {
        M = ax - by;
        S = ay + bx;
        U = 1.f - cz;
        if (ax > by) {
            q0 = M + U;
            q1 = S;
            q2 = az + cx;
            q3 = bz - cy;
        } else {
            q0 = S;
            q1 = U - M;
            q2 = bz + cy;
            q3 = cx - az;
        }
    }
    q = _mm_set_ps(q3, q2, q1, q0);
    if (!GLUE_LIKELY(all4_in_k(q)))
        return 0;

    sq = _mm_mul_ps(q, q);
    sum01 = _mm_add_ss(sq, _mm_shuffle_ps(sq, sq, 1));
    hi = _mm_movehl_ps(sq, sq);
    sum23 = _mm_add_ss(hi, _mm_shuffle_ps(hi, hi, 1));
    nv = _mm_add_ss(sum01, sum23);
    nb = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(nv));
    nmag = nb & 0x7fffffffu;
    nexp = nmag >> 23;
    if (nmag == 0u) {
        outv = _mm_mul_ps(q, _mm_setzero_ps());
    } else if (nexp == 0u || nexp == 255u || (nb & 0x80000000u)) {
        return 0;
    } else {
        r = _mm_sqrt_ss(nv);
        if (!GLUE_LIKELY(ss_in_k(r)))
            return 0;
        rb = _mm_shuffle_ps(r, r, 0);
        outv = _mm_div_ps(q, rb);
    }
    _mm_storeu_ps((float *)out, outv);
    return 1;
}

int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out, const uint8_t *half,
                       const uint8_t *bias, int fz, uint32_t *fpsr) {
    __m128 lo, hi, gt, A, B, G, t, hv, bv, s, d, c, e;
    __m128 c0, c1, c2, e0, e1, e2;
    __m128 ac, bc, gc, sumab, C;
    __m128 pe0, pe1, pe2, ae, be, ge, sumbg, sumba, E;
    __m128 abs_mask;
    __m128d C01, C23, E01, E23, t01, t23, o01, o23, base01, base23, X01, X23;
    __m128d lo01, lo23, hi01, hi23;
    float o0, o1, o2, h0, h1, b0, b1;
    double lod[4], hid[4];
    uint32_t ob[8];
    int zb = 0;
    int i;

    lo = _mm_loadu_ps((const float *)box);
    hi = _mm_loadu_ps((const float *)(box + 16));
    if (!cmp4_ok(lo) || !cmp4_ok(hi))
        GLUE_NO(0);
    gt = _mm_cmpgt_ps(lo, hi);
    if (_mm_movemask_ps(gt) & 7) {
        copy_empty(box, out);
        return 1;
    }
    if (!GLUE_LIKELY(all4_in_k(lo) && all4_in_k(hi)))
        GLUE_NO(1);

    A = _mm_loadu_ps((const float *)xf);
    B = _mm_loadu_ps((const float *)(xf + 16));
    G = _mm_loadu_ps((const float *)(xf + 32));
    t = _mm_loadu_ps((const float *)(xf + 48));
    memcpy(&o0, xf + 64, 4);
    memcpy(&o1, xf + 68, 4);
    memcpy(&o2, xf + 72, 4);
    memcpy(&h0, half, 4);
    memcpy(&h1, half + 4, 4);
    memcpy(&b0, bias, 4);
    memcpy(&b1, bias + 4, 4);
    if (!GLUE_LIKELY(all4_in_k(A) && all4_in_k(B) && all4_in_k(G) && all4_in_k(t)))
        GLUE_NO(2);
    if (!f32s_in_k(o0) || !f32s_in_k(o1) || !f32s_in_k(o2))
        GLUE_NO(3);
    if (!f32s_in_k(h0) || !f32s_in_k(h1) || !f32s_in_k(b0) || !f32s_in_k(b1))
        GLUE_NO(4);

    hv = _mm_set_ps(h1, h0, h1, h0);
    bv = _mm_set_ps(b1, b0, b1, b0);
    s = _mm_add_ps(lo, hi);
    d = _mm_sub_ps(hi, lo);
    if (!all4_in_k(s) || !all4_in_k(d))
        GLUE_NO(5);
    c = _mm_mul_ps(s, hv);
    e = _mm_mul_ps(d, hv);
    /* c3 and e3 are multiplied for status only and never enter the bounds.
       A normal product (including one just below 2^-63) raises nothing.
       A subnormal, infinity or NaN would, so those still decline. */
    if (!lanes3_in_k(c) || !lanes3_in_k(e) || !lane3_quiet(c) || !lane3_quiet(e))
        GLUE_NO(6);

    c0 = _mm_shuffle_ps(c, c, 0x00);
    c1 = _mm_shuffle_ps(c, c, 0x55);
    c2 = _mm_shuffle_ps(c, c, 0xAA);
    e0 = _mm_shuffle_ps(e, e, 0x00);
    e1 = _mm_shuffle_ps(e, e, 0x55);
    e2 = _mm_shuffle_ps(e, e, 0xAA);

    ac = _mm_mul_ps(A, c0);
    bc = _mm_mul_ps(B, c1);
    gc = _mm_mul_ps(G, c2);
    if (!all4_in_k(ac) || !all4_in_k(bc) || !all4_in_k(gc))
        GLUE_NO(7);
    sumab = _mm_add_ps(ac, bc);
    if (!all4_in_k(sumab))
        GLUE_NO(8);
    C = _mm_add_ps(gc, sumab);
    if (!all4_in_k(C))
        GLUE_NO(9);

    pe0 = _mm_mul_ps(A, e0);
    pe1 = _mm_mul_ps(B, e1);
    pe2 = _mm_mul_ps(G, e2);
    if (!all4_in_k(pe0) || !all4_in_k(pe1) || !all4_in_k(pe2))
        GLUE_NO(10);
    abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    ae = _mm_and_ps(pe0, abs_mask);
    be = _mm_and_ps(pe1, abs_mask);
    ge = _mm_and_ps(pe2, abs_mask);
    sumbg = _mm_add_ps(be, ge);
    sumba = _mm_add_ps(bv, ae);
    if (!all4_in_k(sumbg) || !all4_in_k(sumba))
        GLUE_NO(11);
    E = _mm_add_ps(sumba, sumbg);
    if (!all4_in_k(E))
        GLUE_NO(12);

    C01 = _mm_cvtps_pd(C);
    C23 = _mm_cvtps_pd(_mm_movehl_ps(C, C));
    E01 = _mm_cvtps_pd(E);
    E23 = _mm_cvtps_pd(_mm_movehl_ps(E, E));
    t01 = _mm_cvtps_pd(t);
    t23 = _mm_cvtps_pd(_mm_movehl_ps(t, t));
    o01 = _mm_set_pd(o1, o0);
    o23 = _mm_set1_pd(o2);
    base01 = _mm_add_pd(t01, o01);
    base23 = _mm_add_pd(t23, o23);
    if (!pd2_in_k(base01) || !pd2_in_k(base23))
        GLUE_NO(13);
    X01 = _mm_add_pd(base01, C01);
    X23 = _mm_add_pd(base23, C23);
    if (!pd2_in_k(X01) || !pd2_in_k(X23))
        GLUE_NO(14);
    lo01 = _mm_sub_pd(X01, E01);
    lo23 = _mm_sub_pd(X23, E23);
    hi01 = _mm_add_pd(X01, E01);
    hi23 = _mm_add_pd(X23, E23);
    if (!pd2_in_k(lo01) || !pd2_in_k(lo23) || !pd2_in_k(hi01) || !pd2_in_k(hi23))
        GLUE_NO(15);

    _mm_storeu_pd(lod + 0, lo01);
    _mm_storeu_pd(lod + 2, lo23);
    _mm_storeu_pd(hid + 0, hi01);
    _mm_storeu_pd(hid + 2, hi23);
    for (i = 0; i < 4; i++) {
        if (!map_bound(lod[i], 1, &ob[i], &zb))
            return 0;
        if (!map_bound(hid[i], 0, &ob[4 + i], &zb))
            return 0;
    }
    glue_barrier();
    memcpy(out, ob, 32);
    if (zb)
        *fpsr |= fz ? GLUE_FPSR_IDC : GLUE_FPSR_UFC;
    return 1;
}

int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out, const uint8_t *half, int fz,
                      uint32_t *fpsr) {
    __m128 t, q, s, pv, sp, hv, wv, ww, k, qd, sum01, dot, dotb;
    __m128 pk, qdot, a, q_yzx, q_zxy, sp_zxy, sp_yzx, xp, yp, X, Xw, wwww, r, v, vv, outv;
    __m128 lane3_mask;
    float h0, h1, y, sp3, sp3y;
    (void)fz;
    (void)fpsr;

    t = _mm_loadu_ps((const float *)xf);
    q = _mm_loadu_ps((const float *)(xf + 16));
    s = _mm_loadu_ps((const float *)(xf + 32));
    pv = _mm_loadu_ps((const float *)p);
    memcpy(&h0, half, 4);
    memcpy(&h1, half + 4, 4);
    if (!GLUE_LIKELY(all4_in_k(t) && all4_in_k(q) && all4_in_k(s) && all4_in_k(pv)))
        return 0;
    if (!f32s_in_k(h0) || !f32s_in_k(h1))
        return 0;

    sp = _mm_mul_ps(pv, s);
    if (!all4_in_k(sp))
        return 0;

    wv = _mm_shuffle_ps(q, q, 0xFF);
    ww = _mm_mul_ss(wv, wv);
    if (!ss_in_k(ww))
        return 0;
    ww = _mm_shuffle_ps(ww, ww, 0);
    hv = _mm_set_ps(h1, h0, h1, h0);
    k = _mm_sub_ps(ww, hv);
    if (!all4_in_k(k))
        return 0;

    qd = _mm_mul_ps(q, sp);
    if (!lanes3_in_k(qd))
        return 0;
    sum01 = _mm_add_ss(qd, _mm_shuffle_ps(qd, qd, 1));
    if (!ss_in_k(sum01))
        return 0;
    dot = _mm_add_ss(sum01, _mm_movehl_ps(qd, qd));
    if (!ss_in_k(dot))
        return 0;
    dotb = _mm_shuffle_ps(dot, dot, 0);

    pk = _mm_mul_ps(sp, k);
    qdot = _mm_mul_ps(q, dotb);
    if (!all4_in_k(pk) || !all4_in_k(qdot))
        return 0;
    a = _mm_add_ps(pk, qdot);
    if (!all4_in_k(a))
        return 0;

    q_yzx = _mm_shuffle_ps(q, q, _MM_SHUFFLE(3, 0, 2, 1));
    q_zxy = _mm_shuffle_ps(q, q, _MM_SHUFFLE(3, 1, 0, 2));
    sp_zxy = _mm_shuffle_ps(sp, sp, _MM_SHUFFLE(3, 1, 0, 2));
    sp_yzx = _mm_shuffle_ps(sp, sp, _MM_SHUFFLE(3, 0, 2, 1));
    xp = _mm_mul_ps(q_yzx, sp_zxy);
    yp = _mm_mul_ps(q_zxy, sp_yzx);
    /* yp lane 3 is w*sp1, a status-only product that is still an operand. */
    /* Lane 3 of yp is w*sp3, a status-only product: its result need not lie in K. */
    if (!lanes3_in_k(xp) || !lanes3_in_k(yp))
        return 0;
    X = _mm_sub_ps(xp, yp);
    if (!lanes3_in_k(X))
        return 0;

    y = lane_f(q, 1);
    sp3 = lane_f(sp, 3);
    sp3y = sp3 * y;
    /* w*sp1 is an operand of the status-only difference. */
    {
        float wsp1 = lane_f(q, 3) * lane_f(sp, 1);
        if (!f32s_in_k(sp3y) || !f32s_in_k(wsp1))
            return 0;
    }

    lane3_mask = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
    Xw = _mm_and_ps(X, lane3_mask);
    wwww = wv;
    r = _mm_mul_ps(Xw, wwww);
    if (!all4_in_k(r))
        return 0;
    v = _mm_add_ps(a, r);
    if (!all4_in_k(v))
        return 0;
    vv = _mm_add_ps(v, v);
    if (!all4_in_k(vv))
        return 0;
    outv = _mm_add_ps(t, vv);
    _mm_storeu_ps((float *)out, outv);
    return 1;
}
