/* Native kernel for the link loop of f_81c86720 (hclStandardLinkConstraintSet's solve), see cloth_link.h.

   What the game's loop does (0x81c868a8 .. 0x81c86978, read from its instructions):
   for each of n 12-byte records (u16 a at +0, u16 b at +2, float rl at +4, float k at +8) it loads the slots B = x23 +
   16*b, A = x23 + 16*a (4 floats each), and with s0 = v0 lane 0 (constant over the call) computes
     D = B - A (4 lanes), SQ = D*D (4 lanes), L = (SQ0 + SQ1) + SQ2 (FADDP, then FADD; two equal lanes)
     r = L > tiny ? rsqrt(L) : 0, where rsqrt is FRSQRTE v, e = v*v, s = FRSQRTS(L, e), r = v*s; "tiny" is 0x007fffff
         (FZ clear: L > tiny means L >= FLT_MIN; FZ set: the constant is flushed, IDC is raised, and it means L > 0)
     len = L*r, dif = len - rl, then ima = [x24 + 16*a + 4], imb = [x24 + 16*b + 4],
     DN = D*r (4 lanes), cc = (dif*k)*s0, T = DN*cc (4 lanes), TA = T*ima, TB = T*imb,
     A' = A + TA, stored to slot a; then slot b is LOADED AGAIN (a == b sees A') as Br, B' = Br - TB, stored to slot b.
   That is the position-based distance constraint: both particles move along the link by (len - rl) * k * s0, each in
   proportion to its inverse mass (k is Havok's per-link stiffness, already divided by the masses' sum).

   Exactness. The hook calls this only under RECOMP_FPX_OPEN (RMode nearest; no DN, AHP, FZ16, AH/FIZ/NEP, traps; FPSR.IXC
   set). A record is done only when every operand and every result of every float operation it executes (every lane,
   lanes nobody reads too) is zero or has a biased exponent in [2, 254], i.e. magnitude in [2^-125, FLT_MAX], AND no
   product rounded to zero from two nonzero operands. Then:
   - no operand is subnormal, infinite or NaN, so FZ flushes no input, DN has nothing to do, and no IOC/DZC can arise;
   - every result is a correctly rounded (round to nearest even) value of the exact one on both machines; a nonzero
     host result of magnitude >= 2^-125 means the exact value is above 2^-126 (rounding moves it by less than 2^-149), so
     the Arm result is not tiny either (no UFC, no FZ flush), and a finite host result means no overflow on either;
   - zeros: a sum or difference of two such values is zero only by exact cancellation (a nonzero exact sum is a
     multiple of 2^-149 and so rounds to nonzero), and a product with a zero operand is exact: the same signed zero in
     IEEE and on Arm. A product of two nonzero values that rounds to zero is an underflow (UFC; the first fault this
     harness found): the vector products' operands (D, r, DN, cc, T, ima, imb) are held to [2^-74, FLT_MAX] or zero, so
     their products are >= 2^-148 and cannot round to zero, and the scalar products (e, r, len, c1, cc) are checked
     directly (result zero with both operands nonzero declines).
   So the host's bits are the Arm bits and the only flags are IXC (already set) and, with FZ, the IDC of the compare
   with the subnormal constant, once a record (reported in `fpsr`). Inputs that fail run lifted (the hook).
   FRSQRTE: the Arm pseudocode's 8-bit estimate on a positive normal input, exactly (the table of
   cloth_bend.cpp, checked against the game's instruction on every positive normal float; this copy also against the
   lift's recomp_fp_estimate). FRSQRTS(L, e) = round((3 -
   L*e)/2), fused: (float)(3.0 - (double)L*(double)e) * 0.5f, exact while L*e is in [1/8, 8] (the product has at most
   48 significant bits, 3 - L*e then fits in 53; one rounding to binary32; halving is exact), or with FMA3
   fmaf(-L, e, 3) * 0.5f (one rounding of the same exact value). L*e is ~1 by the estimate's accuracy; outside [1/8, 8]
   the record is declined. e = v*v, s and r are checked like every other result.
   The scalar kernel follows the instructions one by one, lane by lane; the SSE4.1 kernel computes the same values (the
   same operands in every IEEE operation) and checks them in packed form. Without SSE4.1 the scalar one runs.
   Lane 3 (w) feeds no other lane (read: SQ's lane 3 is summed into nothing, the scalars r, cc, ima, imb come from lanes
   0-2). The rule is held on lanes 0-2 and the scalars; where a lane 3 value leaves it the record is still done, lane 3
   as the Arm computes it (cloth_wlane.hpp: the vector's own lane with its NaNs made the default NaN where that is proven,
   else w_lane), its flags reported in `fpsr` unless the guest FPSR has them already. */
#include "cloth_link.h"
#include "cloth_wlane.hpp"
#include <float.h>
#include <string.h>
#if defined(__SSE4_1__)
#include <smmintrin.h>
#define LINK_SIMD 1
#else
#define LINK_SIMD 0
#endif

#if defined(__FAST_MATH__)
#error "cloth_link.cpp must not be built with -ffast-math: it relies on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace {

/* ---- FRSQRTE, single precision, positive normal input (as cloth_bend.cpp) ------------------------------ */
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
/* zero, or a biased exponent in [2, 254]: magnitude in [2^-125, FLT_MAX] */
inline bool okf(float x) { const uint32_t a = fb(x) & 0x7fffffffu; return a == 0 || a - 0x01000000u < 0x7e800000u; }
/* the stricter tier for the operands of the vector products: zero, or magnitude in [2^-74, FLT_MAX] (a product of two
   such values is zero only when an operand is: |x*y| >= 2^-148 rounds to nonzero) */
inline bool okp(float x) { const uint32_t a = fb(x) & 0x7fffffffu; return a == 0 || a - 0x1a800000u < 0x65000000u; }
/* a product that rounded to zero although neither operand is zero (an underflow to zero: UFC on Arm) */
inline unsigned uz(float p, float x, float y) { return (unsigned)(p == 0.0f && x != 0.0f && y != 0.0f); }

#if defined(__FMA__) && !defined(CLOTH_NO_FMA)
#define LINK_FRSQRTS_FMA 1
#else
#define LINK_FRSQRTS_FMA 0
#endif
/* FRSQRTE, x*x, FRSQRTS, x*step for a positive L (called only when the Arm compare L > tiny holds); e, s and r checked */
inline float rsq(float L, unsigned &bad) {
    const float v = bf(frsqrte_bits(fb(L)));
    const float e = v * v;
    const double le = (double)L * (double)e;
    bad |= !(le >= 0.125 && le <= 8.0);
#if LINK_FRSQRTS_FMA
    const float s = __builtin_fmaf(-L, e, 3.0f) * 0.5f;
#else
    const float s = (float)(3.0 - le) * 0.5f;
#endif
    const float r = v * s;
    bad |= (unsigned)!okf(e) | (unsigned)!okf(s) | (unsigned)!okf(r) | uz(e, v, v) | uz(r, v, s);
    return r;
}

inline void begin(ClothLink *b) {
    b->done = 0;
    b->fpsr = 0;
    b->slot_lo = 0xffffffffu;
    b->slot_hi = 0;
}

/* lane 3 of a link, the Arm's operations in the loop's order (0x81c868d0 fsub, 0x81c868d4 fmul, 0x81c86934 fmul,
   0x81c86948 fmul, 0x81c8694c / 0x81c86950 fmul, 0x81c86954 fadd, the reload, 0x81c86960 fsub): the stored A'.w and B'.w
   (B'.w also v1's), the reloaded B.w (v2's) */
struct LinkW { uint32_t a2, b2, br; };
inline LinkW w_lane(uint32_t a, uint32_t b, bool alias, uint32_t r, uint32_t cc, uint32_t ima, uint32_t imb, uint32_t fz,
                    uint32_t &fl) {
    using namespace cw;
    const uint32_t d = arm_sub(b, a, fz, fl);
    (void)arm_mul(d, d, fz, fl);
    const uint32_t dn = arm_mul(d, r, fz, fl);
    const uint32_t tt = arm_mul(dn, cc, fz, fl);
    const uint32_t ta = arm_mul(tt, ima, fz, fl), tb = arm_mul(tt, imb, fz, fl);
    const uint32_t a2 = arm_add(a, ta, fz, fl), br = alias ? a2 : b;
    return {a2, arm_sub(br, tb, fz, fl), br};
}

}  // namespace

extern "C" uint32_t cloth_link_81c86720_frsqrte(uint32_t bits) { return frsqrte_bits(bits); }
extern "C" int cloth_link_81c86720_has_simd(void) { return LINK_SIMD; }

/* ---- the scalar kernel: the instructions in order, lane by lane ----------------------------------------------------- */
extern "C" void cloth_link_81c86720_scalar(ClothLink *b) {
    begin(b);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
    return;   /* (x87-style excess precision: nothing proven) */
#endif
    const float s0 = bf(b->s0);
    if (!okf(s0)) return;
    uint8_t *const pos = b->pos;
    const uint8_t *const pdata = b->pdata, *const rec = b->rec;
    const uint32_t n = b->n, fzflag = b->fz ? 0x80u : 0u;
    uint32_t lo = 0xffffffffu, hi = 0, wfl = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *r = rec + (size_t)12 * i;
        const uint32_t ib = ld16(r + 2), ia = ld16(r);
        uint8_t *pb = pos + 16 * ib, *pa = pos + 16 * ia;
        float B[4], A[4];
        memcpy(B, pb, 16), memcpy(A, pa, 16);
        unsigned bad = 0, badw = 0;
#define CK(x) (bad |= !okf(x))
#define CKP(x) (bad |= !okp(x))
#define CKQ(x, q) ((q) < 3 ? bad |= !okf(x) : badw |= !okf(x))   /* (lane 3: done the Arm's way when out of the rule) */
#define CKPQ(x, q) ((q) < 3 ? bad |= !okp(x) : badw |= !okp(x))
        float D[4], SQ[4];
        for (int q = 0; q < 4; q++) {
            CKQ(A[q], q), CKQ(B[q], q);
            D[q] = B[q] - A[q];
            SQ[q] = D[q] * D[q];
            CKPQ(D[q], q), CKQ(SQ[q], q);
        }
        const float s01 = SQ[0] + SQ[1], L = s01 + SQ[2];
        CK(s01), CK(L);
        const float rr = L > 0.0f ? rsq(L, bad) : 0.0f;   /* (L is zero or normal here: L > tiny iff L > 0, FZ or not) */
        const float len = L * rr;
        const float ima = ld1(pdata + 16 * ia + 4), imb = ld1(pdata + 16 * ib + 4);
        const float rl = ld1(r + 4), kk = ld1(r + 8);
        CK(len), CKP(ima), CKP(imb), CK(rl), CK(kk), CKP(rr);
        bad |= uz(len, L, rr);
        const float dif = len - rl;
        float DN[4];
        for (int q = 0; q < 4; q++) DN[q] = D[q] * rr, CKPQ(DN[q], q);
        const float c1 = dif * kk, cc = c1 * s0;
        CK(dif), CK(c1), CKP(cc);
        bad |= uz(c1, dif, kk) | uz(cc, c1, s0);
        float T[4], TA[4], TB[4], A2[4], Br[4], B2[4];
        for (int q = 0; q < 4; q++) {
            T[q] = DN[q] * cc, TA[q] = T[q] * ima, TB[q] = T[q] * imb, A2[q] = A[q] + TA[q];
            CKPQ(T[q], q), CKQ(TA[q], q), CKQ(TB[q], q), CKQ(A2[q], q);
        }
        /* the reload of slot b after the store of slot a */
        memcpy(Br, ib == ia ? A2 : B, 16);
        for (int q = 0; q < 4; q++) B2[q] = Br[q] - TB[q], CKQ(B2[q], q);
#undef CK
#undef CKP
#undef CKQ
#undef CKPQ
        if (bad) break;
        if (badw) {
            uint32_t fl = 0;
            const LinkW w = w_lane(fb(A[3]), fb(B[3]), ib == ia, fb(rr), fb(cc), fb(ima), fb(imb), b->fz ? 1u : 0u, fl);
            A2[3] = bf(w.a2), B2[3] = bf(w.b2), Br[3] = bf(w.br);
            wfl |= fl;
        }
        memcpy(pa, A2, 16), memcpy(pb, B2, 16);
        lo = ia < lo ? ia : lo, lo = ib < lo ? ib : lo, hi = ia > hi ? ia : hi, hi = ib > hi ? ib : hi;
        b->done = i + 1;
        if (i + 1 == n) {
            ClothLinkLast *z = &b->last;
            z->ia = ia, z->ib = ib, z->r = fb(rr), z->ima = fb(ima), z->imb = fb(imb), z->k = fb(kk);
            memcpy(z->a, A, 16), memcpy(z->br, Br, 16), memcpy(z->b2, B2, 16);
        }
    }
    b->fpsr = (b->done ? fzflag : 0u) | (wfl & ~b->fpsr_in);
    b->slot_lo = lo, b->slot_hi = hi;
}

/* ---- the SSE4.1 kernel ----------------------------------------------------------------------------------------------- */
#if LINK_SIMD
namespace {
struct Checks {
    /* unsigned max of |bits|; unsigned min of |bits| - 1 (a zero: all ones, never the min), for every value and for
       the product operands' tier */
    __m128i mx, mn, mnp;
    inline void reset() { mx = _mm_setzero_si128(), mn = mnp = _mm_set1_epi32(-1); }
    inline void add(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline void addp(__m128 v) {   /* (okp: [2^-74, FLT_MAX] or zero; implies okf's bounds) */
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mnp = _mm_min_epu32(mnp, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    /* byte mask of the lanes whose values are all within bounds: every nonzero |bits| in [0x01000000, 0x7f7fffff], the
       tier's in [0x1a800000, ..] (0xffff: every lane; 0x0fff: lanes 0-2) */
    inline int mask() const {
        const __m128i hi = _mm_set1_epi32(0x7f7fffff), lo = _mm_set1_epi32(0x00ffffff), lop = _mm_set1_epi32(0x1a7fffff);
        const __m128i e = _mm_and_si128(_mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi),
                                                      _mm_cmpeq_epi32(_mm_min_epu32(mn, lo), lo)),
                                        _mm_cmpeq_epi32(_mm_min_epu32(mnp, lop), lop));
        return _mm_movemask_epi8(e);
    }
    inline bool ok() const { return mask() == 0xffff; }
};
inline __m128 ld4(const uint8_t *p) { return _mm_loadu_ps((const float *)(const void *)p); }
inline void st4(uint8_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }
inline void st4u(uint32_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }

template <bool LAST>
inline __attribute__((always_inline)) bool record(uint8_t *pos, const uint8_t *pdata, const uint8_t *r, float s0, uint32_t fz,
                                                    bool fastw, uint32_t &wfl, ClothLinkLast *z, uint32_t &lo, uint32_t &hi) {
    const uint32_t ib = ld16(r + 2), ia = ld16(r);
    uint8_t *pb = pos + 16 * ib, *pa = pos + 16 * ia;
    const __m128 B = ld4(pb), A = ld4(pa);
    const float ima = ld1(pdata + 16 * ia + 4), imb = ld1(pdata + 16 * ib + 4), rl = ld1(r + 4), kk = ld1(r + 8);
    Checks k, v;   /* (k: the scalars, every lane; v: the 4-lane values, lane 3 apart) */
    k.reset(), v.reset();
    unsigned bad = 0;
    v.add(A), v.add(B);
    const __m128 D = _mm_sub_ps(B, A);
    const __m128 SQ = _mm_mul_ps(D, D);
    v.addp(D), v.add(SQ);
    const float s01 = _mm_cvtss_f32(SQ) + _mm_cvtss_f32(_mm_shuffle_ps(SQ, SQ, _MM_SHUFFLE(1, 1, 1, 1)));
    const float L = s01 + _mm_cvtss_f32(_mm_movehl_ps(SQ, SQ));
    const float rr = L > 0.0f ? rsq(L, bad) : 0.0f;
    const float len = L * rr, dif = len - rl, c1 = dif * kk, cc = c1 * s0;
    k.add(_mm_setr_ps(s01, L, len, dif)), k.add(_mm_setr_ps(c1, rl, kk, 0.0f)), k.addp(_mm_setr_ps(cc, rr, ima, imb));
    bad |= uz(len, L, rr) | uz(c1, dif, kk) | uz(cc, c1, s0);
    const __m128 DN = _mm_mul_ps(D, _mm_set1_ps(rr));
    const __m128 T = _mm_mul_ps(DN, _mm_set1_ps(cc));
    const __m128 TA = _mm_mul_ps(T, _mm_set1_ps(ima)), TB = _mm_mul_ps(T, _mm_set1_ps(imb));
    __m128 A2 = _mm_add_ps(A, TA);
    __m128 Br = ib == ia ? A2 : B;
    __m128 B2 = _mm_sub_ps(Br, TB);
    v.addp(DN), v.addp(T), v.add(TA), v.add(TB), v.add(A2), v.add(B2);
    const int mv = v.mask();
    if (bad || !k.ok() || (mv & 0x0fff) != 0x0fff) return false;
    if (__builtin_expect(mv != 0xffff, 0)) {   /* lane 3 out of the rule (cloth_wlane.hpp) */
        const uint32_t a3 = cw::lane3(A), b3 = cw::lane3(B);
        if (fastw && cw::canon_in(a3) && cw::canon_in(b3) && (!fz || (cw::fz_safe_min3(v.mn) && cw::fz_safe_min3(v.mnp)))) {
            A2 = cw::w_canon(A2), B2 = cw::w_canon(B2), Br = cw::w_canon(Br);
        } else {
            const LinkW w = w_lane(a3, b3, ib == ia, fb(rr), fb(cc), fb(ima), fb(imb), fz, wfl);
            A2 = cw::with3(A2, w.a2), B2 = cw::with3(B2, w.b2), Br = cw::with3(Br, w.br);
        }
    }
    st4(pa, A2), st4(pb, B2);
    lo = ia < lo ? ia : lo, lo = ib < lo ? ib : lo, hi = ia > hi ? ia : hi, hi = ib > hi ? ib : hi;
    if (LAST) {
        z->ia = ia, z->ib = ib, z->r = fb(rr), z->ima = fb(ima), z->imb = fb(imb), z->k = fb(kk);
        st4u(z->a, A), st4u(z->br, Br), st4u(z->b2, B2);
    }
    return true;
}
}  // namespace
#endif

extern "C" void cloth_link_81c86720(ClothLink *b) {
#if LINK_SIMD
    begin(b);
    const float s0 = bf(b->s0);
    if (!okf(s0)) return;
    uint8_t *const pos = b->pos;
    const uint8_t *const pdata = b->pdata, *const rec = b->rec;
    const uint32_t n = b->n, fz = b->fz ? 1u : 0u;
    const bool fastw = (b->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    uint32_t lo = 0xffffffffu, hi = 0, i = 0, wfl = 0;
    for (; i + 1 < n; i++)
        if (!record<false>(pos, pdata, rec + (size_t)12 * i, s0, fz, fastw, wfl, nullptr, lo, hi)) goto out;
    if (i < n && record<true>(pos, pdata, rec + (size_t)12 * i, s0, fz, fastw, wfl, &b->last, lo, hi)) i++;
out:
    b->done = i;
    b->fpsr = (i && b->fz ? 0x80u : 0u) | (wfl & ~b->fpsr_in);
    b->slot_lo = lo, b->slot_hi = hi;
#else
    cloth_link_81c86720_scalar(b);
#endif
}

/* ---- HOS_CLOTH_DECLINES: record i's first failing check (cloth_why.h) ------------------------------------------------ */
/* The scalar kernel's link, its checks named, in its order and with its arithmetic (rsq's too); nothing is written. */
extern "C" int cloth_link_81c86720_why(const ClothLink *b, uint32_t i, ClothWhy *out) {
    ClothWhyFirst W(out);
    const float s0 = bf(b->s0);
    W.f(s0, "s0 (v0)");
    if (W.hit || i >= b->n) return W.hit;
    const uint8_t *r = b->rec + (size_t)12 * i;
    const uint32_t ib = ld16(r + 2), ia = ld16(r);
    float B[4], A[4], D[4];
    memcpy(B, b->pos + 16 * ib, 16), memcpy(A, b->pos + 16 * ia, 16);
    float SQ[4];
    for (int q = 0; q < 4; q++) {
        W.f(A[q], "A", q), W.f(B[q], "B", q);
        D[q] = B[q] - A[q];
        SQ[q] = D[q] * D[q];
        W.p(D[q], "D = B-A", q), W.f(SQ[q], "D^2", q);
    }
    const float s01 = SQ[0] + SQ[1], L = s01 + SQ[2];
    W.f(s01, "D^2 partial sum"), W.f(L, "L = |D|^2");
    float rr = 0.0f;
    if (L > 0.0f) {   /* (rsq) */
        const float v = bf(frsqrte_bits(fb(L)));
        const float e = v * v;
        const double le = (double)L * (double)e;
        W.flag(!(le >= 0.125 && le <= 8.0), CW_RSQRTS, "L*e (rsqrt step)", -1, L);
#if LINK_FRSQRTS_FMA
        const float s = __builtin_fmaf(-L, e, 3.0f) * 0.5f;
#else
        const float s = (float)(3.0 - le) * 0.5f;
#endif
        rr = v * s;
        W.f(e, "e = FRSQRTE(L)^2"), W.f(s, "FRSQRTS(L, e)"), W.f(rr, "r = rsqrt(L)");
        W.flag(uz(e, v, v) != 0, CW_UFLOW, "e = FRSQRTE(L)^2", -1, e), W.flag(uz(rr, v, s) != 0, CW_UFLOW, "r = rsqrt(L)", -1, rr);
    }
    const float len = L * rr;
    const float ima = ld1(b->pdata + 16 * ia + 4), imb = ld1(b->pdata + 16 * ib + 4);
    const float rl = ld1(r + 4), kk = ld1(r + 8);
    W.f(len, "len = L*r"), W.p(ima, "invmass a"), W.p(imb, "invmass b"), W.f(rl, "rest length"), W.f(kk, "stiffness");
    W.p(rr, "r = rsqrt(L)");
    W.flag(uz(len, L, rr) != 0, CW_UFLOW, "len = L*r", -1, len);
    const float dif = len - rl;
    float DN[4];
    for (int q = 0; q < 4; q++) DN[q] = D[q] * rr, W.p(DN[q], "D*r", q);
    const float c1 = dif * kk, cc = c1 * s0;
    W.f(dif, "len - rest"), W.f(c1, "(len - rest)*k"), W.p(cc, "cc = (len - rest)*k*s0");
    W.flag(uz(c1, dif, kk) != 0, CW_UFLOW, "(len - rest)*k", -1, c1), W.flag(uz(cc, c1, s0) != 0, CW_UFLOW, "cc = (len - rest)*k*s0", -1, cc);
    float TB[4], A2[4], Br[4];
    for (int q = 0; q < 4; q++) {
        const float T = DN[q] * cc, TA = T * ima;
        TB[q] = T * imb, A2[q] = A[q] + TA;
        W.p(T, "T = D*r*cc", q), W.f(TA, "T*invmass a", q), W.f(TB[q], "T*invmass b", q), W.f(A2[q], "A + T*invmass a", q);
    }
    memcpy(Br, ib == ia ? A2 : B, 16);
    for (int q = 0; q < 4; q++) W.f(Br[q] - TB[q], "B - T*invmass b", q);
    return W.hit;
}
