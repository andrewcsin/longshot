/* Native kernel for the loop of f_81c88940, the tether pass (see cloth_tether.h).

   One record, as the loop body at 0x81c88ae0 does it (x10 = the record + 4):
     i = u16 [rec], j = u16 [rec+2], rest = f32 [rec+4] (ld1r, two lanes), stiff = f32 [rec+8] (ld1r, two lanes)
     Pj = slot j, Pi = slot i, D = Pj - Pi, SQ = D*D (4 lanes), L = (SQ0 + SQ1) + SQ2 (two identical lanes)
     r = L > 0x007fffff ? FRSQRTE, x*x, FRSQRTS, x*step : 0, len = L*r
     m = FMIN(rest - len, +0), DD = D*r, g = (stiff * m) * s0, DELTA = DD * g, slot j = Pj + DELTA
   The class as cloth_anchor.cpp, on lanes 0-2 and the scalars; m is rest - len or +0, so it is in the class when
   rest - len is. Flags: none but IXC, and IDC per record under FZ (the compare with the subnormal constant).
   Lane 3: D.w = Pj.w - Pi.w, SQ.w = D.w^2 (its flags only), DD.w = D.w*r, DELTA.w = DD.w*g, Pj.w + DELTA.w stored; r and g
   are lanes 0-2's scalars (in the class). Where a lane 3 value leaves the class the record is still done: lane 3 as the
   Arm computes it (cloth_wlane.hpp: the vector's own lane with its NaNs made the default NaN where that is proven, else
   w_lane), its flags reported in `fpsr` unless the guest FPSR has them already. */
#include "cloth_tether.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
inline void begin(ClothTether *t) {
    t->done = 0;
    t->fpsr = 0;
    t->slot_lo = 0xffffffffu;
    t->slot_hi = 0;
}
/* lane 3 of a record (the w lane: the game computes it and its flags count, so it is computed too), the same
   operations as the other lanes, in the game's order: the stored Pj.w (v1) and DELTA.w (v2) */
struct TetherW { uint32_t p2, delta; };
inline TetherW w_lane(uint32_t pj, uint32_t pi, uint32_t r, uint32_t g, uint32_t fz, uint32_t &fl) {
    using namespace cw;
    const uint32_t d = arm_sub(pj, pi, fz, fl);
    (void)arm_mul(d, d, fz, fl);
    const uint32_t dd = arm_mul(d, r, fz, fl);
    const uint32_t delta = arm_mul(dd, g, fz, fl);
    return {arm_add(pj, delta, fz, fl), delta};
}
}  // namespace

extern "C" void cloth_tether_81c88940_scalar(ClothTether *t) {
    begin(t);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
    return;
#endif
    if (!in_r_bits(t->s0)) return;
    const float s0 = bf(t->s0);
    for (uint32_t k = 0; k < t->n; k++) {
        const uint8_t *r = t->rec + (size_t)12 * k;
        const uint32_t i = ld16(r), j = ld16(r + 2);
        const float rest = ld1(r + 4), stiff = ld1(r + 8);
        uint8_t *pj = t->pos + 16 * (size_t)j;
        const uint8_t *pi = t->pos + 16 * (size_t)i;
        float Pj[4], Pi[4], D[4], SQ[4];
        memcpy(Pj, pj, 16), memcpy(Pi, pi, 16);
        unsigned bad = 0, badw = 0;
#define CK(x) (bad |= !in_r(x))
#define CKQ(x, q) ((q) < 3 ? bad |= !in_r(x) : badw |= !in_r(x))   /* (lane 3: done the Arm's way when out of the class) */
        CK(rest), CK(stiff);
        for (int q = 0; q < 4; q++) {
            D[q] = Pj[q] - Pi[q], SQ[q] = D[q] * D[q];   /* (SQ lane 3: computed, used by nothing) */
            CKQ(Pj[q], q), CKQ(Pi[q], q), CKQ(D[q], q);
        }
        const float L01 = SQ[0] + SQ[1], L = L01 + SQ[2];
        CK(SQ[0]), CK(SQ[1]), CK(SQ[2]), CK(L01), CK(L);
        const float rr = rsq_step(L, bad);
        const float len = L * rr;
        CK(rr), CK(len);
        const float e = rest - len;
        CK(e);
        const float m = fmin_arm(e, 0.0f);
        float DD[4];
        for (int q = 0; q < 4; q++) DD[q] = D[q] * rr, CKQ(DD[q], q);
        const float f = stiff * m, g = f * s0;
        CK(f), CK(g);
        float delta[4], P2[4];
        for (int q = 0; q < 4; q++) delta[q] = DD[q] * g, CKQ(delta[q], q), P2[q] = Pj[q] + delta[q];
#undef CK
#undef CKQ
        if (bad) return;
        if (badw) {
            uint32_t fl = 0;
            const TetherW w = w_lane(fb(Pj[3]), fb(Pi[3]), fb(rr), fb(g), t->fz ? 1u : 0u, fl);
            P2[3] = bf(w.p2), delta[3] = bf(w.delta);
            t->fpsr |= fl & ~t->fpsr_in;
        }
        memcpy(pj, P2, 16);
        if (t->fz) t->fpsr |= 0x80u;
        note_slot(t->slot_lo, t->slot_hi, j);
        t->done = k + 1;
        if (k + 1 == t->n) {
            ClothTetherLast *z = &t->last;
            z->i = i, z->j = j;
            for (int q = 0; q < 4; q++) z->P2[q] = fb(P2[q]), z->delta[q] = fb(delta[q]);
            z->g = fb(g), z->len = fb(len), z->r = fb(rr), z->stiff = fb(stiff);
        }
    }
}

extern "C" void cloth_tether_81c88940(ClothTether *t) {
#if KC_SIMD
    begin(t);
    if (!in_r_bits(t->s0)) return;
    const float s0 = bf(t->s0);
    const uint32_t n = t->n, fz = t->fz ? 1u : 0u;
    const bool fastw = (t->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    uint8_t *const pos = t->pos;
    uint32_t lo = t->slot_lo, hi = t->slot_hi, done = 0, wfl = 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t *r = t->rec + (size_t)12 * k;
        const uint32_t i = ld16(r), j = ld16(r + 2);
        const float rest = ld1(r + 4), stiff = ld1(r + 8);
        uint8_t *pj = pos + 16 * (size_t)j;
        const __m128 Pj = ld4(pj), Pi = ld4(pos + 16 * (size_t)i);
        const __m128 D = _mm_sub_ps(Pj, Pi), SQ = _mm_mul_ps(D, D);
        const float L01 = lane0(SQ) + lane1(SQ), L = L01 + lane2(SQ);
        unsigned bad = 0;
        const float rr = rsq_step(L, bad);
        const float len = L * rr;
        const float e = rest - len;
        const float m = fmin_arm(e, 0.0f);
        const float f = stiff * m, g = f * s0;
        const __m128 DD = _mm_mul_ps(D, _mm_set1_ps(rr));
        const __m128 DELTA = _mm_mul_ps(DD, _mm_set1_ps(g));
        __m128 P2 = _mm_add_ps(Pj, DELTA), DELTAo = DELTA;
        Checks c, v;   /* (c: the scalars, every lane; v: the 4-lane values, lane 3 apart) */
        c.reset(), v.reset();
        v.add(Pj), v.add(Pi), v.add(D), v.add(_mm_blend_ps(SQ, _mm_setzero_ps(), 8));
        c.add(_mm_setr_ps(L01, L, rr, len)), c.add(_mm_setr_ps(rest, stiff, e, f)), c.add(_mm_set_ss(g));
        v.add(DD), v.add(DELTA);
        const int mv = v.mask();
        if (bad || !c.ok() || (mv & 0x0fff) != 0x0fff) break;
        if (__builtin_expect(mv != 0xffff, 0)) {   /* lane 3 out of the class (cloth_wlane.hpp) */
            const uint32_t pj3 = cw::lane3(Pj), pi3 = cw::lane3(Pi);
            if (fastw && cw::canon_in(pj3) && cw::canon_in(pi3) &&
                (!fz || (cw::fz_safe_min3(v.mn) && cw::fz_safe(cw::lane3(P2))))) {
                P2 = cw::w_canon(P2), DELTAo = cw::w_canon(DELTA);
            } else {
                const TetherW w = w_lane(pj3, pi3, fb(rr), fb(g), fz, wfl);
                P2 = cw::with3(P2, w.p2), DELTAo = cw::with3(DELTA, w.delta);
            }
        }
        kc::st4(pj, P2);
        if (j < lo) lo = j;
        if (j > hi) hi = j;
        done = k + 1;
        if (done == n) {
            ClothTetherLast *z = &t->last;
            z->i = i, z->j = j;
            st4u(z->P2, P2), st4u(z->delta, DELTAo);
            z->g = fb(g), z->len = fb(len), z->r = fb(rr), z->stiff = fb(stiff);
        }
    }
    t->done = done, t->slot_lo = lo, t->slot_hi = hi;
    if (done && t->fz) t->fpsr |= 0x80u;
    t->fpsr |= wfl & ~t->fpsr_in;
#else
    cloth_tether_81c88940_scalar(t);
#endif
}

/* ---- HOS_CLOTH_DECLINES: record k's first failing check (cloth_why.h) ------------------------------------------------ */
/* The scalar kernel's record, its checks named, in its order and with its arithmetic; nothing is written. */
extern "C" int cloth_tether_81c88940_why(const ClothTether *t, uint32_t k, ClothWhy *out) {
    ClothWhyFirst W(out);
    W.r(bf(t->s0), "s0 (v0)");
    if (W.hit || k >= t->n) return W.hit;
    const float s0 = bf(t->s0);
    const uint8_t *r = t->rec + (size_t)12 * k;
    const uint32_t i = ld16(r), j = ld16(r + 2);
    const float rest = ld1(r + 4), stiff = ld1(r + 8);
    float Pj[4], Pi[4], D[4], SQ[4];
    memcpy(Pj, t->pos + 16 * (size_t)j, 16), memcpy(Pi, t->pos + 16 * (size_t)i, 16);
    W.r(rest, "rest"), W.r(stiff, "stiffness");
    for (int q = 0; q < 4; q++) {
        D[q] = Pj[q] - Pi[q], SQ[q] = D[q] * D[q];
        W.r(Pj[q], "Pj", q), W.r(Pi[q], "Pi", q), W.r(D[q], "D = Pj-Pi", q);
    }
    const float L01 = SQ[0] + SQ[1], L = L01 + SQ[2];
    W.r(SQ[0], "D^2", 0), W.r(SQ[1], "D^2", 1), W.r(SQ[2], "D^2", 2), W.r(L01, "D^2 partial sum"), W.r(L, "L = |D|^2");
    unsigned bad = 0;
    const float rr = rsq_step(L, bad);
    W.flag(bad != 0, CW_RSQRTS, "L*e (rsqrt step)", -1, L);
    const float len = L * rr;
    W.r(rr, "r = rsqrt(L)"), W.r(len, "len = L*r");
    const float e = rest - len;
    W.r(e, "rest - len");
    const float m = fmin_arm(e, 0.0f);
    float DD[4];
    for (int q = 0; q < 4; q++) DD[q] = D[q] * rr, W.r(DD[q], "D*r", q);
    const float f = stiff * m, g = f * s0;
    W.r(f, "stiffness*min(rest - len, 0)"), W.r(g, "g = stiffness*min(rest - len, 0)*s0");
    for (int q = 0; q < 4; q++) W.r(DD[q] * g, "D*r*g", q);
    return W.hit;
}
