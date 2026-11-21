/* (longshot) The batch kernels' last record of 16 particles with its whole exit state (see cloth_lastrec.h): the tables
   the build reads from the routine's instructions in the game's image (nx2/cloth_gen.py: cloth/cloth_lastrec_tables.h in
   the lifted code's folder, not in the source tree), run as the straight-line code it writes from them
   (cloth/cloth_lastrec_code.inc: a statement a node, no dispatch; this file has the operations, the checks and the
   order: phase 0, the header's values and branches, phase 1 and the taken cases, the class check, the stores, the
   locations). A build that made no tables (cloth/cloth_gen.h: CLOTH_GEN_LASTREC 0) declines every record: they run
   lifted. Built with -ffp-contract=off (the pragmas below hold it).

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

#include "cloth/cloth_gen.h"
#if CLOTH_GEN_LASTREC
#include "cloth/cloth_lastrec_tables.h"
#else
const ClothLrProg cloth_lr_81b8c000 = {}, cloth_lr_81c1a240 = {};   /* (no tables: run() declines) */
#if defined(__clang__)   /* (and the evaluator's parts go unused) */
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunneeded-internal-declaration"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#endif

namespace {

using kc::bf;
using kc::fb;

constexpr uint32_t QNAN = 0x7fc00000u;
enum { MAX_PF = 320, MAX_RL = 8192, MAX_SH = 64, MAX_ST = 64 };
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
    static void transpose(V &a, V &b, V &c, V &d) {
        const V x = a, y = b, z = c, w = d;
        const V *s[4] = {&x, &y, &z, &w};
        for (int i = 0; i < 4; i++) a.u[i] = s[i]->u[0], b.u[i] = s[i]->u[1], c.u[i] = s[i]->u[2], d.u[i] = s[i]->u[3];
    }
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
    static void transpose(V &a, V &b, V &c, V &d) { _MM_TRANSPOSE4_PS(a, b, c, d); }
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
alignas(16) thread_local uint32_t cloth_lr_val[MAX_PF][4][4];   /* PF node, group, lane */
thread_local uint64_t cloth_lr_rl[MAX_RL];

/* what the generated code (cloth/cloth_lastrec_code.inc) reads and writes */
struct LrX {
    const uint32_t *idx;              /* the 16 indices */
    const uint32_t *sh;               /* the shared words */
    const uint64_t *x;                /* the loop's registers */
    const uint8_t *frame, *pos, *prev, *rad, *fric;
    uint8_t *wframe;                  /* (the frame, written) */
    void *(*mem)(uint64_t a, uint64_t n);
    uint64_t *rl;                     /* RL values */
    uint32_t (*tv)[4][4];             /* PF values: node, group, lane */
    uint32_t smn;                     /* (the RL float operations' tiny check) */
    int fz;
    int memfail;
};
/* an RL float operation (0 add, 1 sub, 2 mul) on the low words: IEEE, the NaN made the default one, the tiny check */
inline uint64_t lr_f(int op, uint64_t a, uint64_t b, uint32_t &smn) {
    const float p = bf((uint32_t)a), q = bf((uint32_t)b);
    const uint32_t u = canon1(fb(op == 0 ? p + q : op == 1 ? p - q : p * q));
    const uint32_t m = (u & 0x7fffffffu) - 1u;
    if (m < smn) smn = m;
    return u;
}
/* an RL load of guest memory (the dispatch's table, a cell's pointer) */
inline bool lr_ld(LrX &x, uint64_t a, unsigned sz, uint64_t &out) {
    const uint8_t *q = (const uint8_t *)x.mem(a, sz);
    if (!q) return x.memfail = 1, false;
    out = 0;
    memcpy(&out, q, sz);
    return true;
}
inline void lr_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
/* the stores, checked before any is made */
struct LrStores {
    ClothLr *r;
    uint8_t *p[MAX_ST];
    uint32_t v[MAX_ST][4];
    int n;
    bool add(LrX &x, uint64_t a, uint64_t v0, uint64_t v1, uint64_t v2, uint64_t v3) {
        (void)x;
        uint8_t *h;
        if (r->span < 16) return false;
        if (a - r->gpos <= r->span - 16) h = r->pos + (a - r->gpos);
        else if (a - r->gprev <= r->span - 16) h = r->prev + (a - r->gprev);
        else return false;
        if (n == MAX_ST) return false;
        p[n] = h, v[n][0] = (uint32_t)v0, v[n][1] = (uint32_t)v1, v[n][2] = (uint32_t)v2, v[n][3] = (uint32_t)v3;
        n++;
        return true;
    }
};

#if CLOTH_GEN_LASTREC
#include "cloth/cloth_lastrec_code.inc"
#endif

template <class O, class G> int eval(ClothLr *r) {
    const ClothLrProg *p = r->p;
    const int fz = r->fz;
    r->why = CLOTH_LR_OK, r->contact = 0, r->xset = 0, r->vset = 0;
    if (p->npf > MAX_PF || p->nsh > MAX_SH || p->nrl > MAX_RL) return r->why = CLOTH_LR_MEMORY, 0;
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
    LrX x;
    x.idx = idx, x.sh = sh, x.x = r->x, x.frame = r->frame, x.pos = r->pos, x.prev = r->prev, x.rad = r->rad;
    x.fric = r->fric, x.wframe = r->frame, x.mem = r->mem, x.fz = fz, x.smn = 0xffffffffu, x.memfail = 0;
    x.rl = cloth_lr_rl, x.tv = cloth_lr_val;   /* (the thread's buffers, looked up once: emulated TLS costs a call) */
    O o;
    o.reset();
    /* phase 0 for every group, the header's table and the branches */
    G::pf0(o, x, 15);
    const ClothLrTab *T = p->tab;
    if (!G::rl(0, x)) return r->why = CLOTH_LR_MEMORY, 0;
    const ClothLrCtrl *ct = p->ctrl;
    auto test = [&](int k) { const uint64_t v = x.rl[ct->node[k]]; return ct->bits[k] == 32 ? (uint32_t)v != 0 : v != 0; };
    int ms[4] = {0, 0, 0, 0};
    const int any = test(0);
    if (any) {
        for (int g = 0; g < 4; g++) {
            if (!test(1 + 2 * g)) continue;
            if (!G::rl(65 + g, x)) return r->why = CLOTH_LR_MEMORY, 0;   /* (the dispatch: only with a contact in the group) */
            const uint64_t tg = x.rl[ct->node[2 + 2 * g]];
            int m = 0;
            for (int e = 0; e < 15; e++)
                if (ct->target[g][e] == tg) { m = e + 1; break; }
            if (!m) return r->why = CLOTH_LR_BRANCH, 0;
            ms[g] = m;
            r->contact |= (uint16_t)(m << (4 * g));
        }
        unsigned g1 = 0;
        for (int g = 0; g < 4; g++) g1 |= T[1 + 16 * g + ms[g]].groups;
        G::pf1(o, x, g1);
        for (int g = 0; g < 4; g++)
            if (!G::rl(1 + 16 * g + ms[g], x)) return r->why = CLOTH_LR_MEMORY, 0;
    }
    if (!o.ok(fz) || (fz && x.smn < 0x00800000u)) return r->why = CLOTH_LR_VALUES, 0;
    /* the stores' slots (before anything is written) */
    LrStores s;
    s.r = r, s.n = 0;
    const int ntab = any ? 5 : 1;
    int tabs[5] = {0, 0, 0, 0, 0};
    for (int g = 0; g < 4; g++) tabs[1 + g] = 1 + 16 * g + ms[g];
    for (int t = 0; t < ntab; t++)
        if (!G::st(tabs[t], x, s)) return r->why = CLOTH_LR_MEMORY, 0;
    for (int k = 0; k < s.n; k++) memcpy(s.p[k], s.v[k], 16);
    for (int t = 0; t < ntab; t++) G::loc(tabs[t], x, r, r->regs);
    return 1;
}

template <class O> int run(ClothLr *r) {
#if CLOTH_GEN_LASTREC
    if (r->p == &cloth_lr_81b8c000) return eval<O, LrGen_81b8c000<O>>(r);
    if (r->p == &cloth_lr_81c1a240) return eval<O, LrGen_81c1a240<O>>(r);
#endif
    r->why = CLOTH_LR_MEMORY;
    return 0;
}

}  // namespace

extern "C" int cloth_lastrec_scalar(ClothLr *r) { return run<OpsS>(r); }
#if KC_SIMD
extern "C" int cloth_lastrec(ClothLr *r) { return run<OpsV>(r); }
#else
extern "C" int cloth_lastrec(ClothLr *r) { return run<OpsS>(r); }
#endif
