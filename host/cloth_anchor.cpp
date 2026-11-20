/* Native kernel for f_81c7bd00, the skinned-anchor distance pass (see cloth_anchor.h).

   One record, as the game's loop body does it (V1 at 0x81c7bd60; the other three loops differ only where marked):
     p = u16 [rec], a = u16 [rec+2], rad = f32 [rec+4] (20-byte records: st = f32 [rec+0x10])
     V = 16 bytes at anchor + stride*a (lanes x, y, z used)
     T0 = c0*V.x, T1 = c1*V.y, T2 = c2*V.z (4 lanes each), W = ((c3 + T0) + T1) + T2
     P = slot p, D = eps + (P - W), SQ = D*D, L = (SQ0 + SQ1) + SQ2 (two identical lanes)
     r = L > 0x007fffff ? FRSQRTE, x*x, FRSQRTS, x*step : 0
     scaled: rad' = sel * rad (sel = the scale's x, or +0 where it is negative), else rad' = rad
     k = s0 (16-byte records) or s0 * st (20-byte records)
     e = (rad' - L*r) * k, c_j = FMIN(e, v2_j), DELTA = (D*r) * (c0, c1, c0, c1), slot p = P + DELTA
   Every float operation of a record (all lanes, the unused lane 3 too) must have operands in the class (zero or
   magnitude in [2^-63, 2^63)), checked on the inputs and on every result used again; FMIN's operands need only be
   non-NaN, non-subnormal (e is a product of class values: normal or zero; v2 is checked at entry). Flags: none but IXC,
   and IDC per record under FZ (the compare with the subnormal constant flushes it). */
#include "cloth_anchor.h"
#include "cloth_common.hpp"

using namespace kc;

namespace {

inline void begin(ClothAnchor *a) {
    a->done = 0;
    a->fpsr = 0;
    a->slot_lo = 0xffffffffu;
    a->slot_hi = 0;
}

bool entry_ok(const ClothAnchor *a) {
    for (int q = 0; q < 16; q++) if (!in_r_bits(a->m[q])) return false;
    for (int q = 0; q < 4; q++) if (!in_r_bits(a->eps[q])) return false;
    if (!plain_bits(a->v2[0]) || !plain_bits(a->v2[1])) return false;
    if (!in_r_bits(a->s0)) return false;
    if (a->scaled && !in_r_bits(a->sel)) return false;
    return true;
}

/* ---- scalar: the instructions in order --------------------------------------------------------------------------- */
template <bool S20, bool SCALED>
void run_scalar(ClothAnchor *a) {
    float M[16], EPS[4];
    for (int q = 0; q < 16; q++) M[q] = bf(a->m[q]);
    for (int q = 0; q < 4; q++) EPS[q] = bf(a->eps[q]);
    const float v2[2] = {bf(a->v2[0]), bf(a->v2[1])}, s0 = bf(a->s0), sel = bf(a->sel);
    const uint32_t fzflag = a->fz ? 0x80u : 0u;
    const uint32_t size = S20 ? 20u : 16u;
    for (uint32_t i = 0; i < a->n; i++) {
        const uint8_t *r = a->rec + (size_t)size * i;
        const uint32_t p = ld16(r), av = ld16(r + 2);
        const float rad = ld1(r + 4), st = S20 ? ld1(r + 16) : 0.0f;
        const uint8_t *ap = a->anchor + (size_t)a->stride * av;
        const float vx = ld1(ap), vy = ld1(ap + 4), vz = ld1(ap + 8);
        uint8_t *pp = a->pos + 16 * (size_t)p;
        float P[4];
        memcpy(P, pp, 16);
        unsigned bad = 0;
#define CK(x) (bad |= !in_r(x))
        CK(vx), CK(vy), CK(vz), CK(rad);
        if (S20) CK(st);
        float D[4], sq[4];
        for (int q = 0; q < 4; q++) {
            const float t0 = M[q] * vx, t1 = M[4 + q] * vy, t2 = M[8 + q] * vz;
            const float w1 = M[12 + q] + t0, w2 = w1 + t1, W = w2 + t2;
            const float d1 = P[q] - W;
            D[q] = EPS[q] + d1;
            sq[q] = D[q] * D[q];   /* (lane 3: computed, used by nothing) */
            CK(P[q]), CK(t0), CK(t1), CK(t2), CK(w1), CK(w2), CK(W), CK(d1), CK(D[q]);
        }
        const float L01 = sq[0] + sq[1], L = L01 + sq[2];
        CK(sq[0]), CK(sq[1]), CK(sq[2]), CK(L01), CK(L);
        const float rr = rsq_step(L, bad);
        CK(rr);
        const float radp = SCALED ? sel * rad : rad;
        const float len = L * rr;
        CK(radp), CK(len);
        float DD[4];
        for (int q = 0; q < 4; q++) DD[q] = D[q] * rr, CK(DD[q]);
        const float e = radp - len;
        const float k = S20 ? s0 * st : s0;
        CK(e), CK(k);
        const float ek = e * k;   /* (a product of two class values: normal or zero; only an FMIN operand) */
        const float c0 = fmin_arm(ek, v2[0]), c1 = fmin_arm(ek, v2[1]);
        CK(c0), CK(c1);
        const float cc[4] = {c0, c1, c0, c1};
        float delta[4], P2[4];
        for (int q = 0; q < 4; q++) delta[q] = DD[q] * cc[q], CK(delta[q]), P2[q] = P[q] + delta[q];
#undef CK
        if (bad) return;
        memcpy(pp, P2, 16);
        a->fpsr |= fzflag;
        note_slot(a->slot_lo, a->slot_hi, p);
        a->done = i + 1;
        if (i + 1 == a->n) {
            ClothAnchorLast *z = &a->last;
            z->p = p;
            for (int q = 0; q < 4; q++) z->P2[q] = fb(P2[q]), z->delta[q] = fb(delta[q]), z->cc[q] = fb(cc[q]);
            z->r = fb(rr), z->rad = fb(rad), z->radp = fb(radp), z->k = fb(k);
        }
    }
}

#if KC_SIMD
/* ---- SSE4.1: the same operands in each IEEE operation, the checks packed ------------------------------------------ */
template <bool S20, bool SCALED>
void run_simd(ClothAnchor *a) {
    const __m128 C0 = ld4u(a->m), C1 = ld4u(a->m + 4), C2 = ld4u(a->m + 8), C3 = ld4u(a->m + 12), EPS = ld4u(a->eps);
    const __m128 V2 = _mm_castsi128_ps(_mm_setr_epi32((int)a->v2[0], (int)a->v2[1], (int)a->v2[0], (int)a->v2[1]));
    const float s0 = bf(a->s0), sel = bf(a->sel);
    const uint32_t fzflag = a->fz ? 0x80u : 0u;
    const uint32_t size = S20 ? 20u : 16u, n = a->n, stride = a->stride;
    uint8_t *const pos = a->pos;
    const uint8_t *const anchor = a->anchor;
    uint32_t lo = a->slot_lo, hi = a->slot_hi;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *r = a->rec + (size_t)size * i;
        const uint32_t p = ld16(r), av = ld16(r + 2);
        const float rad = ld1(r + 4), st = S20 ? ld1(r + 16) : 0.0f;
        const __m128 V = ld4(anchor + (size_t)stride * av);
        uint8_t *pp = pos + 16 * (size_t)p;
        const __m128 P = ld4(pp);
        Checks k;
        k.reset();
        unsigned bad = 0;
        k.add(_mm_blend_ps(V, _mm_setzero_ps(), 8)), k.add(P);
        const __m128 T0 = _mm_mul_ps(C0, KC_SPLAT(V, 0)), T1 = _mm_mul_ps(C1, KC_SPLAT(V, 1)), T2 = _mm_mul_ps(C2, KC_SPLAT(V, 2));
        const __m128 W1 = _mm_add_ps(C3, T0), W2 = _mm_add_ps(W1, T1), W = _mm_add_ps(W2, T2);
        const __m128 D1 = _mm_sub_ps(P, W), D = _mm_add_ps(EPS, D1);
        const __m128 SQ = _mm_mul_ps(D, D);
        k.add(T0), k.add(T1), k.add(T2), k.add(W1), k.add(W2), k.add(W), k.add(D1), k.add(D);
        k.add(_mm_blend_ps(SQ, _mm_setzero_ps(), 8));
        const float L01 = lane0(SQ) + lane1(SQ), L = L01 + lane2(SQ);
        const float rr = rsq_step(L, bad);
        const float radp = SCALED ? sel * rad : rad;
        const float len = L * rr;
        const float e = radp - len;
        const float kk = S20 ? s0 * st : s0;
        k.add(_mm_setr_ps(L01, L, rr, radp)), k.add(_mm_setr_ps(len, e, kk, S20 ? st : rad));
        if (S20) k.add(_mm_set_ss(rad));
        const float ek = e * kk;
        const __m128 CC = fmin_arm4(_mm_set1_ps(ek), V2);
        const __m128 DD = _mm_mul_ps(D, _mm_set1_ps(rr));
        const __m128 DELTA = _mm_mul_ps(DD, CC);
        const __m128 P2 = _mm_add_ps(P, DELTA);
        k.add(CC), k.add(DD), k.add(DELTA);
        if (bad || !k.ok()) break;
        st4(pp, P2);
        if (p < lo) lo = p;
        if (p > hi) hi = p;
        a->done = i + 1;
        if (i + 1 == n) {
            ClothAnchorLast *z = &a->last;
            z->p = p;
            st4u(z->P2, P2), st4u(z->delta, DELTA), st4u(z->cc, CC);
            z->r = fb(rr), z->rad = fb(rad), z->radp = fb(radp), z->k = fb(kk);
        }
    }
    a->slot_lo = lo, a->slot_hi = hi;
    if (a->done) a->fpsr |= fzflag;
}
#endif

}  // namespace

extern "C" int cloth_anchor_81c7bd00_entry_ok(const ClothAnchor *a) { return entry_ok(a); }

extern "C" void cloth_anchor_81c7bd00_scalar(ClothAnchor *a) {
    begin(a);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
    return;   /* (x87-style excess precision: nothing proven) */
#endif
    if (!entry_ok(a) || (a->size != 16 && a->size != 20)) return;
    if (a->size == 20) a->scaled ? run_scalar<true, true>(a) : run_scalar<true, false>(a);
    else a->scaled ? run_scalar<false, true>(a) : run_scalar<false, false>(a);
}

extern "C" void cloth_anchor_81c7bd00(ClothAnchor *a) {
#if KC_SIMD
    begin(a);
    if (!entry_ok(a) || (a->size != 16 && a->size != 20)) return;
    if (a->size == 20) a->scaled ? run_simd<true, true>(a) : run_simd<true, false>(a);
    else a->scaled ? run_simd<false, true>(a) : run_simd<false, false>(a);
#else
    cloth_anchor_81c7bd00_scalar(a);
#endif
}

/* ---- HOS_CLOTH_DECLINES: record i's first failing check (cloth_why.h) ------------------------------------------------ */
/* entry_ok, then run_scalar's record (both lists, scaled or not), its checks named, in its order and with its
   arithmetic; nothing is written. P is the particle's slot, V the anchor vertex, c0..c3 the skin matrix's columns. */
extern "C" int cloth_anchor_81c7bd00_why(const ClothAnchor *a, uint32_t i, ClothWhy *out) {
    ClothWhyFirst W(out);
    static const char *const MN[4] = {"matrix c0 [x3+0x90]", "matrix c1 [x3+0xa0]", "matrix c2 [x3+0xb0]", "matrix c3 [x3+0xc0]"};
    for (int q = 0; q < 16; q++) W.r(bf(a->m[q]), MN[q >> 2], q & 3);
    for (int q = 0; q < 4; q++) W.r(bf(a->eps[q]), "eps table+0x270", q);
    W.plain(bf(a->v2[0]), "v2 table+0x50", 0), W.plain(bf(a->v2[1]), "v2 table+0x50", 1);
    W.r(bf(a->s0), "s0 = [x0+0x6c]*[x4]");
    if (a->scaled) W.r(bf(a->sel), "sel = scale x");
    if (!W.hit && a->size != 16 && a->size != 20) W.set("record size", -1, CW_ORDER, a->size);
    if (W.hit || i >= a->n) return W.hit;
    const bool s20 = a->size == 20, scaled = a->scaled != 0;
    const float v2[2] = {bf(a->v2[0]), bf(a->v2[1])}, s0 = bf(a->s0), sel = bf(a->sel);
    float M[16], EPS[4];
    for (int q = 0; q < 16; q++) M[q] = bf(a->m[q]);
    for (int q = 0; q < 4; q++) EPS[q] = bf(a->eps[q]);
    const uint8_t *r = a->rec + (size_t)a->size * i;
    const uint32_t p = ld16(r), av = ld16(r + 2);
    const float rad = ld1(r + 4), st = s20 ? ld1(r + 16) : 0.0f;
    const uint8_t *ap = a->anchor + (size_t)a->stride * av;
    const float vx = ld1(ap), vy = ld1(ap + 4), vz = ld1(ap + 8);
    float P[4];
    memcpy(P, a->pos + 16 * (size_t)p, 16);
    W.r(vx, "V", 0), W.r(vy, "V", 1), W.r(vz, "V", 2), W.r(rad, "radius");
    if (s20) W.r(st, "stiffness");
    float D[4], sq[4];
    for (int q = 0; q < 4; q++) {
        const float t0 = M[q] * vx, t1 = M[4 + q] * vy, t2 = M[8 + q] * vz;
        const float w1 = M[12 + q] + t0, w2 = w1 + t1, Wv = w2 + t2;
        const float d1 = P[q] - Wv;
        D[q] = EPS[q] + d1;
        sq[q] = D[q] * D[q];
        W.r(P[q], "P", q), W.r(t0, "c0*V.x", q), W.r(t1, "c1*V.y", q), W.r(t2, "c2*V.z", q), W.r(w1, "c3 + c0*V.x", q);
        W.r(w2, "c3 + c0*V.x + c1*V.y", q), W.r(Wv, "W (the skinned vertex)", q), W.r(d1, "P - W", q);
        W.r(D[q], "D = eps + (P - W)", q);
    }
    const float L01 = sq[0] + sq[1], L = L01 + sq[2];
    W.r(sq[0], "D^2", 0), W.r(sq[1], "D^2", 1), W.r(sq[2], "D^2", 2), W.r(L01, "D^2 partial sum"), W.r(L, "L = |D|^2");
    unsigned bad = 0;
    const float rr = rsq_step(L, bad);
    W.flag(bad != 0, CW_RSQRTS, "L*e (rsqrt step)", -1, L);
    W.r(rr, "r = rsqrt(L)");
    const float radp = scaled ? sel * rad : rad;
    const float len = L * rr;
    W.r(radp, "radius'"), W.r(len, "len = L*r");
    float DD[4];
    for (int q = 0; q < 4; q++) DD[q] = D[q] * rr, W.r(DD[q], "D*r", q);
    const float e = radp - len;
    const float k = s20 ? s0 * st : s0;
    W.r(e, "radius' - len"), W.r(k, s20 ? "k = s0*stiffness" : "k = s0");
    const float ek = e * k;
    const float c0 = fmin_arm(ek, v2[0]), c1 = fmin_arm(ek, v2[1]);
    W.r(c0, "c = FMIN((radius' - len)*k, v2)", 0), W.r(c1, "c = FMIN((radius' - len)*k, v2)", 1);
    const float cc[4] = {c0, c1, c0, c1};
    for (int q = 0; q < 4; q++) W.r(DD[q] * cc[q], "D*r*c", q);
    return W.hit;
}
