#include "physics_bodybox.h"

#include <immintrin.h>
#include <string.h>

typedef unsigned char Byte;
typedef __m128 F4;
typedef __m128i I4;

#if defined(__GNUC__) || defined(__clang__)
#define INLINE static inline __attribute__((always_inline))
#else
#define INLINE static inline
#endif

enum { RECHECK_FLOATS = 2 };

typedef struct {
    I4 bad, least, greatest;
    int precise;
} FloatCheck;

static inline F4 fbits(uint32_t bits)
{
    return _mm_castsi128_ps(_mm_set1_epi32((int32_t)bits));
}

static inline F4 abs4(F4 x)
{
    return _mm_and_ps(x, fbits(0x7fffffff));
}

static inline F4 splat0(F4 x) { return _mm_shuffle_ps(x, x, 0x00); }
static inline F4 splat1(F4 x) { return _mm_shuffle_ps(x, x, 0x55); }
static inline F4 splat2(F4 x) { return _mm_shuffle_ps(x, x, 0xaa); }
static inline F4 splat3(F4 x) { return _mm_shuffle_ps(x, x, 0xff); }
static inline F4 xyz(F4 x) { return _mm_shuffle_ps(x, x, 0xa4); }
static inline F4 pair(F4 x) { return _mm_shuffle_ps(x, x, 0x04); }

static inline I4 magnitude(F4 x)
{
    return _mm_castps_si128(abs4(x));
}

INLINE F4 result(FloatCheck *check, F4 x)
{
    I4 bits = magnitude(x);
    I4 biased = _mm_add_epi32(bits, _mm_set1_epi32(INT32_MAX));
    /*
     * Rebase the nonzero encodings into signed order, leaving zero last.
     * In the high halfword, the smallest normal then falls immediately
     * below its successor. The low halfwords of both reductions are ignored.
     */
    check->least = _mm_min_epi16(check->least, biased);
    check->greatest = _mm_max_epi16(check->greatest, bits);
    return x;
}

INLINE F4 ordinary_input(FloatCheck *check, F4 x)
{
    I4 bits = magnitude(x);
    I4 biased = _mm_add_epi32(bits, _mm_set1_epi32(INT32_MAX));
    I4 subnormal = _mm_cmpgt_epi32(_mm_set1_epi32(INT32_MIN + 0x007fffff), biased);
    I4 nonfinite = _mm_cmpgt_epi32(bits, _mm_set1_epi32(0x7f7fffff));
    check->bad = _mm_or_si128(check->bad, _mm_or_si128(subnormal, nonfinite));
    return x;
}

INLINE F4 input(FloatCheck *check, F4 x)
{
    return check->precise ? ordinary_input(check, x) : result(check, x);
}

INLINE F4 add(FloatCheck *check, F4 a, F4 b)
{
    F4 x = _mm_add_ps(a, b);
    return check->precise ? result(check, x) : x;
}

INLINE F4 sub(FloatCheck *check, F4 a, F4 b)
{
    F4 x = _mm_sub_ps(a, b);
    return check->precise ? result(check, x) : x;
}

INLINE F4 mul(FloatCheck *check, F4 a, F4 b) { return result(check, _mm_mul_ps(a, b)); }

INLINE F4 add0(FloatCheck *check, F4 a, F4 b)
{
    F4 x = _mm_add_ss(a, b);
    if (check->precise)
        result(check, splat0(x));
    return x;
}

INLINE F4 mul0(FloatCheck *check, F4 a, F4 b)
{
    F4 x = _mm_mul_ss(a, b);
    result(check, splat0(x));
    return x;
}

INLINE F4 sqrt0(FloatCheck *check, F4 x)
{
    return result(check, splat0(_mm_sqrt_ss(x)));
}

static inline F4 min4(F4 a, F4 b)
{
    return _mm_or_ps(_mm_min_ps(a, b), _mm_min_ps(b, a));
}

static inline F4 max4(F4 a, F4 b)
{
    return _mm_and_ps(_mm_max_ps(a, b), _mm_max_ps(b, a));
}

static inline int all(F4 mask)
{
    return (_mm_movemask_ps(mask) & 7) == 7;
}

static inline int positive(F4 x)
{
    return _mm_comigt_ss(x, _mm_setzero_ps());
}

INLINE int float_error(const FloatCheck *check)
{
    I4 nonfinite = _mm_cmpgt_epi16(check->greatest, _mm_set1_epi16(0x7f7f));
    if (_mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(check->bad, nonfinite))))
        return PHYSICS_BODYBOX_FLOAT;

    if (check->precise) {
        I4 tiny = _mm_cmpgt_epi16(_mm_set1_epi16((int16_t)0x8080), check->least);
        return _mm_movemask_ps(_mm_castsi128_ps(tiny)) ? PHYSICS_BODYBOX_FLOAT : 0;
    }
    /*
     * Inputs to the single sums, including products, square roots and
     * narrowings, are zero or between 2^-102 and 2^90 in magnitude. Their
     * sums preserve the grid of multiples of 2^-125. The longest chain
     * of sums between checked values is shorter than 30 operations, so
     * even the worst growth by a factor of two per sum stays finite.
     */
    I4 tiny = _mm_cmpgt_epi16(_mm_set1_epi16((int16_t)0x8c80), check->least);
    I4 large = _mm_cmpgt_epi16(check->greatest, _mm_set1_epi16(0x6c7f));
    return _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(tiny, large))) ? RECHECK_FLOATS : 0;
}

static inline uint16_t load16(const Byte *p)
{
    uint16_t x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline uint32_t load32(const Byte *p)
{
    uint32_t x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline uint64_t load64(const Byte *p)
{
    uint64_t x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline float load_float(const Byte *p)
{
    float x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline void store16(Byte *p, uint16_t x) { memcpy(p, &x, sizeof x); }
static inline void store32(Byte *p, uint32_t x) { memcpy(p, &x, sizeof x); }
static inline void store64(Byte *p, uint64_t x) { memcpy(p, &x, sizeof x); }

static inline F4 read4(const Byte *p)
{
    F4 x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline F4 read3(const Byte *p)
{
    F4 xy = _mm_castsi128_ps(_mm_cvtsi64_si128((int64_t)load64(p)));
    F4 z = _mm_set_ss(load_float(p + 8));
    return _mm_shuffle_ps(xy, z, 0x04);
}

static inline F4 read2(const Byte *p)
{
    return pair(_mm_castsi128_ps(_mm_cvtsi64_si128((int64_t)load64(p))));
}

static inline F4 read1(const Byte *p)
{
    return _mm_set1_ps(load_float(p));
}

static inline void store3(Byte *p, F4 x)
{
    float z = _mm_cvtss_f32(splat2(x));
    memcpy(p, &x, 8);
    memcpy(p + 8, &z, 4);
}

/*
 * The unused fourth lane of every spatial vector duplicates a live lane.
 * This lets the packed arithmetic use the same domain checks in all lanes.
 */
static inline __m128d read_double2(const Byte *p)
{
    __m128d x;
    memcpy(&x, p, sizeof x);
    return x;
}

static inline __m128d read_double1(const Byte *p)
{
    double x;
    memcpy(&x, p, sizeof x);
    return _mm_set1_pd(x);
}

#ifdef __AVX2__
typedef __m256d D3;
INLINE D3 double3(const Byte *p)
{
    return _mm256_set_m128d(read_double1(p + 16), read_double2(p));
}
INLINE D3 widen(F4 x) { return _mm256_cvtps_pd(x); }
INLINE F4 narrow(D3 x) { return _mm256_cvtpd_ps(x); }
INLINE D3 dadd(D3 a, D3 b) { return _mm256_add_pd(a, b); }
INLINE D3 dsub(D3 a, D3 b) { return _mm256_sub_pd(a, b); }

INLINE void check_double(FloatCheck *check, D3 x, int rounded)
{
    __m256i magnitude = _mm256_and_si256(_mm256_castpd_si256(x), _mm256_set1_epi64x(INT64_MAX));
    __m256i biased = _mm256_add_epi64(magnitude, _mm256_set1_epi64x(INT64_MAX));
    int64_t bound = check->precise ? INT64_C(0x000fffffffffffff) + rounded
                                   : INT64_C(0x2d2fffffffffffff);
    __m256i small = _mm256_cmpgt_epi64(_mm256_set1_epi64x(INT64_MIN + bound), biased);
    __m256i bad = _mm256_cmpgt_epi64(magnitude, _mm256_set1_epi64x(INT64_C(0x7fefffffffffffff)));
    if (check->precise)
        bad = _mm256_or_si256(bad, small);
    else
        check->least = _mm_min_epi16(check->least,
            _mm_xor_si128(_mm_or_si128(_mm256_castsi256_si128(small), _mm256_extracti128_si256(small, 1)),
                         _mm_set1_epi32(INT32_MAX)));
    check->bad = _mm_or_si128(check->bad,
                            _mm_or_si128(_mm256_castsi256_si128(bad), _mm256_extracti128_si256(bad, 1)));
}

INLINE D3 outward(D3 x, int upper)
{
    __m256i step = _mm256_set1_epi64x(INT64_C(1) << 28);
    __m256d positive_side = upper ? _mm256_cmp_pd(x, _mm256_setzero_pd(), _CMP_GT_OQ)
                                 : _mm256_cmp_pd(x, _mm256_setzero_pd(), _CMP_LT_OQ);
    __m256i delta = _mm256_sub_epi64(_mm256_and_si256(_mm256_castpd_si256(positive_side),
                                                   _mm256_add_epi64(step, step)), step);
    delta = _mm256_and_si256(delta, _mm256_castpd_si256(_mm256_cmp_pd(x, _mm256_setzero_pd(), _CMP_NEQ_OQ)));
    return _mm256_castsi256_pd(_mm256_add_epi64(_mm256_castpd_si256(x), delta));
}
#else
typedef struct { __m128d xy, zz; } D3;
INLINE D3 double3(const Byte *p)
{
    return (D3){read_double2(p), read_double1(p + 16)};
}
INLINE D3 widen(F4 x)
{
    return (D3){_mm_cvtps_pd(x), _mm_cvtps_pd(_mm_movehl_ps(x, x))};
}
INLINE F4 narrow(D3 x)
{
    return _mm_movelh_ps(_mm_cvtpd_ps(x.xy), _mm_cvtpd_ps(x.zz));
}
INLINE D3 dadd(D3 a, D3 b)
{
    return (D3){_mm_add_pd(a.xy, b.xy), _mm_add_pd(a.zz, b.zz)};
}
INLINE D3 dsub(D3 a, D3 b)
{
    return (D3){_mm_sub_pd(a.xy, b.xy), _mm_sub_pd(a.zz, b.zz)};
}
INLINE void check_double2(FloatCheck *check, __m128d x, int rounded)
{
    __m128d magnitude = _mm_and_pd(x, _mm_castsi128_pd(_mm_set1_epi64x(INT64_MAX)));
    int64_t bound = check->precise ? INT64_C(0x0010000000000000) + rounded
                                   : INT64_C(0x2d30000000000000);
    __m128d tiny = _mm_castsi128_pd(_mm_set1_epi64x(bound));
    __m128d nonzero = _mm_cmpneq_pd(magnitude, _mm_setzero_pd());
    __m128d small = _mm_and_pd(_mm_cmplt_pd(magnitude, tiny), nonzero);
    __m128d bad = _mm_cmpnle_pd(magnitude, _mm_castsi128_pd(_mm_set1_epi64x(INT64_C(0x7fefffffffffffff))));
    if (check->precise)
        bad = _mm_or_pd(bad, small);
    else
        check->least = _mm_min_epi16(check->least,
            _mm_xor_si128(_mm_castpd_si128(small), _mm_set1_epi32(INT32_MAX)));
    check->bad = _mm_or_si128(check->bad, _mm_castpd_si128(bad));
}
INLINE void check_double(FloatCheck *check, D3 x, int rounded)
{
    check_double2(check, x.xy, rounded);
    check_double2(check, x.zz, rounded);
}
INLINE __m128d outward2(__m128d x, int upper)
{
    I4 step = _mm_set1_epi64x(INT64_C(1) << 28);
    __m128d positive_side = upper ? _mm_cmpgt_pd(x, _mm_setzero_pd())
                                 : _mm_cmplt_pd(x, _mm_setzero_pd());
    I4 delta = _mm_sub_epi64(_mm_and_si128(_mm_castpd_si128(positive_side),
                                         _mm_add_epi64(step, step)), step);
    delta = _mm_and_si128(delta, _mm_castpd_si128(_mm_cmpneq_pd(x, _mm_setzero_pd())));
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(x), delta));
}
INLINE D3 outward(D3 x, int upper)
{
    return (D3){outward2(x.xy, upper), outward2(x.zz, upper)};
}
#endif

/*
 * Each double sum has at least one widened single. In the fast check the
 * state doubles are zero or at least 2^-300 in magnitude, so all operands
 * are multiples of 2^-352. Adding or subtracting singles stays on that
 * grid and cannot overflow a finite double under round-to-nearest.
 */
INLINE D3 dplus(FloatCheck *check, D3 a, D3 b)
{
    D3 r = dadd(a, b);
    if (check->precise)
        check_double(check, r, 1);
    return r;
}

INLINE D3 dminus(FloatCheck *check, D3 a, D3 b)
{
    D3 r = dsub(a, b);
    if (check->precise)
        check_double(check, r, 1);
    return r;
}

INLINE F4 corner(FloatCheck *check, D3 x, int upper)
{
    D3 adjusted = outward(x, upper);
    /* A zero corner can keep its sign without materializing the tiny double. */
    if (check->precise)
        check_double(check, adjusted, 0);
    return result(check, narrow(adjusted));
}

typedef struct {
    F4 row[3], high, low, centre;
} Transform;

typedef struct {
    F4 lower, upper;
} Box;

INLINE F4 project(FloatCheck *check, const Transform *tr, F4 point, int check_products)
{
    F4 a = _mm_mul_ps(tr->row[0], splat0(point));
    F4 b = _mm_mul_ps(tr->row[1], splat1(point));
    F4 c = _mm_mul_ps(tr->row[2], splat2(point));
    if (check_products) {
        result(check, a);
        result(check, b);
        result(check, c);
    }
    return add(check, c, add(check, a, b));
}

INLINE F4 rotate(FloatCheck *check, const Transform *tr, F4 point)
{
    return project(check, tr, point, 1);
}

INLINE F4 relative(FloatCheck *check, F4 m, F4 o)
{
    F4 signs = _mm_castsi128_ps(_mm_setr_epi32(INT32_MIN, INT32_MIN, INT32_MIN, 0));
    F4 q = _mm_xor_ps(o, signs);
    F4 a = mul(check, _mm_shuffle_ps(m, m, 0xd2), _mm_shuffle_ps(q, q, 0xc9));
    F4 b = mul(check, _mm_shuffle_ps(m, m, 0x2d), _mm_shuffle_ps(q, q, 0x36));
    F4 c = mul(check, _mm_shuffle_ps(m, m, 0x87), _mm_shuffle_ps(q, q, 0x9c));
    F4 d = mul(check, _mm_shuffle_ps(m, m, 0x78), _mm_shuffle_ps(q, q, 0x63));
    return _mm_xor_ps(sub(check, sub(check, a, b), add(check, c, d)), signs);
}

INLINE void rebuild(FloatCheck *check, Transform *tr, F4 u, D3 pos)
{
    F4 v = xyz(u);
    F4 t = add(check, v, v);
    F4 tx = mul(check, t, splat0(u));                          /* xx yx zx zx */
    F4 ty = mul(check, _mm_shuffle_ps(t, t, 0xa5), splat1(u));  /* yy yy zy zy */
    F4 tw = mul(check, t, splat3(u));                          /* xw yw zw zw */
    F4 zz = mul(check, splat2(u), splat2(t));
    F4 diagonal = sub(check, _mm_set1_ps(1.0f), _mm_shuffle_ps(zz, tx, 0x00));
    diagonal = sub(check, diagonal, _mm_shuffle_ps(_mm_unpacklo_ps(ty, tx), ty, 0x04));

    F4 xy_xz_yz = _mm_shuffle_ps(tx, ty, 0xa9);               /* yx zx zy zy */
    F4 wz_wy_wx = _mm_shuffle_ps(tw, tw, 0x06);                /* zw yw xw xw */
    F4 plus = add(check, xy_xz_yz, wz_wy_wx);
    F4 minus = sub(check, xy_xz_yz, wz_wy_wx);

    tr->row[0] = _mm_shuffle_ps(_mm_unpacklo_ps(diagonal, plus), minus, 0x54);
    tr->row[1] = _mm_shuffle_ps(_mm_unpacklo_ps(minus, splat1(diagonal)), plus, 0xa4);
    tr->row[2] = _mm_shuffle_ps(_mm_unpacklo_ps(splat1(plus), splat2(minus)), diagonal, 0xa4);

    D3 precise = dminus(check, pos, widen(rotate(check, tr, tr->centre)));
    tr->high = result(check, narrow(precise));
    tr->low = result(check, narrow(dminus(check, precise, widen(tr->high))));
}

INLINE F4 squared_length(FloatCheck *check, F4 v)
{
    F4 q = mul(check, v, v);
    return add0(check, splat2(q), add0(check, q, splat1(q)));
}

INLINE F4 byte_factor(FloatCheck *check, uint8_t k, F4 scale)
{
    F4 f = mul(check, _mm_set1_ps((float)k), fbits(0x3b808081));
    return mul(check, add(check, f, _mm_setzero_ps()), scale);
}

static inline uint32_t pack_u16_pair(I4 x)
{
    uint32_t a = (uint16_t)_mm_cvtsi128_si32(x);
    uint32_t b = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(x, 4));
    return a | (b << 16);
}

INLINE uint32_t quantized_speeds(FloatCheck *check, F4 first, F4 second, F4 factor,
                                        F4 time, F4 cap, F4 added, F4 scale, uint16_t *speed_c)
{
    F4 p = mul(check, first, factor);
    F4 q = mul(check, p, p);
    F4 len = sqrt0(check, add0(check, add0(check, q, splat1(q)), splat2(q)));
    q = mul(check, second, second);
    F4 wide = sqrt0(check, add0(check, add0(check, q, add0(check, splat1(q), splat2(q))), added));
    F4 capped = min4(len, cap);
    F4 aw = mul0(check, factor, wide);
    F4 base = mul0(check, capped, scale);
    F4 ab = _mm_unpacklo_ps(add0(check, base, aw), base);
    F4 value = _mm_movelh_ps(ab, capped);
    F4 multiplier = _mm_movelh_ps(time, fbits(0x4722f8e0));
    F4 raw = add(check, mul(check, multiplier, value), fbits(0x3f7fbe77));
    /*
     * In the unsigned lanes all negative integers become -1 before
     * conversion, whose low halfword is the required 65535.
     */
    F4 floor = _mm_setr_ps(-1.0f, -2147483648.0f, -1.0f, -1.0f);
    I4 quantized = _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(raw, floor), _mm_set1_ps(65535.0f)));
    *speed_c = (uint16_t)_mm_cvtsi128_si32(_mm_srli_si128(quantized, 8));
    return pack_u16_pair(quantized);
}

INLINE uint32_t quantized_margins(FloatCheck *check, F4 turn, F4 margin, F4 time, F4 time_b,
                                 int *saturated)
{
    /*
     * turn is (turn, turnB, turn, turn) and margin is (m0, m1, m0, m0).
     * Lanes of raw are valueA, valueB, valueA2, valueB2. For a finite
     * binary32, trunc(x) < 0 exactly when x <= -1, and trunc(x) > 65535
     * exactly when x >= 65536.
     */
    F4 sums = add(check, turn, margin);
    F4 left = _mm_unpacklo_ps(sums, margin);
    F4 raw = mul(check, left, _mm_movelh_ps(time, time_b));
    F4 below = _mm_cmple_ps(raw, _mm_set1_ps(-1.0f));
    F4 above = _mm_cmpge_ps(raw, _mm_set1_ps(65536.0f));
    *saturated = _mm_movemask_ps(_mm_or_ps(below, above)) != 0;
    F4 clamped = _mm_min_ps(_mm_max_ps(raw, _mm_setzero_ps()), _mm_set1_ps(65535.0f));
    return pack_u16_pair(_mm_cvttps_epi32(clamped));
}

INLINE F4 abs_extent(FloatCheck *check, const F4 rows[3], F4 ex)
{
    F4 x = abs4(mul(check, rows[0], splat0(ex)));
    F4 y = abs4(mul(check, rows[1], splat1(ex)));
    F4 z = abs4(mul(check, rows[2], splat2(ex)));
    return add(check, z, add(check, x, y));
}

INLINE Box double_box(FloatCheck *check, D3 pos, F4 extent)
{
    D3 e = widen(extent);
    return (Box){corner(check, dminus(check, pos, e), 0),
                 corner(check, dplus(check, pos, e), 1)};
}

INLINE Box inline_box(FloatCheck *check, const Transform *tr, unsigned bytes, F4 scale, F4 k)
{
    I4 n = _mm_setr_epi32((bytes >> 8) & 255, (bytes >> 16) & 255, bytes >> 24, bytes >> 24);
    F4 ex = mul(check, mul(check, k, scale), _mm_cvtepi32_ps(n));
    F4 extent = abs_extent(check, tr->row, ex);
    F4 use_scale = _mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(extent), _mm_castps_si128(scale)));
    extent = _mm_or_ps(_mm_and_ps(use_scale, scale), _mm_andnot_ps(use_scale, extent));
    D3 pos = dplus(check, widen(tr->high), widen(tr->low));
    return double_box(check, dplus(check, pos, widen(rotate(check, tr, tr->centre))), extent);
}

INLINE Box oriented_box(FloatCheck *check, const Transform *tr, const Byte *frame, F4 rho, F4 bias)
{
    F4 f0 = input(check, read4(frame));
    F4 f1 = input(check, read4(frame + 16));
    F4 f2 = input(check, read4(frame + 32));
    F4 f3 = input(check, xyz(read4(frame + 48)));
    F4 t0 = rotate(check, tr, f0);
    F4 t1 = rotate(check, tr, f1);
    F4 t2 = rotate(check, tr, f2);
    F4 t3 = rotate(check, tr, f3);
    F4 sum = add(check, t3, tr->low);
    F4 high = add(check, tr->high, sum);
    F4 low = sub(check, sum, sub(check, high, tr->high));
    F4 hx = add(check, splat3(f0), rho);
    F4 hy = add(check, splat3(f1), rho);
    F4 hz = add(check, splat3(f2), rho);
    F4 x = abs4(mul(check, t0, hx));
    F4 y = abs4(mul(check, t1, hy));
    F4 z = abs4(mul(check, t2, hz));
    F4 extent = add(check, add(check, bias, x), add(check, y, z));
    return double_box(check, dplus(check, widen(high), widen(low)), extent);
}

INLINE Box segment_box(FloatCheck *check, const Transform *tr, const Byte *ends, F4 rho)
{
    F4 a = input(check, read3(ends));
    F4 b = input(check, read3(ends + 12));
    F4 pa = rotate(check, tr, a);
    F4 bx = mul(check, tr->row[0], splat0(b));
    F4 by = mul(check, tr->row[1], splat1(b));
    F4 bz = mul(check, tr->row[2], splat2(b));
    F4 pb = add(check, add(check, bx, by), bz);
    F4 ea = add(check, tr->high, add(check, pa, tr->low));
    F4 eb = add(check, tr->high, add(check, tr->low, pb));
    return (Box){sub(check, min4(ea, eb), rho), add(check, max4(ea, eb), rho)};
}

typedef struct {
    F4 low, high;
    I4 least, greatest;
} ConvexAccum;

/* Kept apart from the caller so the plain SSE build can hold the loop in registers. */
__attribute__((noinline))
static ConvexAccum convex_bounds_fast(F4 r0, F4 r1, F4 r2, const Byte *vertices, int32_t count,
                                      F4 low, F4 high, I4 least, I4 greatest)
{
    I4 bias = _mm_set1_epi32(INT32_MAX);
    int32_t i = 0;
    for (; i + 1 < count; i += 2, vertices += 24) {
        F4 v0 = read3(vertices);
        F4 v1 = read3(vertices + 12);
        I4 b0 = magnitude(v0);
        I4 b1 = magnitude(v1);
        least = _mm_min_epi16(least, _mm_min_epi16(_mm_add_epi32(b0, bias), _mm_add_epi32(b1, bias)));
        greatest = _mm_max_epi16(greatest, _mm_max_epi16(b0, b1));
        F4 p0 = _mm_add_ps(_mm_mul_ps(r2, splat2(v0)),
                 _mm_add_ps(_mm_mul_ps(r0, splat0(v0)), _mm_mul_ps(r1, splat1(v0))));
        F4 p1 = _mm_add_ps(_mm_mul_ps(r2, splat2(v1)),
                 _mm_add_ps(_mm_mul_ps(r0, splat0(v1)), _mm_mul_ps(r1, splat1(v1))));
        low = min4(min4(low, p0), p1);
        high = max4(max4(high, p0), p1);
    }
    if (i < count) {
        F4 v = read3(vertices);
        I4 bits = magnitude(v);
        least = _mm_min_epi16(least, _mm_add_epi32(bits, bias));
        greatest = _mm_max_epi16(greatest, bits);
        F4 proj = _mm_add_ps(_mm_mul_ps(r2, splat2(v)),
                    _mm_add_ps(_mm_mul_ps(r0, splat0(v)), _mm_mul_ps(r1, splat1(v))));
        low = min4(low, proj);
        high = max4(high, proj);
    }
    return (ConvexAccum){low, high, least, greatest};
}

INLINE Box convex_box(FloatCheck *check, const Transform *tr, const Byte *vertices, int32_t count,
                      const uint32_t init[3], F4 rho, F4 scale)
{
    F4 low = ordinary_input(check, read3((const Byte *)init));
    F4 high = _mm_xor_ps(low, fbits(0x80000000));
    if (check->precise) {
        for (int32_t i = 0; i < count; ++i, vertices += 12) {
            F4 proj = rotate(check, tr, input(check, read3(vertices)));
            low = min4(low, proj);
            high = max4(high, proj);
        }
    } else if (count) {
        FloatCheck operands = {_mm_setzero_si128(), _mm_set1_epi16(INT16_MAX), _mm_setzero_si128(), 0};
        for (int i = 0; i < 3; ++i)
            result(&operands, tr->row[i]);
        ConvexAccum acc = convex_bounds_fast(tr->row[0], tr->row[1], tr->row[2], vertices, count,
                                             low, high, operands.least, operands.greatest);
        low = acc.low;
        high = acc.high;
        operands.least = acc.least;
        operands.greatest = acc.greatest;
        /*
         * Zero or magnitude in [2^-50, 2^44] for both operands gives
         * zero or a product in [2^-100, 2^88], inside the sum bounds.
         */
        I4 tiny = _mm_cmpgt_epi16(_mm_set1_epi16((int16_t)0xa680), operands.least);
        I4 large = _mm_cmpgt_epi16(operands.greatest, _mm_set1_epi16(0x557f));
        I4 revisit = _mm_or_si128(tiny, large);
        check->least = _mm_min_epi16(check->least, _mm_xor_si128(revisit, _mm_set1_epi32(INT32_MAX)));
    }
    D3 pos = dplus(check, widen(tr->high), widen(tr->low));
    F4 lower = corner(check, dplus(check, pos, widen(low)), 0);
    F4 upper = corner(check, dplus(check, pos, widen(high)), 1);
    F4 grow = mul(check, rho, scale);
    return (Box){sub(check, lower, grow), add(check, upper, grow)};
}

typedef struct {
    uint64_t address, end;
} Span;

typedef struct {
    const PhysicsBodyBoxCall *call;
    Span read[24];
    unsigned count;
    int error;
} Guest;

static inline int overlaps(Span a, Span b)
{
    return a.address < b.end && b.address < a.end;
}

static inline Byte *guest_read(Guest *g, uint64_t address, uint64_t size)
{
    if (address >= (UINT64_C(1) << 39) || size > (UINT64_C(1) << 39) - address) {
        g->error = PHYSICS_BODYBOX_RANGE;
        return NULL;
    }
    Span span = {address, address + size};
    if (address - (g->call->body - (size - 1)) < 192 + size - 1) {
        g->error = PHYSICS_BODYBOX_ALIAS;
        return NULL;
    }
    Byte *p = g->call->range(address, size);
    if (!p) {
        g->error = PHYSICS_BODYBOX_RANGE;
        return NULL;
    }
    g->read[g->count++] = span;
    return p;
}

typedef struct {
    Byte *header, *payload;
    uint64_t block, address, size;
    uint32_t next_header;
    int second;
} Append;

static int prepare_append(Guest *g, Append *a, const Append *first, uint64_t block, int second)
{
    const PhysicsBodyBoxCall *call = g->call;
    if (block > (UINT64_C(1) << 39) - 4)
        return PHYSICS_BODYBOX_RANGE;
    int shared = first && first->block == block;
    Byte *header = shared ? first->header : call->range(block, 4);
    if (!header)
        return PHYSICS_BODYBOX_RANGE;
    Span h = {block, block + 4};
    Span body = {call->body, call->body + 192};
    if (overlaps(h, body))
        return PHYSICS_BODYBOX_ALIAS;
    uint32_t old = shared ? first->next_header : load32(header);
    uint32_t used = old & 0xffff;
    if (used >= 4048)
        return PHYSICS_BODYBOX_FULL;
    uint64_t size = second ? 16 : 12;
    uint64_t address = block + 32 + used;
    Span p = {address, address + size};
    if (p.end > (UINT64_C(1) << 39))
        return PHYSICS_BODYBOX_RANGE;
    if (overlaps(p, body))
        return PHYSICS_BODYBOX_ALIAS;
    Byte *payload = call->range(address, size);
    if (!payload)
        return PHYSICS_BODYBOX_RANGE;
    if (first) {
        Span prior_h = {first->block, first->block + 4};
        Span prior_p = {first->address, first->address + first->size};
        if ((!shared && overlaps(h, prior_h)) || overlaps(h, prior_p)
            || overlaps(p, prior_h) || overlaps(p, prior_p))
            return PHYSICS_BODYBOX_ALIAS;
    }
    *a = (Append){header, payload, block, address, size, old + 0x10010u, second};
    return 0;
}

static int appends_disjoint(const Guest *g, const Append *a)
{
    Span h = {a->block, a->block + 4};
    Span p = {a->address, a->address + a->size};
    Span envelope = {h.address, p.end};
    for (unsigned i = 0; i < g->count; ++i) {
        Span read = g->read[i];
        if (overlaps(envelope, read) && (read.address < h.end || p.address < read.end))
            return 0;
    }
    return 1;
}

static int prepare_streams(Guest *g, Append records[2], unsigned *count,
                           Box shape, Box grown, Box stored, Box given)
{
    uint64_t context = g->call->context;
    if (!context)
        return PHYSICS_BODYBOX_CONTEXT;
    if (!all(_mm_and_ps(_mm_cmpge_ps(stored.upper, shape.upper),
                        _mm_cmpge_ps(shape.lower, stored.lower)))) {
        if (context >= (UINT64_C(1) << 39))
            return PHYSICS_BODYBOX_RANGE;
        const Byte *p = guest_read(g, context + 1568, 8);
        if (!p)
            return g->error;
        int error = prepare_append(g, &records[0], NULL, load64(p), 0);
        if (error)
            return error;
        *count = 1;
    }
    if (!all(_mm_and_ps(_mm_cmpge_ps(given.upper, grown.lower),
                        _mm_cmpge_ps(grown.upper, given.lower)))) {
        if (context >= (UINT64_C(1) << 39))
            return PHYSICS_BODYBOX_RANGE;
        const Byte *p = guest_read(g, context + 1888, 8);
        if (!p)
            return g->error;
        uint64_t holder = load64(p);
        if (holder >= (UINT64_C(1) << 39))
            return PHYSICS_BODYBOX_RANGE;
        const Byte *index = guest_read(g, holder + 677, 1);
        if (!index)
            return g->error;
        int i = (int8_t)*index;
        if (i != -1) {
            const Byte *table = guest_read(g, context + 1896, 8);
            if (!table)
                return g->error;
            uint64_t entries = load64(table);
            if (entries) {
                if (entries >= (UINT64_C(1) << 39))
                    return PHYSICS_BODYBOX_RANGE;
                const Byte *entry = guest_read(g, entries + (int64_t)i * 80 + 32, 8);
                if (!entry)
                    return g->error;
                const Byte *writer = guest_read(g, load64(entry), 8);
                if (!writer)
                    return g->error;
                int error = prepare_append(g, &records[*count], *count ? &records[0] : NULL,
                                           load64(writer), 1);
                if (error)
                    return error;
                ++*count;
            }
        }
    }
    for (unsigned i = 0; i < *count; ++i)
        if (!appends_disjoint(g, &records[i]))
            return PHYSICS_BODYBOX_ALIAS;
    return 0;
}

static inline void commit_append(const Append *a, const Byte *body)
{
    if (a->second) {
        store64(a->payload, UINT64_C(0x0000000d04000010));
        store64(a->payload + 8, load64(body + 176));
    } else {
        store64(a->payload, UINT64_C(0x0000000403000010));
        store32(a->payload + 8, load32(body + 88));
    }
    store32(a->header, a->next_header);
}

static inline int contained(Box outer, Box inner)
{
    return all(_mm_and_ps(_mm_cmpge_ps(outer.upper, inner.upper),
                         _mm_cmpge_ps(inner.lower, outer.lower)));
}

static inline int same_box(Box a, Box b)
{
    return all(_mm_and_ps(_mm_cmpeq_ps(a.upper, b.upper), _mm_cmpeq_ps(a.lower, b.lower)));
}

INLINE int evaluate(const PhysicsBodyBoxCall *call, int precise, uint32_t *raised)
{
    Guest g = {.call = call};
    if (call->body > (UINT64_C(1) << 39) - 192)
        return PHYSICS_BODYBOX_RANGE;
    Byte *body = call->range(call->body, 192);
    if (!body)
        return PHYSICS_BODYBOX_RANGE;
    uint16_t flags = load16(body + 92);
    int moving = !!(flags & 0x400);
    int is_inline = !!(body[140] & 8);
    if (!is_inline && (call->shape_box < PHYSICS_BODYBOX_SHAPE_CONVEX
                       || call->shape_box > PHYSICS_BODYBOX_SHAPE_SEGMENT))
        return PHYSICS_BODYBOX_SHAPE;
    if (call->motion >= (UINT64_C(1) << 39) || call->record >= (UINT64_C(1) << 39)
        || call->constants >= (UINT64_C(1) << 39))
        return PHYSICS_BODYBOX_RANGE;
    const Byte *motion = guest_read(&g, call->motion + 48, 88);
    const Byte *minimum = guest_read(&g, call->record + 76, 4);
    const Byte *state = guest_read(&g, call->state, 88);
    const Byte *k_margin = guest_read(&g, call->constants + 336, 8);
    if (!motion || !minimum || !state || !k_margin)
        return g.error;

    FloatCheck check = {_mm_setzero_si128(), _mm_set1_epi16(INT16_MAX), _mm_setzero_si128(), precise};
    F4 lin = input(&check, read3(state + 64));
    F4 angular_state = read3(state + 76);
    F4 ang = input(&check, _mm_shuffle_ps(angular_state, angular_state, 0x09));
    I4 velocity_bits = _mm_castps_si128(abs4(_mm_or_ps(lin, ang)));
    int still = all(_mm_castsi128_ps(_mm_cmpeq_epi32(velocity_bits, _mm_setzero_si128())));
    F4 lin_sq = still ? _mm_setzero_ps() : squared_length(&check, lin);
    int has_reach = !still && positive(lin_sq);
    const Byte *collision = NULL;
    if (!still) {
        collision = guest_read(&g, call->record + 32, 4);
        if (!collision)
            return g.error;
    }
    Transform tr;
    tr.high = read4(body + 48);
    F4 old0 = read4(body), old1 = read4(body + 16), old2 = read4(body + 32);
    tr.centre = _mm_shuffle_ps(_mm_unpackhi_ps(old0, old1), old2, 0xfe);
    if (moving || is_inline)
        tr.centre = input(&check, tr.centre);
    F4 scale = fbits((uint32_t)load16(body + 154) << 16);
    F4 factor = _mm_setzero_ps();
    F4 time = input(&check, read1(motion + 16));
    F4 gmargin = input(&check, read2(k_margin));
    F4 t = mul(&check, input(&check, read2(motion)), gmargin);
    F4 margin = max4(max4(sub(&check, input(&check, splat3(tr.high)), t), t),
                     input(&check, read1(minimum)));
    uint32_t speed_ab = 0;
    uint16_t speed_c = 0;
    const Byte *caps = NULL;
    D3 pos;
    if (moving || has_reach) {
        caps = guest_read(&g, call->constants + 96, has_reach ? 8 : 4);
        if (!caps)
            return g.error;
    }
    if (moving) {
        const Byte *added = guest_read(&g, call->constants + 640, 8);
        if (!added)
            return g.error;
        factor = byte_factor(&check, body[156], input(&check, scale));
        speed_ab = quantized_speeds(&check, input(&check, read3(state + 40)),
                                    input(&check, read3(state + 52)), input(&check, read2(motion + 48)),
                                    time, input(&check, read1(caps)), input(&check, read1(added)),
                                    factor, &speed_c);
        pos = double3(state + 16);
        check_double(&check, pos, 0);
        F4 u = relative(&check, input(&check, read4(state)), input(&check, read4(body + 160)));
        rebuild(&check, &tr, u, pos);
    } else {
        tr.row[0] = input(&check, xyz(old0));
        tr.row[1] = input(&check, xyz(old1));
        tr.row[2] = input(&check, xyz(old2));
        tr.high = input(&check, xyz(tr.high));
        tr.low = input(&check, read3(body + 64));
    }
    Box shape;
    if (is_inline) {
        const Byte *extent = guest_read(&g, call->constants + 512, 8);
        if (!extent)
            return g.error;
        shape = inline_box(&check, &tr, load32(body + 156), input(&check, scale),
                           input(&check, read2(extent)));
    } else {
        uint64_t address = load64(body + 120);
        if (address >= (UINT64_C(1) << 39))
            return PHYSICS_BODYBOX_RANGE;
        if (call->shape_box == PHYSICS_BODYBOX_SHAPE_BOX) {
            const Byte *rho = guest_read(&g, address + 104, 4);
            const Byte *frame = guest_read(&g, address + 128, 64);
            const Byte *bias = guest_read(&g, call->constants + 80, 8);
            if (!rho || !frame || !bias)
                return g.error;
            shape = oriented_box(&check, &tr, frame, input(&check, read1(rho)),
                                 input(&check, read2(bias)));
        } else if (call->shape_box == PHYSICS_BODYBOX_SHAPE_SEGMENT) {
            const Byte *descriptor = guest_read(&g, address + 56, 4);
            const Byte *rho = guest_read(&g, address + 104, 4);
            if (!descriptor || !rho)
                return g.error;
            int32_t displacement = (int32_t)load32(descriptor);
            if (!displacement)
                return PHYSICS_BODYBOX_SHAPE;
            const Byte *ends = guest_read(&g, address + 56 + (int64_t)displacement, 24);
            if (!ends)
                return g.error;
            shape = segment_box(&check, &tr, ends, input(&check, read1(rho)));
        } else {
            const Byte *descriptor = guest_read(&g, address + 56, 8);
            const Byte *rng = guest_read(&g, address + 104, 6);
            if (!descriptor || !rng)
                return g.error;
            int32_t displacement = (int32_t)load32(descriptor);
            int32_t count = (int32_t)load32(descriptor + 4);
            if (count < 0 || (count && !displacement))
                return PHYSICS_BODYBOX_RANGE;
            const Byte *vertices = NULL;
            if (count) {
                vertices = guest_read(&g, address + 56 + (int64_t)displacement, (uint64_t)count * 12);
                if (!vertices)
                    return g.error;
            }
            shape = convex_box(&check, &tr, vertices, count, call->vertex_initial,
                                input(&check, read1(rng)), input(&check, fbits((uint32_t)load16(rng + 4) << 16)));
        }
    }

    Box grown = {sub(&check, shape.lower, margin), add(&check, margin, shape.upper)};
    F4 turn = _mm_setzero_ps();
    F4 limits = _mm_setzero_ps();
    F4 slack = _mm_setzero_ps();
    int use_slack = 0;
    if (!still) {
        F4 ang_sq = squared_length(&check, ang);
        F4 sweep = input(&check, read2(motion + 72));
        turn = mul(&check, sweep, sqrt0(&check, ang_sq));
        F4 padding;
        if (has_reach) {
            if (!moving) {
                pos = double3(state + 16);
                check_double(&check, pos, 0);
                factor = byte_factor(&check, body[156], input(&check, scale));
            }
            F4 speed = sqrt0(&check, lin_sq);
            D3 reach = widen(splat0(add0(&check, margin, input(&check, scale))));
            padding = mul(&check, min4(mul(&check, sweep, speed), input(&check, read2(caps))), factor);
            grown.upper = min4(add(&check, grown.upper, padding), corner(&check, dplus(&check, pos, reach), 1));
            grown.lower = max4(sub(&check, grown.lower, padding), corner(&check, dminus(&check, pos, reach), 0));
        } else {
            const Byte *bias = guest_read(&g, call->constants + 80, 8);
            if (!bias)
                return g.error;
            padding = input(&check, read2(bias));
        }
        margin = add(&check, margin, padding);
        F4 spin = mul(&check, sweep, ang);
        uint32_t collision_flags = load32(collision);
        if ((collision_flags & 0x380) == 0x80) {
            F4 length = sqrt0(&check, squared_length(&check, spin));
            F4 centre = mul(&check, gmargin, spin);
            F4 half = mul(&check, gmargin, length);
            grown.upper = add(&check, grown.upper, add(&check, centre, half));
            grown.lower = add(&check, grown.lower, sub(&check, centre, half));
        } else {
            if (collision_flags & 0x20000) {
                F4 limit = input(&check, read1(motion + 56));
                F4 threshold = mul0(&check, fbits(0x3c33abb1), mul0(&check, limit, limit));
                if (_mm_comigt_ss(lin_sq, threshold))
                    return PHYSICS_BODYBOX_SWEEP;
            }
            grown.upper = max4(grown.upper, add(&check, spin, grown.upper));
            grown.lower = min4(grown.lower, add(&check, grown.lower, spin));
        }
        slack = input(&check, read1(motion + 32));
        if (positive(slack)) {
            limits = mul(&check, input(&check, read2(motion + 56)), slack);
            F4 other = abs4(input(&check, read3(state + 52)));
            other = _mm_shuffle_ps(other, other, 0x09);
            use_slack = all(_mm_and_ps(_mm_cmpgt_ps(limits, other), _mm_cmpgt_ps(limits, abs4(ang))));
        }
    }
    F4 time_b = input(&check, read1(motion + 20));
    int saturated = 0;
    uint32_t margins = quantized_margins(&check, turn, margin, time, time_b, &saturated);

    const Byte *previous = guest_read(&g, call->previous, 32);
    if (!previous)
        return g.error;
    F4 stored4 = read4(body + 96);
    Box stored = {ordinary_input(&check, _mm_shuffle_ps(read2(body + 112), stored4, 0xf4)),
                  ordinary_input(&check, xyz(stored4))};
    Box given = {ordinary_input(&check, xyz(read4(previous))),
                 ordinary_input(&check, xyz(read4(previous + 16)))};
    Append appends[2];
    unsigned count = 0;
    int store_box = 0;
    if (!(use_slack && contained(stored, grown) && contained(given, grown))) {
        if (use_slack) {
            grown.upper = add(&check, grown.upper, slack);
            grown.lower = sub(&check, grown.lower, slack);
        }
        int error = prepare_streams(&g, appends, &count, shape, grown, stored, given);
        if (error)
            return error;
        store_box = !still || !same_box(stored, grown);
    }
    int error = float_error(&check);
    if (error)
        return error;

    store32(body + 76, speed_ab);
    store16(body + 94, speed_c);
    if (moving) {
        store3(body, tr.row[0]);
        store3(body + 16, tr.row[1]);
        store3(body + 32, tr.row[2]);
        store3(body + 48, tr.high);
        store3(body + 64, tr.low);
    }
    store32(body + 148, margins);
    for (unsigned i = 0; i < count; ++i)
        commit_append(&appends[i], body);
    if (store_box) {
        store16(body + 92, flags | 0x10);
        F4 high = _mm_movelh_ps(grown.upper, _mm_unpackhi_ps(grown.upper, grown.lower));
        memcpy(body + 96, &high, 16);
        memcpy(body + 112, &grown.lower, 8);
    }
    *raised = saturated ? PHYSICS_BODYBOX_QC : 0;
    return PHYSICS_BODYBOX_DONE;
}

static int evaluate_fast(const PhysicsBodyBoxCall *call, uint32_t *raised)
{
    return evaluate(call, 0, raised);
}

static int evaluate_precise(const PhysicsBodyBoxCall *call, uint32_t *raised)
{
    return evaluate(call, 1, raised);
}

int physics_bodybox(const PhysicsBodyBoxCall *call, uint32_t *raised)
{
    *raised = 0;
    unsigned saved = _mm_getcsr();
    int answer = evaluate_fast(call, raised);
    if (answer == RECHECK_FLOATS)
        answer = evaluate_precise(call, raised);
    _mm_setcsr(saved);
    return answer;
}
