#include "vfx_pemit.h"
#include <immintrin.h>
#include <stddef.h>
#include <string.h>

/* The exact arithmetic path records tininess before rounding, even for an
   intermediate whose bits never reach the output block. */
static _Thread_local int rounded_up;
#define PEMIT_ON_FZ_ROUNDUP() (rounded_up = 1)
#include "pemit_arm.h"

typedef const unsigned char *Bytes;

static inline uint32_t word(Bytes p)
{
    uint32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

static inline uint64_t address(Bytes p)
{
    uint64_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

typedef struct {
    uint64_t start, size;
} Span;

static inline int overlaps(Span a, Span b)
{
    /* Distances on the unsigned address ring also handle wrapping spans. */
    return a.start - b.start < b.size || b.start - a.start < a.size;
}

typedef struct {
    Span reads[26], writes[6];
    unsigned nr, nw;
    int marks;
} Access;

static inline void read_span(Access *a, uint64_t start, uint64_t size)
{
    a->reads[a->nr++] = (Span){start, size};
}

static inline void write_span(Access *a, uint64_t start, uint64_t size)
{
    a->writes[a->nw++] = (Span){start, size};
}

static int copy_span(const PemitCall *call, Access *a, PemitCopy *copy,
                     uint64_t source, uint64_t dest, uint64_t size)
{
    if (!size) return PEMIT_DONE;
    if (!call->range(source, size)) return PEMIT_RANGE;
    if (!call->store(dest, size)) return PEMIT_STORE;
    read_span(a, source, size);
    write_span(a, dest, size);
    *copy = (PemitCopy){dest, source, size};
    return PEMIT_DONE;
}

static int buffers(const PemitCall *call, Bytes e, Access *a, PemitOut *out)
{
    uint64_t slot = (uint64_t)(int64_t)call->slot;
    if (e[0x1b8] == 1) {
        uint64_t dest = address(e + 0x108);
        if (dest) {
            if (!call->store(dest, 4)) return PEMIT_STORE;
            write_span(a, dest, 4);
            out->word_at = dest;
            out->word = word(e + 0xe8);
            out->word_written = 1;
        }
        uint32_t first = word(e + 0x140), end = word(e + 0x144);
        if (end > first) {
            int err = copy_span(call, a, &out->copy[0], address(e + 0x128) + first,
                                address(e + 0x1d8) + slot * address(e + 0x1c0) + first,
                                end - first);
            if (err) return err;
        }
    }
    if (word(e + 0x20) == 1 && e[0x288] == 1) {
        uint64_t count_at = call->system + 0x568;
        Bytes np = call->range(count_at, 4);
        if (!np) return PEMIT_RANGE;
        read_span(a, count_at, 4);
        int32_t n = (int32_t)word(np);
        if (n > 3 || slot > 2) return PEMIT_SLOT;
        if (!call->store(call->emitter + 0x110, 24)) return PEMIT_STORE;
        a->marks = (int)a->nw;
        write_span(a, call->emitter + 0x110, 24);
        memcpy(out->marks, e + 0x110, 24);
        int32_t low = (int32_t)word(e + 0x218), high = (int32_t)word(e + 0x21c);
        for (int i = 0; i < n; ++i) {
            if (low < out->marks[i]) out->marks[i] = low;
            if (high > out->marks[3 + i]) out->marks[3 + i] = high;
        }
        uint64_t off = 0, size = address(e + 0x200);
        if ((int32_t)word(e + 0x220) > 1) {
            low = out->marks[slot];
            high = out->marks[3 + slot];
            uint64_t stride = address(e + 0x208);
            off = stride * (uint64_t)(int64_t)low;
            size = high < low ? 0 : stride * ((uint32_t)high - (uint32_t)low + 1u);
        }
        out->marks[slot] = 0x7fffffff;
        out->marks[3 + slot] = -1;
        out->marks_written = 1;
        int err = copy_span(call, a, &out->copy[1], address(e + 0x1f8) + off,
                            address(e + 0x2a8) + slot * address(e + 0x290) + off, size);
        if (err) return err;
    }
    if (e[0x2e0] == 1 && (int32_t)word(e + 0xd0) > 0)
        return copy_span(call, a, &out->copy[2], address(e + 0x2c8),
                         address(e + 0x300) + slot * address(e + 0x2e8),
                         (uint64_t)word(e + 0xd0) * 16);
    return PEMIT_DONE;
}

typedef struct {
    Bytes m, n, set_color, set_words, sys_color;
    Bytes scale, ab, ar, ob, rate;
    Bytes sn, cs, p, q, c, d;
    uint64_t sine_at, cosine_at;
} Draw;

static inline Bytes fetch(const PemitCall *call, Access *a, uint64_t start, uint64_t size)
{
    read_span(a, start, size);
    return call->range(start, size);
}

/* Resolve a bounding span when nearby inputs share a mapping. An unmapped
   gap has no significance: retry with the individual required reads. */
static inline Span envelope(uint64_t lo, uint64_t hi, uint64_t width)
{
    uint64_t size = hi - lo;
    return (Span){lo, size > UINT64_MAX - width ? 0 : size + width};
}

static int draw_inputs(const PemitCall *call, Bytes e, Access *a, Draw *d)
{
    uint64_t set = call->set;
    read_span(a, set + 0x70, 0x2d0);
    d->m = call->range(set + 0x70, 0x2d0);
    if (d->m) {
        d->n = d->m + 0x200;
        d->set_color = d->m + 0x290;
        d->set_words = d->m + 0x2b0;
    } else {
        d->m = call->range(set + 0x70, 64);
        d->n = call->range(set + 0x270, 80);
        d->set_color = call->range(set + 0x300, 16);
        d->set_words = call->range(set + 0x320, 32);
        if (!d->m || !d->n || !d->set_color || !d->set_words) return PEMIT_RANGE;
    }
    d->sys_color = fetch(call, a, call->system + 0xea0, 16);
    uint64_t sc = address(e + 0x530), ab = address(e + 0x538), ar = address(e + 0x540);
    uint64_t ob = address(e + 0x558), rate = address(e + 0x560);
    uint64_t lo = sc, hi = sc;
    #define EXTEND(v) do { if ((v) < lo) lo = (v); if ((v) > hi) hi = (v); } while (0)
    EXTEND(ab); EXTEND(ar); EXTEND(ob); EXTEND(rate);
    #undef EXTEND
    Span v = envelope(lo, hi, 12);
    Bytes vecs = v.size && v.size <= 0x4000 ? call->range(lo, v.size) : NULL;
    if (vecs) {
        read_span(a, v.start, v.size);
        d->scale = vecs + (sc - lo); d->ab = vecs + (ab - lo);
        d->ar = vecs + (ar - lo); d->ob = vecs + (ob - lo);
        d->rate = vecs + (rate - lo);
    } else {
        d->scale = fetch(call, a, sc, 12); d->ab = fetch(call, a, ab, 12);
        d->ar = fetch(call, a, ar, 12); d->ob = fetch(call, a, ob, 12);
        d->rate = fetch(call, a, rate, 12);
        if (!d->scale || !d->ab || !d->ar || !d->ob || !d->rate) return PEMIT_RANGE;
    }
    read_span(a, PEMIT_ROW_Q, PEMIT_COSINE_CELL + 8 - PEMIT_ROW_Q);
    const uint64_t rom_size = PEMIT_COSINE_CELL + 8 - PEMIT_ROW_Q;
    Bytes rom = call->range(PEMIT_ROW_Q, rom_size);
    Bytes cells;
    if (rom) {
        cells = rom + (PEMIT_SINE_CELL - PEMIT_ROW_Q);
        d->p = rom + (PEMIT_ROW_P - PEMIT_ROW_Q); d->q = rom;
        d->c = rom + (PEMIT_ROW_C - PEMIT_ROW_Q);
        d->d = rom + (PEMIT_ROW_D - PEMIT_ROW_Q);
    } else {
        cells = call->range(PEMIT_SINE_CELL, 16);
        d->p = call->range(PEMIT_ROW_P, 8); d->q = call->range(PEMIT_ROW_Q, 8);
        d->c = call->range(PEMIT_ROW_C, 16); d->d = call->range(PEMIT_ROW_D, 16);
        if (!d->p || !d->q || !d->c || !d->d) return PEMIT_RANGE;
    }
    if (!cells || !d->sys_color) return PEMIT_RANGE;
    d->sine_at = address(cells); d->cosine_at = address(cells + 8);
    if (rom && d->sine_at - PEMIT_ROW_Q <= rom_size - 20 &&
               d->cosine_at - PEMIT_ROW_Q <= rom_size - 20) {
        d->sn = rom + (d->sine_at - PEMIT_ROW_Q);
        d->cs = rom + (d->cosine_at - PEMIT_ROW_Q);
        return PEMIT_DONE;
    }
    lo = d->sine_at < d->cosine_at ? d->sine_at : d->cosine_at;
    hi = d->sine_at < d->cosine_at ? d->cosine_at : d->sine_at;
    Span coeffs = envelope(lo, hi, 20);
    Bytes table = coeffs.size && coeffs.size <= 0x4000 ? call->range(lo, coeffs.size) : NULL;
    if (table) {
        read_span(a, lo, coeffs.size);
        d->sn = table + (d->sine_at - lo); d->cs = table + (d->cosine_at - lo);
    } else {
        d->sn = fetch(call, a, d->sine_at, 20); d->cs = fetch(call, a, d->cosine_at, 20);
        if (!d->sn || !d->cs) return PEMIT_RANGE;
    }
    return PEMIT_DONE;
}

static __attribute__((noinline)) void exact_draw_spans(Access *a, const PemitCall *call,
                                                        Bytes e, const Draw *d)
{
    read_span(a, call->set + 0x70, 64); read_span(a, call->set + 0x270, 80);
    read_span(a, call->set + 0x300, 16); read_span(a, call->set + 0x320, 32);
    read_span(a, call->system + 0xea0, 16);
    read_span(a, address(e + 0x530), 12); read_span(a, address(e + 0x538), 12);
    read_span(a, address(e + 0x540), 12); read_span(a, address(e + 0x558), 12);
    read_span(a, address(e + 0x560), 12);
    read_span(a, PEMIT_SINE_CELL, 16);
    read_span(a, d->sine_at, 20); read_span(a, d->cosine_at, 20);
    read_span(a, PEMIT_ROW_P, 8); read_span(a, PEMIT_ROW_Q, 8);
    read_span(a, PEMIT_ROW_C, 16); read_span(a, PEMIT_ROW_D, 16);
}

static int aliases(const Access *a, uint64_t frame)
{
    Span stack = {frame, PEMIT_FRAME_SIZE};
    for (unsigned i = 0; i < a->nr; ++i)
        if (overlaps(a->reads[i], stack)) return 1;
    for (unsigned j = 0; j < a->nw; ++j) {
        Span w = a->writes[j];
        if (overlaps(w, stack)) return 1;
        for (unsigned k = 0; k < j; ++k)
            if (overlaps(w, a->writes[k])) return 1;
        /* Only the emitter read can intersect the mark write. */
        for (unsigned i = ((int)j == a->marks); i < a->nr; ++i)
            if (overlaps(w, a->reads[i])) return 1;
    }
    return 0;
}

typedef __m128 Row;
#define LANE(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i,i,i,i))
#define INLINE static inline __attribute__((always_inline))

static inline Row four(Bytes p) { return _mm_loadu_ps((const float *)p); }
static inline Row pair(Bytes p)
{
    return _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
}

static inline Row three(Bytes p)
{
    return _mm_movelh_ps(pair(p), _mm_load_ss((const float *)(p + 8)));
}

static inline Row bits(uint32_t u)
{
    return _mm_castsi128_ps(_mm_set1_epi32((int)u));
}

static inline Row neg(Row x) { return _mm_xor_ps(x, bits(0x80000000u)); }
static inline void put(unsigned char *p, Row v) { _mm_storeu_ps((float *)p, v); }

typedef struct {
    int native, fz;
    __m128i minimum;
} Arithmetic;

/* A nonzero input of magnitude >= 2^-32 is a multiple of 2^-55.
   Products and matrix accumulations of such inputs are multiples of
   2^-110. See the checks at the polynomial and rotation below. */
INLINE Row watch(Arithmetic *a, Row r)
{
#if defined(__FMA__) && defined(__SSE4_1__)
    if (a->native && a->fz) {
        __m128i mag = _mm_slli_epi32(_mm_castps_si128(r), 1);
        a->minimum = _mm_min_epu32(a->minimum, _mm_sub_epi32(mag, _mm_set1_epi32(1)));
    }
#else
    (void)a;
#endif
    return r;
}

#define SOFT_BINARY(name, op)                                      \
static __attribute__((noinline)) Row name(Row x, Row y, int fz)     \
{                                                                   \
    uint32_t a[4], b[4];                                            \
    memcpy(a, &x, 16); memcpy(b, &y, 16);                          \
    for (int i = 0; i < 4; ++i) a[i] = op(a[i], b[i], fz);         \
    memcpy(&x, a, 16);                                              \
    return x;                                                       \
}
SOFT_BINARY(soft_mul, pa_mul)
SOFT_BINARY(soft_add, pa_add)
SOFT_BINARY(soft_sub, pa_sub)

static __attribute__((noinline)) Row soft_fma(Row x, Row y, Row z, int fz)
{
    uint32_t a[4], b[4], c[4];
    memcpy(a, &x, 16); memcpy(b, &y, 16); memcpy(c, &z, 16);
    for (int i = 0; i < 4; ++i) a[i] = pa_fma(a[i], b[i], c[i], fz);
    memcpy(&x, a, 16);
    return x;
}

INLINE Row mul(Arithmetic *a, Row x, Row y)
{
    return a->native ? _mm_mul_ps(x, y) : soft_mul(x, y, a->fz);
}

INLINE Row add(Arithmetic *a, Row x, Row y)
{
    return a->native ? _mm_add_ps(x, y) : soft_add(x, y, a->fz);
}

INLINE Row sub(Arithmetic *a, Row x, Row y)
{
    return a->native ? _mm_sub_ps(x, y) : soft_sub(x, y, a->fz);
}

INLINE Row fused(Arithmetic *a, Row x, Row y, Row z)
{
#if defined(__FMA__)
    if (a->native) return _mm_fmadd_ps(y, z, x);
#endif
    return soft_fma(x, y, z, a->fz);
}

INLINE Row even(Arithmetic *a, Row x)
{
#if defined(__SSE4_1__)
    if (a->native) return _mm_round_ps(x, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
#endif
    uint32_t v[4];
    memcpy(v, &x, 16);
    for (int i = 0; i < 4; ++i) v[i] = pa_rint(v[i], a->fz);
    memcpy(&x, v, 16);
    return x;
}

static inline Row select_row(Row mask, Row yes, Row no)
{
#if defined(__SSE4_1__)
    return _mm_blendv_ps(no, yes, mask);
#else
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
#endif
}

INLINE Row polynomial(Arithmetic *a, Row z, Bytes coeff)
{
    Row c = four(coeff);
    Row last = _mm_set1_ps(pa_f32(word(coeff + 16)));
#if defined(__SSE4_1__)
    if (a->native && a->fz) {
        /* Nonzero addends >= 2^-32 cannot cancel a 48-bit exact product
           to a nonzero magnitude below 2^-80. Require all coefficients
           in this range, including the first factor. */
        __m128i m = _mm_min_epu32(_mm_slli_epi32(_mm_castps_si128(c), 1),
                                  _mm_slli_epi32(_mm_castps_si128(last), 1));
        a->minimum = _mm_min_epu32(a->minimum, m);
    }
#endif
    Row p = fused(a, LANE(c, 1), neg(z), LANE(c, 0));
    p = fused(a, neg(LANE(c, 2)), z, p);
    p = fused(a, LANE(c, 3), z, p);
    p = fused(a, neg(last), z, p);
    return fused(a, bits(0x3f800000), z, p);
}

INLINE Row transform(Arithmetic *a, Row m0, Row m1, Row m2, Row r)
{
    Row v = mul(a, m0, LANE(r, 0));
    v = fused(a, v, m1, LANE(r, 1));
    return fused(a, v, m2, LANE(r, 2));
}

static inline Row with_one(Row r)
{
#if defined(__SSE4_1__)
    return _mm_blend_ps(r, bits(0x3f800000), 8);
#else
    __m128i xyz = _mm_set_epi32(0, -1, -1, -1);
    return _mm_or_ps(_mm_and_ps(r, _mm_castsi128_ps(xyz)),
                     _mm_castsi128_ps(_mm_set_epi32(0x3f800000,0,0,0)));
#endif
}

/* Specialize the same graph for hardware FMA (with/without the FZ guard)
   and for exact software replay. Stores are only to private staging. */
INLINE int rows(const Draw *d, Bytes e, unsigned char *block, int native, int fz)
{
    Arithmetic math = {native, fz, _mm_set1_epi32(-1)};
    Arithmetic *a = &math;
    Row zero = _mm_setzero_ps();
    Row ab = watch(a, three(d->ab)), ar = watch(a, three(d->ar));
    Row ak = watch(a, three(e + 0x548));
    Row deg = fused(a, ab, ak, ar);
    Row x = mul(a, deg, bits(0x3c8efa35));
    Row n = even(a, mul(a, x, bits(0x3e22f983)));
    Row y = fused(a, x, bits(0xc0c90fdb), n);
    Row above = _mm_cmpgt_ps(y, bits(0x3fc90fdb));
    Row y1 = select_row(above, sub(a, bits(0x40490fdb), y), y);
    Row below = _mm_cmpgt_ps(bits(0xbfc90fdb), y1);
    Row y2 = select_row(below, sub(a, bits(0xc0490fdb), y1), y1);
    y2 = watch(a, y2);
    Row z = mul(a, y2, y2);
    Row s = mul(a, y2, polynomial(a, z, d->sn));
    Row c = polynomial(a, z, d->cs);
    c = _mm_xor_ps(c, _mm_and_ps(_mm_or_ps(above, below), bits(0x80000000)));

    /* Three row factors give magnitude >= 2^-96, so the following
       sums are multiples of 2^-119. Inspect the scaled rows themselves
       before using them as matrix factors. */
    s = watch(a, s); c = watch(a, c);
    Row c2s2 = _mm_unpackhi_ps(c, s);
    Row s1zero = _mm_unpacklo_ps(LANE(s, 1), zero);
    Row c1zero = _mm_unpacklo_ps(LANE(c, 1), zero);
    Row p = watch(a, pair(d->p)), q = watch(a, pair(d->q));
    Row g0 = mul(a, _mm_movelh_ps(c2s2, s1zero), _mm_movelh_ps(LANE(c, 1), p));
    Row u0 = native ? g0 : mul(a, _mm_movelh_ps(LANE(c, 1), s1zero), _mm_movelh_ps(c2s2, p));
    Row k = mul(a, _mm_movelh_ps(LANE(s, 1), c1zero), _mm_movelh_ps(c2s2, q));
    Row j = _mm_shuffle_ps(c2s2, zero, _MM_SHUFFLE(0,0,0,1));
    Row kc = watch(a, four(d->c)), kd = watch(a, four(d->d));
    Row g1a = mul(a, k, LANE(s, 0)), g2a = mul(a, k, LANE(c, 0));
    Row j1 = mul(a, j, LANE(c, 0)), j2 = mul(a, j, LANE(s, 0));
    Row g1 = add(a, g1a, mul(a, j1, kc));
    Row g2 = add(a, g2a, mul(a, j2, kd));
    Row sc = watch(a, three(d->scale));
    Row r0 = mul(a, g0, LANE(sc, 0));
    Row r1 = mul(a, g1, LANE(sc, 1));
    Row r2 = mul(a, g2, LANE(sc, 2));
    Row ob = watch(a, three(d->ob)), rate = watch(a, three(d->rate));
    Row ok = watch(a, three(e + 0x568));
    Row t = with_one(fused(a, ob, ok, rate));
    watch(a, r0); watch(a, r1); watch(a, r2); watch(a, t);
    Row m0 = watch(a, four(d->m)), m1 = watch(a, four(d->m + 16));
    Row m2 = watch(a, four(d->m + 32)), m3 = watch(a, four(d->m + 48));
    Row e0 = transform(a, m0, m1, m2, r0), e1 = transform(a, m0, m1, m2, r1);
    Row e2 = transform(a, m0, m1, m2, r2), et = transform(a, m0, m1, m2, t);
    Row e3 = add(a, m3, et);
    if (native) {
        /* NaNs in any computed row propagate to these sums, including
           lane 3 of the rotation rows (unused by the matrix multiply). */
        Row probe = _mm_add_ps(_mm_add_ps(r0, r1), r2);
        probe = _mm_add_ps(probe, _mm_add_ps(_mm_add_ps(e0, e1), _mm_add_ps(e2, e3)));
        if (_mm_movemask_ps(_mm_cmpunord_ps(probe, probe))) return 0;
#if defined(__SSE4_1__)
        if (fz && _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(
                _mm_min_epu32(a->minimum, _mm_set1_epi32(0x5efffffe)), a->minimum)))) return 0;
#endif
    }
    if (!native && fz && rounded_up) return 0;
    put(block, e0); put(block + 16, e1); put(block + 32, e2); put(block + 48, with_one(e3));
    put(block + 0xc0, r0); put(block + 0xd0, r1); put(block + 0xe0, r2); put(block + 0xf0, t);
    put(block + 0x100, u0); put(block + 0x110, g1); put(block + 0x120, g2); put(block + 0x130, t);
    return 1;
}

static __attribute__((noinline)) int exact_rows(const Draw *d, Bytes e, unsigned char *block, int fz)
{
    rounded_up = 0;
    return rows(d, e, block, 0, fz);
}

static int draw_rows(const Draw *d, Bytes e, unsigned char *block, int fz)
{
    unsigned saved = _mm_getcsr();
    int ok;
#if defined(__SSE4_1__) && defined(__FMA__)
    ok = fz ? rows(d, e, block, 1, 1) : rows(d, e, block, 1, 0);
    if (!ok)
#endif
        ok = exact_rows(d, e, block, fz);
    _mm_setcsr(saved);
    return ok;
}

static void raw_constants(const Draw *d, Bytes e, unsigned char *b)
{
    memcpy(b + 0x40, d->m, 64);
    memcpy(b + 0x80, d->n, 64);
    uint32_t one = 0x3f800000;
    memcpy(b + 0x7c, &one, 4);
    memcpy(b + 0xbc, &one, 4);
    memcpy(b + 0x140, d->n + 64, 12); memcpy(b + 0x14c, e + 0xe4, 4);
    memcpy(b + 0x150, d->scale, 12);  memcpy(b + 0x15c, e + 0xdc, 4);
    memcpy(b + 0x160, d->set_color, 12); memcpy(b + 0x16c, e + 0xe0, 4);
    memcpy(b + 0x170, d->set_words, 16);
    put(b + 0x180, bits(one)); put(b + 0x190, bits(one));
    memcpy(b + 0x1a0, e + 0xd4, 8); memset(b + 0x1a8, 0, 8);
    memcpy(b + 0x1b0, d->set_words + 16, 12); memset(b + 0x1bc, 0, 4);
    memcpy(b + 0x1c0, d->sys_color, 12); memset(b + 0x1cc, 0, 4);
}

int vfx_pemit(const PemitCall *call, PemitOut *o, int *why)
{
    PemitOut pending;
    memset(&pending, 0, offsetof(PemitOut, block));
    Access access;
    access.nr = access.nw = 0;
    access.marks = -1;
    Bytes e = fetch(call, &access, call->emitter, 0x574);
    int err = PEMIT_RANGE;
    if (!e) goto decline;
    err = buffers(call, e, &access, &pending);
    if (err) goto decline;
    Draw draw;
    unsigned buffer_reads = access.nr;
    if (e[0x4f0] == 1) {
        pending.block_at = address(e + 0x508) + (uint64_t)(int64_t)call->slot * address(e + 0x520);
        if (!call->store(pending.block_at, PEMIT_BLOCK_SIZE)) { err = PEMIT_STORE; goto decline; }
        write_span(&access, pending.block_at, PEMIT_BLOCK_SIZE);
        err = draw_inputs(call, e, &access, &draw);
        if (err) goto decline;
        pending.block_written = 1;
    }
    if (aliases(&access, call->frame)) {
        err = PEMIT_ALIAS;
        if (!pending.block_written) goto decline;
        access.nr = buffer_reads;
        exact_draw_spans(&access, call, e, &draw);
        if (aliases(&access, call->frame)) goto decline;
    }
    if (pending.block_written) {
        if (!draw_rows(&draw, e, o->block, call->fz)) { err = PEMIT_VALUE; goto decline; }
        raw_constants(&draw, e, o->block);
    }
    memcpy(o, &pending, offsetof(PemitOut, block));
    *why = PEMIT_DONE;
    return 1;
decline:
    *why = err;
    return 0;
}
