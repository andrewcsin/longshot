#include "hos.h"
#include <immintrin.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Havok Cloth collision + tangential friction and skinning native AVX2/FMA replacements for
 * f_81b8c000 (Capsule, code_hot_0.c), f_81c1a240 (Sphere, code_hot_1.c),
 * and f_81cdff40 (Bone-indexed 3x4 affine transform chain, code_hot_4.c).
 *
 * Collision ABI (f_81b8c000 / f_81c1a240):
 *   x[0]        = shape (col0..col3 @ +32..+80, vel_linear @ +112,
 *                        vel_angular @ +128, shape_local ptr @ +152)
 *   x[1]        = active (indices ptr @ +0, int32 count @ +8)
 *   x[2]        = packed_radii holder (float* @ +0, len = count & ~15)
 *   x[3]        = packed_frictions holder (float* @ +0, len = count & ~15)
 *   x[4]        = cloth (props holder @ +24 -> ptr @ +64, pos @ +32,
 *                        pos_prev @ +48, normals @ +64)
 *   (uint8_t)x[5] = mode (0 = two-sided, 1 = front-face, 2 = back-face)
 *   vreg[0][0]  = float dt (low 32 bits)
 *
 * Skinning ABI (f_81cdff40):
 *   x[0]        = root 4x4 column-major affine matrix (64B)
 *   x[1]        = bones array of 64B 4x4 column-major affine matrices
 *   x[2]        = uint16_t bone index array (count entries)
 *   x[3]        = src array of 64B 4x4 column-major affine matrices (count entries)
 *   (uint32_t)x[4] = count
 *   x[5]        = dst array of 64B 4x4 column-major affine matrices (count entries)
 */

#if defined(__GNUC__) || defined(__clang__)
#define OOT_CLOTH_TARGET_AVX2 __attribute__((target("avx2,fma")))
#else
#define OOT_CLOTH_TARGET_AVX2
#endif

typedef struct {
    const float    *col0;
    const float    *col1;
    const float    *col2;
    const float    *col3;
    const float    *vel_linear;
    const float    *vel_angular;
    const float    *local_a;
    const float    *local_b;
    float           shape_radius;
    float           dt;
    int32_t         count;
    uint8_t         mode;
    const uint16_t *indices;
    const float    *packed_radii;
    const float    *packed_frict;
    const float    *props;
    float          *pos;
    float          *pos_prev;
    const float    *normals;
} ClothArgs;

static int cloth_avx2_enabled(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v >= 0) return v;
#if !(defined(__AVX2__) && defined(__FMA__))
#if defined(__GNUC__) || defined(__clang__)
    if (!(__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma"))) {
        __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
        return 0;
    }
#else
    __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
    return 0;
#endif
#endif
    const char *e = getenv("HOS_OOT_CLOTH_AVX2");
    int enabled = !(e && e[0] == '0' && e[1] == '\0');
    __atomic_store_n(&cached, enabled, __ATOMIC_RELAXED);
    return enabled;
}

static inline uint64_t read_u64(const void *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t read_i32(const void *p) {
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline float read_f32(const void *p) {
    float v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline float clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static inline void xform_pt(const ClothArgs *w, const float *pt, float out[4]) {
    for (int i = 0; i < 4; i++) {
        out[i] = w->col0[i] * pt[0] + w->col1[i] * pt[1] + w->col2[i] * pt[2] + w->col3[i];
    }
}

static inline void cloth_scalar_step(const ClothArgs *w, const float closest[4], float shape_r,
                                     float p_rad, float p_fric, uint16_t idx) {
    float *pos = w->pos + (size_t)idx * 4;
    float *prev = w->pos_prev + (size_t)idx * 4;

    float dx = pos[0] - closest[0];
    float dy = pos[1] - closest[1];
    float dz = pos[2] - closest[2];
    float dw = pos[3] - closest[3];
    float d2 = dx * dx + dy * dy + dz * dz;

    float inv_d = (d2 > 1.17549421e-38f) ? (1.0f / sqrtf(d2)) : 0.0f;
    float d = d2 * inv_d;
    float pen = (d - shape_r) - p_rad;
    if (!(pen < 0.0f)) return;

    float nx = dx * inv_d;
    float ny = dy * inv_d;
    float nz = dz * inv_d;
    float nw = dw * inv_d;

    if (w->mode == 1) {
        const float *pn = w->normals + (size_t)idx * 4;
        float nd = nx * pn[0] + ny * pn[1] + nz * pn[2];
        if (!(nd > 0.0f)) return;
    } else if (w->mode == 2) {
        const float *pn = w->normals + (size_t)idx * 4;
        float nd = nx * pn[0] + ny * pn[1] + nz * pn[2];
        if (!(nd < 0.0f)) return;
    }

    float sx = closest[0] + nx * shape_r;
    float sy = closest[1] + ny * shape_r;
    float sz = closest[2] + nz * shape_r;

    float push = p_rad - (nx * (pos[0] - sx) + ny * (pos[1] - sy) + nz * (pos[2] - sz));
    float px_new = pos[0] + nx * push;
    float py_new = pos[1] + ny * push;
    float pz_new = pos[2] + nz * push;
    float pw_new = pos[3] + nw * push;

    float rx = sx - w->col3[0];
    float ry = sy - w->col3[1];
    float rz = sz - w->col3[2];

    float cx = w->vel_angular[1] * rz - w->vel_angular[2] * ry;
    float cy = w->vel_angular[2] * rx - w->vel_angular[0] * rz;
    float cz = w->vel_angular[0] * ry - w->vel_angular[1] * rx;

    float vx = w->vel_linear[0] + cx;
    float vy = w->vel_linear[1] + cy;
    float vz = w->vel_linear[2] + cz;
    float vw = w->vel_linear[3];

    float rdx = (px_new - prev[0]) - vx * w->dt;
    float rdy = (py_new - prev[1]) - vy * w->dt;
    float rdz = (pz_new - prev[2]) - vz * w->dt;
    float rdw = (pw_new - prev[3]) - vw * w->dt;

    float rdot = nx * rdx + ny * rdy + nz * rdz;
    float tx = rdx - nx * rdot;
    float ty = rdy - ny * rdot;
    float tz = rdz - nz * rdot;
    float tw = rdw - nw * rdot;

    pos[0] = px_new;
    pos[1] = py_new;
    pos[2] = pz_new;
    pos[3] = pw_new;

    prev[0] = prev[0] + tx * p_fric;
    prev[1] = prev[1] + ty * p_fric;
    prev[2] = prev[2] + tz * p_fric;
    prev[3] = prev[3] + tw * p_fric;

    HOS_WRITTEN(pos, 16);
    HOS_WRITTEN(prev, 16);
}

OOT_CLOTH_TARGET_AVX2
static inline void load8_aos_to_soa(const float *base, const uint16_t *idx,
                                    __m256 *X, __m256 *Y, __m256 *Z, __m256 *W) {
    __m256 r0 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(base + (size_t)idx[0] * 4)),
                                     _mm_loadu_ps(base + (size_t)idx[4] * 4), 1);
    __m256 r1 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(base + (size_t)idx[1] * 4)),
                                     _mm_loadu_ps(base + (size_t)idx[5] * 4), 1);
    __m256 r2 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(base + (size_t)idx[2] * 4)),
                                     _mm_loadu_ps(base + (size_t)idx[6] * 4), 1);
    __m256 r3 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(base + (size_t)idx[3] * 4)),
                                     _mm_loadu_ps(base + (size_t)idx[7] * 4), 1);

    __m256 t0 = _mm256_unpacklo_ps(r0, r1);
    __m256 t1 = _mm256_unpackhi_ps(r0, r1);
    __m256 t2 = _mm256_unpacklo_ps(r2, r3);
    __m256 t3 = _mm256_unpackhi_ps(r2, r3);

    *X = _mm256_shuffle_ps(t0, t2, 0x44);
    *Y = _mm256_shuffle_ps(t0, t2, 0xEE);
    *Z = _mm256_shuffle_ps(t1, t3, 0x44);
    *W = _mm256_shuffle_ps(t1, t3, 0xEE);
}

OOT_CLOTH_TARGET_AVX2
static inline void store8_soa_to_aos_masked(float *base, const uint16_t *idx, int mask,
                                            __m256 X, __m256 Y, __m256 Z, __m256 W) {
    __m256 t0 = _mm256_unpacklo_ps(X, Y);
    __m256 t1 = _mm256_unpackhi_ps(X, Y);
    __m256 t2 = _mm256_unpacklo_ps(Z, W);
    __m256 t3 = _mm256_unpackhi_ps(Z, W);

    __m256 p04 = _mm256_shuffle_ps(t0, t2, 0x44);
    __m256 p15 = _mm256_shuffle_ps(t0, t2, 0xEE);
    __m256 p26 = _mm256_shuffle_ps(t1, t3, 0x44);
    __m256 p37 = _mm256_shuffle_ps(t1, t3, 0xEE);

    __m128 lanes[8] = {
        _mm256_castps256_ps128(p04), _mm256_castps256_ps128(p15),
        _mm256_castps256_ps128(p26), _mm256_castps256_ps128(p37),
        _mm256_extractf128_ps(p04, 1), _mm256_extractf128_ps(p15, 1),
        _mm256_extractf128_ps(p26, 1), _mm256_extractf128_ps(p37, 1)
    };
    for (int k = 0; k < 8; k++) {
        if ((mask >> k) & 1) {
            float *dst = base + (size_t)idx[k] * 4;
            _mm_storeu_ps(dst, lanes[k]);
            HOS_WRITTEN(dst, 16);
        }
    }
}

OOT_CLOTH_TARGET_AVX2
static void avx2_cloth_common(const ClothArgs *w, int is_capsule,
                              const float wa[4], const float ab[4], float inv_len2, float shape_r) {
    int32_t simd_end = w->count & ~15;
    const __m256 v_zero = _mm256_setzero_ps();
    const __m256 v_one = _mm256_set1_ps(1.0f);
    const __m256 v_eps = _mm256_set1_ps(1.17549421e-38f);
    const __m256 v_sr = _mm256_set1_ps(shape_r);
    const __m256 v_dt = _mm256_set1_ps(w->dt);

    const __m256 v_wax = _mm256_set1_ps(wa[0]);
    const __m256 v_way = _mm256_set1_ps(wa[1]);
    const __m256 v_waz = _mm256_set1_ps(wa[2]);
    const __m256 v_waw = _mm256_set1_ps(wa[3]);

    const __m256 v_abx = _mm256_set1_ps(ab[0]);
    const __m256 v_aby = _mm256_set1_ps(ab[1]);
    const __m256 v_abz = _mm256_set1_ps(ab[2]);
    const __m256 v_abw = _mm256_set1_ps(ab[3]);
    const __m256 v_inv_len2 = _mm256_set1_ps(inv_len2);

    const __m256 v_c3x = _mm256_set1_ps(w->col3[0]);
    const __m256 v_c3y = _mm256_set1_ps(w->col3[1]);
    const __m256 v_c3z = _mm256_set1_ps(w->col3[2]);

    const __m256 v_vlx = _mm256_set1_ps(w->vel_linear[0]);
    const __m256 v_vly = _mm256_set1_ps(w->vel_linear[1]);
    const __m256 v_vlz = _mm256_set1_ps(w->vel_linear[2]);
    const __m256 v_vlw = _mm256_set1_ps(w->vel_linear[3]);

    const __m256 v_vax = _mm256_set1_ps(w->vel_angular[0]);
    const __m256 v_vay = _mm256_set1_ps(w->vel_angular[1]);
    const __m256 v_vaz = _mm256_set1_ps(w->vel_angular[2]);

    for (int32_t i = 0; i < simd_end; i += 8) {
        const uint16_t *idx = w->indices + i;
        __m256 px, py, pz, pw;
        load8_aos_to_soa(w->pos, idx, &px, &py, &pz, &pw);

        __m256 cx = v_wax, cy = v_way, cz = v_waz, cw = v_waw;
        if (is_capsule) {
            __m256 dp = _mm256_mul_ps(v_abx, _mm256_sub_ps(px, v_wax));
            dp = _mm256_fmadd_ps(v_aby, _mm256_sub_ps(py, v_way), dp);
            dp = _mm256_fmadd_ps(v_abz, _mm256_sub_ps(pz, v_waz), dp);
            __m256 t = _mm256_mul_ps(dp, v_inv_len2);
            t = _mm256_min_ps(_mm256_max_ps(t, v_zero), v_one);
            cx = _mm256_fmadd_ps(v_abx, t, v_wax);
            cy = _mm256_fmadd_ps(v_aby, t, v_way);
            cz = _mm256_fmadd_ps(v_abz, t, v_waz);
            cw = _mm256_fmadd_ps(v_abw, t, v_waw);
        }

        __m256 dx = _mm256_sub_ps(px, cx);
        __m256 dy = _mm256_sub_ps(py, cy);
        __m256 dz = _mm256_sub_ps(pz, cz);
        __m256 dw = _mm256_sub_ps(pw, cw);

        __m256 d2 = _mm256_fmadd_ps(dz, dz, _mm256_fmadd_ps(dy, dy, _mm256_mul_ps(dx, dx)));
        __m256 nz_mask = _mm256_cmp_ps(d2, v_eps, _CMP_GT_OQ);
        __m256 inv_d = _mm256_and_ps(nz_mask, _mm256_div_ps(v_one, _mm256_sqrt_ps(_mm256_max_ps(d2, v_eps))));
        __m256 d = _mm256_mul_ps(d2, inv_d);

        __m256 prad = _mm256_loadu_ps(w->packed_radii + i);
        __m256 pen = _mm256_sub_ps(_mm256_sub_ps(d, v_sr), prad);

        __m256 hit = _mm256_cmp_ps(pen, v_zero, _CMP_LT_OQ);
        int mask = _mm256_movemask_ps(hit);
        if (!mask) continue;

        __m256 nx = _mm256_mul_ps(dx, inv_d);
        __m256 ny = _mm256_mul_ps(dy, inv_d);
        __m256 nz = _mm256_mul_ps(dz, inv_d);
        __m256 nw = _mm256_mul_ps(dw, inv_d);

        if (w->mode != 0) {
            __m256 pnx, pny, pnz, pnw;
            load8_aos_to_soa(w->normals, idx, &pnx, &pny, &pnz, &pnw);
            __m256 nd = _mm256_fmadd_ps(nz, pnz, _mm256_fmadd_ps(ny, pny, _mm256_mul_ps(nx, pnx)));
            __m256 side = (w->mode == 1)
                ? _mm256_cmp_ps(nd, v_zero, _CMP_GT_OQ)
                : _mm256_cmp_ps(nd, v_zero, _CMP_LT_OQ);
            hit = _mm256_and_ps(hit, side);
            mask = _mm256_movemask_ps(hit);
            if (!mask) continue;
        }

        __m256 sx = _mm256_fmadd_ps(nx, v_sr, cx);
        __m256 sy = _mm256_fmadd_ps(ny, v_sr, cy);
        __m256 sz = _mm256_fmadd_ps(nz, v_sr, cz);

        __m256 sdot = _mm256_fmadd_ps(nz, _mm256_sub_ps(pz, sz),
                       _mm256_fmadd_ps(ny, _mm256_sub_ps(py, sy),
                       _mm256_mul_ps(nx, _mm256_sub_ps(px, sx))));
        __m256 push = _mm256_sub_ps(prad, sdot);

        __m256 px_new = _mm256_fmadd_ps(nx, push, px);
        __m256 py_new = _mm256_fmadd_ps(ny, push, py);
        __m256 pz_new = _mm256_fmadd_ps(nz, push, pz);
        __m256 pw_new = _mm256_fmadd_ps(nw, push, pw);

        __m256 rx = _mm256_sub_ps(sx, v_c3x);
        __m256 ry = _mm256_sub_ps(sy, v_c3y);
        __m256 rz = _mm256_sub_ps(sz, v_c3z);

        __m256 vx = _mm256_fmadd_ps(v_vay, rz, _mm256_fnmadd_ps(v_vaz, ry, v_vlx));
        __m256 vy = _mm256_fmadd_ps(v_vaz, rx, _mm256_fnmadd_ps(v_vax, rz, v_vly));
        __m256 vz = _mm256_fmadd_ps(v_vax, ry, _mm256_fnmadd_ps(v_vay, rx, v_vlz));
        __m256 vw = v_vlw;

        __m256 ox, oy, oz, ow;
        load8_aos_to_soa(w->pos_prev, idx, &ox, &oy, &oz, &ow);

        __m256 rdx = _mm256_fnmadd_ps(vx, v_dt, _mm256_sub_ps(px_new, ox));
        __m256 rdy = _mm256_fnmadd_ps(vy, v_dt, _mm256_sub_ps(py_new, oy));
        __m256 rdz = _mm256_fnmadd_ps(vz, v_dt, _mm256_sub_ps(pz_new, oz));
        __m256 rdw = _mm256_fnmadd_ps(vw, v_dt, _mm256_sub_ps(pw_new, ow));

        __m256 rdot = _mm256_fmadd_ps(nz, rdz, _mm256_fmadd_ps(ny, rdy, _mm256_mul_ps(nx, rdx)));
        __m256 tx = _mm256_fnmadd_ps(nx, rdot, rdx);
        __m256 ty = _mm256_fnmadd_ps(ny, rdot, rdy);
        __m256 tz = _mm256_fnmadd_ps(nz, rdot, rdz);
        __m256 tw = _mm256_fnmadd_ps(nw, rdot, rdw);

        __m256 pfric = _mm256_loadu_ps(w->packed_frict + i);
        __m256 ox_new = _mm256_fmadd_ps(tx, pfric, ox);
        __m256 oy_new = _mm256_fmadd_ps(ty, pfric, oy);
        __m256 oz_new = _mm256_fmadd_ps(tz, pfric, oz);
        __m256 ow_new = _mm256_fmadd_ps(tw, pfric, ow);

        store8_soa_to_aos_masked(w->pos, idx, mask, px_new, py_new, pz_new, pw_new);
        store8_soa_to_aos_masked(w->pos_prev, idx, mask, ox_new, oy_new, oz_new, ow_new);
    }

    for (int32_t i = simd_end; i < w->count; i++) {
        uint16_t idx = w->indices[i];
        const float *pr = w->props + (size_t)idx * 4;
        float closest[4] = { wa[0], wa[1], wa[2], wa[3] };
        if (is_capsule) {
            const float *pos = w->pos + (size_t)idx * 4;
            float dot_p = ab[0] * (pos[0] - wa[0]) + ab[1] * (pos[1] - wa[1]) + ab[2] * (pos[2] - wa[2]);
            float t = clamp01(dot_p * inv_len2);
            closest[0] += ab[0] * t;
            closest[1] += ab[1] * t;
            closest[2] += ab[2] * t;
            closest[3] += ab[3] * t;
        }
        cloth_scalar_step(w, closest, shape_r, pr[2], pr[3], idx);
    }
}

static int cloth_extract_args(Ctx *c, int is_capsule, ClothArgs *out) {
    if (!c) return 0;
    uint8_t mode = (uint8_t)c->x[5];
    if (mode > 2) return 0;

    const uint8_t *active = (const uint8_t *)hos_guest_range(c->x[1], 12);
    if (!active) return 0;

    int32_t count = read_i32(active + 8);
    out->count = count;
    out->mode = mode;
    if (count <= 0) return 1;

    const uint8_t *shape = (const uint8_t *)hos_guest_range(c->x[0], 160);
    if (!shape) return -1;

    uint64_t shape_local_va = read_u64(shape + 152);
    const uint8_t *shape_local = (const uint8_t *)hos_guest_range(shape_local_va, is_capsule ? 84u : 48u);
    if (!shape_local) return -1;

    uint64_t indices_va = read_u64(active + 0);
    const uint16_t *indices = (const uint16_t *)hos_guest_range(indices_va, (uint64_t)count * 2u);
    if (!indices) return -1;

    int32_t simd_end = count & ~15;
    const float *packed_radii = NULL;
    const float *packed_frict = NULL;
    if (simd_end > 0) {
        const uint8_t *rh = (const uint8_t *)hos_guest_range(c->x[2], 8);
        const uint8_t *fh = (const uint8_t *)hos_guest_range(c->x[3], 8);
        if (!rh || !fh) return -1;
        packed_radii = (const float *)hos_guest_range(read_u64(rh), (uint64_t)simd_end * 4u);
        packed_frict = (const float *)hos_guest_range(read_u64(fh), (uint64_t)simd_end * 4u);
        if (!packed_radii || !packed_frict) return -1;
    }

    const uint8_t *cloth = (const uint8_t *)hos_guest_range(c->x[4], 72);
    if (!cloth) return -1;

    uint16_t max_idx = 0;
    for (int32_t i = 0; i < count; i++) {
        if (indices[i] > max_idx) max_idx = indices[i];
    }
    uint64_t arr_bytes = ((uint64_t)max_idx + 1u) * 16u;

    float *pos = (float *)hos_guest_range(read_u64(cloth + 32), arr_bytes);
    float *pos_prev = (float *)hos_guest_range(read_u64(cloth + 48), arr_bytes);
    if (!pos || !pos_prev) return -1;

    const float *normals = NULL;
    if (mode != 0) {
        normals = (const float *)hos_guest_range(read_u64(cloth + 64), arr_bytes);
        if (!normals) return -1;
    }

    const float *props = NULL;
    if (simd_end < count) {
        const uint8_t *ph = (const uint8_t *)hos_guest_range(read_u64(cloth + 24), 72);
        if (!ph) return -1;
        props = (const float *)hos_guest_range(read_u64(ph + 64), arr_bytes);
        if (!props) return -1;
    }

    out->col0 = (const float *)(shape + 32);
    out->col1 = (const float *)(shape + 48);
    out->col2 = (const float *)(shape + 64);
    out->col3 = (const float *)(shape + 80);
    out->vel_linear = (const float *)(shape + 112);
    out->vel_angular = (const float *)(shape + 128);
    out->local_a = (const float *)(shape_local + 32);
    out->local_b = is_capsule ? (const float *)(shape_local + 48) : NULL;
    out->shape_radius = is_capsule ? read_f32(shape_local + 80) : out->local_a[3];
    out->dt = read_f32(&c->vreg[0][0]);
    out->indices = indices;
    out->packed_radii = packed_radii;
    out->packed_frict = packed_frict;
    out->props = props;
    out->pos = pos;
    out->pos_prev = pos_prev;
    out->normals = normals;
    return 2;
}

int hos_oot_cloth_capsule(Ctx *c) {
    if (!cloth_avx2_enabled()) return 0;
    ClothArgs w;
    int st = cloth_extract_args(c, 1, &w);
    if (st <= 0) return 0;
    if (st == 1) return 1;

    float wa[4], wb[4];
    xform_pt(&w, w.local_a, wa);
    xform_pt(&w, w.local_b, wb);
    float ab[4] = { wb[0] - wa[0], wb[1] - wa[1], wb[2] - wa[2], wb[3] - wa[3] };
    float len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    float inv_len2 = (len2 > 1.17549421e-38f) ? (1.0f / len2) : 0.0f;
    avx2_cloth_common(&w, 1, wa, ab, inv_len2, w.shape_radius);
    return 1;
}

int hos_oot_cloth_sphere(Ctx *c) {
    if (!cloth_avx2_enabled()) return 0;
    ClothArgs w;
    int st = cloth_extract_args(c, 0, &w);
    if (st <= 0) return 0;
    if (st == 1) return 1;

    float wc[4];
    xform_pt(&w, w.local_a, wc);
    float ab[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    avx2_cloth_common(&w, 0, wc, ab, 0.0f, w.shape_radius);
    return 1;
}

OOT_CLOTH_TARGET_AVX2
static inline __m256 dup_m128(__m128 v) {
    return _mm256_insertf128_ps(_mm256_castps128_ps256(v), v, 1);
}

OOT_CLOTH_TARGET_AVX2
static inline void skin_one_matrix(const float *m, const float *s, float *d,
                                   __m256 b0, __m256 b1, __m256 b2, __m256 b3) {
    __m256 m0 = dup_m128(_mm_loadu_ps(m + 0));
    __m256 m1 = dup_m128(_mm_loadu_ps(m + 4));
    __m256 m2 = dup_m128(_mm_loadu_ps(m + 8));
    __m256 m3 = _mm256_insertf128_ps(_mm256_setzero_ps(), _mm_loadu_ps(m + 12), 1);

    __m256 s01 = _mm256_loadu_ps(s + 0);
    __m256 s23 = _mm256_loadu_ps(s + 8);

    __m256 t01 = _mm256_mul_ps(m0, _mm256_permute_ps(s01, 0x00));
    __m256 t23 = _mm256_fmadd_ps(m0, _mm256_permute_ps(s23, 0x00), m3);
    t01 = _mm256_fmadd_ps(m1, _mm256_permute_ps(s01, 0x55), t01);
    t23 = _mm256_fmadd_ps(m1, _mm256_permute_ps(s23, 0x55), t23);
    t01 = _mm256_fmadd_ps(m2, _mm256_permute_ps(s01, 0xAA), t01);
    t23 = _mm256_fmadd_ps(m2, _mm256_permute_ps(s23, 0xAA), t23);

    __m256 o01 = _mm256_mul_ps(b0, _mm256_permute_ps(t01, 0x00));
    __m256 o23 = _mm256_fmadd_ps(b0, _mm256_permute_ps(t23, 0x00), b3);
    o01 = _mm256_fmadd_ps(b1, _mm256_permute_ps(t01, 0x55), o01);
    o23 = _mm256_fmadd_ps(b1, _mm256_permute_ps(t23, 0x55), o23);
    o01 = _mm256_fmadd_ps(b2, _mm256_permute_ps(t01, 0xAA), o01);
    o23 = _mm256_fmadd_ps(b2, _mm256_permute_ps(t23, 0xAA), o23);

    _mm256_storeu_ps(d + 0, o01);
    _mm256_storeu_ps(d + 8, o23);
}

OOT_CLOTH_TARGET_AVX2
static void avx2_cloth_skin(const float *root, const float *bones,
                            const uint16_t *indices, const float *src,
                            float *dst, uint32_t count) {
    __m256 b0 = dup_m128(_mm_loadu_ps(root + 0));
    __m256 b1 = dup_m128(_mm_loadu_ps(root + 4));
    __m256 b2 = dup_m128(_mm_loadu_ps(root + 8));
    __m256 b3 = _mm256_insertf128_ps(_mm256_setzero_ps(), _mm_loadu_ps(root + 12), 1);

    uint32_t i = 0;
    for (; i + 1 < count; i += 2) {
        skin_one_matrix(bones + (size_t)indices[i] * 16u,
                        src + (size_t)i * 16u, dst + (size_t)i * 16u,
                        b0, b1, b2, b3);
        skin_one_matrix(bones + (size_t)indices[i + 1u] * 16u,
                        src + (size_t)(i + 1u) * 16u, dst + (size_t)(i + 1u) * 16u,
                        b0, b1, b2, b3);
    }
    if (i < count) {
        skin_one_matrix(bones + (size_t)indices[i] * 16u,
                        src + (size_t)i * 16u, dst + (size_t)i * 16u,
                        b0, b1, b2, b3);
    }
}

int hos_oot_cloth_skin(Ctx *c) {
    if (!c || !cloth_avx2_enabled()) return 0;

    uint32_t count = (uint32_t)c->x[4];
    if (count == 0) return 1;
    /* f_81cdff40 extracts chunk count via (w4 >> 4) & 0xFFFF, wrapping above 0xFFFFF */
    if (count >= 0x100000u) return 0;

    const float *root = (const float *)hos_guest_range(c->x[0], 64u);
    const uint16_t *indices = (const uint16_t *)hos_guest_range(c->x[2], (uint64_t)count * 2u);
    const float *src = (const float *)hos_guest_range(c->x[3], (uint64_t)count * 64u);
    float *dst = (float *)hos_guest_range(c->x[5], (uint64_t)count * 64u);
    if (!root || !indices || !src || !dst) return 0;

    uint16_t max_idx = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (indices[i] > max_idx) max_idx = indices[i];
    }
    uint64_t bones_bytes = ((uint64_t)max_idx + 1u) * 64u;
    const float *bones = (const float *)hos_guest_range(c->x[1], bones_bytes);
    if (!bones) return 0;

    uint64_t dst_va = c->x[5], dst_end = dst_va + (uint64_t)count * 64u;
    uint64_t src_va = c->x[3], src_end = src_va + (uint64_t)count * 64u;
    if (dst_va < c->x[0] + 64u && dst_end > c->x[0]) return 0;
    if (dst_va < c->x[2] + (uint64_t)count * 2u && dst_end > c->x[2]) return 0;
    if (dst_va < c->x[1] + bones_bytes && dst_end > c->x[1]) return 0;
    if (dst_va != src_va && dst_va < src_end && dst_end > src_va) return 0;

    avx2_cloth_skin(root, bones, indices, src, dst, count);
    HOS_WRITTEN(dst, (size_t)count * 64u);
    return 1;
}
