#include "physics_support.h"
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#define LIM (1ull << 39)
#define MIN_NORMAL_BITS 0x00800000u

#if defined(__GNUC__)
#define AI static inline __attribute__((always_inline))
#define NI __attribute__((noinline))
#else
#define AI static inline
#define NI
#endif

AI uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

AI float ffrom(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

AI uint32_t load_u32(const void *p) {
    uint32_t u;
    memcpy(&u, p, 4);
    return u;
}

AI int32_t load_i32(const void *p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void *gmap(const PhysicsSupportCall *c, uint64_t addr, uint64_t len) {
    if (len == 0 || addr >= LIM || len > LIM - addr)
        return 0;
    return c->range(addr, len);
}

static void *gmap_at(const PhysicsSupportCall *c, uint64_t base, uint64_t off, uint64_t len) {
    if (base > UINT64_MAX - off)
        return 0;
    return gmap(c, base + off, len);
}

/* Nonzero subnormal → signed zero. Normals, zeros, infinities and NaNs stay. */
AI float flush_sub(float x) {
    uint32_t u = fbits(x);
    uint32_t m = u & 0x7fffffffu;
    if (m - 1u < 0x007fffffu)
        return ffrom(u & 0x80000000u);
    return x;
}

/* Zero, or a normal whose products with the same class cannot underflow or overflow. */
AI int bits_fast(uint32_t b) {
    uint32_t mag = b & 0x7fffffffu;
    if (mag == 0u)
        return 1;
    uint32_t e = mag >> 23;
    return (e - 65u) <= (189u - 65u);
}

static void mul_pair(float a, float b, int fz, int guard, int *hit, float *o) {
    if (fz) {
        a = flush_sub(a);
        b = flush_sub(b);
    }
    float r = a * b;
    uint32_t ur = fbits(r);
    uint32_t mr = ur & 0x7fffffffu;
    if (guard && mr == MIN_NORMAL_BITS) {
        double e = (double)a * (double)b;
        if (e < 0.0)
            e = -e;
        /* [2^-126 - 2^-150, 2^-126) rounds to ±min normal; Arm FTZ yields ±0. */
        if (e < 0x1p-126) {
            *hit = 1;
            r = ffrom(ur & 0x80000000u);
        }
    } else if (fz && mr != 0u && mr < MIN_NORMAL_BITS) {
        r = ffrom(ur & 0x80000000u);
    }
    *o = r;
}

AI void project(float dx, float dy, float dz, int dfast,
                     const uint8_t *vp, int fz, int guard, int *hit, float *out) {
    uint32_t xb = load_u32(vp);
    uint32_t yb = load_u32(vp + 4);
    uint32_t zb = load_u32(vp + 8);
    if (dfast && bits_fast(xb) && bits_fast(yb) && bits_fast(zb)) {
        float px = dx * ffrom(xb);
        float py = dy * ffrom(yb);
        float pz = dz * ffrom(zb);
        float h = px + py;
        if (fz)
            h = flush_sub(h);
        float s = h + pz;
        if (fz)
            s = flush_sub(s);
        *out = s;
        return;
    }
    float px, py, pz;
    mul_pair(dx, ffrom(xb), fz, guard, hit, &px);
    mul_pair(dy, ffrom(yb), fz, guard, hit, &py);
    mul_pair(dz, ffrom(zb), fz, guard, hit, &pz);
    float h = px + py;
    if (fz)
        h = flush_sub(h);
    float s = h + pz;
    if (fz)
        s = flush_sub(s);
    *out = s;
}

AI void consider(float *score, uint32_t *label, float s, uint32_t prop) {
    if (s > *score) {
        *score = s;
        *label = prop;
    } else if (s != s) {
        *score = s;
    }
}

static void fold(float sl, uint32_t ll, float sr, uint32_t lr, float *so, uint32_t *lo) {
    if (sl >= sr) {
        *so = sl;
        *lo = ll;
    } else {
        *so = sr;
        *lo = lr;
    }
    if (sl != sl || sr != sr)
        *so = (sl != sl) ? sl : sr;
}

NI static int emit(const PhysicsSupportCall *c, uint64_t base, uint32_t label,
                const uint8_t *verts, uint32_t n, void *out, int hit) {
    int32_t sl = (int32_t)label;
    const void *src;
    if (sl >= 0 && (uint32_t)sl < n) {
        src = verts + (size_t)sl * 12u;
    } else {
        int64_t addr = (int64_t)base + (int64_t)sl * 12;
        if (addr < 0)
            return PHYSICS_SUPPORT_RANGE;
        void *vp = gmap(c, (uint64_t)addr, 12);
        if (!vp)
            return PHYSICS_SUPPORT_RANGE;
        src = vp;
    }
    if (hit)
        return PHYSICS_SUPPORT_FLOAT;
    unsigned char tmp[16];
    memcpy(tmp, src, 12);
    uint32_t tag = label | 0x3f000000u;
    memcpy(tmp + 12, &tag, 4);
    memcpy(out, tmp, 16);
    return PHYSICS_SUPPORT_DONE;
}

int physics_support(const PhysicsSupportCall *call, uint32_t *raised) {
    *raised = 0;

    void *dmem = gmap(call, call->descriptor, 8);
    if (!dmem)
        return PHYSICS_SUPPORT_RANGE;
    int32_t disp = load_i32(dmem);
    int32_t count = load_i32((const uint8_t *)dmem + 4);
    if (count <= 0)
        return PHYSICS_SUPPORT_COUNT;
    if (call->tables.grouping_verified == 0)
        return PHYSICS_SUPPORT_GROUPING;
    if (disp == 0)
        return PHYSICS_SUPPORT_RANGE;

    uint32_t n = (uint32_t)count;
    if (n > 0xffffffffu / 12u)
        return PHYSICS_SUPPORT_RANGE;
    int64_t base_s = (int64_t)call->descriptor + (int64_t)disp;
    if (base_s < 0)
        return PHYSICS_SUPPORT_RANGE;
    uint64_t base = (uint64_t)base_s;
    uint64_t nbytes = (uint64_t)n * 12ull;
    if (base >= LIM || nbytes > LIM - base)
        return PHYSICS_SUPPORT_RANGE;

    void *dirm = gmap(call, call->direction, 16);
    if (!dirm)
        return PHYSICS_SUPPORT_RANGE;
    void *vertm = gmap(call, base, nbytes);
    if (!vertm)
        return PHYSICS_SUPPORT_RANGE;
    void *outm = gmap(call, call->result, 16);
    if (!outm)
        return PHYSICS_SUPPORT_RANGE;

    if (n == 1)
        return emit(call, base, 0u, (const uint8_t *)vertm, n, outm, 0);

    const uint8_t *V = (const uint8_t *)vertm;
    float dx = ffrom(load_u32(dirm));
    float dy = ffrom(load_u32((const uint8_t *)dirm + 4));
    float dz = ffrom(load_u32((const uint8_t *)dirm + 8));
    int dfast = bits_fast(fbits(dx)) && bits_fast(fbits(dy)) && bits_fast(fbits(dz));
    int fz = call->flush_to_zero != 0;
    int hit = 0;

    float pad = 0.f;
    uint32_t inc[4], off[4];
    int need_pad = (n & 3u) == 2u;
    int need_round = n >= 5u;
    if (need_pad) {
        void *padm = gmap_at(call, call->tables.padding_block, 48, 8);
        if (!padm)
            return PHYSICS_SUPPORT_RANGE;
        pad = ffrom(load_u32(padm));
        if (fz)
            pad = flush_sub(pad);
    }
    if (need_round) {
        void *rb = gmap_at(call, call->tables.round_block, 64, 32);
        if (!rb)
            return PHYSICS_SUPPORT_RANGE;
        memcpy(inc, rb, 16);
        memcpy(off, (const uint8_t *)rb + 16, 16);
    }

    if (n == 3u) {
        float p0, p1, p2;
        project(dx, dy, dz, dfast, V, fz, fz, &hit, &p0);
        project(dx, dy, dz, dfast, V + 12, fz, fz, &hit, &p1);
        project(dx, dy, dz, dfast, V + 24, fz, fz, &hit, &p2);
        int mask;
        if (p0 != p0 || p1 != p1 || p2 != p2) {
            mask = 0;
        } else {
            float m01 = (p0 >= p1) ? p0 : p1;
            float maximum = (p2 >= m01) ? p2 : m01;
            mask = (p0 >= maximum) + 2 * (p1 >= maximum) + 4 * (p2 >= maximum);
        }
        uint32_t lab = (uint32_t)(int32_t)call->tables.three_way[mask];
        return emit(call, base, lab, V, n, outm, hit);
    }

    float score[4];
    uint32_t label[4];
    uint32_t start;
    uint32_t rem = n & 3u;

    if (rem == 1u) {
        float s;
        project(dx, dy, dz, dfast, V, fz, fz, &hit, &s);
        score[0] = score[1] = score[2] = score[3] = s;
        label[0] = label[1] = label[2] = label[3] = 0u;
        start = 1u;
    } else if (rem == 2u) {
        project(dx, dy, dz, dfast, V, fz, fz, &hit, &score[0]);
        project(dx, dy, dz, dfast, V + 12, fz, fz, &hit, &score[1]);
        score[2] = score[3] = pad;
        label[0] = call->tables.first_label[0];
        label[1] = call->tables.first_label[1];
        label[2] = call->tables.first_label[2];
        label[3] = call->tables.first_label[3];
        start = 2u;
    } else {
        uint32_t k;
        for (k = 0; k < 4u; k++) {
            project(dx, dy, dz, dfast, V + (size_t)k * 12u, fz, fz, &hit, &score[k]);
            label[k] = call->tables.first_label[k];
        }
        start = (rem == 0u) ? 4u : 3u;
    }

    if (need_round) {
        uint32_t g;
        for (g = 0;; g++) {
            uint32_t first = start + (g << 2);
            if (first >= n)
                break;
            const uint8_t *p = V + (size_t)first * 12u;
            uint32_t k;
#if defined(__GNUC__) && !defined(__AVX2__)
#pragma GCC unroll 4
#endif
            for (k = 0; k < 4u; k++) {
                float s;
                uint32_t prop = start + off[k] + g * inc[k];
                project(dx, dy, dz, dfast, p + (size_t)k * 12u, fz, fz, &hit, &s);
                consider(&score[k], &label[k], s, prop);
            }
        }
    }

    float s01, s23, sf;
    uint32_t l01, l23, lf;
    fold(score[0], label[0], score[1], label[1], &s01, &l01);
    fold(score[2], label[2], score[3], label[3], &s23, &l23);
    fold(s01, l01, s23, l23, &sf, &lf);
    (void)sf;
    return emit(call, base, lf, V, n, outm, hit);
}
