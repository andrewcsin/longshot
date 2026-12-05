#include "physics_support.h"
#include <string.h>
#include <emmintrin.h>

/* Guest addresses live in a 39-bit window: [0, 2^39). */
#define GUEST_LIM (1ULL << 39)

enum {
    MODE_REM1 = 1,
    MODE_REM2 = 2,
    MODE_TRI = 3,
    MODE_FOUR = 4
};

static int span_ok(uint64_t addr, uint64_t len)
{
    if (addr >= GUEST_LIM)
        return 0;
    if (len > GUEST_LIM - addr)
        return 0;
    return 1;
}

static inline __attribute__((always_inline)) uint32_t fbits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static inline __attribute__((always_inline)) float ffrom(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static int is_sub_u(uint32_t u)
{
    return (u & 0x7f800000u) == 0 && (u & 0x007fffffu) != 0;
}

static int is_hi_u(uint32_t u)
{
    return (u & 0x7f800000u) == 0x7f800000u;
}

static int is_nan_u(uint32_t u)
{
    return (u & 0x7fffffffu) > 0x7f800000u;
}

static float flusho(float f)
{
    uint32_t u = fbits(f);
    if (is_sub_u(u))
        return ffrom(u & 0x80000000u);
    return f;
}

static void load3(const char *p, float *x, float *y, float *z,
                  uint32_t *saw_sub, uint32_t *saw_hi)
{
    uint32_t ux, uy, uz;
    memcpy(&ux, p, 4);
    memcpy(&uy, p + 4, 4);
    memcpy(&uz, p + 8, 4);
    if (saw_sub) {
        *saw_sub |= (uint32_t)is_sub_u(ux) | (uint32_t)is_sub_u(uy) |
                    (uint32_t)is_sub_u(uz);
        *saw_hi |= (uint32_t)is_hi_u(ux) | (uint32_t)is_hi_u(uy) |
                   (uint32_t)is_hi_u(uz);
    }
    *x = ffrom(ux);
    *y = ffrom(uy);
    *z = ffrom(uz);
}

/* Rounded magnitude is the smallest normal. Host gradual rounding maps the
 * required flush-to-zero interval onto these two bit patterns, and also the
 * next half-ulp above, which is not a required answer. */
static inline __attribute__((always_inline)) int min3(float px, float py, float pz)
{
    uint32_t ux, uy, uz;
    __asm__("movd %3, %0\n\tmovd %4, %1\n\tmovd %5, %2"
            : "=r"(ux), "=r"(uy), "=r"(uz)
            : "x"(px), "x"(py), "x"(pz));
    return ((ux & 0x7fffffffu) == 0x00800000u) |
           ((uy & 0x7fffffffu) == 0x00800000u) |
           ((uz & 0x7fffffffu) == 0x00800000u);
}

/* Direction is the first factor. Final add is horizontal + z. */
static inline __attribute__((always_inline)) float
proj_dh(float x, float y, float z, float dx, float dy, float dz)
{
    float px = dx * x;
    float py = dy * y;
    float pz = dz * z;
    float h = px + py;
    return h + pz;
}

/* Direction is the first factor. Final add is z + horizontal. */
static inline __attribute__((always_inline)) float
proj_dz(float x, float y, float z, float dx, float dy, float dz)
{
    float px = dx * x;
    float py = dy * y;
    float pz = dz * z;
    float h = px + py;
    return pz + h;
}

static inline __attribute__((always_inline)) float
proj_dh_hit(float x, float y, float z, float dx, float dy, float dz, int *hit)
{
    float px = dx * x;
    float py = dy * y;
    float pz = dz * z;
    float h = px + py;
    float r = h + pz;
    *hit |= min3(px, py, pz);
    return r;
}

static inline __attribute__((always_inline)) float
proj_dz_hit(float x, float y, float z, float dx, float dy, float dz, int *hit)
{
    float px = dx * x;
    float py = dy * y;
    float pz = dz * z;
    float h = px + py;
    float r = pz + h;
    *hit |= min3(px, py, pz);
    return r;
}

/* Vertex coordinate is the first factor. Final add is horizontal + z. */
static float proj_vh(float x, float y, float z, float dx, float dy, float dz)
{
    float px = x * dx;
    float py = y * dy;
    float pz = z * dz;
    float h = px + py;
    return h + pz;
}

static float fmax_aware(float a, float b)
{
    if (a >= b)
        return a;
    if (a < b)
        return b;
    return ffrom(0x7fc00000u);
}

static void consider(float ns, uint32_t pl, float *sc, uint32_t *lb)
{
    float old = *sc;
    if (ns > old) {
        *sc = ns;
        *lb = pl;
    } else if (!(ns <= old)) {
        *sc = ffrom(0x7fc00000u);
    }
}

static void pair_aware(float a, float b, uint32_t la, uint32_t lb,
                       float *so, uint32_t *lo)
{
    if (a >= b) {
        *so = a;
        *lo = la;
    } else if (a < b) {
        *so = b;
        *lo = lb;
    } else {
        *so = ffrom(0x7fc00000u);
        *lo = lb;
    }
}

static uint32_t reduce_simple(float s0, float s1, float s2, float s3,
                              uint32_t l0, uint32_t l1, uint32_t l2, uint32_t l3)
{
    float sa = (s0 >= s1) ? s0 : s1;
    uint32_t la = (s0 >= s1) ? l0 : l1;
    float sb = (s2 >= s3) ? s2 : s3;
    uint32_t lb = (s2 >= s3) ? l2 : l3;
    return (sa >= sb) ? la : lb;
}

static uint32_t reduce_aware(float s0, float s1, float s2, float s3,
                             uint32_t l0, uint32_t l1, uint32_t l2, uint32_t l3)
{
    float sa, sb;
    uint32_t la, lb;
    pair_aware(s0, s1, l0, l1, &sa, &la);
    pair_aware(s2, s3, l2, l3, &sb, &lb);
    float sf;
    uint32_t lf;
    pair_aware(sa, sb, la, lb, &sf, &lf);
    (void)sf;
    return lf;
}

static uint32_t tri_label(float p0, float p1, float p2, const int8_t *three_way,
                          int aware)
{
    float m01, m;
    int mask;
    if (aware) {
        m01 = fmax_aware(p0, p1);
        m = fmax_aware(p2, m01);
    } else {
        m01 = (p0 >= p1) ? p0 : p1;
        m = (p2 >= m01) ? p2 : m01;
    }
    mask = 0;
    if (p0 >= m)
        mask += 1;
    if (p1 >= m)
        mask += 2;
    if (p2 >= m)
        mask += 4;
    return (uint32_t)(int32_t)three_way[mask];
}

/* Zero, or any value that is not an infinity or a NaN. */
static int dir_fast(float d)
{
    uint32_t a = fbits(d) & 0x7fffffffu;
    if (a == 0)
        return 1;
    return (a >> 23) != 255u;
}

/*
 * Exact |a*b| in [2^-126 - 2^-150, 2^-126).
 * Both factors are normals and the biased exponents sum to 127.
 * The 24-bit significands A, B then satisfy 2^47 - 2^23 <= A*B < 2^47.
 */
static inline __attribute__((always_inline)) int class_product(uint32_t a, uint32_t b)
{
    uint32_t ea = (a >> 23) & 0xffu;
    uint32_t eb = (b >> 23) & 0xffu;
    uint32_t ma, mb;
    uint64_t p;
    if (ea + eb != 127u)
        return 0;
    if (ea - 1u >= 126u || eb - 1u >= 126u)
        return 0;
    ma = (a & 0x7fffffu) | 0x800000u;
    mb = (b & 0x7fffffu) | 0x800000u;
    p = (uint64_t)ma * (uint64_t)mb;
    return p >= ((1ULL << 47) - (1ULL << 23)) && p < (1ULL << 47);
}

typedef float __attribute__((__may_alias__)) afloat;

/* Four proj_vh dots. Products are coordinate times direction. The final
 * add is the horizontal subtotal plus z, one rounding per add.
 * Lanes are positions 0, 1, 2, 3. */
static inline __attribute__((always_inline)) __m128 dots4(__m128 dx4, __m128 dy4,
                                                         __m128 dz4,
                                                         const char *p, int *nan,
                                                         int *cls)
{
    const afloat *fp = (const afloat *)p;
    __m128 a = _mm_loadu_ps(fp);
    __m128 b = _mm_loadu_ps(fp + 4);
    __m128 c = _mm_loadu_ps(fp + 8);
    __m128 rx = _mm_shuffle_ps(b, c, 18);
    __m128 x = _mm_shuffle_ps(a, rx, 140);
    __m128 rz = _mm_shuffle_ps(a, b, 18);
    __m128 z = _mm_shuffle_ps(rz, c, 200);
    __m128 y = _mm_shuffle_ps(_mm_shuffle_ps(a, b, 1), _mm_shuffle_ps(b, c, 35), 136);
    __m128 px = _mm_mul_ps(x, dx4);
    __m128 py = _mm_mul_ps(y, dy4);
    __m128 pz = _mm_mul_ps(z, dz4);
    {
        __m128i keep = _mm_set1_epi32(0x7fffffff);
        __m128i tinyv = _mm_set1_epi32(0x00800000);
        __m128i bit = _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(px), keep), tinyv);
        bit = _mm_or_si128(bit, _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(py), keep), tinyv));
        bit = _mm_or_si128(bit, _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(pz), keep), tinyv));
        *cls |= _mm_movemask_epi8(bit);
    }
    __m128 s = _mm_add_ps(px, py);
    __m128 ns = _mm_add_ps(s, pz);
    *nan = _mm_movemask_ps(_mm_cmpunord_ps(ns, ns));
    return ns;
}

/* Below this biased exponent a flush-to-zero disagreement can change a label
 * when the direction itself is in the fast band. */
static int tiny_score(float s)
{
    uint32_t a = fbits(s) & 0x7fffffffu;
    if (a == 0)
        return 0;
    return (a >> 23) < 64u;
}

/* Infinity or NaN in the direction: groups are not scored here. */
static int __attribute__((noinline)) scalar_class(const char *verts, int nvert,
                                                 float dx, float dy, float dz)
{
    int i;
    for (i = 0; i < nvert; i++) {
        float x, y, z, px, py, pz;
        load3(verts + (size_t)i * 12u, &x, &y, &z, 0, 0);
        px = dx * x;
        py = dy * y;
        pz = dz * z;
        if (min3(px, py, pz))
            return 1;
    }
    return 0;
}

/* Fast path. *redo selects the careful routine. *cls is the flush-to-zero class. */
static uint32_t select_fast(const char *verts, uint32_t n, float dx, float dy,
                            float dz, int mode, uint32_t start,
                            const uint32_t *lab, const uint32_t *off,
                            const uint32_t *inc, const int8_t *three_way,
                            float pad, int ftz, int *redo, int *cls)
{
    uint32_t bad = 0;
    float s0, s1, s2, s3;
    uint32_t l0, l1, l2, l3;
    uint32_t win;
    __m128 dx4, dy4, dz4;
    int hit = 0;

    *cls = 0;
    if (!(dir_fast(dx) && dir_fast(dy) && dir_fast(dz))) {
        *redo = 1;
        if (ftz && n > 1)
            *cls = scalar_class(verts, (int)n, dx, dy, dz);
        return 0;
    }

    if (mode == MODE_TRI) {
        float x, y, z, p0, p1, p2;
        load3(verts, &x, &y, &z, 0, 0);
        p0 = proj_dz_hit(x, y, z, dx, dy, dz, &hit);
        load3(verts + 12, &x, &y, &z, 0, 0);
        p1 = proj_dz_hit(x, y, z, dx, dy, dz, &hit);
        load3(verts + 24, &x, &y, &z, 0, 0);
        p2 = proj_dz_hit(x, y, z, dx, dy, dz, &hit);
        bad = (uint32_t)((p0 != p0) | (p1 != p1) | (p2 != p2));
        win = tri_label(p0, p1, p2, three_way, 0);
        *redo = bad || (ftz && (tiny_score(p0) || tiny_score(p1) || tiny_score(p2)));
        *cls = hit;
        return win;
    }

    if (mode == MODE_REM1) {
        float x, y, z, p;
        dx4 = _mm_set1_ps(dx);
        dy4 = _mm_set1_ps(dy);
        dz4 = _mm_set1_ps(dz);
        load3(verts, &x, &y, &z, 0, 0);
        p = proj_dh_hit(x, y, z, dx, dy, dz, &hit);
        bad = (uint32_t)(p != p);
        s0 = s1 = s2 = s3 = p;
        l0 = l1 = l2 = l3 = 0;
    } else if (mode == MODE_REM2) {
        float x, y, z;
        dx4 = _mm_set1_ps(dx);
        dy4 = _mm_set1_ps(dy);
        dz4 = _mm_set1_ps(dz);
        load3(verts, &x, &y, &z, 0, 0);
        s0 = proj_dz_hit(x, y, z, dx, dy, dz, &hit);
        load3(verts + 12, &x, &y, &z, 0, 0);
        s1 = proj_dh_hit(x, y, z, dx, dy, dz, &hit);
        bad = (uint32_t)((s0 != s0) | (s1 != s1) | is_nan_u(fbits(pad)));
        s2 = s3 = pad;
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    } else {
        int nan = 0;
        float o[4];
        dx4 = _mm_set1_ps(dx);
        dy4 = _mm_set1_ps(dy);
        dz4 = _mm_set1_ps(dz);
        _mm_storeu_ps(o, dots4(dx4, dy4, dz4, verts, &nan, &hit));
        bad = (uint32_t)nan;
        s0 = o[0];
        s1 = o[1];
        s2 = o[2];
        s3 = o[3];
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    }

    if (start < n) {
        uint32_t p0 = start + off[0];
        uint32_t p1 = start + off[1];
        uint32_t p2 = start + off[2];
        uint32_t p3 = start + off[3];
        uint32_t i0 = inc[0];
        uint32_t i1 = inc[1];
        uint32_t i2 = inc[2];
        uint32_t i3 = inc[3];
        const char *vp = verts + (size_t)start * 12u;
        const char *vend = verts + (size_t)n * 12u;
        while (vp < vend) {
            int nan = 0;
            __m128 ns = dots4(dx4, dy4, dz4, vp, &nan, &hit);
            float n0 = _mm_cvtss_f32(ns);
            float n1 = _mm_cvtss_f32(_mm_shuffle_ps(ns, ns, 1));
            float n2 = _mm_cvtss_f32(_mm_shuffle_ps(ns, ns, 2));
            float n3 = _mm_cvtss_f32(_mm_shuffle_ps(ns, ns, 3));
            bad |= (uint32_t)nan;
            if (n0 > s0) {
                s0 = n0;
                l0 = p0;
            }
            if (n1 > s1) {
                s1 = n1;
                l1 = p1;
            }
            if (n2 > s2) {
                s2 = n2;
                l2 = p2;
            }
            if (n3 > s3) {
                s3 = n3;
                l3 = p3;
            }
            p0 += i0;
            p1 += i1;
            p2 += i2;
            p3 += i3;
            vp += 48;
        }
    }

    win = reduce_simple(s0, s1, s2, s3, l0, l1, l2, l3);
    *redo = bad || (ftz && (tiny_score(s0) || tiny_score(s1) || tiny_score(s2) ||
                            tiny_score(s3)));
    *cls = hit;
    return win;
}

static uint32_t select_aware(const char *verts, uint32_t n, float dx, float dy,
                             float dz, int mode, uint32_t start,
                             const uint32_t *lab, const uint32_t *off,
                             const uint32_t *inc, const int8_t *three_way,
                             float pad)
{
    float s0, s1, s2, s3;
    uint32_t l0, l1, l2, l3;

    if (mode == MODE_TRI) {
        float x, y, z, p0, p1, p2;
        load3(verts, &x, &y, &z, 0, 0);
        p0 = proj_dz(x, y, z, dx, dy, dz);
        load3(verts + 12, &x, &y, &z, 0, 0);
        p1 = proj_dz(x, y, z, dx, dy, dz);
        load3(verts + 24, &x, &y, &z, 0, 0);
        p2 = proj_dz(x, y, z, dx, dy, dz);
        return tri_label(p0, p1, p2, three_way, 1);
    }

    if (mode == MODE_REM1) {
        float x, y, z, p;
        load3(verts, &x, &y, &z, 0, 0);
        p = proj_dh(x, y, z, dx, dy, dz);
        s0 = s1 = s2 = s3 = p;
        l0 = l1 = l2 = l3 = 0;
    } else if (mode == MODE_REM2) {
        float x, y, z;
        load3(verts, &x, &y, &z, 0, 0);
        s0 = proj_dz(x, y, z, dx, dy, dz);
        load3(verts + 12, &x, &y, &z, 0, 0);
        s1 = proj_dh(x, y, z, dx, dy, dz);
        s2 = s3 = pad;
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    } else {
        float x, y, z;
        const char *p = verts;
        load3(p, &x, &y, &z, 0, 0);
        s0 = proj_vh(x, y, z, dx, dy, dz);
        load3(p + 12, &x, &y, &z, 0, 0);
        s1 = proj_vh(x, y, z, dx, dy, dz);
        load3(p + 24, &x, &y, &z, 0, 0);
        s2 = proj_vh(x, y, z, dx, dy, dz);
        load3(p + 36, &x, &y, &z, 0, 0);
        s3 = proj_vh(x, y, z, dx, dy, dz);
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    }

    if (start < n) {
        uint32_t g = 0;
        uint32_t first = start;
        const char *vp = verts + (size_t)start * 12u;
        while (first < n) {
            float x, y, z, ns;
            load3(vp, &x, &y, &z, 0, 0);
            ns = proj_vh(x, y, z, dx, dy, dz);
            consider(ns, start + off[0] + g * inc[0], &s0, &l0);
            load3(vp + 12, &x, &y, &z, 0, 0);
            ns = proj_vh(x, y, z, dx, dy, dz);
            consider(ns, start + off[1] + g * inc[1], &s1, &l1);
            load3(vp + 24, &x, &y, &z, 0, 0);
            ns = proj_vh(x, y, z, dx, dy, dz);
            consider(ns, start + off[2] + g * inc[2], &s2, &l2);
            load3(vp + 36, &x, &y, &z, 0, 0);
            ns = proj_vh(x, y, z, dx, dy, dz);
            consider(ns, start + off[3] + g * inc[3], &s3, &l3);
            g++;
            first = start + (g << 2);
            vp += 48;
        }
    }
    return reduce_aware(s0, s1, s2, s3, l0, l1, l2, l3);
}

/* Arm flush-to-zero product: the class interval becomes a signed zero. */
static float __attribute__((noinline)) arm_mul(float first, float second)
{
    uint32_t u0 = fbits(first);
    uint32_t u1 = fbits(second);
    if (is_sub_u(u0)) {
        u0 &= 0x80000000u;
        first = ffrom(u0);
    }
    if (is_sub_u(u1)) {
        u1 &= 0x80000000u;
        second = ffrom(u1);
    }
    if (class_product(u0, u1))
        return ffrom((u0 ^ u1) & 0x80000000u);
    return first * second;
}

static float proj_dh_arm(float x, float y, float z, float dx, float dy, float dz)
{
    float px = arm_mul(dx, x);
    float py = arm_mul(dy, y);
    float pz = arm_mul(dz, z);
    float h = px + py;
    return h + pz;
}

static float proj_dz_arm(float x, float y, float z, float dx, float dy, float dz)
{
    float px = arm_mul(dx, x);
    float py = arm_mul(dy, y);
    float pz = arm_mul(dz, z);
    float h = px + py;
    return pz + h;
}

static float proj_vh_arm(float x, float y, float z, float dx, float dy, float dz)
{
    float px = arm_mul(x, dx);
    float py = arm_mul(y, dy);
    float pz = arm_mul(z, dz);
    float h = px + py;
    return h + pz;
}

/* Label the guest would pick, with class products flushed to zero. */
static uint32_t select_arm(const char *verts, uint32_t n, float dx, float dy,
                           float dz, int mode, uint32_t start,
                           const uint32_t *lab, const uint32_t *off,
                           const uint32_t *inc, const int8_t *three_way,
                           float pad)
{
    float s0, s1, s2, s3;
    uint32_t l0, l1, l2, l3;

    if (mode == MODE_TRI) {
        float x, y, z, p0, p1, p2;
        load3(verts, &x, &y, &z, 0, 0);
        p0 = proj_dz_arm(x, y, z, dx, dy, dz);
        load3(verts + 12, &x, &y, &z, 0, 0);
        p1 = proj_dz_arm(x, y, z, dx, dy, dz);
        load3(verts + 24, &x, &y, &z, 0, 0);
        p2 = proj_dz_arm(x, y, z, dx, dy, dz);
        return tri_label(p0, p1, p2, three_way, 1);
    }

    if (mode == MODE_REM1) {
        float x, y, z, p;
        load3(verts, &x, &y, &z, 0, 0);
        p = proj_dh_arm(x, y, z, dx, dy, dz);
        s0 = s1 = s2 = s3 = p;
        l0 = l1 = l2 = l3 = 0;
    } else if (mode == MODE_REM2) {
        float x, y, z;
        load3(verts, &x, &y, &z, 0, 0);
        s0 = proj_dz_arm(x, y, z, dx, dy, dz);
        load3(verts + 12, &x, &y, &z, 0, 0);
        s1 = proj_dh_arm(x, y, z, dx, dy, dz);
        s2 = s3 = pad;
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    } else {
        float x, y, z;
        const char *p = verts;
        load3(p, &x, &y, &z, 0, 0);
        s0 = proj_vh_arm(x, y, z, dx, dy, dz);
        load3(p + 12, &x, &y, &z, 0, 0);
        s1 = proj_vh_arm(x, y, z, dx, dy, dz);
        load3(p + 24, &x, &y, &z, 0, 0);
        s2 = proj_vh_arm(x, y, z, dx, dy, dz);
        load3(p + 36, &x, &y, &z, 0, 0);
        s3 = proj_vh_arm(x, y, z, dx, dy, dz);
        l0 = lab[0];
        l1 = lab[1];
        l2 = lab[2];
        l3 = lab[3];
    }

    if (start < n) {
        uint32_t g = 0;
        uint32_t first = start;
        const char *vp = verts + (size_t)start * 12u;
        while (first < n) {
            float x, y, z, ns;
            load3(vp, &x, &y, &z, 0, 0);
            ns = proj_vh_arm(x, y, z, dx, dy, dz);
            consider(ns, start + off[0] + g * inc[0], &s0, &l0);
            load3(vp + 12, &x, &y, &z, 0, 0);
            ns = proj_vh_arm(x, y, z, dx, dy, dz);
            consider(ns, start + off[1] + g * inc[1], &s1, &l1);
            load3(vp + 24, &x, &y, &z, 0, 0);
            ns = proj_vh_arm(x, y, z, dx, dy, dz);
            consider(ns, start + off[2] + g * inc[2], &s2, &l2);
            load3(vp + 36, &x, &y, &z, 0, 0);
            ns = proj_vh_arm(x, y, z, dx, dy, dz);
            consider(ns, start + off[3] + g * inc[3], &s3, &l3);
            g++;
            first = start + (g << 2);
            vp += 48;
        }
    }
    return reduce_aware(s0, s1, s2, s3, l0, l1, l2, l3);
}

int physics_support(const PhysicsSupportCall *call, uint32_t *raised)
{
    int32_t disp, count;
    uint64_t nbytes, ubase, dir_addr, res_addr;
    const char *dmem;
    const char *vmem;
    const char *dirmem;
    char *rmem;
    void *raw;
    int ftz, mode, need_pad, redo, danger;
    uint32_t n, start, win;
    uint32_t off[4], inc[4];
    float dx, dy, dz, pad;
    unsigned mxcsr = 0;
    int mx_set = 0;

    *raised = 0;

    if (!span_ok(call->descriptor, 8))
        return PHYSICS_SUPPORT_RANGE;
    raw = call->range(call->descriptor, 8);
    if (!raw)
        return PHYSICS_SUPPORT_RANGE;
    dmem = (const char *)raw;
    memcpy(&disp, dmem, 4);
    memcpy(&count, dmem + 4, 4);

    if (count <= 0)
        return PHYSICS_SUPPORT_COUNT;
    if (call->tables.grouping_verified == 0)
        return PHYSICS_SUPPORT_GROUPING;
    if (disp == 0)
        return PHYSICS_SUPPORT_RANGE;

    nbytes = (uint64_t)count * 12ull;
    if (nbytes > 0xffffffffull)
        return PHYSICS_SUPPORT_RANGE;

    ubase = call->descriptor + (uint64_t)(int64_t)disp;
    if (!span_ok(ubase, nbytes))
        return PHYSICS_SUPPORT_RANGE;
    raw = call->range(ubase, nbytes);
    if (!raw)
        return PHYSICS_SUPPORT_RANGE;
    vmem = (const char *)raw;

    dir_addr = call->direction;
    if (!span_ok(dir_addr, 16))
        return PHYSICS_SUPPORT_RANGE;
    raw = call->range(dir_addr, 16);
    if (!raw)
        return PHYSICS_SUPPORT_RANGE;
    dirmem = (const char *)raw;

    res_addr = call->result;
    if (!span_ok(res_addr, 16))
        return PHYSICS_SUPPORT_RANGE;
    raw = call->range(res_addr, 16);
    if (!raw)
        return PHYSICS_SUPPORT_RANGE;
    rmem = (char *)raw;

    n = (uint32_t)count;
    start = 0;
    need_pad = 0;
    if (count == 3) {
        mode = MODE_TRI;
    } else if ((count & 3) == 1) {
        mode = MODE_REM1;
        start = 1;
    } else if ((count & 3) == 2) {
        mode = MODE_REM2;
        start = 2;
        need_pad = 1;
    } else if ((count & 3) == 3) {
        mode = MODE_FOUR;
        start = 3;
    } else {
        mode = MODE_FOUR;
        start = 4;
    }

    pad = 0.f;
    if (need_pad) {
        uint64_t pa;
        if (call->tables.padding_block > UINT64_MAX - 48)
            return PHYSICS_SUPPORT_RANGE;
        pa = call->tables.padding_block + 48;
        if (!span_ok(pa, 8))
            return PHYSICS_SUPPORT_RANGE;
        raw = call->range(pa, 8);
        if (!raw)
            return PHYSICS_SUPPORT_RANGE;
        memcpy(&pad, raw, 4);
    }

    if (mode != MODE_TRI && start < n) {
        uint64_t ra;
        if (call->tables.round_block > UINT64_MAX - 96)
            return PHYSICS_SUPPORT_RANGE;
        ra = call->tables.round_block + 64;
        if (!span_ok(ra, 32))
            return PHYSICS_SUPPORT_RANGE;
        raw = call->range(ra, 32);
        if (!raw)
            return PHYSICS_SUPPORT_RANGE;
        memcpy(inc, raw, 16);
        memcpy(off, (const char *)raw + 16, 16);
    } else {
        off[0] = off[1] = off[2] = off[3] = 0;
        inc[0] = inc[1] = inc[2] = inc[3] = 0;
    }

    memcpy(&dx, dirmem, 4);
    memcpy(&dy, dirmem + 4, 4);
    memcpy(&dz, dirmem + 8, 4);

    ftz = call->flush_to_zero != 0;
    if (ftz) {
        dx = flusho(dx);
        dy = flusho(dy);
        dz = flusho(dz);
        if (need_pad)
            pad = flusho(pad);
    }

    redo = 0;
    danger = 0;
    win = select_fast(vmem, n, dx, dy, dz, mode, start, call->tables.first_label,
                      off, inc, call->tables.three_way, pad, ftz, &redo, &danger);
    if (!(ftz && n > 1))
        danger = 0;
    if (danger || redo) {
        if (ftz) {
            mxcsr = _mm_getcsr();
            _mm_setcsr(mxcsr | 0x8040u);
            mx_set = 1;
        }
        if (danger)
            win = select_arm(vmem, n, dx, dy, dz, mode, start,
                             call->tables.first_label, off, inc,
                             call->tables.three_way, pad);
        else
            win = select_aware(vmem, n, dx, dy, dz, mode, start,
                               call->tables.first_label, off, inc,
                               call->tables.three_way, pad);
        if (mx_set)
            _mm_setcsr(mxcsr);
    }

    {
        int32_t sl = (int32_t)win;
        int64_t rel = (int64_t)sl * 12;
        unsigned char coords[12];
        unsigned char out[16];
        uint32_t word;
        if (rel >= 0 && (uint64_t)rel + 12ull <= nbytes) {
            memcpy(coords, vmem + rel, 12);
        } else {
            uint64_t addr = ubase + (uint64_t)rel;
            if (!span_ok(addr, 12))
                return PHYSICS_SUPPORT_RANGE;
            raw = call->range(addr, 12);
            if (!raw)
                return PHYSICS_SUPPORT_RANGE;
            memcpy(coords, raw, 12);
        }
        if (danger)
            return PHYSICS_SUPPORT_FLOAT;
        word = win | 0x3f000000u;
        memcpy(out, coords, 12);
        memcpy(out + 12, &word, 4);
        memcpy(rmem, out, 16);
    }
    return PHYSICS_SUPPORT_DONE;
}
