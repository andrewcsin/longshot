#include "anim_curves.h"

#if defined(__SSE4_1__) && defined(__FMA__)

#include <immintrin.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    float first, next;
    int32_t index;
    float value[4];
    uint8_t valid;
    uint8_t tail[3];
} Record;

_Static_assert(sizeof(Record) == 32, "cache record size");

enum {
    SEARCH, CUBIC, LINEAR, STEP, TABLE_COUNT
};

enum {
    FRAME_F32 = 1, FRAME_S16, FRAME_U8,
    CUBIC_F32, CUBIC_U16, CUBIC_U8,
    LINEAR_F32, LINEAR_U16, LINEAR_U8,
    STEP_F32, STEP_U16, STEP_U8
};

enum { READ_LIMIT = 526 };

typedef struct {
    uint64_t begin, end;
} Range;

typedef struct {
    AnimMem mem;
    const AnimCurveLib *lib;
    unsigned used, table_known;
    uint64_t table_base[TABLE_COUNT];
    uint8_t function[TABLE_COUNT][7];
    Range reads[READ_LIMIT];
} Call;

static inline uint16_t load_u16(const void *ptr)
{
    uint16_t value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

static inline uint32_t load_u32(const void *ptr)
{
    uint32_t value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

static inline uint64_t load_u64(const void *ptr)
{
    uint64_t value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

static inline float load_float(const void *ptr)
{
    float value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

static inline uint32_t magnitude(float x)
{
    return load_u32(&x) & UINT32_C(0x7fffffff);
}

static inline int32_t classify(float x)
{
    // Drop the sign and fold infinities and tiny values into the bottom of the signed range.
    return (int32_t)(2 * load_u32(&x) + UINT32_C(0x81000000));
}

enum { ZERO_CLASS = INT32_MIN + 0x01000000, MIN_ACCEPTED_CLASS = INT32_MIN + 0x03000000 };

static inline unsigned acceptable(float x)
{
    int32_t kind = classify(x);
    return (kind == ZERO_CLASS) | (kind >= MIN_ACCEPTED_CLASS);
}

static inline float rounded_product(float a, float b)
{
    float product;
    // Keep the rounding barrier even when the build enables contraction.
    __asm__("vmulss %2, %1, %0" : "=x"(product) : "x"(a), "x"(b));
    return product;
}

static inline unsigned product_ok(float value, float a, float b)
{
    int32_t kind = classify(value);
    if (kind >= MIN_ACCEPTED_CLASS)
        return true;
    return kind == ZERO_CLASS && (magnitude(a) == 0 || magnitude(b) == 0);
}

static inline bool quotient_ok(float value, float numerator)
{
    int32_t kind = classify(value);
    return kind >= MIN_ACCEPTED_CLASS || (kind == ZERO_CLASS && magnitude(numerator) == 0);
}

static inline float fused(float a, float b, float c)
{
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
}

static inline bool fused_ok(float value, float a, float b, float c)
{
    int32_t kind = classify(value);
    if (kind == ZERO_CLASS)
        return (double)a * (double)b == -(double)c;
    return kind >= MIN_ACCEPTED_CLASS;
}

static inline bool fits_i32(float x)
{
    return magnitude(x) < UINT32_C(0x4f000000);
}

static inline const uint8_t *read_range(Call *call, uint64_t addr, uint64_t size)
{
    if (call->used == READ_LIMIT)
        return NULL;
    const uint8_t *data = call->mem(addr, size);
    if (data)
        call->reads[call->used++] = (Range){addr, addr + size};
    return data;
}

static inline unsigned overlaps(Range a, Range b)
{
    return (a.begin < b.end) & (b.begin < a.end);
}

static unsigned resolve_function(Call *call, unsigned table, unsigned entry)
{
    unsigned mask = 1u << table;
    if (!(call->table_known & mask)) {
        const uint8_t *word = read_range(call, load_u64((const uint8_t *)call->lib + 8 * table), 8);
        if (!word)
            return 0;
        call->table_base[table] = load_u64(word);
        call->table_known |= mask;
    }

    const uint8_t *entry_word = read_range(call, call->table_base[table] + 16 * entry, 8);
    if (!entry_word)
        return 0;
    uint64_t word = load_u64(entry_word);
    const uint8_t *ids = (const uint8_t *)call->lib + 4 * sizeof(uint64_t);
    unsigned first = table == SEARCH ? FRAME_F32 : CUBIC_F32;
    unsigned last = table == SEARCH ? FRAME_U8 : STEP_U8;
    for (unsigned id = first; id <= last; ++id) {
        if (word == load_u64(ids + (id - 1) * sizeof(uint64_t))) {
            call->function[table][entry] = (uint8_t)id;
            return id;
        }
    }
    return 0;
}

static inline unsigned lookup(Call *call, unsigned table, unsigned entry)
{
    unsigned id = call->function[table][entry];
    return id ? id : resolve_function(call, table, entry);
}

static bool wrap_outside(const uint8_t *curve, unsigned flags, float frame, float start, float end,
                         bool after, float *wrapped, float *accum)
{
    float length = end - start;
    float distance = after ? frame - start : start - frame;
    if (!(acceptable(length) & acceptable(distance)) || magnitude(length) == 0)
        return false;
    float quotient = distance / length;
    if (!quotient_ok(quotient, distance) || !fits_i32(quotient))
        return false;
    int32_t period = (int32_t)quotient;
    float period_float = (float)period;
    float rem = fused(-length, period_float, distance);
    if (!fused_ok(rem, -length, period_float, distance))
        return false;

    unsigned mode = (flags >> (after ? 12 : 8)) & 3;
    if (mode == 0) {
        *wrapped = after ? end : start;
        return true;
    }
    if (mode == 2) {
        float forward = start + rem;
        float backward = end - rem;
        *wrapped = period & 1 ? backward : forward;
        return acceptable(forward) & acceptable(backward);
    }

    float delta = 0.0f;
    if (mode == 3) {
        delta = load_float(curve + 0x2c);
        if (!acceptable(delta))
            return false;
    }
    *wrapped = after ? start + rem : end - rem;
    if (!acceptable(*wrapped))
        return false;
    if (mode == 3) {
        float turns = after ? period_float : (float)(-period - 1);
        float change = rounded_product(delta, turns);
        if (!product_ok(change, delta, turns))
            return false;
        *accum = change + 0.0f;
        return acceptable(*accum);
    }
    return true;
}

static inline bool set_unit_segment(Record *r, int index, float first)
{
    r->index = index;
    r->valid = 0;
    r->first = first;
    r->next = first + 1.0f;
    return acceptable(r->next);
}

static inline int frame_code(const uint8_t *frames, int i, bool short_frames)
{
    return short_frames ? (int16_t)load_u16(frames + 2 * i) : frames[i];
}

static inline float code_frame(int code, bool short_frames)
{
    return short_frames ? rounded_product((float)code, 0x1p-5f) : (float)code;
}

static inline bool frame_le(int a, int b, bool short_frames)
{
    return short_frames ? a <= b : (uint32_t)a <= (uint32_t)b;
}

static inline bool search_integer(const uint8_t *frames, int nk, float fw, float end,
                                  Record *r, bool short_frames)
{
    if (!nk)
        return false;
    float x = short_frames ? rounded_product(fw, 32.0f) : fw;
    // Scaling an accepted frame by 32 can only fail the check by overflowing.
    if (!fits_i32(x))
        return false;
    int w = _mm_cvttss_si32(_mm_floor_ss(_mm_setzero_ps(), _mm_set_ss(x)));
    int last = nk - 1;
    int last_code = frame_code(frames, last, short_frames);
    if (frame_le(last_code, w, short_frames))
        return set_unit_segment(r, last, code_frame(last_code, short_frames));

    if (r->valid == 1) {
        int i = r->index;
        if ((unsigned)i > (unsigned)nk)
            return false;
        int code = frame_code(frames, i, short_frames);
        if (code == w || !frame_le(code, w, short_frames)) {
            if (i > 0) {
                int previous = frame_code(frames, i - 1, short_frames);
                if (frame_le(previous, w, short_frames)) {
                    r->next = r->first;
                    r->first = code_frame(previous, short_frames);
                    r->index = i - 1;
                    r->valid = 0;
                    return true;
                }
            }
        } else if (i < last) {
            int following = frame_code(frames, i + 2, short_frames);
            if (!frame_le(following, w, short_frames)) {
                r->first = r->next;
                r->next = code_frame(following, short_frames);
                r->index = i + 1;
                r->valid = 0;
                return true;
            }
        }
    }

    int first = frame_code(frames, 0, short_frames);
    int numerator = (int32_t)(((uint32_t)w - (uint32_t)first) * (uint32_t)nk);
    int denominator = last_code - first;
    int i = 0;
    if (denominator)
        i = numerator == INT32_MIN && denominator == -1 ? INT32_MIN : numerator / denominator;
    if (i >= nk)
        return set_unit_segment(r, last, end);
    if (i < 0)
        return false;

    int code = frame_code(frames, i, short_frames);
    if (frame_le(code, w, short_frames)) {
        while (i < last) {
            int following = frame_code(frames, i + 1, short_frames);
            if (!frame_le(following, w, short_frames))
                break;
            ++i;
            code = following;
        }
    } else {
        do {
            if (!i)
                return false;
            code = frame_code(frames, --i, short_frames);
        } while (!frame_le(code, w, short_frames));
    }
    r->index = i;
    r->valid = 0;
    r->first = code_frame(code, short_frames);
    r->next = code_frame(frame_code(frames, i + 1, short_frames), short_frames);
    return true;
}

static bool search_float(const uint8_t *frames, int nk, float fw, float end, Record *r)
{
    if (!nk)
        return false;
    int last = nk - 1;
    float last_frame = load_float(frames + 4 * last);
    if (!acceptable(last_frame))
        return false;
    if (fw >= last_frame)
        return set_unit_segment(r, last, last_frame);
    float first_frame = load_float(frames);
    if (!acceptable(first_frame))
        return false;

    if (r->valid == 1) {
        int i = r->index;
        if ((unsigned)i > (unsigned)nk)
            return false;
        float current = load_float(frames + 4 * i);
        if (!acceptable(current))
            return false;
        if (current >= fw) {
            if (i > 0) {
                float previous = load_float(frames + 4 * (i - 1));
                if (!acceptable(previous))
                    return false;
                if (fw >= previous) {
                    r->next = r->first;
                    r->first = previous;
                    r->index = i - 1;
                    r->valid = 0;
                    return true;
                }
            }
        } else if (i < last) {
            float following = load_float(frames + 4 * (i + 2));
            if (!acceptable(following))
                return false;
            if (following > fw) {
                r->first = r->next;
                r->next = following;
                r->index = i + 1;
                r->valid = 0;
                return true;
            }
        }
    }

    float distance = fw - first_frame;
    float length = last_frame - first_frame;
    float count = (float)nk;
    float numerator = rounded_product(distance, count);
    if (!(acceptable(distance) & acceptable(length) & product_ok(numerator, distance, count)) ||
        magnitude(length) == 0)
        return false;
    float estimate = numerator / length;
    if (!quotient_ok(estimate, numerator) || !fits_i32(estimate))
        return false;
    int i = (int32_t)estimate;
    if (i >= nk)
        return set_unit_segment(r, last, end);
    if (i < 0)
        return false;

    float current = load_float(frames + 4 * i);
    if (!acceptable(current))
        return false;
    float following;
    if (fw >= current) {
        for (;;) {
            if (i == last)
                return false;
            following = load_float(frames + 4 * (i + 1));
            if (!acceptable(following))
                return false;
            if (following > fw)
                break;
            ++i;
            current = following;
        }
    } else {
        do {
            if (!i)
                return false;
            following = current;
            current = load_float(frames + 4 * --i);
            if (!acceptable(current))
                return false;
        } while (fw < current);
    }
    r->index = i;
    r->valid = 0;
    r->first = current;
    r->next = following;
    return true;
}

static inline bool move_one_key(Record *r, float fw, float start)
{
    float distance = fw - start;
    if (!acceptable(distance) || !fits_i32(distance))
        return false;
    int index = (int32_t)distance;
    float first = start + (float)index;
    return acceptable(first) && set_unit_segment(r, index, first);
}

static bool move_segment(Call *call, const uint8_t *curve, unsigned flags, int nk,
                         float fw, float end, Record *r)
{
    unsigned entry = (flags & 3) + 3 * ((flags >> 10) & 1);
    unsigned search = lookup(call, SEARCH, entry);
    if (!search)
        return false;
    const uint8_t *frames = read_range(call, load_u64(curve), (uint64_t)(nk + 1) << (FRAME_U8 - search));
    if (!frames)
        return false;
    if (search == FRAME_F32)
        return search_float(frames, nk, fw, end, r);
    if (search == FRAME_S16)
        return search_integer(frames, nk, fw, end, r, true);
    return search_integer(frames, nk, fw, end, r, false);
}

static inline bool decode_key(const uint8_t *ptr, unsigned width, float scale, float offset, float *value)
{
    if (width == 4) {
        *value = load_float(ptr);
        return acceptable(*value);
    }
    float code = (float)(width == 2 ? load_u16(ptr) : *ptr);
    *value = fused(code, scale, offset);
    return fused_ok(*value, code, scale, offset);
}

static inline __attribute__((always_inline)) bool fill_segment(Call *call, const uint8_t *curve,
                                                               unsigned eval, int nk, float length,
                                                               Record *r, float *value, bool *last_key)
{
    int i = r->index;
    if (i < 0 || i >= nk)
        return false;
    bool cubic = eval <= CUBIC_U8;
    bool step = eval >= STEP_F32;
    unsigned format = cubic ? eval - CUBIC_F32 : step ? eval - STEP_F32 : eval - LINEAR_F32;
    unsigned width = 4u >> format;
    unsigned stride = cubic ? 2 * width : width;
    unsigned head = cubic && format ? 8 : 0;
    const uint8_t *keys = read_range(call, load_u64(curve + 8), head + (uint64_t)stride * nk);
    if (!keys)
        return false;
    const uint8_t *key = keys + head + stride * i;

    float scale = 0.0f;
    float offset = 0.0f;
    if (format) {
        scale = load_float(curve + 0x24);
        offset = load_float(curve + 0x28);
        if (!(acceptable(scale) & acceptable(offset)))
            return false;
    }
    float val0;
    if (!decode_key(key, width, scale, offset, &val0))
        return false;
    *value = val0;
    if (step) {
        r->value[0] = val0;
        r->valid = 1;
        return true;
    }
    if (i == nk - 1) {
        *last_key = true;
        return true;
    }

    float slope_scale = 0.0f;
    float slope_offset = 0.0f;
    if (head) {
        slope_scale = load_float(keys);
        slope_offset = load_float(keys + 4);
        if (!(acceptable(slope_scale) & acceptable(slope_offset)))
            return false;
    }
    float slope0, val1, slope1;
    if ((cubic && !decode_key(key + width, width, slope_scale, slope_offset, &slope0)) ||
        !decode_key(key + stride, width, scale, offset, &val1) ||
        (cubic && !decode_key(key + stride + width, width, slope_scale, slope_offset, &slope1)))
        return false;

    float difference = val1 - val0;
    if (!acceptable(difference))
        return false;
    r->value[0] = val0;
    r->valid = 1;
    if (cubic) {
        float slope_sum = slope0 + slope1;
        float twice_plus = fused(slope0, 2.0f, slope1);
        float sum_span = rounded_product(length, slope_sum);
        float twice_span = rounded_product(length, twice_plus);
        float first_term = rounded_product(length, slope0);
        if (!(acceptable(slope_sum) & product_ok(sum_span, length, slope_sum) &
              product_ok(twice_span, length, twice_plus) & product_ok(first_term, length, slope0)) ||
            !fused_ok(twice_plus, slope0, 2.0f, slope1))
            return false;
        float third_term = fused(difference, -2.0f, sum_span);
        float second_term = fused(difference, 3.0f, -twice_span);
        if (!fused_ok(third_term, difference, -2.0f, sum_span) ||
            !fused_ok(second_term, difference, 3.0f, -twice_span))
            return false;
        r->value[1] = first_term;
        r->value[2] = second_term;
        r->value[3] = third_term;
    } else {
        r->value[1] = difference;
    }
    return true;
}

static __attribute__((noinline)) bool fill_dispatched_segment(Call *call, const uint8_t *curve, unsigned eval,
                                                              int nk, float length, Record *r,
                                                              float *value, bool *last_key)
{
    return fill_segment(call, curve, eval, nk, length, r, value, last_key);
}

static inline bool evaluate_cubic(const Record *r, float length, float fw, float *value)
{
    float distance = fw - r->first;
    if (!acceptable(distance) || magnitude(length) == 0)
        return false;
    float t = distance / length;
    if (!quotient_ok(t, distance))
        return false;
    float b = fused(r->value[3], t, r->value[2]);
    float c = fused(r->value[1], t, r->value[0]);
    float tb = rounded_product(t, b);
    if (!fused_ok(b, r->value[3], t, r->value[2]) || !fused_ok(c, r->value[1], t, r->value[0]) ||
        !product_ok(tb, t, b))
        return false;
    *value = fused(tb, t, c);
    return fused_ok(*value, tb, t, c);
}

static inline bool evaluate_linear(const Record *r, bool current, float fw, float *value)
{
    if (!current && !(acceptable(r->first) & acceptable(r->next)))
        return false;
    float distance = fw - r->first;
    float length = r->next - r->first;
    float h = r->value[1];
    float product = rounded_product(h, distance);
    if (!(acceptable(distance) & acceptable(length) & product_ok(product, h, distance)) ||
        magnitude(length) == 0)
        return false;
    float quotient = product / length;
    if (!quotient_ok(quotient, product))
        return false;
    *value = r->value[0] + quotient;
    return acceptable(*value);
}

static inline bool eval_curve(Call *call, const uint8_t *curve, unsigned flags, float frame,
                              Record *r, float *out, bool *touched)
{
    unsigned type = (flags >> 4) & 15;
    if (type > 3)
        return false;
    float start = load_float(curve + 0x18);
    float end = load_float(curve + 0x1c);
    if (!(acceptable(start) & acceptable(end)))
        return false;
    float fw = frame, acc = 0.0f;
    bool after = frame > end;
    if ((after || frame < start) && !wrap_outside(curve, flags, frame, start, end, after, &fw, &acc))
        return false;
    if (!acceptable(r->next))
        return false;

    bool current = false;
    if (r->next > fw) {
        if (!acceptable(r->first))
            return false;
        current = fw >= r->first;
    }
    int nk = load_u16(curve + 0x12);
    if (!current) {
        if (type == 2 ? !move_one_key(r, fw, start) : !move_segment(call, curve, flags, nk, fw, end, r))
            return false;
    }

    unsigned eval = LINEAR_F32;
    if (type != 2) {
        unsigned table = type == 0 ? CUBIC : type == 1 ? LINEAR : STEP;
        eval = lookup(call, table, (flags >> 2) & 3);
        if (!eval)
            return false;
    }

    bool cubic = eval <= CUBIC_U8;
    bool step = eval >= STEP_F32;
    float length = 0.0f;
    if (cubic) {
        if (!current && !(acceptable(r->first) & acceptable(r->next)))
            return false;
        length = r->next - r->first;
        if (!acceptable(length))
            return false;
    }
    float value;
    bool last_key = false;
    *touched = !current || !r->valid;
    if (r->valid) {
        value = r->value[0];
        if (!acceptable(value))
            return false;
        if (!step && !acceptable(r->value[1]))
            return false;
        if (cubic && !(acceptable(r->value[2]) & acceptable(r->value[3])))
            return false;
    } else {
        // One-key-per-frame curves go directly to the float linear evaluator.
        if (eval == LINEAR_F32) {
            if (!fill_segment(call, curve, LINEAR_F32, nk, 0.0f, r, &value, &last_key))
                return false;
        } else if (!fill_dispatched_segment(call, curve, eval, nk, length, r, &value, &last_key)) {
            return false;
        }
    }

    if (!last_key && !step) {
        if (cubic ? !evaluate_cubic(r, length, fw, &value) : !evaluate_linear(r, current, fw, &value))
            return false;
    }
    *out = value + acc;
    return acceptable(*out);
}

static inline bool store_record(uint8_t *dst, const uint8_t *before, const Record *r, bool touched)
{
#ifdef __AVX2__
    __m256i updated = _mm256_loadu_si256((const __m256i_u *)r);
    _mm256_storeu_si256((__m256i_u *)dst, updated);
    if (!touched)
        return false;
    __m256i original = _mm256_loadu_si256((const __m256i_u *)before);
    __m256i diff = _mm256_xor_si256(updated, original);
    return !_mm256_testz_si256(diff, diff);
#else
    memcpy(dst, r, sizeof(*r));
    return touched && memcmp(r, before, sizeof(*r)) != 0;
#endif
}

static __attribute__((noinline)) int evaluate_bone(AnimMem mem, const AnimCurveLib *lib, uint64_t anim,
                                                  uint64_t result, uint64_t cache, float frame,
                                                  AnimCurvesPlan *plan)
{
    const uint8_t *count = mem(anim + 0x2e, 1);
    if (!count)
        return 0;
    unsigned n = *count;
    if (!n) {
        plan->n = 0;
        return 1;
    }

    const uint8_t *curve_word = mem(anim + 8, 8);
    if (!curve_word)
        return 0;
    uint64_t curve_addr = load_u64(curve_word);
    const uint8_t *curves = mem(curve_addr, 48 * n);
    if (!curves)
        return 0;
    const uint8_t *records = mem(cache, 32 * n);
    if (!records || (curves[0x10] & 0x80) || !acceptable(frame))
        return 0;

    Call call;
    call.mem = mem;
    call.lib = lib;
    call.table_known = 0;
    memset(call.function, 0, sizeof(call.function));
    call.used = 3;
    call.reads[0] = (Range){anim + 0x2e, anim + 0x2f};
    call.reads[1] = (Range){anim + 8, anim + 16};
    call.reads[2] = (Range){curve_addr, curve_addr + 48 * n};

    uint32_t min_offset = UINT32_MAX;
    uint32_t max_offset = 0;
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t *curve = curves + 48 * i;
        unsigned flags = load_u16(curve + 0x10);
        if (!(flags & 0x4000))
            return 0;
        const uint8_t *record = records + 32 * i;
        Record r;
        memcpy(&r, record, sizeof(r));
        bool touched;
        if (!eval_curve(&call, curve, flags, frame, &r, &plan->val[i], &touched))
            return 0;
        plan->changed[i] = store_record(plan->rec[i], record, &r, touched);
        uint32_t offset = load_u32(curve + 0x14);
        plan->off[i] = offset;
        min_offset = offset < min_offset ? offset : min_offset;
        max_offset = offset > max_offset ? offset : max_offset;
    }

    uint64_t result_begin = result + min_offset;
    uint64_t result_size = (uint64_t)max_offset + 4 - min_offset;
    Range result_range = {result_begin, result_begin + result_size};
    Range cache_range = {cache, cache + 32 * n};
    if (!mem(result_begin, result_size) || overlaps(result_range, cache_range))
        return 0;
    uint64_t min_begin = result_begin < cache ? result_begin : cache;
    uint64_t max_end = result_range.end > cache_range.end ? result_range.end : cache_range.end;
    for (unsigned i = 0; i < call.used; ++i) {
        Range read = call.reads[i];
        if (read.begin < max_end && min_begin < read.end &&
            (overlaps(read, result_range) | overlaps(read, cache_range)))
            return 0;
    }
    plan->n = n;
    return 1;
}

int anim_bone_curves(AnimMem mem, const AnimCurveLib *lib, uint64_t anim, uint64_t result, uint64_t cache,
                     float frame, AnimCurvesPlan *plan)
{
    unsigned mxcsr = _mm_getcsr();
    int done = evaluate_bone(mem, lib, anim, result, cache, frame, plan);
    _mm_setcsr(mxcsr);
    return done;
}

#else

int anim_bone_curves(AnimMem mem, const AnimCurveLib *lib, uint64_t anim, uint64_t result, uint64_t cache,
                     float frame, AnimCurvesPlan *plan)
{
    (void)mem;
    (void)lib;
    (void)anim;
    (void)result;
    (void)cache;
    (void)frame;
    (void)plan;
    return 0;
}

#endif
