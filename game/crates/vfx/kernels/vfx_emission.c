#define EMISSION_FLOAT_HELPERS
#include "vfx_emission.h"
#include <immintrin.h>
#include <limits.h>
#include <math.h>

#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

/* Address the saved status in place, so enabling guest flushing never
   has to wait for a copy of MXCSR to travel through an integer register. */
static inline void save_status(unsigned *saved)
{
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile ("stmxcsr %0" : "=m" (*saved) : : "memory");
#else
    *saved = _mm_getcsr();
#endif
}

static inline void set_status(const unsigned *value)
{
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile ("ldmxcsr %0" : : "m" (*value) : "memory");
#else
    _mm_setcsr(*value);
#endif
}

static const unsigned flush_mode = 0x9fc0u;
/* Packet operations flush inputs via DAZ. Keep rounded tiny outputs until
   they are consumed, so a rounded smallest normal can be inspected. */
static const unsigned packet_mode = 0x1fc0u;

/* Guest storage is little-endian on both supported x86 targets. */
static inline uint32_t word(const void *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static inline uint64_t pointer_word(const void *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static inline int overlaps(uint64_t a, unsigned a_bytes, uint64_t b, unsigned b_bytes)
{
    /* A start in [a-(b_bytes-1), a+(a_bytes-1)] intersects a. */
    return b - a + (b_bytes - 1u) < a_bytes + b_bytes - 1u;
}

static inline int rounds_up_from_tiny(double exact)
{
    double magnitude = fabs(exact);
    return magnitude >= 0x1.fffffep-127 && magnitude < 0x1p-126;
}

/* With FZ a subnormal operand is signed zero and cannot produce the class. */
static inline int product_roundup(uint32_t rounded, uint32_t a, uint32_t b)
{
    if ((rounded & 0x7fffffffu) > 0x00800000u)
        return 0;
    if ((a & 0x7fffffffu) < 0x00800000u || (b & 0x7fffffffu) < 0x00800000u)
        return 0;
    return rounds_up_from_tiny((double)pa_f32(a) * (double)pa_f32(b));
}

static inline uint32_t count_product(uint32_t a, uint32_t b, int fz, int *roundup)
{
    uint32_t v = pa_mul(a, b, fz);
    if (fz && product_roundup(v, a, b))
        *roundup = 1;
    return v;
}

static inline uint32_t quotient(uint32_t a, uint32_t b, int fz, int *roundup)
{
    a = pa_in(a, fz);
    b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b))
        return pa_nan2(a, b);
    if ((pa_iszero(a) && pa_iszero(b)) || (pa_isinf(a) && pa_isinf(b)))
        return PA_DEFAULT_NAN;
    double q = (double)pa_f32(a) / (double)pa_f32(b);
    if (fz && fabs(q) < 0x1p-126) {
        if (fabs(q) >= 0x1.fffffep-127)
            *roundup = 1;
        return (a ^ b) & 0x80000000u;
    }
    return pa_u32((float)q);
}

static inline uint32_t floor_word(uint32_t a, int fz)
{
    a = pa_in(a, fz);
    return pa_isnan(a) ? a | 0x00400000u : pa_u32(floorf(pa_f32(a)));
}

static inline int32_t signed_count(uint32_t value)
{
    if (pa_isnan(value))
        return 0;
    float x = pa_f32(value);
    if (x >= 0x1p31f)
        return INT32_MAX;
    if (x <= -0x1p31f)
        return INT32_MIN;
    return (int32_t)x;
}

/* The operand comes from a multiplication, so any NaN is already quiet. */
static inline float round_away(float product)
{
#ifdef __SSE4_1__
    __m128 x = _mm_set_ss(product);
    __m128 sign_bit = _mm_set_ss(-0.0f);
    __m128 magnitude = _mm_andnot_ps(sign_bit, x);
    /* The largest float below 1/2 makes 0.5 round up to 1 and its
       predecessor stay below 1. Adding it to any magnitude >= 2^23
       rounds back to that magnitude, even for an odd integer. */
    __m128 biased = _mm_add_ss(magnitude, _mm_set_ss(0x1.fffffep-2f));
    __m128 integral = _mm_floor_ss(biased, biased);
    return _mm_cvtss_f32(_mm_or_ps(integral, _mm_and_ps(x, sign_bit)));
#else
    uint32_t value = pa_u32(product);
    uint32_t mag = value & 0x7fffffffu;
    if (mag < 0x3f800000u) {
        uint32_t rounded = mag >= 0x3f000000u ? 0x3f800000u : 0;
        return pa_f32((value & 0x80000000u) | rounded);
    }
    if (mag >= 0x4b000000u)
        return product;
    uint32_t spacing = 1u << (150u - (mag >> 23));
    return pa_f32((value + (spacing >> 1)) & ~(spacing - 1u));
#endif
}

static uint32_t accumulate(int periods, uint32_t weight, uint32_t unit, int fz, int *roundup)
{
    uint32_t first = pa_fma(0, weight, unit, fz);
    /* The fixed product and every subsequent nonzero sum have the same
       sign. Only the initial addition to zero can enter the tiny band. */
    if (fz && product_roundup(first, weight, unit))
        *roundup = 1;
    if (periods == 1)
        return first;
    /* A flushed tiny product, or a product of signed zeros, repeats from
       zero. An infinity or NaN also repeats after its initial processing. */
    if (pa_iszero(first) || pa_isinf(first) || pa_isnan(first))
        return pa_fma(first, weight, unit, fz);

    float w = pa_f32(pa_in(weight, fz));
    float u = pa_f32(pa_in(unit, fz));
    float sum = pa_f32(first);
    int left = periods - 1;
    while (left > 8) {
        uint32_t before = pa_u32(sum);
        sum = fmaf(w, u, sum);
        --left;
        uint32_t after = pa_u32(sum);
        if (after == before || pa_isinf(after))
            return after;
        /* Within one exponent the spacing is constant. Translation by
           a fixed product has a constant rounded stride, except that a
           halfway step starting on an odd significand lands on even. */
        if (((before ^ after) >> 23) == 0 && (!(before & 1u) || (after & 1u))) {
            uint32_t stride = after - before;
            uint32_t available = ((after | 0x007fffffu) - after) / stride;
            unsigned skip = available < (unsigned)left ? available : (unsigned)left;
            sum = pa_f32(after + skip * stride);
            left -= (int)skip;
        }
    }
    while (left-- > 0)
        sum = fmaf(w, u, sum);
    return pa_u32(sum);
}

static NOINLINE int count_pass(const EmissionCall *c, EmissionResult *r)
{
    const uint8_t *m = c->read(c->module + 0x58, 17);
    if (!m)
        return EMISSION_RANGE;
    unsigned first = !(m[16] & 1u);
    if (!c->writable(c->module + 0x60, 4) ||
        (first && !c->writable(c->module + 0x68, 1)))
        return EMISSION_STORE;

    int fz = c->fz;
    uint32_t interval = word(m + 4);
    int roundup = 0;
    int32_t periods = signed_count(quotient(word(m + 12), interval, fz, &roundup));
    if (periods > (int)EMISSION_MAX_PERIODS) {
        return EMISSION_LIMIT;
    }

    uint32_t increment = 0, carry = c->carry;
    uint32_t unit = count_product(c->rate, c->rate_multiplier, fz, &roundup);
    int partial_frame = first && pa_gt(c->step, interval, fz);
    if (periods > 0 && (fz || !partial_frame)) {
        uint32_t variation = quotient(word(m), pa_u32(-100.0f), fz, &roundup);
        uint32_t jitter = count_product(c->sample, variation, fz, &roundup);
        uint32_t weight = pa_add(jitter, pa_u32(1.0f), fz);
        increment = accumulate(partial_frame ? 1 : periods, weight, unit, fz, &roundup);
    }
    if (partial_frame) {
        uint32_t until = pa_add(c->step, c->clock, fz);
        if ((c->end_mode & 1u) && pa_gt(until, c->end, fz))
            until = c->end;
        uint32_t ratio = quotient(pa_sub(until, c->start, fz), interval, fz, &roundup);
        carry = pa_add(carry, pa_sub(ratio, floor_word(ratio, fz), fz), fz);
        uint32_t partial = count_product(unit, ratio, fz, &roundup);
        increment = !(c->end_mode & 1u) || pa_gt(partial, unit, fz) ? partial : unit;
    } else if (first && !pa_gt(increment, pa_u32(1.0f), fz)) {
        increment = pa_issnan(increment) ? increment | 0x00400000u : pa_u32(1.0f);
    }
    if (roundup)
        return EMISSION_FZ_ROUNDUP;
    uint32_t credit = pa_add(increment, word(m + 8), fz);
    r->mark_started = first;
    r->increment = increment;
    r->carry = carry;
    r->credit = credit;
    r->emitted = (uint32_t)signed_count(floor_word(credit, fz));
    return EMISSION_DONE;
}

/* All vector lanes carry raw binary32 values. The common numeric path
   uses SSE arithmetic; repair only NaNs and pre-round tininess at the
   smallest normal, where x86 and guest rules can differ. */
typedef __m128 Vec;

static inline Vec splat(uint32_t bits)
{
    return _mm_set1_ps(pa_f32(bits));
}

static inline Vec choose(Vec mask, Vec yes, Vec no)
{
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
}

static inline int repair_mask(Vec value, int fz)
{
    Vec magnitude = _mm_and_ps(value, splat(0x7fffffffu));
    Vec bad = _mm_cmpunord_ps(value, value);
    if (fz)
        bad = _mm_or_ps(bad, _mm_cmpeq_ps(magnitude, splat(0x00800000u)));
    return _mm_movemask_ps(bad);
}

static Vec repair_binary(Vec result, Vec a, Vec b, int mask, int multiply, int fz, int *roundup)
{
    uint32_t v[4], x[4], y[4];
    memcpy(v, &result, 16);
    memcpy(x, &a, 16);
    memcpy(y, &b, 16);
    for (int i = 0; i < 4; ++i) {
        if (mask & (1 << i)) {
            v[i] = multiply ? pa_mul(x[i], y[i], fz) : pa_add(x[i], y[i], fz);
            /* For a product this lane was NaN or a rounded smallest
               normal. Only the latter can flush to zero in pa_mul. */
            if (multiply && fz && pa_iszero(v[i]))
                *roundup = 1;
        }
    }
    memcpy(&result, v, 16);
    return result;
}

static inline Vec multiply(Vec a, Vec b, int fz, int *roundup)
{
    Vec result = _mm_mul_ps(a, b);
    int mask = repair_mask(result, fz);
    return mask ? repair_binary(result, a, b, mask, 1, fz, roundup) : result;
}

static inline Vec add(Vec a, Vec b, int fz)
{
    Vec result = _mm_add_ps(a, b);
    int mask = _mm_movemask_ps(_mm_cmpunord_ps(result, result));
    return mask ? repair_binary(result, a, b, mask, 0, fz, NULL) : result;
}

static Vec fused(Vec a, Vec b, Vec c, int fz, int *roundup)
{
#ifdef __FMA__
    Vec result = _mm_fmadd_ps(b, c, a);
#else
    /* Each product is exact in double. Double rounding can disagree with
       single rounding only at a single-precision midpoint. Check the low
       significand bits of normal sums and send tiny sums to the exact path. */
    __m128d lo = _mm_add_pd(_mm_cvtps_pd(a), _mm_mul_pd(_mm_cvtps_pd(b), _mm_cvtps_pd(c)));
    __m128d hi = _mm_add_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)),
        _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(b, b)), _mm_cvtps_pd(_mm_movehl_ps(c, c))));
    Vec result = _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
    __m128i low_words = _mm_castps_si128(_mm_shuffle_ps(_mm_castpd_ps(lo), _mm_castpd_ps(hi),
                                                        _MM_SHUFFLE(2, 0, 2, 0)));
    __m128i tail = _mm_and_si128(low_words, _mm_set1_epi32(0x1fffffff));
    __m128i ambiguous = _mm_cmpeq_epi32(tail, _mm_set1_epi32(0x10000000));
    if (!fz) {
        Vec high_words = _mm_shuffle_ps(_mm_castpd_ps(lo), _mm_castpd_ps(hi), _MM_SHUFFLE(3, 1, 3, 1));
        __m128i mag = _mm_castps_si128(_mm_and_ps(high_words, splat(0x7fffffffu)));
        __m128i tiny = _mm_and_si128(_mm_cmpgt_epi32(mag, _mm_setzero_si128()),
                                     _mm_cmplt_epi32(mag, _mm_set1_epi32(0x38100000)));
        ambiguous = _mm_or_si128(ambiguous, tiny);
    }
#endif
    int mask = repair_mask(result, fz);
#ifndef __FMA__
    mask |= _mm_movemask_ps(_mm_castsi128_ps(ambiguous));
#endif
    if (mask) {
        uint32_t v[4], u[4], w[4], t[4];
        memcpy(v, &result, 16);
        memcpy(u, &a, 16);
        memcpy(w, &b, 16);
        memcpy(t, &c, 16);
        for (int i = 0; i < 4; ++i) {
            if (mask & (1 << i)) {
                int boundary = fz && (v[i] & 0x7fffffffu) == 0x00800000u;
                v[i] = pa_fma(u[i], w[i], t[i], fz);
                if (boundary && pa_iszero(v[i])) {
#ifndef __FMA__
                    /* The double sum could have rounded up to the midpoint.
                       Recover the single rounding with flushed operands. */
                    uint32_t gradual = pa_fma(pa_in(u[i], 1), pa_in(w[i], 1),
                                              pa_in(t[i], 1), 0);
                    if ((gradual & 0x7fffffffu) != 0x00800000u)
                        continue;
#endif
                    *roundup = 1;
                }
            }
        }
        memcpy(&result, v, 16);
    }
    return result;
}

static inline Vec polynomial(const uint8_t *t, Vec z, int fz, int *roundup)
{
    Vec inner = fused(splat(word(t + 4)), _mm_xor_ps(z, splat(0x80000000u)), splat(word(t)), fz, roundup);
    Vec middle = fused(splat(pa_neg(word(t + 8))), z, inner, fz, roundup);
    Vec outer = fused(splat(word(t + 12)), z, middle, fz, roundup);
    Vec last = fused(splat(pa_neg(word(t + 16))), z, outer, fz, roundup);
    return fused(_mm_set1_ps(1.0f), z, last, fz, roundup);
}

static inline Vec nearest(Vec x)
{
#ifdef __SSE4_1__
    return _mm_round_ps(x, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
#else
    Vec sign = _mm_and_ps(x, splat(0x80000000u));
    Vec mag = _mm_xor_ps(x, sign);
    Vec threshold = _mm_set1_ps(0x1p23f);
    Vec rounded = _mm_sub_ps(_mm_add_ps(mag, threshold), threshold);
    return choose(_mm_cmplt_ps(mag, threshold), _mm_or_ps(rounded, sign), x);
#endif
}

static inline Vec read_row(const uint8_t *p)
{
    Vec v;
    memcpy(&v, p, sizeof v);
    return v;
}

static int rotation(const EmissionCall *c, EmissionResult *r, const uint8_t *frame,
                     const uint8_t *const src[6])
{
    int fz = c->fz;
    int roundup = 0;
    Vec angles = _mm_setr_ps(pa_f32(c->angle[0]), pa_f32(c->angle[1]),
                             pa_f32(c->angle[2]), pa_f32(c->angle[2]));
    Vec a = multiply(angles, splat(0x3c8efa35u), fz, &roundup);
    Vec turns = nearest(multiply(a, splat(0x3e22f983u), fz, &roundup));
    Vec y = fused(a, splat(0xc0c90fdbu), turns, fz, &roundup);
    Vec upper = _mm_cmpgt_ps(y, splat(0x3fc90fdbu));
    y = choose(upper, _mm_sub_ps(splat(0x40490fdbu), y), y);
    Vec lower = _mm_cmplt_ps(y, splat(0xbfc90fdbu));
    y = choose(lower, _mm_sub_ps(splat(0xc0490fdbu), y), y);
    Vec z = multiply(y, y, fz, &roundup);
    Vec sine = multiply(y, polynomial(src[0], z, fz, &roundup), fz, &roundup);
    Vec cosine = _mm_xor_ps(polynomial(src[1], z, fz, &roundup),
                             _mm_and_ps(_mm_or_ps(upper, lower), splat(0x80000000u)));

    float s[4], k[4];
    memcpy(s, &sine, 16);
    memcpy(k, &cosine, 16);
    Vec latitude = _mm_setr_ps(k[1], k[1], s[1], 0);
    Vec tilt = _mm_setr_ps(s[1], s[1], k[1], 0);
    Vec plane = _mm_setr_ps(s[2], k[2], 0, 0);
    Vec longitude = _mm_setr_ps(k[2], s[2], pa_f32(word(src[2])), pa_f32(word(src[2] + 4)));
    Vec cross = _mm_setr_ps(k[2], s[2], pa_f32(word(src[3])), pa_f32(word(src[3] + 4)));
    Vec mixed = multiply(tilt, cross, fz, &roundup);
    Vec second = multiply(multiply(plane, _mm_set1_ps(k[0]), fz, &roundup), read_row(src[4]), fz, &roundup);
    Vec third = multiply(multiply(plane, _mm_set1_ps(s[0]), fz, &roundup), read_row(src[5]), fz, &roundup);
    Vec rows[3];
    rows[0] = multiply(multiply(latitude, longitude, fz, &roundup), splat(word(frame)), fz, &roundup);
    rows[1] = multiply(add(multiply(mixed, _mm_set1_ps(s[0]), fz, &roundup), second, fz),
                       splat(word(frame + 16)), fz, &roundup);
    rows[2] = multiply(add(multiply(mixed, _mm_set1_ps(k[0]), fz, &roundup), third, fz),
                       splat(word(frame + 32)), fz, &roundup);
    if (roundup)
        return EMISSION_FZ_ROUNDUP;
    if (fz) {
        /* DAZ compares subnormals equal to zero. Preserve their signs. */
        for (int i = 0; i < 3; ++i) {
            Vec zero = _mm_cmpeq_ps(rows[i], _mm_setzero_ps());
            rows[i] = _mm_andnot_ps(_mm_and_ps(zero, splat(0x7fffffffu)), rows[i]);
        }
    }
    memcpy(r->rows, rows, sizeof rows);
    return EMISSION_DONE;
}

static NOINLINE int packet_pass(const EmissionCall *c, EmissionResult *r)
{
    const uint64_t *addr = c->numeric_addresses;
    uint64_t dest = c->frame + 112;
    const uint8_t *frame = c->read(c->frame, 112);
    if (!frame)
        return EMISSION_RANGE;
    const void *prefix = c->read(c->context, 44);
    if (!prefix)
        return EMISSION_RANGE;
    const void *sine = c->read(addr[EMISSION_SINE_CELL], 8);
    if (!sine)
        return EMISSION_RANGE;
    const void *cosine = c->read(addr[EMISSION_COSINE_CELL], 8);
    if (!cosine)
        return EMISSION_RANGE;
    if (!c->writable(dest, 44) || !c->writable(dest + 48, 128))
        return EMISSION_STORE;
    if (overlaps(dest, 176, c->context, 44) ||
        overlaps(dest, 176, addr[EMISSION_SINE_CELL], 8) ||
        overlaps(dest, 176, addr[EMISSION_COSINE_CELL], 8))
        return EMISSION_ALIAS;

    uint64_t sources[6] = {pointer_word(sine), pointer_word(cosine),
        addr[EMISSION_FIRST_PAIR], addr[EMISSION_SECOND_PAIR],
        addr[EMISSION_SECOND_SIGNS], addr[EMISSION_THIRD_SIGNS]};
    const unsigned sizes[6] = {20, 20, 8, 8, 16, 16};
    const uint8_t *src[6];
    for (int i = 0; i < 6; ++i) {
        if (overlaps(dest, 176, sources[i], sizes[i]))
            return EMISSION_ALIAS;
        src[i] = c->read(sources[i], sizes[i]);
        if (!src[i])
            return EMISSION_RANGE;
    }

    if (c->fz)
        set_status(&packet_mode);
    int why = rotation(c, r, frame, src);
    if (why != EMISSION_DONE)
        return why;
    memcpy(r->context_prefix, prefix, 44);
    for (int i = 0; i < 4; ++i)
        memcpy(r->basis[i], frame + 96 - 16*i, 16);
    memcpy(r->translation, c->translation, 12);
    r->translation[3] = 0;
    return EMISSION_DONE;
}

static NOINLINE uint32_t time_nan(const EmissionCall *c)
{
    if (!c->end_mode) {
        if (pa_isnan(c->carry) || pa_isnan(c->step))
            return pa_nan2(c->carry, c->step);
    } else {
        /* Each inner arithmetic result is already quiet before the next
           operation. Comparisons retain a NaN remainder as the duration. */
        if (pa_isnan(c->carry))
            return c->carry | 0x00400000u;
        if (pa_isnan(c->end))
            return c->end | 0x00400000u;
        if (pa_isnan(c->step) || pa_isnan(c->clock))
            return pa_nan2(c->step, c->clock);
    }
    return PA_DEFAULT_NAN;
}

static inline uint32_t advance_time(const EmissionCall *c)
{
    Vec step = _mm_set_ss(pa_f32(c->step));
    Vec duration = step;
    if (c->end_mode) {
        Vec until = _mm_add_ss(step, _mm_set_ss(pa_f32(c->clock)));
        Vec left = _mm_sub_ss(_mm_set_ss(pa_f32(c->end)), until);
        /* MAXSS/MINSS return the second operand on equality or unordered. */
        left = _mm_max_ss(_mm_setzero_ps(), left);
        duration = _mm_min_ss(step, left);
    }
    Vec sum = _mm_add_ss(_mm_set_ss(pa_f32(c->carry)), duration);
    uint32_t time = pa_u32(_mm_cvtss_f32(sum));
    return pa_isnan(time) ? time_nan(c) : time;
}

static NOINLINE uint32_t interval_nan(const EmissionCall *c, uint32_t scaling, uint32_t variation)
{
    if (pa_isnan(scaling))
        return scaling | 0x00400000u;
    if (pa_isnan(c->interval_base))
        return c->interval_base | 0x00400000u;
    if (pa_isnan(c->sample) || pa_isnan(variation))
        return pa_nan2(c->sample, variation);
    return PA_DEFAULT_NAN;
}

static NOINLINE int reschedule_values(const EmissionCall *restrict c, EmissionResult *restrict r,
                                      const uint8_t *m, const void *scale)
{
    int fz = c->fz;
    uint32_t variation = word(m);
    uint32_t scaling = word(scale);
    uint32_t old_credit = word(m + 12);
    if (fz)
        set_status(&flush_mode);
    float sample_product = pa_f32(c->sample) * pa_f32(variation);
    float jitter = round_away(sample_product);
    float provisional = pa_f32(c->interval_base) + jitter;
    uint32_t interval = pa_u32(pa_f32(scaling) * provisional);
    if (fz && (product_roundup(pa_u32(sample_product), c->sample, variation) ||
               product_roundup(interval, scaling, pa_u32(provisional))))
        return EMISSION_FZ_ROUNDUP;
    if (pa_isnan(interval))
        interval = interval_nan(c, scaling, variation);
    r->interval = interval;
    r->credit = pa_u32(pa_f32(old_credit) - (float)c->emitted);
    r->time = advance_time(c);
    return EMISSION_DONE;
}

static NOINLINE int reschedule_pass(const EmissionCall *c, EmissionResult *r)
{
    uint64_t module = c->module;
    uint64_t provisional_addr = module + 0x5c;
    uint64_t cell = c->context + 8;
    EmissionRead read = c->read;
    EmissionWritable writable = c->writable;
    if (!writable(module + 0x64, 4))
        return EMISSION_STORE;
    const uint8_t *m = read(module + 0x54, 16);
    if (!m)
        return EMISSION_RANGE;
    const void *p = read(cell, 8);
    if (!p)
        return EMISSION_RANGE;
    if (overlaps(provisional_addr, 4, cell, 8))
        return EMISSION_ALIAS;
    uint64_t scale_addr = pointer_word(p) + 0x398;
    const void *scale = read(scale_addr, 4);
    if (!scale)
        return EMISSION_RANGE;
    if (overlaps(provisional_addr, 4, scale_addr, 4))
        return EMISSION_ALIAS;
    if (!writable(provisional_addr, 8))
        return EMISSION_STORE;

    return reschedule_values(c, r, m, scale);
}

int vfx_emission(const EmissionCall *call, EmissionResult *result, int *reason)
{
    unsigned status;
    save_status(&status);
    int why;
    switch (call->pass) {
    case EMISSION_COUNT:
        why = count_pass(call, result);
        break;
    case EMISSION_PACKET:
        why = packet_pass(call, result);
        break;
    case EMISSION_RESCHEDULE:
        why = reschedule_pass(call, result);
        break;
    case EMISSION_ADVANCE:
        why = EMISSION_STORE;
        if (call->writable(call->module + 0x64, 4)) {
            if (call->fz)
                set_status(&flush_mode);
            result->time = advance_time(call);
            why = EMISSION_DONE;
        }
        break;
    default:
        why = EMISSION_RANGE;
        break;
    }
    set_status(&status);
    *reason = why;
    return why == EMISSION_DONE;
}
