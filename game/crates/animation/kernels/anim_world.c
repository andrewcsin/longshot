#include "anim_world.h"
#include <immintrin.h>
#include <string.h>

#ifdef __FAST_MATH__
#error This kernel requires round-to-nearest arithmetic without reassociation.
#endif

typedef struct {
    uint64_t at;
    uint32_t bytes;
    int reason;
    const AnimWorldCall *call;
} Access;

static int intersects(uint64_t a, unsigned n, uint64_t b, unsigned m)
{
    return a - b < m || b - a < n;
}

static const unsigned char *field(Access *s, uint64_t a, unsigned n)
{
    if (intersects(a, n, s->at, s->bytes)) {
        s->reason = ANIM_WORLD_ALIAS;
        return NULL;
    }
    return s->call->range(a, n);
}

static int address_word(AnimWorldRange read, uint64_t at, uint64_t *word)
{
    const void *p = read(at, 8);
    if (!p)
        return 0;
    memcpy(word, p, 8);
    return 1;
}

static uint32_t word32(const void *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static float as_float(uint32_t bits)
{
    float v;
    memcpy(&v, &bits, 4);
    return v;
}

static uint32_t as_bits(float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return bits;
}

#define MAG UINT32_C(0x7fffffff)
#define INF UINT32_C(0x7f800000)
#define QUIET UINT32_C(0x00400000)
#define NORMAL UINT32_C(0x00800000)

/* Keep the low part of an exact product-plus-add in two binary64 numbers.
   All binary32 products, including the tiniest, are exact in binary64. */
static double sum_error(double a, double b, double sum)
{
    if (__builtin_fabs(a) >= __builtin_fabs(b))
        return b - (sum - a);
    return a - (sum - b);
}

/* boundary: an operation met the flush boundary class (SPEC.md 0.5). nan: an operation's result was a NaN, which the
   Arm and main's lift (x86's NaN rules) can store with different bits; a NaN only copied (2.4, P3) is not one. */
typedef struct {
    int fz, boundary, nan;
} Arithmetic;

static uint32_t made(Arithmetic *fp, uint32_t r)
{
    fp->nan |= (r & MAG) > INF;
    return r;
}

static uint32_t operand(uint32_t v, int fz)
{
    return fz && (v & MAG) < NORMAL ? v & ~MAG : v;
}

static uint32_t nan_pair(uint32_t a, uint32_t b)
{
    if ((a & MAG) > INF && !(a & QUIET)) return a | QUIET;
    if ((b & MAG) > INF && !(b & QUIET)) return b | QUIET;
    return (a & MAG) > INF ? a : b;
}

static uint32_t product_bits(Arithmetic *fp, uint32_t a, uint32_t b)
{
    a = operand(a, fp->fz);
    b = operand(b, fp->fz);
    uint32_t x = a & MAG, y = b & MAG;
    if (x > INF || y > INF) return nan_pair(a, b);
    if ((!x && y == INF) || (!y && x == INF)) return INF | QUIET;
    uint32_t r = as_bits(as_float(a) * as_float(b));
    if (fp->fz && (r & MAG) == NORMAL &&
        (double)as_float(x) * as_float(y) < (double)as_float(NORMAL))
        fp->boundary = 1;
    return operand(r, fp->fz);
}

static uint32_t fused_bits(Arithmetic *fp, uint32_t a, uint32_t b, uint32_t c)
{
    a = operand(a, fp->fz);
    b = operand(b, fp->fz);
    c = operand(c, fp->fz);
    uint32_t x = a & MAG, y = b & MAG, z = c & MAG;
    if (z > INF && !(c & QUIET)) return c | QUIET;
    if (x > INF && !(a & QUIET)) return a | QUIET;
    if (y > INF && !(b & QUIET)) return b | QUIET;
    if ((!x && y == INF) || (!y && x == INF)) return INF | QUIET;
    if (z > INF) return c;
    if (x > INF || y > INF) return nan_pair(a, b);
    if (x == INF || y == INF) {
        uint32_t inf = ((a ^ b) & ~MAG) | INF;
        return z == INF && c != inf ? INF | QUIET : inf;
    }
    if (z == INF) return c;

    double p = (double)as_float(a) * as_float(b);
    double add = as_float(c);
    double s = p + add;
    double err = sum_error(p, add, s);
    /* Round to odd before narrowing. A discarded tail can only affect the
       final rounding when the double sits on a binary32 midpoint. */
    uint64_t u;
    memcpy(&u, &s, sizeof u);
    if (err != 0 && !(u & 1)) {
        u += ((err > 0) == (s > 0)) ? UINT64_C(1) : UINT64_MAX;
        memcpy(&s, &u, sizeof s);
    }
    uint32_t r = as_bits((float)s);
    if (fp->fz && (r & MAG) == NORMAL &&
        __builtin_fabs(s) < (double)as_float(NORMAL))
        fp->boundary = 1;
    return operand(r, fp->fz);
}

static uint32_t add_bits(Arithmetic *fp, uint32_t a, uint32_t b)
{
    a = operand(a, fp->fz);
    b = operand(b, fp->fz);
    if ((a & MAG) > INF || (b & MAG) > INF) return nan_pair(a, b);
    if ((a & MAG) == INF && (a ^ b) == UINT32_C(0x80000000))
        return INF | QUIET;
    return operand(as_bits(as_float(a) + as_float(b)), fp->fz);
}

static uint32_t reciprocal_bits(Arithmetic *fp, uint32_t a)
{
    a = operand(a, fp->fz);
    if ((a & MAG) > INF) return a | QUIET;
    return operand(as_bits(1.0f / as_float(a)), fp->fz);
}

static uint32_t product(Arithmetic *fp, uint32_t a, uint32_t b)
{
    return made(fp, product_bits(fp, a, b));
}

static uint32_t fused(Arithmetic *fp, uint32_t a, uint32_t b, uint32_t c)
{
    return made(fp, fused_bits(fp, a, b, c));
}

static uint32_t add(Arithmetic *fp, uint32_t a, uint32_t b)
{
    return made(fp, add_bits(fp, a, b));
}

static uint32_t reciprocal(Arithmetic *fp, uint32_t a)
{
    return made(fp, reciprocal_bits(fp, a));
}

/* Missing rows select identity. Missing scale and ps skip the scale step
   and parent scale compensation, respectively. Returns ANIM_WORLD_DONE, or the reason the call is declined: NARROW
   (an operation in the flush boundary class) before NAN (an operation that made a NaN). */
static int exact_bone(unsigned char *dst, const unsigned char *parent,
                      const unsigned char *rows, const unsigned char *scale,
                      const unsigned char *ps, int fz)
{
    Arithmetic fp = { fz, 0, 0 };
    uint32_t m[4][4], out[4][4];
    memcpy(m, parent, sizeof m);
    if (ps) {
        for (int k = 0; k < 3; ++k) {
            uint32_t q = reciprocal(&fp, word32(ps + 4*k));
            for (int j = 0; j < 4; ++j)
                m[k][j] = product(&fp, m[k][j], q);
        }
    }
    if (rows) {
        for (int k = 0; k < 4; ++k) {
            uint32_t v[3];
            for (int j = 0; j < 3; ++j) {
                v[j] = word32(rows + 16*k + 4*j);
                if (ps && k == 3)
                    v[j] = product(&fp, v[j], word32(ps + 4*j));
            }
            for (int j = 0; j < 4; ++j) {
                uint32_t t = product(&fp, m[0][j], v[0]);
                t = fused(&fp, m[1][j], v[1], t);
                t = fused(&fp, m[2][j], v[2], t);
                if (k == 3)
                    t = ps ? add(&fp, m[3][j], t) : add(&fp, t, m[3][j]);
                out[k][j] = t;
            }
        }
    } else {
        memcpy(out, m, sizeof out);
    }
    if (scale) {
        for (int k = 0; k < 3; ++k)
            for (int j = 0; j < 4; ++j)
                out[k][j] = product(&fp, out[k][j], word32(scale + 4*k));
    }
    memcpy(dst, out, sizeof out);
    return fp.boundary ? ANIM_WORLD_NARROW : fp.nan ? ANIM_WORLD_NAN : ANIM_WORLD_DONE;
}

#if defined(__AVX2__) && defined(__FMA__)
static __m256 join(__m128 lo, __m128 hi)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
}

#define SPLAT(x,k) _mm_shuffle_ps((x),(x),_MM_SHUFFLE(k,k,k,k))
#define BOTH_SPLAT(x,k) _mm256_permute_ps((x),_MM_SHUFFLE(k,k,k,k))

static __m256 chains(__m256 x, __m256 y, __m256 z, __m256 rows)
{
    __m256 t = _mm256_mul_ps(x, BOTH_SPLAT(rows,0));
    t = _mm256_fmadd_ps(y, BOTH_SPLAT(rows,1), t);
    return _mm256_fmadd_ps(z, BOTH_SPLAT(rows,2), t);
}

/* Certify each bone using its inputs, including the parent's reciprocals.
   If all nonzero magnitudes are in [2^-20, 2^20], U and T' are zero or
   at least 2^-40 in magnitude, hence multiples of 2^-63. Translation
   products and partial sums are multiples of 2^-126. The rotation rows
   are multiples of 2^-43, so their chains are multiples of 2^-106 and
   scaling cannot take a nonzero result below 2^-126. Even the largest
   scaled chain is below 2^83, so no operation makes an infinity or a NaN.
   Outside these bounds we replay exactly. */
typedef struct { __m256i least, greatest; } Bounds;

static inline void observe(Bounds *b, __m256 v)
{
    __m256i mag = _mm256_slli_epi32(_mm256_castps_si256(v), 1);
    b->least = _mm256_min_epu32(b->least, _mm256_sub_epi32(mag, _mm256_set1_epi32(1)));
    b->greatest = _mm256_max_epu32(b->greatest, mag);
}

static inline int ordinary(Bounds b)
{
    __m256i lo = _mm256_set1_epi32((int)(as_bits(0x1p-20f)*2-1));
    __m256i hi = _mm256_set1_epi32((int)(as_bits(0x1p20f)*2));
    __m256i a = _mm256_cmpeq_epi32(b.least, _mm256_max_epu32(b.least, lo));
    __m256i z = _mm256_cmpeq_epi32(b.greatest, _mm256_min_epu32(b.greatest, hi));
    return (unsigned)_mm256_movemask_epi8(_mm256_and_si256(a,z)) == UINT32_MAX;
}

static inline void fast_bone(unsigned char *dst, const unsigned char *parent,
                             const unsigned char *rows, const unsigned char *scale,
                             const unsigned char *ps, Bounds *b)
{
    __m256 a = _mm256_loadu_ps((const float *)parent);
    __m256 d = _mm256_loadu_ps((const float *)(parent+32));
    if (rows || scale || ps) {
        observe(b, a);
        observe(b, d);
        __m128 x = _mm256_castps256_ps128(a), y = _mm256_extractf128_ps(a,1);
        __m128 z = _mm256_castps256_ps128(d), last = _mm256_extractf128_ps(d,1);
        __m128 tscale = _mm_set1_ps(1.0f);
        if (ps) {
            tscale = _mm_loadu_ps((const float *)ps);
            tscale = _mm_shuffle_ps(tscale,tscale,_MM_SHUFFLE(0,2,1,0));
            __m128 q = _mm_div_ps(_mm_set1_ps(1.0f), tscale);
            /* A zero divisor makes q infinite and forces the exact replay. */
            observe(b, join(tscale,q));
            x = _mm_mul_ps(x,SPLAT(q,0));
            y = _mm_mul_ps(y,SPLAT(q,1));
            z = _mm_mul_ps(z,SPLAT(q,2));
        }
        if (rows) {
            __m256 r = _mm256_loadu_ps((const float *)rows);
            __m256 s = _mm256_loadu_ps((const float *)(rows+32));
            observe(b, r);
            observe(b, s);
            if (ps) {
                __m128 t = _mm256_extractf128_ps(s,1);
                t = _mm_shuffle_ps(t,t,_MM_SHUFFLE(0,2,1,0));
                s = _mm256_insertf128_ps(s,_mm_mul_ps(t,tscale),1);
            }
            __m256 xx = join(x,x);
            __m256 yy = join(y,y), zz = join(z,z);
            a = chains(xx, yy, zz, r);
            d = chains(xx, yy, zz, s);
            last = _mm_add_ps(_mm256_extractf128_ps(d,1), last);
            z = _mm256_castps256_ps128(d);
        } else {
            a = join(x,y);
        }
        if (scale) {
            __m128 sc = _mm_loadu_ps((const float *)scale);
            observe(b, _mm256_zextps128_ps256(sc));
            a = _mm256_mul_ps(a,join(SPLAT(sc,0),SPLAT(sc,1)));
            z = _mm_mul_ps(z,SPLAT(sc,2));
        }
        d = join(z,last);
    }
    _mm256_storeu_ps((float *)dst,a);
    _mm256_storeu_ps((float *)(dst+32),d);
}
#endif

static inline int traverse(Access *s, AnimWorldOut *out, uint64_t bones,
                           uint64_t local, uint64_t world,
                           const unsigned char *initial, int fast)
{
    const AnimWorldCall *c = s->call;
    const unsigned char *prior_scale[ANIM_WORLD_MAX];
#if defined(__AVX2__) && defined(__FMA__)
    Bounds bounds = { _mm256_set1_epi32(-1), _mm256_setzero_si256() };
#else
    (void)fast;
#endif
    uint32_t first = (uint32_t)c->first, count = s->bytes / 64;
    uint64_t bi = bones + (uint64_t)first*ANIM_BONE_BYTES + ANIM_BONE_PARENT;
    uint64_t li = local + (uint64_t)first*ANIM_LOCAL_BYTES;
    for (uint32_t k = 0; k < count; ++k, bi += ANIM_BONE_BYTES, li += ANIM_LOCAL_BYTES) {
        const unsigned char *pi = field(s, bi, 2);
        const unsigned char *fl = field(s, li, 4);
        if (!pi || !fl) return s->reason;
        uint16_t p;
        memcpy(&p, pi, 2);
        uint32_t rel = (uint32_t)p - first;
        const unsigned char *parent;
        if (rel < k) parent = out->data + 64*rel;
        else if (rel < count) parent = initial + 64*rel;
        else {
            parent = c->range(world + (uint64_t)p*64, 64);
            if (!parent) return ANIM_WORLD_RANGE;
        }

        uint32_t flags = word32(fl);
        int unit = (flags & ANIM_FLAG_UNIT_SCALE) == ANIM_FLAG_UNIT_SCALE;
        int ident = (flags & ANIM_FLAG_IDENTITY) == ANIM_FLAG_IDENTITY;
        const unsigned char *ps = NULL, *scale = NULL, *rows = NULL;
        unsigned char wrapped_rows[64];
        if (!unit || !ident) {
            unsigned offset = unit ? ANIM_LOCAL_ROWS : ANIM_LOCAL_SCALE;
            unsigned bytes = (unit ? 0 : 16) + (ident ? 0 : 64);
            uint64_t at = li + offset;
            const unsigned char *tail = field(s, at, bytes);
            if (tail) {
                if (!unit) scale = tail;
                if (!ident) rows = tail + (unit ? 0 : 16);
            } else {
                /* Across address zero the fields can be valid separately
                   even though they cannot be resolved as one host span. */
                if (s->reason == ANIM_WORLD_ALIAS || at <= UINT64_MAX - (bytes-1))
                    return s->reason;
                if (!unit) {
                    scale = field(s, at, 16);
                    if (!scale) return s->reason;
                }
                if (!ident) {
                    for (unsigned j = 0; j < 4; ++j) {
                        const void *r = field(s, li + ANIM_LOCAL_ROWS + j*16, 16);
                        if (!r) return s->reason;
                        memcpy(wrapped_rows + j*16, r, 16);
                    }
                    rows = wrapped_rows;
                }
            }
        }
        prior_scale[k] = scale;
        if (flags & ANIM_FLAG_COMPENSATE) {
            if (rel <= k) {
ps = prior_scale[rel];
            } else {
                uint64_t pl = local + (uint64_t)p*ANIM_LOCAL_BYTES;
                const unsigned char *pf = field(s, pl, 4);
                if (!pf) return s->reason;
                if ((word32(pf) & ANIM_FLAG_UNIT_SCALE) != ANIM_FLAG_UNIT_SCALE) {
                    ps = field(s, pl + ANIM_LOCAL_SCALE, 16);
                    if (!ps) return s->reason;
                }
            }
        }
        unsigned char *dst = out->data + 64*k;
#if defined(__AVX2__) && defined(__FMA__)
        if (fast) fast_bone(dst, parent, rows, scale, ps, &bounds);
        else
#endif
        {
            int why = exact_bone(dst, parent, rows, scale, ps, c->fz);
            if (why != ANIM_WORLD_DONE) return why;
        }
    }
#if defined(__AVX2__) && defined(__FMA__)
    if (fast && !ordinary(bounds)) return ANIM_WORLD_VALUE;
#endif
    return ANIM_WORLD_DONE;
}

int anim_world(const AnimWorldCall *call, AnimWorldOut *o, int *why)
{
    *why = ANIM_WORLD_DONE;
    if (call->first >= call->end) {
        o->written = 0;
        return 1;
    }
    uint32_t count = (uint32_t)call->end - (uint32_t)call->first;
    if (count > ANIM_WORLD_MAX) {
        *why = ANIM_WORLD_SIZE;
        return 0;
    }
    *why = ANIM_WORLD_RANGE;
    if (call->first < 0) return 0;
    uint64_t sk, bones, local, world, pose = call->pose;
    if (!address_word(call->range, pose, &sk) ||
        !address_word(call->range, sk + ANIM_SKEL_BONES, &bones) ||
        !address_word(call->range, pose + ANIM_POSE_LOCAL, &local) ||
        !address_word(call->range, pose + ANIM_POSE_WORLD, &world)) return 0;
    Access s = {world + (uint64_t)call->first*64, count*64, ANIM_WORLD_RANGE, call};
    if (s.at > UINT64_MAX - (s.bytes - 1)) return 0;
    if (intersects(pose, 8, s.at, s.bytes) ||
        intersects(pose + ANIM_POSE_LOCAL, 16, s.at, s.bytes) ||
        intersects(sk + ANIM_SKEL_BONES, 8, s.at, s.bytes)) {
        *why = ANIM_WORLD_ALIAS;
        return 0;
    }
    const unsigned char *initial = call->range(s.at, s.bytes);
    if (!initial) return 0;
    unsigned mxcsr = _mm_getcsr();
#if defined(__AVX2__) && defined(__FMA__)
    *why = traverse(&s, o, bones, local, world, initial, 1);
    if (*why == ANIM_WORLD_VALUE)
#endif
    *why = traverse(&s, o, bones, local, world, initial, 0);
    _mm_setcsr(mxcsr);
    if (*why != ANIM_WORLD_DONE) return 0;
    if (!call->store(s.at, s.bytes)) {
        *why = ANIM_WORLD_STORE;
        return 0;
    }
    o->written = 1;
    o->at = s.at;
    o->bytes = s.bytes;
    return 1;
}
