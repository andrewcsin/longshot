#include "physics_vbox.h"

#include <float.h>
#include <immintrin.h>
#include <string.h>

#define GUEST_LIMIT (UINT64_C(1) << 39)
#define SINGLE_SIGN UINT32_C(0x80000000)
#define SINGLE_INF  UINT32_C(0x7f800000)
#define SINGLE_QBIT UINT32_C(0x00400000)
#define SINGLE_MIN  UINT32_C(0x00800000)
#define DOUBLE_SIGN UINT64_C(0x8000000000000000)
#define DOUBLE_INF  UINT64_C(0x7ff0000000000000)
#define DOUBLE_QBIT UINT64_C(0x0008000000000000)
#define WIDE_SINGLE_MIN UINT64_C(0x3810000000000000)
/* The midpoint is 2^29 binary64 encoding steps below the minimum normal single. */
#define WIDE_SINGLE_MIDPOINT (WIDE_SINGLE_MIN - (UINT64_C(1) << 29))
#define BIAS_STEP   (UINT64_C(1) << 28)

typedef struct {
    __m128 lower;
    __m128 upper;
} Box;

static void *guest_span(const PhysicsVBoxCall *call, uint64_t address,
                        uint64_t length)
{
    if (address >= GUEST_LIMIT || length > GUEST_LIMIT - address)
        return NULL;
    return call->range(address, length);
}

static uint32_t read_word(const void *source)
{
    uint32_t word;
    memcpy(&word, source, sizeof word);
    return word;
}

static float word_single(uint32_t word)
{
    float value;
    memcpy(&value, &word, sizeof value);
    return value;
}

static uint32_t single_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, sizeof word);
    return word;
}

static double word_double(uint64_t word)
{
    double value;
    memcpy(&value, &word, sizeof value);
    return value;
}

static uint64_t double_word(double value)
{
    uint64_t word;
    memcpy(&word, &value, sizeof word);
    return word;
}

static __m128 read_vector(const void *source)
{
    __m128 value;
    memcpy(&value, source, sizeof value);
    return value;
}

static uint32_t flush_single(uint32_t word, int flush)
{
    if (flush && (word & ~SINGLE_SIGN) < SINGLE_MIN)
        return word & SINGLE_SIGN;
    return word;
}

static uint32_t select_single_nan(uint32_t a, uint32_t b)
{
    if ((a & ~SINGLE_SIGN) > SINGLE_INF && !(a & SINGLE_QBIT))
        return a | SINGLE_QBIT;
    if ((b & ~SINGLE_SIGN) > SINGLE_INF && !(b & SINGLE_QBIT))
        return b | SINGLE_QBIT;
    return (a & ~SINGLE_SIGN) > SINGLE_INF ? a : b;
}

static uint32_t multiply_single(uint32_t a, uint32_t b, int flush,
                                int *product_boundary)
{
    a = flush_single(a, flush);
    b = flush_single(b, flush);
    const uint32_t abs_a = a & ~SINGLE_SIGN;
    const uint32_t abs_b = b & ~SINGLE_SIGN;
    if (abs_a > SINGLE_INF || abs_b > SINGLE_INF)
        return select_single_nan(a, b);
    if ((abs_a == SINGLE_INF && abs_b == 0) ||
        (abs_b == SINGLE_INF && abs_a == 0))
        return SINGLE_INF | SINGLE_QBIT;

    /* A binary32 product is exact in binary64, including at the flush boundary. */
    const double exact = (double)word_single(a) * (double)word_single(b);
    const uint64_t magnitude = double_word(exact) & ~DOUBLE_SIGN;
    if (flush && magnitude < WIDE_SINGLE_MIN) {
        *product_boundary |= magnitude >= WIDE_SINGLE_MIDPOINT;
        return (a ^ b) & SINGLE_SIGN;
    }
    return single_word((float)exact);
}

static uint32_t add_single(uint32_t a, uint32_t b, int flush)
{
    a = flush_single(a, flush);
    b = flush_single(b, flush);
    if ((a & ~SINGLE_SIGN) > SINGLE_INF || (b & ~SINGLE_SIGN) > SINGLE_INF)
        return select_single_nan(a, b);
    if ((a & ~SINGLE_SIGN) == SINGLE_INF && b == (a ^ SINGLE_SIGN))
        return SINGLE_INF | SINGLE_QBIT;

    /* Any tiny sum of binary32 operands is exactly representable in binary32. */
    return flush_single(single_word(word_single(a) + word_single(b)), flush);
}

static uint32_t bound_single(uint32_t a, uint32_t b, int upper, int flush)
{
    a = flush_single(a, flush);
    b = flush_single(b, flush);
    if ((a & ~SINGLE_SIGN) > SINGLE_INF || (b & ~SINGLE_SIGN) > SINGLE_INF)
        return select_single_nan(a, b);
    if (((a | b) & ~SINGLE_SIGN) == 0)
        return upper ? a & b : a | b;

    const float left = word_single(a);
    const float right = word_single(b);
    return (upper ? left < right : left > right) ? b : a;
}

static uint64_t widen_single(uint32_t word, int flush)
{
    if ((word & ~SINGLE_SIGN) > SINGLE_INF) {
        const uint64_t sign = (uint64_t)(word & SINGLE_SIGN) << 32;
        const uint64_t fraction = (uint64_t)(word & (SINGLE_MIN - 1)) << 29;
        return sign | DOUBLE_INF | DOUBLE_QBIT | fraction;
    }
    return double_word((double)word_single(flush_single(word, flush)));
}

static uint64_t add_wide(uint64_t a, uint64_t b)
{
    /* Widening already quieted every NaN. The finite inputs are multiples of
       the smallest binary32 subnormal, so no binary64 flushing is needed. */
    if ((a & ~DOUBLE_SIGN) > DOUBLE_INF)
        return a;
    if ((b & ~DOUBLE_SIGN) > DOUBLE_INF)
        return b;
    if ((a & ~DOUBLE_SIGN) == DOUBLE_INF && b == (a ^ DOUBLE_SIGN))
        return DOUBLE_INF | DOUBLE_QBIT;
    return double_word(word_double(a) + word_double(b));
}

static uint32_t narrow_corner(uint64_t word, int upper, int flush)
{
    uint64_t magnitude = word & ~DOUBLE_SIGN;
    const int add_step = magnitude <= DOUBLE_INF &&
                         (magnitude == 0 || (word >> 63) != (unsigned)upper);
    word = add_step ? word + BIAS_STEP : word - BIAS_STEP;
    magnitude = word & ~DOUBLE_SIGN;
    const uint32_t sign = (uint32_t)(word >> 32) & SINGLE_SIGN;
    if (magnitude > DOUBLE_INF) {
        const uint32_t fraction = (uint32_t)(magnitude >> 29) & (SINGLE_MIN - 1);
        return sign | SINGLE_INF | SINGLE_QBIT | fraction;
    }
    if (flush && magnitude < WIDE_SINGLE_MIN)
        return sign;
    return single_word((float)word_double(word));
}

static int exact_box(const PhysicsVBoxCall *call, const unsigned char *vertices,
                     int32_t count, const unsigned char *translation, Box *box)
{
    const int flush = call->flush_to_zero;
    int product_boundary = 0;
    uint32_t lower[4], upper[4];
    for (int j = 0; j < 4; ++j) {
        lower[j] = call->initial[j];
        upper[j] = lower[j] ^ SINGLE_SIGN;
    }
    if (count > 0) {
        uint32_t coefficients[3][4];
        memcpy(coefficients, translation - 48, sizeof coefficients);
        for (int32_t i = 0; i < count; ++i, vertices += 12) {
            const uint32_t x = read_word(vertices);
            const uint32_t y = read_word(vertices + 4);
            const uint32_t z = read_word(vertices + 8);
            for (int j = 0; j < 4; ++j) {
                const uint32_t px = multiply_single(coefficients[0][j], x, flush, &product_boundary);
                const uint32_t py = multiply_single(coefficients[1][j], y, flush, &product_boundary);
                const uint32_t pz = multiply_single(coefficients[2][j], z, flush, &product_boundary);
                const uint32_t projection = add_single(pz, add_single(px, py, flush), flush);
                lower[j] = bound_single(lower[j], projection, 0, flush);
                upper[j] = bound_single(upper[j], projection, 1, flush);
            }
        }
    }
    for (int j = 0; j < 4; ++j) {
        const int low_index = j == 3 ? 2 : j;
        const uint64_t high = widen_single(read_word(translation + 4 * j), flush);
        const uint64_t low = widen_single(read_word(translation + 16 + 4 * low_index), flush);
        const uint64_t position = add_wide(high, low);
        const uint64_t lo = add_wide(position, widen_single(lower[j], flush));
        const uint64_t hi = add_wide(position, widen_single(upper[j], flush));
        if (flush && (lo == WIDE_SINGLE_MIN || hi == (DOUBLE_SIGN | WIDE_SINGLE_MIN)))
            return PHYSICS_VBOX_LIFT_NARROW;
        lower[j] = narrow_corner(lo, 0, flush);
        upper[j] = narrow_corner(hi, 1, flush);
    }
    if (product_boundary)
        return PHYSICS_VBOX_FLOAT;
    box->lower = read_vector(lower);
    box->upper = read_vector(upper);
    return PHYSICS_VBOX_DONE;
}

static __m128i single_exponents(__m128 values)
{
    return _mm_and_si128(_mm_castps_si128(values), _mm_set1_epi32(SINGLE_INF));
}

static __m128i possible_boundary_product(__m128i coefficient_exponents, __m128 coordinate)
{
    /* With input flushing, a boundary product uses two normals. Their exact
       product has exponent -127, so their unbiased exponents sum to -128 or
       -127, depending on the significands. The biased sums are 126 and 127. */
    const __m128i sum = _mm_add_epi32(coefficient_exponents, single_exponents(coordinate));
    return _mm_cmpeq_epi32(_mm_andnot_si128(_mm_set1_epi32(SINGLE_MIN), sum),
                          _mm_set1_epi32(126 << 23));
}

static __m128 narrow_pair(__m128d corner, int upper)
{
    const __m128d zero = _mm_setzero_pd();
    const __m128d add_step = upper ? _mm_cmple_pd(zero, corner) : _mm_cmple_pd(corner, zero);
    const __m128i step = _mm_set1_epi64x(BIAS_STEP);
    const __m128i adjustment = _mm_and_si128(_mm_castpd_si128(add_step), _mm_slli_epi64(step, 1));
    const __m128d biased = _mm_castsi128_pd(_mm_add_epi64(
        _mm_sub_epi64(_mm_castpd_si128(corner), step), adjustment));
    return _mm_cvtpd_ps(biased);
}

static int vector_box(const PhysicsVBoxCall *call, const unsigned char *vertices,
                      int32_t count, const unsigned char *translation, Box *box)
{
    const int flush = call->flush_to_zero;
    const unsigned saved_control = _mm_getcsr();
    unsigned control = (saved_control & ~0x807fu) | 0x1f80u;
    if (flush)
        control |= 0x8040u;
    _mm_setcsr(control);

    __m128 lower = read_vector(call->initial);
    __m128 upper = _mm_xor_ps(lower, _mm_castsi128_ps(_mm_set1_epi32((int32_t)SINGLE_SIGN)));
    int needs_exact = 0;
    if (count > 0) {
        const __m128 a = read_vector(translation - 48);
        const __m128 b = read_vector(translation - 32);
        const __m128 c = read_vector(translation - 16);
        const __m128i a_exponents = single_exponents(a);
        const __m128i b_exponents = single_exponents(b);
        const __m128i c_exponents = single_exponents(c);
        __m128i product_boundary = _mm_setzero_si128();
        for (int32_t i = 0; i < count; ++i, vertices += 12) {
            const __m128 x = _mm_set1_ps(word_single(read_word(vertices)));
            const __m128 y = _mm_set1_ps(word_single(read_word(vertices + 4)));
            const __m128 z = _mm_set1_ps(word_single(read_word(vertices + 8)));
            const __m128 px = _mm_mul_ps(a, x);
            const __m128 py = _mm_mul_ps(b, y);
            const __m128 pz = _mm_mul_ps(c, z);
            const __m128 projection = _mm_add_ps(pz, _mm_add_ps(px, py));
            lower = _mm_min_ps(lower, projection);
            upper = _mm_max_ps(upper, projection);
            const __m128i x_hit = possible_boundary_product(a_exponents, x);
            const __m128i y_hit = possible_boundary_product(b_exponents, y);
            const __m128i z_hit = possible_boundary_product(c_exponents, z);
            product_boundary = _mm_or_si128(product_boundary,
                                            _mm_or_si128(_mm_or_si128(x_hit, y_hit), z_hit));
        }

        /* Recompute possible boundary products and signed-zero extrema exactly. */
        const __m128 any_zero = _mm_or_ps(_mm_cmpeq_ps(lower, _mm_setzero_ps()),
                                         _mm_cmpeq_ps(upper, _mm_setzero_ps()));
        needs_exact = _mm_movemask_ps(any_zero) ||
                      (flush && _mm_movemask_epi8(product_boundary));
    }

    const __m128 high = read_vector(translation);
    const __m128 low = _mm_setr_ps(word_single(read_word(translation + 16)),
                                   word_single(read_word(translation + 20)),
                                   word_single(read_word(translation + 24)),
                                   word_single(read_word(translation + 24)));
    const __m128d pos01 = _mm_add_pd(_mm_cvtps_pd(high), _mm_cvtps_pd(low));
    const __m128d pos23 = _mm_add_pd(_mm_cvtps_pd(_mm_movehl_ps(high, high)),
                                    _mm_cvtps_pd(_mm_movehl_ps(low, low)));
    const __m128d lo01 = _mm_add_pd(pos01, _mm_cvtps_pd(lower));
    const __m128d lo23 = _mm_add_pd(pos23, _mm_cvtps_pd(_mm_movehl_ps(lower, lower)));
    const __m128d hi01 = _mm_add_pd(pos01, _mm_cvtps_pd(upper));
    const __m128d hi23 = _mm_add_pd(pos23, _mm_cvtps_pd(_mm_movehl_ps(upper, upper)));
    int lift_narrow = 0;
    if (flush) {
        /* On the widened-single grid only these pre-bias corners enter the interval. */
        const __m128d min_normal = _mm_set1_pd(FLT_MIN);
        const __m128d neg_min_normal = _mm_set1_pd(-FLT_MIN);
        const __m128d lo_hits = _mm_or_pd(_mm_cmpeq_pd(lo01, min_normal),
                                          _mm_cmpeq_pd(lo23, min_normal));
        const __m128d hi_hits = _mm_or_pd(_mm_cmpeq_pd(hi01, neg_min_normal),
                                          _mm_cmpeq_pd(hi23, neg_min_normal));
        lift_narrow = _mm_movemask_pd(_mm_or_pd(lo_hits, hi_hits));
    }
    box->lower = _mm_movelh_ps(narrow_pair(lo01, 0), narrow_pair(lo23, 0));
    box->upper = _mm_movelh_ps(narrow_pair(hi01, 1), narrow_pair(hi23, 1));

    /* MINPS/MAXPS and the bias predicates detect NaNs via invalid. */
    const unsigned status = _mm_getcsr();
    _mm_setcsr(saved_control);
    if (needs_exact || (status & _MM_EXCEPT_INVALID))
        return PHYSICS_VBOX_FLOAT;
    return lift_narrow ? PHYSICS_VBOX_LIFT_NARROW : PHYSICS_VBOX_DONE;
}

static int handle_box(const PhysicsVBoxCall *call)
{
    const void *descriptor = guest_span(call, call->descriptor, 8);
    if (!descriptor)
        return PHYSICS_VBOX_RANGE;

    int32_t fields[2];
    memcpy(fields, descriptor, sizeof fields);
    const int32_t displacement = fields[0];
    const int32_t count = fields[1];
    if (count < 0)
        return PHYSICS_VBOX_COUNT;

    const unsigned char *vertices = NULL;
    if (count > 0) {
        if (displacement == 0)
            return PHYSICS_VBOX_RANGE;
        const uint64_t address = call->descriptor + (uint64_t)(int64_t)displacement;
        vertices = guest_span(call, address, (uint64_t)count * 12);
        if (!vertices)
            return PHYSICS_VBOX_RANGE;
    }

    if (call->transform >= GUEST_LIMIT)
        return PHYSICS_VBOX_RANGE;
    const unsigned char *translation;
    if (count > 0) {
        const unsigned char *transform = guest_span(call, call->transform, 76);
        if (!transform)
            return PHYSICS_VBOX_RANGE;
        translation = transform + 48;
    } else {
        translation = guest_span(call, call->transform + 48, 28);
        if (!translation)
            return PHYSICS_VBOX_RANGE;
    }

    void *destination = guest_span(call, call->box, 32);
    if (!destination)
        return PHYSICS_VBOX_RANGE;

    Box box;
    int answer = vector_box(call, vertices, count, translation, &box);
    if (answer == PHYSICS_VBOX_FLOAT) {
        const unsigned control = _mm_getcsr();
        _mm_setcsr((control & ~0x8040u) | 0x1f80u);
        answer = exact_box(call, vertices, count, translation, &box);
        _mm_setcsr(control);
    }
    if (answer == PHYSICS_VBOX_DONE)
        memcpy(destination, &box, 32);
    return answer;
}

int physics_vbox(const PhysicsVBoxCall *call, uint32_t *raised)
{
    const int answer = handle_box(call);
    *raised = 0;
    return answer;
}
