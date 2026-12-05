#include "anim_bones.h"
#include "anim_layout.h"

#include <immintrin.h>
#include <math.h>
#include <string.h>

enum { POSE_BYTES = 13, INPUT_BYTES = 80, OUTPUT_BYTES = 96 };

static inline uint32_t load_word(const uint8_t *p)
{
    uint32_t word;
    memcpy(&word, p, sizeof word);
    return word;
}

static inline __m128 load_vector(const uint8_t *p)
{
    return _mm_loadu_ps((const float *)p);
}

static inline void store_vector(uint8_t *p, __m128 value)
{
    _mm_storeu_ps((float *)p, value);
}

static inline int is_skipped(const uint8_t *record)
{
    return (load_word(record + ANIM_BONES_IN_WEIGHT) & 0x7fffffff) < 0x3727c5ac;
}

static inline void copy_transform(const uint8_t *record, uint8_t *out)
{
    const uint32_t mask = 0x0f800000;
    uint32_t flags = (load_word(out) & ~mask) | (~load_word(record + ANIM_BONES_IN_FLAGS) & mask);
    memcpy(out, &flags, sizeof flags);
    store_vector(out + ANIM_BONES_OUT_SCALE, load_vector(record));
    store_vector(out + ANIM_BONES_OUT_TRANSLATION, load_vector(record + ANIM_BONES_IN_TRANSLATION));
}

/* Subtract 1 so that zero wraps past the interval, then bias for a signed
 * comparison. The combined adjustment is a single wrapping addition. */
static inline __m128i small_nonzero(__m128 value)
{
    __m128i magnitude = _mm_and_si128(_mm_castps_si128(value), _mm_set1_epi32(0x7fffffff));
    __m128i biased = _mm_add_epi32(magnitude, _mm_set1_epi32(0x7fffffff));
    return _mm_cmpgt_epi32(_mm_set1_epi32(INT32_MIN + 0x01000000 - 1), biased);
}

static inline int mask_lanes(__m128i mask)
{
    return _mm_movemask_ps(_mm_castsi128_ps(mask));
}

static inline __m128 cycle_yzx(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1));
}

static inline __m128 cycle_zxy(__m128 v)
{
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2));
}

static inline __m128 fused_difference(__m128 g, __m128 p, __m128 q)
{
#ifdef __FMA__
    return _mm_fnmadd_ps(p, q, g);
#else
    float addend[4], left[4], right[4];
    _mm_storeu_ps(addend, g);
    _mm_storeu_ps(left, p);
    _mm_storeu_ps(right, q);
    return _mm_setr_ps(fmaf(-left[0], right[0], addend[0]),
                      fmaf(-left[1], right[1], addend[1]),
                      fmaf(-left[2], right[2], addend[2]),
                      fmaf(-left[3], right[3], addend[3]));
#endif
}

static inline __m128 sum_squared_lanes(__m128 squares)
{
    __m128 partial = _mm_add_ps(squares, _mm_movehl_ps(squares, squares));
    return _mm_add_ss(partial, _mm_shuffle_ps(partial, partial, _MM_SHUFFLE(1, 1, 1, 1)));
}

static inline int is_zero_sum(__m128 sum)
{
    return _mm_movemask_ps(_mm_cmpeq_ss(sum, _mm_setzero_ps())) & 1;
}

static inline __m128 square(__m128 value)
{
    return _mm_mul_ps(value, value);
}

/* The first set of squares is not part of the value guard. Implement its
 * Arm flush directly: a finite square is tiny exactly when |a| < 2^-63. */
static inline __m128 flush_squares(__m128 squares, __m128 roots)
{
    __m128i magnitude = _mm_and_si128(_mm_castps_si128(roots), _mm_set1_epi32(0x7fffffff));
    __m128i tiny = _mm_cmpgt_epi32(_mm_set1_epi32(0x20000000), magnitude);
    return _mm_andnot_ps(_mm_castsi128_ps(tiny), squares);
}

static inline int two_row_matrix(const uint8_t *record, uint8_t *out, int fz)
{
    const __m128 zero = _mm_setzero_ps();
    __m128 a = load_vector(record + ANIM_BONES_IN_ROW_A);
    if (fz && mask_lanes(small_nonzero(a)))
        return 0;

    __m128 pa = square(a);
    if (fz)
        pa = flush_squares(pa, a);
    __m128 sa = sum_squared_lanes(pa);
    if (is_zero_sum(sa))
        return 1;

    __m128 u = load_vector(record + ANIM_BONES_IN_ROW_U);
    __m128 ayzx = cycle_yzx(a);
    __m128 azxy = cycle_zxy(a);
    __m128 uyzx = cycle_yzx(u);
    __m128 uzxy = cycle_zxy(u);
    __m128 g = _mm_mul_ps(uyzx, azxy);
    __m128 c = fused_difference(g, ayzx, uzxy);
    __m128 pc = square(c);
    if (fz) {
        __m128i bad = _mm_or_si128(small_nonzero(u), small_nonzero(g));
        bad = _mm_or_si128(bad, _mm_or_si128(small_nonzero(c), small_nonzero(pc)));
        if (mask_lanes(bad))
            return 0;
    }

    __m128 sc = sum_squared_lanes(pc);
    if (is_zero_sum(sc))
        return 1;

    /* The guarded squares are zero or normal. Adding them cannot underflow,
     * and the roots of nonzero sums and their reciprocals cannot be tiny. */
    __m128 sums = _mm_unpacklo_ps(sa, sc);
    __m128 inv = _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(sums));
    __m128 n = _mm_mul_ps(a, _mm_shuffle_ps(inv, inv, _MM_SHUFFLE(0, 0, 0, 0)));
    __m128 m = _mm_mul_ps(c, _mm_shuffle_ps(inv, inv, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 nyzx = cycle_yzx(n);
    __m128 nzxy = cycle_zxy(n);
    __m128 myzx = cycle_yzx(m);
    __m128 mzxy = cycle_zxy(m);
    __m128 h = _mm_mul_ps(nyzx, mzxy);
    __m128 e = fused_difference(h, myzx, nzxy);

    /* A NaN anywhere on the reached path propagates into a stored lane of e. */
    if (_mm_movemask_ps(_mm_cmpunord_ps(e, e)) & 7)
        return 0;
    if (fz) {
        __m128i bad = _mm_or_si128(small_nonzero(n), small_nonzero(m));
        bad = _mm_or_si128(bad, _mm_or_si128(small_nonzero(h), small_nonzero(e)));
        if (mask_lanes(bad) & 7)
            return 0;
    }

    __m128 padding = zero;
    _MM_TRANSPOSE4_PS(e, n, m, padding);
    store_vector(out + ANIM_BONES_OUT_ROW0, e);
    store_vector(out + ANIM_BONES_OUT_ROW1, n);
    store_vector(out + ANIM_BONES_OUT_ROW2, m);
    _mm_store_ss((float *)(out + ANIM_BONES_OUT_TRANSLATION_W), zero);
    return 1;
}

#ifndef __SSE4_1__
static inline __m128 row_from_low_lanes(__m128 x, __m128 y, __m128 z)
{
    return _mm_movelh_ps(_mm_unpacklo_ps(x, y), _mm_unpacklo_ps(z, _mm_setzero_ps()));
}
#endif

static inline int quaternion_matrix(const uint8_t *record, uint8_t *out, int fz)
{
    __m128 q = load_vector(record + ANIM_BONES_IN_ROW_U);
    __m128 products = _mm_mul_ps(cycle_yzx(q), q);
    __m128 squares = square(q);
    __m128 w = _mm_shuffle_ps(q, q, _MM_SHUFFLE(3, 3, 3, 3));
    __m128 w_products = _mm_mul_ps(cycle_zxy(q), w);

    __m128 a = _mm_add_ps(products, products);
    __m128 doubled = _mm_add_ps(squares, squares);
    __m128 b = _mm_shuffle_ps(doubled, doubled, _MM_SHUFFLE(3, 0, 0, 1));
    __m128 c = _mm_shuffle_ps(doubled, doubled, _MM_SHUFFLE(3, 1, 2, 2));
    __m128 d = _mm_sub_ps(_mm_set1_ps(1.0f), _mm_add_ps(c, b));
    __m128 twice_w = _mm_add_ps(w_products, w_products);
    __m128 p = _mm_add_ps(a, twice_w);
    __m128 m = _mm_sub_ps(a, twice_w);

    if (_mm_movemask_ps(_mm_cmpunord_ps(p, m)) & 7)
        return 0;
    if (fz) {
        /* Doubling and adding squares only grow magnitudes. The subtraction
         * from 1 can approach zero only in normal-sized float increments. */
        __m128i bad = _mm_or_si128(small_nonzero(squares), small_nonzero(products));
        bad = _mm_or_si128(bad, small_nonzero(w_products));
        bad = _mm_or_si128(bad, _mm_or_si128(small_nonzero(p), small_nonzero(m)));
        if (mask_lanes(small_nonzero(q)) || (mask_lanes(bad) & 7))
            return 0;
    }

#ifdef __SSE4_1__
    store_vector(out + ANIM_BONES_OUT_ROW0, _mm_insert_ps(_mm_insert_ps(d, p, 0x10), m, 0xa8));
    store_vector(out + ANIM_BONES_OUT_ROW1, _mm_insert_ps(_mm_insert_ps(d, m, 0x00), p, 0x68));
    store_vector(out + ANIM_BONES_OUT_ROW2, _mm_insert_ps(_mm_insert_ps(d, p, 0x80), m, 0x58));
#else
    store_vector(out + ANIM_BONES_OUT_ROW0, row_from_low_lanes(d, p, cycle_zxy(m)));
    store_vector(out + ANIM_BONES_OUT_ROW1, row_from_low_lanes(m, cycle_yzx(d), cycle_yzx(p)));
    store_vector(out + ANIM_BONES_OUT_ROW2, row_from_low_lanes(cycle_zxy(p), cycle_yzx(m), cycle_zxy(d)));
#endif
    return 1;
}

static inline int overlaps(uint64_t p, uint64_t pn, uint64_t q, uint64_t qn)
{
    return p < q + qn && q < p + pn;
}

static inline int decline(int *why, int reason)
{
    *why = reason;
    return 0;
}

int anim_bone_matrices(const AnimBonesCall *call, AnimBonesResult *res, int *why)
{
    const uint8_t *pose = call->range(call->pose, POSE_BYTES);
    if (!pose)
        return decline(why, ANIM_BONES_RANGE);

    uint16_t count;
    memcpy(&count, pose + ANIM_BONES_POSE_COUNT, sizeof count);
    uint64_t out_at = call->out;
    uint64_t out_bytes = OUTPUT_BYTES * (uint64_t)count;
    if (count != 0) {
        uint64_t records;
        memcpy(&records, pose, sizeof records);
        uint64_t in_bytes = INPUT_BYTES * (uint64_t)count;
        unsigned mode = pose[ANIM_BONES_POSE_MODE];
        if (out_bytes > call->room)
            return decline(why, ANIM_BONES_ROOM);
        if (overlaps(out_at, out_bytes, call->pose, POSE_BYTES) ||
            overlaps(out_at, out_bytes, records, in_bytes))
            return decline(why, ANIM_BONES_ALIAS);

        const uint8_t *record = call->range(records, in_bytes);
        const uint8_t *old = call->range(out_at, out_bytes);
        if (!record || !old)
            return decline(why, ANIM_BONES_RANGE);
        if (!call->store(out_at, out_bytes))
            return decline(why, ANIM_BONES_STORE);

        uint8_t *out = call->scratch;
        uint8_t *end = out + out_bytes;
        int fz = call->fz;
        memcpy(out, old, out_bytes);

        unsigned mxcsr = _mm_getcsr();
        int valid = 1;
        if (mode & 6) {
            for (; out != end; record += INPUT_BYTES, out += OUTPUT_BYTES) {
                if (is_skipped(record))
                    continue;
                copy_transform(record, out);
                valid = quaternion_matrix(record, out, fz);
                if (!valid)
                    break;
            }
        } else {
            for (; out != end; record += INPUT_BYTES, out += OUTPUT_BYTES) {
                if (is_skipped(record))
                    continue;
                copy_transform(record, out);
                valid = two_row_matrix(record, out, fz);
                if (!valid)
                    break;
            }
        }
        _mm_setcsr(mxcsr);
        if (!valid)
            return decline(why, ANIM_BONES_VALUE);
    }

    res->at = out_at;
    res->bytes = out_bytes;
    *why = ANIM_BONES_DONE;
    return 1;
}
