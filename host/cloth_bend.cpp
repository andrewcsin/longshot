/* Native kernels for the game's Havok cloth solver: f_81c7f880, the bending pass (see cloth_bend.h).

   What the game's routine does (main+0x1c5f880, read from its instructions):
   for each of n 32-byte records r (six floats w0..w5 at +0..+0x14, then slots a, d, b, c as u16 at +0x18..+0x1e) it loads
   the slots' 4-float positions A, B, C, D (x1 + 16*slot), the particle floats ia, id, ib, ic (x2 + 16*slot + 4) and the
   scalar k (x5, read every record), and with E1 = A-B, E2 = C-B, E3 = D-B (4 lanes) computes
     N1 = E2*yzxy(E1) - E1*yzxy(E2), N2 = E3*yzxy(E2) - E2*yzxy(E3)   (lanes z, x, y, junk; yzxy(v) = (v.y, v.z, v.x, v.y))
     L1 = (N1y^2 + N1z^2) + N1x^2, r1 = L1 > tiny ? rsqrt(L1) : 0, the same for N2 (L2 = N2x^2 + (N2y^2 + N2z^2), r2)
     M = N1'*r1 + N2'*r2 (N' = (x, y, z, 0)), Lm = (M0^2 + M1^2) + M2^2, rm likewise, Nm = M*rm
     len = (L1*r1)*(L2*r2), Le2 = E2z^2 + (E2x^2 + E2y^2), q = (Le2 exponent bits zero) ? 0 : v1/Le2 (2 lanes)
     t = len*q, u = t*w5, s = (u^2 > v0) ? v2 : w4*k (2 lanes; bit select)
     cv = ((A*w0 + D*w1) + B*w2) + C*w3, cv' = (Nm * t) * w5 + cv
     A += ((w0*s)*ia) * cv', D += cv' * ((s*w1)*id), B += cv' * ((s*w2)*ib), C = cv' * ((s*w3)*ic) + C
   storing A, then D, B, C, each of the last three after reloading its slot (an earlier store of the record may have hit
   it). "rsqrt" is FRSQRTE, x*x, FRSQRTS, x*step: the Arm estimate and one Newton step. "tiny" is 0x007fffff: with FZ
   clear L > tiny means L >= FLT_MIN, with FZ set the constant is flushed (IDC) and it means L > 0. Lanes 0/1 of the
   2-lane values differ only through v0, v1, v2 (the game's v1 is (1, 1), v2 (0, 0)); lanes 2/3 repeat 0/1.

   Exactness. The hook only calls this under RECOMP_FPX_OPEN (RMode nearest, no DN/AHP/FZ16/AFP/traps, FPSR.IXC set).
   A record is done only when every operand of every float operation it executes (every lane, the unused lanes too) is
   zero or of magnitude in R = [2^-63, 2^63) (bits 0x20000000..0x5effffff), checked on the inputs and on every result
   that is used again. Then: a product or quotient of two R values lies in [2^-126, 2^126), normal; a nonzero sum or
   difference of two R values is a multiple of 2^-86 and below 2^64, normal; zeros are exact (a zero operand, or a sum of
   opposites: +0 in both). So no result is tiny, infinite or NaN, IEEE round-to-nearest gives the Arm bits, FZ has nothing
   to flush, and the only flag is IXC (already set). Besides IXC the routine raises, and `fpsr` reports: IDC once a record
   ran with FZ set (the compare with the subnormal constant flushes it), and per record whose Le2 is +0 the FDIV's flags
   (its quotient is not used): DZC for a nonzero v1 lane, IOC for a zero one. v0 is only compared (no NaN, no subnormal
   accepted), v1 and v2 must be in R or zero.
   FRSQRTE: the architecture's 8-bit estimate, exactly (table from the Arm pseudocode's RecipSqrtEstimate, as the lift's
   recomp_fp_estimate; checked against the game's instruction in an Arm emulator on every positive normal float).
   FRSQRTS(L, e) = round((3 - L*e) / 2), fused: computed as (float)(3.0 - (double)L*(double)e) * 0.5f, exact when
   L*e is in [1/8, 8] (the product is exact in binary64 with at most 48 significant bits; 3 - L*e then spans at most 53
   bits, so it is exact too; one rounding to binary32; halving a value >= 2^-50 is exact). L*e is ~1 by the estimate's
   accuracy; outside [1/8, 8] the record is declined. Built with FMA3 (x86-64-v3) it is fmaf(-L, e, 3) * 0.5f instead
   (one rounding of the same exact value; ~7 % faster), see rsq_step; no FMA is required.
   CPUs: the vector kernel needs SSE4.1 (Intel Penryn 2008+, AMD Bulldozer 2011+; the x86-64-v2 level), chosen at
   compile time as Longshot builds for the PC it runs on; without it the scalar kernel runs (any IEEE host with
   FLT_EVAL_METHOD 0).
   The scalar kernel follows the instructions one by one; the SSE4.1 kernel computes the same values (the same operands
   in each IEEE operation; lanes of the 2-lane values paired) and checks them in packed form.
   Lane 3 (w) feeds no other lane (read: the EXT / MOV lane moves before the cross products and the squared lengths drop
   lane 3 (yzxy takes lanes 1, 2, 0, 1; N' has a zero in lane 3), |E2|^2 sums lanes 0-2; the scalars it is multiplied by,
   E1.y, E2.y, E3.y, w0..w3 and the coefficients' lane 1 (lanes 2/3 of the 2-lane values repeat 0/1), come from lanes 0-2,
   and Nm*t*w5's lane 3 is a zero made from lanes 0-2). The class is held on lanes 0-2 and the scalars; where a lane 3
   value leaves it the record is still done, lane 3 as the Arm computes it (cloth_wlane.hpp: the vector's own lane with
   its NaNs made the default NaN where that is proven, else w_lane), its flags reported in `fpsr` unless the guest FPSR has
   them already. */
#include "cloth_bend.h"
#include "cloth_wlane.hpp"
#include <float.h>
#include <string.h>
#if defined(__SSE4_1__)
#include <smmintrin.h>
#define CLOTH_SIMD 1
#else
#define CLOTH_SIMD 0
#endif

#if defined(__FAST_MATH__)
#error "cloth_bend.cpp must not be built with -ffast-math: it relies on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace {

/* ---- FRSQRTE, single precision, positive normal input ------------------------------------------------------------- */
/* index: the exponent's low bit and the fraction's top 8 bits (the Arm pseudocode looks at 7 of them for an odd biased
   exponent). Estimate per the Arm ARM RecipSqrtEstimate: a in units of 1/512 (or 1/256), b the largest with a*b*b < 2^28,
   r = (b + 1) / 2, the result's fraction is r's low 8 bits. */
struct RsqTab {
    uint8_t t[512];
    constexpr RsqTab() : t() {
        for (uint32_t idx = 0; idx < 512; idx++) {
            uint32_t a = 0;
            if (idx >= 256) a = 2 * (128 + ((idx & 0xff) >> 1)) + 1;   /* biased exponent odd: 0.25 <= x < 0.5 */
            else a = 2 * ((256 + idx) | 1);                             /* even: 0.5 <= x < 1 */
            uint32_t lo = 512, hi = 1024;
            while (lo + 1 < hi) {
                const uint32_t mid = (lo + hi) / 2;
                if ((uint64_t)a * mid * mid < (UINT64_C(1) << 28)) lo = mid; else hi = mid;
            }
            t[idx] = (uint8_t)(((lo + 1) / 2) & 255);
        }
    }
};
constexpr RsqTab RSQ{};

inline uint32_t frsqrte_bits(uint32_t u) {
    const uint32_t e = u >> 23, f = u & 0x7fffffu;
    return (((380u - e) >> 1) << 23) | ((uint32_t)RSQ.t[((e & 1u) << 8) | (f >> 15)] << 15);
}

inline uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
inline float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
inline float ld1(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
inline uint32_t ld16(const uint8_t *p) { uint16_t u; memcpy(&u, p, 2); return u; }
/* zero, or magnitude in [2^-63, 2^63) */
inline bool in_r(float x) { const uint32_t a = fb(x) & 0x7fffffffu; return a == 0 || a - 0x20000000u < 0x3f000000u; }
inline bool entry_ok(const ClothBend *b) {
    for (int j = 0; j < 2; j++) {
        const uint32_t a = b->v0[j] & 0x7fffffffu;   /* compared only: no NaN (IOC), no subnormal (FZ: IDC, flushed) */
        if (a > 0x7f800000u || (a && a < 0x00800000u)) return false;
        if (!in_r(bf(b->v1[j])) || !in_r(bf(b->v2[j]))) return false;
    }
    return true;
}

/* the reciprocal square root step of the routine: v = FRSQRTE(L), e = v*v, s = FRSQRTS(L, e), r = v*s; 0 when L is not
   above the tiny constant (L is zero or in R here; anything else declines through the checks).
   FRSQRTS rounds (3 - L*e) / 2 once. With a hardware FMA (x86 FMA3: Haswell / Piledriver and later, the x86-64-v3 level)
   that is fmaf(-L, e, 3) (one rounding of the exact 3 - L*e) halved exactly; without one, binary64 as said at the top.
   The [1/8, 8] test on L*e stays either way (it is off the critical path; L*e is ~1 by the estimate's accuracy). */
#if defined(__FMA__) && !defined(CLOTH_NO_FMA)
#define CLOTH_FRSQRTS_FMA 1
#else
#define CLOTH_FRSQRTS_FMA 0
#endif
inline float rsq_step(float L, unsigned &bad) {
    if (!(L > 0.0f)) return 0.0f;
    const float v = bf(frsqrte_bits(fb(L)));
    const float e = v * v;
    const double le = (double)L * (double)e;
    bad |= !(le >= 0.125 && le <= 8.0);
#if CLOTH_FRSQRTS_FMA
    const float s = __builtin_fmaf(-L, e, 3.0f) * 0.5f;
#else
    const float s = (float)(3.0 - le) * 0.5f;
#endif
    return v * s;
}

inline void begin(ClothBend *b) {
    b->done = 0;
    b->fpsr = 0;
    b->slot_lo = 0xffffffffu;
    b->slot_hi = 0;
}
inline void note_slots(ClothBend *b, uint32_t ia, uint32_t id, uint32_t ib, uint32_t ic) {
    uint32_t lo = ia < id ? ia : id, hi = ia < id ? id : ia;
    lo = lo < ib ? lo : ib, hi = hi > ib ? hi : ib;
    lo = lo < ic ? lo : ic, hi = hi > ic ? hi : ic;
    if (lo < b->slot_lo) b->slot_lo = lo;
    if (hi > b->slot_hi) b->slot_hi = hi;
}
/* lane 3 of a record, the Arm's operations (0x81c7f8c4 / 0x81c7f8d0 / 0x81c7f92c fsub, the cross products' 0x81c7f8e0 /
   0x81c7f8e4 / 0x81c7f8e8 and 0x81c7f934 / 0x81c7f93c / 0x81c7f940 (their lane 3 used by nothing, its flags count),
   0x81c7f9d8 E2*E2, 0x81c7f9fc D*w1, 0x81c7fa08 A*w0, 0x81c7fa18 fadd, 0x81c7fa64 B*w2, 0x81c7fa6c fadd, 0x81c7fa74 C*w3,
   0x81c7fa84 fadd, 0x81c7fa98 G + cv, then dA = ka*cv', A + dA, dD = cv'*kd, Dr + dD, dB = cv'*kb, Br + dB, dC = cv'*kc,
   dC + Cr with the reloads): A', D', B', C' (stored), dC (v5), the reloaded B and D (v7, v16) and A*w0 (v25), lane 3 */
struct BendW { uint32_t a2, d2, b2, c2, dc, br, dr, aw; };
struct BendWIn {
    uint32_t A, B, C, D;               /* the slots' lane 3 as loaded */
    uint32_t e1y, e2y, e3y;            /* E1, E2, E3's lane 1 */
    uint32_t w[4];                     /* w0..w3 */
    uint32_t g;                        /* Nm*t*w5's lane 3 (a zero) */
    uint32_t ka, kd, kb, kc;           /* the coefficients' lane 1 */
    uint32_t ia, id, ib, ic;
};
inline BendW w_lane(const BendWIn &i, uint32_t fz, uint32_t &fl) {
    using namespace cw;
    const uint32_t e1 = arm_sub(i.A, i.B, fz, fl), e2 = arm_sub(i.C, i.B, fz, fl), e3 = arm_sub(i.D, i.B, fz, fl);
    const uint32_t p = arm_mul(e2, i.e1y, fz, fl), q = arm_mul(e1, i.e2y, fz, fl);
    (void)arm_sub(p, q, fz, fl);
    const uint32_t p2 = arm_mul(e3, i.e2y, fz, fl), q2 = arm_mul(e2, i.e3y, fz, fl);
    (void)arm_sub(p2, q2, fz, fl);
    (void)arm_mul(e2, e2, fz, fl);
    const uint32_t dw = arm_mul(i.D, i.w[1], fz, fl), aw = arm_mul(i.A, i.w[0], fz, fl);
    const uint32_t ad = arm_add(aw, dw, fz, fl);
    const uint32_t abd = arm_add(ad, arm_mul(i.B, i.w[2], fz, fl), fz, fl);
    const uint32_t cv = arm_add(abd, arm_mul(i.C, i.w[3], fz, fl), fz, fl);
    const uint32_t cvp = arm_add(i.g, cv, fz, fl);
    const uint32_t a2 = arm_add(i.A, arm_mul(i.ka, cvp, fz, fl), fz, fl);
    const uint32_t dd = arm_mul(cvp, i.kd, fz, fl);
    const uint32_t dr = i.id == i.ia ? a2 : i.D;
    const uint32_t d2 = arm_add(dr, dd, fz, fl);
    const uint32_t db = arm_mul(cvp, i.kb, fz, fl);
    const uint32_t br = i.ib == i.id ? d2 : i.ib == i.ia ? a2 : i.B;
    const uint32_t b2 = arm_add(br, db, fz, fl);
    const uint32_t dc = arm_mul(cvp, i.kc, fz, fl);
    const uint32_t cr = i.ic == i.ib ? b2 : i.ic == i.id ? d2 : i.ic == i.ia ? a2 : i.C;
    return {a2, d2, b2, arm_add(dc, cr, fz, fl), dc, br, dr, aw};
}

/* FPSR bits of the FDIV v1 / +0 (lane by lane: x/0 DZC, 0/0 IOC) */
inline uint32_t zero_div_flags(const ClothBend *b) {
    uint32_t z = 0;
    for (int j = 0; j < 2; j++) z |= (b->v1[j] & 0x7fffffffu) ? 2u : 1u;
    return z;
}

}  // namespace

extern "C" uint32_t cloth_frsqrte32(uint32_t bits) { return frsqrte_bits(bits); }
extern "C" int cloth_bend_has_simd(void) { return CLOTH_SIMD; }

/* ---- the scalar kernel: the instructions in order, lane by lane ----------------------------------------------------- */
extern "C" void cloth_bend_81c7f880_scalar(ClothBend *b) {
    begin(b);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
    return;   /* (x87-style excess precision: nothing proven) */
#endif
    if (!entry_ok(b)) return;
    const float v0[2] = {bf(b->v0[0]), bf(b->v0[1])}, v1[2] = {bf(b->v1[0]), bf(b->v1[1])};
    const uint32_t zflags = zero_div_flags(b), fzflag = b->fz ? 0x80u : 0u;
    static const int Y[4] = {1, 2, 0, 1};
    for (uint32_t i = 0; i < b->n; i++) {
        const uint8_t *r = b->rec + (size_t)32 * i;
        const uint32_t ia = ld16(r + 0x18), id = ld16(r + 0x1a), ib = ld16(r + 0x1c), ic = ld16(r + 0x1e);
        uint8_t *pa = b->pos + 16 * ia, *pd = b->pos + 16 * id, *pb = b->pos + 16 * ib, *pc = b->pos + 16 * ic;
        float A[4], B[4], C[4], D[4], W[6];
        memcpy(A, pa, 16), memcpy(D, pd, 16), memcpy(B, pb, 16), memcpy(C, pc, 16);
        for (int q = 0; q < 6; q++) W[q] = ld1(r + 4 * q);
        const float kk = ld1(b->k);
        const float ima = ld1(b->pdata + 16 * ia + 4), imd = ld1(b->pdata + 16 * id + 4);
        const float imb = ld1(b->pdata + 16 * ib + 4), imc = ld1(b->pdata + 16 * ic + 4);
        unsigned bad = 0, badw = 0;
#define CK(x) (bad |= !in_r(x))
#define CKQ(x, q) ((q) < 3 ? bad |= !in_r(x) : badw |= !in_r(x))   /* (lane 3: done the Arm's way when out of the class) */
        for (int q = 0; q < 4; q++) CKQ(A[q], q), CKQ(B[q], q), CKQ(C[q], q), CKQ(D[q], q);
        for (int q = 0; q < 6; q++) CK(W[q]);
        CK(kk), CK(ima), CK(imd), CK(imb), CK(imc);
        float e1[4], e2[4], e3[4], P[4], Q[4], n1[4], P2[4], Q2[4], n2[4];
        for (int q = 0; q < 4; q++) {
            e1[q] = A[q] - B[q], e2[q] = C[q] - B[q], e3[q] = D[q] - B[q];
            CKQ(e1[q], q), CKQ(e2[q], q), CKQ(e3[q], q);
        }
        for (int q = 0; q < 4; q++) {
            P[q] = e2[q] * e1[Y[q]], Q[q] = e1[q] * e2[Y[q]], n1[q] = P[q] - Q[q];
            P2[q] = e3[q] * e2[Y[q]], Q2[q] = e2[q] * e3[Y[q]], n2[q] = P2[q] - Q2[q];
            CKQ(P[q], q), CKQ(Q[q], q), CKQ(P2[q], q), CKQ(Q2[q], q);
            if (q < 3) CK(n1[q]), CK(n2[q]);   /* (lane 3 of N1/N2 is used by nothing) */
        }
        const float n1p[4] = {n1[1], n1[2], n1[0], 0.0f}, n2p[4] = {n2[1], n2[2], n2[0], 0.0f};
        const float s0 = n1[0] * n1[0], s1 = n1[1] * n1[1], s2 = n1[2] * n1[2];
        const float S1 = s1 + s2, L1 = S1 + s0;
        CK(s0), CK(s1), CK(s2), CK(S1), CK(L1);
        const float r1 = rsq_step(L1, bad);
        const float q0 = n2p[0] * n2p[0], q1 = n2p[1] * n2p[1], q2 = n2p[2] * n2p[2];
        const float S2 = q0 + q1, L2 = q2 + S2;
        CK(q0), CK(q1), CK(q2), CK(S2), CK(L2);
        const float r2 = rsq_step(L2, bad);
        CK(r1), CK(r2);
        const float len1 = L1 * r1, len2 = L2 * r2;
        CK(len1), CK(len2);
        float m[4];
        for (int q = 0; q < 4; q++) {
            const float a1 = n1p[q] * r1, a2 = n2p[q] * r2;
            m[q] = a1 + a2;
            CK(a1), CK(a2), CK(m[q]);
        }
        const float ms0 = m[0] * m[0], ms1 = m[1] * m[1], ms2 = m[2] * m[2];   /* (lane 3: m3*m3, used by nothing) */
        const float Lm1 = ms0 + ms1, Lm = Lm1 + ms2;
        CK(ms0), CK(ms1), CK(ms2), CK(Lm1), CK(Lm);
        const float rm = rsq_step(Lm, bad);
        CK(rm);
        const float es0 = e2[0] * e2[0], es1 = e2[1] * e2[1], es2 = e2[2] * e2[2];
        const float ll = len1 * len2;
        const float Le2a = es0 + es1, Le2 = es2 + Le2a;
        CK(es0), CK(es1), CK(es2), CK(ll), CK(Le2a), CK(Le2);
        float Aw[4], AD[4], nm[4];
        for (int q = 0; q < 4; q++) {
            const float Dw = D[q] * W[1];
            Aw[q] = A[q] * W[0], nm[q] = m[q] * rm, AD[q] = Aw[q] + Dw;
            CKQ(Dw, q), CKQ(Aw[q], q), CK(nm[q]), CKQ(AD[q], q);
        }
        /* FDIV v1 / Le2 (2 lanes), then FCSEL on Le2's exponent bits: 0 when Le2 is zero (or subnormal: declined above) */
        const bool le2_nz = (fb(Le2) & 0x7f800000u) != 0;
        float sel[2];
        for (int j = 0; j < 2; j++) {
            const float inv = v1[j] / Le2;
            sel[j] = le2_nz ? inv : 0.0f;
            if (le2_nz) CK(inv);
        }
        const uint32_t zf = Le2 == 0.0f ? zflags : 0u;
        const float kq = W[4] * kk;
        CK(kq);
        float t[2], stiff[2];
        uint32_t mask[2];
        for (int j = 0; j < 2; j++) {
            t[j] = ll * sel[j];
            const float u = t[j] * W[5];
            const float u2 = u * u;   /* (a product of two values in R: normal or zero, only compared) */
            CK(t[j]), CK(u);
            mask[j] = u2 > v0[j] ? 0xffffffffu : 0u;
            stiff[j] = bf((fb(kq) & ~mask[j]) | (b->v2[j] & mask[j]));
        }
        float cvp[4], Aw2[4];
        for (int q = 0; q < 4; q++) {
            const float Bw = B[q] * W[2], ABD = AD[q] + Bw, Cw = C[q] * W[3], cv = ABD + Cw;
            const float tn = nm[q] * t[q & 1], g = tn * W[5];
            cvp[q] = g + cv;
            CKQ(Bw, q), CKQ(ABD, q), CKQ(Cw, q), CKQ(cv, q), CK(tn), CK(g), CKQ(cvp[q], q);
            Aw2[q] = Aw[q];
        }
        float ka2[2], kd2[2], kb[2], kc[2];
        for (int j = 0; j < 2; j++) {
            const float ka = W[0] * stiff[j], kd0 = stiff[j] * W[1], kb0 = stiff[j] * W[2], kc0 = stiff[j] * W[3];
            ka2[j] = ka * ima, kd2[j] = kd0 * imd, kb[j] = kb0 * imb, kc[j] = kc0 * imc;
            CK(ka), CK(kd0), CK(kb0), CK(kc0), CK(ka2[j]), CK(kd2[j]), CK(kb[j]), CK(kc[j]);
        }
        float dA[4], dD[4], dB[4], dC[4], A2[4], D2[4], B2[4], C2[4], Dr[4], Br[4], Cr[4];
        for (int q = 0; q < 4; q++) {
            dA[q] = ka2[q & 1] * cvp[q], dD[q] = cvp[q] * kd2[q & 1], dB[q] = cvp[q] * kb[q & 1], dC[q] = cvp[q] * kc[q & 1];
            CKQ(dA[q], q), CKQ(dD[q], q), CKQ(dB[q], q), CKQ(dC[q], q);
            A2[q] = A[q] + dA[q];
        }
        /* the reloads: a slot stored earlier in this record reads back what was stored */
        memcpy(Dr, id == ia ? A2 : D, 16);
        for (int q = 0; q < 4; q++) D2[q] = Dr[q] + dD[q];
        memcpy(Br, ib == id ? D2 : ib == ia ? A2 : B, 16);
        for (int q = 0; q < 4; q++) B2[q] = Br[q] + dB[q];
        memcpy(Cr, ic == ib ? B2 : ic == id ? D2 : ic == ia ? A2 : C, 16);
        for (int q = 0; q < 4; q++) C2[q] = dC[q] + Cr[q];
        for (int q = 0; q < 4; q++) CKQ(Dr[q], q), CKQ(Br[q], q), CKQ(Cr[q], q);
#undef CK
#undef CKQ
        if (bad) return;
        if (badw) {
            const BendWIn wi = {fb(A[3]), fb(B[3]), fb(C[3]), fb(D[3]), fb(e1[1]), fb(e2[1]), fb(e3[1]),
                                {fb(W[0]), fb(W[1]), fb(W[2]), fb(W[3])}, fb((nm[3] * t[1]) * W[5]),
                                fb(ka2[1]), fb(kd2[1]), fb(kb[1]), fb(kc[1]), ia, id, ib, ic};
            uint32_t fl = 0;
            const BendW w = w_lane(wi, b->fz ? 1u : 0u, fl);
            A2[3] = bf(w.a2), D2[3] = bf(w.d2), B2[3] = bf(w.b2), C2[3] = bf(w.c2), dC[3] = bf(w.dc), Br[3] = bf(w.br);
            Dr[3] = bf(w.dr), Aw2[3] = bf(w.aw);
            b->fpsr |= fl & ~b->fpsr_in;
        }
        memcpy(pa, A2, 16), memcpy(pd, D2, 16), memcpy(pb, B2, 16), memcpy(pc, C2, 16);
        b->fpsr |= zf | fzflag;
        note_slots(b, ia, id, ib, ic);
        b->done = i + 1;
        if (i + 1 == b->n) {
            ClothBendLast *z = &b->last;
            z->ia = ia, z->id = id, z->ib = ib, z->ic = ic;
            for (int q = 0; q < 6; q++) z->rec[q] = fb(W[q]);
            z->ima = fb(ima), z->imc = fb(imc);
            for (int q = 0; q < 4; q++) {
                z->v4[q] = fb(C2[q]), z->v5[q] = fb(dC[q]), z->v6[q] = fb(kc[q & 1]), z->v7[q] = fb(Br[q]);
                z->v16[q] = fb(Dr[q]), z->v25[q] = fb(Aw2[q]);
            }
            for (int j = 0; j < 2; j++) z->v20[j] = fb(stiff[j]), z->v21[j] = mask[j];
        }
    }
}

/* ---- the SSE4.1 kernel ----------------------------------------------------------------------------------------------- */
#if CLOTH_SIMD
namespace {
#define YZXY(v) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(1, 0, 2, 1))
/* (x, y, z, w) -> (y, z, x, 0): N' from N's lanes (z, x, y, junk) */
#define PRIME(v) _mm_blend_ps(_mm_shuffle_ps((v), (v), _MM_SHUFFLE(0, 0, 2, 1)), _mm_setzero_ps(), 8)
#define NO3(v) _mm_blend_ps((v), _mm_setzero_ps(), 8)

struct Checks {
    __m128i mx, mn;   /* unsigned max of |bits|, unsigned min of |bits| - 1 (a zero: all ones, never the min) */
    inline void reset() { mx = _mm_setzero_si128(), mn = _mm_set1_epi32(-1); }
    inline void add(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    /* byte mask of the lanes whose nonzero |bits| are all in [0x20000000, 0x5f000000) (0xffff: every lane; 0x0fff: 0-2) */
    inline int mask() const {
        const __m128i hi = _mm_set1_epi32(0x5effffff), lo = _mm_set1_epi32(0x1fffffff);
        const __m128i e = _mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi), _mm_cmpeq_epi32(_mm_min_epu32(mn, lo), lo));
        return _mm_movemask_epi8(e);
    }
    inline bool ok() const { return mask() == 0xffff; }
};
inline float lane0(__m128 v) { return _mm_cvtss_f32(v); }
inline float lane1(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1))); }
inline float lane2(__m128 v) { return _mm_cvtss_f32(_mm_movehl_ps(v, v)); }
inline __m128 ld4(const uint8_t *p) { return _mm_loadu_ps((const float *)(const void *)p); }
inline void st4(uint8_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }
inline void st4u(uint32_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }

template <bool LAST>
inline __attribute__((always_inline)) bool record(ClothBend *b, uint32_t i, __m128 V0, __m128 V1, __m128 V2,
                                                    uint32_t zflags, uint32_t fzflag, bool fastw, uint32_t &wfl) {
    const uint8_t *r = b->rec + (size_t)32 * i;
    const uint32_t ia = ld16(r + 0x18), id = ld16(r + 0x1a), ib = ld16(r + 0x1c), ic = ld16(r + 0x1e);
    uint8_t *pa = b->pos + 16 * ia, *pd = b->pos + 16 * id, *pb = b->pos + 16 * ib, *pc = b->pos + 16 * ic;
    const __m128 A = ld4(pa), D = ld4(pd), B = ld4(pb), C = ld4(pc);
    const __m128 W03 = ld4(r);
    const float w4 = ld1(r + 16), w5 = ld1(r + 20), kk = ld1(b->k);
    const float ima = ld1(b->pdata + 16 * ia + 4), imd = ld1(b->pdata + 16 * id + 4);
    const float imb = ld1(b->pdata + 16 * ib + 4), imc = ld1(b->pdata + 16 * ic + 4);
    const __m128 IM = _mm_setr_ps(ima, imd, imb, imc);
    Checks k, v;   /* (k: the scalars and the 2-lane values, every lane; v: the 4-lane values, lane 3 apart) */
    k.reset(), v.reset();
    unsigned bad = 0;
    v.add(A), v.add(B), v.add(C), v.add(D), k.add(W03), k.add(IM), k.add(_mm_setr_ps(w4, w5, kk, 0.0f));
    const __m128 E1 = _mm_sub_ps(A, B), E2 = _mm_sub_ps(C, B), E3 = _mm_sub_ps(D, B);
    v.add(E1), v.add(E2), v.add(E3);
    const __m128 P = _mm_mul_ps(E2, YZXY(E1)), Q = _mm_mul_ps(E1, YZXY(E2));
    const __m128 P2 = _mm_mul_ps(E3, YZXY(E2)), Q2 = _mm_mul_ps(E2, YZXY(E3));
    v.add(P), v.add(Q), v.add(P2), v.add(Q2);
    const __m128 N1 = _mm_sub_ps(P, Q), N2 = _mm_sub_ps(P2, Q2);
    k.add(NO3(N1)), k.add(NO3(N2));
    const __m128 N1p = PRIME(N1), N2p = PRIME(N2);
    const __m128 SQ1 = _mm_mul_ps(N1p, N1p), SQ2 = _mm_mul_ps(N2p, N2p);   /* (N1y^2, N1z^2, N1x^2, 0) */
    k.add(SQ1), k.add(SQ2);
    const float S1 = lane0(SQ1) + lane1(SQ1), L1 = S1 + lane2(SQ1);
    const float S2 = lane0(SQ2) + lane1(SQ2), L2 = lane2(SQ2) + S2;
    const float r1 = rsq_step(L1, bad), r2 = rsq_step(L2, bad);
    const float len1 = L1 * r1, len2 = L2 * r2;
    const __m128 NN1 = _mm_mul_ps(N1p, _mm_set1_ps(r1)), NN2 = _mm_mul_ps(N2p, _mm_set1_ps(r2));
    const __m128 M = _mm_add_ps(NN1, NN2);
    k.add(NN1), k.add(NN2), k.add(M);
    const __m128 MS = _mm_mul_ps(M, M);
    k.add(NO3(MS));
    const float Lm1 = lane0(MS) + lane1(MS), Lm = Lm1 + lane2(MS);
    const float rm = rsq_step(Lm, bad);
    const __m128 ES = _mm_mul_ps(E2, E2);
    k.add(NO3(ES));
    const float ll = len1 * len2;
    const float Le2a = lane0(ES) + lane1(ES), Le2 = lane2(ES) + Le2a;
    const float kq = w4 * kk;
    k.add(_mm_setr_ps(S1, L1, S2, L2)), k.add(_mm_setr_ps(r1, r2, rm, kq)), k.add(_mm_setr_ps(len1, len2, Lm1, Lm));
    k.add(_mm_setr_ps(ll, Le2a, Le2, 0.0f));
    const __m128 Dw = _mm_mul_ps(D, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(1, 1, 1, 1)));
    __m128 Aw = _mm_mul_ps(A, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(0, 0, 0, 0)));
    const __m128 Nm = _mm_mul_ps(M, _mm_set1_ps(rm));
    const __m128 AD = _mm_add_ps(Aw, Dw);
    v.add(Dw), v.add(Aw), k.add(Nm), v.add(AD);
    const bool le2_nz = (fb(Le2) & 0x7f800000u) != 0;
    const __m128 INV = _mm_div_ps(V1, _mm_set1_ps(Le2));
    const __m128 SEL = le2_nz ? INV : _mm_setzero_ps();
    if (le2_nz) k.add(INV);
    const uint32_t zf = Le2 == 0.0f ? zflags : 0u;
    const __m128 T = _mm_mul_ps(_mm_set1_ps(ll), SEL);               /* (t0, t1, t0, t1) */
    const __m128 U = _mm_mul_ps(T, _mm_set1_ps(w5));
    k.add(T), k.add(U);
    const __m128 MASK = _mm_cmpgt_ps(_mm_mul_ps(U, U), V0);
    const __m128 STIFF = _mm_blendv_ps(_mm_set1_ps(kq), V2, MASK);    /* (s0, s1, s0, s1) */
    const __m128 Bw = _mm_mul_ps(B, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(2, 2, 2, 2)));
    const __m128 ABD = _mm_add_ps(AD, Bw);
    const __m128 Cw = _mm_mul_ps(C, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(3, 3, 3, 3)));
    const __m128 CV = _mm_add_ps(ABD, Cw);
    const __m128 TN = _mm_mul_ps(Nm, T);
    const __m128 G = _mm_mul_ps(TN, _mm_set1_ps(w5));
    const __m128 CVP = _mm_add_ps(G, CV);
    v.add(Bw), v.add(ABD), v.add(Cw), v.add(CV), k.add(TN), k.add(G), v.add(CVP);
    /* (w0*s, s*w1) and (s*w2, s*w3) as lane pairs, then times the particle floats */
    const __m128 KAD = _mm_mul_ps(STIFF, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(1, 1, 0, 0)));
    const __m128 KBC = _mm_mul_ps(STIFF, _mm_shuffle_ps(W03, W03, _MM_SHUFFLE(3, 3, 2, 2)));
    const __m128 KAD2 = _mm_mul_ps(KAD, _mm_shuffle_ps(IM, IM, _MM_SHUFFLE(1, 1, 0, 0)));
    const __m128 KBC2 = _mm_mul_ps(KBC, _mm_shuffle_ps(IM, IM, _MM_SHUFFLE(3, 3, 2, 2)));
    k.add(KAD), k.add(KBC), k.add(KAD2), k.add(KBC2);
    const __m128 KA = _mm_movelh_ps(KAD2, KAD2), KD = _mm_movehl_ps(KAD2, KAD2);
    const __m128 KB = _mm_movelh_ps(KBC2, KBC2), KC = _mm_movehl_ps(KBC2, KBC2);
    const __m128 dA = _mm_mul_ps(KA, CVP), dD = _mm_mul_ps(CVP, KD), dB = _mm_mul_ps(CVP, KB);
    __m128 dC = _mm_mul_ps(CVP, KC);
    v.add(dA), v.add(dD), v.add(dB), v.add(dC);
    __m128 A2 = _mm_add_ps(A, dA);
    __m128 Dr = D, Br = B, Cr = C, D2, B2, C2;
    if (__builtin_expect((ia == id) | (ib == id) | (ib == ia) | (ic == ib) | (ic == id) | (ic == ia), 0)) {
        Dr = id == ia ? A2 : D;
        D2 = _mm_add_ps(Dr, dD);
        Br = ib == id ? D2 : ib == ia ? A2 : B;
        B2 = _mm_add_ps(Br, dB);
        Cr = ic == ib ? B2 : ic == id ? D2 : ic == ia ? A2 : C;
        C2 = _mm_add_ps(dC, Cr);
        v.add(Dr), v.add(Br), v.add(Cr);
    } else {
        D2 = _mm_add_ps(D, dD), B2 = _mm_add_ps(B, dB), C2 = _mm_add_ps(dC, C);
    }
    const int mv = v.mask();
    if (bad || !k.ok() || (mv & 0x0fff) != 0x0fff) return false;
    if (__builtin_expect(mv != 0xffff, 0)) {   /* lane 3 out of the class (cloth_wlane.hpp) */
        const uint32_t a3 = cw::lane3(A), b3 = cw::lane3(B), c3 = cw::lane3(C), d3 = cw::lane3(D);
        if (fastw && cw::canon_in(a3) && cw::canon_in(b3) && cw::canon_in(c3) && cw::canon_in(d3) &&
            (!b->fz || (cw::fz_safe_min3(v.mn) && cw::fz_safe(cw::lane3(A2)) && cw::fz_safe(cw::lane3(D2)) &&
                        cw::fz_safe(cw::lane3(B2)) && cw::fz_safe(cw::lane3(C2))))) {
            A2 = cw::w_canon(A2), D2 = cw::w_canon(D2), B2 = cw::w_canon(B2), C2 = cw::w_canon(C2);
            dC = cw::w_canon(dC), Br = cw::w_canon(Br), Dr = cw::w_canon(Dr), Aw = cw::w_canon(Aw);
        } else {
            const BendWIn wi = {a3, b3, c3, d3, (uint32_t)_mm_extract_ps(E1, 1), (uint32_t)_mm_extract_ps(E2, 1),
                                (uint32_t)_mm_extract_ps(E3, 1),
                                {(uint32_t)_mm_extract_ps(W03, 0), (uint32_t)_mm_extract_ps(W03, 1), (uint32_t)_mm_extract_ps(W03, 2),
                                 (uint32_t)_mm_extract_ps(W03, 3)},
                                cw::lane3(G), (uint32_t)_mm_extract_ps(KAD2, 1), (uint32_t)_mm_extract_ps(KAD2, 3),
                                (uint32_t)_mm_extract_ps(KBC2, 1), (uint32_t)_mm_extract_ps(KBC2, 3), ia, id, ib, ic};
            const BendW w = w_lane(wi, b->fz ? 1u : 0u, wfl);
            A2 = cw::with3(A2, w.a2), D2 = cw::with3(D2, w.d2), B2 = cw::with3(B2, w.b2), C2 = cw::with3(C2, w.c2);
            dC = cw::with3(dC, w.dc), Br = cw::with3(Br, w.br), Dr = cw::with3(Dr, w.dr), Aw = cw::with3(Aw, w.aw);
        }
    }
    st4(pa, A2), st4(pd, D2), st4(pb, B2), st4(pc, C2);
    b->fpsr |= zf | fzflag;
    note_slots(b, ia, id, ib, ic);
    if (LAST) {
        ClothBendLast *z = &b->last;
        z->ia = ia, z->id = id, z->ib = ib, z->ic = ic;
        st4u(z->rec, W03), z->rec[4] = fb(w4), z->rec[5] = fb(w5);
        z->ima = fb(ima), z->imc = fb(imc);
        st4u(z->v4, C2), st4u(z->v5, dC), st4u(z->v6, KC), st4u(z->v7, Br), st4u(z->v16, Dr), st4u(z->v25, Aw);
        uint32_t s[4], m[4];
        st4u(s, STIFF), st4u(m, MASK);
        z->v20[0] = s[0], z->v20[1] = s[1], z->v21[0] = m[0], z->v21[1] = m[1];
    }
    return true;
}
}  // namespace
#endif

extern "C" void cloth_bend_81c7f880(ClothBend *b) {
#if CLOTH_SIMD
    begin(b);
    if (!entry_ok(b)) return;
    const __m128 V0 = _mm_castsi128_ps(_mm_setr_epi32((int)b->v0[0], (int)b->v0[1], (int)b->v0[0], (int)b->v0[1]));
    const __m128 V1 = _mm_castsi128_ps(_mm_setr_epi32((int)b->v1[0], (int)b->v1[1], (int)b->v1[0], (int)b->v1[1]));
    const __m128 V2 = _mm_castsi128_ps(_mm_setr_epi32((int)b->v2[0], (int)b->v2[1], (int)b->v2[0], (int)b->v2[1]));
    const uint32_t zflags = zero_div_flags(b), fzflag = b->fz ? 0x80u : 0u;
    const bool fastw = (b->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    const uint32_t n = b->n;
    uint32_t i = 0, wfl = 0;
    for (; i + 1 < n; i++)
        if (!record<false>(b, i, V0, V1, V2, zflags, fzflag, fastw, wfl)) break;
    if (i + 1 == n && record<true>(b, i, V0, V1, V2, zflags, fzflag, fastw, wfl)) i++;
    b->done = i;
    b->fpsr |= wfl & ~b->fpsr_in;
#else
    cloth_bend_81c7f880_scalar(b);
#endif
}

/* ---- HOS_CLOTH_DECLINES: record i's first failing check (cloth_why.h) ------------------------------------------------ */
/* The scalar kernel's record, its checks named, in its order and with its arithmetic; nothing is written. A, B, C, D are
   the slots a, b, c, d; N1, N2 are held in the Arm's lane order (z, x, y, junk), N' = (x, y, z, 0). */
extern "C" int cloth_bend_81c7f880_why(const ClothBend *b, uint32_t i, ClothWhy *out) {
    ClothWhyFirst W(out);
    for (int j = 0; j < 2; j++) {   /* (entry_ok) */
        W.plain(bf(b->v0[j]), "v0 threshold [x4]", j);
        W.r(bf(b->v1[j]), "v1 table+0x60", j);
        W.r(bf(b->v2[j]), "v2 table+0x50", j);
    }
    if (W.hit || i >= b->n) return W.hit;
    const float v1[2] = {bf(b->v1[0]), bf(b->v1[1])};
    static const int Y[4] = {1, 2, 0, 1};
    static const char *const WN[6] = {"w0", "w1", "w2", "w3", "w4", "w5"};
    const uint8_t *r = b->rec + (size_t)32 * i;
    const uint32_t ia = ld16(r + 0x18), id = ld16(r + 0x1a), ib = ld16(r + 0x1c), ic = ld16(r + 0x1e);
    float A[4], B[4], C[4], D[4], Wt[6];
    memcpy(A, b->pos + 16 * ia, 16), memcpy(D, b->pos + 16 * id, 16), memcpy(B, b->pos + 16 * ib, 16), memcpy(C, b->pos + 16 * ic, 16);
    for (int q = 0; q < 6; q++) Wt[q] = ld1(r + 4 * q);
    const float kk = ld1(b->k);
    const float ima = ld1(b->pdata + 16 * ia + 4), imd = ld1(b->pdata + 16 * id + 4);
    const float imb = ld1(b->pdata + 16 * ib + 4), imc = ld1(b->pdata + 16 * ic + 4);
    for (int q = 0; q < 4; q++) W.r(A[q], "A", q), W.r(B[q], "B", q), W.r(C[q], "C", q), W.r(D[q], "D", q);
    for (int q = 0; q < 6; q++) W.r(Wt[q], WN[q]);
    W.r(kk, "k [x5]"), W.r(ima, "invmass a"), W.r(imd, "invmass d"), W.r(imb, "invmass b"), W.r(imc, "invmass c");
    float e1[4], e2[4], e3[4], n1[4], n2[4];
    for (int q = 0; q < 4; q++) {
        e1[q] = A[q] - B[q], e2[q] = C[q] - B[q], e3[q] = D[q] - B[q];
        W.r(e1[q], "E1 = A-B", q), W.r(e2[q], "E2 = C-B", q), W.r(e3[q], "E3 = D-B", q);
    }
    for (int q = 0; q < 4; q++) {
        const float P = e2[q] * e1[Y[q]], Q = e1[q] * e2[Y[q]], P2 = e3[q] * e2[Y[q]], Q2 = e2[q] * e3[Y[q]];
        n1[q] = P - Q, n2[q] = P2 - Q2;
        W.r(P, "E2*E1.yzxy", q), W.r(Q, "E1*E2.yzxy", q), W.r(P2, "E3*E2.yzxy", q), W.r(Q2, "E2*E3.yzxy", q);
        if (q < 3) W.r(n1[q], "N1", q), W.r(n2[q], "N2", q);
    }
    const float n1p[4] = {n1[1], n1[2], n1[0], 0.0f}, n2p[4] = {n2[1], n2[2], n2[0], 0.0f};
    const float s0 = n1[0] * n1[0], s1 = n1[1] * n1[1], s2 = n1[2] * n1[2];
    const float S1 = s1 + s2, L1 = S1 + s0;
    W.r(s0, "N1^2", 0), W.r(s1, "N1^2", 1), W.r(s2, "N1^2", 2), W.r(S1, "N1^2 partial sum"), W.r(L1, "L1 = |N1|^2");
    unsigned bad = 0;
    const float r1 = rsq_step(L1, bad);
    W.flag(bad != 0, CW_RSQRTS, "L1*e (rsqrt step)", -1, L1);
    const float q0 = n2p[0] * n2p[0], q1 = n2p[1] * n2p[1], q2 = n2p[2] * n2p[2];
    const float S2 = q0 + q1, L2 = q2 + S2;
    W.r(q0, "N2'^2", 0), W.r(q1, "N2'^2", 1), W.r(q2, "N2'^2", 2), W.r(S2, "N2^2 partial sum"), W.r(L2, "L2 = |N2|^2");
    bad = 0;
    const float r2 = rsq_step(L2, bad);
    W.flag(bad != 0, CW_RSQRTS, "L2*e (rsqrt step)", -1, L2);
    W.r(r1, "r1 = rsqrt(L1)"), W.r(r2, "r2 = rsqrt(L2)");
    const float len1 = L1 * r1, len2 = L2 * r2;
    W.r(len1, "len1 = L1*r1"), W.r(len2, "len2 = L2*r2");
    float m[4];
    for (int q = 0; q < 4; q++) {
        const float a1 = n1p[q] * r1, a2 = n2p[q] * r2;
        m[q] = a1 + a2;
        W.r(a1, "N1'*r1", q), W.r(a2, "N2'*r2", q), W.r(m[q], "M = N1'*r1 + N2'*r2", q);
    }
    const float ms0 = m[0] * m[0], ms1 = m[1] * m[1], ms2 = m[2] * m[2];
    const float Lm1 = ms0 + ms1, Lm = Lm1 + ms2;
    W.r(ms0, "M^2", 0), W.r(ms1, "M^2", 1), W.r(ms2, "M^2", 2), W.r(Lm1, "M^2 partial sum"), W.r(Lm, "Lm = |M|^2");
    bad = 0;
    const float rm = rsq_step(Lm, bad);
    W.flag(bad != 0, CW_RSQRTS, "Lm*e (rsqrt step)", -1, Lm);
    W.r(rm, "rm = rsqrt(Lm)");
    const float es0 = e2[0] * e2[0], es1 = e2[1] * e2[1], es2 = e2[2] * e2[2];
    const float ll = len1 * len2;
    const float Le2a = es0 + es1, Le2 = es2 + Le2a;
    W.r(es0, "E2^2", 0), W.r(es1, "E2^2", 1), W.r(es2, "E2^2", 2), W.r(ll, "len1*len2"), W.r(Le2a, "E2^2 partial sum");
    W.r(Le2, "|E2|^2");
    float Aw[4], AD[4], nm[4];
    for (int q = 0; q < 4; q++) {
        const float Dw = D[q] * Wt[1];
        Aw[q] = A[q] * Wt[0], nm[q] = m[q] * rm, AD[q] = Aw[q] + Dw;
        W.r(Dw, "D*w1", q), W.r(Aw[q], "A*w0", q), W.r(nm[q], "Nm = M*rm", q), W.r(AD[q], "A*w0 + D*w1", q);
    }
    const bool le2_nz = (fb(Le2) & 0x7f800000u) != 0;
    float sel[2];
    for (int j = 0; j < 2; j++) {
        const float inv = v1[j] / Le2;
        sel[j] = le2_nz ? inv : 0.0f;
        if (le2_nz) W.r(inv, "v1/|E2|^2", j);
    }
    const float kq = Wt[4] * kk;
    W.r(kq, "w4*k");
    float t[2], stiff[2];
    for (int j = 0; j < 2; j++) {
        t[j] = ll * sel[j];
        const float u = t[j] * Wt[5];
        W.r(t[j], "t = len1*len2*v1/|E2|^2", j), W.r(u, "u = t*w5", j);
        const uint32_t mask = u * u > bf(b->v0[j]) ? 0xffffffffu : 0u;
        stiff[j] = bf((fb(kq) & ~mask) | (b->v2[j] & mask));
    }
    float cvp[4];
    for (int q = 0; q < 4; q++) {
        const float Bw = B[q] * Wt[2], ABD = AD[q] + Bw, Cw = C[q] * Wt[3], cv = ABD + Cw;
        const float tn = nm[q] * t[q & 1], g = tn * Wt[5];
        cvp[q] = g + cv;
        W.r(Bw, "B*w2", q), W.r(ABD, "A*w0 + D*w1 + B*w2", q), W.r(Cw, "C*w3", q), W.r(cv, "cv", q), W.r(tn, "Nm*t", q);
        W.r(g, "Nm*t*w5", q), W.r(cvp[q], "cv' = cv + Nm*t*w5", q);
    }
    float ka2[2], kd2[2], kb[2], kc[2];
    for (int j = 0; j < 2; j++) {
        const float ka = Wt[0] * stiff[j], kd0 = stiff[j] * Wt[1], kb0 = stiff[j] * Wt[2], kc0 = stiff[j] * Wt[3];
        ka2[j] = ka * ima, kd2[j] = kd0 * imd, kb[j] = kb0 * imb, kc[j] = kc0 * imc;
        W.r(ka, "w0*s", j), W.r(kd0, "s*w1", j), W.r(kb0, "s*w2", j), W.r(kc0, "s*w3", j);
        W.r(ka2[j], "w0*s*invmass a", j), W.r(kd2[j], "s*w1*invmass d", j), W.r(kb[j], "s*w2*invmass b", j);
        W.r(kc[j], "s*w3*invmass c", j);
    }
    float dD[4], dB[4], A2[4], D2[4], B2[4], Dr[4], Br[4], Cr[4];
    for (int q = 0; q < 4; q++) {
        const float dA = ka2[q & 1] * cvp[q], dC = cvp[q] * kc[q & 1];
        dD[q] = cvp[q] * kd2[q & 1], dB[q] = cvp[q] * kb[q & 1];
        W.r(dA, "dA", q), W.r(dD[q], "dD", q), W.r(dB[q], "dB", q), W.r(dC, "dC", q);
        A2[q] = A[q] + dA;
    }
    memcpy(Dr, id == ia ? A2 : D, 16);
    for (int q = 0; q < 4; q++) D2[q] = Dr[q] + dD[q];
    memcpy(Br, ib == id ? D2 : ib == ia ? A2 : B, 16);
    for (int q = 0; q < 4; q++) B2[q] = Br[q] + dB[q];
    memcpy(Cr, ic == ib ? B2 : ic == id ? D2 : ic == ia ? A2 : C, 16);
    for (int q = 0; q < 4; q++) W.r(Dr[q], "D reloaded", q), W.r(Br[q], "B reloaded", q), W.r(Cr[q], "C reloaded", q);
    return W.hit;
}
