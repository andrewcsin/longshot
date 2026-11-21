/* Native kernel for the bone loop of f_81ce6500, Mesh Bone Deform (see cloth_bones.h: what a bone computes, the ways R, W
   and A).

   The loop as the image has it (0x81ce666c..0x81ce684c; operand order as written; "2s" operations write lanes 0-1 and
   zero the upper 64 bits):
     ldrh w16, [x14], #4 (the pair's triangle offset); x16 += x12; q17 = [x10+0x20] (R2); w17 = [x16], q4 = P0;
     w17 = [x16+2], w16 = [x16+4]; q5 = P1, q6 = P2;
     v3 = v4 + v5; v3 = v3 + v6; v3 = v3 * v0; v4 = v4 - v3 (e0); v6 = ext(v4, #4); v5 = v5 - v3 (e1); v7 = ext(v5, #4);
     v3.s[3] = v2.s[0]; v6.d[1] = v4.d[0]; v7.d[1] = v5.d[0]; v7 = v4 * v7; v6 = v5 * v6; v4.s[3] = 0; v5.s[3] = 0;
     v7 = v7 - v6 (cr); v6 = ext(v7, #4); v18 = v4 * v17[0]; v6.d[1] = v7.d[0]; q7 = [x10] (R0); v16 = v4 * v7[0];
     v19 = v5 * v7[1]; v6.s[3] = 0 (n); v16 += v19; v19 = v5 * v17[1]; v18 += v19; v19 = v6 * v7[2]; v7 = v3 * v7[3];
     v16 += v19; v19 = v6 * v17[2]; v18 += v19; v16 = v7 + v16 (A); v7 = v3 * v17[3]; v17 = ext(v16, #4);
     v7 = v7 + v18 (B); v19 = ext(v7, #4); v17.d[1] = v16.d[0]; v19.d[1] = v7.d[0]; v17 = v7 * v17; v16 = v16 * v19;
     v21 = v17 - v16 (Q); v17 = v21; v20 = ext(v21, #4); v17.s[1] = 0; v16 = v20; v16.d[1] = v17.d[0] (c2);
     v17 = v7 * v7; v18.2s = dup v17[2]; v17.2s = faddp(v17, v17); v17.2s = v17 + v18 (L1); s18 = w13;
     v22.2s = frsqrte(v17); fcmp s17, s18; v23.2s = v22 * v22; v17.2s = frsqrts(v17, v23); v17.2s = v22 * v17;
     d17 = ls ? d1 : d17 (rs1);
     v22 = v16 * v16; v23.2s = dup v22[2]; v22.2s = faddp(v22, v22); v22.2s = v23 + v22 (L2); fcmp s22, s18; d18 = 0;
     b.ls 0x81ce679c; v18.2s = frsqrte(v22); v23.2s = v18 * v18; v22.2s = frsqrts(v22, v23); v18.2s = v18 * v22 (rs2);
     0x81ce679c: v21.8b = ext(v20.8b, v21.8b, #4); v19 = v19 * v16; v21.d[1] = v20.d[0]; v20 = v7 * v21; v20 = v19 - v20;
     v19 = ext(v20, #4); v20.s[1] = 0; v19.d[1] = v20.d[0] (c3); v20 = v19 * v19; v21.2s = dup v20[2];
     v20.2s = faddp(v20, v20); v20.2s = v21 + v20 (L3); s21 = w13; fcmp s20, s21; b.ls 0x81ce6854 (d20 = 0, then on at
     0x81ce67e8); v21.2s = frsqrte(v20); v22.2s = v21 * v21; v20.2s = frsqrts(v20, v22); v20.2s = v21 * v20 (rs3);
     0x81ce67e8: q21 = [x10+0x30] (R3); subs w8, w8, #1; x10 += 0x40; v17.d[1] = v17.d[0]; w15 = [x15-2] (the pair's
     output offset); x15 += x11; v18.d[1] = v18.d[0]; v20.d[1] = v20.d[0]; v4 = v4 * v21[0]; v5 = v5 * v21[1];
     v6 = v6 * v21[2]; v3 = v3 * v21[3]; v4 += v5; v5 = v16 * v18; v4 += v6; v6 = v19 * v20; v3 = v3 + v4; v4 = v7 * v17;
     stp q6, q5, [x15]; str wzr, [x15, #0xc]; str wzr, [x15, #0x1c]; v3.s[3] = v2.s[0]; stp q4, q3, [x15, #0x20];
     str wzr, [x15, #0x2c]; x15 = x14; b.ne
   The registers the loop leaves (its last bone's): v3 = (tr.xyz, T), v4 = B * rs1, v5 = c2 * rs2, v6 = c3 * rs3, v7 = B,
   v16 = c2, v17 = rs1 x4, v18 = rs2 x4, v19 = c3, v20 = rs3 x4, v21 = R3; v22 = (F2, F2, 0, 0) and v23 = (S2, S2, 0, 0)
   when L2 > K, else (L2, L2, 0, 0) and (CC2, CC2, 0, 0); then v22 = (S3, S3, 0, 0) when L3 > K (E the estimate, S = E * E,
   F the step); x16 / x17 the last triangle's third / second index (the hook: the rest). */
#include "cloth_bones.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
constexpr uint32_t K7F = 0x007fffffu;   /* w13 */

/* ---- the Arm's FRSQRTE, FRSQRTS and FCMP (ls) for any operand (DN, AH clear; round to nearest; FZ either way) ---- */
/* FPRSqrtEstimate: FPUnpack (under FZ a subnormal is a zero of its sign, IDC); a NaN: FPProcessNaN (a signalling one quieted,
   IOC); a zero: an infinity of its sign, DZC; negative: the default NaN, IOC; +infinity: +0; otherwise the estimate of the
   value scaled into [0.25, 1) (a subnormal normalised first, its exponent going below zero), the result's exponent
   (380 - exp) DIV 2 and the eight bits of RecipSqrtEstimate (cloth_common.hpp's table, which is that function's) */
inline uint32_t arm_frsqrte(uint32_t a, uint32_t fz, uint32_t &fl) {
    using namespace cw;
    flush_in(a, fz, fl);
    const uint32_t m = a & 0x7fffffffu;
    if (m > 0x7f800000u) {
        if (!(a & 0x00400000u)) fl |= IOC, a |= 0x00400000u;
        return a;
    }
    if (!m) return fl |= DZC, (a & 0x80000000u) | 0x7f800000u;
    if (a & 0x80000000u) return fl |= IOC, DEFAULT_NAN;
    if (m == 0x7f800000u) return 0u;
    int32_t exp = (int32_t)(a >> 23);
    uint64_t frac = (uint64_t)(a & 0x7fffffu) << 29;   /* fraction<51:0> */
    if (exp == 0) {
        while (!((frac >> 51) & 1u)) frac <<= 1, exp--;
        frac = (frac << 1) & ((UINT64_C(1) << 52) - 1);
    }
    const uint32_t idx = ((uint32_t)exp & 1u) << 8 | ((uint32_t)(frac >> 44) & 0xffu);   /* (exp<0>: two's complement) */
    const uint32_t rexp = (uint32_t)((380 - exp) / 2);                               /* (380 - exp > 0: DIV) */
    return (rexp & 0xffu) << 23 | (uint32_t)RSQ.t[idx] << 15;
}
/* FPRSqrtStepFused: op1 negated first (FPNeg: a NaN's sign too), both FPUnpack'ed (FZ: IDC), FPProcessNaNs (signalling first,
   op1 first, quieted with IOC; else a quiet one, op1 first); inf * 0 either way: 1.5; an infinity: one of sign1 XOR sign2;
   else (3 + v1 * v2) / 2 rounded once (an exact zero: +0). v1 * v2 is exact in binary64 (48 bits), and so is its half;
   1.5 + h is rounded to binary64 by round-to-odd (the sum and its TwoSum error: an inexact sum takes the odd one of its two
   neighbours), which rounds to binary32 correctly (53 >= 24 + 2), overflow included (OFC). The result is never tiny: a
   nonzero 3 + v1 v2 is a multiple of 2^(e1 + e2) with integer mantissas M1 M2 < 2^48 and |v1 v2| near 3, so at least
   2^-47 (no UFC). */
inline uint32_t arm_frsqrts(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    using namespace cw;
    a ^= 0x80000000u;
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    if (ma > 0x7f800000u || mb > 0x7f800000u) return nans(a, b, fl);
    const bool ia = ma == 0x7f800000u, ib = mb == 0x7f800000u;
    if ((ia && !mb) || (!ma && ib)) return 0x3fc00000u;
    if (ia || ib) return ((a ^ b) & 0x80000000u) | 0x7f800000u;
    if (!ma || !mb) return 0x3fc00000u;
    const double h = (double)f32(a) * (double)f32(b) * 0.5;
    const double s = 1.5 + h;
    if (s == 0.0) return 0u;
    const double bb = s - 1.5, err = (1.5 - (s - bb)) + (h - bb);
    double so = s;
    if (err != 0.0) {
        uint64_t u;
        memcpy(&u, &s, 8);
        if (!(u & 1u)) {
            u += ((s > 0.0) == (err > 0.0)) ? 1 : (uint64_t)-1;
            memcpy(&so, &u, 8);
        }
    }
    const uint32_t r = u32((float)so);
    if ((r & 0x7fffffffu) == 0x7f800000u) fl |= OFC;
    return r;
}
/* FCMP s, s (FPCompare, quiet): both flushed under FZ (IDC); a signalling NaN raises IOC; unordered: C = 1, Z = 0, not ls;
   else ls = a <= b */
inline bool arm_fcmp_ls(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    using namespace cw;
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    const bool na = (a & 0x7fffffffu) > 0x7f800000u, nb = (b & 0x7fffffffu) > 0x7f800000u;
    if (na || nb) {
        if ((na && !(a & 0x00400000u)) || (nb && !(b & 0x00400000u))) fl |= IOC;
        return false;
    }
    return f32(a) <= f32(b);
}

/* zero, or a normal above 2^-126 in magnitude and finite (R's class) */
inline bool n_class(uint32_t u) { const uint32_t a = u & 0x7fffffffu; return a == 0 || a - 0x00800001u < 0x7effffffu; }

/* the estimate chain of L: E = FRSQRTE(L), S = E * E, F = FRSQRTS(L, S), G = E * F, the Arm's bits and flags. A positive
   normal L whose S, F, G are in R's class: cloth_common.hpp's forms (the table; FRSQRTS rounded once from binary64 when
   L*S is in [1/8, 8]: 3 - L*S is then exact in binary64, |3 - L*S| <= 5 and L*S a multiple of 2^-50), no flag but IXC;
   otherwise the Arm's operations */
struct Chain { uint32_t e, s, f, g; };
inline void chain(uint32_t L, uint32_t fz, uint32_t &fl, Chain &c) {
    if (L - 0x00800000u < 0x7f000000u) {
        const uint32_t e = frsqrte_bits(L);
        const float ef = bf(e), sf = ef * ef;
        if (n_class(fb(sf))) {
            const double le = (double)bf(L) * (double)sf;
            if (le >= 0.125 && le <= 8.0) {
#if KC_FRSQRTS_FMA
                const float f = __builtin_fmaf(-bf(L), sf, 3.0f) * 0.5f;
#else
                const float f = (float)(3.0 - le) * 0.5f;
#endif
                const float g = ef * f;
                if (n_class(fb(f)) && n_class(fb(g))) {
                    c.e = e, c.s = fb(sf), c.f = fb(f), c.g = fb(g);
                    return;
                }
            }
        }
    }
    c.e = arm_frsqrte(L, fz, fl);
    c.s = cw::arm_mul(c.e, c.e, fz, fl);
    c.f = arm_frsqrts(L, c.s, fz, fl);
    c.g = cw::arm_mul(c.e, c.f, fz, fl);
}

/* one bone's operands, as the loop reads them */
struct Bin {
    uint32_t p[3][4], r0[4], r2[4], r3[4];
    uint32_t i1, i2, off;
};
inline void read_bone(const ClothBones *b, uint32_t i, Bin &x) {
    const uint8_t *pr = b->pairs + 4 * (size_t)i;
    x.off = ld16(pr);
    const uint8_t *t = b->tri + (ld16(pr + 2) - b->tlo);
    for (int k = 0; k < 3; k++) memcpy(x.p[k], b->pos + 16 * (size_t)(ld16(t + 2 * k) - b->plo), 16);
    x.i1 = ld16(t + 2), x.i2 = ld16(t + 4);
    const uint8_t *r = b->rec + 64 * (size_t)i;
    memcpy(x.r0, r, 16), memcpy(x.r2, r + 32, 16), memcpy(x.r3, r + 48, 16);
}

inline void put4(uint32_t *d, uint32_t a, uint32_t b, uint32_t c, uint32_t e) { d[0] = a, d[1] = b, d[2] = c, d[3] = e; }

/* one bone by the Arm's operations, lane by lane: its store made, its registers into b->v when asked */
void bone_arm(ClothBones *b, uint32_t i, uint32_t &fl, bool keep) {
    using namespace cw;
    const uint32_t fz = b->fz ? 1u : 0u, *C = b->c, T = b->t;
    Bin x;
    read_bone(b, i, x);
    static const int RT[4] = {1, 2, 0, 1};
    uint32_t s01[4], s[4], cen[4], e0[4], e1[4], x7[4], x6[4], cr[4];
    for (int q = 0; q < 4; q++) {
        s01[q] = arm_add(x.p[0][q], x.p[1][q], fz, fl);
        s[q] = arm_add(s01[q], x.p[2][q], fz, fl);
        cen[q] = arm_mul(s[q], C[q], fz, fl);
        e0[q] = arm_sub(x.p[0][q], cen[q], fz, fl);
        e1[q] = arm_sub(x.p[1][q], cen[q], fz, fl);
    }
    for (int q = 0; q < 4; q++) {
        x7[q] = arm_mul(e0[q], e1[RT[q]], fz, fl);
        x6[q] = arm_mul(e1[q], e0[RT[q]], fz, fl);
        cr[q] = arm_sub(x7[q], x6[q], fz, fl);
    }
    uint32_t e0z[4], e1z[4], n[4], v3p[4];
    put4(e0z, e0[0], e0[1], e0[2], 0), put4(e1z, e1[0], e1[1], e1[2], 0), put4(n, cr[1], cr[2], cr[0], 0);
    put4(v3p, cen[0], cen[1], cen[2], T);
    uint32_t A[4], B[4];
    for (int q = 0; q < 4; q++) {
        const uint32_t m18 = arm_mul(e0z[q], x.r2[0], fz, fl), m16 = arm_mul(e0z[q], x.r0[0], fz, fl);
        const uint32_t m19 = arm_mul(e1z[q], x.r0[1], fz, fl);
        const uint32_t a16 = arm_add(m16, m19, fz, fl);
        const uint32_t m19b = arm_mul(e1z[q], x.r2[1], fz, fl);
        const uint32_t a18 = arm_add(m18, m19b, fz, fl);
        const uint32_t m19c = arm_mul(n[q], x.r0[2], fz, fl), m7 = arm_mul(v3p[q], x.r0[3], fz, fl);
        const uint32_t a16b = arm_add(a16, m19c, fz, fl);
        const uint32_t m19d = arm_mul(n[q], x.r2[2], fz, fl);
        const uint32_t a18b = arm_add(a18, m19d, fz, fl);
        A[q] = arm_add(m7, a16b, fz, fl);
        const uint32_t m7b = arm_mul(v3p[q], x.r2[3], fz, fl);
        B[q] = arm_add(m7b, a18b, fz, fl);
    }
    uint32_t Q[4], c2[4], bb[4], cc[4];
    for (int q = 0; q < 4; q++) {
        const uint32_t y17 = arm_mul(B[q], A[RT[q]], fz, fl), y16 = arm_mul(A[q], B[RT[q]], fz, fl);
        Q[q] = arm_sub(y17, y16, fz, fl);
    }
    put4(c2, Q[1], Q[2], Q[0], 0);
    for (int q = 0; q < 4; q++) bb[q] = arm_mul(B[q], B[q], fz, fl);
    const uint32_t L1 = arm_add(arm_add(bb[0], bb[1], fz, fl), bb[2], fz, fl);
    Chain k1;
    chain(L1, fz, fl, k1);
    const uint32_t rs1 = arm_fcmp_ls(L1, K7F, fz, fl) ? 0u : k1.g;
    for (int q = 0; q < 4; q++) cc[q] = arm_mul(c2[q], c2[q], fz, fl);
    const uint32_t L2 = arm_add(cc[2], arm_add(cc[0], cc[1], fz, fl), fz, fl);
    uint32_t rs2 = 0, v22 = L2, v23 = cc[2];
    if (!arm_fcmp_ls(L2, K7F, fz, fl)) {
        Chain k2;
        chain(L2, fz, fl, k2);
        rs2 = k2.g, v22 = k2.f, v23 = k2.s;
    }
    uint32_t r[4], c3[4], dd[4];
    for (int q = 0; q < 4; q++) {
        const uint32_t y19 = arm_mul(B[RT[q]], c2[q], fz, fl), y20 = arm_mul(B[q], c2[RT[q]], fz, fl);
        r[q] = arm_sub(y19, y20, fz, fl);
    }
    put4(c3, r[1], r[2], r[0], 0);
    for (int q = 0; q < 4; q++) dd[q] = arm_mul(c3[q], c3[q], fz, fl);
    const uint32_t L3 = arm_add(dd[2], arm_add(dd[0], dd[1], fz, fl), fz, fl);
    uint32_t rs3 = 0;
    if (!arm_fcmp_ls(L3, K7F, fz, fl)) {
        Chain k3;
        chain(L3, fz, fl, k3);
        rs3 = k3.g, v22 = k3.s;
    }
    uint32_t tr[4], n4[4], n5[4], n6[4];
    for (int q = 0; q < 4; q++) {
        const uint32_t o4 = arm_mul(e0z[q], x.r3[0], fz, fl), o5 = arm_mul(e1z[q], x.r3[1], fz, fl);
        const uint32_t o6 = arm_mul(n[q], x.r3[2], fz, fl), o3 = arm_mul(v3p[q], x.r3[3], fz, fl);
        const uint32_t o4b = arm_add(o4, o5, fz, fl);
        n5[q] = arm_mul(c2[q], rs2, fz, fl);
        const uint32_t o4c = arm_add(o4b, o6, fz, fl);
        n6[q] = arm_mul(c3[q], rs3, fz, fl);
        tr[q] = arm_add(o3, o4c, fz, fl);
        n4[q] = arm_mul(B[q], rs1, fz, fl);
    }
    uint32_t o[16];
    put4(o, n6[0], n6[1], n6[2], 0), put4(o + 4, n5[0], n5[1], n5[2], 0), put4(o + 8, n4[0], n4[1], n4[2], 0);
    put4(o + 12, tr[0], tr[1], tr[2], T);
    memcpy(b->out + (x.off - b->olo), o, 64);
    if (!keep) return;
    b->x16 = x.i2, b->x17 = x.i1;
    put4(b->v[0], tr[0], tr[1], tr[2], T);
    memcpy(b->v[1], n4, 16), memcpy(b->v[2], n5, 16), memcpy(b->v[3], n6, 16), memcpy(b->v[4], B, 16);
    memcpy(b->v[5], c2, 16), put4(b->v[6], rs1, rs1, rs1, rs1), put4(b->v[7], rs2, rs2, rs2, rs2), memcpy(b->v[8], c3, 16);
    put4(b->v[9], rs3, rs3, rs3, rs3), memcpy(b->v[10], x.r3, 16), put4(b->v[11], v22, v22, 0, 0);
    put4(b->v[12], v23, v23, 0, 0);
}
}  // namespace

extern "C" uint32_t cloth_bones_frsqrte(uint32_t a, int fz, uint32_t *fl) { return arm_frsqrte(a, fz ? 1u : 0u, *fl); }
extern "C" uint32_t cloth_bones_frsqrts(uint32_t a, uint32_t b, int fz, uint32_t *fl) { return arm_frsqrts(a, b, fz ? 1u : 0u, *fl); }

extern "C" void cloth_bones_81ce6500_scalar(ClothBones *b) {
    uint32_t fl = 0;
    for (uint32_t i = 0; i < b->n; i++) bone_arm(b, i, fl, i + 1 == b->n);
    b->slow += b->n;
    b->fpsr = fl & ~b->fpsr_in & ~(uint32_t)cw::IXC;
}

#if KC_SIMD
namespace {
/* R's class over values: unsigned max of |bits| (at most 0x7f7fffff) and min of |bits| - 1 (a zero wraps; at least
   0x00800000); and over the operands of products, min of |bits| - 1 at least 0x1fffffff (zero or at least 2^-63: a
   nonzero product of two is at least 2^-126, so none rounds to zero, which the values' check would let through). The
   values' min alone is W's "nothing tiny" under FZ */
struct Nc {
    __m128i mx, mn, pm;
    inline void reset() { mx = _mm_setzero_si128(), mn = pm = _mm_set1_epi32(-1); }
    inline void val(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline void op(__m128 v) {   /* (an operand of a product whose value is checked elsewhere) */
        pm = _mm_min_epu32(pm, _mm_sub_epi32(_mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff)), _mm_set1_epi32(1)));
    }
    inline void vo(__m128 v) {   /* a value that is an operand of a product: its max, and the operands' min (which is the
                                    stricter of the two mins: at least 0x1fffffff implies at least 0x00800000) */
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        pm = _mm_min_epu32(pm, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline void merge012(const Nc &j) {   /* j's lanes 0-2 into this */
        const __m128i ones = _mm_set1_epi32(-1);
        mx = _mm_max_epu32(mx, _mm_blend_epi16(j.mx, _mm_setzero_si128(), 0xc0));
        mn = _mm_min_epu32(mn, _mm_blend_epi16(j.mn, ones, 0xc0)), pm = _mm_min_epu32(pm, _mm_blend_epi16(j.pm, ones, 0xc0));
    }
    inline bool n() const {
        const __m128i hi = _mm_set1_epi32(0x7f7fffff), lo = _mm_set1_epi32(0x00800000), plo = _mm_set1_epi32(0x1fffffff);
        return _mm_movemask_epi8(_mm_and_si128(_mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi),
                                                              _mm_cmpeq_epi32(_mm_max_epu32(mn, lo), mn)),
                                               _mm_cmpeq_epi32(_mm_max_epu32(pm, plo), pm))) == 0xffff;
    }
    inline bool not_tiny() const {   /* (every value: those checked by vo / op are in pm) */
        const __m128i lo = _mm_set1_epi32(0x00800000), m2 = _mm_min_epu32(mn, pm);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(m2, lo), m2)) == 0xffff;
    }
    inline bool n3() const {   /* lane 3 alone */
        return (uint32_t)_mm_extract_epi32(mx, 3) <= 0x7f7fffffu && (uint32_t)_mm_extract_epi32(mn, 3) >= 0x00800000u &&
               (uint32_t)_mm_extract_epi32(pm, 3) >= 0x1fffffffu;
    }
};
inline __m128i odd_nan(__m128 v) {
    const __m128i b = _mm_castps_si128(v), a = _mm_and_si128(b, _mm_set1_epi32(0x7fffffff));
    return _mm_andnot_si128(_mm_cmpeq_epi32(b, _mm_set1_epi32((int)cw::DEFAULT_NAN)), _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000)));
}
inline __m128 rot(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 2, 1)); }
inline __m128 z3(__m128 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
inline __m128 splat_u(uint32_t u) { return _mm_castsi128_ps(_mm_set1_epi32((int)u)); }
template <int Q> inline uint32_t lane_u(__m128 v) { return (uint32_t)_mm_extract_ps(v, Q); }
inline uint32_t canon1(uint32_t u) { return (u & 0x7fffffffu) > 0x7f800000u ? cw::DEFAULT_NAN : u; }

struct Consts {
    __m128 c, t;   /* q0; T in four lanes */
    Nc base;       /* the check with the constants in it (q0 in the junk accumulator: lanes 0-2 merged, lane 3 the junk's) */
    Nc jbase;
    bool w;        /* W's conditions on them: no NaN but the default one, and under FZ nothing tiny */
    bool wfl, fz;
};

/* one bone: 0 when neither R nor W holds (nothing stored, no flag), else its store made (and its registers when asked) */
inline int bone_vec(ClothBones *b, uint32_t i, const Consts &k, uint32_t &flout, bool keep) {
    const uint32_t fz = k.fz ? 1u : 0u;
    const uint8_t *pr = b->pairs + 4 * (size_t)i;
    const uint32_t off = ld16(pr);
    const uint8_t *t = b->tri + (ld16(pr + 2) - b->tlo);
    const uint32_t i0 = ld16(t), i1 = ld16(t + 2), i2 = ld16(t + 4);
    const __m128 P0 = ld4(b->pos + 16 * (size_t)(i0 - b->plo)), P1 = ld4(b->pos + 16 * (size_t)(i1 - b->plo));
    const __m128 P2 = ld4(b->pos + 16 * (size_t)(i2 - b->plo));
    const uint8_t *rp = b->rec + 64 * (size_t)i;
    const __m128 R0 = ld4(rp), R2 = ld4(rp + 32), R3 = ld4(rp + 48);
    Nc m = k.base, jk = k.jbase;
    /* the junk steps into jk: its lanes 0-2 merged into m below, its lane 3 the junk lane's (flags only). Products'
       operands (vo): s * C, e0 * rot(e1), e1 * rot(e0); then e0', e1', n (cr), v3' (cen, T), the records, A, B, c2, c3,
       the three rs */
    const __m128 s01 = _mm_add_ps(P0, P1), s = _mm_add_ps(s01, P2), cen = _mm_mul_ps(s, k.c);
    const __m128 e0 = _mm_sub_ps(P0, cen), e1 = _mm_sub_ps(P1, cen);
    const __m128 x7 = _mm_mul_ps(e0, rot(e1)), x6 = _mm_mul_ps(e1, rot(e0)), cr = _mm_sub_ps(x7, x6);
    jk.val(P0), jk.val(P1), jk.val(P2), jk.val(s01), jk.val(x7), jk.val(x6), jk.vo(s), jk.vo(cen), jk.vo(e0), jk.vo(e1), jk.vo(cr);
    m.merge012(jk);
    m.vo(R0), m.vo(R2), m.vo(R3);
    auto odd_in = [&]() {   /* (W: a NaN read that is not the default one) */
        const __m128i o = _mm_or_si128(_mm_or_si128(odd_nan(z3(P0)), odd_nan(z3(P1))), _mm_or_si128(odd_nan(z3(P2)), odd_nan(R0)));
        return _mm_or_si128(o, _mm_or_si128(odd_nan(R2), odd_nan(R3)));
    };
    const __m128 e0z = z3(e0), e1z = z3(e1), n = z3(rot(cr)), v3p = _mm_blend_ps(cen, k.t, 8);
    const __m128 m18 = _mm_mul_ps(e0z, KC_SPLAT(R2, 0)), m16 = _mm_mul_ps(e0z, KC_SPLAT(R0, 0));
    const __m128 m19 = _mm_mul_ps(e1z, KC_SPLAT(R0, 1)), a16 = _mm_add_ps(m16, m19);
    const __m128 m19b = _mm_mul_ps(e1z, KC_SPLAT(R2, 1)), a18 = _mm_add_ps(m18, m19b);
    const __m128 m19c = _mm_mul_ps(n, KC_SPLAT(R0, 2)), m7 = _mm_mul_ps(v3p, KC_SPLAT(R0, 3));
    const __m128 a16b = _mm_add_ps(a16, m19c), m19d = _mm_mul_ps(n, KC_SPLAT(R2, 2)), a18b = _mm_add_ps(a18, m19d);
    const __m128 A = _mm_add_ps(m7, a16b), m7b = _mm_mul_ps(v3p, KC_SPLAT(R2, 3)), B = _mm_add_ps(m7b, a18b);
    const __m128 y17 = _mm_mul_ps(B, rot(A)), y16 = _mm_mul_ps(A, rot(B)), Q = _mm_sub_ps(y17, y16);
    const __m128 c2 = z3(rot(Q));
    const __m128 bb = _mm_mul_ps(B, B), cc = _mm_mul_ps(c2, c2);
    const __m128 y19 = _mm_mul_ps(rot(B), c2), y20 = _mm_mul_ps(B, rot(c2)), r = _mm_sub_ps(y19, y20);
    const __m128 c3 = z3(rot(r)), dd = _mm_mul_ps(c3, c3);
    m.op(c2), m.op(c3);
    /* the three sums: (BB0 + BB1) + BB2, CC2 + (CC0 + CC1), DD2 + (DD0 + DD1), as lanes 0-2 (the same values either way:
       a sum's operand order shows only in a NaN's choice, and W makes every NaN the default one) */
    __m128 X = bb, Y = cc, Z = dd, W4 = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(X, Y, Z, W4);
    const __m128 h = _mm_add_ps(X, Y), L = _mm_add_ps(h, Z);
    const __m128 mid[20] = {m18, m16, m19, a16, m19b, a18, m19c, m7, a16b, m19d, a18b, m7b, y17, y16, Q, bb, cc, y19, y20, r};
    for (const __m128 &v : mid) m.val(v);
    m.vo(A), m.vo(B);
    m.val(dd), m.val(z3(h)), m.val(z3(L));
    const bool r1 = m.n();
    const bool w1 = !r1 && k.wfl && k.w && (!k.fz || m.not_tiny()) && [&] { const __m128i o = odd_in(); return _mm_testz_si128(o, o); }();
    if (!r1 && !w1) return 0;
    uint32_t fl = 0;
    const uint32_t Lb[3] = {canon1(lane_u<0>(L)), canon1(lane_u<1>(L)), canon1(lane_u<2>(L))};
    Chain k1;
    chain(Lb[0], fz, fl, k1);
    const uint32_t rs1 = arm_fcmp_ls(Lb[0], K7F, fz, fl) ? 0u : k1.g;
    uint32_t rs2 = 0, v22 = Lb[1], v23 = canon1(lane_u<2>(cc));
    if (!arm_fcmp_ls(Lb[1], K7F, fz, fl)) {
        Chain k2;
        chain(Lb[1], fz, fl, k2);
        rs2 = k2.g, v22 = k2.f, v23 = k2.s;
    }
    uint32_t rs3 = 0;
    if (!arm_fcmp_ls(Lb[2], K7F, fz, fl)) {
        Chain k3;
        chain(Lb[2], fz, fl, k3);
        rs3 = k3.g, v22 = k3.s;
    }
    const __m128 o4 = _mm_mul_ps(e0z, KC_SPLAT(R3, 0)), o5 = _mm_mul_ps(e1z, KC_SPLAT(R3, 1));
    const __m128 o6 = _mm_mul_ps(n, KC_SPLAT(R3, 2)), o3 = _mm_mul_ps(v3p, KC_SPLAT(R3, 3));
    const __m128 o4b = _mm_add_ps(o4, o5), n5 = _mm_mul_ps(c2, splat_u(rs2)), o4c = _mm_add_ps(o4b, o6);
    const __m128 n6 = _mm_mul_ps(c3, splat_u(rs3)), tr = _mm_add_ps(o3, o4c), n4 = _mm_mul_ps(B, splat_u(rs1));
    const __m128 fin[9] = {o4, o5, o6, o3, o4b, n5, o4c, n6, tr};
    for (const __m128 &v : fin) m.val(v);
    m.val(n4), m.op(_mm_setr_ps(bf(rs1), bf(rs2), bf(rs3), 0.0f));
    bool canon = false;
    if (!(r1 && m.n())) {
        if (!(k.wfl && k.w && (!k.fz || m.not_tiny()))) return 0;
        const __m128i o = odd_in();
        if (!_mm_testz_si128(o, o)) return 0;
        canon = true;
        b->wway++;
    } else if (!jk.n3() && !k.wfl) {
        /* R with a junk lane out of the class and flags to raise: its eight operations by the Arm's */
        using namespace cw;
        const uint32_t a0 = lane_u<3>(P0), a1 = lane_u<3>(P1), a2 = lane_u<3>(P2), cw3 = b->c[3];
        const uint32_t j3 = arm_mul(arm_add(arm_add(a0, a1, fz, fl), a2, fz, fl), cw3, fz, fl);
        const uint32_t je0 = arm_sub(a0, j3, fz, fl), je1 = arm_sub(a1, j3, fz, fl);
        arm_sub(arm_mul(je0, lane_u<1>(e1), fz, fl), arm_mul(je1, lane_u<1>(e0), fz, fl), fz, fl);
    }
    auto cn = [&](__m128 v) { return canon ? cw::w_canon(v) : v; };
    uint8_t *o = b->out + (off - b->olo);
    st4(o, z3(cn(n6))), st4(o + 16, z3(cn(n5))), st4(o + 32, z3(cn(n4))), st4(o + 48, _mm_blend_ps(cn(tr), k.t, 8));
    flout |= fl;
    if (!keep) return 1;
    b->x16 = i2, b->x17 = i1;
    st4u(b->v[0], _mm_blend_ps(cn(tr), k.t, 8)), st4u(b->v[1], cn(n4)), st4u(b->v[2], cn(n5)), st4u(b->v[3], cn(n6));
    st4u(b->v[4], cn(B)), st4u(b->v[5], cn(c2)), st4u(b->v[6], splat_u(rs1)), st4u(b->v[7], splat_u(rs2));
    st4u(b->v[8], cn(c3)), st4u(b->v[9], splat_u(rs3)), st4u(b->v[10], R3);
    put4(b->v[11], v22, v22, 0, 0), put4(b->v[12], v23, v23, 0, 0);
    return 1;
}
}  // namespace

extern "C" void cloth_bones_81ce6500(ClothBones *b) {
    Consts k;
    k.fz = b->fz != 0;
    k.wfl = (b->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    k.c = ld4u(b->c), k.t = splat_u(b->t);
    k.base.reset(), k.jbase.reset();
    k.jbase.vo(k.c), k.base.vo(k.t);   /* (q0 is an operand of s * C in every lane; T of v3' * R) */
    {   /* W's conditions on the constants (lanes 0-2 of q0, T) */
        const __m128i odd = _mm_or_si128(odd_nan(z3(k.c)), odd_nan(k.t));
        Nc t;
        t.reset(), t.val(z3(k.c)), t.val(k.t);
        k.w = _mm_testz_si128(odd, odd) && (!k.fz || t.not_tiny());
    }
    uint32_t fl = 0;
    for (uint32_t i = 0; i < b->n; i++) {
        const bool keep = i + 1 == b->n;
        if (!bone_vec(b, i, k, fl, keep)) {
            bone_arm(b, i, fl, keep);
            b->slow++;
        }
    }
    b->fpsr = fl & ~b->fpsr_in & ~(uint32_t)cw::IXC;
}
#else
extern "C" void cloth_bones_81ce6500(ClothBones *b) { cloth_bones_81ce6500_scalar(b); }
#endif
