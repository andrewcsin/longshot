"""Test Havok Cloth AVX2/FMA host kernels (host/oot_cloth.c) and oot_patches.py wiring."""

import argparse
import inspect
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

HOS_H = r'''#ifndef HOS_H
#define HOS_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t x[31];
    uint64_t sp;
    uint64_t vreg[32][2];
    uint32_t n, z, c, v;
} Ctx;

extern uint8_t hos_mem[];
#define HOS_SPACE_END 0x01000000ULL
#define GP(a) ((void *)(hos_mem + (uintptr_t)(a)))

static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    return a < HOS_SPACE_END && n <= HOS_SPACE_END - a ? GP(a) : (void *)0;
}

void test_mark_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_mark_written((p), (n))
#endif
'''

FIXTURE_C = r'''#include "hos.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int hos_oot_cloth_capsule(Ctx *c);
extern int hos_oot_cloth_sphere(Ctx *c);
extern int hos_oot_cloth_skin(Ctx *c);

uint8_t hos_mem[HOS_SPACE_END];

typedef struct {
    uint64_t addr;
    size_t   len;
} WriteLog;

static WriteLog g_writes[4096];
static int g_nwrites = 0;

void test_mark_written(const void *p, size_t n) {
    uint64_t off = (uint64_t)((const uint8_t *)p - hos_mem);
    if (g_nwrites < 4096) {
        g_writes[g_nwrites].addr = off;
        g_writes[g_nwrites].len = n;
    }
    g_nwrites++;
}

static uint32_t g_rng = 0x9e3779b9u;
static float frand(float lo, float hi) {
    g_rng = g_rng * 1664525u + 1013904223u;
    float u = (float)(g_rng >> 8) * (1.0f / 16777216.0f);
    return lo + (hi - lo) * u;
}

static void w32(uint64_t a, uint32_t v) { memcpy(hos_mem + a, &v, 4); }
static void w64(uint64_t a, uint64_t v) { memcpy(hos_mem + a, &v, 8); }
static void wf32(uint64_t a, float v) { memcpy(hos_mem + a, &v, 4); }
static float rf32(uint64_t a) { float v; memcpy(&v, hos_mem + a, 4); return v; }

static float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

/* Scalar reference matching code_hot_0.c / code_hot_1.c exact math */
static void ref_cloth(int is_capsule,
                      const float col0[4], const float col1[4], const float col2[4], const float col3[4],
                      const float vl[4], const float va[4],
                      const float la[4], const float lb[4], float shape_r, float dt,
                      int32_t count, uint8_t mode,
                      const uint16_t *indices, const float *packed_r, const float *packed_f,
                      const float *props, float *pos, float *pos_prev, const float *normals,
                      uint8_t *expected_hit) {
    if (count <= 0 || mode > 2) return;
    float wa[4], wb[4];
    for (int k = 0; k < 4; k++) {
        wa[k] = col0[k] * la[0] + col1[k] * la[1] + col2[k] * la[2] + col3[k];
        wb[k] = is_capsule ? (col0[k] * lb[0] + col1[k] * lb[1] + col2[k] * lb[2] + col3[k]) : wa[k];
    }
    float ab[4] = { wb[0] - wa[0], wb[1] - wa[1], wb[2] - wa[2], wb[3] - wa[3] };
    float len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    float inv_len2 = (len2 > 1.17549421e-38f) ? (1.0f / len2) : 0.0f;

    int32_t simd_end = count & ~15;
    for (int32_t i = 0; i < count; i++) {
        uint16_t idx = indices[i];
        float *p = pos + (size_t)idx * 4;
        float *pv = pos_prev + (size_t)idx * 4;
        float prad = (i < simd_end) ? packed_r[i] : props[(size_t)idx * 4 + 2];
        float pfric = (i < simd_end) ? packed_f[i] : props[(size_t)idx * 4 + 3];

        float closest[4] = { wa[0], wa[1], wa[2], wa[3] };
        if (is_capsule) {
            float dp = ab[0] * (p[0] - wa[0]) + ab[1] * (p[1] - wa[1]) + ab[2] * (p[2] - wa[2]);
            float t = clamp01(dp * inv_len2);
            for (int k = 0; k < 4; k++) closest[k] += ab[k] * t;
        }

        float dx = p[0] - closest[0], dy = p[1] - closest[1], dz = p[2] - closest[2], dw = p[3] - closest[3];
        float d2 = dx * dx + dy * dy + dz * dz;
        float inv_d = (d2 > 1.17549421e-38f) ? (1.0f / sqrtf(d2)) : 0.0f;
        float d = d2 * inv_d;
        float pen = (d - shape_r) - prad;
        if (!(pen < 0.0f)) continue;

        float nx = dx * inv_d, ny = dy * inv_d, nz = dz * inv_d, nw = dw * inv_d;
        if (mode == 1) {
            const float *pn = normals + (size_t)idx * 4;
            if (!(nx * pn[0] + ny * pn[1] + nz * pn[2] > 0.0f)) continue;
        } else if (mode == 2) {
            const float *pn = normals + (size_t)idx * 4;
            if (!(nx * pn[0] + ny * pn[1] + nz * pn[2] < 0.0f)) continue;
        }

        expected_hit[idx] = 1;
        float sx = closest[0] + nx * shape_r;
        float sy = closest[1] + ny * shape_r;
        float sz = closest[2] + nz * shape_r;
        float push = prad - (nx * (p[0] - sx) + ny * (p[1] - sy) + nz * (p[2] - sz));
        float pxn = p[0] + nx * push, pyn = p[1] + ny * push, pzn = p[2] + nz * push, pwn = p[3] + nw * push;

        float rx = sx - col3[0], ry = sy - col3[1], rz = sz - col3[2];
        float cx = va[1] * rz - va[2] * ry;
        float cy = va[2] * rx - va[0] * rz;
        float cz = va[0] * ry - va[1] * rx;
        float vx = vl[0] + cx, vy = vl[1] + cy, vz = vl[2] + cz, vw = vl[3];

        float rdx = (pxn - pv[0]) - vx * dt;
        float rdy = (pyn - pv[1]) - vy * dt;
        float rdz = (pzn - pv[2]) - vz * dt;
        float rdw = (pwn - pv[3]) - vw * dt;
        float rdot = nx * rdx + ny * rdy + nz * rdz;

        p[0] = pxn; p[1] = pyn; p[2] = pzn; p[3] = pwn;
        pv[0] += (rdx - nx * rdot) * pfric;
        pv[1] += (rdy - ny * rdot) * pfric;
        pv[2] += (rdz - nz * rdot) * pfric;
        pv[3] += (rdw - nw * rdot) * pfric;
    }
}

/* Guest memory layout inside hos_mem[] */
enum {
    VA_SHAPE        = 0x001000,
    VA_SHAPE_LOCAL  = 0x002000,
    VA_ACTIVE       = 0x003000,
    VA_INDICES      = 0x004000,
    VA_RAD_HOLDER   = 0x005000,
    VA_FRIC_HOLDER  = 0x006000,
    VA_PACKED_RAD   = 0x007000,
    VA_PACKED_FRIC  = 0x008000,
    VA_CLOTH        = 0x009000,
    VA_PROPS_HOLDER = 0x00A000,
    VA_PROPS        = 0x010000,
    VA_POS          = 0x020000,
    VA_POS_PREV     = 0x030000,
    VA_NORMALS      = 0x040000,
    MAX_PARTICLES   = 128
};

static int run_case(int is_capsule, uint8_t mode, int32_t count, uint32_t seed) {
    memset(hos_mem, 0, sizeof(hos_mem));
    g_rng = seed;
    g_nwrites = 0;

    float col0[4] = { 0.8f, 0.6f, 0.0f, 0.0f };
    float col1[4] = { -0.6f, 0.8f, 0.0f, 0.0f };
    float col2[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
    float col3[4] = { 1.25f, -0.5f, 0.75f, 1.0f };
    float vl[4]   = { 0.4f, -0.25f, 0.15f, 0.25f };
    float va[4]   = { 0.3f, -0.7f, 0.5f, 0.0f };
    float la[4]   = { 0.1f, -0.6f, -0.1f, 0.85f };
    float lb[4]   = { -0.1f, 0.6f, 0.2f, 0.0f };
    float cap_r   = 0.75f;
    float shape_r = is_capsule ? cap_r : la[3];
    float dt      = 1.0f / 60.0f;

    for (int k = 0; k < 4; k++) {
        wf32(VA_SHAPE + 32 + k * 4, col0[k]);
        wf32(VA_SHAPE + 48 + k * 4, col1[k]);
        wf32(VA_SHAPE + 64 + k * 4, col2[k]);
        wf32(VA_SHAPE + 80 + k * 4, col3[k]);
        wf32(VA_SHAPE + 112 + k * 4, vl[k]);
        wf32(VA_SHAPE + 128 + k * 4, va[k]);
        wf32(VA_SHAPE_LOCAL + 32 + k * 4, la[k]);
        wf32(VA_SHAPE_LOCAL + 48 + k * 4, lb[k]);
    }
    wf32(VA_SHAPE_LOCAL + 80, cap_r);
    w64(VA_SHAPE + 152, VA_SHAPE_LOCAL);

    w64(VA_ACTIVE + 0, VA_INDICES);
    w32(VA_ACTIVE + 8, (uint32_t)count);

    w64(VA_RAD_HOLDER, VA_PACKED_RAD);
    w64(VA_FRIC_HOLDER, VA_PACKED_FRIC);

    w64(VA_CLOTH + 24, VA_PROPS_HOLDER);
    w64(VA_CLOTH + 32, VA_POS);
    w64(VA_CLOTH + 48, VA_POS_PREV);
    w64(VA_CLOTH + 64, VA_NORMALS);
    w64(VA_PROPS_HOLDER + 64, VA_PROPS);

    uint16_t indices[MAX_PARTICLES];
    float packed_r[MAX_PARTICLES], packed_f[MAX_PARTICLES];
    float props[MAX_PARTICLES * 4], ref_pos[MAX_PARTICLES * 4], ref_prev[MAX_PARTICLES * 4], normals[MAX_PARTICLES * 4];
    uint8_t expected_hit[MAX_PARTICLES];
    memset(expected_hit, 0, sizeof(expected_hit));

    for (int i = 0; i < MAX_PARTICLES; i++) indices[i] = (uint16_t)i;
    for (int i = count - 1; i > 0; i--) {
        int j = (int)frand(0.0f, (float)(i + 1));
        if (j > i) j = i;
        uint16_t t = indices[i]; indices[i] = indices[j]; indices[j] = t;
    }

    for (int i = 0; i < MAX_PARTICLES; i++) {
        float rad = frand(0.05f, 0.25f);
        float fric = frand(0.1f, 0.9f);
        props[i * 4 + 0] = 0.0f; props[i * 4 + 1] = 0.0f;
        props[i * 4 + 2] = rad;  props[i * 4 + 3] = fric;

        float spread = (i & 1) ? 0.45f : 1.65f;
        ref_pos[i * 4 + 0] = col3[0] + frand(-spread, spread);
        ref_pos[i * 4 + 1] = col3[1] + frand(-spread, spread);
        ref_pos[i * 4 + 2] = col3[2] + frand(-spread, spread);
        ref_pos[i * 4 + 3] = 1.0f;

        ref_prev[i * 4 + 0] = ref_pos[i * 4 + 0] + frand(-0.05f, 0.05f);
        ref_prev[i * 4 + 1] = ref_pos[i * 4 + 1] + frand(-0.05f, 0.05f);
        ref_prev[i * 4 + 2] = ref_pos[i * 4 + 2] + frand(-0.05f, 0.05f);
        ref_prev[i * 4 + 3] = 1.0f;

        float nx = frand(-1.0f, 1.0f), ny = frand(-1.0f, 1.0f), nz = frand(-1.0f, 1.0f);
        float inv = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz + 1e-6f);
        normals[i * 4 + 0] = nx * inv; normals[i * 4 + 1] = ny * inv; normals[i * 4 + 2] = nz * inv; normals[i * 4 + 3] = 0.0f;
    }

    for (int i = 0; i < count; i++) {
        uint16_t idx = indices[i];
        memcpy(hos_mem + VA_INDICES + (size_t)i * 2, &idx, 2);
        packed_r[i] = props[idx * 4 + 2];
        packed_f[i] = props[idx * 4 + 3];
        if (i < (count & ~15)) {
            wf32(VA_PACKED_RAD + (size_t)i * 4, packed_r[i]);
            wf32(VA_PACKED_FRIC + (size_t)i * 4, packed_f[i]);
        }
    }
    memcpy(hos_mem + VA_PROPS, props, sizeof(props));
    memcpy(hos_mem + VA_POS, ref_pos, sizeof(ref_pos));
    memcpy(hos_mem + VA_POS_PREV, ref_prev, sizeof(ref_prev));
    memcpy(hos_mem + VA_NORMALS, normals, sizeof(normals));

    ref_cloth(is_capsule, col0, col1, col2, col3, vl, va, la, lb, shape_r, dt,
              count, mode, indices, packed_r, packed_f, props, ref_pos, ref_prev, normals, expected_hit);

    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.x[0] = VA_SHAPE;
    ctx.x[1] = VA_ACTIVE;
    ctx.x[2] = VA_RAD_HOLDER;
    ctx.x[3] = VA_FRIC_HOLDER;
    ctx.x[4] = VA_CLOTH;
    ctx.x[5] = mode;
    memcpy(&ctx.vreg[0][0], &dt, 4);

    int rc = is_capsule ? hos_oot_cloth_capsule(&ctx) : hos_oot_cloth_sphere(&ctx);
    if (rc != 1) {
        printf("FAIL: rc=%d (expected 1) is_cap=%d mode=%u count=%d\n", rc, is_capsule, mode, count);
        return 1;
    }

    float worst = 0.0f;
    for (int i = 0; i < MAX_PARTICLES * 4; i++) {
        float dp = fabsf(rf32(VA_POS + (size_t)i * 4) - ref_pos[i]);
        float do_ = fabsf(rf32(VA_POS_PREV + (size_t)i * 4) - ref_prev[i]);
        if (isnan(dp) || isnan(do_) || dp >= 1e-5f || do_ >= 1e-5f) {
            printf("FAIL: parity is_cap=%d mode=%u count=%d i=%d dp=%g do=%g\n",
                   is_capsule, mode, count, i, dp, do_);
            return 1;
        }
        if (dp > worst) worst = dp;
        if (do_ > worst) worst = do_;
    }

    /* Check exact HOS_WRITTEN marks: 2 marks per colliding particle (pos + pos_prev), 0 for misses */
    int expected_count = 0;
    uint8_t seen_pos[MAX_PARTICLES], seen_prev[MAX_PARTICLES];
    memset(seen_pos, 0, sizeof(seen_pos));
    memset(seen_prev, 0, sizeof(seen_prev));
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (expected_hit[i]) expected_count += 2;
    }
    if (g_nwrites != expected_count) {
        printf("FAIL: HOS_WRITTEN count=%d expected=%d is_cap=%d mode=%u count=%d\n",
               g_nwrites, expected_count, is_capsule, mode, count);
        return 1;
    }
    for (int w = 0; w < g_nwrites; w++) {
        if (g_writes[w].len != 16) {
            printf("FAIL: HOS_WRITTEN len=%zu != 16\n", g_writes[w].len);
            return 1;
        }
        uint64_t a = g_writes[w].addr;
        if (a >= VA_POS && a < VA_POS + MAX_PARTICLES * 16 && ((a - VA_POS) & 15) == 0) {
            uint64_t idx = (a - VA_POS) >> 4;
            if (!expected_hit[idx]) { printf("FAIL: unexpected HOS_WRITTEN pos idx=%llu\n", (unsigned long long)idx); return 1; }
            seen_pos[idx]++;
        } else if (a >= VA_POS_PREV && a < VA_POS_PREV + MAX_PARTICLES * 16 && ((a - VA_POS_PREV) & 15) == 0) {
            uint64_t idx = (a - VA_POS_PREV) >> 4;
            if (!expected_hit[idx]) { printf("FAIL: unexpected HOS_WRITTEN prev idx=%llu\n", (unsigned long long)idx); return 1; }
            seen_prev[idx]++;
        } else {
            printf("FAIL: unexpected HOS_WRITTEN addr=0x%llx\n", (unsigned long long)a);
            return 1;
        }
    }
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (seen_pos[i] != expected_hit[i] || seen_prev[i] != expected_hit[i]) {
            printf("FAIL: HOS_WRITTEN mismatch at idx=%d\n", i);
            return 1;
        }
    }
    (void)worst;
    return 0;
}

/* Scalar reference matching f_81cdff40 exact math: Out[i] = B * (M[idx[i]] * S[i]) */
static void ref_cloth_skin(const float root[16], const float *bones, const uint16_t *indices,
                           const float *src, float *dst, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const float *m = bones + (size_t)indices[i] * 16u;
        const float *s = src + (size_t)i * 16u;
        float *d = dst + (size_t)i * 16u;
        float t[16];
        for (int c = 0; c < 4; c++) {
            const float *sc = s + c * 4;
            float *tc = t + c * 4;
            for (int r = 0; r < 4; r++) {
                float v = m[0 * 4 + r] * sc[0] + m[1 * 4 + r] * sc[1] + m[2 * 4 + r] * sc[2];
                if (c == 3) v += m[3 * 4 + r];
                tc[r] = v;
            }
        }
        for (int c = 0; c < 4; c++) {
            const float *tc = t + c * 4;
            float *dc = d + c * 4;
            for (int r = 0; r < 4; r++) {
                float v = root[0 * 4 + r] * tc[0] + root[1 * 4 + r] * tc[1] + root[2 * 4 + r] * tc[2];
                if (c == 3) v += root[3 * 4 + r];
                dc[r] = v;
            }
        }
    }
}

enum {
    VA_SKIN_ROOT    = 0x050000,
    VA_SKIN_INDICES = 0x051000,
    VA_SKIN_BONES   = 0x060000,
    VA_SKIN_SRC     = 0x070000,
    VA_SKIN_DST     = 0x080000,
    SKIN_MAX_BONES  = 32,
    SKIN_MAX_ITEMS  = 80
};

static int run_skin_case(uint32_t count, uint32_t seed, int in_place) {
    memset(hos_mem, 0, sizeof(hos_mem));
    g_rng = seed;
    g_nwrites = 0;

    float root[16];
    float bones[SKIN_MAX_BONES * 16];
    float src[SKIN_MAX_ITEMS * 16];
    float ref_dst[SKIN_MAX_ITEMS * 16];
    uint16_t indices[SKIN_MAX_ITEMS];

    for (int k = 0; k < 16; k++) {
        root[k] = frand(-2.0f, 2.0f);
        wf32(VA_SKIN_ROOT + (size_t)k * 4u, root[k]);
    }
    for (int k = 0; k < SKIN_MAX_BONES * 16; k++) {
        bones[k] = frand(-2.0f, 2.0f);
        wf32(VA_SKIN_BONES + (size_t)k * 4u, bones[k]);
    }
    for (uint32_t i = 0; i < SKIN_MAX_ITEMS; i++) {
        uint16_t idx = (uint16_t)((i * 7u + seed) % SKIN_MAX_BONES);
        indices[i] = idx;
        if (i < count) memcpy(hos_mem + VA_SKIN_INDICES + (size_t)i * 2u, &idx, 2);
        for (int k = 0; k < 16; k++) {
            src[i * 16 + k] = frand(-2.0f, 2.0f);
            wf32(VA_SKIN_SRC + (size_t)(i * 16 + k) * 4u, src[i * 16 + k]);
        }
    }
    uint64_t dst_va = in_place ? VA_SKIN_SRC : VA_SKIN_DST;
    if (!in_place) {
        /* Sentinel bytes before and after dst to detect out-of-bounds writes */
        memset(hos_mem + VA_SKIN_DST - 64, 0xA5, 64);
        memset(hos_mem + VA_SKIN_DST + (size_t)count * 64u, 0xA5, 64);
    }

    ref_cloth_skin(root, bones, indices, src, ref_dst, count);

    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.x[0] = VA_SKIN_ROOT;
    ctx.x[1] = VA_SKIN_BONES;
    ctx.x[2] = VA_SKIN_INDICES;
    ctx.x[3] = VA_SKIN_SRC;
    ctx.x[4] = count;
    ctx.x[5] = dst_va;

    int rc = hos_oot_cloth_skin(&ctx);
    if (rc != 1) {
        printf("FAIL: skin rc=%d (expected 1) count=%u in_place=%d\n", rc, count, in_place);
        return 1;
    }

    for (uint32_t i = 0; i < count * 16u; i++) {
        float got = rf32(dst_va + (size_t)i * 4u);
        float exp = ref_dst[i];
        float diff = fabsf(got - exp);
        if (isnan(diff) || diff >= 1e-5f) {
            printf("FAIL: skin parity count=%u in_place=%d i=%u got=%g exp=%g diff=%g\n",
                   count, in_place, i, got, exp, diff);
            return 1;
        }
    }

    if (!in_place) {
        for (int b = 0; b < 64; b++) {
            if (hos_mem[VA_SKIN_DST - 64 + b] != 0xA5 ||
                hos_mem[VA_SKIN_DST + (size_t)count * 64u + b] != 0xA5) {
                printf("FAIL: skin OOB write count=%u b=%d\n", count, b);
                return 1;
            }
        }
    }

    if (count == 0) {
        if (g_nwrites != 0) {
            printf("FAIL: skin count=0 HOS_WRITTEN count=%d != 0\n", g_nwrites);
            return 1;
        }
    } else {
        if (g_nwrites != 1 || g_writes[0].addr != dst_va || g_writes[0].len != (size_t)count * 64u) {
            printf("FAIL: skin HOS_WRITTEN count=%d addr=0x%llx len=%zu (expected 1, 0x%llx, %zu)\n",
                   g_nwrites, (unsigned long long)g_writes[0].addr, g_writes[0].len,
                   (unsigned long long)dst_va, (size_t)count * 64u);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *mode_arg = argc > 1 ? argv[1] : "";

    if (strcmp(mode_arg, "off") == 0) {
        Ctx ctx;
        memset(&ctx, 0, sizeof(ctx));
        w32(VA_ACTIVE + 8, 16);
        ctx.x[1] = VA_ACTIVE;
        g_nwrites = 0;
        if (hos_oot_cloth_capsule(&ctx) != 0 || hos_oot_cloth_sphere(&ctx) != 0 || g_nwrites != 0) {
            puts("FAIL: HOS_OOT_CLOTH_AVX2=0 did not fall back");
            return 1;
        }
        Ctx skin_ctx;
        memset(&skin_ctx, 0, sizeof(skin_ctx));
        skin_ctx.x[0] = VA_SKIN_ROOT;
        skin_ctx.x[1] = VA_SKIN_BONES;
        skin_ctx.x[2] = VA_SKIN_INDICES;
        skin_ctx.x[3] = VA_SKIN_SRC;
        skin_ctx.x[4] = 16;
        skin_ctx.x[5] = VA_SKIN_DST;
        if (hos_oot_cloth_skin(&skin_ctx) != 0 || g_nwrites != 0) {
            puts("FAIL: HOS_OOT_CLOTH_AVX2=0 did not fall back for skin");
            return 1;
        }
        puts("PASS: HOS_OOT_CLOTH_AVX2=0 returns 0 immediately for capsule, sphere, and skin");
        return 0;
    }

    const int counts[] = { 0, 1, 7, 16, 65 };
    for (uint8_t m = 0; m <= 2; m++) {
        for (size_t ci = 0; ci < sizeof(counts) / sizeof(counts[0]); ci++) {
            if (run_case(1, m, counts[ci], 1000u + m * 31u + (uint32_t)counts[ci])) return 1;
            if (run_case(0, m, counts[ci], 2000u + m * 31u + (uint32_t)counts[ci])) return 1;
        }
    }
    puts("PASS: host/oot_cloth.c capsule & sphere match scalar reference (<1e-5) across modes 0,1,2 and counts 0,1,7,16,65 with exact HOS_WRITTEN marks");

    const uint32_t skin_counts[] = { 0, 1, 3, 7, 8, 16, 65 };
    for (size_t ci = 0; ci < sizeof(skin_counts) / sizeof(skin_counts[0]); ci++) {
        if (run_skin_case(skin_counts[ci], 3000u + skin_counts[ci], 0)) return 1;
        if (run_skin_case(skin_counts[ci], 4000u + skin_counts[ci], 1)) return 1;
    }
    puts("PASS: host/oot_cloth.c skin matches scalar reference (<1e-5) across counts 0,1,3,7,8,16,65 (out-of-place & in-place) with exact HOS_WRITTEN bounds");

    /* Invalid mode & out-of-range pointer checks */
    Ctx bad;
    memset(&bad, 0, sizeof(bad));
    bad.x[5] = 3;
    if (hos_oot_cloth_capsule(&bad) != 0 || hos_oot_cloth_sphere(&bad) != 0) {
        puts("FAIL: mode > 2 did not return 0");
        return 1;
    }
    bad.x[5] = 0;
    bad.x[1] = HOS_SPACE_END + 64;
    if (hos_oot_cloth_capsule(&bad) != 0 || hos_oot_cloth_sphere(&bad) != 0) {
        puts("FAIL: out-of-range guest pointer did not return 0");
        return 1;
    }

    /* Skin fallback checks: out-of-range pointers, count overflow, partial src/dst overlap */
    memset(hos_mem, 0, sizeof(hos_mem));
    g_nwrites = 0;
    Ctx sbad;
    memset(&sbad, 0, sizeof(sbad));
    sbad.x[0] = VA_SKIN_ROOT; sbad.x[1] = VA_SKIN_BONES; sbad.x[2] = VA_SKIN_INDICES;
    sbad.x[3] = VA_SKIN_SRC;  sbad.x[4] = 4;             sbad.x[5] = VA_SKIN_DST;

    sbad.x[0] = HOS_SPACE_END - 32;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin bad root did not fall back"); return 1; }
    sbad.x[0] = VA_SKIN_ROOT;
    sbad.x[1] = HOS_SPACE_END;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin bad bones did not fall back"); return 1; }
    sbad.x[1] = VA_SKIN_BONES;
    sbad.x[2] = HOS_SPACE_END - 4;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin bad indices did not fall back"); return 1; }
    sbad.x[2] = VA_SKIN_INDICES;
    sbad.x[3] = HOS_SPACE_END - 64;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin bad src did not fall back"); return 1; }
    sbad.x[3] = VA_SKIN_SRC;
    sbad.x[5] = HOS_SPACE_END - 64;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin bad dst did not fall back"); return 1; }
    sbad.x[5] = VA_SKIN_SRC + 64;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin overlapping src/dst did not fall back"); return 1; }
    sbad.x[5] = VA_SKIN_DST;
    sbad.x[4] = 0x100000u;
    if (hos_oot_cloth_skin(&sbad) != 0) { puts("FAIL: skin count >= 0x100000 did not fall back"); return 1; }
    if (g_nwrites != 0) { puts("FAIL: skin fallback performed HOS_WRITTEN"); return 1; }
    puts("PASS: host/oot_cloth.c safely falls back on mode > 2, out-of-range guest pointers, skin overlap, and count overflow");
    return 0;
}
'''

LIFTED = '''#include "a64.h"
void f_80001000(Ctx *A64_NOESC);
void f_80001000(Ctx *__restrict A64_NOESC c) {
    c->x[0] = 0;
}
void f_81b8c000(Ctx *__restrict A64_NOESC c) {
    return;
}
void f_81c1a240(Ctx *__restrict A64_NOESC c) {
    return;
}
void f_81cdff40(Ctx *__restrict A64_NOESC c) {
    return;
}
'''


def test_patches():
    out, found = oot_patches.patch_cloth_kernels(LIFTED)
    assert found == [1, 1, 1], found
    assert out.count(oot_patches.CLOTH_DECL) == 1
    assert out.count("    if (hos_oot_cloth_capsule(c)) return;\n") == 1
    assert out.count("    if (hos_oot_cloth_sphere(c)) return;\n") == 1
    assert out.count("    if (hos_oot_cloth_skin(c)) return;\n") == 1
    assert "void f_80001000(Ctx *__restrict A64_NOESC c) {\n    c->x[0] = 0;" in out
    assert oot_patches.patch_cloth_kernels(out) == (out, [1, 1, 1]), "second run modified output"
    other = (LIFTED.replace("f_81b8c000", "f_81b8c004")
                   .replace("f_81c1a240", "f_81c1a244")
                   .replace("f_81cdff40", "f_81cdff44"))
    assert oot_patches.patch_cloth_kernels(other) == (other, [0, 0, 0]), "unrelated functions modified"
    assert "patch_cloth_kernels(out) if protect_hearts" in inspect.getsource(oot_patches.patch_file), \
        "patch_cloth_kernels must be gated by protect_hearts"
    print("PASS: nx2/oot_patches.py patch_cloth_kernels declares once, hooks capsule/sphere/skin cleanly, and is idempotent")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    a = p.parse_args()

    test_patches()

    if a.cc:
        compilers = [shutil.which(a.cc)]
        if not compilers[0]:
            raise SystemExit("FAIL: compiler %s not found on PATH" % a.cc)
    else:
        compilers = []
        for name in ("gcc", "clang"):
            found_cc = shutil.which(name)
            if found_cc and found_cc not in compilers:
                compilers.append(found_cc)
        if not compilers:
            raise SystemExit("FAIL: no C compiler found on PATH")

    with tempfile.TemporaryDirectory(prefix="oot-cloth-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE_C, encoding="utf-8")
        (tmp / "oot_cloth.c").write_text((ROOT / "host" / "oot_cloth.c").read_text(encoding="utf-8"),
                                         encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        for cc in compilers:
            for extra_flags in ([], ["-mavx2", "-mfma"]):
                subprocess.run(
                    [cc, "-std=gnu11", "-O2", *extra_flags, "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                     str(tmp / "fixture.c"), str(tmp / "oot_cloth.c"), "-lm", "-o", str(exe)],
                    check=True,
                )
                base_env = {k: v for k, v in os.environ.items() if k != "HOS_OOT_CLOTH_AVX2"}
                for arg, extra in (("", {}), ("off", {"HOS_OOT_CLOTH_AVX2": "0"})):
                    r = subprocess.run([str(exe), arg] if arg else [str(exe)],
                                       env=dict(base_env, **extra), capture_output=True, text=True)
                    for line in r.stdout.splitlines():
                        if line.startswith("PASS"):
                            print("[%s %s] %s" % (Path(cc).name, " ".join(extra_flags) or "default", line))
                    if r.returncode:
                        raise SystemExit("FAIL (%s, %s, %s):\n%s%s" % (cc, extra_flags, arg or "avx2", r.stdout, r.stderr))


if __name__ == "__main__":
    main()
