#include "anim_palette.h"
#include "anim_layout.h"

#if defined(__SSE4_1__) && defined(__FMA__)
#include <immintrin.h>
#include <string.h>

static inline uint64_t load_u64(const uint8_t *address)
{
    uint64_t value;
    memcpy(&value, address, sizeof(value));
    return value;
}

static inline uint16_t load_u16(const uint8_t *address)
{
    uint16_t value;
    memcpy(&value, address, sizeof(value));
    return value;
}

static inline int overlaps(uint64_t out, uint64_t end, uint64_t address, uint64_t length)
{
    return (out < address + length) & (address < end);
}

static inline __m128i magnitude(__m128 value)
{
    return _mm_and_si128(_mm_castps_si128(value), _mm_set1_epi32(0x7fffffff));
}

static inline __m128i biased_magnitude(__m128i bits)
{
    /* Map the lower bound, 2^-125, to INT32_MIN before comparing as signed. */
    return _mm_add_epi32(bits, _mm_set1_epi32(0x7f000000));
}

static inline __m128i outside_nonzero_range(__m128i biased)
{
    const int32_t upper = INT32_MIN + (0x7f7fffff - 0x01000000);
    return _mm_cmpgt_epi32(biased, _mm_set1_epi32(upper));
}

static inline __m128i unacceptable(__m128 value)
{
    __m128i bits = magnitude(value);
    __m128i zero = _mm_cmpeq_epi32(bits, _mm_setzero_si128());
    return _mm_andnot_si128(zero, outside_nonzero_range(biased_magnitude(bits)));
}

static inline int no_bits(__m128i mask)
{
    return _mm_testz_si128(mask, mask);
}

static inline __m128i zero_lanes(__m128 value)
{
    return _mm_cmpeq_epi32(magnitude(value), _mm_setzero_si128());
}

static inline int valid_fused_zeros(__m128 input, __m128 weight, __m128 addend, __m128 value)
{
    __m128i trivial = _mm_and_si128(zero_lanes(addend),
                                   _mm_or_si128(zero_lanes(input), zero_lanes(weight)));
    unsigned lanes = (unsigned)_mm_movemask_ps(
        _mm_castsi128_ps(_mm_andnot_si128(trivial, zero_lanes(value))));
    if (lanes == 0)
        return 1;

    float inputs[4], weights[4], addends[4];
    _mm_storeu_ps(inputs, input);
    _mm_storeu_ps(weights, weight);
    _mm_storeu_ps(addends, addend);
    do {
        unsigned lane = (unsigned)__builtin_ctz(lanes);
        /* The product is exact in binary64. Its sum with the addend is
           zero exactly when they are opposites. */
        if ((double)inputs[lane] * (double)weights[lane] != -(double)addends[lane])
            return 0;
        lanes &= lanes - 1;
    } while (lanes != 0);
    return 1;
}

static __attribute__((noinline)) int valid_intermediates(
    __m128 a0, __m128 a1, __m128 a2, __m128 m0, __m128 m1, __m128 m2,
    __m128 product, __m128 first, __m128 second)
{
    __m128i bad = _mm_or_si128(unacceptable(product), unacceptable(first));
    bad = _mm_or_si128(bad, unacceptable(second));
    __m128i zero_operands = _mm_or_si128(zero_lanes(a0), zero_lanes(m0));
    __m128i underflow = _mm_andnot_si128(zero_operands, zero_lanes(product));
    return no_bits(_mm_or_si128(bad, underflow)) &&
           valid_fused_zeros(a1, m1, product, first) &&
           valid_fused_zeros(a2, m2, first, second);
}

static inline int smooth_row(__m128 a0, __m128 a1, __m128 a2,
                             __m128 m0, __m128 m1, __m128 m2, __m128 m3, uint8_t *output)
{
    __m128 product = _mm_mul_ps(a0, m0);
    __m128 first = _mm_fmadd_ps(a1, m1, product);
    __m128 second = _mm_fmadd_ps(a2, m2, first);
    __m128 translation = _mm_blend_ps(_mm_setzero_ps(), m3, 0x8);
    __m128 result = _mm_add_ps(translation, second);

    __m128i greatest = _mm_max_epi32(biased_magnitude(magnitude(product)),
                                     biased_magnitude(magnitude(first)));
    greatest = _mm_max_epi32(greatest, biased_magnitude(magnitude(second)));
    if (!no_bits(unacceptable(result)) ||
        (!no_bits(outside_nonzero_range(greatest)) &&
         !valid_intermediates(a0, a1, a2, m0, m1, m2, product, first, second)))
        return 0;

    _mm_storeu_ps((float *)output, result);
    return 1;
}

#define SPLAT(vector, lane) _mm_shuffle_ps(vector, vector, _MM_SHUFFLE(lane, lane, lane, lane))

static inline int smooth_matrix(const uint8_t *world, const uint8_t *inverse, uint8_t *output)
{
    __m128 m0 = _mm_loadu_ps((const float *)world);
    __m128 m1 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL1));
    __m128 m2 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL2));
    __m128 m3 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL3));
    __m128 a0 = _mm_loadu_ps((const float *)inverse);
    __m128 a1 = _mm_loadu_ps((const float *)(inverse + 16));
    __m128 a2 = _mm_loadu_ps((const float *)(inverse + 32));

    __m128i bad_world = _mm_or_si128(unacceptable(m0), unacceptable(m1));
    bad_world = _mm_or_si128(bad_world, _mm_or_si128(unacceptable(m2), unacceptable(m3)));
    __m128i bad_inverse = _mm_or_si128(unacceptable(a0), unacceptable(a1));
    bad_inverse = _mm_or_si128(bad_inverse, unacceptable(a2));
    if (!no_bits(_mm_or_si128(bad_world, bad_inverse)))
        return 0;

    return smooth_row(a0, a1, a2, SPLAT(m0, 0), SPLAT(m1, 0), SPLAT(m2, 0), SPLAT(m3, 0), output) &&
           smooth_row(a0, a1, a2, SPLAT(m0, 1), SPLAT(m1, 1), SPLAT(m2, 1), SPLAT(m3, 1), output + 16) &&
           smooth_row(a0, a1, a2, SPLAT(m0, 2), SPLAT(m1, 2), SPLAT(m2, 2), SPLAT(m3, 2), output + 32);
}

#undef SPLAT

static __attribute__((noinline)) int smooth_entries(const uint8_t *matrices, const uint8_t *inverse,
                                                    uint8_t *scratch, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *world;
        memcpy(&world, matrices + i * sizeof(world), sizeof(world));
        if (!smooth_matrix(world, inverse + ANIM_PAL_ENTRY * i, scratch + ANIM_PAL_ENTRY * i))
            return 0;
    }
    return 1;
}

static inline void rigid_matrix(const uint8_t *world, uint8_t *output)
{
    __m128 row0 = _mm_loadu_ps((const float *)world);
    __m128 row1 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL1));
    __m128 row2 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL2));
    __m128 row3 = _mm_loadu_ps((const float *)(world + ANIM_PAL_COL3));
    _MM_TRANSPOSE4_PS(row0, row1, row2, row3);
    _mm_storeu_ps((float *)output, row0);
    _mm_storeu_ps((float *)(output + 16), row1);
    _mm_storeu_ps((float *)(output + 32), row2);
}
#endif

int anim_skin_palette(AnimMem mem, uint64_t obj, uint64_t out, uint8_t *scratch,
                      size_t room, uint32_t *bytes)
{
#if defined(__SSE4_1__) && defined(__FMA__)
    const uint8_t *object = mem(obj, ANIM_PAL_OBJ_READ);
    if (!object)
        return 0;
    uint64_t resource_address = load_u64(object + ANIM_PAL_OBJ_RESOURCE) + ANIM_PAL_RES_INDICES;
    uint64_t world_address = load_u64(object + ANIM_PAL_OBJ_WORLD);

    const uint8_t *resource = mem(resource_address, ANIM_PAL_RES_READ);
    if (!resource)
        return 0;
    uint64_t indices_address = load_u64(resource);
    uint64_t inverse_address = load_u64(resource + (ANIM_PAL_RES_INVERSE - ANIM_PAL_RES_INDICES));
    uint32_t smooth = load_u16(resource + (ANIM_PAL_RES_SMOOTH - ANIM_PAL_RES_INDICES));
    uint32_t rigid = load_u16(resource + (ANIM_PAL_RES_RIGID - ANIM_PAL_RES_INDICES));
    uint32_t count = smooth + rigid;
    uint32_t length = ANIM_PAL_ENTRY * count;
    if (length > room)
        return 0;
    if (count == 0) {
        *bytes = 0;
        return 1;
    }

    const uint8_t *indices = mem(indices_address, 2 * count);
    if (!indices)
        return 0;
    const uint8_t *inverse = NULL;
    if (smooth != 0) {
        inverse = mem(inverse_address, ANIM_PAL_ENTRY * smooth);
        if (!inverse)
            return 0;
    }

    uint64_t end = out + length;
    if (overlaps(out, end, obj, 8) ||
        overlaps(out, end, obj + ANIM_PAL_OBJ_WORLD, 8) ||
        overlaps(out, end, resource_address, ANIM_PAL_RES_READ) ||
        overlaps(out, end, indices_address, 2 * count) ||
        (smooth != 0 && overlaps(out, end, inverse_address, ANIM_PAL_ENTRY * smooth)))
        return 0;

    /* Keep the preflight pointers at the end of scratch. An output entry
       can only overwrite pointers for entries already read. */
    uint8_t *matrices = scratch + length - count * sizeof(const uint8_t *);
    for (uint32_t i = 0; i < count; i++) {
        int16_t bone;
        memcpy(&bone, indices + 2 * i, sizeof(bone));
        uint64_t address = world_address + (uint64_t)((int64_t)bone * ANIM_PAL_WORLD_BYTES);
        const uint8_t *matrix = mem(address, ANIM_PAL_WORLD_BYTES);
        if (!matrix || overlaps(out, end, address, ANIM_PAL_WORLD_BYTES))
            return 0;
        memcpy(matrices + i * sizeof(matrix), &matrix, sizeof(matrix));
    }

    if (smooth != 0) {
        /* Restore the host's status bits even if arithmetic declines. */
        unsigned mxcsr = _mm_getcsr();
        int valid = smooth_entries(matrices, inverse, scratch, smooth);
        _mm_setcsr(mxcsr);
        if (!valid)
            return 0;
    }

    for (uint32_t i = smooth; i < count; i++) {
        const uint8_t *matrix;
        memcpy(&matrix, matrices + i * sizeof(matrix), sizeof(matrix));
        rigid_matrix(matrix, scratch + ANIM_PAL_ENTRY * i);
    }

    *bytes = length;
    return 1;
#else
    (void)mem;
    (void)obj;
    (void)out;
    (void)scratch;
    (void)room;
    (void)bytes;
    return 0;
#endif
}
