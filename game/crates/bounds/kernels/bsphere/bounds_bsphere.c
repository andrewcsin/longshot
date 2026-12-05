#include "bounds_bsphere.h"

#include <math.h>
#include <string.h>

#if defined(__SSE2__)
#include <immintrin.h>
#endif

#define MIN_NORMAL_BITS UINT32_C(0x00800000)
#define INFINITY_BITS UINT32_C(0x7f800000)
#define SQUARE_CUTOFF UINT32_C(0x20000000)
#define DISTANCE_EPS 0x1.a36e2ep-14f

static inline uint32_t magnitude(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, sizeof(bits));
    return bits & UINT32_C(0x7fffffff);
}

static inline int tiny_nonzero(uint32_t bits, uint32_t cutoff)
{
    return bits - 1 < cutoff;
}

static inline int finite_float(float x)
{
    return magnitude(x) < INFINITY_BITS;
}

static inline int valid_sum(float result, int fz)
{
    uint32_t bits = magnitude(result);
    return bits < INFINITY_BITS && !(fz && tiny_nonzero(bits, MIN_NORMAL_BITS));
}

static inline int valid_product(float result, float a, float b)
{
    uint32_t bits = magnitude(result);
    if (bits > MIN_NORMAL_BITS)
        return bits < INFINITY_BITS;
    return bits == 0 && (magnitude(a) == 0 || magnitude(b) == 0);
}

static inline int valid_fused(float result, float a, float b, float w)
{
    uint32_t bits = magnitude(result);
    if (bits > MIN_NORMAL_BITS)
        return bits < INFINITY_BITS;
    return bits == 0 && (double)a * (double)b == -(double)w;
}

#if !defined(__SSE2__) || !defined(__FMA__)
static inline float fused_float(float a, float b, float w)
{
    double product = (double)a * (double)b;
    double sum = product + (double)w;
    uint64_t bits;
    memcpy(&bits, &sum, sizeof(bits));
    uint64_t exponent = (bits >> 52) & UINT64_C(0x7ff);

    /* Only a float midpoint can double-round. This range starts at
       half the least subnormal and ends with the overflow midpoint. */
    if (exponent >= 873 && exponent <= 1150) {
        unsigned low_bits = 29 + (exponent < 897 ? 897 - (unsigned)exponent : 0);
        uint64_t halfway = UINT64_C(1) << (low_bits - 1);
        uint64_t significand = (bits & UINT64_C(0x000fffffffffffff)) |
                               UINT64_C(0x0010000000000000);
        if ((significand & (2 * halfway - 1)) == halfway) {
            /* FastTwoSum with the larger term first gives the exact residual. */
            double residual = fabs(product) >= fabs((double)w)
                ? (product - sum) + (double)w
                : ((double)w - sum) + product;
            if (residual != 0.0) {
                if ((residual < 0.0) == (bits >> 63))
                    ++bits;
                else
                    --bits;
                memcpy(&sum, &bits, sizeof(sum));
            }
        }
    }
    return (float)sum;
}
#endif

#if defined(__SSE2__)

typedef __m128 Centre;

static inline __m128i abs_lanes(__m128 v)
{
    return _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
}

static inline __m128i zero_lanes(__m128i magnitude_bits)
{
    return _mm_cmpeq_epi32(magnitude_bits, _mm_setzero_si128());
}

static inline __m128i tiny_lanes(__m128i bits, int cutoff)
{
    /* Bias positive magnitudes into signed order, leaving zero at INT_MAX. */
    return _mm_cmpgt_epi32(_mm_set1_epi32(INT32_MIN + cutoff),
                          _mm_add_epi32(bits, _mm_set1_epi32(INT32_MAX)));
}

static inline __m128i nonfinite_lanes(__m128i bits)
{
    return _mm_cmpgt_epi32(bits, _mm_set1_epi32(INFINITY_BITS - 1));
}

static inline int any_lanes(__m128i mask)
{
    return _mm_movemask_ps(_mm_castsi128_ps(mask));
}

static inline __m128i bad_sum_lanes(__m128 value, int fz)
{
    __m128i bits = abs_lanes(value);
    __m128i bad = nonfinite_lanes(bits);
    if (fz)
        bad = _mm_or_si128(bad, tiny_lanes(bits, MIN_NORMAL_BITS));
    return bad;
}

static inline __m128i low_product_lanes(__m128i result, __m128i zero_operand)
{
    return _mm_cmpgt_epi32(_mm_set1_epi32(MIN_NORMAL_BITS + 1),
                           _mm_or_si128(result, _mm_and_si128(zero_operand,
                                                            _mm_set1_epi32(INT32_MAX))));
}

static inline __m128 lane1(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1));
}

static inline __m128 lane2(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
}

static inline __m128 lane3(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3));
}

static inline __m128 sum_square_pairs(__m128 v)
{
    __m128 squares = _mm_mul_ps(v, v);
    return _mm_add_ps(_mm_movehl_ps(squares, squares), squares);
}

static inline __m128 square_sum(__m128 v)
{
    __m128 pairs = sum_square_pairs(v);
    return _mm_add_ss(pairs, lane1(pairs));
}

static inline __m128 row_norms_squared(__m128 a, __m128 b, __m128 c)
{
    __m128 ab = _mm_movelh_ps(sum_square_pairs(a), sum_square_pairs(b));
    __m128 cc = sum_square_pairs(c);
    __m128 even = _mm_shuffle_ps(ab, cc, _MM_SHUFFLE(0, 0, 2, 0));
    __m128 odd = _mm_shuffle_ps(ab, cc, _MM_SHUFFLE(1, 1, 3, 1));
    return _mm_add_ps(even, odd);
}

static inline __m128 fused_lanes(__m128 a, __m128 b, __m128 w)
{
#if defined(__FMA__)
    return _mm_fmadd_ps(a, b, w);
#else
    float av[4], bv[4], wv[4], result[4];
    _mm_storeu_ps(av, a);
    _mm_storeu_ps(bv, b);
    _mm_storeu_ps(wv, w);
    for (int i = 0; i < 4; ++i)
        result[i] = fused_float(av[i], bv[i], wv[i]);
    return _mm_loadu_ps(result);
#endif
}

static int check_centre_products(__m128 a, __m128 b, __m128 c, __m128 local,
                                 __m128 p, __m128 q, __m128 u)
{
    float av[4], bv[4], cv[4], lv[4], pv[4], qv[4], uv[4];
    _mm_storeu_ps(av, a);
    _mm_storeu_ps(bv, b);
    _mm_storeu_ps(cv, c);
    _mm_storeu_ps(lv, local);
    _mm_storeu_ps(pv, p);
    _mm_storeu_ps(qv, q);
    _mm_storeu_ps(uv, u);
    for (int i = 0; i < 4; ++i) {
        if (!valid_product(pv[i], av[i], lv[0]) ||
            !valid_fused(qv[i], bv[i], lv[1], pv[i]) ||
            !valid_fused(uv[i], cv[i], lv[2], qv[i]))
            return 0;
    }
    return 1;
}

static inline int place_sphere(const uint8_t *sphere, const uint8_t *matrix,
                               int fz, Centre *centre, float *radius)
{
    __m128 local = _mm_loadu_ps((const float *)sphere);
    __m128 a = _mm_loadu_ps((const float *)matrix);
    __m128 b = _mm_loadu_ps((const float *)(matrix + 16));
    __m128 c = _mm_loadu_ps((const float *)(matrix + 32));
    __m128 position = _mm_loadu_ps((const float *)(matrix + 48));

    __m128 p = _mm_mul_ps(a, _mm_shuffle_ps(local, local, _MM_SHUFFLE(0, 0, 0, 0)));
    __m128 q = fused_lanes(b, lane1(local), p);
    __m128 u = fused_lanes(c, lane2(local), q);
    __m128 placed = _mm_add_ps(u, position);
    __m128 rows = row_norms_squared(a, b, c);
    __m128 lengths = _mm_sqrt_ps(rows);
    __m128 scale = _mm_max_ss(_mm_max_ss(lengths, lane1(lengths)), lane2(lengths));
    float rho = _mm_cvtss_f32(lane3(local));
    float r = _mm_cvtss_f32(_mm_mul_ss(scale, lane3(local)));

    /* Squares of these magnitudes are either zero or large. Their positive
       sums all stay in range if the final row sums are finite. */
    __m128i am = abs_lanes(a), bm = abs_lanes(b), cm = abs_lanes(c);
    __m128i bad_squares = _mm_or_si128(tiny_lanes(am, SQUARE_CUTOFF),
                                      tiny_lanes(bm, SQUARE_CUTOFF));
    bad_squares = _mm_or_si128(bad_squares, tiny_lanes(cm, SQUARE_CUTOFF));
    __m128i bad = _mm_or_si128(bad_squares, nonfinite_lanes(abs_lanes(rows)));
    bad = _mm_or_si128(bad, bad_sum_lanes(placed, fz));
    if (fz) {
        bad = _mm_or_si128(bad, tiny_lanes(abs_lanes(local), MIN_NORMAL_BITS - 1));
        bad = _mm_or_si128(bad, tiny_lanes(abs_lanes(position), MIN_NORMAL_BITS - 1));
    }
    if (any_lanes(bad) || !valid_product(r, rho, _mm_cvtss_f32(scale)))
        return 0;

    /* A finite placed centre implies finite operands and intermediates.
       Zero products with a zero factor need no exact cancellation check. */
    __m128i local_zero = zero_lanes(abs_lanes(local));
    __m128i xz = _mm_shuffle_epi32(local_zero, _MM_SHUFFLE(0, 0, 0, 0));
    __m128i yz = _mm_shuffle_epi32(local_zero, _MM_SHUFFLE(1, 1, 1, 1));
    __m128i zz = _mm_shuffle_epi32(local_zero, _MM_SHUFFLE(2, 2, 2, 2));
    __m128i pm = abs_lanes(p), qm = abs_lanes(q), um = abs_lanes(u);
    __m128i p_zero = _mm_or_si128(zero_lanes(am), xz);
    __m128i q_zero = _mm_and_si128(zero_lanes(pm), _mm_or_si128(zero_lanes(bm), yz));
    __m128i u_zero = _mm_and_si128(zero_lanes(qm), _mm_or_si128(zero_lanes(cm), zz));
    __m128i low = _mm_or_si128(low_product_lanes(pm, p_zero), low_product_lanes(qm, q_zero));
    low = _mm_or_si128(low, low_product_lanes(um, u_zero));
    if (any_lanes(low) && !check_centre_products(a, b, c, local, p, q, u))
        return 0;

    *centre = placed;
    *radius = r;
    return 1;
}

static inline Centre centre_delta(Centre a, Centre b)
{
    return _mm_sub_ps(a, b);
}

static inline int squared_distance(Centre delta, float *distance)
{
    if (any_lanes(tiny_lanes(abs_lanes(delta), SQUARE_CUTOFF)))
        return 0;
    *distance = _mm_cvtss_f32(square_sum(delta));
    return finite_float(*distance);
}

static inline float distance_root(float d)
{
    __m128 v = _mm_set_ss(d);
    return _mm_cvtss_f32(_mm_sqrt_ss(v));
}

static inline int move_centre(Centre *centre, Centre delta, float fraction, int fz)
{
    __m128 moved = _mm_mul_ps(delta, _mm_set1_ps(fraction));
    __m128 result = _mm_add_ps(*centre, moved);
    __m128i delta_zero = zero_lanes(abs_lanes(delta));
    __m128i fraction_zero = _mm_set1_epi32(-(magnitude(fraction) == 0));
    __m128i low = low_product_lanes(abs_lanes(moved), _mm_or_si128(delta_zero, fraction_zero));
    if (any_lanes(_mm_or_si128(low, bad_sum_lanes(result, fz))))
        return 0;
    *centre = result;
    return 1;
}

static inline void store_centre(uint8_t *record, Centre centre)
{
    _mm_storeu_ps((float *)record, centre);
}

#else

typedef struct {
    float lane[4];
} Centre;

static inline float square_sum(Centre a)
{
    float p0 = a.lane[0] * a.lane[0];
    float p1 = a.lane[1] * a.lane[1];
    float p2 = a.lane[2] * a.lane[2];
    float p3 = a.lane[3] * a.lane[3];
    return (p2 + p0) + (p3 + p1);
}

static inline int squared_distance(Centre delta, float *distance)
{
    for (int k = 0; k < 4; ++k) {
        if (tiny_nonzero(magnitude(delta.lane[k]), SQUARE_CUTOFF))
            return 0;
    }
    *distance = square_sum(delta);
    return finite_float(*distance);
}

static inline int place_sphere(const uint8_t *sphere, const uint8_t *matrix,
                               int fz, Centre *centre, float *radius)
{
    Centre local, rows[4];
    memcpy(&local, sphere, sizeof(local));
    memcpy(rows, matrix, sizeof(rows));

    float lengths[3];
    for (int j = 0; j < 3; ++j) {
        float squared;
        if (!squared_distance(rows[j], &squared))
            return 0;
        lengths[j] = sqrtf(squared);
    }
    float scale = lengths[0];
    if (scale < lengths[1])
        scale = lengths[1];
    if (scale < lengths[2])
        scale = lengths[2];

    if (fz) {
        for (int k = 0; k < 4; ++k) {
            if (tiny_nonzero(magnitude(local.lane[k]), MIN_NORMAL_BITS - 1) ||
                tiny_nonzero(magnitude(rows[3].lane[k]), MIN_NORMAL_BITS - 1))
                return 0;
        }
    }

    for (int k = 0; k < 4; ++k) {
        float p = rows[0].lane[k] * local.lane[0];
        if (!valid_product(p, rows[0].lane[k], local.lane[0]))
            return 0;
        float q = fused_float(rows[1].lane[k], local.lane[1], p);
        if (!valid_fused(q, rows[1].lane[k], local.lane[1], p))
            return 0;
        float u = fused_float(rows[2].lane[k], local.lane[2], q);
        if (!valid_fused(u, rows[2].lane[k], local.lane[2], q))
            return 0;
        centre->lane[k] = u + rows[3].lane[k];
        if (!valid_sum(centre->lane[k], fz))
            return 0;
    }

    *radius = local.lane[3] * scale;
    return valid_product(*radius, local.lane[3], scale);
}

static inline Centre centre_delta(Centre a, Centre b)
{
    Centre delta;
    for (int k = 0; k < 4; ++k)
        delta.lane[k] = a.lane[k] - b.lane[k];
    return delta;
}

static inline float distance_root(float d)
{
    return sqrtf(d);
}

static inline int move_centre(Centre *centre, Centre delta, float fraction, int fz)
{
    for (int k = 0; k < 4; ++k) {
        float moved = delta.lane[k] * fraction;
        if (!valid_product(moved, delta.lane[k], fraction))
            return 0;
        centre->lane[k] += moved;
        if (!valid_sum(centre->lane[k], fz))
            return 0;
    }
    return 1;
}

static inline void store_centre(uint8_t *record, Centre centre)
{
    memcpy(record, &centre, sizeof(centre));
}

#endif

static inline uint64_t read_u64(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    return value;
}

static inline uint16_t read_u16(const uint8_t *p)
{
    uint16_t value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap16(value);
#endif
    return value;
}

static inline int valid_range(uint64_t base, uint64_t offset, uint64_t size)
{
    return base <= BSPHERE_WINDOW - offset - size;
}

static inline int overlaps(uint64_t end_minus_one, uint64_t size,
                           uint64_t start, uint64_t length)
{
    return end_minus_one - start < size + length - 1;
}

static inline int touches_output(uint64_t record, uint64_t stack,
                                 uint64_t start, uint64_t length)
{
    return overlaps(record + 31, 32, start, length) |
           overlaps(stack - 1, 144, start, length);
}

static inline int done(BoundsBsphere *s, unsigned n, int merged, int replaced)
{
    s->why = BSPHERE_OK;
    s->spheres = (int)n;
    s->merged = merged;
    s->replaced = replaced;
    return 1;
}

int bounds_bsphere_800a8400(BoundsBsphere *s)
{
    uint8_t *mem = s->mem;
    uint64_t bounds = s->bounds;
    if (!valid_range(bounds, 56, 8))
        goto range_error;
    uint64_t record = read_u64(mem + bounds + 56);
    if (!record)
        return done(s, 0, 0, 0);

    uint64_t owner = s->owner;
    uint64_t stack = s->stack;
    if (!valid_range(owner, 32, 8) || !valid_range(record, 0, 32) ||
        stack < 144 || stack > BSPHERE_WINDOW)
        goto range_error;

    uint64_t descriptor = read_u64(mem + bounds);
    uint64_t palette = read_u64(mem + owner + 32);
    if (!valid_range(descriptor, 90, 1))
        goto range_error;
    uint64_t spheres = read_u64(mem + descriptor + 64);
    unsigned several = mem[descriptor + 90];
    uint64_t indices = 0;
    unsigned n = 1;
    uint16_t first_index;

    int alias = touches_output(record, stack, bounds + 56, 8) |
                touches_output(record, stack, bounds, 8) |
                touches_output(record, stack, owner + 32, 8) |
                touches_output(record, stack, descriptor + 64, 8) |
                touches_output(record, stack, descriptor + 90, 1) |
                overlaps(stack - 1, 144, record, 32);
    if (several) {
        indices = read_u64(mem + descriptor + 32);
        unsigned count = read_u16(mem + descriptor + 88);
        n = count >= 2 ? count : 1;
        if (!valid_range(indices, 0, 2 * n))
            goto range_error;
        first_index = read_u16(mem + indices);
        alias |= touches_output(record, stack, descriptor + 32, 8) |
                 touches_output(record, stack, descriptor + 88, 2) |
                 touches_output(record, stack, indices, 2 * n);
    } else {
        first_index = read_u16(mem + descriptor + 84);
        alias |= touches_output(record, stack, descriptor + 84, 2);
    }

    if (!valid_range(spheres, 0, 16 * n))
        goto range_error;
    alias |= touches_output(record, stack, spheres, 16 * n);

    uint64_t first_offset = (uint64_t)first_index << 6;
    if (!valid_range(palette, first_offset, 64))
        goto range_error;
    alias |= touches_output(record, stack, palette + first_offset, 64);

    const uint64_t palette_size = UINT64_C(65536) * 64;
    if (n > 1 && (!valid_range(palette, 0, palette_size) ||
                  touches_output(record, stack, palette, palette_size))) {
        for (unsigned i = 1; i < n; ++i) {
            uint64_t offset = (uint64_t)read_u16(mem + indices + 2 * i) << 6;
            if (!valid_range(palette, offset, 64))
                goto range_error;
            alias |= touches_output(record, stack, palette + offset, 64);
        }
    }
    if (alias) {
        s->why = BSPHERE_ALIAS;
        return 0;
    }

    Centre centre;
    float radius;
    int fz = s->fz;
    if (!place_sphere(mem + spheres, mem + palette + first_offset, fz, &centre, &radius))
        goto class_error;

    int merged = 0;
    int replaced = 0;
    for (unsigned i = 1; i < n; ++i) {
        uint64_t offset = (uint64_t)read_u16(mem + indices + 2 * i) << 6;
        Centre next;
        float r;
        if (!place_sphere(mem + spheres + 16 * i, mem + palette + offset, fz, &next, &r))
            goto class_error;

        Centre delta = centre_delta(next, centre);
        float dist2;
        if (!squared_distance(delta, &dist2))
            goto class_error;

        float gap = r - radius;
        float e = gap * gap;
        if (tiny_nonzero(magnitude(gap), SQUARE_CUTOFF) || !finite_float(e))
            goto class_error;
        float limit = e < DISTANCE_EPS ? DISTANCE_EPS : e;
        if (dist2 < limit) {
            if (radius <= r) {
                centre = next;
                radius = r;
                ++replaced;
            }
            continue;
        }

        /* The squared distance is finite and at least EPS, so
           its root, reciprocal and reconstructed distance are all large. */
        float d = distance_root(dist2);
        float inv = 1.0f / d;
        float dd = dist2 * inv;
        float sum = r + radius;
        float diameter = dd + sum;
        float new_radius = diameter * 0.5f;
        float step = new_radius - radius;
        float fraction = step / dd;

        if (!valid_product(new_radius, diameter, 0.5f) ||
            !valid_product(fraction, step, 1.0f) ||
            (fz && (!valid_sum(sum, fz) || !valid_sum(step, fz))) ||
            !move_centre(&centre, delta, fraction, fz))
            goto class_error;

        radius = new_radius;
        ++merged;
    }

    store_centre(mem + record, centre);
    memcpy(mem + record + 16, &radius, sizeof(radius));
    if (replaced)
        memcpy(mem + record + 20, mem + stack - 28, 12);
    return done(s, n, merged, replaced);

range_error:
    s->why = BSPHERE_RANGE;
    return 0;

class_error:
    s->why = BSPHERE_CLASS;
    return 0;
}
