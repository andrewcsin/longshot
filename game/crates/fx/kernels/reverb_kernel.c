#include "reverb_kernel.h"

#if defined(__AVX2__) && defined(__FMA__)

#include <immintrin.h>
#include <stdlib.h>
#include <string.h>

typedef __m128 Float4;
typedef __m128i Int4;

enum {
    MXCSR_INVALID_OR_OVERFLOW = 0x09,
    MXCSR_UNDERFLOW = 0x10,
    MXCSR_NEAREST_MASKED = 0x1f80,
    MXCSR_DAZ = 0x0040,
    MXCSR_FTZ = 0x8000
};

typedef struct {
    Int4 guard;
    Int4 cell_magnitude;
    unsigned reason;
} Observations;

typedef struct {
    Float4 mix[4], input[4], output[4], fold[2];
    Float4 level, mono, centre, spread;
    Float4 s1_read, s1_old, s1_in, s1_keep, s1_feedback[4];
    Float4 s2_in, s2_keep, s2_gain, s2_wet;
} Coefficients;

typedef struct {
    float *s1[4], *s2_a[4], *s2_b[4];
    float (*s1_cells)[4], (*s2_cells)[4];
    Int4 s1_target, s2_a_len, s2_b_len;
    int s1_len, s1_wrap, s1_cells_len, s2_cells_len;
    unsigned channels, mode;
    int stage1, stage2;
} Layout;

typedef struct {
    Int4 s1_delay, s2_a_pos, s2_b_pos;
    Float4 s1_filter, s2_filter;
    unsigned s1_pos, s1_read, s1_write, s2_cell;
} State;

typedef struct {
    void *first, *second;
    size_t first_bytes, second_bytes;
} WriteSpan;

/* The guarded mode is available for mode 2 when every used coefficient
   except the interpolation weights is a multiple of 2^-33 after DAZ.
   Mode 2 starts the input mix with converted integers. Each subsequent
   matrix or fold can make the spacing of that grid up to 33 bits finer.

   A checked dynamic source lies on the 2^-60 grid below. Two layers of
   products therefore leave every exact result on the 2^-126 grid. Sums and
   binary32 rounding preserve that grid, so these operations cannot straddle
   the smallest-normal boundary. The reverb filters and the output chain
   check new sources at the points where a third product could lose that
   property. Interpolation products use the general result check instead. */
enum { GRID_GUARD = 2 };

static inline Float4 load4(const float *address)
{
    return _mm_loadu_ps(address);
}

static inline Int4 load_places(const int32_t *address)
{
    return _mm_loadu_si128((const Int4 *)address);
}

#define LANE(v, n) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(n, n, n, n))
#define PERMUTE_DRY(v) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(2, 1, 3, 0))

static inline Int4 magnitude(Float4 value)
{
    return _mm_and_si128(_mm_castps_si128(value), _mm_set1_epi32(0x7fffffff));
}

static inline int nonfinite(Int4 magnitude_bits)
{
    return _mm_movemask_epi8(_mm_cmpgt_epi32(magnitude_bits, _mm_set1_epi32(0x7f7fffff)));
}

static inline void observe_read(Observations *observed, Float4 value, int verify)
{
    if (verify && nonfinite(magnitude(value)))
        observed->reason |= REVERB_NONFINITE;
}

/* A normal binary32 of magnitude at least 2^-37 is a multiple of 2^-60.
   Ignore zero in the unsigned minimum by subtracting one from the shifted
   magnitude. Smaller nonzero operands send the call to the general path. */
static inline void grid_source(Observations *observed, Float4 value, int grid)
{
    if (grid) {
        Int4 shifted = _mm_slli_epi32(_mm_castps_si128(value), 1);
        observed->guard = _mm_min_epu32(observed->guard, _mm_sub_epi32(shifted, _mm_set1_epi32(1)));
    }
}

static inline Float4 flush_result(Float4 value)
{
    Int4 tiny = _mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), magnitude(value));
    Int4 discard = _mm_srli_epi32(tiny, 1);
    return _mm_castsi128_ps(_mm_andnot_si128(discard, _mm_castps_si128(value)));
}

/* In double precision the product is exact, as are the conversions. When the
   double sum rounds to the boundary, recover its residual with FastTwoSum. */
static unsigned boundary(Float4 a, Float4 b, Float4 c, Float4 result, unsigned lanes)
{
    float left[4], right[4], add[4], rounded[4];
    _mm_storeu_ps(left, a);
    _mm_storeu_ps(right, b);
    _mm_storeu_ps(add, c);
    _mm_storeu_ps(rounded, result);
    do {
        unsigned lane = (unsigned)__builtin_ctz(lanes);
        double product = (double)left[lane] * (double)right[lane];
        double addend = (double)add[lane];
        double sum = product + addend;
        double limit = (double)rounded[lane];
        double abs_sum = __builtin_fabs(sum);
        double abs_limit = __builtin_fabs(limit);
        if (abs_sum < abs_limit)
            return REVERB_BOUNDARY;
        if (abs_sum == abs_limit) {
            double large = product;
            double small = addend;
            if (__builtin_fabs(addend) > __builtin_fabs(product)) {
                large = addend;
                small = product;
            }
            double residual = small - (sum - large);
            if ((limit > 0 && residual < 0) || (limit < 0 && residual > 0))
                return REVERB_BOUNDARY;
        }
        lanes &= lanes - 1;
    } while (lanes);
    return 0;
}

static inline Float4 product_or_fused(Observations *observed, Float4 a, Float4 b, Float4 c,
                                      Float4 result, int fz, int verify)
{
    if (fz == 1) {
        Int4 at_min = _mm_cmpeq_epi32(magnitude(result), _mm_set1_epi32(0x00800000));
        if (verify) {
            unsigned lanes = (unsigned)_mm_movemask_ps(_mm_castsi128_ps(at_min));
            if (lanes)
                observed->reason |= boundary(a, b, c, result, lanes);
            return flush_result(result);
        }
        observed->guard = _mm_or_si128(observed->guard, at_min);
    }
    return result;
}

static inline Float4 multiply(Observations *observed, Float4 a, Float4 b, int fz, int verify)
{
    return product_or_fused(observed, a, b, _mm_setzero_ps(), _mm_mul_ps(a, b), fz, verify);
}

static inline Float4 fused(Observations *observed, Float4 a, Float4 b, Float4 c, int fz, int verify)
{
    return product_or_fused(observed, a, b, c, _mm_fmadd_ps(a, b, c), fz, verify);
}

static inline Float4 fused_difference(Observations *observed, Float4 a, Float4 b, Float4 c,
                                      int fz, int verify)
{
    Float4 negative_a = _mm_xor_ps(a, _mm_set1_ps(-0.0f));
    return product_or_fused(observed, negative_a, b, c, _mm_fnmadd_ps(a, b, c), fz, verify);
}

static inline Float4 add4(Float4 a, Float4 b, int fz, int verify)
{
    Float4 result = _mm_add_ps(a, b);
    return fz && verify ? flush_result(result) : result;
}

static inline Float4 mix4(Observations *observed, const Float4 rows[4], Float4 input, int fz, int verify)
{
    Float4 value = multiply(observed, rows[0], LANE(input, 0), fz, verify);
    value = fused(observed, rows[1], LANE(input, 1), value, fz, verify);
    value = fused(observed, rows[2], LANE(input, 2), value, fz, verify);
    return fused(observed, rows[3], LANE(input, 3), value, fz, verify);
}

static inline Float4 fold4(Observations *observed, const Float4 rows[2], Float4 input, int fz, int verify)
{
    Float4 value = fused(observed, rows[0], LANE(input, 1), LANE(input, 0), fz, verify);
    return fused(observed, rows[1], LANE(input, 2), value, fz, verify);
}

static unsigned next_place(unsigned place, unsigned length)
{
    ++place;
    return place == length ? 0 : place;
}

static inline Int4 next_places(Int4 places, Int4 lengths)
{
    places = _mm_add_epi32(places, _mm_set1_epi32(1));
    return _mm_andnot_si128(_mm_cmpeq_epi32(places, lengths), places);
}

static inline Float4 interpolate_products(Observations *observed, const ReverbConstants *k,
                                          const float *line, unsigned length, unsigned r,
                                          int fz, int verify)
{
    unsigned i = r >> 10;
    Float4 samples;
    if (__builtin_expect(i >= 3, 1)) {
        Float4 ordered = load4(line + i - 3);
        samples = _mm_shuffle_ps(ordered, ordered, _MM_SHUFFLE(0, 1, 2, 3));
    } else {
        unsigned i1 = i ? i - 1 : length - 1;
        unsigned i2 = i1 ? i1 - 1 : length - 1;
        unsigned i3 = i2 ? i2 - 1 : length - 1;
        samples = _mm_setr_ps(line[i], line[i1], line[i2], line[i3]);
    }
    Float4 weights = load4(k->table[(r >> 3) & 127]);
    observe_read(observed, samples, verify);
    observe_read(observed, weights, verify);
    Float4 products = _mm_mul_ps(weights, samples);
    if (fz == GRID_GUARD) {
        Int4 at_min = _mm_cmpeq_epi32(magnitude(products), _mm_set1_epi32(0x00800000));
        observed->guard = _mm_andnot_si128(at_min, observed->guard);
        return products;
    }
    return product_or_fused(observed, weights, samples, _mm_setzero_ps(), products, fz, verify);
}

static inline Float4 interpolate(Observations *observed, const ReverbConstants *k, const Layout *layout,
                                 Int4 positions, int fz, int verify)
{
    unsigned length = (unsigned)layout->s1_len;
    Float4 p0 = interpolate_products(observed, k, layout->s1[0], length,
                                    (unsigned)_mm_extract_epi32(positions, 0), fz, verify);
    Float4 p1 = interpolate_products(observed, k, layout->s1[1], length,
                                    (unsigned)_mm_extract_epi32(positions, 1), fz, verify);
    Float4 p2 = interpolate_products(observed, k, layout->s1[2], length,
                                    (unsigned)_mm_extract_epi32(positions, 2), fz, verify);
    Float4 p3 = interpolate_products(observed, k, layout->s1[3], length,
                                    (unsigned)_mm_extract_epi32(positions, 3), fz, verify);
    Float4 pairs01 = _mm_hadd_ps(p0, p1);
    Float4 pairs23 = _mm_hadd_ps(p2, p3);
    if (fz && verify) {
        pairs01 = flush_result(pairs01);
        pairs23 = flush_result(pairs23);
    }
    Float4 reads = _mm_hadd_ps(pairs01, pairs23);
    return fz && verify ? flush_result(reads) : reads;
}

static inline Int4 modulate(const Layout *layout, State *state)
{
    Int4 delay = state->s1_delay;
    Int4 target = layout->s1_target;
    Int4 step = _mm_set1_epi32(16);
    Int4 down = _mm_max_epi32(target, _mm_sub_epi32(delay, step));
    Int4 up = _mm_min_epi32(target, _mm_add_epi32(delay, step));
    Int4 rising = _mm_cmpgt_epi32(target, delay);
    delay = _mm_blendv_epi8(down, up, rising);
    state->s1_delay = delay;
    Int4 fixed = _mm_set1_epi32((int)(state->s1_pos << 10));
    Int4 positions = _mm_sub_epi32(fixed, delay);
    Int4 negative = _mm_srai_epi32(positions, 31);
    return _mm_add_epi32(positions, _mm_and_si128(negative, _mm_set1_epi32(layout->s1_wrap)));
}

static inline Float4 stage_one(Observations *observed, const ReverbConstants *k, const Layout *layout,
                               const Coefficients *coef, State *state, Float4 dry, Float4 *dry_feedback,
                               int fz, int verify)
{
    Int4 positions = modulate(layout, state);
    /* Reject negative fixed-point positions before using the logical shift
       as an unsigned line index. */
    Int4 indices = _mm_srli_epi32(positions, 10);
    Int4 last = _mm_set1_epi32(layout->s1_len - 1);
    Int4 negative = _mm_srai_epi32(positions, 31);
    Int4 outside = _mm_or_si128(negative, _mm_cmpgt_epi32(indices, last));
    if (__builtin_expect(_mm_movemask_epi8(outside) != 0, 0)) {
        observed->reason |= REVERB_OUTSIDE;
        return _mm_setzero_ps();
    }

    Float4 y = interpolate(observed, k, layout, positions, fz, verify);
    Float4 read = load4(layout->s1_cells[state->s1_read]);
    Float4 old = load4(layout->s1_cells[state->s1_write]);
    observe_read(observed, read, verify);
    observe_read(observed, old, verify);
    grid_source(observed, y, fz == GRID_GUARD);
    grid_source(observed, read, fz == GRID_GUARD);
    grid_source(observed, old, fz == GRID_GUARD);
    Float4 z = fused(observed, coef->s1_read, read, y, fz, verify);
    z = fused(observed, coef->s1_old, old, z, fz, verify);
    z = multiply(observed, z, coef->s1_in, fz, verify);
    z = fused(observed, state->s1_filter, coef->s1_keep, z, fz, verify);
    state->s1_filter = z;
    grid_source(observed, z, fz == GRID_GUARD);

    Float4 g = mix4(observed, coef->s1_feedback, z, fz, verify);
    Float4 same = add4(dry, g, fz, verify);
    Float4 d3 = add4(LANE(dry, 3), g, fz, verify);
    Float4 g2 = add4(dry, LANE(g, 2), fz, verify);
    Float4 g3 = add4(dry, LANE(g, 3), fz, verify);
    /* The unused lanes still contribute overflow to MXCSR. */
    __asm__ volatile ("" : : "x"(same), "x"(d3), "x"(g2), "x"(g3));
    unsigned p = state->s1_pos;
    _mm_storeu_ps(layout->s1_cells[state->s1_write], y);
    _mm_store_ss(layout->s1[0] + p, same);
    _mm_store_ss(layout->s1[1] + p, LANE(d3, 1));
    _mm_store_ss(layout->s1[2] + p, LANE(g2, 1));
    _mm_store_ss(layout->s1[3] + p, LANE(g3, 2));
    *dry_feedback = g3;
    state->s1_pos = next_place(p, (unsigned)layout->s1_len);
    state->s1_write = next_place(state->s1_write, (unsigned)layout->s1_cells_len);
    state->s1_read = next_place(state->s1_read, (unsigned)layout->s1_cells_len);
    return z;
}

typedef struct {
    float *p0, *p1, *p2, *p3;
} LineCells;

static inline LineCells at_positions(float *const lines[4], Int4 positions)
{
    return (LineCells){
        lines[0] + (unsigned)_mm_extract_epi32(positions, 0),
        lines[1] + (unsigned)_mm_extract_epi32(positions, 1),
        lines[2] + (unsigned)_mm_extract_epi32(positions, 2),
        lines[3] + (unsigned)_mm_extract_epi32(positions, 3)
    };
}

static inline Float4 gather_cells(LineCells p)
{
    return _mm_setr_ps(*p.p0, *p.p1, *p.p2, *p.p3);
}

static inline void scatter_cells(LineCells p, Float4 values)
{
    _mm_store_ss(p.p0, values);
    _mm_store_ss(p.p1, LANE(values, 1));
    _mm_store_ss(p.p2, LANE(values, 2));
    _mm_store_ss(p.p3, LANE(values, 3));
}

static inline Float4 stage_two(Observations *observed, const Layout *layout, const Coefficients *coef,
                               State *state, Float4 dry, int fz, int verify)
{
    float *cell_place = layout->s2_cells[state->s2_cell];
    Float4 cell = load4(cell_place);
    LineCells a_place = at_positions(layout->s2_a, state->s2_a_pos);
    LineCells b_place = at_positions(layout->s2_b, state->s2_b_pos);
    Float4 a = gather_cells(a_place);
    Float4 b = gather_cells(b_place);
    if (verify) {
        observe_read(observed, cell, verify);
        observe_read(observed, a, verify);
        observe_read(observed, b, verify);
    } else {
        /* The old cell can reach bank A without ever touching an output conversion. */
        observed->cell_magnitude = _mm_max_epi32(observed->cell_magnitude, magnitude(cell));
    }
    grid_source(observed, a, fz == GRID_GUARD);
    grid_source(observed, b, fz == GRID_GUARD);

    Float4 q = multiply(observed, a, coef->s2_in, fz, verify);
    q = fused(observed, state->s2_filter, coef->s2_keep, q, fz, verify);
    state->s2_filter = q;
    grid_source(observed, q, fz == GRID_GUARD);
    Float4 left = _mm_shuffle_ps(q, q, _MM_SHUFFLE(0, 0, 2, 2));
    Float4 right = _mm_shuffle_ps(q, q, _MM_SHUFFLE(1, 1, 3, 3));
    left = _mm_xor_ps(left, _mm_setr_ps(0.0f, 0.0f, -0.0f, 0.0f));
    right = _mm_xor_ps(right, _mm_setr_ps(0.0f, -0.0f, -0.0f, -0.0f));
    Float4 a_write = add4(cell, add4(left, right, fz, verify), fz, verify);
    Float4 v = fused(observed, coef->s2_gain, b, q, fz, verify);

    _mm_storeu_ps(cell_place, PERMUTE_DRY(dry));
    scatter_cells(a_place, a_write);
    scatter_cells(b_place, v);
    state->s2_b_pos = next_places(state->s2_b_pos, layout->s2_b_len);
    state->s2_a_pos = next_places(state->s2_a_pos, layout->s2_a_len);
    state->s2_cell = next_place(state->s2_cell, (unsigned)layout->s2_cells_len);
    Float4 m = fused_difference(observed, coef->s2_gain, v, b, fz, verify);
    grid_source(observed, m, fz == GRID_GUARD);
    return multiply(observed, m, coef->s2_wet, fz, verify);
}

static inline Float4 input_sample(Observations *observed, const Layout *layout, const Coefficients *coef,
                                  int32_t *const io[6], unsigned n, int fz, int verify)
{
    unsigned fl = (unsigned)io[REVERB_FRONT_LEFT][n];
    unsigned fr = (unsigned)io[REVERB_FRONT_RIGHT][n];
    if (layout->channels == 6) {
        Int4 c = _mm_set1_epi32(io[REVERB_CENTRE][n]);
        Float4 scaled = multiply(observed, coef->centre, _mm_cvtepi32_ps(c), fz, verify);
        unsigned offset = (unsigned)_mm_cvttss_si32(scaled);
        fl += offset;
        fr += offset;
    }
    if (layout->mode == 2) {
        int rl = 0, rr = 0;
        if (layout->channels != 2) {
            rl = io[REVERB_REAR_LEFT][n];
            rr = io[REVERB_REAR_RIGHT][n];
        }
        return _mm_cvtepi32_ps(_mm_setr_epi32((int)fl, (int)fr, rl, rr));
    }
    Float4 fronts = _mm_cvtepi32_ps(_mm_setr_epi32((int)fl, (int)fr, (int)fl, (int)fr));
    return multiply(observed, coef->spread, fronts, fz, verify);
}

static inline Int4 output_sample(Observations *observed, const Layout *layout, const Coefficients *coef,
                                  Float4 sum, int fz, int verify)
{
    Float4 permutation = _mm_shuffle_ps(sum, sum, _MM_SHUFFLE(1, 3, 2, 0));
    grid_source(observed, sum, fz == GRID_GUARD);
    Float4 t = mix4(observed, coef->mix, permutation, fz, verify);
    Float4 w = mix4(observed, coef->output, t, fz, verify);
    grid_source(observed, w, fz == GRID_GUARD);
    Float4 o = multiply(observed, fold4(observed, coef->fold, w, fz, verify), coef->level, fz, verify);
    if (layout->mode == 2)
        return _mm_cvttps_epi32(o);
    if (layout->mode == 0) {
        Float4 sum1 = add4(o, LANE(o, 1), fz, verify);
        Float4 sum2 = add4(LANE(o, 2), sum1, fz, verify);
        Float4 sum3 = add4(LANE(o, 3), sum2, fz, verify);
        __asm__ volatile ("" : : "x"(sum3));
        Float4 scaled = multiply(observed, coef->mono, LANE(sum3, 0), fz, verify);
        int mono = _mm_cvttss_si32(scaled);
        return _mm_setr_epi32(mono, mono, 0, 0);
    }
    Float4 left = add4(o, LANE(o, 2), fz, verify);
    Float4 right = add4(o, LANE(o, 3), fz, verify);
    __asm__ volatile ("" : : "x"(left), "x"(right));
    Float4 fronts = _mm_blend_ps(left, right, 2);
    return _mm_cvttps_epi32(_mm_blend_ps(fronts, _mm_setzero_ps(), 12));
}

static __attribute__((always_inline)) inline unsigned
run_samples(const ReverbConstants *k, const Layout *layout, const Coefficients *coef, State *end,
            int32_t *const io[6], Int4 *output, unsigned count, int fz, int verify)
{
    State state = *end;
    Observations observed = {
        _mm_set1_epi32(fz == GRID_GUARD ? -1 : 0), _mm_setzero_si128(), 0
    };
    if (fz == GRID_GUARD) {
        if (layout->stage1)
            grid_source(&observed, state.s1_filter, 1);
        if (layout->stage2)
            grid_source(&observed, state.s2_filter, 1);
    }
    for (unsigned n = 0; n < count; ++n) {
        Float4 x = input_sample(&observed, layout, coef, io, n, fz, verify);
        Float4 t = mix4(&observed, coef->mix, x, fz, verify);
        Float4 u = mix4(&observed, coef->input, t, fz, verify);
        Float4 dry = fold4(&observed, coef->fold, u, fz, verify);
        Float4 p = u;
        Float4 q = layout->channels == 6 ? coef->input[3] : dry;
        if (layout->stage1) {
            Float4 dry_feedback;
            p = stage_one(&observed, k, layout, coef, &state, dry, &dry_feedback, fz, verify);
            if (__builtin_expect(observed.reason & REVERB_OUTSIDE, 0))
                return observed.reason;
            if (layout->channels == 6)
                q = dry_feedback;
        }
        if (layout->stage2)
            q = stage_two(&observed, layout, coef, &state, dry, fz, verify);
        output[n] = output_sample(&observed, layout, coef, add4(p, q, fz, verify), fz, verify);
    }
    *end = state;
    unsigned status = _mm_getcsr();
    if (status & MXCSR_INVALID_OR_OVERFLOW)
        observed.reason |= REVERB_INVALID;
    if (!verify && nonfinite(observed.cell_magnitude))
        observed.reason |= REVERB_NONFINITE;
    if (fz == GRID_GUARD) {
        Int4 limit = _mm_set1_epi32(0x5a000000 - 2); /* 2 * bits(2^-37) - 2 */
        Int4 clipped = _mm_min_epu32(observed.guard, limit);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(clipped, observed.guard)))
            observed.reason |= REVERB_BOUNDARY;
    } else if (fz && !verify && !_mm_testz_si128(observed.guard, observed.guard)) {
        observed.reason |= REVERB_BOUNDARY;
    }
    if (fz && !verify && (status & MXCSR_UNDERFLOW))
        observed.reason |= REVERB_BOUNDARY;
    if (observed.reason & REVERB_NONFINITE)
        observed.reason &= ~REVERB_INVALID;
    return observed.reason;
}

static __attribute__((noinline)) unsigned
run_gradual(const ReverbConstants *k, const Layout *layout, const Coefficients *coef, State *state,
            int32_t *const io[6], Int4 *output, unsigned count)
{
    return run_samples(k, layout, coef, state, io, output, count, 0, 0);
}

static __attribute__((noinline)) unsigned
run_flush(const ReverbConstants *k, const Layout *layout, const Coefficients *coef, State *state,
          int32_t *const io[6], Int4 *output, unsigned count)
{
    return run_samples(k, layout, coef, state, io, output, count, 1, 0);
}

static __attribute__((noinline)) unsigned
run_flush_grid(const ReverbConstants *k, const Layout *layout, const Coefficients *coef, State *state,
               int32_t *const io[6], Int4 *output, unsigned count)
{
    return run_samples(k, layout, coef, state, io, output, count, GRID_GUARD, 0);
}

static __attribute__((noinline)) unsigned
verify_samples(const ReverbConstants *k, const Layout *layout, const Coefficients *coef, State *state,
               int32_t *const io[6], Int4 *output, unsigned count, unsigned fz)
{
    if (fz)
        return run_samples(k, layout, coef, state, io, output, count, 1, 1);
    return run_samples(k, layout, coef, state, io, output, count, 0, 1);
}

static __attribute__((always_inline)) inline unsigned
load_coefficients(Coefficients *coef, const ReverbConstants *k, const ReverbEffect *e,
                  const Layout *layout, const State *state, int test_grid, int *qualified)
{
    Int4 largest = _mm_setzero_si128();
    Float4 fractions = _mm_setzero_ps();
#define COEFFICIENT(dst, value) do { \
        Float4 vector = (value); \
        (dst) = vector; \
        Int4 abs_bits = magnitude(vector); \
        largest = _mm_max_epi32(largest, abs_bits); \
        if (test_grid) { \
            Int4 capped = _mm_min_epu32(abs_bits, _mm_set1_epi32(0x49800000)); \
            Float4 scaled = _mm_mul_ps(_mm_castsi128_ps(capped), _mm_set1_ps(0x1p33f)); \
            Float4 integral = _mm_round_ps(scaled, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC); \
            fractions = _mm_or_ps(fractions, _mm_cmpneq_ps(scaled, integral)); \
        } \
    } while (0)
    for (unsigned lane = 0; lane < 4; ++lane) {
        COEFFICIENT(coef->mix[lane], load4(k->mix[lane]));
        COEFFICIENT(coef->input[lane], load4(e->in_matrix[lane]));
        COEFFICIENT(coef->output[lane], load4(e->out_matrix[lane]));
    }
    COEFFICIENT(coef->fold[0], load4(k->fold[0]));
    COEFFICIENT(coef->fold[1], load4(k->fold[1]));
    COEFFICIENT(coef->level, _mm_set1_ps(e->level));
    if (layout->mode == 0)
        COEFFICIENT(coef->mono, _mm_set1_ps(k->mono));
    if (layout->mode != 2)
        COEFFICIENT(coef->spread, _mm_setr_ps(e->gain_direct, e->gain_direct, e->gain_cross, e->gain_cross));
    if (layout->channels == 6)
        COEFFICIENT(coef->centre, _mm_set1_ps(e->centre_gain));
    if (layout->stage1) {
        COEFFICIENT(coef->s1_read, load4(e->s1_gain_read));
        COEFFICIENT(coef->s1_old, load4(e->s1_gain_old));
        COEFFICIENT(coef->s1_in, load4(e->s1_filter_in));
        COEFFICIENT(coef->s1_keep, load4(e->s1_filter_keep));
        largest = _mm_max_epi32(largest, magnitude(state->s1_filter));
        for (unsigned lane = 0; lane < 4; ++lane)
            COEFFICIENT(coef->s1_feedback[lane], load4(e->s1_feedback[lane]));
    }
    if (layout->stage2) {
        COEFFICIENT(coef->s2_in, load4(e->s2_filter_in));
        COEFFICIENT(coef->s2_keep, load4(e->s2_filter_keep));
        COEFFICIENT(coef->s2_gain, load4(e->s2_b_gain));
        COEFFICIENT(coef->s2_wet, _mm_set1_ps(e->s2_wet));
        largest = _mm_max_epi32(largest, magnitude(state->s2_filter));
    }
#undef COEFFICIENT
    *qualified = test_grid && !_mm_movemask_ps(fractions);
    return nonfinite(largest) ? REVERB_NONFINITE : 0;
}

static WriteSpan write_span(void *base, unsigned length, unsigned place, unsigned count, unsigned stride)
{
    unsigned cells = count < length ? count : length;
    unsigned remaining = length - place;
    unsigned first = cells < remaining ? cells : remaining;
    return (WriteSpan){(unsigned char *)base + (size_t)place * stride, base,
                       (size_t)first * stride, (size_t)(cells - first) * stride};
}

static unsigned load_layout(Layout *layout, State *state, WriteSpan spans[14], const ReverbEffect *e,
                            uintptr_t bias, unsigned channels, unsigned count)
{
    unsigned used = 0;
    layout->channels = channels;
    layout->mode = e->mode;
    layout->stage1 = e->stage1_on != 0;
    layout->stage2 = e->stage2_on != 0;
    if (layout->stage1) {
        layout->s1_len = e->s1_len;
        layout->s1_wrap = e->s1_wrap;
        layout->s1_target = load_places(e->s1_target);
        layout->s1_cells = (void *)(bias + e->s1_cells);
        layout->s1_cells_len = e->s1_cells_len;
        state->s1_pos = (unsigned)e->s1_pos;
        state->s1_delay = load_places(e->s1_delay);
        state->s1_filter = load4(e->s1_filter);
        state->s1_read = (unsigned)e->s1_cells_read;
        state->s1_write = (unsigned)e->s1_cells_write;
        spans[used++] = write_span(layout->s1_cells, (unsigned)e->s1_cells_len,
                                   state->s1_write, count, 16);
        for (unsigned lane = 0; lane < 4; ++lane) {
            layout->s1[lane] = (void *)(bias + e->s1_line[lane]);
            spans[used++] = write_span(layout->s1[lane], (unsigned)e->s1_len, state->s1_pos, count, 4);
        }
    }
    if (layout->stage2) {
        layout->s2_cells = (void *)(bias + e->s2_cells);
        layout->s2_cells_len = e->s2_cells_len;
        layout->s2_a_len = load_places(e->s2_a_len);
        layout->s2_b_len = load_places(e->s2_b_len);
        state->s2_cell = (unsigned)e->s2_cells_pos;
        state->s2_a_pos = load_places(e->s2_a_pos);
        state->s2_b_pos = load_places(e->s2_b_pos);
        state->s2_filter = load4(e->s2_filter);
        spans[used++] = write_span(layout->s2_cells, (unsigned)e->s2_cells_len,
                                   state->s2_cell, count, 16);
        for (unsigned lane = 0; lane < 4; ++lane) {
            layout->s2_a[lane] = (void *)(bias + e->s2_a_line[lane]);
            layout->s2_b[lane] = (void *)(bias + e->s2_b_line[lane]);
            spans[used++] = write_span(layout->s2_a[lane], (unsigned)e->s2_a_len[lane],
                                       (unsigned)e->s2_a_pos[lane], count, 4);
            spans[used++] = write_span(layout->s2_b[lane], (unsigned)e->s2_b_len[lane],
                                       (unsigned)e->s2_b_pos[lane], count, 4);
        }
    }
    return used;
}

static void save_spans(unsigned char *scratch, const WriteSpan *spans, unsigned used)
{
    for (unsigned i = 0; i < used; ++i) {
        memcpy(scratch, spans[i].first, spans[i].first_bytes);
        scratch += spans[i].first_bytes;
        if (spans[i].second_bytes) {
            memcpy(scratch, spans[i].second, spans[i].second_bytes);
            scratch += spans[i].second_bytes;
        }
    }
}

static void restore_spans(const unsigned char *scratch, const WriteSpan *spans, unsigned used)
{
    for (unsigned i = 0; i < used; ++i) {
        memcpy(spans[i].first, scratch, spans[i].first_bytes);
        scratch += spans[i].first_bytes;
        if (spans[i].second_bytes) {
            memcpy(spans[i].second, scratch, spans[i].second_bytes);
            scratch += spans[i].second_bytes;
        }
    }
}

static void commit_state(ReverbEffect *e, const Layout *layout, const State *state)
{
    if (layout->stage1) {
        e->s1_pos = (int32_t)state->s1_pos;
        _mm_storeu_si128((Int4 *)e->s1_delay, state->s1_delay);
        e->s1_cells_write = (int32_t)state->s1_write;
        e->s1_cells_read = (int32_t)state->s1_read;
        _mm_storeu_ps(e->s1_filter, state->s1_filter);
    }
    if (layout->stage2) {
        e->s2_cells_pos = (int32_t)state->s2_cell;
        _mm_storeu_si128((Int4 *)e->s2_a_pos, state->s2_a_pos);
        _mm_storeu_si128((Int4 *)e->s2_b_pos, state->s2_b_pos);
        _mm_storeu_ps(e->s2_filter, state->s2_filter);
    }
}

static void commit_audio(const Int4 *output, int32_t *const io[6], unsigned channels, unsigned count)
{
    unsigned n = 0;
    for (; n + 4 <= count; n += 4) {
        Int4 col01a = _mm_unpacklo_epi32(output[n], output[n + 1]);
        Int4 col01b = _mm_unpacklo_epi32(output[n + 2], output[n + 3]);
        _mm_storeu_si128((Int4 *)(io[REVERB_FRONT_LEFT] + n), _mm_unpacklo_epi64(col01a, col01b));
        _mm_storeu_si128((Int4 *)(io[REVERB_FRONT_RIGHT] + n), _mm_unpackhi_epi64(col01a, col01b));
        if (channels != 2) {
            Int4 col23a = _mm_unpackhi_epi32(output[n], output[n + 1]);
            Int4 col23b = _mm_unpackhi_epi32(output[n + 2], output[n + 3]);
            _mm_storeu_si128((Int4 *)(io[REVERB_REAR_LEFT] + n), _mm_unpacklo_epi64(col23a, col23b));
            _mm_storeu_si128((Int4 *)(io[REVERB_REAR_RIGHT] + n), _mm_unpackhi_epi64(col23a, col23b));
        }
    }
    for (; n < count; ++n) {
        Int4 row = output[n];
        io[REVERB_FRONT_LEFT][n] = _mm_extract_epi32(row, 0);
        io[REVERB_FRONT_RIGHT][n] = _mm_extract_epi32(row, 1);
        if (channels != 2) {
            io[REVERB_REAR_LEFT][n] = _mm_extract_epi32(row, 2);
            io[REVERB_REAR_RIGHT][n] = _mm_extract_epi32(row, 3);
        }
    }
    if (channels == 6) {
        memset(io[REVERB_CENTRE], 0, count * sizeof(int32_t));
        memset(io[REVERB_LFE], 0, count * sizeof(int32_t));
    }
}

static __attribute__((noinline)) int
process_active(const ReverbConstants *k, ReverbEffect *e, uintptr_t bias, int32_t *const io[6],
               unsigned channels, unsigned count, unsigned fz, uint32_t *raised)
{
    Layout layout;
    Coefficients coef;
    State entry = {0};
    WriteSpan spans[14];
    unsigned used = load_layout(&layout, &entry, spans, e, bias, channels, count);
    unsigned host_mxcsr = _mm_getcsr();
    _mm_setcsr(MXCSR_NEAREST_MASKED | (fz ? MXCSR_FTZ | MXCSR_DAZ : 0));
    int qualified;
    unsigned reason;
    if (fz && layout.mode == 2)
        reason = load_coefficients(&coef, k, e, &layout, &entry, 1, &qualified);
    else
        reason = load_coefficients(&coef, k, e, &layout, &entry, 0, &qualified);
    if (reason) {
        _mm_setcsr(host_mxcsr);
        return (int)reason;
    }

    /* Only delay lines are updated speculatively. The object and all sample
       buffers stay as they were until every sample has been accepted. */
    _Alignas(16) unsigned char local[256 * (16 + 80)];
    size_t bytes = (size_t)count * sizeof(Int4);
    for (unsigned i = 0; i < used; ++i)
        bytes += spans[i].first_bytes + spans[i].second_bytes;
    unsigned char *scratch = local;
    if (bytes > sizeof local) {
        scratch = malloc(bytes);
        if (!scratch) {
            _mm_setcsr(host_mxcsr);
            return REVERB_STORAGE;
        }
    }
    Int4 *output = (Int4 *)scratch;
    unsigned char *backup = scratch + (size_t)count * sizeof(Int4);
    save_spans(backup, spans, used);

    State end = entry;
    if (qualified)
        reason = run_flush_grid(k, &layout, &coef, &end, io, output, count);
    else if (fz)
        reason = run_flush(k, &layout, &coef, &end, io, output, count);
    else
        reason = run_gradual(k, &layout, &coef, &end, io, output, count);
    if (reason) {
        restore_spans(backup, spans, used);
        if (!(reason & REVERB_OUTSIDE)) {
            /* In FZ verification, keep gradual results and DAZ so a rounded
               minimum normal is distinguishable from a smaller result. */
            _mm_setcsr(MXCSR_NEAREST_MASKED | (fz ? MXCSR_DAZ : 0));
            end = entry;
            reason = verify_samples(k, &layout, &coef, &end, io, output, count, fz);
            if (reason)
                restore_spans(backup, spans, used);
        }
    }
    _mm_setcsr(host_mxcsr);

    if (!reason) {
        commit_state(e, &layout, &end);
        commit_audio(output, io, channels, count);
        *raised = 0;
    }
    if (scratch != local)
        free(scratch);
    return (int)reason;
}

int reverb_process(const ReverbConstants *k, ReverbEffect *e, uintptr_t bias, int32_t *const io[6],
                   uint32_t channels, uint32_t count, uint32_t fz, uint32_t flags_set, uint32_t *raised)
{
    (void)flags_set;
    if (e->mute == 1) {
        memset(io[REVERB_FRONT_LEFT], 0, count * sizeof(int32_t));
        memset(io[REVERB_FRONT_RIGHT], 0, count * sizeof(int32_t));
        if (channels != 2) {
            memset(io[REVERB_REAR_LEFT], 0, count * sizeof(int32_t));
            memset(io[REVERB_REAR_RIGHT], 0, count * sizeof(int32_t));
        }
        if (channels == 6) {
            memset(io[REVERB_CENTRE], 0, count * sizeof(int32_t));
            memset(io[REVERB_LFE], 0, count * sizeof(int32_t));
        }
        *raised = 0;
        return REVERB_DONE;
    }
    return process_active(k, e, bias, io, channels, count, fz, raised);
}

#else

int reverb_process(const ReverbConstants *k, ReverbEffect *e, uintptr_t bias, int32_t *const io[6],
                   uint32_t channels, uint32_t count, uint32_t fz, uint32_t flags_set, uint32_t *raised)
{
    (void)k;
    (void)e;
    (void)bias;
    (void)io;
    (void)channels;
    (void)count;
    (void)fz;
    (void)flags_set;
    (void)raised;
    return REVERB_UNSUPPORTED;
}

#endif
