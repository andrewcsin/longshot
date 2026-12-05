#include "anim_world.h"
#include <immintrin.h>
#include <string.h>

#ifdef __FAST_MATH__
#error "anim_world requires round-to-nearest arithmetic without reassociation"
#endif

#define SIGN UINT32_C(0x80000000)
#define INF  UINT32_C(0x7f800000)
#define HIDDEN UINT32_C(0x00800000)
#define QUIET UINT32_C(0x00400000)

static uint32_t bits_at(const void *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint64_t address_at(const void *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static int overlaps(uint64_t a, uint64_t n, uint64_t b, uint64_t m)
{
    return a - b < m || b - a < n;
}

static int has(uint32_t flags, uint32_t mask)
{
    return (flags & mask) == mask;
}

/* Exact finite arithmetic for the exceptional path and machines without FMA.
   A term is an unsigned integer times a power of two, with a separate sign. */
static uint32_t significand(uint32_t v)
{
    return (v & (HIDDEN - 1)) | ((v & INF) ? HIDDEN : 0);
}

static int power(uint32_t v)
{
    int e = (v & INF) >> 23;
    return (e ? e : 1) - 150;
}

struct arithmetic {
    int fz;
    int narrow;
};

static uint32_t rounded(uint64_t m, int e, uint32_t sign, struct arithmetic *mode)
{
    if (!m)
        return sign;
    int high = 63 - __builtin_clzll(m);
    int exponent = high + e;
    if (exponent > 127)
        return sign | INF;
    int unit = exponent < -126 ? -149 : exponent - 23;
    int shift = unit - e;
    uint64_t fraction;
    if (shift <= 0) {
        fraction = m << -shift;
    } else if (shift >= 64) {
        fraction = shift == 64 && m > (UINT64_C(1) << 63);
    } else {
        fraction = m >> shift;
        uint64_t half = UINT64_C(1) << (shift - 1);
        uint64_t tail = m & (half + half - 1);
        fraction += tail > half || (tail == half && (fraction & 1));
    }
    /* Below the normal range, rounding in units of 2^-149 gives HIDDEN
       exactly when the lift rounds up to the smallest normal. Arm flushes
       on the exact magnitude, so that operation requires a decline. */
    if (mode->fz && exponent < -126) {
        mode->narrow |= fraction == HIDDEN;
        return sign;
    }
    /* Adding the implicit leading bit carries into the exponent on rounding up. */
    uint32_t base = exponent < -126 ? 0 : (uint32_t)(exponent + 126) << 23;
    return sign | (base + (uint32_t)fraction);
}

static uint32_t operand(uint32_t v, int fz)
{
    return fz && (v & ~SIGN) < HIDDEN ? v & SIGN : v;
}

static int signaling(uint32_t v)
{
    return (v & ~SIGN) > INF && !(v & QUIET);
}

static uint32_t nan_pair(uint32_t a, uint32_t b)
{
    if (signaling(a)) return a | QUIET;
    if (signaling(b)) return b | QUIET;
    return (a & ~SIGN) > INF ? a : b;
}

static uint32_t product(uint32_t a, uint32_t b, struct arithmetic *mode)
{
    a = operand(a, mode->fz);
    b = operand(b, mode->fz);
    uint32_t x = a & ~SIGN, y = b & ~SIGN, sign = (a ^ b) & SIGN;
    if (x > INF || y > INF)
        return nan_pair(a, b);
    if (x == INF || y == INF)
        return x && y ? sign | INF : INF | QUIET;
    return rounded((uint64_t)significand(a) * significand(b),
                   power(a) + power(b), sign, mode);
}

static uint64_t shift_sticky(uint64_t x, unsigned distance)
{
    if (!distance) return x;
    if (distance >= 64) return x != 0;
    return (x >> distance) | ((x << (64 - distance)) != 0);
}

static uint32_t fused(uint32_t a, uint32_t b, uint32_t c, struct arithmetic *mode)
{
    a = operand(a, mode->fz);
    b = operand(b, mode->fz);
    c = operand(c, mode->fz);
    uint32_t x = a & ~SIGN, y = b & ~SIGN, z = c & ~SIGN;
    uint32_t sign = (a ^ b) & SIGN;
    if (x >= INF || y >= INF || z >= INF) {
        if (signaling(c)) return c | QUIET;
        if ((!x && y == INF) || (!y && x == INF)) return INF | QUIET;
        if (signaling(a)) return a | QUIET;
        if (signaling(b)) return b | QUIET;
        if (z > INF) return c;
        if (x > INF) return a;
        if (y > INF) return b;
        if (x == INF || y == INF)
            return z == INF && (c & SIGN) != sign ? INF | QUIET : INF | sign;
        return c;
    }
    uint64_t p = (uint64_t)significand(a) * significand(b);
    int ep = power(a) + power(b);
    if (!p) return z ? c : sign & c;
    if (!z) return rounded(p, ep, sign, mode);

    uint64_t q = significand(c);
    /* Leave a carry bit above both terms and at least 15 guard bits below
       the product. Only a strictly smaller term can lose bits on alignment. */
    int lp = __builtin_clzll(p) - 1, lq = __builtin_clzll(q) - 1;
    p <<= lp;
    q <<= lq;
    ep -= lp;
    int eq = power(c) - lq;
    if (ep < eq || (ep == eq && p < q)) {
        uint64_t temp = p; p = q; q = temp;
        int et = ep; ep = eq; eq = et;
        uint32_t other_sign = c & SIGN;
        c = sign;
        sign = other_sign;
    }
    q = shift_sticky(q, (unsigned)(ep - eq));
    uint64_t magnitude = sign == (c & SIGN) ? p + q : p - q;
    return magnitude ? rounded(magnitude, ep, sign, mode) : 0;
}

static uint32_t sum(uint32_t a, uint32_t b, struct arithmetic *mode)
{
    if ((a & ~SIGN) > INF || (b & ~SIGN) > INF)
        return nan_pair(a, b);
    return fused(a, UINT32_C(0x3f800000), b, mode);
}

static uint32_t reciprocal(uint32_t a, int fz)
{
    a = operand(a, fz);
    uint32_t x = a & ~SIGN;
    if (x > INF) return a | QUIET;
    if (!x) return (a & SIGN) | INF;
    if (x == INF || (fz && x > UINT32_C(0x7e800000))) return a & SIGN;
    float divisor, quotient;
    memcpy(&divisor, &a, 4);
    quotient = 1.0f / divisor;
    memcpy(&a, &quotient, 4);
    return a;
}

/* Null optional records denote steps omitted by this bone's flags. */
static int exact_matrix(uint8_t *dest, const uint8_t *parent,
                         const uint8_t *rows, const uint8_t *scale,
                         const uint8_t *parent_scale, int fz)
{
    struct arithmetic mode = {fz, 0};
    uint32_t p[4][4], out[4][4];
    memcpy(p, parent, sizeof p);
    if (parent_scale) {
        for (int k = 0; k < 3; ++k) {
            uint32_t r = reciprocal(bits_at(parent_scale + 4*k), fz);
            for (int j = 0; j < 4; ++j)
                p[k][j] = product(p[k][j], r, &mode);
        }
    }
    if (rows) {
        for (int k = 0; k < 4; ++k) {
            uint32_t v[4];
            memcpy(v, rows + 16*k, sizeof v);
            if (k == 3 && parent_scale)
                for (int t = 0; t < 3; ++t)
                    v[t] = product(v[t], bits_at(parent_scale + 4*t), &mode);
            for (int j = 0; j < 4; ++j) {
                uint32_t r = product(p[0][j], v[0], &mode);
                r = fused(p[1][j], v[1], r, &mode);
                r = fused(p[2][j], v[2], r, &mode);
                if (k == 3)
                    r = parent_scale ? sum(p[3][j], r, &mode) : sum(r, p[3][j], &mode);
                out[k][j] = r;
            }
        }
    } else {
        memcpy(out, p, sizeof out);
    }
    if (scale)
        for (int k = 0; k < 3; ++k) {
            uint32_t s = bits_at(scale + 4*k);
            for (int j = 0; j < 4; ++j)
                out[k][j] = product(out[k][j], s, &mode);
        }
    memcpy(dest, out, sizeof out);
    return !mode.narrow;
}

#if defined(__FMA__) && defined(__AVX2__)
static __m256 pair(const uint8_t *p)
{
    return _mm256_loadu_ps((const float *)p);
}

static __m256i outliers(__m256 v)
{
    /* Remove the sign. The accepted nonzero exponent interval is 32 wide,
       centered around unity; both signed zeros are always safe. */
    __m256i m = _mm256_slli_epi32(_mm256_castps_si256(v), 1);
    const uint32_t low = (127u - 16) << 24, span = 32u << 24;
    /* Bias the unsigned interval test so it uses a signed vector compare. */
    __m256i offset = _mm256_add_epi32(m, _mm256_set1_epi32((int)(SIGN - low)));
    __m256i bad = _mm256_cmpgt_epi32(offset, _mm256_set1_epi32((int)(SIGN + span - 1)));
    return _mm256_and_si256(bad, m);
}

static __m256 two_columns(__m256 x, __m256 y, __m256 z, __m256 rows)
{
    __m256 a = _mm256_mul_ps(x, _mm256_permute_ps(rows, 0x00));
    __m256 b = _mm256_fmadd_ps(y, _mm256_permute_ps(rows, 0x55), a);
    return _mm256_fmadd_ps(z, _mm256_permute_ps(rows, 0xaa), b);
}

static __m256 xy_factors(__m128 v)
{
    return _mm256_permutevar8x32_ps(_mm256_castps128_ps256(v),
                                    _mm256_setr_epi32(0,0,0,0,1,1,1,1));
}

static inline int matrix(uint8_t *dest, const uint8_t *parent,
                          const uint8_t *rows, const uint8_t *scale,
                          const uint8_t *parent_scale, int fz)
{
    __m256 p01 = pair(parent), p23 = pair(parent + 32);
    if (rows || scale || parent_scale) {
        __m128 sc = _mm_setzero_ps(), ps = _mm_setzero_ps();
        if (scale) sc = _mm_loadu_ps((const float *)scale);
        if (parent_scale) ps = _mm_loadu_ps((const float *)parent_scale);
        __m256 r01 = _mm256_setzero_ps(), r23 = _mm256_setzero_ps();
        if (rows) {
            r01 = pair(rows);
            r23 = pair(rows + 32);
        }
        /* For magnitudes in [2^-16, 2^16) and zero, the compensated columns
           have magnitude >= 2^-32 or are zero. Products in a rotation chain
           are multiples of 2^-94, and those in a translation chain of 2^-110.
           Rounding, cancellation and final scaling stay in normal range. */
        if (fz) {
            __m256i bad = _mm256_or_si256(outliers(p01), outliers(p23));
            bad = _mm256_or_si256(bad, outliers(_mm256_set_m128(ps, sc)));
            if (rows)
                bad = _mm256_or_si256(bad, _mm256_or_si256(outliers(r01), outliers(r23)));
            if (!_mm256_testz_si256(bad, bad))
                return exact_matrix(dest, parent, rows, scale, parent_scale, fz);
        }
        if (parent_scale) {
            /* A zero divisor needs the infinity and NaN rules of section 0.3. */
            if (fz && (_mm_movemask_ps(_mm_cmpeq_ps(ps, _mm_setzero_ps())) & 7)) {
                return exact_matrix(dest, parent, rows, scale, parent_scale, fz);
            }
            __m128 ones = _mm_set1_ps(1);
            __m128 xyz = _mm_shuffle_ps(ps, ps, _MM_SHUFFLE(2,2,1,0));
            __m128 q = _mm_div_ps(ones, xyz);
            p01 = _mm256_mul_ps(p01, xy_factors(q));
            __m128 z = _mm_mul_ps(_mm256_castps256_ps128(p23), _mm_shuffle_ps(q,q,0xaa));
            p23 = _mm256_insertf128_ps(p23, z, 0);
            if (rows) {
                __m128 t = _mm256_extractf128_ps(r23, 1);
                t = _mm_mul_ps(_mm_shuffle_ps(t,t,_MM_SHUFFLE(2,2,1,0)), xyz);
                r23 = _mm256_insertf128_ps(r23, t, 1);
            }
        }
        if (rows) {
            __m256 x = _mm256_permute2f128_ps(p01, p01, 0x00);
            __m256 y = _mm256_permute2f128_ps(p01, p01, 0x11);
            __m256 z = _mm256_permute2f128_ps(p23, p23, 0x00);
            __m128 t = _mm256_extractf128_ps(p23, 1);
            p01 = two_columns(x, y, z, r01);
            p23 = two_columns(x, y, z, r23);
            t = _mm_add_ps(_mm256_extractf128_ps(p23, 1), t);
            p23 = _mm256_insertf128_ps(p23, t, 1);
        }
        if (scale) {
            p01 = _mm256_mul_ps(p01, xy_factors(sc));
            __m128 z = _mm_mul_ps(_mm256_castps256_ps128(p23), _mm_shuffle_ps(sc,sc,0xaa));
            p23 = _mm256_insertf128_ps(p23, z, 0);
        }
        /* With gradual underflow only NaN selection needs software. Each NaN
           produced in a used lane propagates to one of the four columns. */
        if (!fz && _mm256_movemask_ps(_mm256_cmp_ps(p01, p23, _CMP_UNORD_Q)))
            return exact_matrix(dest, parent, rows, scale, parent_scale, fz);
    }
    _mm256_storeu_ps((float *)dest, p01);
    _mm256_storeu_ps((float *)(dest + 32), p23);
    return 1;
}
#else
#define matrix exact_matrix
#endif

struct bone_inputs {
    const uint8_t *parent, *rows, *scale, *parent_scale;
};

static inline int evaluate(const struct bone_inputs *inputs, uint32_t count,
                           uint8_t *dest, int fz)
{
    for (uint32_t k = 0; k < count; ++k, dest += ANIM_WORLD_BYTES) {
        const struct bone_inputs *b = &inputs[k];
        if (!matrix(dest, b->parent, b->rows, b->scale, b->parent_scale, fz))
            return 0;
    }
    return 1;
}

static int resolve_matrices(const AnimWorldCall *call, AnimWorldOut *o, int *why)
{
    int first = call->first, end = call->end;
    if (first >= end) {
        o->written = 0;
        o->at = 0;
        o->bytes = 0;
        *why = ANIM_WORLD_DONE;
        return 1;
    }
    uint32_t count = (uint32_t)end - (uint32_t)first;
    if (count > ANIM_WORLD_MAX) {
        *why = ANIM_WORLD_SIZE;
        return 0;
    }
    if (first < 0) goto range_error;
    AnimWorldRange read = call->range;
    uint64_t pose = call->pose;
    const uint8_t *sk = read(pose + ANIM_POSE_SKELETON, 8);
    const uint8_t *arrays = read(pose + ANIM_POSE_LOCAL, 16);
    if (!sk || !arrays) goto range_error;
    uint64_t bone_word = address_at(sk) + ANIM_SKEL_BONES;
    const uint8_t *bw = read(bone_word, 8);
    if (!bw) goto range_error;
    uint64_t bones = address_at(bw), local = address_at(arrays), world = address_at(arrays + 8);
    uint64_t at = world + (uint64_t)first * ANIM_WORLD_BYTES;
    uint32_t bytes = count * ANIM_WORLD_BYTES;
    if (overlaps(at, bytes, pose + ANIM_POSE_SKELETON, 8) ||
        overlaps(at, bytes, pose + ANIM_POSE_LOCAL, 16) ||
        overlaps(at, bytes, bone_word, 8)) goto alias_error;
    const uint8_t *initial = read(at, bytes);
    if (!initial) goto range_error;

    uint64_t bone = bones + (uint64_t)first * ANIM_BONE_BYTES + ANIM_BONE_PARENT;
    uint64_t record = local + (uint64_t)first * ANIM_LOCAL_BYTES;
    int near_records = overlaps(at, bytes, bone, (count-1)*ANIM_BONE_BYTES + 2) ||
                       overlaps(at, bytes, record, count*ANIM_LOCAL_BYTES);
    struct bone_inputs inputs[ANIM_WORLD_MAX];
    for (uint32_t k = 0; k < count; ++k, bone += ANIM_BONE_BYTES, record += ANIM_LOCAL_BYTES) {
        const uint8_t *bp = read(bone, 2);
        const uint8_t *fp = read(record, 4);
        if (!bp || !fp) goto range_error;
        if (near_records && (overlaps(at, bytes, bone, 2) || overlaps(at, bytes, record, 4)))
            goto alias_error;
        uint16_t p;
        memcpy(&p, bp, 2);
        uint32_t flags = bits_at(fp);
        int identity = has(flags, ANIM_FLAG_IDENTITY);
        int unit = has(flags, ANIM_FLAG_UNIT_SCALE);
        const uint8_t *rows = NULL, *scale = NULL;
        if (!unit || !identity) {
            uint64_t field = record + (unit ? ANIM_LOCAL_ROWS : ANIM_LOCAL_SCALE);
            uint32_t size = (unit ? 0 : 16) + (identity ? 0 : 64);
            if (near_records && overlaps(at, bytes, field, size)) goto alias_error;
            const uint8_t *block = read(field, size);
            if (!block) goto range_error;
            if (!unit) scale = block;
            if (!identity) rows = block + (unit ? 0 : 16);
        }
        const uint8_t *parent;
        uint32_t relative = (uint32_t)(p - first);
        if (relative < count) {
            const uint8_t *source = relative < k ? o->data : initial;
            parent = source + relative * ANIM_WORLD_BYTES;
        } else {
            parent = read(world + (uint64_t)p*ANIM_WORLD_BYTES, ANIM_WORLD_BYTES);
            if (!parent) goto range_error;
        }
        inputs[k] = (struct bone_inputs){parent, rows, scale, NULL};
        if (flags & ANIM_FLAG_COMPENSATE) {
            /* The current and earlier local records have already been checked.
               A null scale pointer means both UNIT_SCALE bits were set. */
            if (relative <= k) {
                inputs[k].parent_scale = inputs[relative].scale;
            } else {
                uint64_t pr = local + (uint64_t)p * ANIM_LOCAL_BYTES;
                if (overlaps(at, bytes, pr, 4)) goto alias_error;
                const uint8_t *pf = read(pr, 4);
                if (!pf) goto range_error;
                if (!has(bits_at(pf), ANIM_FLAG_UNIT_SCALE)) {
                    if (overlaps(at, bytes, pr + ANIM_LOCAL_SCALE, 16)) goto alias_error;
                    inputs[k].parent_scale = read(pr + ANIM_LOCAL_SCALE, 16);
                    if (!inputs[k].parent_scale) goto range_error;
                }
            }
        }
    }
    if (!call->store(at, bytes)) {
        *why = ANIM_WORLD_STORE;
        return 0;
    }
    if (!(call->fz ? evaluate(inputs, count, o->data, 1) : evaluate(inputs, count, o->data, 0))) {
        *why = ANIM_WORLD_NARROW;
        return 0;
    }
    o->written = 1;
    o->at = at;
    o->bytes = bytes;
    *why = ANIM_WORLD_DONE;
    return 1;

range_error:
    *why = ANIM_WORLD_RANGE;
    return 0;
alias_error:
    *why = ANIM_WORLD_ALIAS;
    return 0;
}

int anim_world(const AnimWorldCall *call, AnimWorldOut *o, int *why)
{
    unsigned int csr = _mm_getcsr();
    int done = resolve_matrices(call, o, why);
    _mm_setcsr(csr);
    return done;
}
