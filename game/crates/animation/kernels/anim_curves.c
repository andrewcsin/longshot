#include "anim_curves.h"

#if defined(__SSE4_1__) && defined(__FMA__)

#include <immintrin.h>
#include <stddef.h>
#include <string.h>

// Keep the internal float arguments in registers when the public ABI is Win64.
#define KERNEL_HELPER __attribute__((noinline, sysv_abi))

typedef struct __attribute__((packed, may_alias)) {
    float first, limit;
    int32_t index;
    float coefficient[4];
    uint8_t valid;
    uint8_t padding[3];
} Record;

_Static_assert(sizeof(Record) == 32, "cache record size");

typedef struct {
    AnimMem mem;
    const AnimCurveLib *lib;
    uint64_t cache_first, cache_limit;
    uint64_t result_first, result_limit;
    uint64_t write_first, write_limit;
    uint64_t table[4];
    uint32_t dispatch[4];
    unsigned read_flags;
} Reads;

enum {
    FLOAT_DATA = 0, SHORT_DATA = 1, BYTE_DATA = 2,
    CUBIC = 0, LINEAR = 1, STEP = 2,
    FRAME_TABLE = 0, CUBIC_TABLE = 1, LINEAR_TABLE = 2, STEP_TABLE = 3,
    OVERLAP = 1 << 4
};

static inline uint16_t read_u16(const uint8_t *p)
{
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline uint32_t read_u32(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline uint64_t read_u64(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline float read_float(const uint8_t *p)
{
    float value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline uint32_t magnitude(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits & UINT32_C(0x7fffffff);
}

static inline int acceptable(float value)
{
    uint32_t bits = magnitude(value);
    return bits - UINT32_C(0x01000000) < UINT32_C(0x7e800000) || bits == 0;
}

static inline int convertible(float value)
{
    return magnitude(value) < UINT32_C(0x4f000000);
}

static inline __m128i lane_magnitudes(__m128 values)
{
    return _mm_and_si128(_mm_castps_si128(values), _mm_set1_epi32(0x7fffffff));
}

static inline int acceptable_lanes(__m128 values)
{
    __m128i magnitude = lane_magnitudes(values);
    // Bias the contiguous nonzero acceptable interval to start at INT32_MIN.
    __m128i biased = _mm_add_epi32(magnitude, _mm_set1_epi32(0x7f000000));
    __m128i out = _mm_cmpgt_epi32(biased, _mm_set1_epi32(-0x01800001));
    return _mm_testz_si128(out, magnitude);
}

static inline int fused_lanes_ok(__m128 result, __m128 a, __m128 b, __m128 c, int lanes)
{
    if (!acceptable_lanes(result))
        return 0;
    __m128i zero = _mm_cmpeq_epi32(lane_magnitudes(result), _mm_setzero_si128());
    int zeros = _mm_movemask_ps(_mm_castsi128_ps(zero)) & lanes;
    if (zeros) {
        __m256d product = _mm256_mul_pd(_mm256_cvtps_pd(a), _mm256_cvtps_pd(b));
        __m256d negated = _mm256_xor_pd(_mm256_cvtps_pd(c), _mm256_set1_pd(-0.0));
        int exact = _mm256_movemask_pd(_mm256_cmp_pd(product, negated, _CMP_EQ_OQ));
        return (zeros & ~exact) == 0;
    }
    return 1;
}

static inline float multiply(float a, float b)
{
    float product = a * b;
    // Preserve this rounding even when the translation unit uses fast contraction.
    __asm__("" : "+x"(product));
    return product;
}

static inline float fused(float a, float b, float c)
{
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
}

static inline int product_ok(float value, float a, float b)
{
    return acceptable(value) && (value != 0.0f || a == 0.0f || b == 0.0f);
}

static inline int quotient_ok(float value, float numerator)
{
    return acceptable(value) && (value != 0.0f || numerator == 0.0f);
}

static inline int fused_ok(float value, float a, float b, float c)
{
    return acceptable(value) && (value != 0.0f || (double)a * (double)b == -(double)c);
}

static inline int read_conflicts(const Reads *reads, uint64_t address, uint64_t size)
{
    uint64_t limit = address + size;
    if (address >= reads->write_limit || limit <= reads->write_first)
        return 0;
    return (address < reads->cache_limit && reads->cache_first < limit) ||
           (address < reads->result_limit && reads->result_first < limit);
}

static KERNEL_HELPER __attribute__((cold)) const uint8_t *read_overlap(Reads *reads, uint64_t address, uint64_t size)
{
    reads->read_flags |= OVERLAP;
    return reads->mem(address, size);
}

static inline const uint8_t *read_range(Reads *reads, uint64_t address, uint64_t size)
{
    if (read_conflicts(reads, address, size))
        return read_overlap(reads, address, size);
    return reads->mem(address, size);
}

static KERNEL_HELPER int lookup_uncached(Reads *reads, unsigned table_slot, unsigned entry)
{
    const AnimCurveLib *lib = reads->lib;
    unsigned bit = 1u << table_slot;
    if (!(reads->read_flags & bit)) {
        uint64_t address;
        switch (table_slot) {
        case FRAME_TABLE: address = lib->search_table; break;
        case CUBIC_TABLE: address = lib->cubic_table; break;
        case LINEAR_TABLE: address = lib->linear_table; break;
        default: address = lib->step_table; break;
        }
        const uint8_t *word = read_range(reads, address, 8);
        if (!word)
            return -1;
        reads->table[table_slot] = read_u64(word);
        reads->read_flags |= bit;
    }
    const uint8_t *word = read_range(reads, reads->table[table_slot] + 16 * entry, 8);
    if (!word)
        return -1;
    uint64_t function = read_u64(word);

    int kind;
    if (table_slot == FRAME_TABLE) {
        if (function == lib->search_f32) kind = FLOAT_DATA;
        else if (function == lib->search_s16) kind = SHORT_DATA;
        else if (function == lib->search_u8) kind = BYTE_DATA;
        else return -1;
    } else {
#if defined(__AVX2__)
        __m256i expected = _mm256_set1_epi64x((long long)function);
        const uint8_t *words = (const uint8_t *)(const void *)lib + offsetof(AnimCurveLib, cubic_f32);
        __m256i first = _mm256_loadu_si256((const __m256i_u *)(const void *)words);
        __m256i second = _mm256_loadu_si256((const __m256i_u *)(const void *)(words + 32));
        unsigned matches = (unsigned)_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpeq_epi64(first, expected)));
        matches |= (unsigned)_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpeq_epi64(second, expected))) << 4;
        matches |= (unsigned)(function == lib->step_u8) << 8;
        if (!matches)
            return -1;
        unsigned index = (unsigned)__builtin_ctz(matches);
        kind = (int)(index + (index >= 3) + (index >= 6));
#else
        if (function == lib->cubic_f32) kind = 4 * CUBIC + FLOAT_DATA;
        else if (function == lib->cubic_u16) kind = 4 * CUBIC + SHORT_DATA;
        else if (function == lib->cubic_u8) kind = 4 * CUBIC + BYTE_DATA;
        else if (function == lib->linear_f32) kind = 4 * LINEAR + FLOAT_DATA;
        else if (function == lib->linear_u16) kind = 4 * LINEAR + SHORT_DATA;
        else if (function == lib->linear_u8) kind = 4 * LINEAR + BYTE_DATA;
        else if (function == lib->step_f32) kind = 4 * STEP + FLOAT_DATA;
        else if (function == lib->step_u16) kind = 4 * STEP + SHORT_DATA;
        else if (function == lib->step_u8) kind = 4 * STEP + BYTE_DATA;
        else return -1;
#endif
    }
    reads->dispatch[table_slot] |= (unsigned)(kind + 1) << (entry * 4);
    return kind;
}

static inline int lookup(Reads *reads, unsigned table_slot, unsigned entry)
{
    unsigned cached = (reads->dispatch[table_slot] >> (entry * 4)) & 15;
    return cached ? (int)cached - 1 : lookup_uncached(reads, table_slot, entry);
}

static KERNEL_HELPER int wrap_frame(const uint8_t *curve, unsigned flags, float frame,
                                   float start, float end, int after, float *wrapped, float *acc)
{
    float length = end - start;
    float distance = after ? frame - start : start - frame;
    float periods = distance / length;
    // This bound also rejects the infinity or NaN from a zero divisor.
    if (!convertible(periods))
        return 0;
    int32_t turns = (int32_t)periods;
    float whole = (float)turns;
    float remainder = fused(-length, whole, distance);
    if (!acceptable_lanes(_mm_setr_ps(length, distance, periods, remainder)) ||
        (magnitude(periods) == 0 && magnitude(distance) != 0) ||
        (magnitude(remainder) == 0 && (double)length * (double)whole != (double)distance))
        return 0;

    unsigned mode = (flags >> (after ? 12 : 8)) & 3;
    if (mode == 0) {
        *wrapped = after ? end : start;
        return 1;
    }
    if (mode == 2) {
        float forward = start + remainder;
        float backward = end - remainder;
        if (!acceptable(forward) || !acceptable(backward))
            return 0;
        *wrapped = (turns & 1) ? backward : forward;
        return 1;
    }
    if (mode == 3) {
        float delta = read_float(curve + 0x2c);
        if (!acceptable(delta))
            return 0;
        float times = after ? whole : (float)(-turns - 1);
        float gain = multiply(delta, times);
        if (!product_ok(gain, delta, times))
            return 0;
        *acc = gain + 0.0f;
        if (!acceptable(*acc))
            return 0;
    }
    *wrapped = after ? start + remainder : end - remainder;
    return acceptable(*wrapped);
}

static inline int set_last(Record *record, int last, float first)
{
    record->index = last;
    record->valid = 0;
    record->first = first;
    record->limit = first + 1.0f;
    return acceptable(record->limit);
}

static inline int32_t integer_frame(const uint8_t *frames, int index, int short_frames)
{
    return short_frames ? (int16_t)read_u16(frames + 2 * index) : frames[index];
}

static inline int earlier_or_equal(int32_t key, int32_t frame, int short_frames)
{
    return short_frames ? key <= frame : (uint32_t)key <= (uint32_t)frame;
}

static inline float decode_frame(int32_t frame, int short_frames)
{
    return short_frames ? multiply((float)frame, 0.03125f) : (float)frame;
}

static inline __attribute__((always_inline)) int search_integer(const uint8_t *frames, int nk, int short_frames,
                                                                float frame, float end, Record *record)
{
    // Scaling an acceptable value by 32 is exact whenever it fits the conversion.
    float x = short_frames ? frame * 32.0f : frame;
    if (!convertible(x))
        return 0;
    int32_t w = (int32_t)_mm_cvtss_f32(_mm_floor_ss(_mm_setzero_ps(), _mm_set_ss(x)));
    int last = nk - 1;
    int32_t last_key = integer_frame(frames, last, short_frames);
    if (earlier_or_equal(last_key, w, short_frames))
        return set_last(record, last, decode_frame(last_key, short_frames));

    if (record->valid == 1) {
        int i = record->index;
        if (i < 0 || i > nk)
            return 0;
        int32_t key = integer_frame(frames, i, short_frames);
        if (key == w || !earlier_or_equal(key, w, short_frames)) {
            if (i > 0) {
                int32_t previous = integer_frame(frames, i - 1, short_frames);
                if (earlier_or_equal(previous, w, short_frames)) {
                    record->limit = record->first;
                    record->first = decode_frame(previous, short_frames);
                    record->index = i - 1;
                    record->valid = 0;
                    return 1;
                }
            }
        } else if (i < last) {
            int32_t next_limit = integer_frame(frames, i + 2, short_frames);
            if (!earlier_or_equal(next_limit, w, short_frames)) {
                record->first = record->limit;
                record->limit = decode_frame(next_limit, short_frames);
                record->index = i + 1;
                record->valid = 0;
                return 1;
            }
        }
    }

    int32_t first_key = integer_frame(frames, 0, short_frames);
    int32_t divisor = last_key - first_key;
    int32_t dividend = (int32_t)(((uint32_t)w - (uint32_t)first_key) * (uint32_t)nk);
    int i = 0;
    if (divisor)
        i = divisor == -1 ? (int32_t)(0u - (uint32_t)dividend) : dividend / divisor;
    if (i >= nk)
        return set_last(record, last, end);
    if (i < 0)
        return 0;
    if (earlier_or_equal(integer_frame(frames, i, short_frames), w, short_frames)) {
        while (i < last && earlier_or_equal(integer_frame(frames, i + 1, short_frames), w, short_frames))
            ++i;
    } else {
        do {
            if (i == 0)
                return 0;
            --i;
        } while (!earlier_or_equal(integer_frame(frames, i, short_frames), w, short_frames));
    }
    record->index = i;
    record->valid = 0;
    record->first = decode_frame(integer_frame(frames, i, short_frames), short_frames);
    record->limit = decode_frame(integer_frame(frames, i + 1, short_frames), short_frames);
    return 1;
}

static int search_float(const uint8_t *frames, int nk, float frame, float end, Record *record)
{
    int last = nk - 1;
    float last_key = read_float(frames + 4 * last);
    if (!acceptable(last_key))
        return 0;
    if (frame >= last_key)
        return set_last(record, last, last_key);

    float first_key = read_float(frames);
    if (!acceptable(first_key))
        return 0;
    if (record->valid == 1) {
        int i = record->index;
        if (i < 0 || i > nk)
            return 0;
        float key = read_float(frames + 4 * i);
        if (!acceptable(key))
            return 0;
        if (key >= frame) {
            if (i > 0) {
                float previous = read_float(frames + 4 * (i - 1));
                if (!acceptable(previous))
                    return 0;
                if (frame >= previous) {
                    record->limit = record->first;
                    record->first = previous;
                    record->index = i - 1;
                    record->valid = 0;
                    return 1;
                }
            }
        } else if (i < last) {
            float next_limit = read_float(frames + 4 * (i + 2));
            if (!acceptable(next_limit))
                return 0;
            if (next_limit > frame) {
                record->first = record->limit;
                record->limit = next_limit;
                record->index = i + 1;
                record->valid = 0;
                return 1;
            }
        }
    }

    float distance = frame - first_key;
    float length = last_key - first_key;
    if (!acceptable(distance) || !acceptable(length) || length == 0.0f)
        return 0;
    float count = (float)nk;
    float scaled = multiply(distance, count);
    if (!product_ok(scaled, distance, count))
        return 0;
    float estimate = scaled / length;
    if (!quotient_ok(estimate, scaled) || !convertible(estimate))
        return 0;
    int i = (int32_t)estimate;
    if (i >= nk)
        return set_last(record, last, end);
    if (i < 0)
        return 0;

    float key = read_float(frames + 4 * i);
    if (!acceptable(key))
        return 0;
    float next;
    if (frame >= key) {
        for (;;) {
            if (i == last)
                return 0;
            next = read_float(frames + 4 * (i + 1));
            if (!acceptable(next))
                return 0;
            if (next > frame)
                break;
            key = next;
            ++i;
        }
    } else {
        do {
            if (i == 0)
                return 0;
            next = key;
            key = read_float(frames + 4 * --i);
            if (!acceptable(key))
                return 0;
        } while (key > frame);
    }
    record->index = i;
    record->valid = 0;
    record->first = key;
    record->limit = next;
    return 1;
}

static KERNEL_HELPER int find_segment(Reads *reads, const uint8_t *curve, unsigned flags,
                                      int nk, float frame, float end, Record *record)
{
    int kind = lookup(reads, FRAME_TABLE, (flags & 3) + 3 * ((flags >> 10) & 1));
    if (kind < 0)
        return 0;
    uint64_t size = (uint64_t)(nk + 1) << (2 - kind);
    const uint8_t *frames = read_range(reads, read_u64(curve), size);
    if (!frames || !nk)
        return 0;
    if (kind == FLOAT_DATA)
        return search_float(frames, nk, frame, end, record);
    if (kind == SHORT_DATA)
        return search_integer(frames, nk, 1, frame, end, record);
    return search_integer(frames, nk, 0, frame, end, record);
}

static inline int find_baked_segment(float frame, float start, Record *record)
{
    float position = frame - start;
    if (!acceptable(position) || !convertible(position))
        return 0;
    int i = (int32_t)position;
    float first = start + (float)i;
    return acceptable(first) && set_last(record, i, first);
}

static inline int decode_key(const uint8_t *key, int kind, float scale, float offset, float *value)
{
    if (kind == FLOAT_DATA) {
        *value = read_float(key);
        return acceptable(*value);
    }
    float code = (float)(kind == SHORT_DATA ? read_u16(key) : *key);
    *value = fused(code, scale, offset);
    return fused_ok(*value, code, scale, offset);
}

static KERNEL_HELPER int build_cubic(const uint8_t *key, const uint8_t *keys, int kind,
                                    float scale, float offset, float length, Record *record)
{
    __m128 values;
    if (kind == FLOAT_DATA) {
        values = _mm_loadu_ps((const float *)(const void *)key);
        if (!acceptable_lanes(values))
            return 0;
    } else {
        float slope_scale = read_float(keys);
        float slope_offset = read_float(keys + 4);
        if (!acceptable(slope_scale) || !acceptable(slope_offset))
            return 0;
        __m128 scales = _mm_setr_ps(scale, slope_scale, scale, slope_scale);
        __m128 offsets = _mm_setr_ps(offset, slope_offset, offset, slope_offset);
        __m128i codes = kind == SHORT_DATA
            ? _mm_cvtepu16_epi32(_mm_cvtsi64_si128((long long)read_u64(key)))
            : _mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)read_u32(key)));
        __m128 floats = _mm_cvtepi32_ps(codes);
        values = _mm_fmadd_ps(floats, scales, offsets);
        if (!fused_lanes_ok(values, floats, scales, offsets, 15))
            return 0;
    }

    float value = _mm_cvtss_f32(values);
    float slope = _mm_cvtss_f32(_mm_shuffle_ps(values, values, _MM_SHUFFLE(1, 1, 1, 1)));
    float next = _mm_cvtss_f32(_mm_movehl_ps(values, values));
    float next_slope = _mm_cvtss_f32(_mm_shuffle_ps(values, values, _MM_SHUFFLE(3, 3, 3, 3)));
    float difference = next - value;
    float sum = slope + next_slope;
    float double_slope = fused(slope, 2.0f, next_slope);
    if (!acceptable_lanes(_mm_setr_ps(difference, sum, double_slope, 0.0f)) ||
        (magnitude(double_slope) == 0 && (double)slope * 2.0 != -(double)next_slope))
        return 0;

    __m128 factors = _mm_setr_ps(1.0f, length, length, length);
    __m128 slopes = _mm_setr_ps(value, slope, double_slope, sum);
    __m128 products = _mm_mul_ps(factors, slopes);
    __asm__("" : "+x"(products));
    if (!acceptable_lanes(products))
        return 0;
    __m128i zero_products = _mm_cmpeq_epi32(lane_magnitudes(products), _mm_setzero_si128());
    __m128i zero_slopes = _mm_cmpeq_epi32(lane_magnitudes(slopes), _mm_setzero_si128());
    if (!_mm_testc_si128(zero_slopes, zero_products) && length != 0.0f)
        return 0;

    __m128 addends = _mm_xor_ps(products, _mm_setr_ps(0.0f, 0.0f, -0.0f, 0.0f));
    __m128 differences = _mm_set1_ps(difference);
    __m128 constants = _mm_setr_ps(0.0f, 0.0f, 3.0f, -2.0f);
    __m128 coefficients = _mm_fmadd_ps(differences, constants, addends);
    if (!fused_lanes_ok(coefficients, differences, constants, addends, 12))
        return 0;
    coefficients = _mm_blend_ps(products, coefficients, 12);
    _mm_storeu_ps((float *)(void *)((uint8_t *)record + 12), coefficients);
    record->valid = 1;
    return 1;
}

static KERNEL_HELPER int load_cubic(Reads *reads, const uint8_t *curve, int nk, int kind,
                                    float length, Record *record, float *last_value)
{
    int index = record->index;
    if (index < 0 || index >= nk)
        return 0;

    int width = 4 >> kind;
    int stride = 2 * width;
    int head = kind != FLOAT_DATA ? 8 : 0;
    const uint8_t *keys = read_range(reads, read_u64(curve + 8), head + nk * stride);
    if (!keys)
        return 0;
    const uint8_t *key = keys + head + index * stride;
    float scale = 0.0f, offset = 0.0f;
    if (kind != FLOAT_DATA) {
        scale = read_float(curve + 0x24);
        offset = read_float(curve + 0x28);
        if (!acceptable(scale) || !acceptable(offset))
            return 0;
    }

    if (index != nk - 1)
        return build_cubic(key, keys, kind, scale, offset, length, record);

    return decode_key(key, kind, scale, offset, last_value);
}

static inline __attribute__((always_inline)) int evaluate_basic(Reads *reads, const uint8_t *curve, int nk, int kind,
                                                                 int step, float frame, int checked_bounds,
                                                                 const Record *fields, Record *record, float *value)
{
    float g, h;
    if (fields->valid) {
        g = fields->coefficient[0];
        if (step) {
            if (!acceptable(g))
                return 0;
            *value = g;
            return 1;
        }
        h = fields->coefficient[1];
        if (!acceptable_lanes(_mm_setr_ps(g, h, 0.0f, 0.0f)))
            return 0;
    } else {
        int index = record->index;
        if ((unsigned)index >= (unsigned)nk)
            return 0;
        int width = 4 >> kind;
        const uint8_t *keys = read_range(reads, read_u64(curve + 8), nk * width);
        if (!keys)
            return 0;
        const uint8_t *key = keys + index * width;
        float scale = 0.0f, offset = 0.0f;
        if (kind != FLOAT_DATA) {
            scale = read_float(curve + 0x24);
            offset = read_float(curve + 0x28);
            if (!acceptable(scale) || !acceptable(offset))
                return 0;
        }
        if (step || index == nk - 1) {
            if (!decode_key(key, kind, scale, offset, &g))
                return 0;
            if (step) {
                record->coefficient[0] = g;
                record->valid = 1;
            }
            *value = g;
            return 1;
        }
        if (kind == FLOAT_DATA) {
            __m128 pair = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i_u *)(const void *)key));
            __m128 next = _mm_movehdup_ps(pair);
            __m128 difference = _mm_sub_ss(next, pair);
            if (!acceptable_lanes(_mm_movelh_ps(pair, difference)))
                return 0;
            g = _mm_cvtss_f32(pair);
            h = _mm_cvtss_f32(difference);
        } else {
            float next;
            if (!decode_key(key, kind, scale, offset, &g) ||
                !decode_key(key + width, kind, scale, offset, &next))
                return 0;
            h = next - g;
            if (!acceptable(h))
                return 0;
        }
        record->coefficient[0] = g;
        record->coefficient[1] = h;
        record->valid = 1;
    }

    if (!checked_bounds && (!acceptable(fields->first) || !acceptable(fields->limit)))
        return 0;
    float distance = frame - fields->first;
    float product = multiply(h, distance);
    float length = fields->limit - fields->first;
    float change = product / length;
    if (!acceptable_lanes(_mm_setr_ps(distance, product, length, change)) ||
        (magnitude(product) == 0 &&
         (magnitude(length) == 0 || (magnitude(h) != 0 && magnitude(distance) != 0))) ||
        (magnitude(change) == 0 && magnitude(product) != 0))
        return 0;
    *value = g + change;
    return acceptable(*value);
}

static inline int evaluate_cubic(Reads *reads, const uint8_t *curve, int nk, int kind,
                                 float frame, int checked_bounds, const Record *fields, Record *record, float *value)
{
    if (!checked_bounds && (!acceptable(fields->first) || !acceptable(fields->limit)))
        return 0;
    float length = fields->limit - fields->first;
    if (!acceptable(length))
        return 0;
    int was_valid = fields->valid;
    if (!was_valid) {
        if (!load_cubic(reads, curve, nk, kind, length, record, value))
            return 0;
        if (!record->valid)
            return 1;
        fields = record;
    }
    __m128 coefficients = _mm_loadu_ps((const float *)(const void *)((const uint8_t *)fields + 12));
    if (was_valid && !acceptable_lanes(coefficients))
        return 0;
    float distance = frame - fields->first;
    if (!acceptable(distance) || length == 0.0f)
        return 0;
    float t = distance / length;
    if (!quotient_ok(t, distance))
        return 0;
    __m128 odd = _mm_movehdup_ps(coefficients), even = _mm_moveldup_ps(coefficients);
    __m128 times = _mm_set1_ps(t);
    __m128 terms = _mm_fmadd_ps(odd, times, even);
    if (!fused_lanes_ok(terms, odd, times, even, 5))
        return 0;
    float b = _mm_cvtss_f32(_mm_movehl_ps(terms, terms));
    float c = _mm_cvtss_f32(terms);
    float product = multiply(t, b);
    if (!product_ok(product, t, b))
        return 0;
    *value = fused(product, t, c);
    return fused_ok(*value, product, t, c);
}

static inline int evaluate(Reads *reads, const uint8_t *curve, unsigned flags, unsigned type,
                           int nk, float frame, int checked_bounds, const Record *fields, Record *record, float *value)
{
    if (type == 2)
        return evaluate_basic(reads, curve, nk, FLOAT_DATA, 0, frame, checked_bounds, fields, record, value);
    unsigned table_slot = type == 3 ? STEP_TABLE : type + CUBIC_TABLE;
    int dispatch = lookup(reads, table_slot, (flags >> 2) & 3);
    if (dispatch < 0)
        return 0;
    int kind = dispatch & 3;
    if (dispatch < 4)
        return evaluate_cubic(reads, curve, nk, kind, frame, checked_bounds, fields, record, value);
    if (dispatch < 8)
        return evaluate_basic(reads, curve, nk, kind, 0, frame, checked_bounds, fields, record, value);
    return evaluate_basic(reads, curve, nk, kind, 1, frame, checked_bounds, fields, record, value);
}

static KERNEL_HELPER int evaluate_bone(AnimMem mem, const AnimCurveLib *lib,
                                      uint64_t anim, uint64_t result, uint64_t cache,
                                      float frame, AnimCurvesPlan *plan)
{
    const uint8_t *count = mem(anim + 0x2e, 1);
    if (!count)
        return 0;
    unsigned n = *count;
    if (!n) {
        plan->n = 0;
        return 1;
    }
    const uint8_t *pointer = mem(anim + 8, 8);
    if (!pointer)
        return 0;
    uint64_t curve_address = read_u64(pointer);
    const uint8_t *curves = mem(curve_address, 48 * n);
    if (!curves)
        return 0;
    const uint8_t *records = mem(cache, 32 * n);
    if (!records || (curves[0x10] & 128) || !acceptable(frame))
        return 0;

    uint32_t low = UINT32_MAX, high = 0;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t off = read_u32(curves + 48 * i + 0x14);
        if (off < low)
            low = off;
        if (off > high)
            high = off;
        plan->off[i] = off;
    }
    Reads reads = {
        .mem = mem, .lib = lib,
        .cache_first = cache, .cache_limit = cache + 32 * n,
        .result_first = result + low, .result_limit = result + (uint64_t)high + 4
    };
    reads.write_first = cache < reads.result_first ? cache : reads.result_first;
    reads.write_limit = reads.cache_limit > reads.result_limit ? reads.cache_limit : reads.result_limit;
    if ((reads.result_first < reads.cache_limit && cache < reads.result_limit) ||
        read_conflicts(&reads, anim + 0x2e, 1) || read_conflicts(&reads, anim + 8, 8) ||
        read_conflicts(&reads, curve_address, 48 * n))
        reads.read_flags = OVERLAP;

    for (unsigned i = 0; i < n; ++i) {
        const uint8_t *curve = curves + 48 * i;
        unsigned flags = read_u16(curve + 0x10);
        unsigned type = (flags >> 4) & 15;
        if (!(flags & 0x4000) || type > 3)
            return 0;
        const uint8_t *before = records + 32 * i;
        Record *record = (Record *)(void *)plan->rec[i];
        __m128i old_lo = _mm_loadu_si128((const __m128i_u *)(const void *)before);
        __m128i old_hi = _mm_loadu_si128((const __m128i_u *)(const void *)(before + 16));
        _mm_storeu_si128((__m128i_u *)(void *)plan->rec[i], old_lo);
        _mm_storeu_si128((__m128i_u *)(void *)(plan->rec[i] + 16), old_hi);
        __m128 span = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i_u *)(const void *)(curve + 0x18)));
        float start = _mm_cvtss_f32(span), end = _mm_cvtss_f32(_mm_movehdup_ps(span));
        int bounds_ok = acceptable_lanes(_mm_movelh_ps(span, _mm_castsi128_ps(old_lo)));
        const Record *original = (const Record *)(const void *)before;
        if (!bounds_ok && (!acceptable(start) || !acceptable(end) || !acceptable(original->limit)))
            return 0;
        float wrapped = frame, acc = 0.0f;
        int after = frame > end;
        if ((after || frame < start) && !wrap_frame(curve, flags, frame, start, end, after, &wrapped, &acc))
            return 0;

        int current = 0;
        if (original->limit > wrapped) {
            if (!bounds_ok)
                return 0;
            current = wrapped >= original->first;
        }
        int may_change = !current || !original->valid;
        int nk = read_u16(curve + 0x12);
        if (!current) {
            int found = type == 2 ? find_baked_segment(wrapped, start, record)
                                  : find_segment(&reads, curve, flags, nk, wrapped, end, record);
            if (!found)
                return 0;
        }
        float value;
        const Record *fields = may_change ? record : original;
        if (!evaluate(&reads, curve, flags, type, nk, wrapped, bounds_ok || type == 2, fields, record, &value))
            return 0;
        float final_value = value + acc;
        if (acc != 0.0f && !acceptable(final_value))
            return 0;

        int changed = 0;
        if (may_change) {
            const uint8_t *bytes = (const uint8_t *)record;
            __m128i old_lo = _mm_loadu_si128((const __m128i_u *)(const void *)before);
            __m128i old_hi = _mm_loadu_si128((const __m128i_u *)(const void *)(before + 16));
            __m128i new_lo = _mm_loadu_si128((const __m128i_u *)(const void *)bytes);
            __m128i new_hi = _mm_loadu_si128((const __m128i_u *)(const void *)(bytes + 16));
            __m128i difference = _mm_or_si128(_mm_xor_si128(old_lo, new_lo), _mm_xor_si128(old_hi, new_hi));
            changed = !_mm_testz_si128(difference, difference);
        }
        plan->changed[i] = changed;
        plan->val[i] = final_value;
    }
    if (!mem(reads.result_first, (uint64_t)high - low + 4) || (reads.read_flags & OVERLAP))
        return 0;
    plan->n = n;
    return 1;
}

#endif

int anim_bone_curves(AnimMem mem, const AnimCurveLib *lib, uint64_t anim, uint64_t result, uint64_t cache,
                     float frame, AnimCurvesPlan *plan)
{
#if defined(__SSE4_1__) && defined(__FMA__)
    unsigned host_control = _mm_getcsr();
    int done = evaluate_bone(mem, lib, anim, result, cache, frame, plan);
    _mm_setcsr(host_control);
    return done;
#else
    (void)mem;
    (void)lib;
    (void)anim;
    (void)result;
    (void)cache;
    (void)frame;
    (void)plan;
    return 0;
#endif
}
