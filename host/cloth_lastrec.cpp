/* (longshot) The batch kernels' last record of 16 particles with its whole exit state (see cloth_lastrec.h): an evaluator
   of the tables step10_gen.py read from the routine's instructions (cloth_lastrec_tables.h). Built with -ffp-contract=off
   (the pragmas below hold it).

   Two ways to run one algorithm: an SSE4.1 vector (a node's value for a group of four particles in one register) and a
   plain lane-by-lane vector (the reference, and what a build without SSE4.1 runs). Both take the same records and give the
   same bits: every float operation is IEEE round to nearest on values of the class cloth_lastrec.h names (then the Arm's
   result), every NaN made 0x7fc00000 as it is made (the Arm's NaNs are all that one here: DN off passes the operand's,
   which is that one, and an invalid operation gives it), FMIN / FMAX / FRSQRTE / FRSQRTS / the compares emulated. */
#include "cloth_lastrec.h"
#include "cloth_common.hpp"
#include <string.h>

#if defined(__FAST_MATH__)
#error "the cloth kernels must not be built with -ffast-math: they rely on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#include "cloth_lastrec_tables.h"

namespace {

using kc::bf;
using kc::fb;

constexpr uint32_t QNAN = 0x7fc00000u;
enum { MAX_PF = 320, MAX_RL = 8192, MAX_SH = 64, MAX_ST = 64 };
/* PF ops (step10_gen.py PF_CODE) */
enum { P_P, P_Q, P_R, P_F, P_EPS, P_ONE, P_SH, P_C, P_FADD, P_FSUB, P_FMUL, P_FMAX, P_FMIN, P_FRSQRTS, P_FRSQRTE, P_FCMGE,
       P_FCMLT0, P_BIC, P_AND, P_ORR };
/* RL ops (RL_CODE) */
enum { R_PF, R_IDX, R_IN, R_SH, R_C, R_LSL, R_ADD, R_ZX32, R_ZX16, R_CAT64, R_LD, R_ADDV, R_ORR, R_AND, R_FADD, R_FSUB,
       R_FMUL, R_LO32, R_HI32 };

inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
inline uint32_t canon1(uint32_t u) { return (u & 0x7fffffffu) > 0x7f800000u ? QNAN : u; }
inline uint32_t flush1(uint32_t u, int fz) { return fz && !(u & 0x7f800000u) ? (u & 0x80000000u) : u; }

uint32_t rsqrte1(uint32_t u, uint32_t &bad) {
    if ((u & 0x7fffffffu) > 0x7f800000u) return QNAN;
    if (u == 0) return 0x7f800000u;
    if (u == 0x7f800000u) return 0;
    if ((u >> 23) == 0 || (u >> 31)) { bad = 1; return QNAN; }   /* subnormal, negative (and -0): not handled */
    return kc::frsqrte_bits(u);
}
float rsqrts1(float a, float b, uint32_t &bad) {
    if (a != a || b != b) return bf(QNAN);
    const uint32_t ua = fb(a) & 0x7fffffffu, ub = fb(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0) || (ua == 0 && ub == 0x7f800000u)) return 1.5f;
    const double p = (double)a * (double)b;
    if (!(p >= 0.125 && p <= 8.0)) { bad = 1; return 0.0f; }
    return (float)(3.0 - p) * 0.5f;
}

/* ---- the lane-by-lane vector ---------------------------------------------------------------------------------------- */
struct OpsS {
    struct V { uint32_t u[4]; };
    uint32_t mn[4], bad;
    void reset() { mn[0] = mn[1] = mn[2] = mn[3] = 0xffffffffu, bad = 0; }
    static V make(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return V{{a, b, c, d}}; }
    static V set1(uint32_t a) { return make(a, a, a, a); }
    static V load(const uint8_t *p) { V v; memcpy(v.u, p, 16); return v; }
    static void put(uint32_t *p, const V &v) { memcpy(p, v.u, 16); }
    void check(const V &v) {
        for (int i = 0; i < 4; i++) {
            const uint32_t a = (v.u[i] & 0x7fffffffu) - 1u;
            if (a < mn[i]) mn[i] = a;
        }
    }
    void read(const V &v) {
        check(v);
        for (int i = 0; i < 4; i++)
            if ((v.u[i] & 0x7fffffffu) > 0x7f800000u && v.u[i] != QNAN) bad = 1;
    }
    bool ok(int fz) const {
        if (bad) return false;
        if (!fz) return true;
        for (int i = 0; i < 4; i++)
            if (mn[i] < 0x00800000u) return false;
        return true;
    }
    template <class F> static V map2(const V &a, const V &b, F f) {
        V r;
        for (int i = 0; i < 4; i++) r.u[i] = f(a.u[i], b.u[i]);
        return r;
    }
    static V add(const V &a, const V &b) { return map2(a, b, [](uint32_t x, uint32_t y) { return canon1(fb(bf(x) + bf(y))); }); }
    static V sub(const V &a, const V &b) { return map2(a, b, [](uint32_t x, uint32_t y) { return canon1(fb(bf(x) - bf(y))); }); }
    static V mul(const V &a, const V &b) { return map2(a, b, [](uint32_t x, uint32_t y) { return canon1(fb(bf(x) * bf(y))); }); }
    static V fmax(const V &a, const V &b) {
        return map2(a, b, [](uint32_t x, uint32_t y) {
            const float p = bf(x), q = bf(y);
            if (p != p || q != q) return QNAN;
            return p > q ? x : q > p ? y : (x & y);   /* (equal: +0 of +0 and -0) */
        });
    }
    static V fmin(const V &a, const V &b) {
        return map2(a, b, [](uint32_t x, uint32_t y) {
            const float p = bf(x), q = bf(y);
            if (p != p || q != q) return QNAN;
            return p < q ? x : q < p ? y : (x | y);   /* (equal: -0 of +0 and -0) */
        });
    }
    V rsqrts(const V &a, const V &b) {
        V r;
        for (int i = 0; i < 4; i++) r.u[i] = canon1(fb(rsqrts1(bf(a.u[i]), bf(b.u[i]), bad)));
        return r;
    }
    V rsqrte(const V &a) {
        V r;
        for (int i = 0; i < 4; i++) r.u[i] = rsqrte1(a.u[i], bad);
        return r;
    }
    static V cmpge(const V &a, const V &b, int fz) {
        return map2(a, b, [fz](uint32_t x, uint32_t y) { return bf(flush1(x, fz)) >= bf(flush1(y, fz)) ? 0xffffffffu : 0u; });
    }
    static V cmplt0(const V &a, int fz) {
        V r;
        for (int i = 0; i < 4; i++) r.u[i] = bf(flush1(a.u[i], fz)) < 0.0f ? 0xffffffffu : 0u;
        return r;
    }
    static V bic(const V &a, const V &m) { return map2(a, m, [](uint32_t x, uint32_t y) { return x & ~y; }); }
    static V band(const V &a, const V &b) { return map2(a, b, [](uint32_t x, uint32_t y) { return x & y; }); }
    static V bor(const V &a, const V &b) { return map2(a, b, [](uint32_t x, uint32_t y) { return x | y; }); }
};

#if KC_SIMD
/* ---- the SSE4.1 vector ---------------------------------------------------------------------------------------------- */
struct OpsV {
    using V = __m128;
    __m128i mn, badv;
    uint32_t bad;
    void reset() { mn = _mm_set1_epi32(-1), badv = _mm_setzero_si128(), bad = 0; }
    static V make(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        return _mm_castsi128_ps(_mm_setr_epi32((int)a, (int)b, (int)c, (int)d));
    }
    static V set1(uint32_t a) { return _mm_castsi128_ps(_mm_set1_epi32((int)a)); }
    static V load(const uint8_t *p) { return _mm_loadu_ps((const float *)(const void *)p); }
    static void put(uint32_t *p, const V &v) { _mm_storeu_ps((float *)(void *)p, v); }
    static V canon(const V &v) { return _mm_blendv_ps(v, set1(QNAN), _mm_cmpunord_ps(v, v)); }
    void check(const V &v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    void read(const V &v) {
        check(v);
        const __m128i u = _mm_castps_si128(v);
        const __m128i a = _mm_and_si128(u, _mm_set1_epi32(0x7fffffff));
        const __m128i nan = _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000));
        badv = _mm_or_si128(badv, _mm_andnot_si128(_mm_cmpeq_epi32(u, _mm_set1_epi32((int)QNAN)), nan));
    }
    bool ok(int fz) const {
        if (bad || !_mm_testz_si128(badv, badv)) return false;
        if (!fz) return true;
        const __m128i lo = _mm_set1_epi32(0x00800000);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(mn, lo), mn)) == 0xffff;
    }
    static V add(const V &a, const V &b) { return canon(_mm_add_ps(a, b)); }
    static V sub(const V &a, const V &b) { return canon(_mm_sub_ps(a, b)); }
    static V mul(const V &a, const V &b) { return canon(_mm_mul_ps(a, b)); }
    static V fmax(const V &a, const V &b) {
        const V r = _mm_blendv_ps(_mm_max_ps(a, b), _mm_and_ps(a, b), _mm_cmpeq_ps(a, b));
        return _mm_blendv_ps(r, set1(QNAN), _mm_cmpunord_ps(a, b));
    }
    static V fmin(const V &a, const V &b) {
        const V r = _mm_blendv_ps(_mm_min_ps(a, b), _mm_or_ps(a, b), _mm_cmpeq_ps(a, b));
        return _mm_blendv_ps(r, set1(QNAN), _mm_cmpunord_ps(a, b));
    }
    V rsqrte(const V &a) {
        alignas(16) uint32_t u[4];
        _mm_store_ps((float *)(void *)u, a);
        for (int i = 0; i < 4; i++) u[i] = rsqrte1(u[i], bad);
        return _mm_load_ps((const float *)(const void *)u);
    }
    /* FRSQRTS: (3 - a b) / 2 rounded once, exact in binary64 for a b in [1/8, 8]; a NaN operand: a NaN; inf and 0: 1.5 */
    V rsqrts(const V &a, const V &b) {
        const __m128d p0 = _mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b));
        const __m128d p1 = _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b)));
        const __m128d lo = _mm_set1_pd(0.125), hi = _mm_set1_pd(8.0), three = _mm_set1_pd(3.0);
        const __m128 inm = _mm_shuffle_ps(_mm_castpd_ps(_mm_and_pd(_mm_cmpge_pd(p0, lo), _mm_cmple_pd(p0, hi))),
                                          _mm_castpd_ps(_mm_and_pd(_mm_cmpge_pd(p1, lo), _mm_cmple_pd(p1, hi))),
                                          _MM_SHUFFLE(2, 0, 2, 0));
        const __m128 s = _mm_mul_ps(_mm_movelh_ps(_mm_cvtpd_ps(_mm_sub_pd(three, p0)), _mm_cvtpd_ps(_mm_sub_pd(three, p1))),
                                    _mm_set1_ps(0.5f));
        const __m128 nan = _mm_or_ps(_mm_cmpunord_ps(a, a), _mm_cmpunord_ps(b, b));
        const __m128i ia = _mm_and_si128(_mm_castps_si128(a), _mm_set1_epi32(0x7fffffff));
        const __m128i ib = _mm_and_si128(_mm_castps_si128(b), _mm_set1_epi32(0x7fffffff));
        const __m128i inf = _mm_set1_epi32(0x7f800000), z = _mm_setzero_si128();
        const __m128 infzero = _mm_castsi128_ps(_mm_or_si128(
            _mm_and_si128(_mm_cmpeq_epi32(ia, inf), _mm_cmpeq_epi32(ib, z)),
            _mm_and_si128(_mm_cmpeq_epi32(ia, z), _mm_cmpeq_epi32(ib, inf))));
        V r = _mm_blendv_ps(s, _mm_set1_ps(1.5f), infzero);
        r = _mm_blendv_ps(r, set1(QNAN), nan);
        const __m128 handled = _mm_or_ps(_mm_or_ps(inm, nan), infzero);
        badv = _mm_or_si128(badv, _mm_castps_si128(_mm_xor_ps(handled, _mm_castsi128_ps(_mm_set1_epi32(-1)))));
        return r;
    }
    static V flush(const V &a, int fz) {
        if (!fz) return a;
        const __m128i u = _mm_castps_si128(a);
        const __m128i sub = _mm_cmpeq_epi32(_mm_and_si128(u, _mm_set1_epi32(0x7f800000)), _mm_setzero_si128());
        return _mm_castsi128_ps(_mm_blendv_epi8(u, _mm_and_si128(u, _mm_set1_epi32((int)0x80000000u)), sub));
    }
    static V cmpge(const V &a, const V &b, int fz) { return _mm_cmpge_ps(flush(a, fz), flush(b, fz)); }
    static V cmplt0(const V &a, int fz) { return _mm_cmplt_ps(flush(a, fz), _mm_setzero_ps()); }
    static V bic(const V &a, const V &m) { return _mm_andnot_ps(m, a); }
    static V band(const V &a, const V &b) { return _mm_and_ps(a, b); }
    static V bor(const V &a, const V &b) { return _mm_or_ps(a, b); }
};
#endif

/* the evaluator's buffers (a thread's: the game's cloth runs on several workers) */
alignas(16) thread_local uint32_t t_val[MAX_PF][4][4];   /* PF node, group, lane */
thread_local uint64_t t_rl[MAX_RL];

template <class O> int eval(ClothLr *r) {
    using V = typename O::V;
    const ClothLrProg *p = r->p;
    const int fz = r->fz;
    r->why = CLOTH_LR_OK, r->contact = 0, r->xset = 0, r->vset = 0;
    if (p->npf > MAX_PF || p->nsh > MAX_SH || p->ctrl->disp[3][1] > MAX_RL) return r->why = CLOTH_LR_MEMORY, 0;
    uint32_t idx[16];
    for (int j = 0; j < 16; j++) idx[j] = kc::ld16(r->idx + 2 * j);
    for (int j = 1; j < 16; j++)
        for (int l = 0; l < j; l++)
            if (idx[j] == idx[l]) return r->why = CLOTH_LR_INDEX, 0;
    for (int j = 0; j < 16; j++)
        if (16ull * idx[j] + 16 > r->span) return r->why = CLOTH_LR_MEMORY, 0;
    uint32_t sh[MAX_SH];
    for (int k = 0; k < p->nsh; k++) {
        const ClothLrSh &s = p->sh[k];
        if (s.reg == 31) {
            if (s.off + 4u > p->frame) return r->why = CLOTH_LR_MEMORY, 0;
            sh[k] = ld32(r->frame + s.off);
        } else {
            const uint8_t *q = (const uint8_t *)r->mem(s.reg == 32 ? s.off : r->x[s.reg] + s.off, 4);
            if (!q) return r->why = CLOTH_LR_MEMORY, 0;
            sh[k] = ld32(q);
        }
    }
    O o;
    o.reset();
    uint32_t smn = 0xffffffffu;   /* (the RL float operations' tiny check) */
    auto pf_range = [&](int lo, int hi, unsigned groups) {
        for (int i = lo; i < hi; i++) {
            const ClothLrPf &n = p->pf[i];
            for (int g = 0; g < 4; g++) {
                if (!(groups >> g & 1)) continue;
                V v;
                switch (n.op) {
                case P_P: case P_Q: {
                    const uint8_t *base = n.op == P_P ? r->pos : r->prev;
                    v = O::make(ld32(base + 16 * (size_t)idx[4 * g] + 4 * n.k), ld32(base + 16 * (size_t)idx[4 * g + 1] + 4 * n.k),
                                ld32(base + 16 * (size_t)idx[4 * g + 2] + 4 * n.k), ld32(base + 16 * (size_t)idx[4 * g + 3] + 4 * n.k));
                    break;
                }
                case P_R: v = O::load(r->rad + 16 * g); break;
                case P_F: v = O::load(r->fric + 16 * g); break;
                case P_EPS: v = O::load(r->frame + p->lane_off[0]); break;
                case P_ONE: v = O::load(r->frame + p->lane_off[1]); break;
                case P_SH: v = O::set1(sh[n.k]); break;
                case P_C: v = O::set1(n.k); break;
                default: {
                    V a, b;
                    memcpy(&a, t_val[n.a][g], 16), memcpy(&b, t_val[n.b][g], 16);
                    switch (n.op) {
                    case P_FADD: v = O::add(a, b); break;
                    case P_FSUB: v = O::sub(a, b); break;
                    case P_FMUL: v = O::mul(a, b); break;
                    case P_FMAX: v = O::fmax(a, b); break;
                    case P_FMIN: v = O::fmin(a, b); break;
                    case P_FRSQRTS: v = o.rsqrts(a, b); break;
                    case P_FRSQRTE: v = o.rsqrte(a); break;
                    case P_FCMGE: v = O::cmpge(a, b, fz); break;
                    case P_FCMLT0: v = O::cmplt0(a, fz); break;
                    case P_BIC: v = O::bic(a, b); break;
                    case P_AND: v = O::band(a, b); break;
                    default: v = O::bor(a, b); break;
                    }
                }
                }
                if (n.chk) {
                    if (n.op <= P_SH) o.read(v);
                    else o.check(v);
                }
                memcpy(t_val[i][g], &v, 16);
            }
        }
    };
    auto rl_range = [&](int lo, int hi) -> bool {
        for (int i = lo; i < hi; i++) {
            const ClothLrRl &n = p->rl[i];
            uint64_t v;
            switch (n.op) {
            case R_PF: v = t_val[n.a][n.k >> 2][n.k & 3]; break;
            case R_IDX: v = idx[n.k]; break;
            case R_IN: v = r->x[n.k]; break;
            case R_SH: v = sh[n.aux]; break;
            case R_C: v = n.aux; break;
            case R_LSL: v = t_rl[n.a] << n.k; break;
            case R_ADD: v = t_rl[n.a] + t_rl[n.b]; break;
            case R_ZX32: case R_LO32: v = t_rl[n.a] & 0xffffffffu; break;
            case R_HI32: v = t_rl[n.a] >> 32; break;
            case R_ZX16: v = t_rl[n.a] & 0xffffu; break;
            case R_CAT64: v = (t_rl[n.a] & 0xffffffffu) | t_rl[n.b] << 32; break;
            case R_LD: {
                const uint64_t a = t_rl[n.a] + (n.k == 16 ? 4 * n.aux : 0);
                const unsigned sz = n.k == 16 ? 4 : n.k;
                const uint8_t *q = (const uint8_t *)r->mem(a, sz);
                if (!q) return r->why = CLOTH_LR_MEMORY, false;
                v = 0;
                memcpy(&v, q, sz);
                break;
            }
            case R_ADDV: v = (t_rl[n.a] + t_rl[n.b] + t_rl[n.c] + t_rl[n.d]) & 0xffffffffu; break;
            case R_ORR: v = t_rl[n.a] | t_rl[n.b]; break;
            case R_AND: v = t_rl[n.a] & t_rl[n.b]; break;
            default: {   /* R_FADD, R_FSUB, R_FMUL on the low words */
                const float a = bf((uint32_t)t_rl[n.a]), b = bf((uint32_t)t_rl[n.b]);
                const float x = n.op == R_FADD ? a + b : n.op == R_FSUB ? a - b : a * b;
                const uint32_t u = canon1(fb(x));
                const uint32_t m = (u & 0x7fffffffu) - 1u;
                if (m < smn) smn = m;
                v = u;
                break;
            }
            }
            t_rl[i] = v;
        }
        return true;
    };
    /* phase 0 for every group, the header's table and the branches */
    pf_range(0, p->npf0, 15);
    const ClothLrTab *T = p->tab;
    if (!rl_range(T[0].rl_lo, T[0].rl_hi)) return 0;
    const ClothLrCtrl *ct = p->ctrl;
    auto test = [&](int k) { const uint64_t v = t_rl[ct->node[k]]; return ct->bits[k] == 32 ? (uint32_t)v != 0 : v != 0; };
    int ms[4] = {0, 0, 0, 0};
    const int any = test(0);
    unsigned g1 = 0;
    if (any) {
        for (int g = 0; g < 4; g++) {
            if (!test(1 + 2 * g)) continue;
            if (!rl_range(ct->disp[g][0], ct->disp[g][1])) return 0;   /* (the dispatch: only with a contact in the group) */
            const uint64_t tg = t_rl[ct->node[2 + 2 * g]];
            int m = 0;
            for (int e = 0; e < 15; e++)
                if (ct->target[g][e] == tg) { m = e + 1; break; }
            if (!m) return r->why = CLOTH_LR_BRANCH, 0;
            ms[g] = m;
            r->contact |= (uint16_t)(m << (4 * g));
        }
        for (int g = 0; g < 4; g++) g1 |= T[1 + 16 * g + ms[g]].groups;
        pf_range(p->npf0, p->npf, g1);
        for (int g = 0; g < 4; g++)
            if (!rl_range(T[1 + 16 * g + ms[g]].rl_lo, T[1 + 16 * g + ms[g]].rl_hi)) return 0;
    }
    if (!o.ok(fz) || (fz && smn < 0x00800000u)) return r->why = CLOTH_LR_VALUES, 0;
    /* the stores' slots (before anything is written) */
    uint8_t *sp_[MAX_ST];
    uint32_t sv[MAX_ST][4];
    int ns = 0;
    const int ntab = any ? 5 : 1;
    int tabs[5] = {0, 0, 0, 0, 0};
    for (int g = 0; g < 4; g++) tabs[1 + g] = 1 + 16 * g + ms[g];
    for (int t = 0; t < ntab; t++)
        for (int s = T[tabs[t]].st_lo; s < T[tabs[t]].st_hi; s++) {
            const ClothLrSt &st = p->st[s];
            const uint64_t a = t_rl[st.addr];
            uint8_t *h;
            if (a - r->gpos <= r->span - 16 && r->span >= 16) h = r->pos + (a - r->gpos);
            else if (a - r->gprev <= r->span - 16 && r->span >= 16) h = r->prev + (a - r->gprev);
            else return r->why = CLOTH_LR_MEMORY, 0;
            if (ns == MAX_ST) return r->why = CLOTH_LR_MEMORY, 0;
            for (int l = 0; l < 4; l++) sv[ns][l] = (uint32_t)t_rl[st.v[l]];
            sp_[ns++] = h;
        }
    for (int s = 0; s < ns; s++) memcpy(sp_[s], sv[s], 16);
    for (int t = 0; t < ntab; t++)
        for (int l = T[tabs[t]].loc_lo; l < T[tabs[t]].loc_hi; l++) {
            const ClothLrLoc &e = p->loc[l];
            if (!r->regs && !(e.pf & 2)) continue;   /* (not the last record: the frame words only some records write) */
            const uint64_t v = e.pf & 1 ? (uint64_t)t_val[e.src][e.j >> 2][e.j & 3] : t_rl[e.src];
            if (e.dest < 31) {
                r->xo[e.dest] = v, r->xset |= 1u << e.dest;
            } else if (e.dest < 256) {
                const int q = e.dest - 32;
                r->vo[q >> 2][q & 3] = (uint32_t)v, r->vset |= 1u << (q >> 2);
            } else {
                const uint32_t w = (uint32_t)v;
                memcpy(r->frame + 4 * (e.dest - 256), &w, 4);
            }
        }
    return 1;
}

}  // namespace

extern "C" int cloth_lastrec_scalar(ClothLr *r) { return eval<OpsS>(r); }
#if KC_SIMD
extern "C" int cloth_lastrec(ClothLr *r) { return eval<OpsV>(r); }
#else
extern "C" int cloth_lastrec(ClothLr *r) { return eval<OpsS>(r); }
#endif
