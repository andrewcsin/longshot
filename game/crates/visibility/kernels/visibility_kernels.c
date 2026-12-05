#include "visibility_kernels.h"

#include <string.h>

#if defined(__SSE2__) && !defined(VIS_NO_SSE2)
#include <immintrin.h>
#endif

enum { INVALID = 1, OVERFLOW = 4, UNDERFLOW = 8, INPUT_DENORMAL = 128 };
#define SIGN_BIT UINT32_C(0x80000000)
#define INFINITY_BITS UINT32_C(0x7f800000)
#define QUIET_BIT UINT32_C(0x00400000)
#define MIN_NORMAL UINT32_C(0x00800000)

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int done(VisBoxResult *res, int visible, uint32_t flags)
{
    res->visible = visible;
    res->fpsr = flags;
    res->why = VIS_BOX_DONE;
    return 1;
}

static int out_of_range(VisBoxResult *res)
{
    res->why = VIS_BOX_RANGE;
    return 0;
}

static uint32_t magnitude(uint32_t x)
{
    return x & ~SIGN_BIT;
}

static uint32_t operand(uint32_t x, int fz, uint32_t *flags)
{
    uint32_t m = magnitude(x);
    if (fz && m && m < MIN_NORMAL) {
        *flags |= INPUT_DENORMAL;
        return x & SIGN_BIT;
    }
    return x;
}

/* Monotone unsigned keys, with both zeros at the same point. */
static uint32_t order_key(uint32_t x)
{
    return x & SIGN_BIT ? 0u - x : x + SIGN_BIT;
}

static int greater(uint32_t x, uint32_t y, int fz, uint32_t *flags)
{
    x = operand(x, fz, flags);
    y = operand(y, fz, flags);
    if (magnitude(x) > INFINITY_BITS || magnitude(y) > INFINITY_BITS) {
        *flags |= INVALID;
        return 0;
    }
    return order_key(x) > order_key(y);
}

static uint32_t significand(uint32_t m)
{
    return m < MIN_NORMAL ? m : MIN_NORMAL | (m & (MIN_NORMAL - 1));
}

/* The value is significand(m) times two to this power. */
static int power(uint32_t m)
{
    return m < MIN_NORMAL ? -149 : (int)(m >> 23) - 150;
}

/* Round a nonzero exact integer times a power of two. */
static uint32_t rounded(uint32_t sign, uint64_t sig, int scale, int fz, uint32_t *flags)
{
    uint64_t high = sig;
    int top = 0;
    for (int step = 32; step; step /= 2) {
        if (high >> step) {
            high >>= step;
            top += step;
        }
    }
    int exponent = top + scale;
    int tiny = exponent < -126;
    if (tiny && fz) {
        *flags |= UNDERFLOW;
        return sign;
    }

    int shift = (tiny ? -149 : exponent - 23) - scale;
    if (shift > 0) {
        uint64_t integral = 0;
        uint64_t residue = sig;
        /* sig has at most 50 bits, so for shifts >= 64 it rounds to zero. */
        if (shift < 64) {
            integral = sig >> shift;
            residue = sig - (integral << shift);
            uint64_t half = UINT64_C(1) << (shift - 1);
            integral += residue > half || (residue == half && (integral & 1));
        }
        if (tiny && residue)
            *flags |= UNDERFLOW;
        sig = integral;
    } else {
        sig <<= -shift;
    }

    if (tiny)
        return sign | (uint32_t)sig;
    if (sig == 2u * MIN_NORMAL) {
        sig >>= 1;
        ++exponent;
    }
    if (exponent > 127) {
        *flags |= OVERFLOW;
        return sign | INFINITY_BITS;
    }
    return sign | ((uint32_t)(exponent + 127) << 23) | ((uint32_t)sig - MIN_NORMAL);
}

static uint32_t nan_result(uint32_t a, uint32_t b, uint32_t *flags)
{
    if ((a > INFINITY_BITS && !(a & QUIET_BIT)) ||
        (b > INFINITY_BITS && !(b & QUIET_BIT)))
        *flags |= INVALID;
    return INFINITY_BITS | QUIET_BIT;
}

static uint32_t multiply(uint32_t x, uint32_t y, int fz, uint32_t *flags)
{
    x = operand(x, fz, flags);
    y = operand(y, fz, flags);
    uint32_t a = magnitude(x), b = magnitude(y), sign = (x ^ y) & SIGN_BIT;
    if (a > INFINITY_BITS || b > INFINITY_BITS)
        return nan_result(a, b, flags);
    if (a == INFINITY_BITS || b == INFINITY_BITS) {
        if (!a || !b) {
            *flags |= INVALID;
            return INFINITY_BITS | QUIET_BIT;
        }
        return sign | INFINITY_BITS;
    }
    if (!a || !b)
        return sign;
    return rounded(sign, (uint64_t)significand(a) * significand(b),
                   power(a) + power(b), fz, flags);
}

static uint32_t add(uint32_t x, uint32_t y, int fz, uint32_t *flags)
{
    x = operand(x, fz, flags);
    y = operand(y, fz, flags);
    if (magnitude(x) < magnitude(y)) {
        uint32_t tmp = x;
        x = y;
        y = tmp;
    }
    uint32_t a = magnitude(x), b = magnitude(y);
    if (a > INFINITY_BITS)
        return nan_result(a, b, flags);
    if (a == INFINITY_BITS) {
        if (b == INFINITY_BITS && x != y) {
            *flags |= INVALID;
            return INFINITY_BITS | QUIET_BIT;
        }
        return x;
    }
    if (!b)
        return a ? x : x & y;

    int gap = power(a) - power(b);
    /* Below half even the smaller adjacent spacing at a power of two. */
    if (gap > 25)
        return x;
    uint64_t larger = (uint64_t)significand(a) << gap;
    uint64_t smaller = significand(b);
    uint64_t sum = (x ^ y) & SIGN_BIT ? larger - smaller : larger + smaller;
    return sum ? rounded(x & SIGN_BIT, sum, power(b), fz, flags) : 0;
}

int vis_box_80029240_scalar(const uint8_t *volume, uint64_t volume_n,
                            const uint8_t *box, int fz, VisBoxResult *res)
{
    if (volume_n < 0xe8)
        return out_of_range(res);
    uint32_t flags = 0;
    if (word(volume + 0xe4)) {
        for (int side = 0; side < 2; ++side) {
            const uint8_t *left = side ? box : volume;
            const uint8_t *right = (side ? volume : box) + 16;
            int outside = 0;
            for (int k = 0; k < 4; ++k)
                outside |= greater(word(left + 4 * k), word(right + 4 * k), fz, &flags);
            if (outside)
                return done(res, 0, flags);
        }
    }

    uint32_t count = word(volume + 0xe0);
    if (count & SIGN_BIT)
        count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t offset = 32 + (uint64_t)i * 32;
        if (offset + 20 > volume_n)
            return out_of_range(res);
        const uint8_t *plane = volume + offset;
        uint32_t products[4];
        for (int k = 0; k < 4; ++k) {
            uint32_t p = operand(word(plane + 4 * k), fz, &flags);
            uint32_t m = magnitude(p);
            if (m > INFINITY_BITS)
                flags |= INVALID;
            int use_min = m <= INFINITY_BITS && (!(p & SIGN_BIT) || !m);
            uint32_t corner = word(box + (use_min ? 0 : 16) + 4 * k);
            products[k] = multiply(p, corner, fz, &flags);
        }
        uint32_t a = add(products[2], products[0], fz, &flags);
        uint32_t b = add(products[3], products[1], fz, &flags);
        uint32_t s = add(a, b, fz, &flags);
        uint32_t t = add(s, word(plane + 16), fz, &flags);
        if (t && t <= INFINITY_BITS)
            return done(res, 0, flags);
    }
    return done(res, 1, flags);
}

#if defined(__SSE2__) && !defined(VIS_NO_SSE2)

static __m128 load4(const uint8_t *p)
{
    __m128 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static float load1(const uint8_t *p)
{
    float x;
    memcpy(&x, p, sizeof(x));
    return x;
}

/* Apart from zero, admit exponents -47 through +48. Each rounded
   nonzero product then lies on the 2^-117 lattice. Sums stay on the
   same lattice, and even four maximum products cannot overflow. */
enum {
    ordinary_min = 0x28000000,         /* 2^-47 */
    ordinary_end = 0x58000000,         /* 2^49 */
    class_bias = INT32_MAX - ordinary_min + 1,
    class_last = INT32_MIN + (ordinary_end - ordinary_min) - 1
};

/* The wrapping addition maps the allowed interval to consecutive signed
   integers starting at INT32_MIN. One signed comparison checks both ends. */
static __m128i unusual4(__m128 v)
{
    __m128i m = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i shifted = _mm_add_epi32(m, _mm_set1_epi32(class_bias));
    __m128i outside = _mm_cmpgt_epi32(shifted, _mm_set1_epi32(class_last));
    return _mm_andnot_si128(_mm_cmpeq_epi32(m, _mm_setzero_si128()), outside);
}

static int any4(__m128i mask)
{
    return _mm_movemask_ps(_mm_castsi128_ps(mask)) != 0;
}

static __m128 choose_corner(__m128 p, __m128 lo, __m128 hi)
{
    __m128 use_hi = _mm_cmplt_ps(p, _mm_setzero_ps());
#if defined(__SSE4_1__)
    return _mm_blendv_ps(lo, hi, use_hi);
#else
    return _mm_or_ps(_mm_and_ps(hi, use_hi), _mm_andnot_ps(use_hi, lo));
#endif
}

#if defined(__AVX2__)
static __m256i unusual8(__m256 v)
{
    __m256i m = _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(0x7fffffff));
    __m256i shifted = _mm256_add_epi32(m, _mm256_set1_epi32(class_bias));
    __m256i outside = _mm256_cmpgt_epi32(shifted, _mm256_set1_epi32(class_last));
    return _mm256_andnot_si256(_mm256_cmpeq_epi32(m, _mm256_setzero_si256()), outside);
}
#endif

static int vector_test(const uint8_t *volume, uint64_t volume_n,
                       const uint8_t *box, int fz, VisBoxResult *res)
{
    if (volume_n < 0xe8)
        return out_of_range(res);
    int32_t count = (int32_t)word(volume + 0xe0);
    /* A short mapping may still contain the first plane that rejects the box. */
    if (count > 6 && 20 + (uint64_t)count * 32 > volume_n)
        return vis_box_80029240_scalar(volume, volume_n, box, fz, res);

    __m128 lo = load4(box), hi = load4(box + 16);
    __m128i box_mask = _mm_or_si128(unusual4(lo), unusual4(hi));
    if (word(volume + 0xe4)) {
        __m128 vmin = load4(volume), vmax = load4(volume + 16);
        if (any4(_mm_or_si128(box_mask, _mm_or_si128(unusual4(vmin), unusual4(vmax)))))
            return vis_box_80029240_scalar(volume, volume_n, box, fz, res);
        if (_mm_movemask_ps(_mm_or_ps(_mm_cmpgt_ps(vmin, hi), _mm_cmpgt_ps(lo, vmax))))
            return done(res, 0, 0);
    }
    if (count <= 0)
        return done(res, 1, 0);
    if (any4(box_mask))
        return vis_box_80029240_scalar(volume, volume_n, box, fz, res);

    unsigned saved = _mm_getcsr();
    int visible = 1;
    int i = 0;
#if defined(__AVX2__)
    __m256 lo2 = _mm256_insertf128_ps(_mm256_castps128_ps256(lo), lo, 1);
    __m256 hi2 = _mm256_insertf128_ps(_mm256_castps128_ps256(hi), hi, 1);
    for (; i < count - 1; i += 2) {
        const uint8_t *p = volume + 32 + (uint64_t)i * 32;
        __m256 normal = _mm256_insertf128_ps(_mm256_castps128_ps256(load4(p)), load4(p + 32), 1);
        __m128 dist = _mm_setr_ps(load1(p + 16), load1(p + 48), 0, 0);
        if (_mm256_movemask_ps(_mm256_castsi256_ps(unusual8(normal))) || any4(unusual4(dist)))
            goto exceptional;
        __m256 use_hi = _mm256_cmp_ps(normal, _mm256_setzero_ps(), _CMP_LT_OQ);
        __m256 q = _mm256_mul_ps(normal, _mm256_blendv_ps(lo2, hi2, use_hi));
        __m128 first = _mm256_castps256_ps128(q), second = _mm256_extractf128_ps(q, 1);
        __m128 high = _mm_shuffle_ps(first, second, _MM_SHUFFLE(3,2,3,2));
        __m128 low = _mm_shuffle_ps(first, second, _MM_SHUFFLE(1,0,1,0));
        __m128 ab = _mm_add_ps(high, low);
        __m128 t = _mm_add_ps(_mm_hadd_ps(ab, ab), dist);
        if (_mm_movemask_ps(_mm_cmpgt_ps(t, _mm_setzero_ps())) & 3) {
            visible = 0;
            goto finish;
        }
    }
#endif
    for (; i < count; ++i) {
        const uint8_t *p = volume + 32 + (uint64_t)i * 32;
        __m128 normal = load4(p);
        __m128 dist = _mm_set_ss(load1(p + 16));
        if (any4(_mm_or_si128(unusual4(normal), unusual4(dist))))
            goto exceptional;
        __m128 q = _mm_mul_ps(normal, choose_corner(normal, lo, hi));
        __m128 ab = _mm_add_ps(_mm_movehl_ps(q, q), q);
        __m128 s = _mm_add_ss(ab, _mm_shuffle_ps(ab, ab, _MM_SHUFFLE(1,1,1,1)));
        if (_mm_comigt_ss(_mm_add_ss(s, dist), _mm_setzero_ps())) {
            visible = 0;
            break;
        }
    }
#if defined(__AVX2__)
finish:
#endif
    /* In this bounded path only precision can have become newly sticky. */
    if (!(saved & 0x20))
        _mm_setcsr(saved);
    return done(res, visible, 0);

exceptional:
    /* Replaying in order counts flags only up to the plane that culled. */
    _mm_setcsr(saved);
    return vis_box_80029240_scalar(volume, volume_n, box, fz, res);
}
#endif

int vis_box_80029240(const uint8_t *volume, uint64_t volume_n,
                     const uint8_t *box, int fz, VisBoxResult *res)
{
#if defined(__SSE2__) && !defined(VIS_NO_SSE2)
    return vector_test(volume, volume_n, box, fz, res);
#else
    return vis_box_80029240_scalar(volume, volume_n, box, fz, res);
#endif
}
