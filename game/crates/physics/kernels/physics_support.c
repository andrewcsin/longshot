#include "physics_support.h"
#include <immintrin.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#define WINDOW (UINT64_C(1) << 39)
#define INLINE static inline __attribute__((always_inline))

typedef struct {
    const PhysicsSupportCall *call;
    const unsigned char *vertices, *round;
    uint32_t count, padding;
    __m128 direction;
} Shape;

INLINE void *span(const PhysicsSupportCall *c, uint64_t addr, uint64_t size)
{
    return addr <= WINDOW - size ? c->range(addr, size) : NULL;
}

INLINE void *table_span(const PhysicsSupportCall *c, uint64_t addr,
                        unsigned offset, unsigned size)
{
    return addr <= WINDOW - offset - size ? c->range(addr + offset, size) : NULL;
}

INLINE uint32_t word(const void *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

INLINE float as_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

INLINE uint32_t as_bits(float value)
{
    return word(&value);
}

INLINE float flush(float value)
{
    uint32_t bits = as_bits(value);
    if ((bits & 0x7fffffffU) < 0x00800000U)
        return as_float(bits & 0x80000000U);
    return value;
}

/* The host arithmetic is gradual. Resolve Arm NaN priority explicitly on
   this path, including the default NaN from operations on infinities. */
static float nan_result(float a, float b)
{
    uint32_t x = as_bits(a), y = as_bits(b);
    unsigned nx = (x & 0x7fffffffU) > 0x7f800000U;
    unsigned ny = (y & 0x7fffffffU) > 0x7f800000U;
    if (nx && !(x & 0x00400000U)) return as_float(x | 0x00400000U);
    if (ny && !(y & 0x00400000U)) return as_float(y | 0x00400000U);
    if (nx) return a;
    if (ny) return b;
    return as_float(0x7fc00000U);
}

static float product(float a, float b, int fz, int *border)
{
    float r = a * b;
    if (r != r)
        return nan_result(a, b);
    if (!fz)
        return r;
    if ((as_bits(r) & 0x7fffffffU) == 0x00800000U) {
        /* At this rounded magnitude the exact product only needs an upper
           bound test. Its two 24-bit significands fit exactly in binary64. */
        double exact = (double)a * (double)b;
        if (exact > -0x1p-126 && exact < 0x1p-126) {
            *border = 1;
            return as_float(as_bits(r) & 0x80000000U);
        }
    }
    return flush(r);
}

static float sum(float a, float b, int fz)
{
    float r = a + b;
    if (r != r)
        return nan_result(a, b);
    return fz ? flush(r) : r;
}

static float larger(float a, float b)
{
    if (a != a || b != b)
        return nan_result(a, b);
    if (a == b)
        return as_float(as_bits(a) & as_bits(b)); /* Prefer +0. */
    return a > b ? a : b;
}

enum ProductOrder { COORD_FIRST, DIR_FIRST, DIR_FIRST_Z_PLUS_XY };

static float scalar_score(const unsigned char *vertex, const float dir[3],
                          enum ProductOrder order, int fz, int *border)
{
    float p[3];
    for (unsigned k = 0; k < 3; ++k) {
        float x = as_float(word(vertex + 4 * k));
        if (fz)
            x = flush(x);
        p[k] = order == COORD_FIRST ? product(x, dir[k], fz, border)
                                    : product(dir[k], x, fz, border);
    }
    float xy = sum(p[0], p[1], fz);
    return order == DIR_FIRST_Z_PLUS_XY ? sum(p[2], xy, fz) : sum(xy, p[2], fz);
}

static __attribute__((cold, noinline)) uint32_t scalar_select(const Shape *s, int *border)
{
    const unsigned n = s->count, start = ((n - 1) & 3) + 1;
    const int fz = s->call->flush_to_zero != 0;
    const unsigned char *v = s->vertices;
    float dir[4], score[4];
    uint32_t label[4];
    _mm_storeu_ps(dir, s->direction);
    if (fz)
        for (unsigned k = 0; k < 3; ++k)
            dir[k] = flush(dir[k]);

    if (n == 3) {
        for (unsigned k = 0; k < 3; ++k)
            score[k] = scalar_score(v + 12 * k, dir, DIR_FIRST_Z_PLUS_XY, fz, border);
        float max = larger(score[2], larger(score[0], score[1]));
        unsigned mask = (score[0] >= max) | ((score[1] >= max) << 1) | ((score[2] >= max) << 2);
        return (uint32_t)(int32_t)s->call->tables.three_way[mask];
    }

    memcpy(label, s->call->tables.first_label, sizeof label);
    if (start == 1) {
        score[0] = scalar_score(v, dir, DIR_FIRST, fz, border);
        score[1] = score[2] = score[3] = score[0];
        memset(label, 0, sizeof label);
    } else if (start == 2) {
        score[0] = scalar_score(v, dir, DIR_FIRST_Z_PLUS_XY, fz, border);
        score[1] = scalar_score(v + 12, dir, DIR_FIRST, fz, border);
        float padding = as_float(s->padding);
        score[2] = score[3] = fz ? flush(padding) : padding;
    } else {
        for (unsigned k = 0; k < 4; ++k)
            score[k] = scalar_score(v + 12 * k, dir, COORD_FIRST, fz, border);
    }

    for (unsigned i = start; i < n; i += 4) {
        for (unsigned k = 0; k < 4; ++k) {
            float next = scalar_score(v + (size_t)(i + k) * 12, dir, COORD_FIRST, fz, border);
            if (next > score[k])
                label[k] = start + word(s->round + 16 + 4 * k)
                                 + ((i - start) / 4) * word(s->round + 4 * k);
            score[k] = larger(next, score[k]);
        }
    }
    unsigned left = score[0] >= score[1] ? 0 : 1;
    unsigned right = score[2] >= score[3] ? 2 : 3;
    return larger(score[0], score[1]) >= larger(score[2], score[3]) ? label[left] : label[right];
}

/* Four xyz records fill three consecutive vector loads. */
typedef struct { __m128 a, b, c; } Triples;

INLINE Triples four(const unsigned char *v)
{
    return (Triples){_mm_loadu_ps((const float *)v),
                     _mm_loadu_ps((const float *)(v + 16)),
                     _mm_loadu_ps((const float *)(v + 32))};
}

INLINE Triples head(const Shape *s)
{
    const unsigned char *v = s->vertices;
    if (s->count >= 4)
        return four(v);
    /* Fill unused lanes from mapped coordinates, including for an exact-end span. */
    Triples t = {_mm_loadu_ps((const float *)v), _mm_setzero_ps(), _mm_setzero_ps()};
    if (s->count == 3) {
        t.b = _mm_loadu_ps((const float *)(v + 16));
        t.c = _mm_set1_ps(as_float(word(v + 32)));
    } else {
        t.b = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(v + 16)));
        t.b = _mm_movelh_ps(t.b, t.b);
        t.c = t.a;
    }
    return t;
}

#define SHUFFLE(a, b, i, j, k, l) _mm_shuffle_ps((a), (b), _MM_SHUFFLE(l, k, j, i))

/* Adding 0x20000000 sets bit 30 for biased exponents 64 through 191,
   independently of sign. The direction guard accepts exponents 96 through
   158 and signed zeros. Nonzero product magnitudes lie in [2^-94, 2^97) and
   are multiples of 2^-117. Neither addition can flush or overflow. */
INLINE __m128 exponent_flag(__m128 x, int allow_zero)
{
    __m128 biased = _mm_castsi128_ps(_mm_add_epi32(_mm_castps_si128(x), _mm_set1_epi32(0x20000000)));
    return allow_zero ? _mm_or_ps(biased, _mm_cmpeq_ps(x, _mm_setzero_ps())) : biased;
}

INLINE int all_regular(__m128 flags)
{
    __m128 sign = _mm_castsi128_ps(_mm_slli_epi32(_mm_castps_si128(flags), 1));
    return _mm_movemask_ps(sign) == 15;
}

typedef struct { __m128 xy, z; } Terms;

INLINE Terms products4(Triples t, __m128 xyzx, __m128 yzxy, __m128 zxyz,
                      __m128 *ok, int allow_zero, int direction_first)
{
    __m128 a = exponent_flag(t.a, allow_zero);
    __m128 b = exponent_flag(t.b, allow_zero);
    __m128 c = exponent_flag(t.c, allow_zero);
    *ok = _mm_and_ps(*ok, _mm_and_ps(a, _mm_and_ps(b, c)));

    t.a = direction_first ? _mm_mul_ps(xyzx, t.a) : _mm_mul_ps(t.a, xyzx);
    t.b = direction_first ? _mm_mul_ps(yzxy, t.b) : _mm_mul_ps(t.b, yzxy);
    t.c = direction_first ? _mm_mul_ps(zxyz, t.c) : _mm_mul_ps(t.c, zxyz);
    /* Crossing the two load boundaries uses five shuffles for all four dots. */
    __m128 ab = SHUFFLE(t.a, t.b, 1, 2, 0, 1);
    __m128 bc = SHUFFLE(t.b, t.c, 2, 3, 1, 2);
    __m128 x = SHUFFLE(t.a, bc, 0, 3, 0, 2);
    __m128 y = SHUFFLE(ab, bc, 0, 2, 1, 3);
    __m128 z = SHUFFLE(ab, t.c, 1, 3, 0, 3);
    return (Terms){_mm_add_ps(x, y), z};
}

INLINE __m128 choose(__m128 test, __m128 yes, __m128 no)
{
#ifdef __SSE4_1__
    return _mm_blendv_ps(no, yes, test);
#else
    return _mm_or_ps(_mm_and_ps(test, yes), _mm_andnot_ps(test, no));
#endif
}

/* UINT64_MAX requests another numerical path. Every 32-bit label fits. */
INLINE uint64_t select_label(const Shape *s, int allow_zero)
{
    __m128 d = s->direction;
    __m128i shifted = _mm_sub_epi32(_mm_castps_si128(d), _mm_set1_epi32(96 << 23));
    __m128i dist = _mm_and_si128(shifted, _mm_set1_epi32(0x7fffffff));
    __m128i outside = _mm_cmpgt_epi32(dist, _mm_set1_epi32((63 << 23) - 1));
    __m128 bad = _mm_andnot_ps(_mm_cmpeq_ps(d, _mm_setzero_ps()), _mm_castsi128_ps(outside));
    if (_mm_movemask_ps(bad) & 7)
        return UINT64_MAX;

    const unsigned n = s->count, rem = n & 3;
    __m128 xyzx = SHUFFLE(d, d, 0, 1, 2, 0);
    __m128 yzxy = SHUFFLE(d, d, 1, 2, 0, 1);
    __m128 zxyz = SHUFFLE(d, d, 2, 0, 1, 2);
    __m128 ok = _mm_castsi128_ps(_mm_set1_epi32(-1));
    Terms head_terms = products4(head(s), xyzx, yzxy, zxyz, &ok, allow_zero,
                                n == 3 || rem == 1 || rem == 2);
    __m128 labels = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)s->call->tables.first_label));
    if (n == 3) {
        if (!all_regular(ok))
            return UINT64_MAX;
        __m128 best = _mm_add_ps(head_terms.z, head_terms.xy);
        __m128 first = SHUFFLE(best, best, 0, 0, 0, 0);
        __m128 second = SHUFFLE(best, best, 1, 1, 1, 1);
        __m128 third = SHUFFLE(best, best, 2, 2, 2, 2);
        __m128 max = _mm_max_ps(third, _mm_max_ps(first, second));
        int mask = _mm_movemask_ps(_mm_cmpge_ps(best, max)) & 7;
        return (uint32_t)(int32_t)s->call->tables.three_way[mask];
    }
    __m128 best = _mm_add_ps(head_terms.xy, head_terms.z);
    unsigned start = ((n - 1) & 3) + 1;
    if (rem == 1) {
        best = SHUFFLE(best, best, 0, 0, 0, 0);
        labels = _mm_setzero_ps();
    } else if (rem == 2) {
        if ((s->padding & 0x7fffffffU) > 0x7f800000U)
            return UINT64_MAX;
        best = _mm_move_ss(best, _mm_add_ss(head_terms.z, head_terms.xy));
        float pad = as_float(s->padding);
        best = _mm_movelh_ps(best, _mm_set1_ps(s->call->flush_to_zero ? flush(pad) : pad));
    }
    if (n > 4) {
        __m128i step = _mm_loadu_si128((const __m128i *)s->round);
        __m128i next = _mm_add_epi32(_mm_set1_epi32(start),
                             _mm_loadu_si128((const __m128i *)(s->round + 16)));
        unsigned groups = (n - 1) >> 2;
        const unsigned char *p = s->vertices + 12 * start;
        do {
            Terms terms = products4(four(p), xyzx, yzxy, zxyz, &ok, allow_zero, 0);
            __m128 scores = _mm_add_ps(terms.xy, terms.z);
            labels = choose(_mm_cmpgt_ps(scores, best), _mm_castsi128_ps(next), labels);
            best = _mm_max_ps(scores, best);
            next = _mm_add_epi32(next, step);
            p += 48;
        } while (--groups);
    }
    if (!all_regular(ok))
        return UINT64_MAX;
    /* Lanes 0 and 2 hold the two pair winners after the inclusive comparison. */
    __m128 swapped = SHUFFLE(best, best, 1, 0, 3, 2);
    __m128 top = _mm_max_ps(best, swapped);
    __m128 pair_labels = choose(_mm_cmpge_ps(best, swapped), labels, SHUFFLE(labels, labels, 1, 0, 3, 2));
    uint32_t left = _mm_cvtsi128_si32(_mm_castps_si128(pair_labels));
    uint32_t right = _mm_cvtsi128_si32(_mm_castps_si128(_mm_movehl_ps(pair_labels, pair_labels)));
    return _mm_comige_ss(top, _mm_movehl_ps(top, top)) ? left : right;
}

INLINE int copy_point(const unsigned char *src, uint32_t label, void *out)
{
    uint32_t tag = label | 0x3f000000U;
    uint64_t xy;
    memcpy(&xy, src, 8);
    uint32_t z = word(src + 8);
    memcpy(out, &xy, 8);
    memcpy((unsigned char *)out + 8, &z, 4);
    memcpy((unsigned char *)out + 12, &tag, 4);
    return PHYSICS_SUPPORT_DONE;
}

static __attribute__((noinline, cold)) int external_point(const PhysicsSupportCall *c,
                                                          uint32_t label, void *out, int hit)
{
    /* Only modified labels need the guest base again. All inputs are still intact. */
    const unsigned char *desc = span(c, c->descriptor, 8);
    if (!desc)
        return PHYSICS_SUPPORT_RANGE;
    uint64_t base = c->descriptor + (int64_t)(int32_t)word(desc);
    const void *src = span(c, base + (int64_t)(int32_t)label * 12, 12);
    if (!src)
        return PHYSICS_SUPPORT_RANGE;
    return hit ? PHYSICS_SUPPORT_FLOAT : copy_point(src, label, out);
}

INLINE int emit(const PhysicsSupportCall *c, const unsigned char *v, unsigned count,
                void *out, uint32_t label, int hit)
{
    if (label >= count)
        return external_point(c, label, out, hit);
    return hit ? PHYSICS_SUPPORT_FLOAT : copy_point(v + (size_t)label * 12, label, out);
}

static __attribute__((noinline)) int slow_answer(const PhysicsSupportCall *c, unsigned n,
    const unsigned char *v, const unsigned char *round, uint32_t padding, __m128 d, void *out)
{
    Shape s = {c, v, round, n, padding, d};
    int hit = 0;
    /* Retry the vector scan with signed zeros admitted by its exponent test. */
    uint64_t choice = select_label(&s, 1);
    if (choice != UINT64_MAX)
        return emit(c, v, n, out, (uint32_t)choice, 0);
    uint32_t label = scalar_select(&s, &hit);
    return emit(c, v, n, out, label, hit);
}

INLINE int answer(const PhysicsSupportCall *c, int32_t count,
                  const unsigned char *v, const void *dir, void *out)
{
    uint32_t label = 0;
    if (count > 1) {
        Shape s = {c, v, NULL, (uint32_t)count, 0, _mm_loadu_ps((const float *)dir)};
        if ((count & 3) == 2) {
            const void *p = table_span(c, c->tables.padding_block, 48, 8);
            if (__builtin_expect(!p, 0))
                return PHYSICS_SUPPORT_RANGE;
            s.padding = word(p);
        }
        if (count > 4) {
            s.round = table_span(c, c->tables.round_block, 64, 32);
            if (__builtin_expect(!s.round, 0))
                return PHYSICS_SUPPORT_RANGE;
        }
        uint64_t choice = select_label(&s, 0);
        if (choice == UINT64_MAX)
            return slow_answer(c, count, v, s.round, s.padding, s.direction, out);
        label = (uint32_t)choice;
    }
    return emit(c, v, count, out, label, 0);
}

INLINE int read_header(const PhysicsSupportCall *c, const unsigned char *desc, int32_t *disp)
{
    int32_t count = (int32_t)word(desc + 4);
    if (count <= 0)
        return PHYSICS_SUPPORT_COUNT;
    if (!c->tables.grouping_verified)
        return PHYSICS_SUPPORT_GROUPING;
    *disp = (int32_t)word(desc);
    return *disp ? count : PHYSICS_SUPPORT_RANGE;
}

static __attribute__((noinline, cold)) int map_individually(const PhysicsSupportCall *c)
{
    const unsigned char *desc = span(c, c->descriptor, 8);
    if (!desc)
        return PHYSICS_SUPPORT_RANGE;
    int32_t disp;
    int count = read_header(c, desc, &disp);
    if (count < 0)
        return count;
    uint64_t base = c->descriptor + (int64_t)disp;
    uint64_t bytes = (uint64_t)count * 12;
    const unsigned char *v = span(c, base, bytes);
    const void *dir = span(c, c->direction, 16);
    void *out = span(c, c->result, 16);
    if (!v || !dir || !out)
        return PHYSICS_SUPPORT_RANGE;
    return answer(c, count, v, dir, out);
}

int physics_support(const PhysicsSupportCall *c, uint32_t *raised)
{
    *raised = 0;
    /* One validated page can cover the descriptor, vertices, direction and output.
       A rejected page lookup or a crossing span takes the individual mapping path. */
    const uint64_t addr = c->descriptor, page_addr = addr & ~UINT64_C(4095);
    const unsigned in_page = addr & 4095;
    if (addr >= WINDOW || in_page > 4088)
        return map_individually(c);
    unsigned char *page = c->range(page_addr, 4096);
    if (!page)
        return map_individually(c);
    const unsigned char *desc = page + in_page;
    int32_t disp;
    int count = read_header(c, desc, &disp);
    if (count < 0)
        return count;
    uint64_t vo = (int64_t)in_page + disp;
    uint64_t di = c->direction ^ page_addr, ro = c->result ^ page_addr;
    if ((vo | (vo + (uint64_t)count * 12 - 1) | di | ro) > 4080)
        return map_individually(c);
    return answer(c, count, page + vo, page + di, page + ro);
}
