#include "physics_vbox.h"

#include <immintrin.h>
#include <stddef.h>
#include <string.h>

#define SINGLE_SIGN UINT32_C(0x80000000)
#define SINGLE_ABS UINT32_C(0x7fffffff)
#define SINGLE_NORMAL UINT32_C(0x00800000)
#define SINGLE_INF UINT32_C(0x7f800000)
#define SINGLE_QUIET UINT32_C(0x00400000)
#define DOUBLE_ABS UINT64_C(0x7fffffffffffffff)
#define DOUBLE_INF UINT64_C(0x7ff0000000000000)
#define DOUBLE_QUIET UINT64_C(0x0008000000000000)
#define DOUBLE_SINGLE_NORMAL UINT64_C(0x3810000000000000)
#define BIAS_STEP UINT64_C(0x10000000)
#define GUEST_LIMIT (UINT64_C(1) << 39)
#define FACTOR_MIN 0x26800000  /* 2^-50 */
#define FACTOR_MAX 0x58800000  /* 2^50 */
#define BOX_TERM_MIN 0x0d800000  /* 2^-100 */

static void *guest_span(const PhysicsVBoxCall *call, uint64_t address,
                        uint64_t length)
{
    if (address >= GUEST_LIMIT || length > GUEST_LIMIT - address)
        return NULL;
    return call->range(address, length);
}

static inline uint32_t single_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static inline float single_value(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static inline uint64_t double_bits(double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static inline double double_value(uint64_t bits)
{
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static inline uint32_t flush_single(uint32_t bits)
{
    return (bits & SINGLE_ABS) < SINGLE_NORMAL ? bits & SINGLE_SIGN : bits;
}

/* Callers have already established that one or both words are NaNs. */
static inline uint32_t single_nan(uint32_t left, uint32_t right)
{
    if ((left & SINGLE_ABS) > SINGLE_INF && !(left & SINGLE_QUIET))
        return left | SINGLE_QUIET;
    if ((right & SINGLE_ABS) > SINGLE_INF && !(right & SINGLE_QUIET))
        return right | SINGLE_QUIET;
    return (left & SINGLE_ABS) > SINGLE_INF ? left : right;
}

/* An operation makes a NaN of its own (*made_nan) when both operands are NaNs
   or neither is and the operation is invalid. Since main's #2235 the lift
   gives such a NaN x86's bits, not the Arm's: the call declines. A lone NaN
   operand comes through quieted, the same on both. */
static inline uint32_t single_product(uint32_t left, uint32_t right, int flush,
                                      int *product_boundary, int *made_nan)
{
    uint32_t left_abs = left & SINGLE_ABS;
    uint32_t right_abs = right & SINGLE_ABS;
    if (left_abs > SINGLE_INF || right_abs > SINGLE_INF) {
        *made_nan |= left_abs > SINGLE_INF && right_abs > SINGLE_INF;
        return single_nan(left, right);
    }
    if ((left_abs == SINGLE_INF && right_abs == 0) ||
        (right_abs == SINGLE_INF && left_abs == 0)) {
        *made_nan = 1;
        return SINGLE_INF | SINGLE_QUIET;
    }

    float left_value = single_value(left);
    float right_value = single_value(right);
    uint32_t rounded = single_bits(left_value * right_value);
    if (flush) {
        /* Only a tiny product that rounded to the smallest normal needs
           an exact check. Keep its flushed value for narrowing precedence. */
        if ((rounded & SINGLE_ABS) == SINGLE_NORMAL &&
            (double_bits((double)left_value * (double)right_value) &
             DOUBLE_ABS) < DOUBLE_SINGLE_NORMAL) {
            *product_boundary = 1;
            return rounded & SINGLE_SIGN;
        }
        return flush_single(rounded);
    }
    return rounded;
}

static inline uint32_t single_sum(uint32_t left, uint32_t right, int flush,
                                  int *made_nan)
{
    uint32_t left_abs = left & SINGLE_ABS;
    uint32_t right_abs = right & SINGLE_ABS;
    if (left_abs > SINGLE_INF || right_abs > SINGLE_INF) {
        *made_nan |= left_abs > SINGLE_INF && right_abs > SINGLE_INF;
        return single_nan(left, right);
    }
    if (left_abs == SINGLE_INF && right_abs == SINGLE_INF && left != right) {
        *made_nan = 1;
        return SINGLE_INF | SINGLE_QUIET;
    }
    uint32_t rounded = single_bits(single_value(left) + single_value(right));
    return flush ? flush_single(rounded) : rounded;
}

/* Both projection and previous bounds are already flushed when required. */
static inline uint32_t single_extreme(uint32_t previous, uint32_t projection,
                                      int upper)
{
    uint32_t previous_abs = previous & SINGLE_ABS;
    uint32_t projection_abs = projection & SINGLE_ABS;
    if (previous_abs > SINGLE_INF || projection_abs > SINGLE_INF)
        return single_nan(previous, projection);
    if ((previous_abs | projection_abs) == 0)
        return upper ? previous & projection : previous | projection;
    float a = single_value(previous);
    float b = single_value(projection);
    return (upper ? a < b : a > b) ? projection : previous;
}

static inline uint64_t widen(uint32_t bits)
{
    if ((bits & SINGLE_ABS) > SINGLE_INF) {
        uint64_t sign = (uint64_t)(bits & SINGLE_SIGN) << 32;
        uint64_t payload = (uint64_t)(bits & (SINGLE_NORMAL - 1)) << 29;
        return sign | DOUBLE_INF | DOUBLE_QUIET | payload;
    }
    return double_bits((double)single_value(bits));
}

static inline uint64_t double_sum(uint64_t left, uint64_t right, int *made_nan)
{
    /* Widening quiets every NaN. Finite operands here lie on the single
       subnormal grid, so neither the inputs nor the sums need flushing. */
    uint64_t left_abs = left & DOUBLE_ABS;
    uint64_t right_abs = right & DOUBLE_ABS;
    if (left_abs > DOUBLE_INF) {
        *made_nan |= right_abs > DOUBLE_INF;
        return left;
    }
    if (right_abs > DOUBLE_INF)
        return right;
    if (left_abs == DOUBLE_INF && right_abs == DOUBLE_INF && left != right) {
        *made_nan = 1;
        return DOUBLE_INF | DOUBLE_QUIET;
    }
    return double_bits(double_value(left) + double_value(right));
}

static inline uint32_t narrow(uint64_t corner, int upper, int flush)
{
    uint64_t magnitude = corner & DOUBLE_ABS;
    int increase = magnitude <= DOUBLE_INF &&
                   (magnitude == 0 || (int)(corner >> 63) != upper);
    uint64_t adjusted = increase ? corner + BIAS_STEP : corner - BIAS_STEP;
    if ((adjusted & DOUBLE_ABS) > DOUBLE_INF) {
        uint32_t sign = (uint32_t)(adjusted >> 32) & SINGLE_SIGN;
        uint32_t payload = (uint32_t)(adjusted >> 29) & (SINGLE_NORMAL - 1);
        return sign | SINGLE_INF | SINGLE_QUIET | payload;
    }
    uint32_t rounded = single_bits((float)double_value(adjusted));
    return flush ? flush_single(rounded) : rounded;
}

static int exact_box(uint32_t output[8], const uint32_t initial[4],
                     const unsigned char *vertices, int32_t count,
                     const unsigned char *translation, const void *transform,
                     int flush)
{
    uint32_t lower[4], upper[4], coefficients[3][4], offset[7];
    memcpy(offset, translation, sizeof(offset));
    memcpy(lower, initial, sizeof(lower));
    for (int lane = 0; lane < 4; ++lane) {
        if (flush)
            lower[lane] = flush_single(lower[lane]);
        upper[lane] = lower[lane] ^ SINGLE_SIGN;
    }

    int product_boundary = 0, made_nan = 0;
    if (count > 0) {
        memcpy(coefficients, transform, sizeof(coefficients));
        if (flush) {
            for (int axis = 0; axis < 3; ++axis)
                for (int lane = 0; lane < 4; ++lane)
                    coefficients[axis][lane] = flush_single(coefficients[axis][lane]);
        }
        for (int32_t vertex = 0; vertex < count; ++vertex, vertices += 12) {
            uint32_t point[3];
            memcpy(point, vertices, sizeof(point));
            if (flush) {
                for (int axis = 0; axis < 3; ++axis)
                    point[axis] = flush_single(point[axis]);
            }
            for (int lane = 0; lane < 4; ++lane) {
                uint32_t x = single_product(coefficients[0][lane], point[0],
                                            flush, &product_boundary, &made_nan);
                uint32_t y = single_product(coefficients[1][lane], point[1],
                                            flush, &product_boundary, &made_nan);
                uint32_t z = single_product(coefficients[2][lane], point[2],
                                            flush, &product_boundary, &made_nan);
                uint32_t projection = single_sum(
                    z, single_sum(x, y, flush, &made_nan), flush, &made_nan);
                lower[lane] = single_extreme(lower[lane], projection, 0);
                upper[lane] = single_extreme(upper[lane], projection, 1);
            }
        }
    }

    if (flush) {
        for (int word = 0; word < 7; ++word)
            offset[word] = flush_single(offset[word]);
    }
    uint64_t low[3] = {widen(offset[4]), widen(offset[5]), widen(offset[6])};
    for (int lane = 0; lane < 4; ++lane) {
        uint64_t position = double_sum(widen(offset[lane]), low[lane < 2 ? lane : 2],
                                       &made_nan);
        uint64_t bottom = double_sum(position, widen(lower[lane]), &made_nan);
        uint64_t top = double_sum(position, widen(upper[lane]), &made_nan);
        if (flush && (bottom == DOUBLE_SINGLE_NORMAL ||
                      top == (DOUBLE_SINGLE_NORMAL | (UINT64_C(1) << 63))))
            return PHYSICS_VBOX_LIFT_NARROW;
        output[lane] = narrow(bottom, 0, flush);
        output[lane + 4] = narrow(top, 1, flush);
    }
    if (product_boundary)
        return PHYSICS_VBOX_FLOAT;
    /* Every product and sum flows into the box, so a NaN one of them made
       is a NaN the box would hold (or one the extrema set aside for another
       NaN): either way the call runs translated. */
    return made_nan ? PHYSICS_VBOX_NAN : PHYSICS_VBOX_DONE;
}

static inline __m128 load_four(const void *bytes)
{
    __m128 value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static inline __m128 load_three(const void *bytes)
{
    int64_t xy;
    int32_t z;
    memcpy(&xy, bytes, sizeof(xy));
    memcpy(&z, (const unsigned char *)bytes + 8, sizeof(z));
    return _mm_castsi128_ps(_mm_unpacklo_epi64(_mm_cvtsi64_si128(xy),
                                              _mm_cvtsi32_si128(z)));
}

static inline int outside_vector_domain(__m128 values, int minimum, int maximum)
{
    __m128i magnitude = _mm_and_si128(_mm_castps_si128(values),
                                     _mm_set1_epi32(SINGLE_ABS));
    __m128i above = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(maximum));
    __m128i below = _mm_cmpgt_epi32(_mm_set1_epi32(minimum), magnitude);
    __m128i zero = _mm_cmpeq_epi32(magnitude, _mm_setzero_si128());
    return _mm_movemask_epi8(_mm_or_si128(above, _mm_andnot_si128(zero, below)));
}

static inline __m128d bias_pair(__m128d corner, __m128d increase)
{
    __m128i delta = _mm_sub_epi64(_mm_and_si128(_mm_castpd_si128(increase),
                                               _mm_set1_epi64x(2 * BIAS_STEP)),
                                  _mm_set1_epi64x(BIAS_STEP));
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(corner), delta));
}

static inline void store_pairs(uint32_t output[8], __m128d position,
                               __m128 lower, __m128 upper, int lane)
{
    __m128d bottom = _mm_add_pd(position, _mm_cvtps_pd(lower));
    __m128d top = _mm_add_pd(position, _mm_cvtps_pd(upper));
    __m128 lo = _mm_cvtpd_ps(bias_pair(bottom, _mm_cmple_pd(bottom, _mm_setzero_pd())));
    __m128 hi = _mm_cvtpd_ps(bias_pair(top, _mm_cmpge_pd(top, _mm_setzero_pd())));
    memcpy(output + lane, &lo, 8);
    memcpy(output + lane + 4, &hi, 8);
}

static int vector_box(uint32_t output[8], const uint32_t initial[4],
                      const unsigned char *vertices, int32_t count,
                      const unsigned char *translation,
                      const unsigned char *transform)
{
    __m128 lower = load_four(initial);
    __m128 high = load_four(translation);
    __m128 low = load_three(translation + 16);
    /* Bounds and offsets only enter sums. Any finite value of magnitude
       at least 2^-100 is already on the same grid as the projections.
       Every value here is finite, so no operation makes a NaN. */
    if (outside_vector_domain(lower, BOX_TERM_MIN, SINGLE_INF - 1) ||
        outside_vector_domain(high, BOX_TERM_MIN, SINGLE_INF - 1) ||
        outside_vector_domain(low, BOX_TERM_MIN, SINGLE_INF - 1))
        return 0;
    __m128 upper = _mm_xor_ps(lower, _mm_set1_ps(-0.0f));

    if (count > 0) {
        __m128 a = load_four(transform);
        __m128 b = load_four(transform + 16);
        __m128 c = load_four(transform + 32);
        /* Nonzero factors from 2^-50 through 2^50 produce rounded
           products on the 2^-123 grid. Projection sums stay on it. */
        if (outside_vector_domain(a, FACTOR_MIN, FACTOR_MAX) ||
            outside_vector_domain(b, FACTOR_MIN, FACTOR_MAX) ||
            outside_vector_domain(c, FACTOR_MIN, FACTOR_MAX))
            return 0;

        for (int32_t vertex = 0; vertex < count; ++vertex, vertices += 12) {
            __m128 point = load_three(vertices);
            if (outside_vector_domain(point, FACTOR_MIN, FACTOR_MAX))
                return 0;
            __m128 x = _mm_shuffle_ps(point, point, _MM_SHUFFLE(0, 0, 0, 0));
            __m128 y = _mm_shuffle_ps(point, point, _MM_SHUFFLE(1, 1, 1, 1));
            __m128 z = _mm_shuffle_ps(point, point, _MM_SHUFFLE(2, 2, 2, 2));
            __m128 xy = _mm_add_ps(_mm_mul_ps(a, x), _mm_mul_ps(b, y));
            __m128 projection = _mm_add_ps(_mm_mul_ps(c, z), xy);
            /* Reversing the operands selects the other zero on a tie. */
            lower = _mm_or_ps(_mm_min_ps(lower, projection),
                              _mm_min_ps(projection, lower));
            upper = _mm_and_ps(_mm_max_ps(upper, projection),
                               _mm_max_ps(projection, upper));
        }
    }

    __m128d position01 = _mm_add_pd(_mm_cvtps_pd(high), _mm_cvtps_pd(low));
    __m128 low23 = _mm_shuffle_ps(low, low, _MM_SHUFFLE(2, 2, 2, 2));
    __m128d position23 = _mm_add_pd(_mm_cvtps_pd(_mm_movehl_ps(high, high)),
                                   _mm_cvtps_pd(low23));
    store_pairs(output, position01, lower, upper, 0);
    store_pairs(output, position23, _mm_movehl_ps(lower, lower),
                _mm_movehl_ps(upper, upper), 2);
    return 1;
}

int physics_vbox(const PhysicsVBoxCall *call, uint32_t *raised)
{
    *raised = 0;
    const void *descriptor = guest_span(call, call->descriptor, 8);
    if (!descriptor)
        return PHYSICS_VBOX_RANGE;

    int32_t fields[2];
    memcpy(fields, descriptor, sizeof(fields));
    int32_t count = fields[1];
    if (count < 0)
        return PHYSICS_VBOX_COUNT;

    const unsigned char *vertices = NULL;
    const unsigned char *transform = NULL;
    const unsigned char *translation;
    if (count > 0) {
        if (fields[0] == 0)
            return PHYSICS_VBOX_RANGE;
        uint64_t start = call->descriptor + (uint64_t)(int64_t)fields[0];
        vertices = guest_span(call, start, (uint64_t)count * 12);
        if (!vertices)
            return PHYSICS_VBOX_RANGE;
        transform = guest_span(call, call->transform, 76);
        if (!transform)
            return PHYSICS_VBOX_RANGE;
        translation = transform + 48;
    } else {
        if (call->transform >= GUEST_LIMIT)
            return PHYSICS_VBOX_RANGE;
        translation = guest_span(call, call->transform + 48, 28);
        if (!translation)
            return PHYSICS_VBOX_RANGE;
    }
    void *destination = guest_span(call, call->box, 32);
    if (!destination)
        return PHYSICS_VBOX_RANGE;

    unsigned int host_control = _mm_getcsr();
    unsigned int working_control = (host_control | _MM_MASK_MASK) &
                                   ~(_MM_FLUSH_ZERO_MASK | _MM_DENORMALS_ZERO_MASK);
    if (working_control != host_control)
        _mm_setcsr(working_control);

    uint32_t output[8];
    int answer = PHYSICS_VBOX_DONE;
    if (!vector_box(output, call->initial, vertices, count, translation, transform))
        answer = exact_box(output, call->initial, vertices, count, translation,
                           transform, (int)call->flush_to_zero);

    if (working_control != host_control)
        _mm_setcsr(host_control);
    if (answer == PHYSICS_VBOX_DONE)
        memcpy(destination, output, sizeof(output));
    return answer;
}
