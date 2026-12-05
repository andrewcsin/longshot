#include "bounds_kernels.h"

#include <stdint.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#else
#include <math.h>
#endif

/* Class tests follow SPEC.md section 3. fz is passed as a literal 0 or 1 at
   each call site so the flush-to-zero checks fold away on the common path. */

static inline uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline float ffrom(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static inline uint32_t add_bad(uint32_t a, uint32_t b, uint32_t t, int fz) {
    uint32_t aa = a & 0x7fffffffu;
    uint32_t ba = b & 0x7fffffffu;
    uint32_t ta = t & 0x7fffffffu;
    uint32_t bad = ta >= 0x7f800000u;
    uint32_t sub = ((aa - 1u) < 0x007fffffu) | ((ba - 1u) < 0x007fffffu);
    uint32_t tiny = (ta != 0u) & (ta < 0x00800001u);
    return bad | ((uint32_t)fz & (sub | tiny));
}

static inline uint32_t mul_bad(uint32_t a, uint32_t b, uint32_t t, int fz) {
    uint32_t aa = a & 0x7fffffffu;
    uint32_t ba = b & 0x7fffffffu;
    uint32_t ta = t & 0x7fffffffu;
    uint32_t large = (ta >= 0x00800001u) & (ta <= 0x7f7fffffu);
    uint32_t zero = (aa == 0u) | (ba == 0u);
    uint32_t finite = ta < 0x7f800000u;
    uint32_t bad = (large | (zero & finite)) ^ 1u;
    uint32_t sub = ((aa - 1u) < 0x007fffffu) | ((ba - 1u) < 0x007fffffu);
    return bad | ((uint32_t)fz & sub);
}

static inline uint32_t div_bad(uint32_t a, uint32_t b, uint32_t t, int fz) {
    uint32_t aa = a & 0x7fffffffu;
    uint32_t ba = b & 0x7fffffffu;
    uint32_t ta = t & 0x7fffffffu;
    uint32_t large = (ta >= 0x00800001u) & (ta <= 0x7f7fffffu);
    uint32_t finite = ta < 0x7f800000u;
    uint32_t ok = large | ((aa == 0u) & finite);
    uint32_t bad = (ba == 0u) | (ok ^ 1u);
    uint32_t sub = ((aa - 1u) < 0x007fffffu) | ((ba - 1u) < 0x007fffffu);
    return bad | ((uint32_t)fz & sub);
}

static inline uint32_t sqrt_bad(uint32_t x, uint32_t d, int fz) {
    uint32_t xa = x & 0x7fffffffu;
    uint32_t da = d & 0x7fffffffu;
    uint32_t large = (da >= 0x00800001u) & (da <= 0x7f7fffffu);
    uint32_t bad = x > 0x80000000u;
    bad |= xa >= 0x7f800000u;
    bad |= (large ^ 1u) & (xa != 0u);
    bad |= (uint32_t)fz & ((xa - 1u) < 0x007fffffu);
    return bad;
}

static inline uint32_t cmp_bad(uint32_t a, uint32_t b, int fz) {
    uint32_t aa = a & 0x7fffffffu;
    uint32_t ba = b & 0x7fffffffu;
    uint32_t bad = (aa > 0x7f800000u) | (ba > 0x7f800000u);
    uint32_t sub = ((aa - 1u) < 0x007fffffu) | ((ba - 1u) < 0x007fffffu);
    return bad | ((uint32_t)fz & sub);
}

/* Step 1 reads src+8 and src+24 before writing out+8 and out+24.
   Step 2 reads src+0 and src+16 after those writes, then writes out+16 and out+0. */
static inline void copy_sphere(uint8_t *out, uint8_t *src) {
    uint64_t w8, w24, w0, w16;
    memcpy(&w8, src + 8, 8);
    memcpy(&w24, src + 24, 8);
    __asm__ __volatile__("" ::: "memory");
    memcpy(out + 8, &w8, 8);
    memcpy(out + 24, &w24, 8);
    __asm__ __volatile__("" ::: "memory");
    memcpy(&w0, src, 8);
    memcpy(&w16, src + 16, 8);
    __asm__ __volatile__("" ::: "memory");
    memcpy(out + 16, &w16, 8);
    memcpy(out, &w0, 8);
}

static inline int decline(BoundsSphere *s) {
    s->why = BOUNDS_CLASS;
    return 0;
}

#if defined(__SSE2__)

static inline __m128 load4(const uint8_t *p) {
    __m128 v;
    memcpy(&v, p, sizeof v);
    return v;
}

static inline void store4(uint8_t *p, __m128 v) {
    memcpy(p, &v, sizeof v);
}

static inline uint32_t low_bits(__m128 v) {
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v));
}

static inline __m128i abs_bits(__m128 v) {
    return _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
}

static inline __m128i u32_lt(__m128i x, __m128i y) {
    const __m128i bias = _mm_set1_epi32((int)0x80000000u);
    return _mm_cmplt_epi32(_mm_xor_si128(x, bias), _mm_xor_si128(y, bias));
}

static inline int vadd_ok(__m128 a, __m128 b, __m128 t, int fz) {
    __m128i ta = abs_bits(t);
    __m128i finite = u32_lt(ta, _mm_set1_epi32(0x7f800000));
    if (_mm_movemask_ps(_mm_castsi128_ps(finite)) != 15) {
        return 0;
    }
    if (!fz) {
        return 1;
    }
    __m128i one = _mm_set1_epi32(1);
    __m128i sublim = _mm_set1_epi32(0x007fffff);
    __m128i a_sub = u32_lt(_mm_sub_epi32(abs_bits(a), one), sublim);
    __m128i b_sub = u32_lt(_mm_sub_epi32(abs_bits(b), one), sublim);
    __m128i zero = _mm_cmpeq_epi32(ta, _mm_setzero_si128());
    __m128i large = _mm_andnot_si128(u32_lt(ta, _mm_set1_epi32(0x00800001)), _mm_set1_epi32(-1));
    __m128i bad = _mm_or_si128(a_sub, _mm_or_si128(b_sub, _mm_andnot_si128(_mm_or_si128(zero, large), _mm_set1_epi32(-1))));
    return _mm_movemask_ps(_mm_castsi128_ps(bad)) == 0;
}

static inline int vmul_ok(__m128 a, __m128 b, __m128 t, int fz) {
    __m128i aa = abs_bits(a);
    __m128i ba = abs_bits(b);
    __m128i ta = abs_bits(t);
    __m128i ge = _mm_andnot_si128(u32_lt(ta, _mm_set1_epi32(0x00800001)), _mm_set1_epi32(-1));
    __m128i le = _mm_andnot_si128(u32_lt(_mm_set1_epi32(0x7f7fffff), ta), _mm_set1_epi32(-1));
    __m128i large = _mm_and_si128(ge, le);
    __m128i zero = _mm_or_si128(_mm_cmpeq_epi32(aa, _mm_setzero_si128()), _mm_cmpeq_epi32(ba, _mm_setzero_si128()));
    __m128i finite = u32_lt(ta, _mm_set1_epi32(0x7f800000));
    __m128i ok = _mm_or_si128(large, _mm_and_si128(zero, finite));
    if (_mm_movemask_ps(_mm_castsi128_ps(ok)) != 15) {
        return 0;
    }
    if (!fz) {
        return 1;
    }
    __m128i one = _mm_set1_epi32(1);
    __m128i sublim = _mm_set1_epi32(0x007fffff);
    __m128i a_sub = u32_lt(_mm_sub_epi32(aa, one), sublim);
    __m128i b_sub = u32_lt(_mm_sub_epi32(ba, one), sublim);
    return _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(a_sub, b_sub))) == 0;
}

static inline uint32_t horiz_bad(uint32_t q0, uint32_t q1, uint32_t q2, uint32_t q3, uint32_t s0, uint32_t s1,
                                 uint32_t distb, uint32_t rA, uint32_t rB, uint32_t g, uint32_t e, uint32_t limit,
                                 int fz) {
    uint32_t bad = add_bad(q2, q0, s0, fz);
    bad |= add_bad(q3, q1, s1, fz);
    bad |= add_bad(s0, s1, distb, fz);
    bad |= add_bad(rB, rA, g, fz);
    bad |= mul_bad(g, g, e, fz);
    bad |= cmp_bad(e, 0x38d1b717u, fz);
    bad |= cmp_bad(distb, limit, fz);
    return bad;
}

static inline uint32_t chain_bad(uint32_t distb, uint32_t db, uint32_t invb, uint32_t ddb, uint32_t rA, uint32_t rB,
                                 uint32_t sumr, uint32_t sum, uint32_t radius, uint32_t diff, uint32_t t, int fz) {
    uint32_t bad = sqrt_bad(distb, db, fz);
    bad |= div_bad(0x3f800000u, db, invb, fz);
    bad |= mul_bad(distb, invb, ddb, fz);
    bad |= add_bad(rA, rB, sumr, fz);
    bad |= add_bad(ddb, sumr, sum, fz);
    bad |= mul_bad(sum, 0x3f000000u, radius, fz);
    bad |= add_bad(radius, rA, diff, fz);
    bad |= div_bad(diff, ddb, t, fz);
    return bad;
}

int bounds_sphere_800a8000(BoundsSphere *s) {
    uint8_t *pA = s->mem + s->a;
    uint8_t *pB = s->mem + s->b;
    uint8_t *pO = s->mem + s->out;
    int fz = s->fz;
    const float eps = ffrom(0x38d1b717u);

    __m128 cAv = load4(pA);
    __m128 cBv = load4(pB);
    __m128 Dv = _mm_sub_ps(cBv, cAv);
    __m128 Qv = _mm_mul_ps(Dv, Dv);
    __m128 hi = _mm_movehl_ps(Qv, Qv);
    __m128 s01 = _mm_add_ps(hi, Qv);
    __m128 s1v = _mm_shuffle_ps(s01, s01, 1);
    __m128 distv = _mm_add_ss(s01, s1v);

    float rA, rB;
    memcpy(&rA, pA + 16, 4);
    memcpy(&rB, pB + 16, 4);
    float g = rB - rA;
    float e = g * g;
    float dist2 = _mm_cvtss_f32(distv);
    float limit = (e < eps) ? eps : e;
    int inside = dist2 < limit;

    __m128 dv = _mm_setzero_ps();
    if (!inside) {
        dv = _mm_sqrt_ss(distv);
        __asm__ __volatile__("" : "+x"(dv));
    }

    if (!vadd_ok(cBv, cAv, Dv, fz) || !vmul_ok(Dv, Dv, Qv, fz)) {
        return decline(s);
    }

    uint32_t s0b = low_bits(s01);
    uint32_t s1b = low_bits(s1v);
    uint32_t distb = low_bits(distv);
    uint32_t rAb = fbits(rA);
    uint32_t rBb = fbits(rB);
    uint32_t gb = fbits(g);
    uint32_t eb = fbits(e);
    uint32_t limB = fbits(limit);
    uint32_t hbad = fz ? horiz_bad(low_bits(Qv), low_bits(_mm_shuffle_ps(Qv, Qv, 1)), low_bits(_mm_movehl_ps(Qv, Qv)),
                                   low_bits(_mm_shuffle_ps(Qv, Qv, 3)), s0b, s1b, distb, rAb, rBb, gb, eb, limB, 1)
                      : horiz_bad(0, 0, 0, 0, s0b, s1b, distb, rAb, rBb, gb, eb, limB, 0);
    if (hbad) {
        return decline(s);
    }
    if (inside) {
        if (fz ? cmp_bad(rAb, rBb, 1) : cmp_bad(rAb, rBb, 0)) {
            return decline(s);
        }
        copy_sphere(pO, (rA > rB) ? pA : pB);
        s->why = BOUNDS_OK;
        s->path = 1;
        return 1;
    }

    __m128 invv = _mm_div_ss(_mm_set_ss(1.0f), dv);
    __m128 ddv = _mm_mul_ss(distv, invv);
    __m128 rav = _mm_set_ss(rA);
    __m128 sumrv = _mm_add_ss(rav, _mm_set_ss(rB));
    __m128 sumv = _mm_add_ss(ddv, sumrv);
    __m128 rv = _mm_mul_ss(sumv, _mm_set_ss(0.5f));
    __m128 diffv = _mm_sub_ss(rv, rav);
    __m128 tv = _mm_div_ss(diffv, ddv);
    __m128 tvec = _mm_shuffle_ps(tv, tv, 0);
    __m128 prodv = _mm_mul_ps(Dv, tvec);
    __m128 Nv = _mm_add_ps(cAv, prodv);

    uint32_t cbad = fz ? chain_bad(distb, low_bits(dv), low_bits(invv), low_bits(ddv), rAb, rBb, low_bits(sumrv),
                                   low_bits(sumv), low_bits(rv), low_bits(diffv), low_bits(tv), 1)
                       : chain_bad(distb, low_bits(dv), low_bits(invv), low_bits(ddv), rAb, rBb, low_bits(sumrv),
                                   low_bits(sumv), low_bits(rv), low_bits(diffv), low_bits(tv), 0);
    if (cbad || !vmul_ok(Dv, tvec, prodv, fz) || !vadd_ok(cAv, prodv, Nv, fz)) {
        return decline(s);
    }

    float radius = _mm_cvtss_f32(rv);
    memcpy(pO + 16, &radius, 4);
    __asm__ __volatile__("" ::: "memory");
    store4(pO, Nv);
    s->why = BOUNDS_OK;
    s->path = 2;
    return 1;
}

#else

static inline float sqrt32(float x) {
    return sqrtf(x);
}

static inline float div32(float a, float b) {
    return a / b;
}

int bounds_sphere_800a8000(BoundsSphere *s) {
    uint8_t *pA = s->mem + s->a;
    uint8_t *pB = s->mem + s->b;
    uint8_t *pO = s->mem + s->out;
    int fz = s->fz;
    float cA[4], cB[4], D[4], Q[4];
    const float eps = ffrom(0x38d1b717u);

    memcpy(cA, pA, 16);
    memcpy(cB, pB, 16);
    for (int l = 0; l < 4; l++) {
        D[l] = cB[l] - cA[l];
        Q[l] = D[l] * D[l];
    }

    float rA, rB;
    memcpy(&rA, pA + 16, 4);
    memcpy(&rB, pB + 16, 4);

    float s0 = Q[2] + Q[0];
    float s1 = Q[3] + Q[1];
    float dist2 = s0 + s1;
    float g = rB - rA;
    float e = g * g;

    uint32_t bad = 0;
    for (int l = 0; l < 4; l++) {
        bad |= add_bad(fbits(cB[l]), fbits(cA[l]), fbits(D[l]), fz);
        bad |= mul_bad(fbits(D[l]), fbits(D[l]), fbits(Q[l]), fz);
    }
    bad |= add_bad(fbits(Q[2]), fbits(Q[0]), fbits(s0), fz);
    bad |= add_bad(fbits(Q[3]), fbits(Q[1]), fbits(s1), fz);
    bad |= add_bad(fbits(s0), fbits(s1), fbits(dist2), fz);
    bad |= add_bad(fbits(rB), fbits(rA), fbits(g), fz);
    bad |= mul_bad(fbits(g), fbits(g), fbits(e), fz);
    bad |= cmp_bad(fbits(e), 0x38d1b717u, fz);
    if (bad) {
        return decline(s);
    }

    float limit = (e < eps) ? eps : e;
    if (cmp_bad(fbits(dist2), fbits(limit), fz)) {
        return decline(s);
    }

    if (dist2 < limit) {
        if (cmp_bad(fbits(rA), fbits(rB), fz)) {
            return decline(s);
        }
        copy_sphere(pO, (rA > rB) ? pA : pB);
        s->why = BOUNDS_OK;
        s->path = 1;
        return 1;
    }

    float d = sqrt32(dist2);
    float inv = div32(1.0f, d);
    float dd = dist2 * inv;
    float sum_r = rA + rB;
    float sum = dd + sum_r;
    float radius = sum * 0.5f;
    float diff = radius - rA;
    float t = div32(diff, dd);
    float prod[4], cen[4];
    for (int l = 0; l < 4; l++) {
        prod[l] = D[l] * t;
        cen[l] = cA[l] + prod[l];
    }

    bad = sqrt_bad(fbits(dist2), fbits(d), fz);
    bad |= div_bad(0x3f800000u, fbits(d), fbits(inv), fz);
    bad |= mul_bad(fbits(dist2), fbits(inv), fbits(dd), fz);
    bad |= add_bad(fbits(rA), fbits(rB), fbits(sum_r), fz);
    bad |= add_bad(fbits(dd), fbits(sum_r), fbits(sum), fz);
    bad |= mul_bad(fbits(sum), 0x3f000000u, fbits(radius), fz);
    bad |= add_bad(fbits(radius), fbits(rA), fbits(diff), fz);
    bad |= div_bad(fbits(diff), fbits(dd), fbits(t), fz);
    {
        uint32_t tb = fbits(t);
        for (int l = 0; l < 4; l++) {
            bad |= mul_bad(fbits(D[l]), tb, fbits(prod[l]), fz);
            bad |= add_bad(fbits(cA[l]), fbits(prod[l]), fbits(cen[l]), fz);
        }
    }
    if (bad) {
        return decline(s);
    }

    memcpy(pO + 16, &radius, 4);
    __asm__ __volatile__("" ::: "memory");
    memcpy(pO, cen, 16);
    s->why = BOUNDS_OK;
    s->path = 2;
    return 1;
}

#endif
