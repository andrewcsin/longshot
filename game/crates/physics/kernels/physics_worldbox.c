#include "physics_worldbox.h"

#include <immintrin.h>
#include <string.h>

#define INLINE static inline __attribute__((always_inline))

typedef struct {
    __m128 a, b, c;
    __m128 high, low;
    __m128 x, y, z, center;
    __m128 pad, radius;
} WorldInputs;

INLINE __m128 splat_x(__m128 x)
{
    return _mm_shuffle_ps(x, x, _MM_SHUFFLE(0, 0, 0, 0));
}

INLINE __m128 splat_y(__m128 x)
{
    return _mm_shuffle_ps(x, x, _MM_SHUFFLE(1, 1, 1, 1));
}

INLINE __m128 splat_z(__m128 x)
{
    return _mm_shuffle_ps(x, x, _MM_SHUFFLE(2, 2, 2, 2));
}

INLINE __m128 repeat_z(__m128 x)
{
    return _mm_shuffle_ps(x, x, _MM_SHUFFLE(2, 2, 1, 0));
}

/* Compare nonzero unsigned magnitudes with one signed comparison. */
INLINE __m128i small_nonzero(__m128 x, int limit)
{
    __m128i shifted = _mm_slli_epi32(_mm_castps_si128(x), 1);
    __m128i ordered = _mm_add_epi32(shifted, _mm_set1_epi32(0x7fffffff));
    return _mm_cmplt_epi32(ordered, _mm_set1_epi32((int)(0x80000000u + 2u * limit - 1)));
}

INLINE int any(__m128i mask)
{
    return _mm_movemask_epi8(mask) != 0;
}

INLINE void check_small(__m128i *bad, __m128 x, int limit)
{
    *bad = _mm_or_si128(*bad, small_nonzero(x, limit));
}

INLINE void check_inputs(__m128i *bad, const WorldInputs *in, int limit)
{
    check_small(bad, in->a, limit);
    check_small(bad, in->b, limit);
    check_small(bad, in->c, limit);
    check_small(bad, in->high, limit);
    check_small(bad, in->low, limit);
    check_small(bad, in->x, limit);
    check_small(bad, in->y, limit);
    check_small(bad, in->z, limit);
    check_small(bad, repeat_z(in->center), limit);
    check_small(bad, in->pad, limit);
    check_small(bad, in->radius, limit);
}

INLINE int needs_tiny_checks(const WorldInputs *in)
{
    /*
     * Inputs of magnitude at least 2^-19 are multiples of 2^-42.
     * The deepest products have three input factors, so cancellation
     * still leaves either zero or a magnitude of at least 2^-126.
     */
    __m128i bad = _mm_setzero_si128();
    check_inputs(&bad, in, 0x36000000);
    return any(bad);
}

INLINE __m128 sum(__m128 a, __m128 b, __m128i *bad, int checked)
{
    __m128 result = _mm_add_ps(a, b);
    if (checked)
        check_small(bad, result, 0x00800000);
    return result;
}

INLINE __m128 product(__m128 a, __m128 b, __m128i *bad, int checked)
{
    __m128 result = _mm_mul_ps(a, b);
    /* A tiny exact product can round up to the smallest normal. */
    if (checked)
        check_small(bad, result, 0x00800001);
    return result;
}

INLINE __m128 project(const WorldInputs *in, __m128 local, __m128i *bad, int checked)
{
    __m128 ax = product(in->a, splat_x(local), bad, checked);
    __m128 by = product(in->b, splat_y(local), bad, checked);
    __m128 cz = product(in->c, splat_z(local), bad, checked);
    return sum(cz, sum(ax, by, bad, checked), bad, checked);
}

INLINE __m128 magnitude(__m128 x)
{
    return _mm_and_ps(x, _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
}

INLINE int invalid_corner(__m128 lo, __m128 hi)
{
    const __m128i finite = _mm_set1_epi32(0x7f7fffff);
    __m128i bad = small_nonzero(lo, 0x00800001);
    check_small(&bad, hi, 0x00800001);
    bad = _mm_or_si128(bad, _mm_cmpgt_epi32(_mm_castps_si128(magnitude(lo)), finite));
    bad = _mm_or_si128(bad, _mm_cmpgt_epi32(_mm_castps_si128(magnitude(hi)), finite));
    return any(bad);
}

#ifdef __AVX2__
INLINE __m256d bias(__m256d value, __m256d increment)
{
    const __m256i step = _mm256_set1_epi64x(1LL << 28);
    const __m256i twice = _mm256_set1_epi64x(1LL << 29);
    __m256i delta = _mm256_sub_epi64(_mm256_and_si256(_mm256_castpd_si256(increment), twice), step);
    return _mm256_castsi256_pd(_mm256_add_epi64(_mm256_castpd_si256(value), delta));
}

INLINE void corners(__m128 high, __m128 low, __m128 extent, __m128 *lo, __m128 *hi)
{
    __m256d center = _mm256_add_pd(_mm256_cvtps_pd(high), _mm256_cvtps_pd(low));
    __m256d width = _mm256_cvtps_pd(extent);
    __m256d lower = _mm256_sub_pd(center, width);
    __m256d upper = _mm256_add_pd(center, width);
    *lo = _mm256_cvtpd_ps(bias(lower, _mm256_cmp_pd(lower, _mm256_setzero_pd(), _CMP_LE_OQ)));
    *hi = _mm256_cvtpd_ps(bias(upper, _mm256_cmp_pd(upper, _mm256_setzero_pd(), _CMP_GE_OQ)));
}
#else
INLINE __m128d bias(__m128d value, __m128d increment)
{
    const __m128i step = _mm_set1_epi64x(1LL << 28);
    const __m128i twice = _mm_set1_epi64x(1LL << 29);
    __m128i delta = _mm_sub_epi64(_mm_and_si128(_mm_castpd_si128(increment), twice), step);
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(value), delta));
}

INLINE void corner_pair(__m128 high, __m128 low, __m128 extent, __m128 *lo, __m128 *hi)
{
    __m128d center = _mm_add_pd(_mm_cvtps_pd(high), _mm_cvtps_pd(low));
    __m128d width = _mm_cvtps_pd(extent);
    __m128d lower = _mm_sub_pd(center, width);
    __m128d upper = _mm_add_pd(center, width);
    *lo = _mm_cvtpd_ps(bias(lower, _mm_cmple_pd(lower, _mm_setzero_pd())));
    *hi = _mm_cvtpd_ps(bias(upper, _mm_cmpge_pd(upper, _mm_setzero_pd())));
}

INLINE void corners(__m128 high, __m128 low, __m128 extent, __m128 *lo, __m128 *hi)
{
    __m128 lo_first, hi_first, lo_last, hi_last;
    corner_pair(high, low, extent, &lo_first, &hi_first);
    corner_pair(_mm_movehl_ps(high, high), _mm_movehl_ps(low, low),
                _mm_movehl_ps(extent, extent), &lo_last, &hi_last);
    *lo = _mm_movelh_ps(lo_first, lo_last);
    *hi = _mm_movelh_ps(hi_first, hi_last);
}
#endif

INLINE int calculate(const WorldInputs *in, void *box, int checked)
{
    __m128i bad = _mm_setzero_si128();
    if (checked)
        check_inputs(&bad, in, 0x00800000);

    __m128 axis_x = project(in, in->x, &bad, checked);
    __m128 axis_y = project(in, in->y, &bad, checked);
    __m128 axis_z = project(in, in->z, &bad, checked);
    __m128 offset = project(in, in->center, &bad, checked);
    __m128 small = sum(offset, in->low, &bad, checked);
    __m128 high = sum(in->high, small, &bad, checked);
    __m128 delta = _mm_sub_ps(high, in->high);
    __m128 residual = repeat_z(_mm_sub_ps(small, delta));
    if (checked) {
        check_small(&bad, repeat_z(delta), 0x00800000);
        check_small(&bad, residual, 0x00800000);
    }

    __m128 xy = _mm_unpackhi_ps(in->x, in->y);
    __m128 widths = _mm_shuffle_ps(xy, in->z, _MM_SHUFFLE(3, 3, 3, 2));
    widths = sum(widths, in->radius, &bad, checked);
    __m128 width_x = magnitude(product(axis_x, splat_x(widths), &bad, checked));
    __m128 width_y = magnitude(product(axis_y, splat_y(widths), &bad, checked));
    __m128 width_z = magnitude(product(axis_z, splat_z(widths), &bad, checked));
    __m128 left = sum(in->pad, width_x, &bad, checked);
    __m128 right = sum(width_y, width_z, &bad, checked);
    __m128 extent = sum(left, right, &bad, checked);
    if (checked && any(bad))
        return PHYSICS_WORLDBOX_FLOAT;

    __m128 lo, hi;
    corners(high, residual, extent, &lo, &hi);
    if (invalid_corner(lo, hi))
        return PHYSICS_WORLDBOX_FLOAT;

    _mm_storeu_ps((float *)box, lo);
    _mm_storeu_ps((float *)box + 4, hi);
    return PHYSICS_WORLDBOX_DONE;
}

INLINE int overlaps_frame(uint64_t last, uint64_t start, uint64_t size)
{
    return last - start < 111 + size;
}

int physics_worldbox(const PhysicsWorldBoxCall *call, uint32_t *raised)
{
    const uint64_t limit = UINT64_C(1) << 39;
    const uint64_t shape = call->shape;
    const uint64_t transform = call->transform;
    const uint64_t dest = call->box;
    const uint64_t constants = call->constants;
    const uint64_t top = call->stack_top;
    *raised = 0;

    if (shape > limit - 192 || transform > limit - 80 || dest > limit - 32 ||
        constants > limit - 96 || top - 112 > limit - 112)
        return PHYSICS_WORLDBOX_RANGE;

    const void *radius_bytes = call->range(shape + 104, 4);
    if (!radius_bytes)
        return PHYSICS_WORLDBOX_RANGE;
    const float *local = call->range(shape + 128, 64);
    if (!local)
        return PHYSICS_WORLDBOX_RANGE;
    const float *body = call->range(transform, 80);
    if (!body)
        return PHYSICS_WORLDBOX_RANGE;
    const float *padding = call->range(constants + 80, 16);
    if (!padding)
        return PHYSICS_WORLDBOX_RANGE;
    void *box = call->writable(dest, 32);
    if (!box || !call->writable(top - 112, 112))
        return PHYSICS_WORLDBOX_RANGE;

    uint64_t last = top - 1;
    if (overlaps_frame(last, shape + 104, 4) || overlaps_frame(last, shape + 128, 64) ||
        overlaps_frame(last, transform, 80) || overlaps_frame(last, constants + 80, 16) ||
        overlaps_frame(last, dest, 32))
        return PHYSICS_WORLDBOX_ALIAS;

    WorldInputs in;
    in.a = _mm_loadu_ps(body);
    in.b = _mm_loadu_ps(body + 4);
    in.c = _mm_loadu_ps(body + 8);
    in.high = _mm_loadu_ps(body + 12);
    in.low = repeat_z(_mm_loadu_ps(body + 16));
    in.x = _mm_loadu_ps(local);
    in.y = _mm_loadu_ps(local + 4);
    in.z = _mm_loadu_ps(local + 8);
    in.center = _mm_loadu_ps(local + 12);
    in.pad = _mm_loadu_ps(padding);
    in.pad = _mm_shuffle_ps(in.pad, in.pad, _MM_SHUFFLE(1, 0, 1, 0));
    float radius;
    memcpy(&radius, radius_bytes, sizeof(radius));
    in.radius = _mm_set1_ps(radius);

    if (call->flush_to_zero && needs_tiny_checks(&in))
        return calculate(&in, box, 1);
    return calculate(&in, box, 0);
}
