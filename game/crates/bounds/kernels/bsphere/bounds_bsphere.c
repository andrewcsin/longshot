#include "bounds_bsphere.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#if defined(__SSE2__)
#include <immintrin.h>
#endif

#if defined(__AVX2__) && defined(__FMA__)
#define VECTOR_KERNEL 1
#else
#define VECTOR_KERNEL 0
#endif

typedef union {
    float lane[4];
#if VECTOR_KERNEL
    __m128 vector;
#endif
} Centre;

typedef struct {
    Centre centre;
    float radius;
} Sphere;

static uint64_t read_u64(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static unsigned read_index(const uint8_t *p)
{
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static bool touches_output(uint64_t start, uint64_t length,
                           uint64_t record, uint64_t frame)
{
    /* The unsigned differences also work for ranges starting at address zero. */
    return record - (start - 31) < length + 31 ||
           frame - (start - 143) < length + 143;
}

static uint32_t magnitude(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits & UINT32_C(0x7fffffff);
}

#define MIN_NORMAL UINT32_C(0x00800000)
#define INFINITY_BITS UINT32_C(0x7f800000)
#define DISTANCE_FLOOR 0x1.a36e2ep-14f

static bool subnormal(uint32_t mag)
{
    return mag != 0 && mag < MIN_NORMAL;
}

static bool operand_ok(float value, bool fz)
{
    uint32_t mag = magnitude(value);
    return mag < INFINITY_BITS && (!fz || !subnormal(mag));
}

static bool large(uint32_t mag)
{
    return mag > MIN_NORMAL && mag < INFINITY_BITS;
}

static bool sum_ok(float value, bool fz)
{
    uint32_t mag = magnitude(value);
    return mag < INFINITY_BITS && (!fz || mag == 0 || mag > MIN_NORMAL);
}

/* The caller has established that the operands of each of these are finite
   and, in FZ mode, free of subnormals. */
static bool product_ok(float a, float b, float value)
{
    return large(magnitude(value)) || magnitude(a) == 0 || magnitude(b) == 0;
}

static bool quotient_ok(float a, float b, float value)
{
    return magnitude(b) != 0 && (large(magnitude(value)) || magnitude(a) == 0);
}

static float root(float x)
{
#if defined(__SSE2__)
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#else
    return sqrtf(x);
#endif
}

/* All operands here are finite. The product is exact in binary64. Round an
   inexact binary64 sum to odd so the final conversion rounds only once. */
static float fused(float a, float b, float w)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(w)));
#else
    double product = (double)a * (double)b;
    double addend = w;
    double sum = product + addend;
    uint64_t bits;
    memcpy(&bits, &sum, sizeof(bits));
    if ((bits & 1) == 0) {
        double larger = product, smaller = addend;
        if (fabs(product) < fabs(addend)) {
            larger = addend;
            smaller = product;
        }
        double residual = smaller - (sum - larger);
        if (residual != 0.0) {
            if ((residual < 0.0) == (sum < 0.0))
                ++bits;
            else
                --bits;
            memcpy(&sum, &bits, sizeof(sum));
        }
    }
    return (float)sum;
#endif
}

static bool fused_ok(float a, float b, float w, float value)
{
    uint32_t mag = magnitude(value);
    return large(mag) || (mag == 0 && (double)a * (double)b == -(double)w);
}

static bool squared_length(const float v[4], float *length)
{
    float q[4];
    for (unsigned k = 0; k < 4; ++k) {
        q[k] = v[k] * v[k];
        if (!product_ok(v[k], v[k], q[k]))
            return false;
    }
    /* The squares are nonnegative and are each zero or large. The final
       finite sum establishes the class of the two partial sums too. */
    *length = (q[2] + q[0]) + (q[3] + q[1]);
    return magnitude(*length) < INFINITY_BITS;
}

static bool __attribute__((noinline))
place_checked(const uint8_t *local, const uint8_t *matrix, bool fz, Sphere *out)
{
    float input[4], m[4][4];
    memcpy(input, local, sizeof(input));
    memcpy(m, matrix, sizeof(m));
    for (unsigned k = 0; k < 4; ++k) {
        if (!operand_ok(input[k], fz))
            return false;
    }
    for (unsigned k = 0; k < 4; ++k) {
        if (!operand_ok(m[0][k], fz) || !operand_ok(m[1][k], fz) ||
            !operand_ok(m[2][k], fz) || !operand_ok(m[3][k], fz))
            return false;
        float p = m[0][k] * input[0];
        if (!product_ok(m[0][k], input[0], p))
            return false;
        float q = fused(m[1][k], input[1], p);
        if (!fused_ok(m[1][k], input[1], p, q))
            return false;
        float w = fused(m[2][k], input[2], q);
        if (!fused_ok(m[2][k], input[2], q, w))
            return false;
        out->centre.lane[k] = w + m[3][k];
        if (!sum_ok(out->centre.lane[k], fz))
            return false;
    }

    float length[3];
    for (unsigned j = 0; j < 3; ++j) {
        if (!squared_length(m[j], &length[j]))
            return false;
        length[j] = root(length[j]);
    }
    float scale = length[0];
    if (scale < length[1])
        scale = length[1];
    if (scale < length[2])
        scale = length[2];
    out->radius = input[3] * scale;
    return product_ok(input[3], scale, out->radius);
}

enum { KEEP, REPLACE, MERGE, OUTSIDE_CLASS };

static int __attribute__((noinline))
fold_checked(Sphere *current, const Sphere *incoming, bool fz)
{
    float d[4], dist2;
    for (unsigned k = 0; k < 4; ++k) {
        d[k] = incoming->centre.lane[k] - current->centre.lane[k];
        if (!sum_ok(d[k], fz))
            return OUTSIDE_CLASS;
    }
    if (!squared_length(d, &dist2))
        return OUTSIDE_CLASS;
    float r = incoming->radius, R = current->radius;
    float gap = r - R;
    float gap2 = gap * gap;
    if (!sum_ok(gap, fz) || !product_ok(gap, gap, gap2))
        return OUTSIDE_CLASS;
    float limit = gap2 < DISTANCE_FLOOR ? DISTANCE_FLOOR : gap2;
    if (dist2 < limit)
        return R > r ? KEEP : REPLACE;

    /* dist2 is finite and at least DISTANCE_FLOOR. The root, reciprocal,
       and product below are therefore all large. */
    float distance = root(dist2);
    float inv = 1.0f / distance;
    float dd = dist2 * inv;
    float radii = r + R;
    float diameter = dd + radii;
    if (!sum_ok(radii, fz) || !sum_ok(diameter, fz))
        return OUTSIDE_CLASS;
    float radius = diameter * 0.5f;
    if (!product_ok(diameter, 0.5f, radius))
        return OUTSIDE_CLASS;
    float growth = radius - R;
    if (!sum_ok(growth, fz))
        return OUTSIDE_CLASS;
    float t = growth / dd;
    if (!quotient_ok(growth, dd, t))
        return OUTSIDE_CLASS;
    for (unsigned k = 0; k < 4; ++k) {
        float shift = d[k] * t;
        float centre = current->centre.lane[k] + shift;
        if (!product_ok(d[k], t, shift) || !sum_ok(centre, fz))
            return OUTSIDE_CLASS;
        current->centre.lane[k] = centre;
    }
    current->radius = radius;
    return MERGE;
}

#if VECTOR_KERNEL
/* Zero is allowed as well as the inclusive interval of magnitudes. Flipping
   the sign bit of the unsigned interval test gives a signed comparison. */
static __m128i outside4(__m128 v, uint32_t low, uint32_t high)
{
    __m128i mag = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(INT32_MAX));
    __m128i shifted = _mm_add_epi32(mag, _mm_set1_epi32((int)(UINT32_C(0x80000000) - low)));
    __m128i limit = _mm_set1_epi32((int)(UINT32_C(0x80000000) + high - low));
    __m128i outside = _mm_cmpgt_epi32(shifted, limit);
    return _mm_andnot_si128(_mm_cmpeq_epi32(mag, _mm_setzero_si128()), outside);
}

static __m256i outside8(__m256 v, uint32_t low, uint32_t high)
{
    __m256i mag = _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(INT32_MAX));
    __m256i shifted = _mm256_add_epi32(mag, _mm256_set1_epi32((int)(UINT32_C(0x80000000) - low)));
    __m256i limit = _mm256_set1_epi32((int)(UINT32_C(0x80000000) + high - low));
    __m256i outside = _mm256_cmpgt_epi32(shifted, limit);
    return _mm256_andnot_si256(_mm256_cmpeq_epi32(mag, _mm256_setzero_si256()), outside);
}

static bool within(float value, uint32_t low, uint32_t high)
{
    uint32_t mag = magnitude(value);
    return mag - low <= high - low || mag == 0;
}

static bool place(const uint8_t *local, const uint8_t *matrix, bool fz, Sphere *out)
{
    const uint32_t low = 97u << 23, high = 157u << 23; /* 2^-30, 2^30 */
    __m128 input = _mm_loadu_ps((const float *)local);
    __m256 first = _mm256_loadu_ps((const float *)matrix);
    __m256 second = _mm256_loadu_ps((const float *)(matrix + 32));
    __m256i bad_axes = _mm256_or_si256(outside8(first, low, high), outside8(second, low, high));
    __m128i bad_local = outside4(input, low, high);
    if (__builtin_expect(!_mm256_testz_si256(bad_axes, bad_axes) ||
                         !_mm_testz_si128(bad_local, bad_local), 0))
        return place_checked(local, matrix, fz, out);

    /* Each input is a multiple of 2^-53. The products and all cancellations
       in the centre are multiples of 2^-106, also after rounding. The upper
       bound leaves headroom for every product, sum and root. */
    __m128 row0 = _mm256_castps256_ps128(first);
    __m128 row1 = _mm256_extractf128_ps(first, 1);
    __m128 row2 = _mm256_castps256_ps128(second);
    __m128 row3 = _mm256_extractf128_ps(second, 1);
    __m128 x = _mm_shuffle_ps(input, input, _MM_SHUFFLE(0, 0, 0, 0));
    __m128 y = _mm_shuffle_ps(input, input, _MM_SHUFFLE(1, 1, 1, 1));
    __m128 z = _mm_shuffle_ps(input, input, _MM_SHUFFLE(2, 2, 2, 2));
    __m128 rho = _mm_shuffle_ps(input, input, _MM_SHUFFLE(3, 3, 3, 3));
    __m128 c = _mm_mul_ps(row0, x);
    c = _mm_fmadd_ps(row1, y, c);
    c = _mm_fmadd_ps(row2, z, c);
    out->centre.vector = _mm_add_ps(c, row3);

    __m256 squares01 = _mm256_mul_ps(first, first);
    __m256 pairs01 = _mm256_add_ps(_mm256_permute_ps(squares01, 0x4e), squares01);
    __m128 squares2 = _mm_mul_ps(row2, row2);
    __m128 pairs2 = _mm_add_ps(_mm_movehl_ps(squares2, squares2), squares2);
    __m128 pairs = _mm_unpacklo_ps(_mm256_castps256_ps128(pairs01),
                                   _mm256_extractf128_ps(pairs01, 1));
    __m128 even = _mm_shuffle_ps(pairs, pairs2, _MM_SHUFFLE(0, 0, 1, 0));
    __m128 odd = _mm_shuffle_ps(pairs, pairs2, _MM_SHUFFLE(1, 1, 3, 2));
    __m128 lengths = _mm_sqrt_ps(_mm_add_ps(even, odd));
    __m128 scale = _mm_max_ss(lengths, _mm_shuffle_ps(lengths, lengths, 0x55));
    scale = _mm_max_ss(scale, _mm_shuffle_ps(lengths, lengths, 0xaa));
    out->radius = _mm_cvtss_f32(_mm_mul_ss(rho, scale));
    return true;
}

static int fold(Sphere *current, const Sphere *incoming, bool fz)
{
    const uint32_t low = 77u << 23, high = 177u << 23; /* 2^-50, 2^50 */
    __m128 d = _mm_sub_ps(incoming->centre.vector, current->centre.vector);
    float r = incoming->radius, R = current->radius;
    float gap = r - R;
    __m128i bad_delta = outside4(d, low, high);
    if (__builtin_expect(!_mm_testz_si128(bad_delta, bad_delta) || !within(gap, low, high), 0))
        return fold_checked(current, incoming, fz);

    __m128 squares = _mm_mul_ps(d, d);
    __m128 pairs = _mm_add_ps(_mm_movehl_ps(squares, squares), squares);
    __m128 norm = _mm_add_ss(pairs, _mm_shuffle_ps(pairs, pairs, 0x55));
    float gap2 = gap * gap;
    float limit = gap2 < DISTANCE_FLOOR ? DISTANCE_FLOOR : gap2;
    if (_mm_cvtss_f32(norm) < limit)
        return R > r ? KEEP : REPLACE;

    if (__builtin_expect(!(r >= 0.0f && R >= 0.0f && r <= 0x1p100f && R <= 0x1p100f), 0))
        return fold_checked(current, incoming, fz);

    /* Bounded deltas make their squares and the distance operations safe.
       With nonnegative radii the new radius is at least half the distance.
       Its difference with R is then either zero or at least 2^-32 in
       magnitude, enough to keep the division away from underflow. */
    float distance = _mm_cvtss_f32(_mm_sqrt_ss(norm));
    float inv = 1.0f / distance;
    float dd = _mm_cvtss_f32(norm) * inv;
    float radius = (dd + (r + R)) * 0.5f;
    float t = (radius - R) / dd;
    if (__builtin_expect(!within(t, 87u << 23, 167u << 23), 0))
        return fold_checked(current, incoming, fz);

    /* A nonzero shift is between 2^-90 and 2^90. Cancellation with
       a binary32 centre cannot give a tiny nonzero sum, and this shift
       is too small to push even the largest finite centre to infinity. */
    __m128 shift = _mm_mul_ps(d, _mm_set1_ps(t));
    current->centre.vector = _mm_add_ps(current->centre.vector, shift);
    current->radius = radius;
    return MERGE;
}
#else
#define place place_checked
#define fold fold_checked
#endif

static int __attribute__((noinline)) compute_record(BoundsBsphere *s, uint64_t record)
{
    const uint64_t window = BSPHERE_WINDOW;
    uint8_t *mem = s->mem;
    uint64_t bounds = s->bounds;
    uint64_t owner = s->owner, top = s->stack;
    if (owner > window - 40 || record > window - 32 || top < 144 || top > window)
        goto range;
    uint64_t frame = top - 144;
    uint64_t desc = read_u64(mem + bounds);
    if (desc > window - 91)
        goto range;

    uint64_t local = read_u64(mem + desc + 64);
    bool several = mem[desc + 90] != 0;
    unsigned n = 1;
    uint64_t indices = 0;
    if (several) {
        indices = read_u64(mem + desc + 32);
        unsigned count = read_index(mem + desc + 88);
        if (count != 0)
            n = count;
        if (indices > window - 2 * n)
            goto range;
    }
    if (local > window - 16 * n)
        goto range;

    uint64_t palette = read_u64(mem + owner + 32);
    unsigned first = read_index(mem + (several ? indices : desc + 84));
    if (palette > window - 64)
        goto range;
    uint64_t max_index = (window - 64 - palette) / 64;
    if (first > max_index)
        goto range;
    if (max_index < UINT16_MAX) {
        for (unsigned i = 1; i < n; ++i) {
            if (read_index(mem + indices + 2 * i) > max_index)
                goto range;
        }
    }

    if (record - (frame - 31) < 175 ||
        touches_output(owner + 32, 8, record, frame) ||
        touches_output(local, 16 * n, record, frame) ||
        (several && touches_output(indices, 2 * n, record, frame)))
        goto alias;
    if (touches_output(bounds, 64, record, frame) &&
        (touches_output(bounds, 8, record, frame) ||
         touches_output(bounds + 56, 8, record, frame)))
        goto alias;
    if (touches_output(desc + (several ? 32 : 64), several ? 59 : 27, record, frame) &&
        (touches_output(desc + 64, 8, record, frame) ||
         touches_output(desc + 90, 1, record, frame) ||
         (several ? touches_output(desc + 32, 8, record, frame) ||
                    touches_output(desc + 88, 2, record, frame)
                  : touches_output(desc + 84, 2, record, frame))))
        goto alias;

    uint64_t matrix = palette + 64 * first;
    if (touches_output(matrix, 64, record, frame))
        goto alias;
    uint64_t slots = max_index < UINT16_MAX ? max_index + 1 : UINT16_MAX + 1u;
    if (n > 1 && touches_output(palette, 64 * slots, record, frame)) {
        for (unsigned i = 1; i < n; ++i) {
            uint64_t address = palette + 64 * read_index(mem + indices + 2 * i);
            if (touches_output(address, 64, record, frame))
                goto alias;
        }
    }

    bool fz = s->fz != 0;
    Sphere current, incoming;
    unsigned merged = 0, replaced = 0;
    if (!place(mem + local, mem + matrix, fz, &current))
        goto outside_class;
    for (unsigned i = 1; i < n; ++i) {
        matrix = palette + 64 * read_index(mem + indices + 2 * i);
        if (!place(mem + local + 16 * i, mem + matrix, fz, &incoming))
            goto outside_class;
        int action = fold(&current, &incoming, fz);
        if (action == OUTSIDE_CLASS)
            goto outside_class;
        if (action == REPLACE) {
            current = incoming;
            ++replaced;
        }
        merged += action == MERGE;
    }

    memcpy(mem + record, current.centre.lane, 16);
    memcpy(mem + record + 16, &current.radius, 4);
    if (replaced != 0)
        memcpy(mem + record + 20, mem + top - 28, 12);
    s->left = BSPHERE_LEFT_SAVED;
    if (n > 1) {
        memcpy(s->last, incoming.centre.lane, 16);
        memcpy(s->last + 4, &incoming.radius, 4);
        s->left |= BSPHERE_LEFT_LAST;
    }
    s->why = BSPHERE_OK;
    s->spheres = n;
    s->merged = merged;
    s->replaced = replaced;
    return 1;

range:
    s->why = BSPHERE_RANGE;
    return 0;
alias:
    s->why = BSPHERE_ALIAS;
    return 0;
outside_class:
    s->why = BSPHERE_CLASS;
    return 0;
}

int bounds_bsphere_800a8400(BoundsBsphere *s)
{
    uint64_t bounds = s->bounds;
    if (bounds > BSPHERE_WINDOW - 64) {
        s->why = BSPHERE_RANGE;
        return 0;
    }
    uint64_t record = read_u64(s->mem + bounds + 56);
    if (record != 0)
        return compute_record(s, record);

    s->why = BSPHERE_OK;
    s->spheres = s->merged = s->replaced = 0;
    s->left = 0;
    return 1;
}
