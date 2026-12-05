/* Model box host kernel. Guest access and arithmetic follow SPEC.md. */
#pragma STDC FP_CONTRACT OFF
#ifdef __clang__
#pragma clang fp contract(off)
#endif

#include "bounds_kernels.h"

#include <stdint.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define BOX_X86 1
#else
#define BOX_X86 0
#endif

#define INLINE static inline __attribute__((always_inline))
#define NOINLINE __attribute__((noinline))

#define BOX_FLT_MAX 0x7f7fffffu
#define BOX_NEG_FLT_MAX 0xff7fffffu
#define BOX_DEF_NAN 0x7fc00000u
#define BOX_IDC 0x80u
#define BOX_UFC 0x8u
#define BOX_OFC 0x4u
#define BOX_IOC 0x1u

typedef struct GuestReads {
    const uint8_t *mem;
    uint64_t end, out, work;
    uint64_t first, size;
} GuestReads;

typedef struct ModelData {
    uint64_t indices, entries, shapes, palette;
    const uint8_t *offset;
    unsigned count;
    int per_vertex;
} ModelData;

typedef struct MeshData {
    const uint8_t *local;
    uint64_t bones;
    unsigned bone, count;
    int multi;
} MeshData;

static uint16_t read_u16(const uint8_t *p)
{
    uint16_t word;
    memcpy(&word, p, sizeof word);
    return word;
}

static uint32_t read_u32(const uint8_t *p)
{
    uint32_t word;
    memcpy(&word, p, sizeof word);
    return word;
}

static uint64_t read_u64(const uint8_t *p)
{
    uint64_t word;
    memcpy(&word, p, sizeof word);
    return word;
}

/* For a nonempty object, aliasing is exactly the interval of starting
   addresses from protected_start - (size - 1) through protected_end - 1.
   Unsigned subtraction also handles intervals clipped at guest address zero. */
INLINE int overlaps(uint64_t address, uint64_t size, uint64_t protected_start, uint64_t protected_size)
{
    return address - protected_start + size - 1 < protected_size + size - 1;
}

INLINE int check_read(const GuestReads *g, uint64_t address, uint64_t size)
{
    if (size > g->end || address > g->end - size)
        return BOUNDS_BOX_RANGE;
    if (size && (overlaps(address, size, g->out, 24) || overlaps(address, size, g->work, 0x300)))
        return BOUNDS_BOX_ALIAS;
    return BOUNDS_BOX_DONE;
}

static NOINLINE int check_unusual_read(const GuestReads *g, uint64_t address, uint64_t size)
{
    return check_read(g, address, size);
}

/* first..first+size is the unprotected interval containing the model.
   It can certify objects nearby in one test. Objects elsewhere get the full
   check. Only use this for fixed sizes up to the validated model size. */
INLINE int check_object(const GuestReads *g, uint64_t address, unsigned size)
{
    if (address - g->first <= g->size - size)
        return BOUNDS_BOX_DONE;
    return check_unusual_read(g, address, size);
}

static int read_model(const BoundsBoxCall *call, GuestReads *g, ModelData *m)
{
    uint64_t address = call->model;
    uint64_t end = call->end;
    g->mem = call->mem;
    g->end = end;
    g->out = call->out;
    if (call->stack < 0x300 || call->stack > end || end < 24 || g->out > end - 24)
        return BOUNDS_BOX_RANGE;
    g->work = call->stack - 0x300;
    if (overlaps(g->out, 24, g->work, 0x300))
        return BOUNDS_BOX_ALIAS;

    int why = check_read(g, address + 0x24, 2);
    if (why)
        return why;
    m->count = read_u16(g->mem + (address + 0x24));
    if (!m->count)
        return BOUNDS_BOX_DONE;
    why = check_read(g, address, 0x300);
    if (why)
        return why;

    uint64_t first = 0, limit = end;
    if (g->out < address)
        first = g->out + 24;
    else
        limit = g->out;
    if (g->work < address) {
        if (call->stack > first)
            first = call->stack;
    } else if (g->work < limit) {
        limit = g->work;
    }
    g->first = first;
    g->size = limit - first;

    const uint8_t *p = g->mem + address;
    uint64_t table = read_u64(p) + 0x1f8;
    why = check_object(g, table, 0x108);
    if (why)
        return why;
    if (read_u64(g->mem + table) != call->shape_fn || read_u64(g->mem + table + 0x100) != call->mesh_box_fn)
        return BOUNDS_BOX_CLASS_FN;

    m->indices = read_u64(p + 0x30);
    why = check_read(g, m->indices, 2u * m->count);
    if (why)
        return why;

    uint64_t holder = read_u64(p + 0xf8);
    why = check_object(g, holder, 0x28);
    if (why)
        return why;
    m->palette = read_u64(g->mem + holder + 0x20);
    m->entries = read_u64(p + 0x100);
    m->shapes = read_u64(p + 0x158);
    m->offset = (read_u16(p + 0x2fc) & 0x100) ? p + 0x2d0 : NULL;
    m->per_vertex = (call->flags & 1u) != 0;
    return BOUNDS_BOX_DONE;
}

INLINE int read_mesh(const GuestReads *g, const ModelData *m, unsigned idx, MeshData *mesh)
{
    const uint8_t *mem = g->mem;
    uint64_t a = m->shapes + 8u * idx;
    int why = check_object(g, a, 8);
    if (why)
        return why;
    a = read_u64(mem + a) + 0x18;
    why = check_object(g, a, 2);
    if (why)
        return why;
    a = m->entries + 0x70u * read_u16(mem + a);
    why = check_object(g, a, 8);
    if (why)
        return why;
    uint64_t record = read_u64(mem + a);
    why = check_object(g, record, 0x5c);
    if (why)
        return why;
    const uint8_t *r = mem + record;
    if (m->per_vertex && !(read_u32(r + 4) & 0x10u))
        return BOUNDS_BOX_PER_VERTEX;

    a = read_u64(r + 0x38);
    if (r[0x5b]) {
        uint64_t selector = read_u64(r + 0x18) + 0x34;
        why = check_object(g, selector, 2);
        if (why)
            return why;
        a += 24u * read_u16(mem + selector);
    }
    why = check_object(g, a, 24);
    if (why)
        return why;
    mesh->local = mem + a;
    mesh->multi = r[0x5a] != 0;
    if (mesh->multi) {
        mesh->bones = read_u64(r + 0x20);
        mesh->count = read_u16(r + 0x58);
        return check_read(g, mesh->bones, 2u * mesh->count);
    }
    mesh->bone = read_u16(r + 0x54);
    mesh->count = 1;
    return BOUNDS_BOX_DONE;
}

static int decline(BoundsBoxResult *res, int reason)
{
    res->why = reason;
    return 0;
}

static int finish(BoundsBoxResult *res, unsigned meshes, unsigned boxes, uint32_t fpsr)
{
    res->fpsr = fpsr;
    res->meshes = meshes;
    res->boxes = boxes;
    res->why = BOUNDS_BOX_DONE;
    return 1;
}

static void empty_box(uint32_t box[6])
{
    box[0] = box[1] = box[2] = BOX_FLT_MAX;
    box[3] = box[4] = box[5] = BOX_NEG_FLT_MAX;
}

/* ---------- bit patterns ---------- */

static float u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static uint32_t f2u(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static uint64_t d2b(double d)
{
    uint64_t b;
    memcpy(&b, &d, 8);
    return b;
}

static double b2d(uint64_t b)
{
    double d;
    memcpy(&d, &b, 8);
    return d;
}

static int is_snan(uint32_t u)
{
    return (u & 0x7fffffffu) > 0x7f800000u && (u & 0x00400000u) == 0;
}

static int is_nan(uint32_t u)
{
    return (u & 0x7fffffffu) > 0x7f800000u;
}

static int is_inf(uint32_t u)
{
    return (u & 0x7fffffffu) == 0x7f800000u;
}

static int is_zero(uint32_t u)
{
    return (u & 0x7fffffffu) == 0;
}

static uint32_t flush_in(uint32_t u, int fz, uint32_t *fpsr)
{
    uint32_t a;
    if (!fz)
        return u;
    a = u & 0x7fffffffu;
    if (a - 1u < 0x007fffffu) {
        *fpsr |= BOX_IDC;
        return u & 0x80000000u;
    }
    return u;
}

/* The binary64 product of two binary32s is exact. The following sum can
   round in binary64, but its error only matters at a binary32 midpoint
   or at the boundary for tininess before rounding. */
static double two_sum_error(double a, double b, double sum)
{
    double b_virtual = sum - a;
    return (a - (sum - b_virtual)) + (b - b_virtual);
}

static int f32_midpoint_shift(uint64_t bits)
{
    int exponent = (int)((bits >> 52) & 0x7ff) - 1023;
    if (exponent < -150 || exponent >= 128)
        return 0;
    return exponent < -126 ? 29 + (-126 - exponent) : 29;
}

static uint32_t finish_number(double value, double error, int fz, uint32_t *fpsr)
{
    uint64_t bits = d2b(value);
    uint32_t sign = (uint32_t)(bits >> 32) & 0x80000000u;
    double magnitude = b2d(bits & 0x7fffffffffffffffull);
    int away = sign ? error < 0.0 : error > 0.0;
    int tiny = magnitude != 0.0 &&
               (magnitude < 0x1p-126 || (magnitude == 0x1p-126 && error != 0.0 && !away));
    if (tiny && fz) {
        *fpsr |= BOX_UFC;
        return sign;
    }

    uint32_t result = f2u((float)value);
    if (error != 0.0) {
        int shift = f32_midpoint_shift(bits);
        uint64_t sig = (bits & 0xfffffffffffffull) | 0x10000000000000ull;
        if (shift && (sig & ((1ull << shift) - 1)) == (1ull << (shift - 1))) {
            uint32_t toward_zero = (uint32_t)(sig >> shift);
            if (shift == 29) {
                unsigned exponent = (unsigned)((bits >> 52) & 0x7ff) - 1023 + 127;
                toward_zero = (exponent << 23) | (toward_zero & 0x7fffffu);
            }
            result = sign | (toward_zero + (uint32_t)away);
        }
    }
    if (tiny && (error != 0.0 || (double)u2f(result) != value))
        *fpsr |= BOX_UFC;
    if (is_inf(result))
        *fpsr |= BOX_OFC;
    return result;
}

static uint32_t soft_add(uint32_t a, uint32_t b, int fz, uint32_t *fpsr)
{
    a = flush_in(a, fz, fpsr);
    b = flush_in(b, fz, fpsr);
    if (is_snan(a)) {
        *fpsr |= BOX_IOC;
        return a | 0x00400000u;
    }
    if (is_snan(b)) {
        *fpsr |= BOX_IOC;
        return b | 0x00400000u;
    }
    if (is_nan(a))
        return a;
    if (is_nan(b))
        return b;
    if (is_inf(a) && is_inf(b) && ((a ^ b) & 0x80000000u)) {
        *fpsr |= BOX_IOC;
        return BOX_DEF_NAN;
    }
    if (is_inf(a))
        return a;
    if (is_inf(b))
        return b;
    return finish_number((double)u2f(a) + (double)u2f(b), 0.0, fz, fpsr);
}

static uint32_t soft_sub(uint32_t a, uint32_t b, int fz, uint32_t *fpsr)
{
    return soft_add(a, is_nan(b) ? b : b ^ 0x80000000u, fz, fpsr);
}

static uint32_t soft_mul(uint32_t a, uint32_t b, int fz, uint32_t *fpsr)
{
    uint32_t sign;
    a = flush_in(a, fz, fpsr);
    b = flush_in(b, fz, fpsr);
    if (is_snan(a)) {
        *fpsr |= BOX_IOC;
        return a | 0x00400000u;
    }
    if (is_snan(b)) {
        *fpsr |= BOX_IOC;
        return b | 0x00400000u;
    }
    if (is_nan(a))
        return a;
    if (is_nan(b))
        return b;
    if ((is_zero(a) && is_inf(b)) || (is_zero(b) && is_inf(a))) {
        *fpsr |= BOX_IOC;
        return BOX_DEF_NAN;
    }
    sign = (a ^ b) & 0x80000000u;
    if (is_zero(a) || is_zero(b))
        return sign;
    if (is_inf(a) || is_inf(b))
        return sign | 0x7f800000u;
    return finish_number((double)u2f(a) * (double)u2f(b), 0.0, fz, fpsr);
}

static int prod_is_zero_inf(uint32_t a, uint32_t b)
{
    return (is_zero(a) && is_inf(b)) || (is_zero(b) && is_inf(a));
}

static uint32_t soft_fma(uint32_t a, uint32_t b, uint32_t z, int fz, uint32_t *fpsr)
{
    uint32_t psign;
    double prod, zv, s;
    a = flush_in(a, fz, fpsr);
    b = flush_in(b, fz, fpsr);
    z = flush_in(z, fz, fpsr);
    if (is_snan(z)) {
        *fpsr |= BOX_IOC;
        return z | 0x00400000u;
    }
    if (is_snan(a)) {
        *fpsr |= BOX_IOC;
        return a | 0x00400000u;
    }
    if (is_snan(b)) {
        *fpsr |= BOX_IOC;
        return b | 0x00400000u;
    }
    if (is_nan(z) && prod_is_zero_inf(a, b)) {
        *fpsr |= BOX_IOC;
        return BOX_DEF_NAN;
    }
    if (is_nan(z))
        return z;
    if (is_nan(a))
        return a;
    if (is_nan(b))
        return b;
    if (prod_is_zero_inf(a, b)) {
        *fpsr |= BOX_IOC;
        return BOX_DEF_NAN;
    }
    psign = (a ^ b) & 0x80000000u;
    if ((is_inf(a) || is_inf(b)) && is_inf(z) && psign != (z & 0x80000000u)) {
        *fpsr |= BOX_IOC;
        return BOX_DEF_NAN;
    }
    if (is_inf(a) || is_inf(b))
        return psign | 0x7f800000u;
    if (is_inf(z))
        return z;
    prod = (double)u2f(a) * (double)u2f(b);
    zv = (double)u2f(z);
    s = prod + zv;
    return finish_number(s, two_sum_error(prod, zv, s), fz, fpsr);
}

static uint32_t soft_abs(uint32_t u)
{
    return u & 0x7fffffffu;
}

/* Quiet compare. Flushed values decide; the caller stores the original bits. */
static int qgt(uint32_t a, uint32_t b, int fz, uint32_t *fpsr)
{
    uint32_t af = flush_in(a, fz, fpsr);
    uint32_t bf = flush_in(b, fz, fpsr);
    int as, bs;
    if (is_snan(af) || is_snan(bf)) {
        *fpsr |= BOX_IOC;
        return 0;
    }
    if (is_nan(af) || is_nan(bf))
        return 0;
    if (((af | bf) & 0x7fffffffu) == 0)
        return 0;
    as = (int)(af >> 31);
    bs = (int)(bf >> 31);
    if (as != bs)
        return as < bs;
    if (as == 0)
        return af > bf;
    return af < bf;
}

static int qlt(uint32_t a, uint32_t b, int fz, uint32_t *fpsr)
{
    return qgt(b, a, fz, fpsr);
}

static void box_under_soft(const uint8_t *matrix, const uint32_t box[6], int fz, uint32_t *fpsr,
                           uint32_t lo[4], uint32_t hi[4])
{
    uint32_t c[4][4];
    memcpy(c, matrix, sizeof c);
    uint32_t cx = box[0], cy = box[1], cz = box[2];
    uint32_t hx = box[3], hy = box[4], hz = box[5];
    int l;
    for (l = 0; l < 4; l++) {
        uint32_t p = soft_mul(c[0][l], cx, fz, fpsr);
        uint32_t t1 = soft_fma(c[1][l], cy, p, fz, fpsr);
        uint32_t t2 = soft_fma(c[2][l], cz, t1, fz, fpsr);
        uint32_t ctr = soft_add(t2, c[3][l], fz, fpsr);
        uint32_t e0 = soft_mul(soft_abs(c[0][l]), hx, fz, fpsr);
        uint32_t e1 = soft_mul(soft_abs(c[1][l]), hy, fz, fpsr);
        uint32_t e01 = soft_add(e0, e1, fz, fpsr);
        uint32_t e2 = soft_mul(soft_abs(c[2][l]), hz, fz, fpsr);
        uint32_t ext = soft_add(e01, e2, fz, fpsr);
        lo[l] = soft_sub(ctr, ext, fz, fpsr);
        hi[l] = soft_add(ctr, ext, fz, fpsr);
    }
}

static void acc_multi(uint32_t amin[3], uint32_t amax[3], const uint32_t lo[4], const uint32_t hi[4], int fz,
                      uint32_t *fpsr)
{
    int k;
    for (k = 0; k < 3; k++) {
        if (qgt(amin[k], lo[k], fz, fpsr))
            amin[k] = lo[k];
    }
    for (k = 0; k < 3; k++) {
        if (qlt(amax[k], lo[k], fz, fpsr))
            amax[k] = lo[k];
    }
    for (k = 0; k < 3; k++) {
        if (qgt(amin[k], hi[k], fz, fpsr))
            amin[k] = hi[k];
    }
    for (k = 0; k < 3; k++) {
        if (qlt(amax[k], hi[k], fz, fpsr))
            amax[k] = hi[k];
    }
}

static void apply_offset(uint32_t amin[3], uint32_t amax[3], uint32_t o0, uint32_t o1, uint32_t o2, int fz,
                         uint32_t *fpsr)
{
    amin[0] = soft_add(amin[0], o0, fz, fpsr);
    amin[1] = soft_add(amin[1], o1, fz, fpsr);
    amin[2] = soft_add(amin[2], o2, fz, fpsr);
    amax[0] = soft_add(amax[0], o0, fz, fpsr);
    amax[1] = soft_add(amax[1], o1, fz, fpsr);
    amax[2] = soft_add(amax[2], o2, fz, fpsr);
}

static void grow_box(uint32_t box[6], const uint32_t amin[3], const uint32_t amax[3], int fz, uint32_t *fpsr)
{
    int k;
    for (k = 0; k < 3; k++) {
        if (qgt(box[k], amin[k], fz, fpsr))
            box[k] = amin[k];
    }
    for (k = 0; k < 3; k++) {
        if (qlt(box[3 + k], amax[k], fz, fpsr))
            box[3 + k] = amax[k];
    }
}

static NOINLINE int evaluate_exact(const GuestReads *g, const ModelData *m, int fz, BoundsBoxResult *res)
{
    uint32_t box[6];
    uint32_t status = 0;
    unsigned boxes_done = 0;
    uint32_t offset[3] = {0};
    if (m->offset)
        memcpy(offset, m->offset, sizeof offset);
    empty_box(box);

    for (unsigned i = 0; i < m->count; i++) {
        MeshData mesh;
        int why = read_mesh(g, m, read_u16(g->mem + m->indices + 2u * i), &mesh);
        if (why)
            return decline(res, why);

        uint32_t local[6], corners[6];
        memcpy(local, mesh.local, sizeof local);
        empty_box(corners);
        for (unsigned j = 0; j < mesh.count; j++) {
            unsigned bone = mesh.multi ? read_u16(g->mem + mesh.bones + 2u * j) : mesh.bone;
            uint64_t address = m->palette + 64u * bone;
            why = check_object(g, address, 64);
            if (why)
                return decline(res, why);
            uint32_t lo[4], hi[4];
            box_under_soft(g->mem + address, local, fz, &status, lo, hi);
            if (mesh.multi) {
                acc_multi(corners, corners + 3, lo, hi, fz, &status);
            } else {
                memcpy(corners, lo, 3 * sizeof(uint32_t));
                memcpy(corners + 3, hi, 3 * sizeof(uint32_t));
            }
        }
        boxes_done += mesh.count;
        if (m->offset)
            apply_offset(corners, corners + 3, offset[0], offset[1], offset[2], fz, &status);
        grow_box(box, corners, corners + 3, fz, &status);
    }
    memcpy(res->box, box, sizeof box);
    return finish(res, m->count, boxes_done, status);
}

#if BOX_X86

/* The common path proves that all products and sums lie on the binary grid
   with spacing 2^-125. A binary32 of exponent e lies on the grid of spacing
   2^(e-23), so the two factors need exponents summing to at least -79.
   Translation and offset inputs need exponent >= -102. The upper bound
   of 2^60 on each input also keeps all intermediates finite. This proof
   includes the fourth lane and works with either setting of guest FZ. */
#define GRID_MIN 0x0c800000
#define INPUT_LIMIT 0x5d800000

INLINE __m128i min_i32(__m128i a, __m128i b)
{
#if defined(__SSE4_1__)
    return _mm_min_epi32(a, b);
#else
    __m128i take_b = _mm_cmpgt_epi32(a, b);
    return _mm_xor_si128(a, _mm_and_si128(take_b, _mm_xor_si128(a, b)));
#endif
}

INLINE __m128i max_i32(__m128i a, __m128i b)
{
#if defined(__SSE4_1__)
    return _mm_max_epi32(a, b);
#else
    __m128i take_a = _mm_cmpgt_epi32(a, b);
    return _mm_xor_si128(b, _mm_and_si128(take_a, _mm_xor_si128(a, b)));
#endif
}

INLINE int any_negative_i32(__m128i mask)
{
    return _mm_movemask_ps(_mm_castsi128_ps(mask)) != 0;
}

#if !defined(__FMA__)
/* Correct the side of the float midpoint using the exact TwoSum error.
   Incrementing or decrementing the binary64 magnitude by one bit then
   puts it on the same side as the exact fused result. */
static NOINLINE __m128d correct_midpoints(__m128d product, __m128d addend, __m128d sum, __m128i match)
{
    __m128d b_virtual = _mm_sub_pd(sum, product);
    __m128d a_error = _mm_sub_pd(product, _mm_sub_pd(sum, b_virtual));
    __m128d b_error = _mm_sub_pd(addend, b_virtual);
    __m128d error = _mm_add_pd(a_error, b_error);
    __m128d sign = _mm_and_pd(sum, _mm_castsi128_pd(_mm_set1_epi64x(INT64_MIN)));
    __m128d outward = _mm_xor_pd(error, sign);
    __m128i up = _mm_castpd_si128(_mm_cmpgt_pd(outward, _mm_setzero_pd()));
    __m128i down = _mm_castpd_si128(_mm_cmplt_pd(outward, _mm_setzero_pd()));
    __m128i mask = _mm_shuffle_epi32(match, _MM_SHUFFLE(2, 2, 0, 0));
    __m128i step = _mm_sub_epi64(_mm_and_si128(down, mask), _mm_and_si128(up, mask));
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(sum), step));
}

INLINE __m128 fuse_pair(__m128 a, __m128 b, __m128 z)
{
    __m128d product = _mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b));
    __m128d addend = _mm_cvtps_pd(z);
    __m128d sum = _mm_add_pd(product, addend);
    __m128i tail = _mm_and_si128(_mm_castpd_si128(sum), _mm_set1_epi32(0x1fffffff));
    __m128i match = _mm_cmpeq_epi32(tail, _mm_set1_epi32(0x10000000));
    if (_mm_movemask_ps(_mm_castsi128_ps(match)) & 5)
        sum = correct_midpoints(product, addend, sum, match);
    return _mm_cvtpd_ps(sum);
}
#endif

INLINE __m128 fused_four(__m128 a, __m128 b, __m128 z)
{
#if defined(__FMA__)
    return _mm_fmadd_ps(a, b, z);
#else
    __m128 lo = fuse_pair(a, b, z);
    __m128 hi = fuse_pair(_mm_movehl_ps(a, a), _mm_movehl_ps(b, b), _mm_movehl_ps(z, z));
    return _mm_movelh_ps(lo, hi);
#endif
}

INLINE __m128 load_three(const uint8_t *p)
{
    __m128 xy = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
    return _mm_movelh_ps(xy, _mm_load_ss((const float *)(p + 8)));
}

INLINE int offset_certified(__m128 v)
{
    __m128i mag = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    __m128i low = _mm_cmpgt_epi32(_mm_set1_epi32(GRID_MIN - 1), mag);
    __m128i high = _mm_cmpgt_epi32(mag, _mm_set1_epi32(INPUT_LIMIT - 1));
    __m128i nonzero = _mm_cmpgt_epi32(mag, _mm_setzero_si128());
    return !any_negative_i32(_mm_and_si128(_mm_or_si128(low, high), nonzero));
}

/* The two overlapping loads stay inside the 24-byte local box. Adding
   INT32_MAX maps zero to the largest signed word and positive magnitudes
   to increasing negative words, ready for a minimum over nonzero inputs. */
INLINE int matrix_floor(__m128 a, __m128 b)
{
    __m128i mask = _mm_set1_epi32(0x7fffffff);
    __m128i x = _mm_and_si128(_mm_castps_si128(a), mask);
    __m128i y = _mm_and_si128(_mm_castps_si128(b), mask);
    __m128i largest = max_i32(x, y);
    if (any_negative_i32(_mm_cmpgt_epi32(largest, _mm_set1_epi32(INPUT_LIMIT - 1))))
        return 0;
    __m128i smallest = min_i32(_mm_add_epi32(x, mask), _mm_add_epi32(y, mask));
    smallest = min_i32(smallest, _mm_shuffle_epi32(smallest, _MM_SHUFFLE(1, 0, 3, 2)));
    smallest = min_i32(smallest, _mm_shuffle_epi32(smallest, _MM_SHUFFLE(2, 3, 0, 1)));
    uint32_t magnitude = (uint32_t)_mm_cvtsi128_si32(smallest) - 0x7fffffffu;
    if (magnitude && magnitude < GRID_MIN)
        return 0;
    int exponent = magnitude ? (int)(magnitude >> 23) : 187;
    int floor = 175 - exponent;
    return (floor > 25 ? floor : 25) << 23;
}

#if defined(__AVX2__)
INLINE int matrix_certified(__m256i a, __m256i b, __m256i floor)
{
    __m256i signless = _mm256_set1_epi32(0x7fffffff);
    a = _mm256_and_si256(a, signless);
    b = _mm256_and_si256(b, signless);
    __m256i smallest = _mm256_min_epi32(_mm256_add_epi32(a, signless), _mm256_add_epi32(b, signless));
    __m256i largest = _mm256_max_epi32(a, b);
    __m256i low = _mm256_cmpgt_epi32(floor, smallest);
    __m256i high = _mm256_cmpgt_epi32(largest, _mm256_set1_epi32(INPUT_LIMIT - 1));
    __m256i bad = _mm256_or_si256(low, high);
    return _mm256_testz_si256(bad, bad);
}

#else
INLINE __m128i column_invalid(__m128 v, __m128i floor)
{
    __m128i signless = _mm_set1_epi32(0x7fffffff);
    __m128i magnitude = _mm_and_si128(_mm_castps_si128(v), signless);
    __m128i low = _mm_cmpgt_epi32(floor, _mm_add_epi32(magnitude, signless));
    __m128i high = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(INPUT_LIMIT - 1));
    return _mm_or_si128(low, high);
}
#endif

typedef struct BoxFactors {
    __m128 cx, cy, cz, hx, hy, hz;
#if defined(__AVX2__)
    __m256i lower;
#else
    __m128i lower;
#endif
} BoxFactors;

INLINE int transform(const uint8_t *p, const BoxFactors *b, __m128 *lo, __m128 *hi)
{
#if defined(__AVX2__)
    __m256 a01 = _mm256_loadu_ps((const float *)p);
    __m256 a23 = _mm256_loadu_ps((const float *)(p + 32));
    if (!matrix_certified(_mm256_castps_si256(a01), _mm256_castps_si256(a23), b->lower))
        return 0;

    __m128 c0 = _mm256_castps256_ps128(a01);
    __m128 c1 = _mm256_extractf128_ps(a01, 1);
    __m128 c2 = _mm256_castps256_ps128(a23);
    __m128 c3 = _mm256_extractf128_ps(a23, 1);
#else
    __m128 c0 = _mm_loadu_ps((const float *)p);
    __m128 c1 = _mm_loadu_ps((const float *)(p + 16));
    __m128 c2 = _mm_loadu_ps((const float *)(p + 32));
    __m128 c3 = _mm_loadu_ps((const float *)(p + 48));
    __m128i bad01 = _mm_or_si128(column_invalid(c0, b->lower), column_invalid(c1, b->lower));
    __m128i bad23 = _mm_or_si128(column_invalid(c2, b->lower), column_invalid(c3, b->lower));
    if (any_negative_i32(_mm_or_si128(bad01, bad23)))
        return 0;
#endif
    const __m128 magnitude = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    __m128 p0 = _mm_mul_ps(c0, b->cx);
    __m128 t1 = fused_four(c1, b->cy, p0);
    __m128 t2 = fused_four(c2, b->cz, t1);
    __m128 center = _mm_add_ps(t2, c3);
    __m128 e0 = _mm_mul_ps(_mm_and_ps(c0, magnitude), b->hx);
    __m128 e1 = _mm_mul_ps(_mm_and_ps(c1, magnitude), b->hy);
    __m128 e2 = _mm_mul_ps(_mm_and_ps(c2, magnitude), b->hz);
    __m128 extent = _mm_add_ps(_mm_add_ps(e0, e1), e2);
    *lo = _mm_sub_ps(center, extent);
    *hi = _mm_add_ps(center, extent);
    return 1;
}

INLINE void store_three(uint32_t *p, __m128 v)
{
    __m128i bits = _mm_castps_si128(v);
    _mm_storel_epi64((__m128i *)p, bits);
    p[2] = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(bits, 8));
}

/* MINPS/MAXPS keep the second argument on a tie, including opposite
   signed zeros. The certified inputs exclude unordered operands. */
static NOINLINE int evaluate_vector(const GuestReads *g, const ModelData *m, BoundsBoxResult *res)
{
    const __m128 min_start = _mm_castsi128_ps(_mm_set1_epi32((int)BOX_FLT_MAX));
    const __m128 max_start = _mm_castsi128_ps(_mm_set1_epi32((int)BOX_NEG_FLT_MAX));
    __m128 min_model = min_start, max_model = max_start;
    __m128 offset = _mm_setzero_ps();
    if (m->offset) {
        offset = load_three(m->offset);
        if (!offset_certified(offset))
            return -1;
    }
    unsigned boxes_done = 0;
    for (unsigned i = 0; i < m->count; i++) {
        MeshData mesh;
        int why = read_mesh(g, m, read_u16(g->mem + m->indices + 2u * i), &mesh);
        if (why)
            return decline(res, why);

        __m128 a = _mm_loadu_ps((const float *)mesh.local);
        __m128 b = _mm_loadu_ps((const float *)(mesh.local + 8));
        int low = matrix_floor(a, b);
        if (!low)
            return -1;
        BoxFactors factors = {
            _mm_shuffle_ps(a, a, _MM_SHUFFLE(0, 0, 0, 0)),
            _mm_shuffle_ps(a, a, _MM_SHUFFLE(1, 1, 1, 1)),
            _mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 2, 2, 2)),
            _mm_shuffle_ps(b, b, _MM_SHUFFLE(1, 1, 1, 1)),
            _mm_shuffle_ps(b, b, _MM_SHUFFLE(2, 2, 2, 2)),
            _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 3, 3, 3)),
#if defined(__AVX2__)
            _mm256_set1_epi32((int)((uint32_t)low + 0x7fffffffu))
#else
            _mm_set1_epi32((int)((uint32_t)low + 0x7fffffffu))
#endif
        };

        __m128 min_mesh, max_mesh;
        if (!mesh.multi) {
            uint64_t address = m->palette + 64u * mesh.bone;
            why = check_object(g, address, 64);
            if (why)
                return decline(res, why);
            if (!transform(g->mem + address, &factors, &min_mesh, &max_mesh))
                return -1;
        } else {
            min_mesh = min_start;
            max_mesh = max_start;
            for (unsigned j = 0; j < mesh.count; j++) {
                uint64_t address = m->palette + 64u * read_u16(g->mem + mesh.bones + 2u * j);
                why = check_object(g, address, 64);
                if (why)
                    return decline(res, why);
                __m128 lo, hi;
                if (!transform(g->mem + address, &factors, &lo, &hi))
                    return -1;
                min_mesh = _mm_min_ps(hi, _mm_min_ps(lo, min_mesh));
                max_mesh = _mm_max_ps(hi, _mm_max_ps(lo, max_mesh));
            }
        }
        boxes_done += mesh.count;
        if (m->offset) {
            min_mesh = _mm_add_ps(min_mesh, offset);
            max_mesh = _mm_add_ps(max_mesh, offset);
        }
        min_model = _mm_min_ps(min_mesh, min_model);
        max_model = _mm_max_ps(max_mesh, max_model);
    }
    store_three(res->box, min_model);
    store_three(res->box + 3, max_model);
    return finish(res, m->count, boxes_done, 0);
}
#endif

int bounds_model_box_80ba37a0(const BoundsBoxCall *call, BoundsBoxResult *res)
{
    GuestReads guest;
    ModelData model;
    int why = read_model(call, &guest, &model);
    if (why)
        return decline(res, why);
    if (!model.count) {
        empty_box(res->box);
        return finish(res, 0, 0, 0);
    }

#if BOX_X86
    unsigned mxcsr = _mm_getcsr();
#elif defined(__aarch64__)
    uint64_t fpsr;
    __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr) : : "memory");
#endif

    int answer;
#if BOX_X86
    answer = evaluate_vector(&guest, &model, res);
    if (answer < 0)
#endif
        answer = evaluate_exact(&guest, &model, call->fz, res);

#if BOX_X86
    _mm_setcsr(mxcsr);
#elif defined(__aarch64__)
    __asm__ volatile("msr fpsr, %0" : : "r"(fpsr) : "memory");
#endif
    return answer;
}
