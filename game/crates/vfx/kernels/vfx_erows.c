#include "vfx_erows.h"

#include <immintrin.h>
#include <string.h>

static _Thread_local int fz_roundup;
#define EROWS_ON_FZ_ROUNDUP() (fz_roundup = 1)
#include "erows_arm.h"

enum {
    RAD = 0x3c8efa35, INV = 0x3e22f983, TAU = 0x40c90fdb,
    HALF = 0x3fc90fdb, PI = 0x40490fdb, ONE = 0x3f800000
};

typedef struct {
    const unsigned char *fields;
    const void *scale, *angle, *angle_rate, *offset, *offset_rate;
    const void *sine, *cosine, *p, *q, *c, *d;
} Inputs;

static inline uint32_t word(const void *p, unsigned lane)
{
    uint32_t value;
    memcpy(&value, (const unsigned char *)p + 4 * lane, sizeof value);
    return value;
}

static inline uint64_t address(const void *p, unsigned offset)
{
    uint64_t value;
    memcpy(&value, (const unsigned char *)p + offset, sizeof value);
    return value;
}

/* Distances are modulo 2^64. For these short reads, clearing bit 7 folds
   the overlap windows for the two writes onto the same unsigned interval. */
static inline int overlaps(uint64_t src, uint64_t size, uint64_t rows)
{
    const uint64_t last = src - rows + size - 1;
    return (last & ~UINT64_C(128)) < size + 63;
}

static uint32_t polynomial(const void *coeff, uint32_t z, int fz)
{
    uint32_t p = pa_fma(word(coeff, 1), pa_neg(z), word(coeff, 0), fz);
    p = pa_fma(pa_neg(word(coeff, 2)), z, p, fz);
    p = pa_fma(word(coeff, 3), z, p, fz);
    p = pa_fma(pa_neg(word(coeff, 4)), z, p, fz);
    return pa_fma(ONE, z, p, fz);
}

static __attribute__((noinline)) int exact_rows(const Inputs *in, int fz, void *dest)
{
    uint32_t sin[3], cos[3], out[4][4];
    fz_roundup = 0;
    for (unsigned k = 0; k < 3; ++k) {
        const uint32_t deg = pa_fma(word(in->angle, k), word(in->fields + 24, k),
                                    word(in->angle_rate, k), fz);
        const uint32_t x = pa_mul(deg, RAD, fz);
        const uint32_t n = pa_rint(pa_mul(x, INV, fz), fz);
        const uint32_t y = pa_fma(x, pa_neg(TAU), n, fz);
        const int g = pa_gt(y, HALF, fz);
        const uint32_t reflected_high = pa_sub(PI, y, fz);
        const uint32_t y1 = g ? reflected_high : y;
        const int l = pa_gt(pa_neg(HALF), y1, fz);
        const uint32_t reflected_low = pa_sub(pa_neg(PI), y1, fz);
        const uint32_t y2 = l ? reflected_low : y1;
        const uint32_t z = pa_mul(y2, y2, fz);
        sin[k] = pa_mul(y2, polynomial(in->sine, z, fz), fz);
        const uint32_t c = polynomial(in->cosine, z, fz);
        cos[k] = (g || l) ? pa_neg(c) : c;
        out[3][k] = pa_fma(word(in->offset, k), word(in->fields + 56, k),
                           word(in->offset_rate, k), fz);
    }

    /* The unused trig lane has y2 = z = +0. Its fused steps either
       preserve an already flushed addend or produce a zero or NaN. */
    out[3][3] = 0;
    const uint32_t g0_left[] = {cos[2], sin[2], sin[1], 0};
    const uint32_t g0_right[] = {cos[1], cos[1], word(in->p, 0), word(in->p, 1)};
    const uint32_t k_left[] = {sin[1], sin[1], cos[1], 0};
    const uint32_t k_right[] = {cos[2], sin[2], word(in->q, 0), word(in->q, 1)};
    const uint32_t j[] = {sin[2], cos[2], 0, 0};
    const uint32_t sc0 = word(in->scale, 0), sc1 = word(in->scale, 1), sc2 = word(in->scale, 2);
    for (unsigned lane = 0; lane < 4; ++lane) {
        const uint32_t g0 = pa_mul(g0_left[lane], g0_right[lane], fz);
        const uint32_t k = pa_mul(k_left[lane], k_right[lane], fz);
        const uint32_t c = pa_mul(pa_mul(j[lane], cos[0], fz), word(in->c, lane), fz);
        const uint32_t d = pa_mul(pa_mul(j[lane], sin[0], fz), word(in->d, lane), fz);
        out[0][lane] = pa_mul(g0, sc0, fz);
        out[1][lane] = pa_mul(pa_add(pa_mul(k, sin[0], fz), c, fz), sc1, fz);
        out[2][lane] = pa_mul(pa_add(pa_mul(k, cos[0], fz), d, fz), sc2, fz);
    }
    if (fz_roundup)
        return 0;
    memcpy(dest, out, sizeof out);
    return 1;
}

#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
static inline __m128 load2(const void *p)
{
    return _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
}

static inline __m128 load3(const void *p)
{
    return _mm_castsi128_ps(_mm_insert_epi32(_mm_castps_si128(load2(p)), (int)word(p, 2), 2));
}

static inline __m256 pair(__m128 low, __m128 high)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(low), high, 1);
}

static inline __m256i magnitude(__m256 v)
{
    return _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(0x7fffffff));
}

/* Encode zero as UINT32_MAX, and every positive magnitude as itself minus one. */
static inline __m256i nonzero(__m256 v)
{
    return _mm256_add_epi32(magnitude(v), _mm256_set1_epi32(-1));
}

static inline int below(__m256i values, uint32_t limit)
{
    const __m256i floor = _mm256_set1_epi32((int)limit - 1);
    const __m256i clamped = _mm256_min_epu32(values, floor);
    return !_mm256_testc_si256(clamped, floor);
}

static inline int has_nan(__m256 a, __m256 b)
{
    const __m256 av = _mm256_cmp_ps(a, a, _CMP_UNORD_Q);
    const __m256 bv = _mm256_cmp_ps(b, b, _CMP_UNORD_Q);
    return _mm256_movemask_ps(_mm256_or_ps(av, bv));
}

#define DUP(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))
#define DUP_PAIR(v, i) _mm256_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))

static __attribute__((always_inline)) inline int fast_rows(const Inputs *in, int fz, void *dest)
{
    const __m256 base = pair(load3(in->angle), load3(in->offset));
    const __m256 factor = pair(load3(in->fields + 24), load3(in->fields + 56));
    const __m256 rate = pair(load3(in->angle_rate), load3(in->offset_rate));
    if (fz) {
        const __m256i minimum = _mm256_min_epu32(nonzero(base),
                                  _mm256_min_epu32(nonzero(factor), nonzero(rate)));
        /* Inputs >= 2^-30 are multiples of 2^-53. Nonzero fused results are
           at least 2^-106, leaving room for multiplication by RAD and INV. */
        if (below(minimum, 0x30800000u))
            return 0;
    }

    const __m256 animated = _mm256_fmadd_ps(factor, rate, base);
    const __m128 x = _mm_mul_ps(_mm256_castps256_ps128(animated), _mm_set1_ps(pa_f32(RAD)));
    const __m128 n = _mm_round_ps(_mm_mul_ps(x, _mm_set1_ps(pa_f32(INV))),
                                  _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    /* A nonzero integer n makes TAU*n a multiple of 2^-21. Near cancellation
       x is at least 1 in magnitude, so the reduced value cannot be tiny. */
    const __m128 y = _mm_fmadd_ps(_mm_set1_ps(pa_f32(TAU) * -1.0f), n, x);
    const __m128 g = _mm_cmpgt_ps(y, _mm_set1_ps(pa_f32(HALF)));
    const __m128 y1 = _mm_blendv_ps(y, _mm_sub_ps(_mm_set1_ps(pa_f32(PI)), y), g);
    const __m128 l = _mm_cmpgt_ps(_mm_set1_ps(-pa_f32(HALF)), y1);
    const __m128 y2 = _mm_blendv_ps(y1, _mm_sub_ps(_mm_set1_ps(-pa_f32(PI)), y1), l);

    const __m256 coeff = pair(_mm_loadu_ps(in->sine), _mm_loadu_ps(in->cosine));
    const __m256 tail = pair(_mm_set1_ps(pa_f32(word(in->sine, 4))),
                            _mm_set1_ps(pa_f32(word(in->cosine, 4))));
    const __m256 c_d = pair(_mm_loadu_ps(in->c), _mm_loadu_ps(in->d));
    const __m128 p = load2(in->p), q = load2(in->q), scale = load3(in->scale);
    if (fz) {
        const __m256i coeff_min = _mm256_min_epu32(magnitude(coeff), magnitude(tail));
        const __m256i row_min = _mm256_min_epu32(nonzero(c_d),
                   _mm256_min_epu32(nonzero(pair(p, q)), nonzero(pair(scale, scale))));
        /* A near cancellation against a coefficient >= 2^-31 has a product
           at least half as large, with at most 48 significant bits. Its
           nonzero difference is at least 2^-79. With |y2| >= 2^-38 or zero,
           neither the squared argument nor the final sine can be tiny. */
        if (_mm256_movemask_epi8(_mm256_cmpgt_epi32(_mm256_set1_epi32(0x30000000), coeff_min))
                || below(nonzero(pair(y2, y2)), 0x2c800000u) || below(row_min, 0x3b800000u))
            return 0;
    }

    const __m128 zz = _mm_mul_ps(y2, y2);
    const __m256 z = pair(zz, zz), sign = _mm256_set1_ps(-0.0f);
    __m256 poly = _mm256_fmadd_ps(_mm256_xor_ps(z, sign), DUP_PAIR(coeff, 0), DUP_PAIR(coeff, 1));
    poly = _mm256_fmadd_ps(z, poly, _mm256_xor_ps(DUP_PAIR(coeff, 2), sign));
    poly = _mm256_fmadd_ps(z, poly, DUP_PAIR(coeff, 3));
    poly = _mm256_fmadd_ps(z, poly, _mm256_xor_ps(tail, sign));
    poly = _mm256_fmadd_ps(z, poly, _mm256_set1_ps(1.0f));
    const __m128 s = _mm_mul_ps(y2, _mm256_castps256_ps128(poly));
    const __m128 c = _mm_xor_ps(_mm256_extractf128_ps(poly, 1),
                               _mm_and_ps(_mm_or_ps(g, l), _mm_set1_ps(-0.0f)));
    if (fz && below(nonzero(pair(s, c)), 0x2c800000u))
        return 0;

    const __m128 zero = _mm_setzero_ps();
    const __m128 c2_s2 = _mm_unpackhi_ps(c, s);
    const __m128 g0_left = _mm_insert_ps(c2_s2, s, _MM_MK_INSERTPS_NDX(1, 2, 8));
    const __m128 g0_right = _mm_movelh_ps(DUP(c, 1), p);
    const __m128 k_left = _mm_insert_ps(DUP(s, 1), c, _MM_MK_INSERTPS_NDX(1, 2, 8));
    const __m128 k_right = _mm_movelh_ps(c2_s2, q);
    const __m128 g0 = _mm_mul_ps(g0_left, g0_right);
    const __m128 k = _mm_mul_ps(k_left, k_right);
    const __m128 j = _mm_shuffle_ps(c2_s2, zero, _MM_SHUFFLE(0, 0, 0, 1));
    const __m128 s0 = DUP(s, 0), c0 = DUP(c, 0);
    /* The primary term can have three trig factors and reach 2^-114.
       A nonzero secondary term is at least 2^-84. Near cancellation
       both terms are at least 2^-85, hence multiples of 2^-108.
       The final scale is zero or at least 2^-8. */
    const __m256 st = pair(s0, c0);
    const __m256 ct = _mm256_permute2f128_ps(st, st, 1);
    const __m256 secondary = _mm256_mul_ps(_mm256_mul_ps(pair(j, j), ct), c_d);
    const __m256 g12 = _mm256_add_ps(_mm256_mul_ps(pair(k, k), st), secondary);
    const __m256 r12 = _mm256_mul_ps(g12, pair(DUP(scale, 1), DUP(scale, 2)));
    const __m128 r0 = _mm_mul_ps(g0, DUP(scale, 0));
    const __m256 r0_offset = pair(r0, _mm256_extractf128_ps(animated, 1));
    /* A NaN on a used path propagates to the output. Recompute there to
       preserve Arm's payload order and its default NaN for invalid ops. */
    if (has_nan(r12, r0_offset))
        return 0;
    _mm_storeu_ps(dest, r0);
    _mm256_storeu_ps((float *)dest + 4, r12);
    _mm_storeu_ps((float *)dest + 12, _mm256_extractf128_ps(animated, 1));
    return 1;
}
#endif

int vfx_erows(const ErowsCall *call, enum ErowsReason *reason)
{
    const uint64_t emitter = call->emitter;
    const uint64_t rows = emitter + 0xa80;
    const ErowsRange read = call->read_range;
    Inputs in;
    in.fields = read(emitter + 0x530, 0x44);
    if (!in.fields)
        goto range;
    const void *cells = read(EROWS_SINE_CELL, 16);
    if (!cells)
        goto range;

    const uint64_t sc = address(in.fields, 0), ab = address(in.fields, 8), ar = address(in.fields, 16);
    const uint64_t ob = address(in.fields, 40), orate = address(in.fields, 48);
    const uint64_t sn = address(cells, 0), cs = address(cells, 8);
    if (overlaps(sc, 12, rows) | overlaps(ab, 12, rows) | overlaps(ar, 12, rows)
            | overlaps(ob, 12, rows) | overlaps(orate, 12, rows)
            | overlaps(sn, 20, rows) | overlaps(cs, 20, rows))
        goto alias;

    /* The fixed reads all lie in this span. Check them individually only
       when at least one of the written intervals meets the span. */
    if (EROWS_SINE_CELL + 15 - rows < EROWS_SINE_CELL + 16 - EROWS_ROW_Q + 191
            && (overlaps(EROWS_SINE_CELL, 16, rows) | overlaps(EROWS_ROW_P, 8, rows)
                | overlaps(EROWS_ROW_Q, 8, rows) | overlaps(EROWS_ROW_C, 16, rows)
                | overlaps(EROWS_ROW_D, 16, rows)))
        goto alias;

    in.scale = read(sc, 12);
    in.angle = read(ab, 12);
    in.angle_rate = read(ar, 12);
    in.offset = read(ob, 12);
    in.offset_rate = read(orate, 12);
    in.sine = read(sn, 20);
    in.cosine = read(cs, 20);
    in.p = read(EROWS_ROW_P, 8);
    in.q = read(EROWS_ROW_Q, 8);
    in.c = read(EROWS_ROW_C, 16);
    in.d = read(EROWS_ROW_D, 16);
    const void *matrix = read(emitter + 0xac0, 64);
    if (!in.scale || !in.angle || !in.angle_rate || !in.offset || !in.offset_rate
            || !in.sine || !in.cosine || !in.p || !in.q || !in.c || !in.d || !matrix)
        goto range;

    const ErowsRange write = call->write_range;
    void *out = write(rows, 64);
    void *copy = write(emitter + 0xb00, 64);
    if (!out || !copy) {
        *reason = EROWS_STORE;
        return 0;
    }

    const int fz = call->fz;
#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
    if (!(fz ? fast_rows(&in, 1, out) : fast_rows(&in, 0, out)))
#endif
    {
        if (!exact_rows(&in, fz, out)) {
            *reason = EROWS_FZ_ROUNDUP;
            return 0;
        }
    }
    memcpy(copy, matrix, 64);
    *reason = EROWS_DONE;
    return 1;

range:
    *reason = EROWS_RANGE;
    return 0;
alias:
    *reason = EROWS_ALIAS;
    return 0;
}
