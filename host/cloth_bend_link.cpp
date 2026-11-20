/* Native kernel for the loop of f_81c7d2e0, the bend link pass of the game's Havok cloth (see cloth_bend_link.h).

   What the game's loop does (0x81c7d468..0x81c7d558, read from its instructions): for each
   of n 20-byte links (u16 p1 at +0, p2 at +2; floats lo +4, hi +8, k_lo +0xc, k_hi +0x10) it loads the 4-float
   positions P2 = [x23 + 16*p2], P1 = [x23 + 16*p1] and computes
     d = P2 - P1 (4 lanes), q = d*d (4 lanes), L = (q.x + q.y) + q.z
     r = L > tiny ? rsqrt(L) : 0, len = L*r                  (tiny = 0x007fffff; rsqrt = FRSQRTE, x*x, FRSQRTS, x*step)
     a = max(c, lo - len), b = max(c, len - hi)              (FMAX, 2 lanes; c = v16, the game's (0, 0))
     corr = ((b*k_hi) - (a*k_lo)) * s0                       (2 lanes; lanes 2/3 of the 4-lane uses repeat 0/1)
     dn = (d*r) * corr, then m1 = [x24 + 16*p1 + 4], m2 = [x24 + 16*p2 + 4]
     P1 += dn*m1 -> stored; P2 = reload(P2) - dn*m2 -> stored  (the reload sees P1's store when p1 == p2)
   Lanes 0/1 of the 2-lane values differ only through c. All four position lanes (w too) take part, so lane 3's flags
   count. "tiny": with FZ clear L > tiny means L >= FLT_MIN; with FZ set the constant is flushed (IDC on every link)
   and it means L > 0. In the class below both mean L != 0.

   Exactness. The hook only calls this under RECOMP_FPX_OPEN (RMode nearest, no DN/AHP/FZ16/AFP/traps, FPSR.IXC set).
   A link is done only when every operand of every float operation it executes (all lanes the Arm code computes) is
   zero or of magnitude in R = [2^-63, 2^63) (bits 0x20000000..0x5effffff). Then: a product of two R values lies in
   [2^-126, 2^126), normal; a nonzero sum or difference of two R values is a multiple of 2^-86 and below 2^64, normal;
   zeros are exact (a zero operand; a sum of opposites: +0 in both). So no result is tiny, infinite or NaN, IEEE
   round-to-nearest gives the Arm bits, FZ has nothing to flush, and the only flags are IXC (already set) and IDC under
   FZ (the compare with the subnormal constant), which `fpsr` reports. FMAX of two non-NaN values: the larger; of two
   zeros, +0 unless both are -0 (the bitwise AND), as the Arm pseudocode. c and s0 must be in R or zero.
   FRSQRTE: the architecture's 8-bit estimate, exactly (the Arm pseudocode's RecipSqrtEstimate table; the same table as
   cloth_bend.cpp's, checked there).
   FRSQRTS(L, e) = round((3 - L*e) / 2), fused: with FMA3 fmaf(-L, e, 3) * 0.5f; without, (float)(3.0 - (double)L*e)
   * 0.5f, exact when L*e is in [1/8, 8] (the product is exact in binary64, 3 - L*e then too; one rounding to binary32;
   halving is exact). L*e is ~1 by the estimate's accuracy; outside [1/8, 8] the link is declined.
   CPUs: the vector kernel needs SSE4.1 (x86-64-v2), chosen at compile time; FMA3 only speeds up FRSQRTS; the scalar
   kernel runs on any IEEE host with FLT_EVAL_METHOD 0. */
#include "cloth_bend_link.h"
#include <float.h>
#include <string.h>
#if defined(__SSE4_1__)
#include <smmintrin.h>
#define CLOTH_SIMD 1
#else
#define CLOTH_SIMD 0
#endif

#include "cloth_wlane.hpp"

#if defined(__FAST_MATH__)
#error "cloth_bend_link.cpp must not be built with -ffast-math: it relies on IEEE arithmetic"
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
/* zero, or magnitude in [2^-63, 2^63) */
inline bool in_r(float x) { const uint32_t a = fb(x) & 0x7fffffffu; return a == 0 || a - 0x20000000u < 0x3f000000u; }
inline bool entry_ok(const ClothBendLink *b) {
    return in_r(bf(b->c[0])) && in_r(bf(b->c[1])) && in_r(bf(b->s0));
}
/* FMAX of two non-NaN floats, as the Arm pseudocode (FPMax): the larger; two zeros: +0 unless both are -0 */
inline float fmax_arm(float a, float b) {
    if (a == b) return bf(fb(a) & fb(b));
    return a > b ? a : b;
}

#if defined(__FMA__) && !defined(CLOTH_NO_FMA)
#define CLOTH_FRSQRTS_FMA 1
#else
#define CLOTH_FRSQRTS_FMA 0
#endif
/* r = v*FRSQRTS(L, v*v), v = FRSQRTE(L); L > 0 and in R here (anything else declines through the checks) */
inline float rsq_step(float L, unsigned &bad) {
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

inline void begin(ClothBendLink *b) {
    b->done = 0;
    b->fpsr = 0;
    b->slot_lo = 0xffffffffu;
    b->slot_hi = 0;
}
inline void note_slots(ClothBendLink *b, uint32_t p1, uint32_t p2) {
    const uint32_t lo = p1 < p2 ? p1 : p2, hi = p1 < p2 ? p2 : p1;
    if (lo < b->slot_lo) b->slot_lo = lo;
    if (hi > b->slot_hi) b->slot_hi = hi;
}

/* Lane 3 (w) feeds no other lane (read: d^2's lane 3 is summed into nothing; r, corr, m1, m2 come from lanes 0-2 and the
   link). The class is held on lanes 0-2 and the scalars; where a lane 3 value leaves it the link is still done, lane 3 as
   the Arm computes it (cloth_wlane.hpp: the vector's own lane with its NaNs made the default NaN where that is proven,
   else w_lane), its flags reported in `fpsr` unless the guest FPSR has them already.
   w_lane: the Arm's operations in the loop's order (0x81c7d498 fsub, 0x81c7d49c fmul, 0x81c7d4f0 fmul, 0x81c7d520 fmul by
   corr's lane 1 (lanes 2/3 repeat corr's 0/1), 0x81c7d52c fmul, 0x81c7d530 fadd, 0x81c7d53c fmul, the reload, 0x81c7d544
   fsub): P1'.w, P2'.w (stored; P2'.w also v1's) and dv2.w (v2's) */
struct BendLinkW { uint32_t p1n, p2n, dv2; };
inline BendLinkW w_lane(uint32_t p1, uint32_t p2, bool alias, uint32_t r, uint32_t corr1, uint32_t m1, uint32_t m2, uint32_t fz,
                        uint32_t &fl) {
    using namespace cw;
    const uint32_t d = arm_sub(p2, p1, fz, fl);
    (void)arm_mul(d, d, fz, fl);
    const uint32_t dn = arm_mul(d, r, fz, fl);
    const uint32_t dn2 = arm_mul(dn, corr1, fz, fl);
    const uint32_t p1n = arm_add(p1, arm_mul(dn2, m1, fz, fl), fz, fl);
    const uint32_t dv2 = arm_mul(dn2, m2, fz, fl);
    return {p1n, arm_sub(alias ? p1n : p2, dv2, fz, fl), dv2};
}

}  // namespace

extern "C" uint32_t cloth_link_frsqrte32(uint32_t bits) { return frsqrte_bits(bits); }
extern "C" int cloth_link_81c7d2e0_has_simd(void) { return CLOTH_SIMD; }

/* ---- the scalar kernel: the instructions in order, lane by lane ----------------------------------------------------- */
extern "C" void cloth_link_81c7d2e0_scalar(ClothBendLink *b) {
    begin(b);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
    return;   /* (x87-style excess precision: nothing proven) */
#endif
    if (!entry_ok(b)) return;
    const float c[2] = {bf(b->c[0]), bf(b->c[1])}, s0 = bf(b->s0);
    const uint32_t fzflag = b->fz ? 0x80u : 0u;
    for (uint32_t i = 0; i < b->n; i++) {
        const uint8_t *r = b->rec + (size_t)20 * i;
        const uint32_t p2 = ld16(r + 2), p1 = ld16(r);
        uint8_t *q2 = b->pos + 16 * p2, *q1 = b->pos + 16 * p1;
        float P2[4], P1[4];
        memcpy(P2, q2, 16), memcpy(P1, q1, 16);
        unsigned bad = 0, badw = 0;
#define CK(x) (bad |= !in_r(x))
#define CKQ(x, q) ((q) < 3 ? bad |= !in_r(x) : badw |= !in_r(x))   /* (lane 3: done the Arm's way when out of the class) */
        float d[4], sq[4];
        for (int k = 0; k < 4; k++) {
            CKQ(P1[k], k), CKQ(P2[k], k);
            d[k] = P2[k] - P1[k];
            sq[k] = d[k] * d[k];
            CKQ(d[k], k), CKQ(sq[k], k);
        }
        const float S = sq[0] + sq[1], L = S + sq[2];
        CK(S), CK(L);
        const float rr = L > 0.0f ? rsq_step(L, bad) : 0.0f;
        const float len = L * rr;
        CK(rr), CK(len);
        const float lo = ld1(r + 4), hi = ld1(r + 8);
        CK(lo), CK(hi);
        float dn[4];
        for (int k = 0; k < 4; k++) dn[k] = d[k] * rr, CKQ(dn[k], k);
        const float klo = ld1(r + 12), khi = ld1(r + 16);
        CK(klo), CK(khi);
        float as[2], corr[2];
        for (int j = 0; j < 2; j++) {
            const float a0 = lo - len, b0 = len - hi;
            CK(a0), CK(b0);
            const float a = fmax_arm(c[j], a0), bb = fmax_arm(c[j], b0);
            as[j] = a * klo;
            const float bs = bb * khi, df = bs - as[j];
            corr[j] = df * s0;
            CK(as[j]), CK(bs), CK(df), CK(corr[j]);
        }
        float dn2[4];
        for (int k = 0; k < 4; k++) dn2[k] = dn[k] * corr[k & 1], CKQ(dn2[k], k);
        const float m1 = ld1(b->pdata + 16 * p1 + 4), m2 = ld1(b->pdata + 16 * p2 + 4);
        CK(m1), CK(m2);
        float P1n[4], dv2[4], P2r[4], P2n[4];
        for (int k = 0; k < 4; k++) {
            const float dv1 = dn2[k] * m1;
            CKQ(dv1, k);
            P1n[k] = P1[k] + dv1;
            dv2[k] = dn2[k] * m2;
            CKQ(dv2[k], k);
        }
        /* the reload: p2's slot reads back p1's store when they are the same slot */
        memcpy(P2r, p1 == p2 ? P1n : P2, 16);
        for (int k = 0; k < 4; k++) CKQ(P2r[k], k), P2n[k] = P2r[k] - dv2[k];
#undef CK
#undef CKQ
        if (bad) return;
        if (badw) {
            uint32_t fl = 0;
            const BendLinkW w = w_lane(fb(P1[3]), fb(P2[3]), p1 == p2, fb(rr), fb(corr[1]), fb(m1), fb(m2), b->fz ? 1u : 0u, fl);
            P1n[3] = bf(w.p1n), P2n[3] = bf(w.p2n), dv2[3] = bf(w.dv2);
            b->fpsr |= fl & ~b->fpsr_in;
        }
        memcpy(q1, P1n, 16);
        memcpy(q2, P2n, 16);
        b->fpsr |= fzflag;
        note_slots(b, p1, p2);
        b->done = i + 1;
        if (i + 1 == b->n) {
            ClothBendLinkLast *z = &b->last;
            z->p1 = p1, z->p2 = p2;
            for (int k = 0; k < 4; k++) z->v1[k] = fb(P2n[k]), z->v2[k] = fb(dv2[k]);
            z->m2 = fb(m2), z->r = fb(rr), z->v5[0] = fb(as[0]), z->v5[1] = fb(as[1]);
            z->k_lo = fb(klo), z->k_hi = fb(khi);
        }
    }
}

/* ---- the SSE4.1 kernel ----------------------------------------------------------------------------------------------- */
#if CLOTH_SIMD
namespace {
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
inline __m128 ld4(const uint8_t *p) { return _mm_loadu_ps((const float *)(const void *)p); }
inline void st4(uint8_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }
inline void st4u(uint32_t *p, __m128 v) { _mm_storeu_ps((float *)(void *)p, v); }
/* FMAX lane by lane for non-NaN lanes (Arm FPMax): equal lanes (two zeros, or the same value) give the AND */
inline __m128 fmax4(__m128 a, __m128 b) { return _mm_blendv_ps(_mm_max_ps(a, b), _mm_and_ps(a, b), _mm_cmpeq_ps(a, b)); }

template <bool LAST>
inline __attribute__((always_inline)) bool link(ClothBendLink *b, uint32_t i, __m128 C, __m128 S0, uint32_t fzflag,
                                                  bool fastw, uint32_t &wfl) {
    const uint8_t *r = b->rec + (size_t)20 * i;
    const uint32_t p2 = ld16(r + 2), p1 = ld16(r);
    uint8_t *q2 = b->pos + 16 * p2, *q1 = b->pos + 16 * p1;
    const __m128 P2 = ld4(q2), P1 = ld4(q1);
    Checks k, v;   /* (k: the scalars, every lane; v: the 4-lane values, lane 3 apart) */
    k.reset(), v.reset();
    unsigned bad = 0;
    const __m128 D = _mm_sub_ps(P2, P1);
    const __m128 SQ = _mm_mul_ps(D, D);
    v.add(P1), v.add(P2), v.add(D), v.add(SQ);
    const __m128 Sv = _mm_add_ss(SQ, _mm_shuffle_ps(SQ, SQ, _MM_SHUFFLE(1, 1, 1, 1)));
    const __m128 Lv = _mm_add_ss(Sv, _mm_movehl_ps(SQ, SQ));
    const float L = _mm_cvtss_f32(Lv);
    const float rr = L > 0.0f ? rsq_step(L, bad) : 0.0f;
    const float len = L * rr;
    const float lo = ld1(r + 4), hi = ld1(r + 8), klo = ld1(r + 12), khi = ld1(r + 16);
    k.add(_mm_setr_ps(_mm_cvtss_f32(Sv), L, rr, len)), k.add(_mm_setr_ps(lo, hi, klo, khi));
    const __m128 R = _mm_set1_ps(rr);
    const __m128 DN = _mm_mul_ps(D, R);
    /* (lo - len, lo - len, len - hi, len - hi), then FMAX(c, .), times (k_lo, k_lo, k_hi, k_hi) */
    const __m128 AB = _mm_sub_ps(_mm_setr_ps(lo, lo, len, len), _mm_setr_ps(len, len, hi, hi));
    const __m128 SS = _mm_mul_ps(fmax4(C, AB), _mm_setr_ps(klo, klo, khi, khi));
    const __m128 DF = _mm_sub_ps(_mm_movehl_ps(SS, SS), SS);   /* lanes 0/1: b*k_hi - a*k_lo */
    const __m128 CR = _mm_mul_ps(DF, S0);                      /* lanes 0/1: corr */
    const __m128 CORR = _mm_movelh_ps(CR, CR);
    const __m128 DN2 = _mm_mul_ps(DN, CORR);
    const float m1 = ld1(b->pdata + 16 * p1 + 4), m2 = ld1(b->pdata + 16 * p2 + 4);
    const __m128 DV1 = _mm_mul_ps(DN2, _mm_set1_ps(m1));
    __m128 P1n = _mm_add_ps(P1, DV1);
    __m128 DV2 = _mm_mul_ps(DN2, _mm_set1_ps(m2));
    v.add(DN), k.add(AB), k.add(SS), k.add(_mm_movelh_ps(DF, CR)), v.add(DN2), v.add(DV1), v.add(DV2);
    k.add(_mm_setr_ps(m1, m2, 0.0f, 0.0f));
    __m128 P2r = P2;
    if (__builtin_expect(p1 == p2, 0)) P2r = P1n, v.add(P1n);
    __m128 P2n = _mm_sub_ps(P2r, DV2);
    const int mv = v.mask();
    if (bad || !k.ok() || (mv & 0x0fff) != 0x0fff) return false;
    if (__builtin_expect(mv != 0xffff, 0)) {   /* lane 3 out of the class (cloth_wlane.hpp) */
        const uint32_t p13 = cw::lane3(P1), p23 = cw::lane3(P2);
        if (fastw && cw::canon_in(p13) && cw::canon_in(p23) &&
            (!b->fz || (cw::fz_safe_min3(v.mn) && cw::fz_safe(cw::lane3(P1n)) && cw::fz_safe(cw::lane3(P2n))))) {
            P1n = cw::w_canon(P1n), P2n = cw::w_canon(P2n), DV2 = cw::w_canon(DV2);
        } else {
            const BendLinkW w = w_lane(p13, p23, p1 == p2, fb(rr), (uint32_t)_mm_extract_ps(CR, 1), fb(m1), fb(m2),
                                       b->fz ? 1u : 0u, wfl);
            P1n = cw::with3(P1n, w.p1n), P2n = cw::with3(P2n, w.p2n), DV2 = cw::with3(DV2, w.dv2);
        }
    }
    st4(q1, P1n);
    st4(q2, P2n);
    b->fpsr |= fzflag;
    note_slots(b, p1, p2);
    if (LAST) {
        ClothBendLinkLast *z = &b->last;
        z->p1 = p1, z->p2 = p2;
        st4u(z->v1, P2n), st4u(z->v2, DV2);
        uint32_t s[4];
        st4u(s, SS);
        z->v5[0] = s[0], z->v5[1] = s[1];
        z->m2 = fb(m2), z->r = fb(rr), z->k_lo = fb(klo), z->k_hi = fb(khi);
    }
    return true;
}
}  // namespace
#endif

extern "C" void cloth_link_81c7d2e0(ClothBendLink *b) {
#if CLOTH_SIMD
    begin(b);
    if (!entry_ok(b)) return;
    const __m128 C = _mm_castsi128_ps(_mm_setr_epi32((int)b->c[0], (int)b->c[1], (int)b->c[0], (int)b->c[1]));
    const __m128 S0 = _mm_set1_ps(bf(b->s0));
    const uint32_t fzflag = b->fz ? 0x80u : 0u;
    const bool fastw = (b->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    const uint32_t n = b->n;
    uint32_t i = 0, wfl = 0;
    for (; i + 1 < n; i++)
        if (!link<false>(b, i, C, S0, fzflag, fastw, wfl)) break;
    if (i + 1 == n && link<true>(b, i, C, S0, fzflag, fastw, wfl)) i++;
    b->done = i;
    b->fpsr |= wfl & ~b->fpsr_in;
#else
    cloth_link_81c7d2e0_scalar(b);
#endif
}

/* ---- HOS_CLOTH_DECLINES: link i's first failing check (cloth_why.h) -------------------------------------------------- */
/* The scalar kernel's link, its checks named, in its order and with its arithmetic; nothing is written. */
extern "C" int cloth_link_81c7d2e0_why(const ClothBendLink *b, uint32_t i, ClothWhy *out) {
    ClothWhyFirst W(out);
    W.r(bf(b->c[0]), "c table+0x50", 0), W.r(bf(b->c[1]), "c table+0x50", 1), W.r(bf(b->s0), "s0 (v0)");   /* (entry_ok) */
    if (W.hit || i >= b->n) return W.hit;
    const float c[2] = {bf(b->c[0]), bf(b->c[1])}, s0 = bf(b->s0);
    const uint8_t *r = b->rec + (size_t)20 * i;
    const uint32_t p2 = ld16(r + 2), p1 = ld16(r);
    float P2[4], P1[4];
    memcpy(P2, b->pos + 16 * p2, 16), memcpy(P1, b->pos + 16 * p1, 16);
    float d[4];
    for (int k = 0; k < 4; k++) {
        W.r(P1[k], "P1", k), W.r(P2[k], "P2", k);
        d[k] = P2[k] - P1[k];
        W.r(d[k], "d = P2-P1", k), W.r(d[k] * d[k], "d^2", k);
    }
    const float S = d[0] * d[0] + d[1] * d[1], L = S + d[2] * d[2];
    W.r(S, "d^2 partial sum"), W.r(L, "L = |d|^2");
    unsigned bad = 0;
    const float rr = L > 0.0f ? rsq_step(L, bad) : 0.0f;
    W.flag(bad != 0, CW_RSQRTS, "L*e (rsqrt step)", -1, L);
    const float len = L * rr;
    W.r(rr, "r = rsqrt(L)"), W.r(len, "len = L*r");
    const float lo = ld1(r + 4), hi = ld1(r + 8);
    W.r(lo, "lo (min length)"), W.r(hi, "hi (max length)");
    for (int k = 0; k < 4; k++) W.r(d[k] * rr, "d*r", k);
    const float klo = ld1(r + 12), khi = ld1(r + 16);
    W.r(klo, "k_lo"), W.r(khi, "k_hi");
    float corr[2];
    for (int j = 0; j < 2; j++) {
        const float a0 = lo - len, b0 = len - hi;
        W.r(a0, "lo - len", j), W.r(b0, "len - hi", j);
        const float a = fmax_arm(c[j], a0), bb = fmax_arm(c[j], b0);
        const float as = a * klo, bs = bb * khi, df = bs - as;
        corr[j] = df * s0;
        W.r(as, "max(c, lo - len)*k_lo", j), W.r(bs, "max(c, len - hi)*k_hi", j), W.r(df, "the two's difference", j);
        W.r(corr[j], "corr = difference*s0", j);
    }
    float dn2[4];
    for (int k = 0; k < 4; k++) dn2[k] = (d[k] * rr) * corr[k & 1], W.r(dn2[k], "d*r*corr", k);
    const float m1 = ld1(b->pdata + 16 * p1 + 4), m2 = ld1(b->pdata + 16 * p2 + 4);
    W.r(m1, "invmass p1"), W.r(m2, "invmass p2");
    float P1n[4], P2r[4];
    for (int k = 0; k < 4; k++) {
        const float dv1 = dn2[k] * m1;
        W.r(dv1, "d*r*corr*invmass p1", k);
        P1n[k] = P1[k] + dv1;
        W.r(dn2[k] * m2, "d*r*corr*invmass p2", k);
    }
    memcpy(P2r, p1 == p2 ? P1n : P2, 16);
    for (int k = 0; k < 4; k++) W.r(P2r[k], "P2 reloaded", k);
    return W.hit;
}
