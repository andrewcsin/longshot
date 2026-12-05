#include "vfx_erows.h"

/* The Arm helpers report the boundary before rounding, including fused
   cancellation. A sum or difference of binary32 operands is a multiple
   of 2^-149, so neither can hit the interval. */
static _Thread_local int exact_fz_roundup;
#define EROWS_ON_FZ_ROUNDUP() (exact_fz_roundup = 1)
#include "erows_arm.h"
#undef EROWS_ON_FZ_ROUNDUP

#include <immintrin.h>

typedef struct {
    const unsigned char *scale, *angle, *angle_rate, *angle_factor;
    const unsigned char *offset, *offset_rate, *offset_factor;
    const unsigned char *sine, *cosine, *p, *q, *c, *d;
} ErowsInputs;

static inline uint32_t word(const unsigned char *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline uint64_t address(const unsigned char *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint32_t polynomial(const unsigned char *table, uint32_t z, int fz)
{
    uint32_t p = pa_fma(word(table + 4), pa_neg(z), word(table), fz);
    p = pa_fma(pa_neg(word(table + 8)), z, p, fz);
    p = pa_fma(word(table + 12), z, p, fz);
    p = pa_fma(pa_neg(word(table + 16)), z, p, fz);
    return pa_fma(0x3f800000, z, p, fz);
}

static int exact_rows(const ErowsInputs *in, int fz, unsigned char *out)
{
    uint32_t s[3], c[3], rows[4][4];
    exact_fz_roundup = 0;
    for (int k = 0; k < 3; ++k) {
        const int at = 4 * k;
        const uint32_t deg = pa_fma(word(in->angle + at), word(in->angle_factor + at),
                                    word(in->angle_rate + at), fz);
        const uint32_t x = pa_mul(deg, 0x3c8efa35, fz);
        const uint32_t n = pa_rint(pa_mul(x, 0x3e22f983, fz), fz);
        const uint32_t y = pa_fma(x, 0xc0c90fdb, n, fz);
        const int upper = pa_gt(y, 0x3fc90fdb, fz);
        const uint32_t reflected_upper = pa_sub(0x40490fdb, y, fz);
        const uint32_t y1 = upper ? reflected_upper : y;
        const int lower = pa_gt(0xbfc90fdb, y1, fz);
        const uint32_t reflected_lower = pa_sub(0xc0490fdb, y1, fz);
        const uint32_t y2 = lower ? reflected_lower : y1;
        const uint32_t z = pa_mul(y2, y2, fz);
        s[k] = pa_mul(y2, polynomial(in->sine, z, fz), fz);
        c[k] = polynomial(in->cosine, z, fz);
        if (upper || lower)
            c[k] = pa_neg(c[k]);
        rows[3][k] = pa_fma(word(in->offset + at), word(in->offset_factor + at),
                            word(in->offset_rate + at), fz);
    }
    rows[3][3] = 0;

    const uint32_t g0_left[] = {c[2], s[2], s[1], 0};
    const uint32_t g0_right[] = {c[1], c[1], word(in->p), word(in->p + 4)};
    const uint32_t k_left[] = {s[1], s[1], c[1], 0};
    const uint32_t k_right[] = {c[2], s[2], word(in->q), word(in->q + 4)};
    const uint32_t j[] = {s[2], c[2], 0, 0};
    const uint32_t scale0 = word(in->scale);
    const uint32_t scale1 = word(in->scale + 4);
    const uint32_t scale2 = word(in->scale + 8);
    for (int lane = 0; lane < 4; ++lane) {
        const uint32_t k = pa_mul(k_left[lane], k_right[lane], fz);
        const uint32_t g0 = pa_mul(g0_left[lane], g0_right[lane], fz);
        const uint32_t g1 = pa_add(pa_mul(k, s[0], fz),
                                  pa_mul(pa_mul(j[lane], c[0], fz), word(in->c + 4 * lane), fz), fz);
        const uint32_t g2 = pa_add(pa_mul(k, c[0], fz),
                                  pa_mul(pa_mul(j[lane], s[0], fz), word(in->d + 4 * lane), fz), fz);
        rows[0][lane] = pa_mul(g0, scale0, fz);
        rows[1][lane] = pa_mul(g1, scale1, fz);
        rows[2][lane] = pa_mul(g2, scale2, fz);
    }
    if (exact_fz_roundup)
        return 0;
    memcpy(out, rows, sizeof(rows));
    return 1;
}

#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
static inline __m128 load3(const unsigned char *p)
{
    const __m128i low = _mm_loadl_epi64((const __m128i *)p);
    return _mm_castsi128_ps(_mm_insert_epi32(low, (int)word(p + 8), 2));
}

static inline __m256 join(__m128 low, __m128 high)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(low), high, 1);
}

/* abs(bits) - 1 maps either zero above all positive magnitudes. When
   native execution first differs from Arm FZ, an operand is subnormal
   or the rounded result is subnormal or the smallest normal. Check
   those candidates with the Arm helpers before publishing any rows. */
static inline __m256i record_small(__m256i smallest, __m256 value)
{
    const __m256i bits = _mm256_castps_si256(value);
    const __m256i magnitude = _mm256_and_si256(bits, _mm256_set1_epi32(0x7fffffff));
    return _mm256_min_epu32(smallest, _mm256_sub_epi32(magnitude, _mm256_set1_epi32(1)));
}

static inline __m256 coefficient(const ErowsInputs *in, int at)
{
    return join(_mm_broadcast_ss((const float *)(in->sine + at)),
                _mm_broadcast_ss((const float *)(in->cosine + at)));
}

static inline __attribute__((always_inline)) int native_rows(const ErowsInputs *in, int fz, unsigned char *out)
{
    const __m256 sign = _mm256_set1_ps(-0.0f);
    __m256i smallest = _mm256_set1_epi32(-1);
    const __m256 base = join(load3(in->angle), load3(in->offset));
    const __m256 factor = join(load3(in->angle_factor), load3(in->offset_factor));
    const __m256 rate = join(load3(in->angle_rate), load3(in->offset_rate));
    const __m256 animated = _mm256_fmadd_ps(factor, rate, base);
    const __m128 offset = _mm256_extractf128_ps(animated, 1);
    const __m128 x = _mm_mul_ps(_mm256_castps256_ps128(animated), _mm_set1_ps(pa_f32(0x3c8efa35)));
    if (fz) {
        smallest = record_small(smallest, base);
        smallest = record_small(smallest, factor);
        smallest = record_small(smallest, rate);
    }
    /* With a nonzero integer turn count the reduction and reflections
       cancel only on a grid much coarser than the FZ boundary. With a
       zero turn count the reduction cannot introduce a new magnitude. */
    const __m128 turns = _mm_mul_ps(x, _mm_set1_ps(pa_f32(0x3e22f983)));
    const __m128 n = _mm_round_ps(turns, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    const __m128 y = _mm_fmadd_ps(_mm_set1_ps(pa_f32(0xc0c90fdb)), n, x);
    const __m128 upper = _mm_cmpgt_ps(y, _mm_set1_ps(pa_f32(0x3fc90fdb)));
    const __m128 y1 = _mm_blendv_ps(y, _mm_sub_ps(_mm_set1_ps(pa_f32(0x40490fdb)), y), upper);
    const __m128 lower = _mm_cmpgt_ps(_mm_set1_ps(pa_f32(0xbfc90fdb)), y1);
    const __m128 y2 = _mm_blendv_ps(y1, _mm_sub_ps(_mm_set1_ps(pa_f32(0xc0490fdb)), y1), lower);
    const __m128 flip = _mm_and_ps(_mm_or_ps(upper, lower), _mm256_castps256_ps128(sign));
    const __m128 square = _mm_mul_ps(y2, y2);
    const __m256 z = join(square, square);
    const __m256 a0 = coefficient(in, 0), a1 = coefficient(in, 4);
    const __m256 a2 = coefficient(in, 8), a3 = coefficient(in, 12), a4 = coefficient(in, 16);
    if (fz) {
        smallest = record_small(smallest, join(x, square));
        smallest = record_small(smallest, animated);
        smallest = record_small(smallest, a0);
        smallest = record_small(smallest, a1);
        smallest = record_small(smallest, a2);
        smallest = record_small(smallest, a3);
        smallest = record_small(smallest, a4);
    }
    const __m256 p0 = _mm256_fmadd_ps(_mm256_xor_ps(z, sign), a0, a1);
    const __m256 p1 = _mm256_fmadd_ps(z, p0, _mm256_xor_ps(a2, sign));
    const __m256 p2 = _mm256_fmadd_ps(z, p1, a3);
    const __m256 p3 = _mm256_fmadd_ps(z, p2, _mm256_xor_ps(a4, sign));
    const __m256 p4 = _mm256_fmadd_ps(z, p3, _mm256_set1_ps(1.0f));
    const __m128 s = _mm_mul_ps(y2, _mm256_castps256_ps128(p4));
    const __m128 c = _mm_xor_ps(_mm256_extractf128_ps(p4, 1), flip);
    if (fz) {
        smallest = record_small(smallest, p0);
        smallest = record_small(smallest, p1);
        smallest = record_small(smallest, p2);
        smallest = record_small(smallest, p3);
        smallest = record_small(smallest, p4);
    }

    const __m128 c2s2 = _mm_unpackhi_ps(c, s);
    const __m128 s2c2 = _mm_unpackhi_ps(s, c);
    const __m128 s1 = _mm_shuffle_ps(s, s, _MM_SHUFFLE(1, 1, 1, 1));
    const __m128 c1 = _mm_shuffle_ps(c, c, _MM_SHUFFLE(1, 1, 1, 1));
    const __m128 s0 = _mm_shuffle_ps(s, s, _MM_SHUFFLE(0, 0, 0, 0));
    const __m128 c0 = _mm_shuffle_ps(c, c, _MM_SHUFFLE(0, 0, 0, 0));
    const __m128 zero = _mm_setzero_ps();
    const __m128 p = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)in->p));
    const __m128 q = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)in->q));
    const __m128 g0 = _mm_mul_ps(_mm_movelh_ps(c2s2, _mm_unpacklo_ps(s1, zero)), _mm_movelh_ps(c1, p));
    const __m128 k = _mm_mul_ps(_mm_movelh_ps(s1, _mm_unpacklo_ps(c1, zero)), _mm_movelh_ps(c2s2, q));
    const __m128 j = _mm_movelh_ps(s2c2, zero);
    const __m128 scale = load3(in->scale);
    const __m256 scales = join(_mm_shuffle_ps(scale, scale, _MM_SHUFFLE(1, 1, 1, 1)),
                               _mm_shuffle_ps(scale, scale, _MM_SHUFFLE(2, 2, 2, 2)));
    const __m256 cd = join(_mm_loadu_ps((const float *)in->c), _mm_loadu_ps((const float *)in->d));
    const __m256 left = _mm256_mul_ps(join(k, k), join(s0, c0));
    const __m256 right0 = _mm256_mul_ps(join(j, j), join(c0, s0));
    const __m256 right = _mm256_mul_ps(right0, cd);
    const __m256 g12 = _mm256_add_ps(left, right);
    const __m128 r0 = _mm_mul_ps(g0, _mm_shuffle_ps(scale, scale, _MM_SHUFFLE(0, 0, 0, 0)));
    const __m256 r12 = _mm256_mul_ps(g12, scales);

    /* Any NaN on a used path reaches a stored lane. Recompute those calls
       with Arm operand ordering, including invalid operations. */
    const __m256 outer = join(r0, offset);
    if (fz) {
        smallest = record_small(smallest, join(s, scale));
        smallest = record_small(smallest, join(p, q));
        smallest = record_small(smallest, join(g0, k));
        smallest = record_small(smallest, cd);
        smallest = record_small(smallest, left);
        smallest = record_small(smallest, right0);
        smallest = record_small(smallest, right);
        smallest = record_small(smallest, g12);
        smallest = record_small(smallest, join(r0, turns));
        smallest = record_small(smallest, r12);
        const __m256i limit = _mm256_set1_epi32(0x007fffff);
        if (_mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_min_epu32(smallest, limit), smallest)))
            return 0;
    }
    if (_mm256_movemask_ps(_mm256_or_ps(_mm256_cmp_ps(outer, outer, _CMP_UNORD_Q),
                                       _mm256_cmp_ps(r12, r12, _CMP_UNORD_Q))))
        return 0;

    _mm_storeu_ps((float *)out, r0);
    _mm_storeu_ps((float *)(out + 16), _mm256_castps256_ps128(r12));
    _mm_storeu_ps((float *)(out + 32), _mm256_extractf128_ps(r12, 1));
    _mm_storeu_ps((float *)(out + 48), offset);
    return 1;
}
#endif

static inline int overlaps(uint64_t start, uint64_t size, uint64_t first)
{
    /* The two identical 64-byte stores start 128 bytes apart. Their
       overlap windows for the read's last byte differ by just bit 7. */
    const uint64_t distance = start + size - 1 - first;
    return (distance & ~UINT64_C(128)) < size + 63;
}

int vfx_erows(const ErowsCall *call, enum ErowsReason *reason)
{
    const ErowsRange read = call->read_range;
    const uint64_t emitter = call->emitter;
    const uint64_t rows_at = emitter + 0xa80, copy_at = emitter + 0xb00;
    const unsigned char *fields = read(emitter + 0x530, 0x44);
    if (!fields)
        goto range;
    const unsigned char *matrix = read(emitter + 0xac0, 64);
    const unsigned char *cells = read(EROWS_SINE_CELL, 16);
    if (!matrix || !cells)
        goto range;

    const uint64_t scale = address(fields), angle = address(fields + 8);
    const uint64_t angle_rate = address(fields + 16);
    const uint64_t offset = address(fields + 40), offset_rate = address(fields + 48);
    const uint64_t sine = address(cells), cosine = address(cells + 8);
    /* The fixed reads lie between Q and the end of the coefficient cells.
       Both writes fit within 192 bytes of rows_at. */
    const int near_fixed_reads = EROWS_SINE_CELL + 15 - rows_at < EROWS_SINE_CELL + 15 - EROWS_ROW_Q + 192;
    if (overlaps(scale, 12, rows_at) || overlaps(angle, 12, rows_at) ||
        overlaps(angle_rate, 12, rows_at) || overlaps(offset, 12, rows_at) ||
        overlaps(offset_rate, 12, rows_at) || overlaps(sine, 20, rows_at) ||
        overlaps(cosine, 20, rows_at) ||
        (near_fixed_reads &&
         (overlaps(EROWS_SINE_CELL, 16, rows_at) || overlaps(EROWS_ROW_P, 8, rows_at) ||
          overlaps(EROWS_ROW_Q, 8, rows_at) || overlaps(EROWS_ROW_C, 16, rows_at) ||
          overlaps(EROWS_ROW_D, 16, rows_at)))) {
        *reason = EROWS_ALIAS;
        return 0;
    }

    ErowsInputs in;
    in.scale = read(scale, 12);
    in.angle = read(angle, 12);
    in.angle_rate = read(angle_rate, 12);
    in.offset = read(offset, 12);
    in.offset_rate = read(offset_rate, 12);
    in.sine = read(sine, 20);
    in.cosine = read(cosine, 20);
    in.p = read(EROWS_ROW_P, 8);
    in.q = read(EROWS_ROW_Q, 8);
    in.c = read(EROWS_ROW_C, 16);
    in.d = read(EROWS_ROW_D, 16);
    if (!in.scale || !in.angle || !in.angle_rate || !in.offset || !in.offset_rate || !in.sine ||
        !in.cosine || !in.p || !in.q || !in.c || !in.d)
        goto range;
    in.angle_factor = fields + 24;
    in.offset_factor = fields + 56;

    const ErowsRange write = call->write_range;
    unsigned char *out = write(rows_at, 64);
    unsigned char *copy = write(copy_at, 64);
    if (!out || !copy) {
        *reason = EROWS_STORE;
        return 0;
    }

#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
    if (!(call->fz ? native_rows(&in, 1, out) : native_rows(&in, 0, out)) &&
        !exact_rows(&in, call->fz, out)) {
#else
    if (!exact_rows(&in, call->fz, out)) {
#endif
        *reason = EROWS_FZ_ROUNDUP;
        return 0;
    }
    memcpy(copy, matrix, 64);
    *reason = EROWS_DONE;
    return 1;

range:
    *reason = EROWS_RANGE;
    return 0;
}
