#include "physics_triangle.h"

#include <emmintrin.h>
#include <math.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

static const uint64_t guest_limit = UINT64_C(1) << 39;

/* The subtraction is unsigned so negative distances also work at the window edges. */
static inline int intersects(uint64_t a, uint64_t size_a, uint64_t b, uint64_t size_b)
{
    return a - b + size_a - 1 < size_a + size_b - 1;
}

static inline int hits_shape(uint64_t a, uint64_t size, uint64_t shape, int array)
{
    if (!intersects(a, size, shape + 26, 82))
        return 0;
    if (array) {
        /* The tag, count, and two adjacent displacements fill [48, 68). */
        return intersects(a, size, shape + 26, 2) |
               intersects(a, size, shape + 48, 20) |
               intersects(a, size, shape + 80, 4) |
               intersects(a, size, shape + 104, 4);
    }
    return intersects(a, size, shape + 26, 2) |
           intersects(a, size, shape + 48, 8) |
           intersects(a, size, shape + 60, 4) |
           intersects(a, size, shape + 104, 4);
}

static inline int overlaps(uint64_t vertex, uint64_t plane, uint64_t marks,
                           uint64_t work, uint64_t shape, uint64_t unit)
{
    if (intersects(vertex, 48, plane, 64) |
        intersects(vertex, 48, marks, 5) |
        intersects(plane, 64, marks, 5) |
        intersects(vertex, 48, work, 62) |
        intersects(plane, 64, work, 62) |
        intersects(marks, 5, work, 62))
        return 1;

    if (unit < guest_limit &&
        (intersects(vertex, 48, unit, 8) |
         intersects(plane, 64, unit, 8) |
         intersects(marks, 5, unit, 8) |
         hits_shape(unit, 8, shape, 0)))
        return 1;

    return hits_shape(vertex, 48, shape, 1) ||
           hits_shape(plane, 64, shape, 1) ||
           hits_shape(marks, 5, shape, 1) ||
           hits_shape(work, 62, shape, 0);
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

static inline float signed_zero(float value)
{
    return bits_float(float_bits(value) & UINT32_C(0x80000000));
}

static inline float flush_subnormal(float value)
{
    return (float_bits(value) << 1) < UINT32_C(0x01000000) ? signed_zero(value) : value;
}

static inline float flush_product(float a, float b, int *boundary)
{
    float product = a * b;
    /* A binary32 product is exact in binary64, including below FLT_MIN. */
    if ((float_bits(product) << 1) == UINT32_C(0x01000000) &&
        fabs((double)a * (double)b) < 0x1p-126) {
        *boundary = 1;
        return signed_zero(product);
    }
    return flush_subnormal(product);
}

static inline float flush_quotient(float a, float b, int *boundary)
{
    float quotient = a / b;
    if ((float_bits(quotient) << 1) == UINT32_C(0x01000000) &&
        fabs((double)a) < fabs((double)b) * 0x1p-126) {
        *boundary = 1;
        return signed_zero(quotient);
    }
    return flush_subnormal(quotient);
}

static inline int scales(uint32_t length_bits)
{
    return (length_bits & UINT32_C(0x7f800000)) != 0;
}

static inline int finish_plane(__m128 value, __m128 *plane)
{
    /* A NaN in any live arithmetic lane propagates to a plane word. */
    if (_mm_movemask_ps(_mm_cmpunord_ps(value, value)))
        return PHYSICS_TRIANGLE_FLOAT;
    *plane = value;
    return PHYSICS_TRIANGLE_DONE;
}

/* Recompute near the underflow boundary without changing any MXCSR controls. */
static int plane_with_flush(const unsigned char *work, const unsigned char *unit,
                            __m128 *plane)
{
    float a[3], b[3], c[3], e1[3], e2[3], n[3];
    int boundary = 0;
    memcpy(a, work, sizeof a);
    memcpy(b, work + 12, sizeof b);
    memcpy(c, work + 24, sizeof c);
    for (int i = 0; i < 3; ++i) {
        a[i] = flush_subnormal(a[i]);
        e1[i] = flush_subnormal(flush_subnormal(b[i]) - a[i]);
        e2[i] = flush_subnormal(flush_subnormal(c[i]) - a[i]);
    }
    for (int i = 0; i < 3; ++i) {
        int j = (i + 1) % 3;
        int k = (i + 2) % 3;
        float first = flush_product(e1[j], e2[k], &boundary);
        float second = flush_product(e2[j], e1[k], &boundary);
        n[i] = flush_subnormal(first - second);
    }

    float xx = flush_product(n[0], n[0], &boundary);
    float yy = flush_product(n[1], n[1], &boundary);
    float zz = flush_product(n[2], n[2], &boundary);
    float length = flush_subnormal(flush_subnormal(xx + yy) + zz);
    float inv0 = 0.0f, inv1 = 0.0f;
    if (scales(float_bits(length))) {
        float k0, k1;
        if (!unit)
            return PHYSICS_TRIANGLE_RANGE;
        memcpy(&k0, unit, sizeof k0);
        memcpy(&k1, unit + 4, sizeof k1);
        float root = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(length)));
        inv0 = flush_quotient(flush_subnormal(k0), root, &boundary);
        inv1 = flush_quotient(flush_subnormal(k1), root, &boundary);
    }

    float ax = flush_product(a[0], n[0], &boundary);
    float ay = flush_product(a[1], n[1], &boundary);
    float az = flush_product(a[2], n[2], &boundary);
    float dot = flush_subnormal(az + flush_subnormal(ax + ay));
    float d = bits_float(float_bits(dot) ^ UINT32_C(0x80000000));
    __m128 value = _mm_setr_ps(flush_product(inv0, n[0], &boundary),
                               flush_product(inv1, n[1], &boundary),
                               flush_product(inv0, n[2], &boundary),
                               flush_product(inv1, d, &boundary));
    if (boundary)
        return PHYSICS_TRIANGLE_FLOAT;
    return finish_plane(value, plane);
}

/* Identify every nonzero magnitude below 2^-125, including the rounding boundary. */
static inline __m128i tiny(__m128 value)
{
    const __m128i signless = _mm_set1_epi32(0x7fffffff);
    __m128i magnitude = _mm_and_si128(_mm_castps_si128(value), signless);
    __m128i biased = _mm_add_epi32(magnitude, signless);
    return _mm_cmpgt_epi32(_mm_set1_epi32(-2130706433), biased);
}

static inline __m128 load_vector(const unsigned char *data)
{
    return _mm_castsi128_ps(_mm_loadu_si128((const __m128i_u *)data));
}

static inline void store_vector(unsigned char *data, __m128 value)
{
    _mm_storeu_si128((__m128i_u *)data, _mm_castps_si128(value));
}

static inline __m128 select_y(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1));
}

static inline __m128 select_z(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
}

static int make_plane(const unsigned char *work, const unsigned char *unit,
                      int flush, __m128 *plane)
{
    __m128 a = load_vector(work);
    __m128 b = load_vector(work + 12);
    __m128 c = load_vector(work + 24);
    c = _mm_shuffle_ps(c, c, _MM_SHUFFLE(2, 2, 1, 0));
    __m128 e1 = _mm_sub_ps(b, a);
    __m128 e2 = _mm_sub_ps(c, a);
    __m128 e1_rotated = _mm_shuffle_ps(e1, e1, _MM_SHUFFLE(1, 0, 2, 1));
    __m128 e2_rotated = _mm_shuffle_ps(e2, e2, _MM_SHUFFLE(1, 0, 2, 1));
    __m128 first = _mm_mul_ps(e1, e2_rotated);
    __m128 second = _mm_mul_ps(e2, e1_rotated);
    /* The cross product's first three lanes are z, x, y. */
    __m128 normal = _mm_sub_ps(first, second);
    __m128 squares = _mm_mul_ps(normal, normal);
    __m128 length_xy = _mm_add_ss(select_y(squares), select_z(squares));
    __m128 length = _mm_add_ss(length_xy, squares);

    if (flush) {
        __m128i inputs = _mm_or_si128(tiny(a), _mm_or_si128(tiny(b), tiny(c)));
        __m128i edges = _mm_or_si128(tiny(e1), tiny(e2));
        __m128i cross = _mm_or_si128(tiny(first), tiny(second));
        __m128i norm = _mm_or_si128(tiny(normal), tiny(squares));
        __m128i checked = _mm_or_si128(_mm_or_si128(inputs, edges), _mm_or_si128(cross, norm));
        if (_mm_movemask_ps(_mm_castsi128_ps(checked)) & 7)
            return plane_with_flush(work, unit, plane);
    }

    __m128 inverse = _mm_setzero_ps();
    __m128 coefficients = inverse;
    if (scales((uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(length)))) {
        if (!unit)
            return PHYSICS_TRIANGLE_RANGE;
        coefficients = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i_u *)unit));
        coefficients = _mm_movelh_ps(coefficients, coefficients);
        __m128 root = _mm_sqrt_ss(length);
        inverse = _mm_div_ps(coefficients, _mm_shuffle_ps(root, root, 0));
    }

    __m128 a_rotated = _mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 1, 0, 2));
    __m128 terms = _mm_mul_ps(a_rotated, normal);
    __m128 inner = _mm_add_ss(select_y(terms), select_z(terms));
    __m128 dot = _mm_add_ss(terms, inner);
    __m128 d = _mm_xor_ps(dot, _mm_set1_ps(-0.0f));
    __m128 zd = _mm_unpacklo_ps(normal, d);
    __m128 components = _mm_shuffle_ps(normal, zd, _MM_SHUFFLE(1, 0, 2, 1));
    __m128 value = _mm_mul_ps(inverse, components);

    if (flush) {
        __m128i quotients = _mm_or_si128(tiny(coefficients), tiny(inverse));
        __m128i checked = _mm_or_si128(quotients, tiny(value));
        __m128i sums = _mm_or_si128(tiny(inner), tiny(dot));
        if (_mm_movemask_ps(_mm_castsi128_ps(checked)) ||
            (_mm_movemask_ps(_mm_castsi128_ps(tiny(terms))) & 7) ||
            (_mm_movemask_ps(_mm_castsi128_ps(sums)) & 1))
            return plane_with_flush(work, unit, plane);
    }

    return finish_plane(value, plane);
}

int physics_triangle(const PhysicsTriangleCall *call, uint32_t *raised)
{
    *raised = 0;
    uint64_t work_address = call->work;
    uint64_t shape_address = call->shape;
    if (work_address > guest_limit - 2446 || shape_address > guest_limit - 108)
        return PHYSICS_TRIANGLE_RANGE;

    work_address += 2384;
    const unsigned char *work = call->range(work_address, 62);
    unsigned char *shape = call->writable(shape_address + 26, 82);
    if (!work || !shape)
        return PHYSICS_TRIANGLE_RANGE;

    int32_t vertex_disp, plane_disp, mark_disp;
    memcpy(&vertex_disp, shape + (56 - 26), sizeof vertex_disp);
    memcpy(&plane_disp, shape + (64 - 26), sizeof plane_disp);
    memcpy(&mark_disp, shape + (80 - 26), sizeof mark_disp);
    if (!vertex_disp || !plane_disp || !mark_disp)
        return PHYSICS_TRIANGLE_RANGE;

    uint64_t vertex_address = (int64_t)shape_address + 56 + vertex_disp;
    uint64_t plane_address = (int64_t)shape_address + 64 + plane_disp;
    uint64_t marks_address = (int64_t)shape_address + 83 + mark_disp;
    if (vertex_address > guest_limit - 48 || plane_address > guest_limit - 64 ||
        marks_address > guest_limit - 5)
        return PHYSICS_TRIANGLE_RANGE;

    unsigned char *vertices = call->writable(vertex_address, 48);
    unsigned char *planes = call->writable(plane_address, 64);
    unsigned char *marks = call->writable(marks_address, 5);
    if (!vertices || !planes || !marks)
        return PHYSICS_TRIANGLE_RANGE;

    uint64_t unit_address = call->unit;
    const unsigned char *unit = NULL;
    if (unit_address <= guest_limit - 8)
        unit = call->range(unit_address, 8);

    __m128 plane;
    int result;
    if (!unit) {
        /* An unscaled plane never requires the unit span. */
        result = make_plane(work, NULL, call->flush_to_zero, &plane);
        if (result == PHYSICS_TRIANGLE_RANGE)
            return result;
    }
    if (overlaps(vertex_address, plane_address, marks_address, work_address,
                 shape_address, unit_address))
        return PHYSICS_TRIANGLE_ALIAS;
    if (unit)
        result = make_plane(work, unit, call->flush_to_zero, &plane);
    if (result != PHYSICS_TRIANGLE_DONE)
        return result;

    uint16_t flags;
    memcpy(&flags, work + 60, sizeof flags);
    uint32_t count = 3 + ((flags >> 10) & 1);
    store_vector(vertices, load_vector(work));
    store_vector(vertices + 16, load_vector(work + 16));
    __m128 last = load_vector(work + (count == 4 ? 32 : 24));
    if (count == 3)
        last = _mm_shuffle_ps(last, last, _MM_SHUFFLE(2, 1, 0, 2));
    store_vector(vertices + 32, last);

    marks[0] = 3;
    marks[4] = 3;
    store_vector(planes, plane);
    store_vector(planes + 16, _mm_xor_ps(plane, _mm_set1_ps(-0.0f)));
    store_vector(planes + 32, plane);
    store_vector(planes + 48, plane);
    memcpy(shape, &flags, sizeof flags);
    memcpy(shape + (48 - 26), work + 48, 8);
    memcpy(shape + (60 - 26), &count, sizeof count);
    memcpy(shape + (104 - 26), work + 56, 4);
    return PHYSICS_TRIANGLE_DONE;
}
