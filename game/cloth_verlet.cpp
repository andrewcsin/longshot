/* Native kernel for the Verlet loop of f_81c66a60, hclSimulateOperator::_integrateTask (see cloth_verlet.h).

   The loop, as the image has it (registers at its exit are what the hook hands back):
     81c66ec8  ldr x8,[sp,#8]; add w9,w25,#3; cmp w25,#0; csel w11,w9,w25,lt; ldr x9,[x22,#0x30]; ldr x10,[x8,#0x40];
               ldr x8,[x22,#0x20]; cmp w25,#4; b.lt 81c66fe0; asr w12,w11,#2; mov x11,x21
     81c66f00  (four particles, p0..p3, loads before stores) ldp s0,s1 / s2,s3 / s4,s5 / s7,s16 = s_a, s_b of p0..p3;
               ldr q6,[x23] = G; g_k = G * s_a(k) (v0, v2, v4, v6); ldp q7,q17,[x11] = A0, A1; ldp q18,q19,[x8,#0x20] =
               cur2, cur3; t1_1 = A1 + g1 (v2); t1_0 = A0 + g0 (v0); ldp q7,q17,[x11,#0x20] = A2, A3; ldp q20,q21,[x9,#0x20]
               = prev2, prev3; d2 = cur2 - prev2 (v20); t1_3 = A3 + g3 (v6); t2_0 = t1_0 * s_b0 (v0); t1_2 = A2 + g2 (v4);
               ldp q7,q17,[x8] = cur0, cur1; t2_1 = t1_1 * s_b1 (v1); ldp q2,q3,[x9] = prev0, prev1; d1 (v3); d3 (v21);
               d0 (v2); t3_0 = t2_0 * v22[0] (v0); t3_1 (v1); e1 = v23 * d1 (v3); e2 (v20); e0 (v2); e3 (v21);
               t2_2 = t1_2 * s_b2 (v4); n1 = cur1 + e1 (v3); t2_3 = t1_3 * s_b3 (v5); n0 = cur0 + e0 (v2); n2 = cur2 + e2
               (v6); n3 = cur3 + e3 (v16); new1 = n1 + t3_1 (v1); new0 = n0 + t3_0 (v0); stp q0,q1,[x8]; t3_2 (v0);
               t3_3 (v1); new2 = n2 + t3_2 (v0); new3 = n3 + t3_3 (v1); stp q0,q1,[x8,#0x20]; x8 += 64; stp q7,q17,[x9];
               stp q18,q19,[x9,#0x20]; x9 += 64; (x10, x11 += 64 above) b.ne 81c66f00
     81c66fd4  ands w12,w28,#3; b.ne 81c66fec; b 81c670b0      (81c66fe0: mov x11,x21; ands w12,w28,#3; b.eq 81c670b0)
     81c66fec  (one particle at offset 0, 0x10, 0x20 of x8 .. x11, `cmp w12,#1; b.eq 81c670b0` and `cmp w12,#2; b.eq`
               between them) ldr q0,[x23] = G; ldp s1,s2,[x10] = s_a, s_b; g = G * s_a (v0); ldr q3,[x8] = cur;
               ldr q1,[x9] = prev; ldr q4,[x11] = A; d = cur - prev (v1); t1 = A + g (v0); e = v23 * d (v1);
               t2 = t1 * s_b (v0); n = cur + e (v1); t3 = t2 * v22[0] (v0); new = n + t3 (v0); str q0,[x8]; str q3,[x9]
   So at the exit, after a four-wide pass: v0 = new2, v1 = new3, v2 = n0, v3 = n1, v4 = t2_2, v5 = t2_3, v6 = n2, v7 = cur0,
   v16 = n3, v17 = cur1, v18 = cur2, v19 = cur3, v20 = e2, v21 = e3 of the last four; then a single particle's leaves
   v0 = new, v1 = n, v2 = s_b (lane 0, the rest zero), v3 = cur, v4 = A. A register no particle wrote keeps its value.

   Exactness: cloth_verlet.h (the ways R, W and A). */
#include "cloth_verlet.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
inline uint32_t ld32u(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* one particle's values, lane by lane (bits) */
struct Part {
    uint32_t cur[4], acc[4], sb, t2[4], e[4], n[4], nw[4];
};

/* the registers a particle leaves: `j` its place among the four of a four-wide pass, -1 a single one */
inline void keep(ClothVerlet *a, int j, const Part &p) {
    auto put = [&](int k, const uint32_t *v) { memcpy(a->v[k], v, 16), a->set |= 1u << k; };
    switch (j) {
    case 0: put(2, p.n), put(7, p.cur); break;
    case 1: put(3, p.n), put(9, p.cur); break;
    case 2: put(0, p.nw), put(4, p.t2), put(6, p.n), put(10, p.cur), put(12, p.e); break;
    case 3: put(1, p.nw), put(5, p.t2), put(8, p.n), put(11, p.cur), put(13, p.e); break;
    default: {
        const uint32_t sb[4] = {p.sb, 0, 0, 0};
        put(0, p.nw), put(1, p.n), put(2, sb), put(3, p.cur), put(4, p.acc);
    }
    }
}

/* particle i by the Arm's operations; its stores made */
inline void part_arm(ClothVerlet *a, size_t i, const uint32_t G[4], Part &p, uint32_t &fl) {
    using namespace cw;
    const uint32_t fz = a->fz ? 1u : 0u;
    const uint32_t sa = ld32u(a->sab + 16 * i), sb = ld32u(a->sab + 16 * i + 4);
    uint8_t *cp = a->cur + 16 * i, *pp = a->prev + 16 * i;
    p.sb = sb;
    for (int q = 0; q < 4; q++) {
        p.cur[q] = ld32u(cp + 4 * q), p.acc[q] = ld32u(a->acc + 16 * i + 4 * q);
        const uint32_t prev = ld32u(pp + 4 * q);
        const uint32_t g = arm_mul(G[q], sa, fz, fl);
        const uint32_t t1 = arm_add(p.acc[q], g, fz, fl);
        p.t2[q] = arm_mul(t1, sb, fz, fl);
        const uint32_t t3 = arm_mul(p.t2[q], a->dt2, fz, fl);
        const uint32_t d = arm_sub(p.cur[q], prev, fz, fl);
        p.e[q] = arm_mul(a->damp[q], d, fz, fl);
        p.n[q] = arm_add(p.cur[q], p.e[q], fz, fl);
        p.nw[q] = arm_add(p.n[q], t3, fz, fl);
    }
    memcpy(cp, p.nw, 16), memcpy(pp, p.cur, 16);
}

inline int place(const ClothVerlet *a, size_t i) { return i < 4 * (size_t)a->n4 ? (int)(i & 3) : -1; }
}  // namespace

extern "C" void cloth_verlet_81c66a60_scalar(ClothVerlet *a) {
    uint32_t fl = 0, G[4];
    memcpy(G, a->g, 16);
    a->set = 0, a->slow = 0, a->wway = 0;
    const size_t n = 4 * (size_t)a->n4 + a->rest;
    for (size_t i = 0; i < n; i++) {
        Part p;
        part_arm(a, i, G, p, fl);
        keep(a, place(a, i), p);
        a->slow++;
    }
    a->fpsr = fl & ~a->fpsr_in & ~(uint32_t)cw::IXC;
}

#if KC_SIMD
namespace {
/* the values' accumulators: |bits| max, |bits| - 1 min (a zero wraps), and a NaN read that is not the default NaN */
struct Acc {
    __m128i mx, mn, odd;
    inline void reset() { mx = _mm_setzero_si128(), mn = _mm_set1_epi32(-1), odd = _mm_setzero_si128(); }
    inline void val(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline void in(__m128 v) {   /* a value read: also its NaN */
        const __m128i b = _mm_castps_si128(v), a = _mm_and_si128(b, _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
        odd = _mm_or_si128(odd, _mm_andnot_si128(_mm_cmpeq_epi32(b, _mm_set1_epi32((int)cw::DEFAULT_NAN)),
                                                 _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000))));
    }
    /* R: every value zero or in [2^-63, 2^63) */
    inline bool r() const {
        const __m128i hi = _mm_set1_epi32(0x5effffff), lo = _mm_set1_epi32(0x1fffffff);
        return _mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi),
                                               _mm_cmpeq_epi32(_mm_min_epu32(mn, lo), lo))) == 0xffff;
    }
    /* W's conditions on the values: no NaN read but the default one; under FZ nothing of magnitude 0 < |v| <= 2^-126 */
    inline bool w(bool fz) const {
        if (!_mm_testz_si128(odd, odd)) return false;
        if (!fz) return true;
        const __m128i t = _mm_set1_epi32(0x00800000);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(mn, t), mn)) == 0xffff;
    }
};
inline void st16(uint32_t *d, __m128 v) { _mm_storeu_ps((float *)(void *)d, v); }
}  // namespace

extern "C" void cloth_verlet_81c66a60(ClothVerlet *a) {
    const bool fz = a->fz != 0, wflags = (a->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    uint32_t fl = 0, G[4];
    memcpy(G, a->g, 16);
    a->set = 0, a->slow = 0, a->wway = 0;
    const __m128 g4 = ld4(a->g), damp = ld4u(a->damp), dt2 = _mm_castsi128_ps(_mm_set1_epi32((int)a->dt2));
    Acc cst;   /* (the call's constants: G, damp, dt2 as the loop uses them; a conjunction, so checked once) */
    cst.reset(), cst.in(g4), cst.in(damp), cst.in(_mm_castsi128_ps(_mm_cvtsi32_si128((int)a->dt2)));
    const bool cst_r = cst.r(), cst_w = wflags && cst.w(fz);
    const size_t n = 4 * (size_t)a->n4 + a->rest, q0 = a->n4 ? 4 * (size_t)a->n4 - 4 : 0, q1 = 4 * (size_t)a->n4;
    for (size_t i = 0; i < n; i++) {
        uint8_t *cp = a->cur + 16 * i, *pp = a->prev + 16 * i;
        const uint8_t *sp = a->sab + 16 * i;
        const __m128 cur = ld4(cp), prev = ld4(pp), acc = ld4(a->acc + 16 * i);
        const __m128 ab = _mm_castpd_ps(_mm_load_sd((const double *)(const void *)sp));   /* s_a, s_b, 0, 0 */
        const __m128 sa = KC_SPLAT(ab, 0), sb = KC_SPLAT(ab, 1);
        const __m128 g = _mm_mul_ps(g4, sa);
        const __m128 t1 = _mm_add_ps(acc, g);
        const __m128 t2 = _mm_mul_ps(t1, sb);
        const __m128 t3 = _mm_mul_ps(t2, dt2);
        const __m128 d = _mm_sub_ps(cur, prev);
        const __m128 e = _mm_mul_ps(damp, d);
        const __m128 nn = _mm_add_ps(cur, e);
        const __m128 nw = _mm_add_ps(nn, t3);
        Acc k;
        k.reset();
        k.in(cur), k.in(prev), k.in(acc), k.in(ab);
        k.val(g), k.val(t1), k.val(t2), k.val(t3), k.val(d), k.val(e), k.val(nn), k.val(nw);
        /* (only the last four-wide pass and the last particle leave registers) */
        const bool kp = (i >= q0 && i < q1) || i + 1 == n;
        Part p;
        if (cst_r && k.r()) {   /* R: the vector's own bits */
            st4(cp, nw), st4(pp, cur);
            if (kp) st16(p.cur, cur), st16(p.acc, acc), st16(p.t2, t2), st16(p.e, e), st16(p.n, nn), st16(p.nw, nw);
        } else if (cst_w && k.w(fz)) {   /* W: the vector's values, every NaN the default one */
            const __m128 nwc = cw::w_canon(nw);
            st4(cp, nwc), st4(pp, cur);
            if (kp)
                st16(p.cur, cur), st16(p.acc, acc), st16(p.t2, cw::w_canon(t2)), st16(p.e, cw::w_canon(e)),
                    st16(p.n, cw::w_canon(nn)), st16(p.nw, nwc);
            a->wway++;
        } else {   /* A: the Arm's operations */
            part_arm(a, i, G, p, fl);
            a->slow++;
        }
        if (kp) p.sb = (uint32_t)_mm_extract_ps(ab, 1), keep(a, place(a, i), p);
    }
    a->fpsr = fl & ~a->fpsr_in & ~(uint32_t)cw::IXC;
}
#else
extern "C" void cloth_verlet_81c66a60(ClothVerlet *a) { cloth_verlet_81c66a60_scalar(a); }
#endif
