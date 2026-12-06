#include "physics_relxf.h"

#include <emmintrin.h>
#include <xmmintrin.h>
#include <string.h>
#include <stdint.h>

/* Guest bytes live in [0, 2^39). Spans that do not fit are unavailable. */
enum { PHYS_WIN_BITS = 39 };

static int fits(uint64_t addr, uint64_t len)
{
    return addr <= ((1ull << PHYS_WIN_BITS) - len);
}

static int tails_overlap(uint64_t result, uint64_t input)
{
    uint64_t a = result + 76u;
    uint64_t a_end = result + 80u;
    uint64_t b_end = input + 76u;
    return a < b_end && input < a_end;
}

typedef struct {
    const char *base;
    const char *low;
    int full;
} MappedIn;

static int map_input(const PhysicsRelXfCall *call, uint64_t addr, MappedIn *m)
{
    m->base = 0;
    m->low = 0;
    m->full = 0;
    if (fits(addr, 76)) {
        void *p = call->range(addr, 76);
        if (p) {
            m->base = (const char *)p;
            m->low = (const char *)p + 64;
            m->full = 1;
            return 1;
        }
    }
    if (!fits(addr, 60))
        return 0;
    void *p = call->range(addr, 60);
    if (!p)
        return 0;
    uint64_t low_addr = addr + 64u;
    if (!fits(low_addr, 12))
        return 0;
    void *q = call->range(low_addr, 12);
    if (!q)
        return 0;
    m->base = (const char *)p;
    m->low = (const char *)q;
    return 1;
}

/* Exactly 12 bytes. The low origin stops at the end of the 76-byte record. */
static __m128 load12(const void *p)
{
    double lo;
    float hi;
    memcpy(&lo, p, 8);
    memcpy(&hi, (const char *)p + 8, 4);
    return _mm_movelh_ps(_mm_castpd_ps(_mm_load_sd(&lo)), _mm_load_ss(&hi));
}

static __m128 load_high(const MappedIn *m)
{
    const float *h = (const float *)(m->base + 48);
    if (m->full)
        return _mm_loadu_ps(h);
    return load12(h);
}

static int nan_or_inf_mask(__m128 v)
{
    __m128i exp = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7f800000));
    __m128i bad = _mm_cmpeq_epi32(exp, _mm_set1_epi32(0x7f800000));
    return _mm_movemask_ps(_mm_castsi128_ps(bad));
}

/* Participating words only. Basis W of vectors 0 and 1, origin W, and every
   subject W are ignored, so a signalling NaN there must not decline. */
static int participating_nonfinite(__m128 a0, __m128 a1, __m128 a2,
                                  __m128 b0, __m128 b1, __m128 b2,
                                  __m128 hr, __m128 lr, __m128 hs, __m128 ls)
{
    int bad = 0;
    bad |= nan_or_inf_mask(a0) & 7;
    bad |= nan_or_inf_mask(a1) & 7;
    bad |= nan_or_inf_mask(a2);
    bad |= nan_or_inf_mask(b0) & 7;
    bad |= nan_or_inf_mask(b1) & 7;
    bad |= nan_or_inf_mask(b2) & 7;
    bad |= nan_or_inf_mask(hr) & 7;
    bad |= nan_or_inf_mask(lr) & 7;
    bad |= nan_or_inf_mask(hs) & 7;
    bad |= nan_or_inf_mask(ls) & 7;
    return bad;
}

static void basis_coeffs(__m128 a0, __m128 a1, __m128 a2,
                         __m128 *cx, __m128 *cy, __m128 *cz)
{
    __m128 xy = _mm_unpacklo_ps(a0, a1); /* x0 x1 y0 y1 */
    __m128 zw = _mm_unpackhi_ps(a0, a1); /* z0 z1 w0 w1 */
    *cx = _mm_shuffle_ps(xy, a2, _MM_SHUFFLE(1, 0, 1, 0)); /* x0 x1 x2 y2 */
    __m128 y2w2 = _mm_shuffle_ps(a2, a2, _MM_SHUFFLE(3, 1, 3, 1));
    *cy = _mm_shuffle_ps(xy, y2w2, _MM_SHUFFLE(1, 0, 3, 2)); /* y0 y1 y2 w2 */
    __m128 z2w2 = _mm_shuffle_ps(a2, a2, _MM_SHUFFLE(3, 2, 3, 2));
    *cz = _mm_shuffle_ps(zw, z2w2, _MM_SHUFFLE(1, 0, 1, 0)); /* z0 z1 z2 w2 */
}

/* Biased exponents summing to 126 or 127 are the only normal pairs whose exact
   product can land in [2^-126 - 2^-150, 2^-126). FTZ may already have flushed
   that product to zero, so the rounded single is not a reliable witness. */
static int exp_can_class(__m128 a, __m128 b)
{
    __m128i ea = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(a), 23), _mm_set1_epi32(255));
    __m128i eb = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(b), 23), _mm_set1_epi32(255));
    __m128i sum = _mm_add_epi32(ea, eb);
    __m128i hit = _mm_or_si128(_mm_cmpeq_epi32(sum, _mm_set1_epi32(126)),
                              _mm_cmpeq_epi32(sum, _mm_set1_epi32(127)));
    __m128i zero = _mm_or_si128(_mm_cmpeq_epi32(ea, _mm_setzero_si128()),
                               _mm_cmpeq_epi32(eb, _mm_setzero_si128()));
    hit = _mm_andnot_si128(zero, hit);
    return _mm_movemask_ps(_mm_castsi128_ps(hit));
}

static inline __m128 dot4(__m128 cx, __m128 cy, __m128 cz, __m128 b, int *hit)
{
    __m128 bx = _mm_shuffle_ps(b, b, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 by = _mm_shuffle_ps(b, b, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 bz = _mm_shuffle_ps(b, b, _MM_SHUFFLE(2, 2, 2, 2));
    *hit |= exp_can_class(cx, bx) | exp_can_class(cy, by) | exp_can_class(cz, bz);
    return _mm_add_ps(_mm_mul_ps(cz, bz), _mm_add_ps(_mm_mul_ps(cx, bx), _mm_mul_ps(cy, by)));
}

static int pair_in_class(float a, float b)
{
    uint32_t ua, ub;
    memcpy(&ua, &a, 4);
    memcpy(&ub, &b, 4);
    if ((ua & 0x7f800000u) == 0)
        ua &= 0x80000000u;
    if ((ub & 0x7f800000u) == 0)
        ub &= 0x80000000u;
    memcpy(&a, &ua, 4);
    memcpy(&b, &ub, 4);
    double p = (double)a * (double)b;
    uint64_t up;
    memcpy(&up, &p, 8);
    up &= 0x7fffffffffffffffull;
    memcpy(&p, &up, 8);
    return p >= 0x1.fffffe0000000p-127 && p < 0x1.0p-126;
}

static int __attribute__((noinline)) basis_fz_class(const float *A, const float *B)
{
    int j, i;
    for (j = 0; j < 3; j++) {
        float bx = B[j * 4 + 0];
        float by = B[j * 4 + 1];
        float bz = B[j * 4 + 2];
        for (i = 0; i < 3; i++) {
            if (pair_in_class(A[i * 4 + 0], bx))
                return 1;
            if (pair_in_class(A[i * 4 + 1], by))
                return 1;
            if (pair_in_class(A[i * 4 + 2], bz))
                return 1;
        }
        if (pair_in_class(A[9], bx))
            return 1;
        if (pair_in_class(A[11], by))
            return 1;
        if (pair_in_class(A[11], bz))
            return 1;
    }
    return 0;
}

/* x86 invalid ops produce the negative indefinite. Generated NaNs are the
   positive default quiet NaN; input NaNs never reach here. */
static __m128 canon_nan(__m128 v)
{
    __m128i bits = _mm_castps_si128(v);
    __m128i exp = _mm_and_si128(bits, _mm_set1_epi32(0x7f800000));
    __m128i man = _mm_and_si128(bits, _mm_set1_epi32(0x007fffff));
    __m128i nan = _mm_andnot_si128(_mm_cmpeq_epi32(man, _mm_setzero_si128()),
                                  _mm_cmpeq_epi32(exp, _mm_set1_epi32(0x7f800000)));
    __m128i out = _mm_or_si128(_mm_andnot_si128(nan, bits),
                              _mm_and_si128(nan, _mm_set1_epi32(0x7fc00000)));
    return _mm_castsi128_ps(out);
}

static int pd_class_mask(__m128d v)
{
    __m128d absv = _mm_andnot_pd(_mm_set1_pd(-0.0), v);
    __m128d ge = _mm_cmpge_pd(absv, _mm_set1_pd(0x1.fffffe0000000p-127));
    __m128d lt = _mm_cmplt_pd(absv, _mm_set1_pd(0x1.0p-126));
    return _mm_movemask_pd(_mm_and_pd(ge, lt));
}

static inline __m128d widen_z(__m128 v)
{
    __m128 z = _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
    return _mm_cvtss_sd(_mm_setzero_pd(), z);
}

int physics_relxf(const PhysicsRelXfCall *call, uint32_t *raised)
{
    MappedIn ref, sub;
    void *out;
    __m128 a0, a1, a2, b0, b1, b2;
    __m128 href, lref, hsub, lsub;
    __m128 cx, cy, cz;
    __m128 r0, r1, r2;
    __m128d rxy, rzz, sxy, szz, dxy, dzz;
    __m128 xy01, zw01;
    __m128d ax, ay, az, dx, dy, dzb, px, py, pz, inner, proj_xy;
    __m128d ax2, ay2, az2, pxx, pyy, pzz, inn, proj_z;
    __m128 high_xy, low_xy, hz_ss, lz_ss, highv, lowv;
    __m128d high_xy_d, resid_xy, high_z_d, resid_z;
    unsigned int mx = 0;
    int fz, hit, nclass, pclass;

    *raised = 0;

    if (!map_input(call, call->reference, &ref))
        return PHYSICS_RELXF_RANGE;
    if (!map_input(call, call->subject, &sub))
        return PHYSICS_RELXF_RANGE;
    if (!fits(call->result, 80))
        return PHYSICS_RELXF_RANGE;
    out = call->range(call->result, 80);
    if (!out)
        return PHYSICS_RELXF_RANGE;

    if (tails_overlap(call->result, call->reference) ||
        tails_overlap(call->result, call->subject))
        return PHYSICS_RELXF_OVERLAP;

    a0 = _mm_loadu_ps((const float *)ref.base);
    a1 = _mm_loadu_ps((const float *)(ref.base + 16));
    a2 = _mm_loadu_ps((const float *)(ref.base + 32));
    b0 = _mm_loadu_ps((const float *)sub.base);
    b1 = _mm_loadu_ps((const float *)(sub.base + 16));
    b2 = _mm_loadu_ps((const float *)(sub.base + 32));
    href = load_high(&ref);
    lref = load12(ref.low);
    hsub = load_high(&sub);
    lsub = load12(sub.low);

    if (participating_nonfinite(a0, a1, a2, b0, b1, b2, href, lref, hsub, lsub))
        return PHYSICS_RELXF_FLOAT;

    fz = call->flush_to_zero != 0;
    if (fz) {
        mx = _mm_getcsr();
        _mm_setcsr(mx | 0x8040u); /* DAZ | FTZ: Arm input/output flush, round-then-keep-N */
    }

    basis_coeffs(a0, a1, a2, &cx, &cy, &cz);
    hit = 0;
    r0 = dot4(cx, cy, cz, b0, &hit);
    r1 = dot4(cx, cy, cz, b1, &hit);
    r2 = dot4(cx, cy, cz, b2, &hit);

    rxy = _mm_add_pd(_mm_cvtps_pd(href), _mm_cvtps_pd(lref));
    rzz = _mm_add_sd(widen_z(href), widen_z(lref));
    sxy = _mm_add_pd(_mm_cvtps_pd(hsub), _mm_cvtps_pd(lsub));
    szz = _mm_add_sd(widen_z(hsub), widen_z(lsub));
    dxy = _mm_sub_pd(sxy, rxy);
    dzz = _mm_sub_sd(szz, rzz);

    xy01 = _mm_unpacklo_ps(a0, a1); /* x0 x1 y0 y1 */
    zw01 = _mm_unpackhi_ps(a0, a1); /* z0 z1 w0 w1 */
    ax = _mm_cvtps_pd(xy01);
    ay = _mm_cvtps_pd(_mm_movehl_ps(xy01, xy01));
    az = _mm_cvtps_pd(zw01);
    dx = _mm_unpacklo_pd(dxy, dxy);
    dy = _mm_unpackhi_pd(dxy, dxy);
    dzb = _mm_unpacklo_pd(dzz, dzz);
    px = _mm_mul_pd(dx, ax);
    py = _mm_mul_pd(dy, ay);
    pz = _mm_mul_pd(dzb, az);
    inner = _mm_add_pd(px, py);
    /* X is productZ + inner; Y is inner + productZ. Numeric add is commutative;
       the blend keeps operand order when a generated NaN is selected. */
    {
        __m128d xord = _mm_add_pd(pz, inner);
        __m128d yord = _mm_add_pd(inner, pz);
        __m128d lane0 = _mm_castsi128_pd(_mm_set_epi32(0, 0, -1, -1));
        proj_xy = _mm_or_pd(_mm_and_pd(xord, lane0), _mm_andnot_pd(lane0, yord));
    }

    ax2 = _mm_cvtss_sd(_mm_setzero_pd(), a2);
    ay2 = _mm_cvtss_sd(_mm_setzero_pd(), _mm_shuffle_ps(a2, a2, _MM_SHUFFLE(1, 1, 1, 1)));
    az2 = _mm_cvtss_sd(_mm_setzero_pd(), _mm_shuffle_ps(a2, a2, _MM_SHUFFLE(2, 2, 2, 2)));
    pxx = _mm_mul_sd(dxy, ax2);
    pyy = _mm_mul_sd(dy, ay2);
    pzz = _mm_mul_sd(dzz, az2);
    inn = _mm_add_sd(pxx, pyy);
    proj_z = _mm_add_sd(inn, pzz);

    nclass = 0;
    if (fz)
        nclass = pd_class_mask(proj_xy) | (pd_class_mask(proj_z) & 1);

    high_xy = _mm_cvtpd_ps(proj_xy);
    hz_ss = _mm_cvtsd_ss(_mm_setzero_ps(), proj_z);
    high_xy_d = _mm_cvtps_pd(high_xy);
    high_z_d = _mm_cvtss_sd(_mm_setzero_pd(), hz_ss);
    resid_xy = _mm_sub_pd(proj_xy, high_xy_d);
    resid_z = _mm_sub_sd(proj_z, high_z_d);

    if (fz)
        nclass |= pd_class_mask(resid_xy) | (pd_class_mask(resid_z) & 1);

    low_xy = _mm_cvtpd_ps(resid_xy);
    lz_ss = _mm_cvtsd_ss(_mm_setzero_ps(), resid_z);

    pclass = 0;
    if (fz && hit) {
        float A[12], B[12];
        _mm_storeu_ps(A + 0, a0);
        _mm_storeu_ps(A + 4, a1);
        _mm_storeu_ps(A + 8, a2);
        _mm_storeu_ps(B + 0, b0);
        _mm_storeu_ps(B + 4, b1);
        _mm_storeu_ps(B + 8, b2);
        pclass = basis_fz_class(A, B);
    }

    if (fz)
        _mm_setcsr(mx);

    if (nclass || pclass)
        return PHYSICS_RELXF_FLOAT;

    highv = _mm_movelh_ps(high_xy, _mm_shuffle_ps(hz_ss, hz_ss, _MM_SHUFFLE(0, 0, 0, 0)));
    lowv = _mm_movelh_ps(low_xy, lz_ss);
    r0 = canon_nan(r0);
    r1 = canon_nan(r1);
    r2 = canon_nan(r2);
    highv = canon_nan(highv);
    lowv = canon_nan(lowv);

    _mm_storeu_ps((float *)out + 0, r0);
    _mm_storeu_ps((float *)out + 4, r1);
    _mm_storeu_ps((float *)out + 8, r2);
    _mm_storeu_ps((float *)out + 12, highv);
    _mm_storeu_ps((float *)out + 16, lowv);
    return PHYSICS_RELXF_DONE;
}
