#include "vfx_pemit.h"

static _Thread_local int rounded_up_from_tiny;
#define PEMIT_ON_FZ_ROUNDUP() (rounded_up_from_tiny = 1)
#include "pemit_arm.h"
#undef PEMIT_ON_FZ_ROUNDUP

#include <immintrin.h>
#include <stddef.h>

#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
#define PEMIT_NATIVE
#endif

#if defined(PEMIT_NATIVE) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC target("tune=znver3")
#endif

typedef const unsigned char *Bytes;
typedef __m128 Row;

typedef struct {
    uint64_t at, n;
} Span;

typedef struct {
    const PemitCall *call;
    PemitRange range, store;
    uint64_t frame;
    Span writes[5];
    unsigned count;
    uint64_t first, last;
    Span read_gap;
    uint64_t marks_at;
    int wraps;
    int marks_written;
    int error;
} Memory;

static inline uint64_t word64(Bytes p)
{
    uint64_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

static inline uint32_t word32(Bytes p)
{
    uint32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

static inline int32_t signed32(Bytes p)
{
    int32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}

static inline uint64_t earlier(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static inline uint64_t later(uint64_t a, uint64_t b)
{
    return a > b ? a : b;
}

/* Unsigned differences also cover intervals that cross address zero. */
static inline int overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m)
{
    return a - b < m || b - a < n;
}

static inline int meets_frame(const Memory *m, uint64_t at, uint64_t n)
{
    return overlap(at, n, m->frame, PEMIT_FRAME_SIZE);
}

static __attribute__((noinline, cold)) int meets_one_write(const Memory *m, uint64_t at, uint64_t n)
{
    for (unsigned i = 0; i < m->count; ++i)
        if (overlap(at, n, m->writes[i].at, m->writes[i].n))
            return 1;
    return 0;
}

static inline int meets_write(const Memory *m, uint64_t at, uint64_t n)
{
    uint64_t last = at + n - 1;
    if (!m->count)
        return 0;
    if (!m->wraps && last >= at && (last < m->first || at > m->last))
        return 0;
    return meets_one_write(m, at, n);
}

static inline int conflicts_with_read(const Memory *m, uint64_t at, uint64_t n)
{
    if (n <= m->read_gap.n && at - m->read_gap.at <= m->read_gap.n - n)
        return 0;
    return meets_frame(m, at, n) || meets_write(m, at, n) ||
        (m->marks_written && overlap(at, n, m->marks_at, 24));
}

static inline void find_read_gap(Memory *m)
{
    uint64_t frame_end = m->frame + PEMIT_FRAME_SIZE;
    uint64_t marks_end = m->marks_at + 24;
    if (m->wraps || frame_end < m->frame || (m->marks_written && marks_end < m->marks_at))
        return;
    uint64_t first = earlier(m->first, m->frame);
    uint64_t last = later(m->last, frame_end - 1);
    if (m->marks_written) {
        first = earlier(first, m->marks_at);
        last = later(last, marks_end - 1);
    }
    m->read_gap = (Span){last + 1, first - (last + 1)};
}

static inline Bytes read_guest(Memory *m, uint64_t at, uint64_t n)
{
    Bytes p = m->range(at, n);
    if (!p)
        m->error = PEMIT_RANGE;
    else if (conflicts_with_read(m, at, n))
        m->error = PEMIT_ALIAS;
    else
        return p;
    return NULL;
}

static inline int check_copy_source(Memory *m, PemitCopy copy)
{
    return !copy.n || read_guest(m, copy.from, copy.n);
}

static inline int check_copy_sources(Memory *m, PemitCopy first, PemitCopy second,
                                     PemitCopy third)
{
    if (first.n && second.n && first.n <= 0x10000 && second.n <= 0x10000 && third.n <= 0x10000) {
        uint64_t at = earlier(first.from, second.from);
        if (third.n)
            at = earlier(at, third.from);
        uint64_t width = later(first.from - at + first.n, second.from - at + second.n);
        if (third.n)
            width = later(width, third.from - at + third.n);
        /* A wrapped sum cannot make a faraway source part of this cover. */
        if (width <= 0x10000 && first.from - at < width && second.from - at < width &&
            (!third.n || third.from - at < width) && !conflicts_with_read(m, at, width) &&
            m->range(at, width))
            return 1;
    }
    return check_copy_source(m, first) && check_copy_source(m, second) && check_copy_source(m, third);
}

static inline void add_write(Memory *m, uint64_t at, uint64_t n)
{
    if (!n)
        return;
    uint64_t last = at + n - 1;
    m->first = earlier(m->first, at);
    m->last = later(m->last, last);
    m->wraps |= last < at;
    m->writes[m->count++] = (Span){at, n};
}

static inline int validate_stores(Memory *m)
{
    PemitRange store = m->store;
    uint64_t width = m->last - m->first;
    if (m->count > 1 && !m->wraps && width < 0x10000 && store(m->first, width + 1))
        return 1;
    for (unsigned i = 0; i < m->count; ++i) {
        if (!store(m->writes[i].at, m->writes[i].n)) {
            m->error = PEMIT_STORE;
            return 0;
        }
    }
    return 1;
}

#ifdef __AVX2__
static inline __m256i compare_spans(__m256i a, __m256i a_end, __m256i b, __m256i b_end)
{
    return _mm256_and_si256(_mm256_cmpgt_epi64(a_end, b), _mm256_cmpgt_epi64(b_end, a));
}
#endif

static int write_aliases(const Memory *m)
{
    if (m->count <= 3) {
        if (!m->count)
            return 0;
        Span first = m->writes[0];
        if (meets_frame(m, first.at, first.n))
            return 1;
        if (m->count == 1)
            return 0;
        Span second = m->writes[1];
        if (meets_frame(m, second.at, second.n) ||
            overlap(first.at, first.n, second.at, second.n))
            return 1;
        if (m->count == 2)
            return 0;
        Span third = m->writes[2];
        return meets_frame(m, third.at, third.n) ||
            overlap(first.at, first.n, third.at, third.n) ||
            overlap(second.at, second.n, third.at, third.n);
    }
#ifdef __AVX2__
    if (!m->wraps && m->last < INT64_MAX &&
        m->frame <= INT64_MAX - PEMIT_FRAME_SIZE) {
        __m256i first = _mm256_loadu_si256((const __m256i *)m->writes);
        __m256i second = _mm256_loadu_si256((const __m256i *)(m->writes + 2));
        __m256i start = _mm256_unpacklo_epi64(first, second);
        __m256i end = _mm256_add_epi64(start, _mm256_unpackhi_epi64(first, second));
        /* Neighbors on the ring of four lanes, then opposite lanes. */
        __m256i near = compare_spans(start, end,
            _mm256_permute4x64_epi64(start, _MM_SHUFFLE(0, 3, 2, 1)),
            _mm256_permute4x64_epi64(end, _MM_SHUFFLE(0, 3, 2, 1)));
        __m256i far = compare_spans(start, end,
            _mm256_permute4x64_epi64(start, _MM_SHUFFLE(1, 0, 3, 2)),
            _mm256_permute4x64_epi64(end, _MM_SHUFFLE(1, 0, 3, 2)));
        __m256i bad = _mm256_or_si256(near, far);
        __m256i frame = _mm256_set1_epi64x((int64_t)m->frame);
        __m256i frame_end = _mm256_add_epi64(frame, _mm256_set1_epi64x(PEMIT_FRAME_SIZE));
        bad = _mm256_or_si256(bad, compare_spans(start, end, frame, frame_end));
        if (m->count == 5) {
            Span last = m->writes[4];
            if (meets_frame(m, last.at, last.n))
                return 1;
            bad = _mm256_or_si256(bad, compare_spans(start, end,
                _mm256_set1_epi64x((int64_t)last.at), _mm256_set1_epi64x((int64_t)(last.at + last.n))));
        }
        return !_mm256_testz_si256(bad, bad);
    }
#endif
    for (unsigned i = 0; i < m->count; ++i) {
        Span a = m->writes[i];
        if (meets_frame(m, a.at, a.n))
            return 1;
        for (unsigned j = 0; j < i; ++j)
            if (overlap(a.at, a.n, m->writes[j].at, m->writes[j].n))
                return 1;
    }
    return 0;
}

static inline Row bits(uint32_t x)
{
    return _mm_castsi128_ps(_mm_set1_epi32((int)x));
}

static inline Row load_row(Bytes p)
{
    return _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)p));
}

static inline Row load_pair(Bytes p)
{
    return _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
}

static inline Row with_last(Row r, Row value)
{
#ifdef __SSE4_1__
    return _mm_blend_ps(r, value, 8);
#else
    const Row mask = _mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0));
    return _mm_or_ps(_mm_andnot_ps(mask, r), _mm_and_ps(mask, value));
#endif
}

static inline Row load_three(Bytes p)
{
    __m128i lo = _mm_loadl_epi64((const __m128i *)p);
#ifdef __SSE4_1__
    return _mm_castsi128_ps(_mm_insert_epi32(lo, (int)word32(p + 8), 2));
#else
    __m128i hi = _mm_cvtsi32_si128((int)word32(p + 8));
    return _mm_castsi128_ps(_mm_unpacklo_epi64(lo, hi));
#endif
}

static inline void put_row(uint8_t *p, Row r)
{
    _mm_storeu_si128((__m128i *)p, _mm_castps_si128(r));
}

#define SPLAT(r, lane) _mm_shuffle_ps((r), (r), _MM_SHUFFLE(lane, lane, lane, lane))
#define INLINE static inline __attribute__((always_inline))

typedef struct {
    Bytes matrix, second, set_color, set_words, system_color;
    Bytes scale, angle_base, angle_rate, offset_base, offset_rate;
    Bytes sine, cosine, p, q, c, d;
} Draw;

/* These optional probes resolve several actual inputs in the flat mapping.
   They load no bytes from the holes, and a failed probe leaves exact checks
   to the individual spans. */
static inline Bytes read_cover(Memory *m, uint64_t at, uint64_t n, int *clear)
{
    *clear = !conflicts_with_read(m, at, n);
    return *clear ? m->range(at, n) : NULL;
}

static __attribute__((noinline, cold)) Bytes read_conflicted_cover(Memory *m, uint64_t at, uint64_t n)
{
    return read_guest(m, at, n);
}

static inline Bytes read_with_cover(Memory *m, uint64_t at, uint64_t n, int clear)
{
    if (!clear)
        return read_conflicted_cover(m, at, n);
    Bytes bytes = m->range(at, n);
    if (!bytes)
        m->error = PEMIT_RANGE;
    return bytes;
}

INLINE int read_draw(Memory *restrict m, Bytes e, Draw *restrict d, Bytes system_color)
{
    const PemitCall *call = m->call;
    int clear;
    uint64_t set = call->set + 0x70;
    Bytes base = read_cover(m, set, 0x2d0, &clear);
    if (base) {
        d->matrix = base;
        d->second = base + 0x200;
        d->set_color = base + 0x290;
        d->set_words = base + 0x2b0;
    } else if (!(d->matrix = read_with_cover(m, set, 64, clear)) ||
               !(d->second = read_with_cover(m, set + 0x200, 80, clear)) ||
               !(d->set_color = read_with_cover(m, set + 0x290, 16, clear)) ||
               !(d->set_words = read_with_cover(m, set + 0x2b0, 32, clear))) {
        return 0;
    }
    if (system_color) {
        if (conflicts_with_read(m, call->system + 0xea0, 16)) {
            m->error = PEMIT_ALIAS;
            return 0;
        }
        d->system_color = system_color;
    } else if (!(d->system_color = read_guest(m, call->system + 0xea0, 16))) {
        return 0;
    }

    uint64_t scale = word64(e + 0x530);
    uint64_t ab = word64(e + 0x538), ar = word64(e + 0x540);
    uint64_t ob = word64(e + 0x558), or = word64(e + 0x560);
    uint64_t first = scale, last = or;
    uint64_t width = last - first;
    if (width >= 0x10000 || ab - first > width || ar - first > width || ob - first > width) {
        first = earlier(scale, earlier(earlier(ab, ar), earlier(ob, or)));
        last = later(scale, later(later(ab, ar), later(ob, or)));
        width = last - first;
    }
    clear = 0;
    base = width < 0x10000 ? read_cover(m, first, width + 12, &clear) : NULL;
    if (base) {
        d->scale = base + (scale - first);
        d->angle_base = base + (ab - first);
        d->angle_rate = base + (ar - first);
        d->offset_base = base + (ob - first);
        d->offset_rate = base + (or - first);
    } else if (!(d->scale = read_with_cover(m, scale, 12, clear)) ||
               !(d->angle_base = read_with_cover(m, ab, 12, clear)) ||
               !(d->angle_rate = read_with_cover(m, ar, 12, clear)) ||
               !(d->offset_base = read_with_cover(m, ob, 12, clear)) ||
               !(d->offset_rate = read_with_cover(m, or, 12, clear))) {
        return 0;
    }

    const uint64_t image_first = PEMIT_ROW_Q;
    const uint64_t image_size = PEMIT_COSINE_CELL + 8 - PEMIT_ROW_Q;
    Bytes image = read_cover(m, image_first, image_size, &clear);
    Bytes sine_cell, cosine_cell;
    if (image) {
        sine_cell = image + (PEMIT_SINE_CELL - image_first);
        cosine_cell = image + (PEMIT_COSINE_CELL - image_first);
        d->p = image + (PEMIT_ROW_P - image_first);
        d->q = image;
        d->c = image + (PEMIT_ROW_C - image_first);
        d->d = image + (PEMIT_ROW_D - image_first);
    } else {
        base = clear ? m->range(PEMIT_SINE_CELL, 16) : NULL;
        if (base) {
            sine_cell = base;
            cosine_cell = base + 8;
        } else if (!(sine_cell = read_with_cover(m, PEMIT_SINE_CELL, 8, clear)) ||
                   !(cosine_cell = read_with_cover(m, PEMIT_COSINE_CELL, 8, clear))) {
            return 0;
        }
    }

    uint64_t sine = word64(sine_cell), cosine = word64(cosine_cell);
    if (image && later(sine - image_first, cosine - image_first) <= image_size - 20) {
        d->sine = image + (sine - image_first);
        d->cosine = image + (cosine - image_first);
        return 1;
    }
    int sine_in_image = image && sine - image_first <= image_size - 20;
    int cosine_in_image = image && cosine - image_first <= image_size - 20;
    first = earlier(sine, cosine);
    last = later(sine, cosine);
    int tables_clear = 0;
    base = !sine_in_image && !cosine_in_image && last - first < 0x1000
        ? read_cover(m, first, last - first + 20, &tables_clear) : NULL;
    if (base) {
        d->sine = base + (sine - first);
        d->cosine = base + (cosine - first);
    } else {
        d->sine = sine_in_image ? image + (sine - image_first)
            : read_with_cover(m, sine, 20, tables_clear);
        if (!d->sine)
            return 0;
        d->cosine = cosine_in_image ? image + (cosine - image_first)
            : read_with_cover(m, cosine, 20, tables_clear);
        if (!d->cosine)
            return 0;
    }

    return image || ((d->p = read_with_cover(m, PEMIT_ROW_P, 8, clear)) &&
                     (d->q = read_with_cover(m, PEMIT_ROW_Q, 8, clear)) &&
                     (d->c = read_with_cover(m, PEMIT_ROW_C, 16, clear)) &&
                     (d->d = read_with_cover(m, PEMIT_ROW_D, 16, clear)));
}

enum {
    FP_ARM, FP_NATIVE, FP_NATIVE_FZ
};

typedef struct {
    int mode, fz;
#ifdef PEMIT_NATIVE
    unsigned original_csr;
    __m256i boundary;
#endif
} FloatControl;

enum {
    ADD, SUB, MUL, MUL_NO_BOUNDARY, FMA, REDUCE, ROUND, GT
};

static __attribute__((noinline)) Row arm_lanes(int op, Row a, Row b, Row c, int fz)
{
    uint32_t x[4], y[4], z[4], r[4];
    memcpy(x, &a, 16);
    memcpy(y, &b, 16);
    memcpy(z, &c, 16);
    switch (op) {
    case MUL_NO_BOUNDARY:
    case MUL:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = pa_mul(x[i], y[i], fz);
        break;
    case REDUCE:
    case FMA:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = pa_fma(x[i], y[i], z[i], fz);
        break;
    case ADD:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = pa_add(x[i], y[i], fz);
        break;
    case SUB:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = pa_sub(x[i], y[i], fz);
        break;
    case ROUND:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = pa_rint(x[i], fz);
        break;
    default:
        for (unsigned i = 0; i < 4; ++i)
            r[i] = -(uint32_t)pa_gt(x[i], y[i], fz);
    }
    Row result;
    memcpy(&result, r, 16);
    return result;
}

/* Run natively with gradual underflow so the smallest normal is visible.
   The Arm path resolves that boundary, subnormal operands under flush-to-zero,
   and NaN operand priority. */
INLINE Row lane_op(FloatControl *fp, int op, Row a, Row b, Row c)
{
#ifdef PEMIT_NATIVE
    if (fp->mode != FP_ARM) {
        Row r;
        switch (op) {
        case MUL: r = _mm_mul_ps(a, b); break;
        case MUL_NO_BOUNDARY: return _mm_mul_ps(a, b);
        case FMA: r = _mm_fmadd_ps(b, c, a); break;
        case REDUCE: return _mm_fmadd_ps(b, c, a);
        case ADD: return _mm_add_ps(a, b);
        case SUB: return _mm_sub_ps(a, b);
        case ROUND: return _mm_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
        default: return _mm_cmpgt_ps(a, b);
        }
        if (fp->mode == FP_NATIVE_FZ) {
            __m128i magnitude = _mm_slli_epi32(_mm_castps_si128(r), 1);
            __m128i edge = _mm_cmpeq_epi32(magnitude, _mm_set1_epi32(0x01000000));
            fp->boundary = _mm256_or_si256(fp->boundary, _mm256_zextsi128_si256(edge));
        }
        return r;
    }
#endif
    return arm_lanes(op, a, b, c, fp->fz);
}

#define MUL(fp, a, b) lane_op((fp), MUL, (a), (b), _mm_setzero_ps())
#define MUL_NO_BOUNDARY(fp, a, b) lane_op((fp), MUL_NO_BOUNDARY, (a), (b), _mm_setzero_ps())
#define ADD(fp, a, b) lane_op((fp), ADD, (a), (b), _mm_setzero_ps())
#define SUB(fp, a, b) lane_op((fp), SUB, (a), (b), _mm_setzero_ps())
#define FMA(fp, a, b, c) lane_op((fp), FMA, (a), (b), (c))
#define REDUCE(fp, a, b, c) lane_op((fp), REDUCE, (a), (b), (c))
#define ROUND(fp, a) lane_op((fp), ROUND, (a), _mm_setzero_ps(), _mm_setzero_ps())
#define GT(fp, a, b) lane_op((fp), GT, (a), (b), _mm_setzero_ps())

INLINE Row select_row(Row mask, Row yes, Row no)
{
#ifdef __SSE4_1__
    return _mm_blendv_ps(no, yes, mask);
#else
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
#endif
}

INLINE Row polynomial(FloatControl *fp, Bytes coefficients, Row z)
{
    Row sign = bits(0x80000000);
    Row a = bits(word32(coefficients));
    Row b = bits(word32(coefficients + 4));
    Row c = bits(pa_neg(word32(coefficients + 8)));
    Row d = bits(word32(coefficients + 12));
    Row e = bits(pa_neg(word32(coefficients + 16)));
    Row p = FMA(fp, b, _mm_xor_ps(z, sign), a);
    p = FMA(fp, c, z, p);
    p = FMA(fp, d, z, p);
    p = FMA(fp, e, z, p);
    return FMA(fp, bits(0x3f800000), z, p);
}

INLINE Row through_matrix(FloatControl *fp, Row m0, Row m1, Row m2, Row r)
{
    Row x = MUL(fp, m0, SPLAT(r, 0));
    x = FMA(fp, x, m1, SPLAT(r, 1));
    return FMA(fp, x, m2, SPLAT(r, 2));
}

INLINE void write_raw_draw(const Draw *d, Bytes e, uint8_t *restrict out, Row scale,
                           Row m0, Row m1, Row m2, Row m3)
{
    const Row zero = _mm_setzero_ps(), one = bits(0x3f800000);
    put_row(out + 0x40, m0);
    put_row(out + 0x50, m1);
    put_row(out + 0x60, m2);
    put_row(out + 0x70, with_last(m3, one));
    for (unsigned i = 0; i < 48; i += 16)
        put_row(out + 0x80 + i, load_row(d->second + i));
    put_row(out + 0xb0, with_last(load_row(d->second + 48), one));
    put_row(out + 0x140, with_last(load_row(d->second + 64), bits(word32(e + 0xe4))));
    put_row(out + 0x150, with_last(scale, bits(word32(e + 0xdc))));
    put_row(out + 0x160, with_last(load_row(d->set_color), bits(word32(e + 0xe0))));
    put_row(out + 0x170, load_row(d->set_words));
    put_row(out + 0x180, one);
    put_row(out + 0x190, one);
    put_row(out + 0x1a0, load_pair(e + 0xd4));
    put_row(out + 0x1b0, with_last(load_row(d->set_words + 16), zero));
    put_row(out + 0x1c0, with_last(load_row(d->system_color), zero));
}

#ifdef PEMIT_NATIVE
typedef __m256 RowPair;

INLINE RowPair pair_rows(Row lo, Row hi)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
}

#define PAIR_SPLAT(r, lane) _mm256_permute_ps((r), _MM_SHUFFLE(lane, lane, lane, lane))

INLINE RowPair polynomial_pair(FloatControl *fp, const Draw *d, Row z)
{
    RowPair zz = pair_rows(z, z);
    RowPair sign = _mm256_set1_ps(-0.0f);
    RowPair addends = pair_rows(load_row(d->sine + 4), load_row(d->cosine + 4));
    RowPair first = pair_rows(bits(word32(d->sine)), bits(word32(d->cosine)));
    /* If |addend| >= 2^-78, a product nearly cancelling it has magnitude
       >= 2^-79. The product and addend are then multiples of 2^-126,
       which excludes the forbidden interval in every polynomial step. */
    if (fp->mode == FP_NATIVE_FZ) {
        __m256i magnitude = _mm256_and_si256(_mm256_castps_si256(addends),
                                             _mm256_set1_epi32(0x7fffffff));
        __m256i small = _mm256_cmpgt_epi32(_mm256_set1_epi32(0x18800000), magnitude);
        fp->boundary = _mm256_or_si256(fp->boundary, small);
    }
    RowPair p = _mm256_fmadd_ps(_mm256_xor_ps(zz, sign), first, PAIR_SPLAT(addends, 0));
    p = _mm256_fmadd_ps(zz, p, _mm256_xor_ps(PAIR_SPLAT(addends, 1), sign));
    p = _mm256_fmadd_ps(zz, p, PAIR_SPLAT(addends, 2));
    p = _mm256_fmadd_ps(zz, p, _mm256_xor_ps(PAIR_SPLAT(addends, 3), sign));
    /* A product that nearly cancels 1 is in [1/2, 2] in magnitude.
       Such a product lies on the 2^-48 grid, far above the boundary. */
    return _mm256_fmadd_ps(zz, p, _mm256_set1_ps(1.0f));
}

INLINE void put_pair(uint8_t *p, RowPair rows)
{
    _mm256_storeu_si256((__m256i *)p, _mm256_castps_si256(rows));
}

INLINE __m256i nonzero_magnitude(RowPair rows)
{
    __m256i magnitude = _mm256_slli_epi32(_mm256_castps_si256(rows), 1);
    return _mm256_sub_epi32(magnitude, _mm256_set1_epi32(1));
}

INLINE __m256i magnitude_below(__m256i key, uint32_t floor)
{
    __m256i biased = _mm256_xor_si256(key, _mm256_set1_epi32(INT32_MIN));
    uint32_t limit = ((floor << 1) - 1) ^ UINT32_C(0x80000000);
    return _mm256_cmpgt_epi32(_mm256_set1_epi32((int)limit), biased);
}

INLINE int draw_native_finish(FloatControl *fp, const Draw *d, Bytes e, uint8_t *restrict out,
                              Row g0, Row g1, Row g2, Row t, Row scale,
                              Row m0, Row m1, Row m2, Row m3)
{
    const Row one = bits(0x3f800000);
    t = with_last(t, one);
    RowPair g01 = pair_rows(g0, g1), g2t = pair_rows(g2, t);
    RowPair r01 = _mm256_mul_ps(g01, pair_rows(SPLAT(scale, 0), SPLAT(scale, 1)));
    RowPair r2t = pair_rows(_mm_mul_ps(g2, SPLAT(scale, 2)), t);
    RowPair m00 = pair_rows(m0, m0), m11 = pair_rows(m1, m1), m22 = pair_rows(m2, m2);
    if (fp->mode == FP_NATIVE_FZ) {
        /* Zero maps above the finite magnitudes. Nonzero operands at
           least 2^-40 are on the 2^-63 grid, so all matrix products and
           accumulations are on the 2^-126 grid after any rounding. */
        __m256i m_min = _mm256_min_epu32(nonzero_magnitude(pair_rows(m0, m1)),
                                         nonzero_magnitude(m22));
        __m256i r_min = _mm256_min_epu32(nonzero_magnitude(r01), nonzero_magnitude(r2t));
        __m256i minimum = _mm256_min_epu32(m_min, r_min);
        fp->boundary = _mm256_or_si256(fp->boundary, magnitude_below(minimum, 0x2b800000));
    }
    RowPair e01 = _mm256_mul_ps(m00, PAIR_SPLAT(r01, 0));
    RowPair e23 = _mm256_mul_ps(m00, PAIR_SPLAT(r2t, 0));
    e01 = _mm256_fmadd_ps(m11, PAIR_SPLAT(r01, 1), e01);
    e23 = _mm256_fmadd_ps(m11, PAIR_SPLAT(r2t, 1), e23);
    e01 = _mm256_fmadd_ps(m22, PAIR_SPLAT(r01, 2), e01);
    e23 = _mm256_fmadd_ps(m22, PAIR_SPLAT(r2t, 2), e23);
    Row e3 = with_last(_mm_add_ps(m3, _mm256_extractf128_ps(e23, 1)), one);
    e23 = _mm256_insertf128_ps(e23, e3, 1);

    /* G0 and U0 can differ only for NaNs, which go to the Arm path.
       CMPPS also consumes every computed row to detect subnormal outputs. */
    RowPair bad = _mm256_or_ps(_mm256_cmp_ps(e01, e23, _CMP_UNORD_Q),
                              _mm256_cmp_ps(r01, r2t, _CMP_UNORD_Q));
    bad = _mm256_or_ps(bad, _mm256_cmp_ps(g01, g2t, _CMP_UNORD_Q));
    if (fp->mode == FP_NATIVE_FZ)
        bad = _mm256_or_ps(bad, _mm256_castsi256_ps(fp->boundary));
    /* Keep the arithmetic and output comparisons before the MXCSR read.
       The host flag only selects the exact path, which decides any decline. */
    __asm__ __volatile__("" : : "x"(bad) : "memory");
    if (!_mm256_testz_ps(bad, bad))
        return 0;
    unsigned csr = _mm_getcsr();
    if (fp->mode == FP_NATIVE_FZ && (csr & _MM_EXCEPT_DENORM))
        return 0;
    if (csr != fp->original_csr)
        _mm_setcsr(fp->original_csr);

    put_pair(out + 0x00, e01);
    put_pair(out + 0x20, e23);
    put_pair(out + 0xc0, r01);
    put_pair(out + 0xe0, r2t);
    put_pair(out + 0x100, g01);
    put_pair(out + 0x120, g2t);
    write_raw_draw(d, e, out, scale, m0, m1, m2, m3);
    return 1;
}
#endif

INLINE int draw_rows(const Draw *d, Bytes e, uint8_t *restrict out, int mode, int fz,
                     unsigned csr)
{
    FloatControl state = {.mode = mode, .fz = fz};
#ifdef PEMIT_NATIVE
    state.original_csr = csr;
#else
    (void)csr;
#endif
    FloatControl *fp = &state;
    const Row zero = _mm_setzero_ps(), one = bits(0x3f800000);
    const Row sign = bits(0x80000000);
    Row deg = FMA(fp, load_three(d->angle_base), load_three(e + 0x548),
                  load_three(d->angle_rate));
    /* For RAD, the only relevant product binade uses mantissa products
       in units of 2^-173. The products at consecutive degree mantissas
       0xe52ee0 and 0xe52ee1 straddle the entire forbidden interval. */
    _Static_assert(UINT64_C(0xe52ee0) * 0x8efa35 < (UINT64_C(1) << 47) - (UINT64_C(1) << 23) &&
                   UINT64_C(0xe52ee1) * 0x8efa35 >= (UINT64_C(1) << 47), "RAD boundary");
    Row x = MUL_NO_BOUNDARY(fp, deg, bits(0x3c8efa35));
    Row t = FMA(fp, load_three(d->offset_base), load_three(e + 0x568),
                load_three(d->offset_rate));
    Row n = ROUND(fp, MUL(fp, x, bits(0x3e22f983)));
    /* A binary32 sum or difference lies on the 2^-149 grid. So does this
       reduction: n is integral and TAU is a multiple of 2^-21. The open
       space between the largest subnormal and the smallest normal contains
       the required decline interval and no points on that grid. */
    Row y = REDUCE(fp, x, bits(0xc0c90fdb), n);
    Row high = GT(fp, y, bits(0x3fc90fdb));
    Row y1 = select_row(high, SUB(fp, bits(0x40490fdb), y), y);
    Row low = GT(fp, bits(0xbfc90fdb), y1);
    Row y2 = select_row(low, SUB(fp, bits(0xc0490fdb), y1), y1);
    /* The square at 2^-63 is exactly normal. Its predecessor's square
       is 2^-126 * (1 - 2^-24)^2, below the forbidden interval. */
    Row z = MUL_NO_BOUNDARY(fp, y2, y2);
    Row sn, cs;
#ifdef PEMIT_NATIVE
    if (mode != FP_ARM) {
        RowPair polynomials = polynomial_pair(fp, d, z);
        sn = MUL(fp, y2, _mm256_castps256_ps128(polynomials));
        cs = _mm256_extractf128_ps(polynomials, 1);
    } else
#endif
    {
        sn = MUL(fp, y2, polynomial(fp, d->sine, z));
        cs = polynomial(fp, d->cosine, z);
    }
    cs = _mm_xor_ps(cs, _mm_and_ps(_mm_or_ps(high, low), sign));

    Row cos2_sin2 = _mm_unpackhi_ps(cs, sn);
    Row sin2_cos2 = _mm_unpackhi_ps(sn, cs);
    Row sin1_zero = _mm_unpacklo_ps(SPLAT(sn, 1), zero);
    Row cos1_zero = _mm_unpacklo_ps(SPLAT(cs, 1), zero);
    Row p = load_pair(d->p), q = load_pair(d->q);
    Row scale = load_three(d->scale);
    Row c = load_row(d->c), d_row = load_row(d->d);
#ifdef PEMIT_NATIVE
    if (mode == FP_NATIVE_FZ) {
        /* With nonzero factors at least 2^-25, the two-factor terms
           have magnitude at least 2^-50. The final three-factor terms
           and their sum are on the 2^-121 grid. A nonzero scale of at
           least 2^-5 makes the smallest nonzero product normal. */
        __m256i constants = _mm256_min_epu32(nonzero_magnitude(pair_rows(p, q)),
                                            nonzero_magnitude(pair_rows(c, d_row)));
        __m256i minimum = _mm256_min_epu32(constants, nonzero_magnitude(pair_rows(sn, cs)));
        __m256i small = magnitude_below(minimum, 0x33000000);
        __m256i small_scale = magnitude_below(nonzero_magnitude(pair_rows(scale, scale)), 0x3d000000);
        fp->boundary = _mm256_or_si256(fp->boundary, _mm256_or_si256(small, small_scale));
    }
#endif
    Row g0 = MUL_NO_BOUNDARY(fp, _mm_movelh_ps(cos2_sin2, sin1_zero),
                            _mm_movelh_ps(SPLAT(cs, 1), p));
    Row u0 = g0;
    if (mode == FP_ARM)
        u0 = MUL(fp, _mm_movelh_ps(SPLAT(cs, 1), sin1_zero),
                 _mm_movelh_ps(cos2_sin2, p));
    Row k = MUL_NO_BOUNDARY(fp, _mm_movelh_ps(SPLAT(sn, 1), cos1_zero),
                           _mm_movelh_ps(cos2_sin2, q));
    Row j = _mm_movelh_ps(sin2_cos2, zero);
    Row sin0 = SPLAT(sn, 0), cos0 = SPLAT(cs, 0);
    Row g1, g2;
#ifdef PEMIT_NATIVE
    if (mode == FP_NATIVE_FZ) {
        RowPair left = _mm256_mul_ps(pair_rows(k, k), pair_rows(sin0, cos0));
        RowPair right = _mm256_mul_ps(pair_rows(j, j), pair_rows(cos0, sin0));
        right = _mm256_mul_ps(right, pair_rows(c, d_row));
        RowPair g12 = _mm256_add_ps(left, right);
        g1 = _mm256_castps256_ps128(g12);
        g2 = _mm256_extractf128_ps(g12, 1);
    } else
#endif
    {
        g1 = ADD(fp, MUL(fp, k, sin0), MUL(fp, MUL(fp, j, cos0), c));
        g2 = ADD(fp, MUL(fp, k, cos0), MUL(fp, MUL(fp, j, sin0), d_row));
    }

    Row m0 = load_row(d->matrix), m1 = load_row(d->matrix + 16);
    Row m2 = load_row(d->matrix + 32), m3 = load_row(d->matrix + 48);
#ifdef PEMIT_NATIVE
    if (mode != FP_ARM)
        return draw_native_finish(fp, d, e, out, g0, g1, g2, t, scale, m0, m1, m2, m3);
#endif
    Row r0 = MUL(fp, g0, SPLAT(scale, 0));
    Row r1 = MUL(fp, g1, SPLAT(scale, 1));
    Row r2 = MUL(fp, g2, SPLAT(scale, 2));
    Row e0 = through_matrix(fp, m0, m1, m2, r0);
    Row e1 = through_matrix(fp, m0, m1, m2, r1);
    Row e2 = through_matrix(fp, m0, m1, m2, r2);
    Row e3 = with_last(ADD(fp, m3, through_matrix(fp, m0, m1, m2, t)), one);
    t = with_last(t, one);

    if (fz && rounded_up_from_tiny)
        return 0;

    put_row(out + 0x00, e0);
    put_row(out + 0x10, e1);
    put_row(out + 0x20, e2);
    put_row(out + 0x30, e3);
    put_row(out + 0xc0, r0);
    put_row(out + 0xd0, r1);
    put_row(out + 0xe0, r2);
    put_row(out + 0xf0, t);
    put_row(out + 0x100, u0);
    put_row(out + 0x110, g1);
    put_row(out + 0x120, g2);
    put_row(out + 0x130, t);
    write_raw_draw(d, e, out, scale, m0, m1, m2, m3);
    return 1;
}

#ifdef PEMIT_NATIVE
static __attribute__((noinline, cold)) int draw_arm(const Draw *d, Bytes e,
                                                    uint8_t *restrict out, int fz)
#else
static __attribute__((noinline)) int draw_arm(const Draw *d, Bytes e,
                                              uint8_t *restrict out, int fz)
#endif
{
    rounded_up_from_tiny = 0;
    return draw_rows(d, e, out, FP_ARM, fz, 0);
}

#ifdef PEMIT_NATIVE
INLINE int draw_native(const Draw *d, Bytes e, uint8_t *restrict out, unsigned control)
{
    if (control >> 31)
        return draw_rows(d, e, out, FP_NATIVE_FZ, 1, control & INT32_MAX);
    return draw_rows(d, e, out, FP_NATIVE, 0, control);
}
#endif

INLINE int build_draw(const Draw *d, Bytes e, uint8_t *restrict out, int fz)
{
    unsigned csr = _mm_getcsr();
#ifdef PEMIT_NATIVE
    if (fz && (csr & _MM_EXCEPT_DENORM))
        _mm_setcsr(csr & ~_MM_EXCEPT_DENORM);
    /* MXCSR occupies the low 16 bits. Carry FZ in the same argument. */
    if (draw_native(d, e, out, csr | ((unsigned)fz << 31)))
        return 1;
    _mm_setcsr(csr);
#endif
    int exact = draw_arm(d, e, out, fz);
    _mm_setcsr(csr);
    return exact;
}

static __attribute__((noinline, hot)) int render_draw(Memory *m, Bytes e, uint8_t *out,
                                                        Bytes system_color)
{
    Draw draw;
    if (!read_draw(m, e, &draw, system_color))
        return 0;
    if (!build_draw(&draw, e, out, m->call->fz)) {
        m->error = PEMIT_VALUE;
        return 0;
    }
    return 1;
}

int vfx_pemit(const PemitCall *call, PemitOut *o, int *why)
{
    Memory m;
    m.call = call;
    m.range = call->range;
    m.store = call->store;
    m.frame = call->frame;
    m.count = 0;
    m.first = UINT64_MAX;
    m.last = 0;
    m.wraps = 0;
    m.marks_written = 0;
    m.marks_at = 0;
    m.read_gap = (Span){0, 0};
    Bytes e = read_guest(&m, call->emitter, 0x574);
    if (!e)
        goto decline;

    const uint64_t slot = (uint64_t)(int64_t)call->slot;
    PemitCopy copy1 = {0}, copy2 = {0}, copy3 = {0};
    uint64_t published = 0, block = 0;
    int32_t marks[6];
    int has_marks = signed32(e + 0x20) == 1 && e[0x288] == 1;
    int has_block = e[0x4f0] == 1;
    uint64_t mark_at = call->system + 0x568;
    Bytes system_color = NULL;

    if (e[0x1b8] == 1) {
        published = word64(e + 0x108);
        if (published)
            add_write(&m, published, 4);
        uint32_t first = word32(e + 0x140), end = word32(e + 0x144);
        if (end > first) {
            copy1 = (PemitCopy){
                word64(e + 0x1d8) + word64(e + 0x1c0) * slot + first,
                word64(e + 0x128) + first, end - first
            };
            add_write(&m, copy1.to, copy1.n);
        }
    }
    if (has_marks) {
        Bytes count = has_block ? m.range(mark_at, 0xea0 + 16 - 0x568) : NULL;
        if (count) {
            system_color = count + (0xea0 - 0x568);
        } else {
            count = m.range(mark_at, 4);
            if (!count) {
                m.error = PEMIT_RANGE;
                goto decline;
            }
        }
        if (meets_frame(&m, mark_at, 4)) {
            m.error = PEMIT_ALIAS;
            goto decline;
        }
        int32_t n = signed32(count);
        if (n > 3 || slot > 2) {
            m.error = meets_write(&m, mark_at, 4) ? PEMIT_ALIAS : PEMIT_SLOT;
            goto decline;
        }

        int32_t lo = signed32(e + 0x218), hi = signed32(e + 0x21c);
#ifdef __SSE4_1__
        const __m128i indices = _mm_set_epi32(3, 2, 1, 0);
        __m128i mask = _mm_cmpgt_epi32(_mm_set1_epi32(n), indices);
        __m128i low = _mm_loadu_si128((const __m128i *)(e + 0x110));
        __m128i high = _mm_loadu_si128((const __m128i *)(e + 0x11c));
        low = _mm_blendv_epi8(low, _mm_min_epi32(low, _mm_set1_epi32(lo)), mask);
        high = _mm_blendv_epi8(high, _mm_max_epi32(high, _mm_set1_epi32(hi)), mask);
        memcpy(marks, &low, 12);
        memcpy(marks + 3, &high, 12);
#else
        memcpy(marks, e + 0x110, sizeof(marks));
        for (int32_t i = 0; i < n; ++i) {
            if (lo < marks[i])
                marks[i] = lo;
            if (hi > marks[i + 3])
                marks[i + 3] = hi;
        }
#endif

        uint64_t to = word64(e + 0x2a8) + word64(e + 0x290) * slot;
        uint64_t from = word64(e + 0x1f8);
        if (signed32(e + 0x220) <= 1) {
            copy2 = (PemitCopy){to, from, word64(e + 0x200)};
        } else if (marks[slot + 3] >= marks[slot]) {
            uint64_t size = word64(e + 0x208);
            uint64_t off = size * (uint64_t)(int64_t)marks[slot];
            uint32_t count32 = (uint32_t)marks[slot + 3] - (uint32_t)marks[slot] + 1;
            copy2 = (PemitCopy){to + off, from + off, size * count32};
        }
        marks[slot] = INT32_MAX;
        marks[slot + 3] = -1;
        m.marks_at = call->emitter + 0x110;
        if (!m.store(m.marks_at, sizeof(marks))) {
            m.error = PEMIT_STORE;
            goto decline;
        }
        add_write(&m, copy2.to, copy2.n);
    }
    if (e[0x2e0] == 1 && signed32(e + 0xd0) > 0) {
        copy3 = (PemitCopy){
            word64(e + 0x300) + word64(e + 0x2e8) * slot,
            word64(e + 0x2c8), 16 * (uint64_t)word32(e + 0xd0)
        };
        add_write(&m, copy3.to, copy3.n);
    }
    if (has_block) {
        block = word64(e + 0x508) + word64(e + 0x520) * slot;
        add_write(&m, block, PEMIT_BLOCK_SIZE);
    }
    if (!validate_stores(&m))
        goto decline;

    if (write_aliases(&m) || meets_write(&m, call->emitter, 0x574) ||
        (has_marks && (meets_write(&m, mark_at, 4) ||
                       overlap(mark_at, 4, m.marks_at, sizeof(marks))))) {
        m.error = PEMIT_ALIAS;
        goto decline;
    }
    /* The marks may update their entries in the emitter record. Check
       their write against the independent source and draw input spans. */
    m.marks_written = has_marks;
    find_read_gap(&m);
    if (!check_copy_sources(&m, copy1, copy2, copy3))
        goto decline;
    if (has_block) {
        if (!render_draw(&m, e, o->block, system_color))
            goto decline;
        o->block_at = block;
    }
    o->block_written = has_block;
    o->word_written = published != 0;
    if (published) {
        o->word_at = published;
        o->word = word32(e + 0xe8);
    }
    o->marks_written = has_marks;
    if (has_marks)
        memcpy(o->marks, marks, sizeof(marks));
    o->copy[0] = copy1;
    o->copy[1] = copy2;
    o->copy[2] = copy3;
    *why = PEMIT_DONE;
    return 1;

decline:
    *why = m.error;
    return 0;
}
