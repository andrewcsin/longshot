#include "visibility_kernels.h"

#if defined(__SSE2__) && !defined(VIS_NO_SSE2)
#include <immintrin.h>
#endif

enum {
    FP_INVALID = 1u << 0,
    FP_OVERFLOW = 1u << 2,
    FP_UNDERFLOW = 1u << 3,
    FP_INPUT_DENORMAL = 1u << 7
};

#define SIGN_BIT UINT32_C(0x80000000)
#define ABS_BITS UINT32_C(0x7fffffff)
#define INFINITY_BITS UINT32_C(0x7f800000)
#define QUIET_BIT UINT32_C(0x00400000)
#define HIDDEN_BIT UINT32_C(0x00800000)
#define FRACTION_BITS UINT32_C(0x007fffff)

static uint32_t read_word(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int decline(VisBoxResult *res, int why)
{
    res->why = why;
    return 0;
}

static int finish(VisBoxResult *res, uint32_t visible, uint32_t fpsr)
{
    *res = (VisBoxResult){visible, fpsr, VIS_BOX_DONE};
    return 1;
}

typedef struct {
    uint32_t flags;
    int fz;
    int boundary;
} FloatState;

static uint32_t flush_operand(FloatState *state, uint32_t word)
{
    uint32_t magnitude = word & ABS_BITS;
    if (state->fz && magnitude != 0 && magnitude < HIDDEN_BIT) {
        state->flags |= FP_INPUT_DENORMAL;
        return word & SIGN_BIT;
    }
    return word;
}

static int is_nan(uint32_t word)
{
    return (word & ABS_BITS) > INFINITY_BITS;
}

static uint32_t quiet_nan(FloatState *state, uint32_t a, uint32_t b)
{
    if ((is_nan(a) && !(a & QUIET_BIT)) || (is_nan(b) && !(b & QUIET_BIT)))
        state->flags |= FP_INVALID;
    return INFINITY_BITS | QUIET_BIT;
}

static uint32_t invalid(FloatState *state)
{
    state->flags |= FP_INVALID;
    return INFINITY_BITS | QUIET_BIT;
}

static int ordered_greater(FloatState *state, uint32_t a, uint32_t b)
{
    a = flush_operand(state, a);
    b = flush_operand(state, b);
    if (is_nan(a) || is_nan(b)) {
        state->flags |= FP_INVALID;
        return 0;
    }
    if (((a | b) & ABS_BITS) == 0)
        return 0;
    if ((a ^ b) & SIGN_BIT)
        return !(a & SIGN_BIT);
    return (a & SIGN_BIT) ? a < b : a > b;
}

static int nonnegative(FloatState *state, uint32_t word)
{
    word = flush_operand(state, word);
    if (is_nan(word)) {
        state->flags |= FP_INVALID;
        return 0;
    }
    return !(word & SIGN_BIT) || word == SIGN_BIT;
}

static int top_bit(uint64_t value)
{
    int bit = 0;
    if (value >> 32) {
        value >>= 32;
        bit += 32;
    }
    if (value >> 16) {
        value >>= 16;
        bit += 16;
    }
    if (value >> 8) {
        value >>= 8;
        bit += 8;
    }
    if (value >> 4) {
        value >>= 4;
        bit += 4;
    }
    if (value >> 2) {
        value >>= 2;
        bit += 2;
    }
    return bit + (int)(value >> 1);
}

/* The exact magnitude is the integer significand times 2 to the power scale. */
static uint32_t round_float(FloatState *state, uint32_t sign,
                            uint64_t significand, int scale)
{
    int exponent = top_bit(significand) + scale;
    int tiny = exponent < -126;
    int shift = (tiny ? -149 : exponent - 23) - scale;
    uint64_t rounded;
    int inexact = 0;

    if (shift <= 0) {
        rounded = significand << -shift;
    } else if (shift >= 64) {
        rounded = 0;
        inexact = 1;
    } else {
        uint64_t half = UINT64_C(1) << (shift - 1);
        uint64_t remainder = significand & ((half << 1) - 1);
        rounded = significand >> shift;
        inexact = remainder != 0;
        rounded += remainder > half || (remainder == half && (rounded & 1));
    }

    if (tiny) {
        if (state->fz) {
            state->flags |= FP_UNDERFLOW;
            /* Only products can round up from tiny to the minimum normal. */
            state->boundary |= rounded == HIDDEN_BIT;
            return sign;
        }
        if (inexact)
            state->flags |= FP_UNDERFLOW;
        return sign | (uint32_t)rounded;
    }

    if (rounded == ((uint64_t)HIDDEN_BIT << 1)) {
        rounded >>= 1;
        ++exponent;
    }
    if (exponent > 127) {
        state->flags |= FP_OVERFLOW;
        return sign | INFINITY_BITS;
    }
    return sign | ((uint32_t)(exponent + 127) << 23) |
           ((uint32_t)rounded & FRACTION_BITS);
}

static uint32_t float_multiply(FloatState *state, uint32_t a, uint32_t b)
{
    a = flush_operand(state, a);
    b = flush_operand(state, b);
    uint32_t sign = (a ^ b) & SIGN_BIT;
    a &= ABS_BITS;
    b &= ABS_BITS;

    if (is_nan(a) || is_nan(b))
        return quiet_nan(state, a, b);
    if (a == INFINITY_BITS || b == INFINITY_BITS)
        return a && b ? sign | INFINITY_BITS : invalid(state);
    if (!a || !b)
        return sign;

    int ea = (int)(a >> 23);
    int eb = (int)(b >> 23);
    uint32_t ma = (a & FRACTION_BITS) | (ea ? HIDDEN_BIT : 0);
    uint32_t mb = (b & FRACTION_BITS) | (eb ? HIDDEN_BIT : 0);
    int scale = (ea ? ea : 1) + (eb ? eb : 1) - 300;
    return round_float(state, sign, (uint64_t)ma * mb, scale);
}

static uint32_t float_add(FloatState *state, uint32_t a, uint32_t b)
{
    a = flush_operand(state, a);
    b = flush_operand(state, b);
    uint32_t ma = a & ABS_BITS;
    uint32_t mb = b & ABS_BITS;

    if (is_nan(a) || is_nan(b))
        return quiet_nan(state, a, b);
    if (ma == INFINITY_BITS || mb == INFINITY_BITS) {
        if (ma == mb && a != b)
            return invalid(state);
        return ma == INFINITY_BITS ? a : b;
    }
    if (!ma || !mb)
        return ma ? a : mb ? b : a & b;

    /* Order by magnitude so subtracting opposite signs stays unsigned. */
    if (ma < mb) {
        uint32_t swap = a;
        a = b;
        b = swap;
        swap = ma;
        ma = mb;
        mb = swap;
    }
    int ea = (int)(ma >> 23);
    int eb = (int)(mb >> 23);
    int low_exp = eb ? eb : 1;
    int difference = (ea ? ea : 1) - low_exp;
    /* A smaller addend cannot reach half the spacing even below a power of two. */
    if (difference > 25)
        return a;

    uint32_t large_mantissa = (ma & FRACTION_BITS) | (ea ? HIDDEN_BIT : 0);
    uint32_t small = (mb & FRACTION_BITS) | (eb ? HIDDEN_BIT : 0);
    uint64_t large = (uint64_t)large_mantissa << difference;
    uint64_t sum = ((a ^ b) & SIGN_BIT) ? large - small : large + small;
    return sum ? round_float(state, a & SIGN_BIT, sum, low_exp - 150) : 0;
}

int vis_box_80029240_scalar(const uint8_t *volume, uint64_t volume_n,
                            const uint8_t *box, int fz, VisBoxResult *res)
{
    /* The mandatory box word ends after every other fixed field. */
    if (volume_n < UINT64_C(0xe8))
        return decline(res, VIS_BOX_RANGE);

    FloatState state = {0, fz, 0};
    if (read_word(volume + UINT64_C(0xe4))) {
        int outside = 0;
        for (uint64_t lane = 0; lane < 16; lane += 4)
            outside |= ordered_greater(&state, read_word(volume + lane),
                                       read_word(box + 16 + lane));
        if (outside)
            return finish(res, 0, state.flags);
        for (uint64_t lane = 0; lane < 16; lane += 4)
            outside |= ordered_greater(&state, read_word(box + lane),
                                       read_word(volume + 16 + lane));
        if (outside)
            return finish(res, 0, state.flags);
    }

    uint32_t count = read_word(volume + UINT64_C(0xe0));
    if (count == 0 || count >= SIGN_BIT)
        return finish(res, 1, state.flags);

    for (uint64_t i = 0; i < count; ++i) {
        uint64_t offset = UINT64_C(0x20) + UINT64_C(32) * i;
        if (offset + UINT64_C(20) > volume_n)
            return decline(res, VIS_BOX_RANGE);
        const uint8_t *plane = volume + offset;
        uint32_t product[4];
        for (uint64_t lane = 0; lane < 4; ++lane) {
            uint64_t lane_offset = 4 * lane;
            uint32_t normal = read_word(plane + lane_offset);
            uint64_t corner = nonnegative(&state, normal) ? 0 : 16;
            uint32_t coordinate = read_word(box + corner + lane_offset);
            product[lane] = float_multiply(&state, normal, coordinate);
        }
        if (state.boundary)
            return decline(res, VIS_BOX_BOUNDARY);
        uint32_t even = float_add(&state, product[2], product[0]);
        uint32_t odd = float_add(&state, product[3], product[1]);
        uint32_t sum = float_add(&state, even, odd);
        uint32_t value = float_add(&state, sum, read_word(plane + 16));
        if (value != 0 && value <= INFINITY_BITS)
            return finish(res, 0, state.flags);
    }
    return finish(res, 1, state.flags);
}

#if defined(__SSE2__) && !defined(VIS_NO_SSE2)

static inline __m128 load_vector(const uint8_t *p)
{
    return _mm_castsi128_ps(_mm_loadu_si128((const __m128i_u *)p));
}

static inline int plane_outside(const uint8_t *plane, __m128 minimum,
                                __m128 maximum, int *minimum_normal)
{
    __m128 normal = load_vector(plane);
    __m128 use_min = _mm_cmpge_ps(normal, _mm_setzero_ps());
#if defined(__SSE4_1__)
    __m128 corner = _mm_blendv_ps(maximum, minimum, use_min);
#else
    __m128 corner = _mm_or_ps(_mm_and_ps(use_min, minimum), _mm_andnot_ps(use_min, maximum));
#endif
    __m128 product = _mm_mul_ps(normal, corner);
    __m128i twice_bits = _mm_slli_epi32(_mm_castps_si128(product), 1);
    *minimum_normal |= _mm_movemask_ps(_mm_castsi128_ps(
        _mm_cmpeq_epi32(twice_bits, _mm_set1_epi32(2 * HIDDEN_BIT))));

    /* The first two lanes are q2 + q0 and q3 + q1 in that order. */
    __m128 pair = _mm_add_ps(_mm_shuffle_ps(product, product, _MM_SHUFFLE(1, 0, 3, 2)), product);
    __m128 total = _mm_add_ss(pair, _mm_shuffle_ps(pair, pair, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 distance = _mm_castsi128_ps(_mm_cvtsi32_si128((int)read_word(plane + 16)));
    __m128 value = _mm_add_ss(total, distance);
    return _mm_movemask_ps(_mm_cmplt_ss(_mm_setzero_ps(), value));
}

#if defined(__AVX2__)
static inline int pair_outside(const uint8_t *plane, __m256 minimum,
                               __m256 maximum, int *minimum_normal)
{
    __m256 first = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i_u *)plane));
    __m256 second = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i_u *)(plane + 32)));
    __m256 normal = _mm256_permute2f128_ps(first, second, 0x20);
    __m256 distance = _mm256_permute2f128_ps(first, second, 0x31);
    distance = _mm256_shuffle_ps(distance, distance, 0);

    __m256 use_min = _mm256_cmp_ps(normal, _mm256_setzero_ps(), _CMP_GE_OS);
    __m256 corner = _mm256_blendv_ps(maximum, minimum, use_min);
    __m256 product = _mm256_mul_ps(normal, corner);
    __m256i twice_bits = _mm256_slli_epi32(_mm256_castps_si256(product), 1);
    *minimum_normal |= _mm256_movemask_ps(_mm256_castsi256_ps(
        _mm256_cmpeq_epi32(twice_bits, _mm256_set1_epi32(2 * HIDDEN_BIT))));

    __m256 high = _mm256_shuffle_ps(product, product, _MM_SHUFFLE(3, 2, 3, 2));
    __m256 low = _mm256_shuffle_ps(product, product, _MM_SHUFFLE(1, 0, 1, 0));
    __m256 pair = _mm256_add_ps(high, low);
    __m256 even = _mm256_shuffle_ps(pair, pair, _MM_SHUFFLE(0, 0, 0, 0));
    __m256 odd = _mm256_shuffle_ps(pair, pair, _MM_SHUFFLE(1, 1, 1, 1));
    __m256 total = _mm256_add_ps(even, odd);
    __m256 value = _mm256_add_ps(total, distance);
    return _mm256_movemask_ps(_mm256_cmp_ps(_mm256_setzero_ps(), value, _CMP_LT_OS));
}
#endif

int vis_box_80029240(const uint8_t *volume, uint64_t volume_n,
                     const uint8_t *box, int fz, VisBoxResult *res)
{
    if (volume_n < UINT64_C(0xe8))
        return decline(res, VIS_BOX_RANGE);

    uint32_t count = read_word(volume + UINT64_C(0xe0));
    uint32_t boxed = read_word(volume + UINT64_C(0xe4));
    if (count >= SIGN_BIT)
        count = 0;
    if (!count && !boxed)
        return finish(res, 1, 0);

    /*
     * Run SSE with the caller's nearest-even rounding and gradual underflow.
     * Host denormal-operand status detects subnormal inputs, including exact
     * subnormal results when the next operation consumes them. A product
     * rounded to minimum normal needs a separate check for Arm tininess.
     * The final signalling compare also catches a quiet NaN that could have
     * masked an operand exception. Any such case goes through the scalar
     * routine so only the reached operations contribute guest flags.
     */
    const unsigned exceptional = _MM_EXCEPT_INVALID | _MM_EXCEPT_DENORM |
                                 _MM_EXCEPT_OVERFLOW | _MM_EXCEPT_UNDERFLOW;
    unsigned saved = _mm_getcsr();
    unsigned active;
    if (saved & exceptional)
        _mm_setcsr(saved & ~exceptional);

    __m128 minimum = load_vector(box);
    __m128 maximum = load_vector(box + 16);
    int minimum_normal = 0;
    uint32_t visible = 0;
    int why = VIS_BOX_DONE;
    if (boxed) {
        if (_mm_movemask_ps(_mm_cmplt_ps(maximum, load_vector(volume))))
            goto complete;
        if (_mm_movemask_ps(_mm_cmplt_ps(load_vector(volume + 16), minimum)))
            goto complete;
    }

    uint64_t i = 0;
#if defined(__AVX2__)
    /* The fixed prefix covers full blocks. Replay honours the first exit. */
    if (count <= 6 && count >= 2) {
        __m256 minimum_pair = _mm256_insertf128_ps(_mm256_castps128_ps256(minimum), minimum, 1);
        __m256 maximum_pair = _mm256_insertf128_ps(_mm256_castps128_ps256(maximum), maximum, 1);
        for (; i + 1 < count; i += 2) {
            if (pair_outside(volume + UINT64_C(0x20) + UINT64_C(32) * i,
                             minimum_pair, maximum_pair, &minimum_normal))
                goto complete;
        }
    }
#endif
    for (; i < count; ++i) {
        uint64_t offset = UINT64_C(0x20) + UINT64_C(32) * i;
        if (offset + UINT64_C(20) > volume_n) {
            why = VIS_BOX_RANGE;
            goto complete;
        }
        if (plane_outside(volume + offset, minimum, maximum, &minimum_normal))
            goto complete;
    }
    visible = 1;

complete:
    active = _mm_getcsr();
    if (active != saved)
        _mm_setcsr(saved);
    if ((active & exceptional) || minimum_normal)
        return vis_box_80029240_scalar(volume, volume_n, box, fz, res);
    if (why != VIS_BOX_DONE)
        return decline(res, why);
    return finish(res, visible, 0);
}

#else

int vis_box_80029240(const uint8_t *volume, uint64_t volume_n,
                     const uint8_t *box, int fz, VisBoxResult *res)
{
    return vis_box_80029240_scalar(volume, volume_n, box, fz, res);
}

#endif