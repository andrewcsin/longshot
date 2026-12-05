#include "physics_epabox.h"

#include <immintrin.h>

#pragma STDC FENV_ACCESS ON

/* The mapping is its own inverse and places -0 immediately before +0. */
static inline __m128i ordered_words(__m128i words)
{
    const __m128i low_bits = _mm_set1_epi32(0x7fffffff);
    return _mm_xor_si128(words, _mm_and_si128(_mm_srai_epi32(words, 31), low_bits));
}

static inline __m128i select_words(__m128i mask, __m128i yes, __m128i no)
{
    return _mm_xor_si128(no, _mm_and_si128(mask, _mm_xor_si128(yes, no)));
}

static inline __m128i lower_words(__m128i bound, __m128i value)
{
#ifdef __SSE4_1__
    return _mm_min_epi32(bound, value);
#else
    return select_words(_mm_cmpgt_epi32(bound, value), value, bound);
#endif
}

static inline __m128i upper_words(__m128i bound, __m128i value)
{
#ifdef __SSE4_1__
    return _mm_max_epi32(bound, value);
#else
    return select_words(_mm_cmpgt_epi32(value, bound), value, bound);
#endif
}

static inline __m128i flush_subnormal_words(__m128i words)
{
    const __m128i magnitude = _mm_set1_epi32(0x7fffffff);
    const __m128i normal = _mm_set1_epi32(0x00800000);
    __m128i subnormal = _mm_cmpgt_epi32(normal, _mm_and_si128(words, magnitude));
    return _mm_andnot_si128(_mm_and_si128(subnormal, magnitude), words);
}

static inline int finite_words(__m128i words)
{
    const __m128i magnitude = _mm_set1_epi32(0x7fffffff);
    const __m128i largest_finite = _mm_set1_epi32(0x7f7fffff);
    __m128i nonfinite = _mm_cmpgt_epi32(_mm_and_si128(words, magnitude), largest_finite);
    return _mm_movemask_epi8(nonfinite) == 0;
}

static inline __m128 broadcast_single(const unsigned char *bytes)
{
    __m128 value = _mm_load_ss((const float *)bytes);
    return _mm_shuffle_ps(value, value, 0);
}

static inline __m128i rounded_to_min_normal(__m128 product)
{
    return _mm_cmpeq_epi32(_mm_slli_epi32(_mm_castps_si128(product), 1),
                           _mm_set1_epi32(0x01000000));
}

static inline __m128d widen_high(__m128 words)
{
    return _mm_cvtps_pd(_mm_movehl_ps(words, words));
}

static inline __m128d tiny_products(__m128d coefficients, __m128d coordinate)
{
    const __m128d magnitude = _mm_castsi128_pd(_mm_set1_epi64x(INT64_MAX));
    __m128d exact = _mm_and_pd(_mm_mul_pd(coefficients, coordinate), magnitude);
    return _mm_and_pd(_mm_cmpge_pd(exact, _mm_set1_pd(0x1.fffffep-127)),
                      _mm_cmplt_pd(exact, _mm_set1_pd(0x1p-126)));
}

static int lift_tiny_product(__m128 coefficients, __m128 point)
{
    __m128d coordinate = _mm_cvtps_pd(point);
    __m128d low = tiny_products(_mm_cvtps_pd(coefficients), coordinate);
    __m128d high = tiny_products(widen_high(coefficients), coordinate);
    return _mm_movemask_pd(_mm_or_pd(low, high)) != 0;
}

static inline __m128d bias_corner(__m128d corner, __m128d toward_zero)
{
    const __m128i step = _mm_set1_epi64x(INT64_C(1) << 28);
    const __m128i change_sign = _mm_set1_epi64x(-(INT64_C(1) << 29));
    __m128i delta = _mm_xor_si128(step, _mm_and_si128(_mm_castpd_si128(toward_zero),
                                                    change_sign));
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(corner), delta));
}

static inline int make_box(const unsigned char *transform, __m128i lower,
                           __m128i upper, int flush, __m128 *out_lower, __m128 *out_upper)
{
    __m128 high = _mm_loadu_ps((const float *)(transform + 48));
    __m128 low01 = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i_u *)(transform + 64)));
    __m128 low2 = broadcast_single(transform + 72);
    if (!finite_words(_mm_castps_si128(high)) || !finite_words(_mm_castps_si128(low01)) ||
        !finite_words(_mm_castps_si128(low2)))
        return PHYSICS_EPABOX_FLOAT;

    __m128d translation01 = _mm_add_pd(_mm_cvtps_pd(high), _mm_cvtps_pd(low01));
    __m128d translation23 = _mm_add_pd(widen_high(high), _mm_cvtps_pd(low2));
    __m128d lower01 = _mm_add_pd(translation01, _mm_cvtps_pd(_mm_castsi128_ps(lower)));
    __m128d lower23 = _mm_add_pd(translation23, widen_high(_mm_castsi128_ps(lower)));
    __m128d upper01 = _mm_add_pd(translation01, _mm_cvtps_pd(_mm_castsi128_ps(upper)));
    __m128d upper23 = _mm_add_pd(translation23, widen_high(_mm_castsi128_ps(upper)));

    if (flush) {
        /* Only these pre-bias values can enter the narrowing disagreement interval. */
        const __m128d normal = _mm_set1_pd(0x1p-126);
        const __m128d neg_normal = _mm_set1_pd(-0x1p-126);
        __m128d lower_tiny = _mm_or_pd(_mm_cmpeq_pd(lower01, normal), _mm_cmpeq_pd(lower23, normal));
        __m128d upper_tiny = _mm_or_pd(_mm_cmpeq_pd(upper01, neg_normal), _mm_cmpeq_pd(upper23, neg_normal));
        if (_mm_movemask_pd(_mm_or_pd(lower_tiny, upper_tiny)))
            return PHYSICS_EPABOX_LIFT_TINY;
    }

    const __m128d zero = _mm_setzero_pd();
    lower01 = bias_corner(lower01, _mm_cmplt_pd(zero, lower01));
    lower23 = bias_corner(lower23, _mm_cmplt_pd(zero, lower23));
    upper01 = bias_corner(upper01, _mm_cmplt_pd(upper01, zero));
    upper23 = bias_corner(upper23, _mm_cmplt_pd(upper23, zero));
    *out_lower = _mm_movelh_ps(_mm_cvtpd_ps(lower01), _mm_cvtpd_ps(lower23));
    *out_upper = _mm_movelh_ps(_mm_cvtpd_ps(upper01), _mm_cvtpd_ps(upper23));
    if (flush) {
        *out_lower = _mm_castsi128_ps(flush_subnormal_words(_mm_castps_si128(*out_lower)));
        *out_upper = _mm_castsi128_ps(flush_subnormal_words(_mm_castps_si128(*out_upper)));
    }
    return PHYSICS_EPABOX_DONE;
}

int physics_epabox(const PhysicsEpaBoxCall *call, uint32_t *raised)
{
    *raised = 0;
    unsigned char *box = call->range(call->box, 32);
    if (!box)
        return PHYSICS_EPABOX_RANGE;

    int32_t count = call->count;
    __m128i initial = _mm_loadu_si128((const __m128i_u *)call->initial);
    const __m128i sign = _mm_set1_epi32(INT32_MIN);
    if (count <= 0) {
        _mm_storeu_si128((__m128i_u *)box, initial);
        _mm_storeu_si128((__m128i_u *)(box + 16), _mm_xor_si128(initial, sign));
        return PHYSICS_EPABOX_DONE;
    }

    const unsigned char *transform = call->range(call->transform, PHYSICS_EPABOX_TRANSFORM_BYTES);
    const unsigned char *points = call->range(call->points, UINT64_C(12) * (uint32_t)count);
    if (!transform || !points)
        return PHYSICS_EPABOX_RANGE;
    if (!finite_words(initial))
        return PHYSICS_EPABOX_FLOAT;

    int flush = call->flush_to_zero;
    __m128 a = _mm_loadu_ps((const float *)transform);
    __m128 b = _mm_loadu_ps((const float *)(transform + 16));
    __m128 c = _mm_loadu_ps((const float *)(transform + 32));
    if (flush)
        initial = flush_subnormal_words(initial);
    __m128i lower = ordered_words(initial);
    __m128i upper = ordered_words(_mm_xor_si128(initial, sign));

    unsigned int saved_control = _mm_getcsr();
    /* DAZ flushes intermediate inputs while gradual products expose the lift boundary. */
    _mm_setcsr(flush ? 0x1fc0 : 0x1f80);
    int result = PHYSICS_EPABOX_FLOAT;
    __m128 out_lower, out_upper;
    for (int32_t i = 0; i < count; ++i, points += 12) {
        __m128 x = broadcast_single(points);
        __m128 y = broadcast_single(points + 4);
        __m128 z = broadcast_single(points + 8);
        __m128 ax = _mm_mul_ps(a, x);
        __m128 by = _mm_mul_ps(b, y);
        __m128 cz = _mm_mul_ps(c, z);
        if (flush) {
            __m128i candidates = _mm_or_si128(rounded_to_min_normal(ax), rounded_to_min_normal(by));
            candidates = _mm_or_si128(candidates, rounded_to_min_normal(cz));
            if (_mm_movemask_epi8(candidates) &&
                (lift_tiny_product(a, x) || lift_tiny_product(b, y) || lift_tiny_product(c, z))) {
                result = PHYSICS_EPABOX_LIFT_TINY;
                goto restore_control;
            }
        }
        __m128 projection = _mm_add_ps(_mm_add_ps(ax, by), cz);
        __m128i words = _mm_castps_si128(projection);
        if (flush)
            words = flush_subnormal_words(words);
        __m128i value = ordered_words(words);
        lower = lower_words(lower, value);
        upper = upper_words(upper, value);
    }

    lower = ordered_words(lower);
    upper = ordered_words(upper);
    /* Every nonfinite projection sorts outside the finite interval in one bound. */
    if (finite_words(lower) && finite_words(upper))
        result = make_box(transform, lower, upper, flush, &out_lower, &out_upper);

restore_control:
    _mm_setcsr(saved_control);
    if (result == PHYSICS_EPABOX_DONE) {
        _mm_storeu_ps((float *)box, out_lower);
        _mm_storeu_ps((float *)(box + 16), out_upper);
    }
    return result;
}
