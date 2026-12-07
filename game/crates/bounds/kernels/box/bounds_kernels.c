#include "bounds_kernels.h"
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#else
#pragma STDC FP_CONTRACT OFF
#endif

#if defined(__SSE2__)
#include <immintrin.h>
#endif

#define INLINE static inline __attribute__((always_inline))
typedef uint32_t Words __attribute__((vector_size(16)));
typedef struct { Words low, high; } Corners;
typedef struct { unsigned flags; int flush, boundary; } Arithmetic;

#define SIGN UINT32_C(0x80000000)
#define INF  UINT32_C(0x7f800000)
#define MAXF UINT32_C(0x7f7fffff)
#define QUIET UINT32_C(0x00400000)
#define NORMAL UINT32_C(0x00800000)
enum { Invalid = 1, Overflow = 4, Underflow = 8, InputDenormal = 128 };

INLINE Words repeat(uint32_t x) { return (Words){x, x, x, x}; }

static uint32_t operand(Arithmetic *s, uint32_t x)
{
    unsigned magnitude = x & ~SIGN;
    if (s->flush && magnitude && magnitude < NORMAL) {
        s->flags |= InputDenormal;
        return x & SIGN;
    }
    return x;
}

static int is_nan_word(uint32_t x) { return (x & ~SIGN) > INF; }
static int signals(uint32_t x) { return is_nan_word(x) && !(x & QUIET); }

static uint32_t nan_result(Arithmetic *s, uint32_t first, uint32_t second, uint32_t third)
{
    uint32_t words[3] = {first, second, third};
    for (unsigned i = 0; i < 3; ++i) {
        if (signals(words[i])) {
            s->flags |= Invalid;
            return words[i] | QUIET;
        }
    }
    for (unsigned i = 0; i < 3; ++i)
        if (is_nan_word(words[i])) return words[i];
    s->flags |= Invalid;
    return INF | QUIET;
}

/* An exact finite term is significand * 2^power. A product needs at most
   48 bits. Bit 62 leaves room for a carry when two terms are aligned. */
typedef struct {
    uint64_t significand;
    int power;
    uint32_t sign;
} Term;

static Term finite_term(uint32_t word)
{
    unsigned exponent = (word & ~SIGN) >> 23;
    Term t = {word & (NORMAL - 1), -149, word & SIGN};
    if (exponent) {
        t.significand |= NORMAL;
        t.power = (int)exponent - 150;
    }
    return t;
}

static uint64_t shift_sticky(uint64_t x, unsigned shift)
{
    if (!shift) return x;
    if (shift >= 64) return x != 0;
    return (x >> shift) | ((x << (64 - shift)) != 0);
}

static Term normalize(Term t)
{
    int shift = __builtin_clzll(t.significand) - 1;
    t.significand <<= shift;
    t.power -= shift;
    return t;
}

/* Round a nonzero magnitude. Cancellation may move the leading bit down;
   the low bit includes any discarded alignment tail. */
static uint32_t rounded(Arithmetic *s, Term t)
{
    int lead = 63 - __builtin_clzll(t.significand);
    int exponent = t.power + lead;
    int tiny = exponent < -126;
    int quantum = tiny ? -149 : exponent - 23;
    int shift = quantum - t.power;
    uint64_t kept = 0;
    int inexact = 0;
    if (shift <= 0) {
        kept = t.significand << -shift;
    } else if (shift > 64) {
        inexact = 1;
    } else {
        uint64_t half = UINT64_C(1) << (shift - 1);
        uint64_t tail = t.significand & (half | (half - 1));
        kept = shift == 64 ? 0 : t.significand >> shift;
        kept += tail > half || (tail == half && (kept & 1));
        inexact = tail != 0;
    }
    if (tiny) {
        if (s->flush) {
            s->flags |= Underflow;
            if (kept == NORMAL) s->boundary = 1;
            return t.sign;
        }
        if (inexact) s->flags |= Underflow;
        return t.sign | (uint32_t)kept;
    }
    if (kept == 2 * NORMAL) {
        kept >>= 1;
        ++exponent;
    }
    if (exponent > 127) {
        s->flags |= Overflow;
        return t.sign | INF;
    }
    return t.sign | ((uint32_t)(exponent + 127) << 23) | ((uint32_t)kept - NORMAL);
}

static uint32_t sum_terms(Arithmetic *s, Term a, Term b)
{
    if (!a.significand && !b.significand) return a.sign & b.sign;
    if (!a.significand) return rounded(s, normalize(b));
    if (!b.significand) return rounded(s, normalize(a));
    a = normalize(a);
    b = normalize(b);
    if (a.power < b.power || (a.power == b.power && a.significand < b.significand)) {
        Term swap = a;
        a = b;
        b = swap;
    }
    uint64_t smaller = shift_sticky(b.significand, (unsigned)(a.power - b.power));
    if (a.sign == b.sign) a.significand += smaller;
    else a.significand -= smaller;
    return a.significand ? rounded(s, a) : 0;
}

static uint32_t add_words(Arithmetic *s, uint32_t a, uint32_t b, int subtract)
{
    a = operand(s, a);
    b = operand(s, b);
    if (is_nan_word(a) || is_nan_word(b)) return nan_result(s, a, b, 0);
    if (subtract) b ^= SIGN;
    if ((a & ~SIGN) == INF) {
        if ((a ^ b) == SIGN) return nan_result(s, 0, 0, 0);
        return a;
    }
    if ((b & ~SIGN) == INF) return b;
    return sum_terms(s, finite_term(a), finite_term(b));
}

static uint32_t product(Arithmetic *s, uint32_t a, uint32_t b, uint32_t z, int fused)
{
    a = operand(s, a);
    b = operand(s, b);
    z = operand(s, z);
    uint32_t ma = a & ~SIGN, mb = b & ~SIGN, mz = z & ~SIGN;
    int invalid_pair = (ma == 0 && mb == INF) || (mb == 0 && ma == INF);
    if (invalid_pair && !signals(z)) return nan_result(s, 0, 0, 0);
    if (ma > INF || mb > INF || mz > INF) return nan_result(s, z, a, b);
    uint32_t sign = (a ^ b) & SIGN;
    if (ma == INF || mb == INF) {
        if (mz == INF && (z & SIGN) != sign) return nan_result(s, 0, 0, 0);
        return sign | INF;
    }
    if (mz == INF) return z;
    Term p = finite_term(a), q = finite_term(b);
    p.significand *= q.significand;
    p.power += q.power;
    p.sign = sign;
    if (fused) return sum_terms(s, p, finite_term(z));
    return p.significand ? rounded(s, normalize(p)) : sign;
}

static uint32_t select_word(Arithmetic *s, uint32_t old, uint32_t next, int maximum)
{
    uint32_t a = operand(s, old), b = operand(s, next);
    if (is_nan_word(a) || is_nan_word(b)) {
        if (signals(a) || signals(b)) s->flags |= Invalid;
        return old;
    }
    if (!((a | b) & ~SIGN)) return old;
    /* Monotone unsigned keys, with negative magnitudes in reverse order. */
    a ^= a & SIGN ? UINT32_MAX : SIGN;
    b ^= b & SIGN ? UINT32_MAX : SIGN;
    return (maximum ? b > a : b < a) ? next : old;
}

static Corners exact_transform(const uint8_t *matrix, const uint32_t box[6], Arithmetic *s)
{
    Words columns[4];
    Corners result;
    memcpy(columns, matrix, sizeof(columns));
    for (int k = 0; k < 4; ++k) {
        uint32_t a = columns[0][k], b = columns[1][k], c = columns[2][k];
        uint32_t p = product(s, a, box[0], 0, 0);
        p = product(s, b, box[1], p, 1);
        p = product(s, c, box[2], p, 1);
        uint32_t center = add_words(s, p, columns[3][k], 0);
        uint32_t ex = product(s, a & ~SIGN, box[3], 0, 0);
        uint32_t ey = product(s, b & ~SIGN, box[4], 0, 0);
        uint32_t ez = product(s, c & ~SIGN, box[5], 0, 0);
        uint32_t extent = add_words(s, add_words(s, ex, ey, 0), ez, 0);
        result.low[k] = add_words(s, center, extent, 1);
        result.high[k] = add_words(s, center, extent, 0);
    }
    return result;
}

#if defined(__SSE2__)
typedef struct { __m128 v[6]; } Factors;

/* On this path all nonzero box inputs are at least 2^-26 and all
   matrix inputs at least 2^-54. Their products are integral multiples
   of 2^-126, including the exact product inside either FMA. Rounding
   and subsequent sums preserve that lattice. The upper limit of 2^58
   also leaves ample headroom for every product and sum. */
INLINE __m128i outside(__m128 x, unsigned least)
{
    const unsigned greatest = (127 + 58) << 23;
    __m128i mag = _mm_and_si128(_mm_castps_si128(x), _mm_set1_epi32(0x7fffffff));
    __m128i shifted = _mm_add_epi32(mag, _mm_set1_epi32((int)(SIGN - least)));
    __m128i bad = _mm_cmpgt_epi32(shifted, _mm_set1_epi32((int)(SIGN + greatest - least)));
    return _mm_andnot_si128(_mm_cmpeq_epi32(mag, _mm_setzero_si128()), bad);
}

#ifndef __FMA__
/* A widened product is exact. A widened sum can double-round only
   at a binary32 midpoint in our normal-range class. Replay those calls
   with integer arithmetic, which also resolves the direction of a tie. */
INLINE __m128 fused(__m128 a, __m128 b, __m128 z, __m128i *ambiguous)
{
    __m128d low = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(z));
    __m128d high = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)),
                                          _mm_cvtps_pd(_mm_movehl_ps(b, b))),
                              _mm_cvtps_pd(_mm_movehl_ps(z, z)));
    __m128i low_words = _mm_shuffle_epi32(_mm_castpd_si128(low), _MM_SHUFFLE(2,0,2,0));
    __m128i high_words = _mm_shuffle_epi32(_mm_castpd_si128(high), _MM_SHUFFLE(2,0,2,0));
    __m128i bits = _mm_unpacklo_epi64(low_words, high_words);
    bits = _mm_and_si128(bits, _mm_set1_epi32(0x1fffffff));
    *ambiguous = _mm_or_si128(*ambiguous, _mm_cmpeq_epi32(bits, _mm_set1_epi32(0x10000000)));
    return _mm_movelh_ps(_mm_cvtpd_ps(low), _mm_cvtpd_ps(high));
}
#else
INLINE __m128 fused(__m128 a, __m128 b, __m128 z, __m128i *ambiguous)
{
    (void)ambiguous;
    return _mm_fmadd_ps(a, b, z);
}
#endif

INLINE Corners fast_transform(const uint8_t *matrix, const Factors *f, __m128i *bad)
{
    __m128 a, b, c, d;
    memcpy(&a, matrix, 16);
    memcpy(&b, matrix + 16, 16);
    memcpy(&c, matrix + 32, 16);
    memcpy(&d, matrix + 48, 16);
    const unsigned least = (127 - 54) << 23;
    __m128i ab = _mm_or_si128(outside(a, least), outside(b, least));
    __m128i cd = _mm_or_si128(outside(c, least), outside(d, least));
    *bad = _mm_or_si128(*bad, _mm_or_si128(ab, cd));

    __m128 center = _mm_mul_ps(a, f->v[0]);
    center = fused(b, f->v[1], center, bad);
    center = fused(c, f->v[2], center, bad);
    center = _mm_add_ps(center, d);
    __m128 sign = _mm_set1_ps(-0.0f);
    __m128 ex = _mm_mul_ps(_mm_andnot_ps(sign, a), f->v[3]);
    __m128 ey = _mm_mul_ps(_mm_andnot_ps(sign, b), f->v[4]);
    __m128 ez = _mm_mul_ps(_mm_andnot_ps(sign, c), f->v[5]);
    __m128 extent = _mm_add_ps(_mm_add_ps(ex, ey), ez);
    return (Corners){(Words)_mm_sub_ps(center, extent), (Words)_mm_add_ps(center, extent)};
}
#endif

#if defined(__AVX2__) && defined(__FMA__)
/* Keep each matrix in its own 128-bit half through both fused operations. */
typedef struct { __m256 v[6]; } PairFactors;

INLINE __m256 paired_column(const uint8_t *first, const uint8_t *second)
{
    return _mm256_loadu2_m128((const float *)second, (const float *)first);
}

INLINE __m256i outside_matrix_range(__m256 magnitude)
{
    const unsigned least = (127 - 54) << 23;
    const unsigned greatest = (127 + 58) << 23;
    __m256i bits = _mm256_castps_si256(magnitude);
    __m256i shifted = _mm256_add_epi32(bits, _mm256_set1_epi32((int)(SIGN - least)));
    __m256i bad = _mm256_cmpgt_epi32(shifted, _mm256_set1_epi32((int)(SIGN + greatest - least)));
    return _mm256_andnot_si256(_mm256_cmpeq_epi32(bits, _mm256_setzero_si256()), bad);
}

INLINE void accumulate_pair(const uint8_t *first, const uint8_t *second,
                            const PairFactors *f, __m256i *bad, Corners *mesh, Corners *last)
{
    __m256 a = paired_column(first, second);
    __m256 b = paired_column(first + 16, second + 16);
    __m256 c = paired_column(first + 32, second + 32);
    __m256 d = paired_column(first + 48, second + 48);
    __m256 center = _mm256_mul_ps(a, f->v[0]);
    center = _mm256_fmadd_ps(b, f->v[1], center);
    center = _mm256_fmadd_ps(c, f->v[2], center);
    center = _mm256_add_ps(center, d);
    __m256 sign = _mm256_set1_ps(-0.0f);
    a = _mm256_andnot_ps(sign, a);
    b = _mm256_andnot_ps(sign, b);
    c = _mm256_andnot_ps(sign, c);
    d = _mm256_andnot_ps(sign, d);
    __m256i ab = _mm256_or_si256(outside_matrix_range(a), outside_matrix_range(b));
    __m256i cd = _mm256_or_si256(outside_matrix_range(c), outside_matrix_range(d));
    *bad = _mm256_or_si256(*bad, _mm256_or_si256(ab, cd));

    __m256 extent = _mm256_add_ps(_mm256_mul_ps(a, f->v[3]), _mm256_mul_ps(b, f->v[4]));
    extent = _mm256_add_ps(extent, _mm256_mul_ps(c, f->v[5]));
    __m256 low = _mm256_sub_ps(center, extent);
    __m256 high = _mm256_add_ps(center, extent);
    last->low = (Words)_mm256_extractf128_ps(low, 1);
    last->high = (Words)_mm256_extractf128_ps(high, 1);

    /* MINPS/MAXPS retain the right operand on a tie. Within a bone lo
       comes first, then the earlier bone wins, then the previous mesh
       accumulator. This preserves the sign of the first equal zero. */
    __m256 lows = _mm256_min_ps(high, low);
    __m256 highs = _mm256_max_ps(high, low);
    __m128 min = _mm_min_ps(_mm256_extractf128_ps(lows, 1), _mm256_castps256_ps128(lows));
    __m128 max = _mm_max_ps(_mm256_extractf128_ps(highs, 1), _mm256_castps256_ps128(highs));
    mesh->low = (Words)_mm_min_ps(min, (__m128)mesh->low);
    mesh->high = (Words)_mm_max_ps(max, (__m128)mesh->high);
}
#endif

INLINE Corners initial_corners(void)
{
    return (Corners){repeat(MAXF), repeat(SIGN | MAXF)};
}

INLINE Words take(Words old, Words next, int maximum, int exact, Arithmetic *s)
{
#if defined(__SSE2__)
    if (!exact) {
        /* MINPS/MAXPS return their second input for an equal pair. */
        return maximum ? (Words)_mm_max_ps((__m128)next, (__m128)old)
                       : (Words)_mm_min_ps((__m128)next, (__m128)old);
    }
#else
    (void)exact;
#endif
    for (int k = 0; k < 3; ++k) old[k] = select_word(s, old[k], next[k], maximum);
    return old;
}

INLINE Words translate(Words v, Words offset, int exact, Arithmetic *s)
{
#if defined(__SSE2__)
    if (!exact) return (Words)_mm_add_ps((__m128)v, (__m128)offset);
#else
    (void)exact;
#endif
    for (int k = 0; k < 3; ++k) v[k] = add_words(s, v[k], offset[k], 0);
    return v;
}

/* A NaN in lanes 0 to lanes - 1. */
INLINE int has_nan(Words w, int lanes)
{
    int found = 0;
    for (int k = 0; k < lanes; ++k) found |= is_nan_word(w[k]);
    return found;
}

INLINE void pack_corners(uint32_t dest[6], Corners value)
{
    memcpy(dest, &value.low, 12);
    memcpy(dest + 3, &value.high, 12);
}

INLINE uint16_t read16(const uint8_t *p)
{
    uint16_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

INLINE uint64_t read64(const uint8_t *p)
{
    uint64_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

/* Valid spans have nonwrapping endpoints. This unsigned distance tests
   both sides of an overlap, including a read starting before a write. */
INLINE int overlaps(uint64_t addr, unsigned len, uint64_t write, unsigned size)
{
    return addr - write + (len - 1u) < (uint64_t)size + len - 1u;
}

INLINE int readable(const BoundsBoxCall *call, uint64_t base, uint64_t displacement,
                    unsigned size, uint64_t *address)
{
    uint64_t addr;
    if (__builtin_add_overflow(base, displacement, &addr) ||
        size > call->end || addr > call->end - size) return BOUNDS_BOX_RANGE;
    if (overlaps(addr, size, call->out, 24) ||
        overlaps(addr, size, call->stack - 0x300, 0x300)) return BOUNDS_BOX_ALIAS;
    *address = addr;
    return BOUNDS_BOX_DONE;
}

/* How many whole matrices fit from the palette to the next forbidden
   byte? Indices outside that prefix take the full check: some matrices
   beyond an intervening output/working area can still be readable. */
INLINE uint64_t matrix_prefix(const BoundsBoxCall *call, uint64_t palette)
{
    uint64_t limit = call->end;
    if (call->out + 24 > palette) limit = call->out;
    if (call->stack > palette && call->stack - 0x300 < limit) limit = call->stack - 0x300;
    return limit > palette ? (limit - palette) >> 6 : 0;
}

#define READ_AT(base, offset, length, address) do {                         \
    int error = readable(call, (base), (offset), (length), &(address));     \
    if (error) return error;                                               \
} while (0)

enum { Replay = -1 };

typedef struct {
    uint64_t base;
    uint64_t prefix;
} Palette;

/* Each mesh is certified independently. A matrix outside the SIMD proof
   only costs a second pass over this mesh, using exact Arm arithmetic. */
INLINE int scan_bones(const BoundsBoxCall *call, const Palette *palette,
                      const uint8_t *local, const uint8_t *bones, unsigned count, int multi,
                      Corners *mesh, Corners *last, Arithmetic *state, int exact)
{
    uint64_t address;
    const uint8_t *mem = call->mem;
    uint32_t box[6];
    memcpy(box, local, sizeof(box));
#if defined(__SSE2__)
    __m128i bad = _mm_setzero_si128();
    Factors f;
    if (!exact) {
        Words first, final;
        memcpy(&first, box, 16);
        memcpy(&final, box + 2, 16);
        const unsigned least = (127 - 26) << 23;
        __m128i outside_box = _mm_or_si128(outside((__m128)first, least),
                                           outside((__m128)final, least));
        if (__builtin_expect(_mm_movemask_epi8(outside_box) != 0, 0)) return Replay;
        for (unsigned k = 0; k < 6; ++k) f.v[k] = (__m128)repeat(box[k]);
        if (!multi) {
            unsigned bone = read16(bones);
            READ_AT(palette->base, 64 * bone, 64, address);
            *last = fast_transform(mem + address, &f, &bad);
            *mesh = *last;
            return _mm_movemask_epi8(bad) ? Replay : BOUNDS_BOX_DONE;
        }
    }
#endif
    *mesh = initial_corners();
    unsigned j = 0;
#if defined(__AVX2__) && defined(__FMA__)
    if (!exact && count >= 2) {
        PairFactors pair;
        for (unsigned k = 0; k < 6; ++k)
            pair.v[k] = _mm256_broadcastss_ps(f.v[k]);
        __m256i pair_bad = _mm256_setzero_si256();
        for (; j + 1 < count; j += 2) {
            unsigned b0 = read16(bones + 2 * j);
            unsigned b1 = read16(bones + 2 * j + 2);
            if (b0 >= palette->prefix || b1 >= palette->prefix) break;
            const uint8_t *base = mem + palette->base;
            accumulate_pair(base + 64 * b0, base + 64 * b1, &pair, &pair_bad, mesh, last);
        }
        bad = _mm_or_si128(bad, _mm256_castsi256_si128(pair_bad));
        bad = _mm_or_si128(bad, _mm256_extracti128_si256(pair_bad, 1));
    }
#endif
    for (; j < count; ++j) {
        unsigned bone = read16(bones + 2 * j);
        if (bone < palette->prefix) address = palette->base + 64 * bone;
        else READ_AT(palette->base, 64 * bone, 64, address);
#if defined(__SSE2__)
        if (!exact) *last = fast_transform(mem + address, &f, &bad);
        else
#endif
            *last = exact_transform(mem + address, box, state);
        if (multi) {
            mesh->low = take(mesh->low, last->low, 0, exact, state);
            mesh->high = take(mesh->high, last->low, 1, exact, state);
            mesh->low = take(mesh->low, last->high, 0, exact, state);
            mesh->high = take(mesh->high, last->high, 1, exact, state);
        } else {
            *mesh = *last;
        }
    }
#if defined(__SSE2__)
    if (!exact && _mm_movemask_epi8(bad)) return Replay;
#endif
    return BOUNDS_BOX_DONE;
}

static __attribute__((cold, noinline)) int
scan_exact(const BoundsBoxCall *call, const Palette *palette, const uint8_t *local,
           const uint8_t *bones, unsigned count, int multi,
           Corners *mesh, Corners *last, Arithmetic *state)
{
    return scan_bones(call, palette, local, bones, count, multi, mesh, last, state, 1);
}

static int model_box(const BoundsBoxCall *call, BoundsBoxResult *res)
{
    if (call->stack < 0x300 || call->stack > call->end ||
        call->end < 24 || call->out > call->end - 24) return BOUNDS_BOX_RANGE;
    if (overlaps(call->out, 24, call->stack - 0x300, 0x300)) return BOUNDS_BOX_ALIAS;

    const uint8_t *mem = call->mem;
    uint64_t address;
    int model_error = readable(call, call->model, 0, 0x300, &address);
    if (__builtin_expect(model_error != 0, 0)) {
        /* The count alone suffices for an empty model at a window edge. */
        READ_AT(call->model, 0x24, 2, address);
    }
    const uint8_t *model = mem + call->model;
    unsigned n = read16(model + 0x24);
    Corners total = initial_corners();
    if (!n) {
        pack_corners(res->box, total);
        res->meshes = res->boxes = res->fpsr = res->left.parts = 0;
        return BOUNDS_BOX_DONE;
    }
    if (model_error) return model_error;
    READ_AT(read64(model), 0x1f8, 0x108, address);
    const uint8_t *table = mem + address;
    if (read64(table) != call->shape_fn || read64(table + 0x100) != call->mesh_box_fn)
        return BOUNDS_BOX_CLASS_FN;

    READ_AT(read64(model + 0x30), 0, 2 * n, address);
    const uint8_t *indices = mem + address;
    uint64_t shapes = read64(model + 0x158), entries = read64(model + 0x100);
    uint64_t holder = read64(model + 0xf8);
    Palette palette = {0, 0};
    int shifted = read16(model + 0x2fc) & 0x100;
    Words offset = {0};
    if (shifted) memcpy(&offset, model + 0x2d0, 12);

    Arithmetic state = {0, call->fz, 0};
#if defined(__SSE2__)
    int offset_needs_exact = shifted && _mm_movemask_epi8(outside((__m128)offset, (127 - 32) << 23));
#else
    int offset_needs_exact = 1;
#endif
    unsigned boxes = 0, key = 0;
    uint64_t entry = 0, local = 0;
    Corners mesh = total, last = total;
    for (unsigned i = 0; i < n; ++i) {
        unsigned idx = read16(indices + 2 * i);
        READ_AT(shapes, 8 * idx, 8, address);
        READ_AT(read64(mem + address), 0x18, 2, address);
        key = read16(mem + address);
        READ_AT(entries, 0x70 * key, 8, entry);
        READ_AT(read64(mem + entry), 0, 0x5c, address);
        const uint8_t *record = mem + address;
        if ((call->flags & 1) && !(record[4] & 0x10)) return BOUNDS_BOX_PER_VERTEX;
        if (i == 0) READ_AT(holder, 0, 0x28, address);
        unsigned selector = 0;
        if (record[0x5b]) {
            READ_AT(read64(record + 0x18), 0x34, 2, address);
            selector = read16(mem + address);
        }
        READ_AT(read64(record + 0x38), selector * 24, 24, local);
        int multi = record[0x5a];
        unsigned count = 1;
        const uint8_t *bones = record + 0x54;
        if (multi) {
            count = read16(record + 0x58);
            if (count) {
                READ_AT(read64(record + 0x20), 0, count * 2, address);
                bones = mem + address;
            }
        }
        int exact_offset = offset_needs_exact;
        if (count) {
            if (!boxes) {
                palette.base = read64(mem + holder + 0x20);
                palette.prefix = matrix_prefix(call, palette.base);
            }
            int reason;
#if defined(__SSE2__)
            reason = scan_bones(call, &palette, mem + local, bones, count, multi,
                                &mesh, &last, &state, 0);
            if (__builtin_expect(reason == Replay, 0))
#endif
            {
                reason = scan_exact(call, &palette, mem + local, bones, count, multi,
                                    &mesh, &last, &state);
                exact_offset = 1;
            }
            if (reason != BOUNDS_BOX_DONE) return reason;
            boxes += count;
        } else {
            mesh = initial_corners();
        }
        if (shifted) {
            mesh.low = translate(mesh.low, offset, exact_offset, &state);
            mesh.high = translate(mesh.high, offset, exact_offset, &state);
        }
        /* Corners produced by arithmetic are already quiet, and with FZ
           enabled they cannot be subnormal. These comparisons raise no flags. */
        total.low = take(total.low, mesh.low, 0, 0, &state);
        total.high = take(total.high, mesh.high, 1, 0, &state);
    }
    if (state.boundary) return BOUNDS_BOX_VALUE;
    /* No word the call leaves is a copied input: the corners and the offset's sums are results, the box and the mesh
       box hold results and the start values. So a NaN among them is one an operation made (the box never takes one),
       and the call is declined before anything is handed back. */
    if (has_nan(total.low, 3) || has_nan(total.high, 3) || has_nan(mesh.low, 3) || has_nan(mesh.high, 3) ||
        (boxes && (has_nan(last.low, 4) || has_nan(last.high, 4))))
        return BOUNDS_BOX_NAN;
    pack_corners(res->box, total);
    res->fpsr = state.flags;
    res->meshes = n;
    res->boxes = boxes;
    res->left.parts = BOUNDS_BOX_LEFT_MESHES;
    res->left.key = key;
    res->left.holder = holder;
    res->left.entry = entry;
    res->left.local_box = local;
    pack_corners(res->left.mesh_box, mesh);
    if (boxes) {
        res->left.parts |= BOUNDS_BOX_LEFT_CORNERS;
        memcpy(res->left.lo, &last.low, 16);
        memcpy(res->left.hi, &last.high, 16);
    }
    return BOUNDS_BOX_DONE;
}

int bounds_model_box_80ba37a0(const BoundsBoxCall *call, BoundsBoxResult *res)
{
#if defined(__SSE2__)
    unsigned saved = _mm_getcsr();
#endif
    int reason = model_box(call, res);
#if defined(__SSE2__)
    __asm__ volatile ("" : : "m"(*res) : "memory");
    _mm_setcsr(saved);
#endif
    res->why = reason;
    return reason == BOUNDS_BOX_DONE;
}
