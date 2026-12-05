#include "physics_triangle.h"

#include <emmintrin.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#define GUEST_LIMIT (UINT64_C(1) << 39)
#define FLOAT_MAG UINT32_C(0x7fffffff)
#define FLOAT_NORMAL UINT32_C(0x00800000)
#define FLOAT_EXP UINT32_C(0x7f800000)
#define FLOAT_SIGN UINT32_C(0x80000000)

static inline int32_t load_displacement(const unsigned char *address)
{
    int32_t displacement;
    memcpy(&displacement, address, sizeof displacement);
    return displacement;
}

static inline int intersects(uint64_t a, unsigned a_size,
                             uint64_t b, unsigned b_size)
{
    return a - b + (a_size - 1) < a_size + b_size - 1;
}

static inline int hits_shape(uint64_t a, unsigned size, uint64_t shape,
                             int includes_displacements)
{
    if (!intersects(a, size, shape, 82))
        return 0;
    // Shape addresses here are relative to the start of its writable span.
    return intersects(a, size, shape, 2) ||
           intersects(a, size, shape + 78, 4) ||
           (includes_displacements
                ? intersects(a, size, shape + 22, 20) ||
                  intersects(a, size, shape + 54, 4)
                : intersects(a, size, shape + 22, 8) ||
                  intersects(a, size, shape + 34, 4));
}

static inline int overlaps(uint64_t work, uint64_t shape, uint64_t unit,
                           uint64_t vertex, uint64_t plane, uint64_t marks)
{
    return intersects(vertex, 48, plane, 64) ||
           intersects(vertex, 48, marks, 5) ||
           intersects(plane, 64, marks, 5) ||
           intersects(vertex, 48, work, 62) ||
           intersects(plane, 64, work, 62) ||
           intersects(marks, 5, work, 62) ||
           intersects(vertex, 48, unit, 8) ||
           intersects(plane, 64, unit, 8) ||
           intersects(marks, 5, unit, 8) ||
           hits_shape(vertex, 48, shape, 1) ||
           hits_shape(plane, 64, shape, 1) ||
           hits_shape(marks, 5, shape, 1) ||
           hits_shape(work, 62, shape, 0) ||
           hits_shape(unit, 8, shape, 0);
}

static inline uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static inline float bits_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static inline float flush_single(float value)
{
    uint32_t bits = float_bits(value);
    return bits_float((bits & FLOAT_MAG) < FLOAT_NORMAL ? bits & FLOAT_SIGN : bits);
}

static inline float multiply_fz(float x, float y, unsigned *boundary)
{
    float rounded = x * y;
    if ((float_bits(rounded) & FLOAT_MAG) == FLOAT_NORMAL) {
        double exact = (double)x * (double)y;
        *boundary |= exact > -0x1p-126 && exact < 0x1p-126;
    }
    return flush_single(rounded);
}

static inline float divide_fz(float x, float y, unsigned *boundary)
{
    float rounded = x / y;
    if ((float_bits(rounded) & FLOAT_MAG) == FLOAT_NORMAL) {
        // Compare the exact quotient to 2^-126 by scaling the divisor.
        double numerator = (double)bits_float(float_bits(x) & FLOAT_MAG);
        double divisor = (double)bits_float(float_bits(y) & FLOAT_MAG);
        *boundary |= numerator < 0x1p-126 * divisor;
    }
    return flush_single(rounded);
}

static inline __m128i magnitude(__m128 value)
{
    return _mm_and_si128(_mm_castps_si128(value), _mm_set1_epi32(FLOAT_MAG));
}

static inline __m128i small_nonzero(__m128 value, uint32_t limit)
{
    // Positive magnitudes shift into the negative signed integer range.
    // Zero maps to INT32_MAX and does not match the comparison.
    __m128i shifted = _mm_add_epi32(magnitude(value), _mm_set1_epi32(FLOAT_MAG));
    return _mm_cmpgt_epi32(_mm_set1_epi32((int32_t)(limit + FLOAT_MAG)), shifted);
}

static inline int nonfinite_plane(__m128 plane)
{
    return _mm_movemask_ps(_mm_castsi128_ps(
        _mm_cmpgt_epi32(magnitude(plane), _mm_set1_epi32(FLOAT_EXP - 1))));
}

static int plane_fz(const unsigned char *work, const unsigned char *unit,
                    __m128 *plane)
{
    float a[3], b[3], c[3], e1[3], e2[3];
    unsigned boundary = 0;
    memcpy(a, work, sizeof a);
    memcpy(b, work + 12, sizeof b);
    memcpy(c, work + 24, sizeof c);
    for (unsigned i = 0; i < 3; ++i) {
        a[i] = flush_single(a[i]);
        e1[i] = flush_single(flush_single(b[i]) - a[i]);
        e2[i] = flush_single(flush_single(c[i]) - a[i]);
    }

    float nyz = multiply_fz(e1[1], e2[2], &boundary);
    float nzy = multiply_fz(e2[1], e1[2], &boundary);
    float nzx = multiply_fz(e1[2], e2[0], &boundary);
    float nxz = multiply_fz(e2[2], e1[0], &boundary);
    float nxy = multiply_fz(e1[0], e2[1], &boundary);
    float nyx = multiply_fz(e2[0], e1[1], &boundary);
    float nx = flush_single(nyz - nzy);
    float ny = flush_single(nzx - nxz);
    float nz = flush_single(nxy - nyx);

    float xx = multiply_fz(nx, nx, &boundary);
    float yy = multiply_fz(ny, ny, &boundary);
    float zz = multiply_fz(nz, nz, &boundary);
    float length = flush_single(flush_single(xx + yy) + zz);
    float inv0 = 0.0f, inv1 = 0.0f;
    if (float_bits(length) & FLOAT_EXP) {
        float k[2];
        memcpy(k, unit, sizeof k);
        float root = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(length)));
        inv0 = divide_fz(flush_single(k[0]), root, &boundary);
        inv1 = divide_fz(flush_single(k[1]), root, &boundary);
    }

    float ax = multiply_fz(a[0], nx, &boundary);
    float ay = multiply_fz(a[1], ny, &boundary);
    float az = multiply_fz(a[2], nz, &boundary);
    float dot = flush_single(az + flush_single(ax + ay));
    float d = bits_float(float_bits(dot) ^ FLOAT_SIGN);
    float x = multiply_fz(inv0, nx, &boundary);
    float y = multiply_fz(inv1, ny, &boundary);
    float z = multiply_fz(inv0, nz, &boundary);
    float w = multiply_fz(inv1, d, &boundary);
    *plane = _mm_setr_ps(x, y, z, w);
    return !boundary && !nonfinite_plane(*plane);
}

static inline __m128 load_xyz(const unsigned char *address)
{
    __m128 xyz;
    memcpy(&xyz, address, sizeof xyz);
    return _mm_and_ps(xyz, _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)));
}

static inline __m128 sum_xy(__m128 x)
{
    return _mm_add_ss(x, _mm_shuffle_ps(x, x, _MM_SHUFFLE(1, 1, 1, 1)));
}

static inline __m128 broadcast_z(__m128 x)
{
    return _mm_shuffle_ps(x, x, _MM_SHUFFLE(2, 2, 2, 2));
}

static inline int calculate_plane(const unsigned char *work,
                                  const unsigned char *unit, unsigned fz,
                                  __m128 *plane)
{
    __m128 a = load_xyz(work);
    __m128 b = load_xyz(work + 12);
    __m128 c = load_xyz(work + 24);
    if (fz) {
        // Coordinates with these magnitudes are multiples of 2^-31. The
        // smallest quantum through the length and dot sums is 2^-124.
        __m128i small = _mm_or_si128(small_nonzero(a, 0x3b800000),
                                    small_nonzero(b, 0x3b800000));
        small = _mm_or_si128(small, small_nonzero(c, 0x3b800000));
        if (_mm_movemask_ps(_mm_castsi128_ps(small)))
            return plane_fz(work, unit, plane);
    }

    __m128 e1 = _mm_sub_ps(b, a);
    __m128 e2 = _mm_sub_ps(c, a);
    __m128 e1_yzx = _mm_shuffle_ps(e1, e1, _MM_SHUFFLE(3, 0, 2, 1));
    __m128 e2_yzx = _mm_shuffle_ps(e2, e2, _MM_SHUFFLE(3, 0, 2, 1));
    __m128 zxy = _mm_sub_ps(_mm_mul_ps(e1, e2_yzx), _mm_mul_ps(e2, e1_yzx));
    __m128 n = _mm_shuffle_ps(zxy, zxy, _MM_SHUFFLE(3, 0, 2, 1));

    __m128 squares = _mm_mul_ps(n, n);
    __m128 length = _mm_add_ss(sum_xy(squares), broadcast_z(squares));
    __m128 inverse = _mm_setzero_ps();
    if (float_bits(_mm_cvtss_f32(length)) & FLOAT_EXP) {
        __m128 k = _mm_setzero_ps();
        memcpy(&k, unit, 8);
        // With a finite root at most 2^64, a nonzero |k| >= 2^-62
        // cannot give a tiny quotient.
        if (fz && _mm_movemask_ps(_mm_castsi128_ps(small_nonzero(k, 0x20800000))))
            return plane_fz(work, unit, plane);
        __m128 root = _mm_sqrt_ss(length);
        root = _mm_shuffle_ps(root, root, 0);
        __m128 pair = _mm_div_ps(k, root);
        inverse = _mm_shuffle_ps(pair, pair, _MM_SHUFFLE(1, 0, 1, 0));
    }

    __m128 products = _mm_mul_ps(a, n);
    __m128 dot = _mm_add_ss(broadcast_z(products), sum_xy(products));
    __m128 d = _mm_xor_ps(dot, _mm_set1_ps(-0.0f));
    d = _mm_shuffle_ps(d, d, 0);
    __m128 nd = _mm_movelh_ps(n, _mm_unpackhi_ps(n, d));
    *plane = _mm_mul_ps(inverse, nd);
    if (fz && _mm_movemask_ps(_mm_castsi128_ps(small_nonzero(*plane, FLOAT_NORMAL + 1))))
        return plane_fz(work, unit, plane);
    return !nonfinite_plane(*plane);
}

int physics_triangle(const PhysicsTriangleCall *call, uint32_t *raised)
{
    *raised = 0;
    if (call->work > GUEST_LIMIT - 2446 || call->shape > GUEST_LIMIT - 108 ||
        call->unit > GUEST_LIMIT - 8)
        return PHYSICS_TRIANGLE_RANGE;

    uint64_t work = call->work + 2384, shape = call->shape + 26, unit = call->unit;
    const unsigned char *source = call->range(work, 62);
    unsigned char *target = call->writable(shape, 82);
    const unsigned char *pair = call->range(unit, 8);
    if (!source || !target || !pair)
        return PHYSICS_TRIANGLE_RANGE;

    int32_t v_delta = load_displacement(target + 30);
    int32_t p_delta = load_displacement(target + 38);
    int32_t m_delta = load_displacement(target + 54);
    uint64_t vertex = shape + 30 + (int64_t)v_delta;
    uint64_t plane = shape + 38 + (int64_t)p_delta;
    uint64_t mark_array = shape + 54 + (int64_t)m_delta;
    if (!v_delta || !p_delta || !m_delta || vertex > GUEST_LIMIT - 48 ||
        plane > GUEST_LIMIT - 64 || mark_array > GUEST_LIMIT - 8)
        return PHYSICS_TRIANGLE_RANGE;
    uint64_t marks = mark_array + 3;

    unsigned char *vertices = call->writable(vertex, 48);
    unsigned char *planes = call->writable(plane, 64);
    unsigned char *mark = call->writable(marks, 5);
    if (!vertices || !planes || !mark)
        return PHYSICS_TRIANGLE_RANGE;
    if (overlaps(work, shape, unit, vertex, plane, marks))
        return PHYSICS_TRIANGLE_ALIAS;

    __m128 p;
    if (!calculate_plane(source, pair, call->flush_to_zero, &p))
        return PHYSICS_TRIANGLE_FLOAT;

    uint16_t flags;
    memcpy(&flags, source + 60, sizeof flags);
    uint32_t count = 3 + ((flags >> 10) & 1);
    memcpy(vertices, source, 36);
    memcpy(vertices + 36, source + (count == 4 ? 36 : 24), 12);
    mark[0] = 3;
    mark[4] = 3;
    __m128 negated = _mm_xor_ps(p, _mm_set1_ps(-0.0f));
    memcpy(planes, &p, sizeof p);
    memcpy(planes + 16, &negated, sizeof negated);
    memcpy(planes + 32, &p, sizeof p);
    memcpy(planes + 48, &p, sizeof p);
    memcpy(target, &flags, sizeof flags);
    memcpy(target + 22, source + 48, 8);
    memcpy(target + 34, &count, sizeof count);
    memcpy(target + 78, source + 56, 4);
    return PHYSICS_TRIANGLE_DONE;
}
