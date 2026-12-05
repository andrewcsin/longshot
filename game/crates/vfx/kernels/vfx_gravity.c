#include "vfx_gravity.h"

#if defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#include <string.h>

typedef __m128 Row;
typedef struct { Row a, b, c; } Basis;
typedef struct {
    GravityRead resolve;
    uint64_t frame, air;
} Memory;

#define GUEST_LIMIT (UINT64_C(1) << 39)
#define SIGN_BIT UINT32_C(0x80000000)
#define ONE_BITS UINT32_C(0x3f800000)

static inline uint64_t address_at(const void *p)
{
    uint64_t a;
    memcpy(&a, p, sizeof a);
    return a;
}

static inline uint32_t word_at(const void *p)
{
    uint32_t w;
    memcpy(&w, p, sizeof w);
    return w;
}

static inline float to_float(uint32_t w)
{
    float f;
    memcpy(&f, &w, sizeof f);
    return f;
}

static inline uint32_t to_bits(float f)
{
    return word_at(&f);
}

static inline int overlaps(uint64_t a, unsigned n, uint64_t b, unsigned m)
{
    return a - b + (n - 1) < (uint64_t)m + n - 1;
}

/* Keep the base and its displacement separate until range validation. */
static inline const unsigned char *read_span(const Memory *mem, uint64_t base,
        unsigned offset, unsigned size, int after_air, int *reason)
{
    uint64_t a = base + offset;
    if (base > GUEST_LIMIT - offset - size) {
        *reason = GRAVITY_RANGE;
        return NULL;
    }
    if (overlaps(a, size, mem->frame, 512) ||
            (after_air && overlaps(a, size, mem->air, 4))) {
        *reason = GRAVITY_ALIAS;
        return NULL;
    }
    const unsigned char *p = mem->resolve(a, size);
    if (!p)
        *reason = GRAVITY_RANGE;
    return p;
}

static inline Row load_row(const unsigned char *p)
{
    Row row;
    memcpy(&row, p, sizeof row);
    return row;
}

static inline Row load_pair(const unsigned char *p)
{
    Row row = _mm_setzero_ps();
    memcpy(&row, p, 8);
    return row;
}

static inline Row load_triple(const unsigned char *p)
{
    return _mm_insert_ps(load_pair(p), _mm_set_ss(to_float(word_at(p + 8))), 0x20);
}

static inline Row splat(const unsigned char *p)
{
    return _mm_set1_ps(to_float(word_at(p)));
}

#define LANE(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
#define NEXT(v) _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1))
#define PREV(v) _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2))

static inline Row negate(Row v)
{
    return _mm_xor_ps(v, _mm_set1_ps(-0.0f));
}

/* In flush mode an exact value just below the normal range must become
   signed zero even if nearest-even would round it up to the least normal.
   Treat either sign of that boundary as unproved for products and FMAs.
   Ordinary binary32 add/subtract cannot straddle it: both operands are
   exact integer multiples of the smallest subnormal. */
static inline Row check_boundary(__m128i *seen, Row value)
{
    if (seen) {
        __m128i magnitude = _mm_slli_epi32(_mm_castps_si128(value), 1);
        __m128i edge = _mm_cmpeq_epi32(magnitude, _mm_set1_epi32(0x01000000));
        *seen = _mm_or_si128(*seen, edge);
    }
    return value;
}

static inline Row product(__m128i *seen, Row x, Row y)
{
    return check_boundary(seen, _mm_mul_ps(x, y));
}

static inline Row fused(__m128i *seen, Row addend, Row x, Row y)
{
    return check_boundary(seen, _mm_fmadd_ps(x, y, addend));
}

#define NUMERIC_INLINE static inline __attribute__((always_inline))

NUMERIC_INLINE Row polynomial(__m128i *seen, const unsigned char *k, Row z)
{
    Row p = fused(seen, splat(k + 4), negate(z), splat(k));
    p = fused(seen, negate(splat(k + 8)), z, p);
    p = fused(seen, splat(k + 12), z, p);
    p = fused(seen, negate(splat(k + 16)), z, p);
    return fused(seen, _mm_set1_ps(1.0f), z, p);
}

typedef struct {
    unsigned char basis[48], scale[12], angle[12], rate[12], factor[12], origin[16];
    unsigned char sine[20], cosine[20], p[8], q[8], u[16], v[16];
} World;

NUMERIC_INLINE Basis rotation_basis(__m128i *seen, const World *w)
{
    Row deg = fused(seen, load_triple(w->angle), load_triple(w->factor), load_triple(w->rate));
    Row rad = product(seen, deg, _mm_set1_ps(0x1.1df46ap-6f));
    Row turns = _mm_round_ps(product(seen, rad, _mm_set1_ps(0x1.45f306p-3f)),
                             _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    Row wrapped = fused(seen, rad, _mm_set1_ps(-0x1.921fb6p+2f), turns);
    Row high = _mm_cmpgt_ps(wrapped, _mm_set1_ps(0x1.921fb6p+0f));
    Row first = _mm_blendv_ps(wrapped,
            _mm_sub_ps(_mm_set1_ps(0x1.921fb6p+1f), wrapped), high);
    Row low = _mm_cmplt_ps(first, _mm_set1_ps(-0x1.921fb6p+0f));
    Row arg = _mm_blendv_ps(first,
            _mm_sub_ps(_mm_set1_ps(-0x1.921fb6p+1f), first), low);
    Row z = product(seen, arg, arg);
    Row s = product(seen, arg, polynomial(seen, w->sine, z));
    Row c = _mm_xor_ps(polynomial(seen, w->cosine, z),
            _mm_and_ps(_mm_or_ps(high, low), _mm_set1_ps(-0.0f)));

    Row czsz = _mm_unpacklo_ps(LANE(c, 2), LANE(s, 2));
    Row side = _mm_shuffle_ps(czsz, _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 0, 1));
    Row p = load_pair(w->p);
    Row q = load_pair(w->q);
    Row cy_sy = _mm_shuffle_ps(c, s, _MM_SHUFFLE(3, 1, 1, 1));
    Row sy_cy = _mm_shuffle_ps(s, c, _MM_SHUFFLE(3, 1, 1, 1));
    cy_sy = _mm_blend_ps(cy_sy, _mm_setzero_ps(), 8);
    sy_cy = _mm_blend_ps(sy_cy, _mm_setzero_ps(), 8);
    Row tilt = product(seen, sy_cy, _mm_movelh_ps(czsz, q));
    Row b = _mm_add_ps(product(seen, tilt, LANE(s, 0)),
            product(seen, product(seen, side, LANE(c, 0)), load_row(w->u)));
    Row c_row = _mm_add_ps(product(seen, tilt, LANE(c, 0)),
            product(seen, product(seen, side, LANE(s, 0)), load_row(w->v)));
    Basis basis = {
        product(seen, product(seen, cy_sy, _mm_movelh_ps(czsz, p)), splat(w->scale)),
        product(seen, b, splat(w->scale + 4)),
        product(seen, c_row, splat(w->scale + 8))
    };
    return basis;
}

/* For j = 256 + i, entry i is ((524288 / (2*j+1) + 1) / 2) - 256
   with integer division. These are the eight high fraction bits of the estimate. */
static const unsigned char estimate_fraction[256] = {
    255, 253, 251, 249, 247, 245, 243, 241, 240, 238, 236, 234, 232, 230, 229, 227,
    225, 223, 221, 220, 218, 216, 215, 213, 211, 210, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 194, 192, 191, 189, 188, 186, 185, 183, 182, 180, 179, 177, 176,
    174, 173, 172, 170, 169, 167, 166, 165, 163, 162, 161, 159, 158, 157, 156, 154,
    153, 152, 150, 149, 148, 147, 145, 144, 143, 142, 141, 139, 138, 137, 136, 135,
    134, 132, 131, 130, 129, 128, 127, 126, 124, 123, 122, 121, 120, 119, 118, 117,
    116, 115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101,
    100, 99, 98, 97, 96, 95, 94, 93, 92, 91, 90, 89, 88, 88, 87, 86,
    85, 84, 83, 82, 81, 81, 80, 79, 78, 77, 76, 75, 75, 74, 73, 72,
    71, 70, 70, 69, 68, 67, 66, 66, 65, 64, 63, 63, 62, 61, 60, 59,
    59, 58, 57, 56, 56, 55, 54, 53, 53, 52, 51, 51, 50, 49, 48, 48,
    47, 46, 46, 45, 44, 44, 43, 42, 42, 41, 40, 40, 39, 38, 38, 37,
    36, 36, 35, 34, 34, 33, 32, 32, 31, 30, 30, 29, 29, 28, 27, 27,
    26, 26, 25, 24, 24, 23, 23, 22, 21, 21, 20, 20, 19, 18, 18, 17,
    17, 16, 16, 15, 15, 14, 13, 13, 12, 12, 11, 11, 10, 10, 9, 9,
    8, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0,
};

NUMERIC_INLINE Row determinant(__m128i *seen, Basis b)
{
    Row pos = product(seen, product(seen, b.a, NEXT(b.b)), PREV(b.c));
    Row neg = product(seen, product(seen, b.a, PREV(b.b)), NEXT(b.c));
    Row t = _mm_sub_ps(pos, neg);
    Row sums = _mm_add_ps(t, _mm_movehdup_ps(t));
    return _mm_add_ss(sums, _mm_movehl_ps(sums, sums));
}

NUMERIC_INLINE Row cofactor(__m128i *seen, Row r, Row x, Row y, Row neg_x, Row neg_y)
{
    Row pos = product(seen, x, y);
    return product(seen, r, fused(seen, pos, negate(neg_x), neg_y));
}

typedef struct { Basis rows; Row bias; } Inverse;

NUMERIC_INLINE int invert(__m128i *seen, Basis b, const unsigned char *origin, Inverse *out)
{
    Row d = determinant(seen, b);
    uint32_t bits = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(d));
    /* With DAZ and gradual results, a tiny determinant is signed zero
       when the guest consumes it in the comparison and estimate. */
    if (seen && (bits & ~SIGN_BIT) < UINT32_C(0x00800000))
        bits &= SIGN_BIT;
    int singular = (bits << 1) == 0;
    Row two = _mm_set_ss(2.0f), r;
    if (singular) {
        /* Signed infinity times zero has the special correction of two. */
        r = _mm_set_ss(to_float(bits | UINT32_C(0x7f800000)));
        r = _mm_mul_ss(r, two);
        r = _mm_mul_ss(r, two);
    } else {
        unsigned exponent = (bits >> 23) & 255;
        /* This interval keeps both refinements normal. */
        if (exponent - 1u >= 251u)
            return 0;
        unsigned fraction = estimate_fraction[(bits >> 15) & 255];
        uint32_t estimate = (253u << 23) - (bits & UINT32_C(0xff800000)) + (fraction << 15);
        r = _mm_set_ss(to_float(estimate));
        r = _mm_mul_ss(r, _mm_fnmadd_ss(r, d, two));
        r = _mm_mul_ss(r, _mm_fnmadd_ss(r, d, two));
    }
    r = LANE(r, 0);

    Row x = b.a, y = b.b, z = b.c, pad = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(x, y, z, pad);
    Row i = cofactor(seen, r, NEXT(y), PREV(z), PREV(y), NEXT(z));
    Row j = cofactor(seen, r, NEXT(z), PREV(x), PREV(z), NEXT(x));
    Row k = cofactor(seen, r, PREV(y), NEXT(x), PREV(x), NEXT(y));
    Row bias;
    if (origin) {
        bias = product(seen, negate(i), splat(origin));
        bias = fused(seen, bias, negate(j), splat(origin + 4));
        bias = fused(seen, bias, negate(k), splat(origin + 8));
    } else {
        Row minus_zero = _mm_set1_ps(-0.0f);
        bias = _mm_mul_ps(i, minus_zero);
        bias = _mm_fmadd_ps(minus_zero, j, bias);
        bias = _mm_fmadd_ps(minus_zero, k, bias);
    }
    if (singular) {
        Row zero = _mm_setzero_ps();
        *out = (Inverse){{zero, zero, zero}, zero};
    } else {
        *out = (Inverse){{i, j, k}, bias};
    }
    return 1;
}

NUMERIC_INLINE Row transform(__m128i *seen, const Inverse *inv, Row p)
{
    Row v = product(seen, inv->rows.a, LANE(p, 0));
    v = fused(seen, v, inv->rows.b, LANE(p, 1));
    v = fused(seen, v, inv->rows.c, LANE(p, 2));
    return _mm_add_ps(v, inv->bias);
}

static int read_world(const Memory *m, uint64_t context_address, World *w, int *reason)
{
    /* One conservative alias check covers all fixed-address cells and
       maps. Each actual read still resolves only its required bytes. */
    unsigned cover = GRAVITY_ORIGIN_CELL + 8 - GRAVITY_CYCLE_LOW;
    if (overlaps(GRAVITY_CYCLE_LOW, cover, m->frame, 512) ||
            overlaps(GRAVITY_CYCLE_LOW, cover, m->air, 4)) {
        *reason = GRAVITY_ALIAS;
        return 0;
    }
#define FIXED(dst, address, n) do { \
        (dst) = m->resolve(address, n); \
        if (!(dst)) { *reason = GRAVITY_RANGE; return 0; } \
    } while (0)
#define INPUT(dst, base, off, n) do { \
        (dst) = read_span(m, base, off, n, 1, reason); \
        if (!(dst)) return 0; \
    } while (0)
    const unsigned char *context, *emitter, *origin_cell, *coeff;
    const unsigned char *source;
#define COPY_INPUT(member, base, off) do { \
        INPUT(source, base, off, sizeof w->member); \
        memcpy(w->member, source, sizeof w->member); \
    } while (0)
#define COPY_FIXED(member, address) do { \
        FIXED(source, address, sizeof w->member); \
        memcpy(w->member, source, sizeof w->member); \
    } while (0)
    INPUT(context, context_address, GRAVITY_SET, 16);
    COPY_INPUT(basis, address_at(context), GRAVITY_BASIS);
    INPUT(emitter, address_at(context + 8), GRAVITY_SCALES, 36);
    COPY_INPUT(scale, address_at(emitter), 0);
    COPY_INPUT(angle, address_at(emitter + 8), 0);
    COPY_INPUT(rate, address_at(emitter + 16), 0);
    memcpy(w->factor, emitter + 24, sizeof w->factor);
    FIXED(origin_cell, GRAVITY_ORIGIN_CELL, 8);
    COPY_INPUT(origin, address_at(origin_cell), GRAVITY_ORIGIN);
    FIXED(coeff, GRAVITY_SINE_CELL, 16);
    COPY_INPUT(sine, address_at(coeff), 0);
    COPY_INPUT(cosine, address_at(coeff + 8), 0);
    COPY_FIXED(p, GRAVITY_ROTATION_P);
    COPY_FIXED(q, GRAVITY_ROTATION_Q);
    COPY_FIXED(u, GRAVITY_ROTATION_C);
    COPY_FIXED(v, GRAVITY_ROTATION_D);
    const unsigned char *nl, *nh, *pl, *ph;
    FIXED(nl, GRAVITY_CYCLE_LOW, 8);
    FIXED(nh, GRAVITY_CYCLE_HIGH, 8);
    FIXED(pl, GRAVITY_REVERSE_LOW, 8);
    FIXED(ph, GRAVITY_REVERSE_HIGH, 8);
#undef FIXED
#undef INPUT
#undef COPY_FIXED
#undef COPY_INPUT
    if (address_at(nl) != UINT64_C(0x0b0a090807060504) ||
        address_at(nh) != UINT64_C(0x0f0e0d0c03020100) ||
        address_at(pl) != UINT64_C(0x030201000b0a0908) ||
        address_at(ph) != UINT64_C(0x0f0e0d0c07060504)) {
        *reason = GRAVITY_CONSTANT;
        return 0;
    }
    return 1;
}

/* For a finite normal magnitude, return -1 for a fraction, or the low
   integer bit. Above 2^24 every binary32 integer is even. */
static inline int integer_parity(uint32_t magnitude)
{
    unsigned exponent = magnitude >> 23;
    if (exponent < 127)
        return -1;
    if (exponent > 150)
        return 0;
    unsigned shift = 150 - exponent;
    uint32_t significand = (magnitude & UINT32_C(0x007fffff)) | UINT32_C(0x00800000);
    if (significand & ((1u << shift) - 1))
        return -1;
    return (significand >> shift) & 1;
}

/* Time is classified as bits, including for the two precedence shortcuts. */
static inline int air_power(uint32_t base, uint32_t time, unsigned flush, uint32_t *out)
{
    if (time == ONE_BITS) {
        *out = base;
        return 1;
    }
    uint32_t mag = base & ~SIGN_BIT;
    if (time == (SIGN_BIT | ONE_BITS)) {
        if (mag > UINT32_C(0x7f800000)) {
            *out = base | UINT32_C(0x00400000);
            return 1;
        }
        if (flush && mag < UINT32_C(0x00800000)) {
            *out = (base & SIGN_BIT) | UINT32_C(0x7f800000);
            return 1;
        }
        if (flush && mag > UINT32_C(0x7e800000)) {
            *out = base & SIGN_BIT;
            return 1;
        }
        *out = to_bits(1.0f / to_float(base));
        return 1;
    }
    uint32_t tm = time & ~SIGN_BIT;
    if (tm == 0) {
        int signaling = mag > UINT32_C(0x7f800000) && !(mag & UINT32_C(0x00400000));
        *out = signaling ? (base | UINT32_C(0x00400000)) : ONE_BITS;
        return 1;
    }
    if ((mag - UINT32_C(0x00800000)) >= UINT32_C(0x7f000000) ||
            (tm - UINT32_C(0x00800000)) >= UINT32_C(0x7f000000))
        return 0;
    uint32_t sign = 0;
    if (base & SIGN_BIT) {
        int parity = integer_parity(tm);
        if (parity < 0) {
            *out = UINT32_C(0x7fc00000);
            return 1;
        }
        if (parity)
            sign = SIGN_BIT;
    }
    uint32_t power = to_bits(gravity_library_power(to_float(mag), to_float(time)));
    if (power < UINT32_C(0x01000000) || power >= UINT32_C(0x7f000000))
        return 0;
    *out = sign | power;
    return 1;
}

/* A worker can reuse emitter geometry across particles. The cache owns
   only numerical values. Every call resolves all live ranges, validates
   the maps, and compares every input byte before reusing the inverses. */
typedef struct {
    int mode;
    World inputs;
    Inverse set, emitter;
} Geometry;

static _Thread_local Geometry previous;

NUMERIC_INLINE int world_direction(__m128i *seen, const World *w, Row *direction)
{
    int mode = seen ? 2 : 1;
    Geometry *g = &previous;
    if (g->mode != mode || memcmp(&g->inputs, w, sizeof *w)) {
        Basis set = {load_row(w->basis), load_row(w->basis + 16), load_row(w->basis + 32)};
        Inverse first, second;
        if (!invert(seen, set, NULL, &first) ||
                !invert(seen, rotation_basis(seen, w), w->origin, &second))
            return 0;
        if (seen && !_mm_testz_si128(*seen, *seen))
            return 0;
        g->inputs = *w;
        g->set = first;
        g->emitter = second;
        g->mode = mode;
    }
    *direction = transform(seen, &g->emitter, transform(seen, &g->set, *direction));
    return 1;
}

NUMERIC_INLINE int calculate(__m128i *seen, const World *w, Row direction,
        Row strength, Row time, Row *step)
{
    if (w && !world_direction(seen, w, &direction))
        return 0;
    Row factor = product(seen, time, product(seen, strength, _mm_set1_ps(0.01f)));
    *step = product(seen, factor, direction);
    return 1;
}

static inline int decline(int *reason, int why)
{
    *reason = why;
    return 0;
}

/* For these local inputs every nonzero factor has magnitude >= 2^-39.
   Even after the hundredth and all three factors, the exact product
   remains above 2^-126. Zeros retain the ordinary IEEE sign rules. */
static inline int local_gradual_safe(Row direction, Row strength, uint32_t time)
{
    uint32_t tm = time & ~SIGN_BIT;
    if (tm && tm < UINT32_C(0x2c000000))
        return 0;
    Row inputs = _mm_blend_ps(direction, strength, 8);
    __m128i mag = _mm_and_si128(_mm_castps_si128(inputs), _mm_set1_epi32(0x7fffffff));
    __m128i small = _mm_cmpgt_epi32(_mm_set1_epi32(0x2c000000), mag);
    return _mm_testz_si128(small, mag);
}

int vfx_gravity(const GravityCall *call, GravityResult *result, int *reason)
{
    if (call->stack_top - 512 > GUEST_LIMIT - 512 ||
            call->module > GUEST_LIMIT - GRAVITY_OUTPUT - 16)
        return decline(reason, GRAVITY_RANGE);
    Memory m = {call->resolve, call->stack_top - 512, call->module + GRAVITY_OUTPUT};
    if (!call->writable(m.frame, 512))
        return decline(reason, GRAVITY_RANGE);
    if (overlaps(m.air, 16, m.frame, 512))
        return decline(reason, GRAVITY_ALIAS);
    if (!call->resolve(m.air, 16) || !call->writable(m.air, 16))
        return decline(reason, GRAVITY_STORE);
    const unsigned char *module = read_span(&m, call->module, GRAVITY_DIRECTION, 25, 0, reason);
    if (!module)
        return 0;
    const unsigned char *air = read_span(&m, address_at(module + 16), 0, 4, 0, reason);
    if (!air)
        return 0;
    const unsigned char *strength = read_span(&m, address_at(module + 8), 0, 4, 1, reason);
    if (!strength)
        return 0;
    const unsigned char *direction = read_span(&m, address_at(module), 0, 12, 1, reason);
    if (!direction)
        return 0;

    int world_space = module[24] == 1;
    World w;
    if (world_space && !read_world(&m, call->context, &w, reason))
        return 0;

    uint32_t multiplier;
    if (!air_power(word_at(air), call->time_bits, call->flush_to_zero, &multiplier))
        return decline(reason, GRAVITY_POWER);

    Row dir = load_triple(direction);
    Row strength_row = splat(strength);
    Row time = _mm_set1_ps(to_float(call->time_bits));
    Row step;
    int ok;
    if (call->flush_to_zero &&
            (world_space || !local_gradual_safe(dir, strength_row, call->time_bits))) {
        unsigned saved = _mm_getcsr();
        /* DAZ implements input flushing. Keep results gradual so that
           even a midpoint that FTZ would turn into zero is observable. */
        _mm_setcsr(saved | _MM_DENORMALS_ZERO_ON);
        __m128i seen = _mm_setzero_si128();
        ok = calculate(&seen, world_space ? &w : NULL, dir, strength_row, time, &step);
        _mm_setcsr(saved);
        ok = ok && _mm_testz_si128(seen, seen);
        if (ok) {
            __m128i bits = _mm_castps_si128(step);
            __m128i exp = _mm_and_si128(bits, _mm_set1_epi32(0x7f800000));
            __m128i tiny = _mm_cmpeq_epi32(exp, _mm_setzero_si128());
            step = _mm_andnot_ps(_mm_and_ps(_mm_castsi128_ps(tiny),
                        _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff))), step);
        }
    } else {
        ok = calculate(NULL, world_space ? &w : NULL, dir, strength_row, time, &step);
    }
    if (!ok)
        return decline(reason, GRAVITY_VALUE);
    __m128i exp_mask = _mm_set1_epi32(0x7f800000);
    __m128i exps = _mm_and_si128(_mm_castps_si128(step), exp_mask);
    int exceptional = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(exps, exp_mask)));
    if (exceptional & 7)
        return decline(reason, GRAVITY_VALUE);

    __m128i output = _mm_slli_si128(_mm_castps_si128(step), 4);
    output = _mm_or_si128(output, _mm_cvtsi32_si128((int)multiplier));
    memcpy(result, &output, sizeof output);
    *reason = GRAVITY_DONE;
    return 1;
}

#else

int vfx_gravity(const GravityCall *call, GravityResult *result, int *reason)
{
    (void)call;
    (void)result;
    *reason = GRAVITY_ISA;
    return 0;
}

#endif
