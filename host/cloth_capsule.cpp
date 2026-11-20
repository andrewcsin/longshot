/* (longshot) f_81b8c000 mode 0 (the capsule collidable's batch kernel of the game's Havok cloth) on host code: see
   cloth_capsule.h for what it computes and when it is exact. Built with -ffp-contract=off (the pragmas below hold it).

   One algorithm, two ways to run it: an SSE4.1 vector (4 lanes) and a plain lane-by-lane vector (the reference, and what
   a build without SSE4.1 runs). Both give the same bits for every record and particle they accept, and accept the same
   ones: every float operation is IEEE round to nearest on numbers (the class conditions of cloth_capsule.h make that the
   Arm's result), NaNs are made 0x7fc00000 where a value leaves (stores and the registers the hook writes), and the checks
   decide on the same values.

   The proof that it is the game's (OoT-Modding's longshot-dev/cloth-rewrite-tools/step9_capsule.py, read symbolically from
   the instructions): the 16 lanes' contact tests are one form (with eps and one taken from the lane of the particle in its
   group of four), the 60 contact cases' stores are the per-lane forms below with the first two contacting lanes of a group
   sharing one previous-position store, and the tail's are the tail forms; equal up to the order of FADD / FMUL operands,
   which with every NaN the default NaN changes nothing (where the game's copies differ in such an order, this file
   takes one of them). */
#include "cloth_capsule.h"
#include "cloth_common.hpp"
#include <math.h>
#include <string.h>

#if defined(__FAST_MATH__)
#error "the cloth kernels must not be built with -ffast-math: they rely on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace {

using kc::bf;
using kc::fb;

constexpr uint32_t QNAN = 0x7fc00000u;
constexpr uint32_t ONE_BITS = 0x3f800000u;

/* ---- the lane-by-lane vector ---------------------------------------------------------------------------------------- */
struct VS {
    float f[4];
};

struct OpsS {
    using V = VS;
    uint32_t mn[4];     /* the tiny check: unsigned min of |bits| - 1 (a zero wraps) */
    uint32_t bad;       /* a non-default NaN read, or an estimate input / step pair outside what is handled */

    void reset() { mn[0] = mn[1] = mn[2] = mn[3] = 0xffffffffu, bad = 0; }
    static V make(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return V{{bf(a), bf(b), bf(c), bf(d)}}; }
    static V set1(uint32_t a) { return make(a, a, a, a); }
    static V setf(float x) { return V{{x, x, x, x}}; }
    static V load(const uint8_t *p) { V v; memcpy(v.f, p, 16); return v; }
    static void put(float *p, const V &v) { memcpy(p, v.f, 16); }   /* (the bits as they are: kept for the responses) */
    static V of(float a, float b, float c, float d) { return V{{a, b, c, d}}; }
    static uint32_t lane(const V &v, int i) { return fb(v.f[i]); }
    static float lanef(const V &v, int i) { return v.f[i]; }
    static V with(V v, int i, uint32_t x) { v.f[i] = bf(x); return v; }
    /* the bits a store or a register gets: NaNs made the default NaN */
    static void store(uint8_t *p, const V &v) {
        uint32_t u[4];
        for (int i = 0; i < 4; i++) {
            u[i] = fb(v.f[i]);
            if ((u[i] & 0x7fffffffu) > 0x7f800000u) u[i] = QNAN;
        }
        memcpy(p, u, 16);
    }
    void check(const V &v, unsigned lanes = 15) {   /* a value computed or read: the tiny check on the lanes given */
        for (int i = 0; i < 4; i++)
            if (lanes >> i & 1) {
                const uint32_t a = (fb(v.f[i]) & 0x7fffffffu) - 1u;
                if (a < mn[i]) mn[i] = a;
            }
    }
    void read(const V &v, unsigned lanes = 15) {   /* a value read: NaNs must be the default NaN */
        check(v, lanes);
        for (int i = 0; i < 4; i++)
            if (lanes >> i & 1) {
                const uint32_t u = fb(v.f[i]);
                if ((u & 0x7fffffffu) > 0x7f800000u && u != QNAN) bad = 1;
            }
    }
    bool ok(int fz) const {
        if (bad) return false;
        if (!fz) return true;
        for (int i = 0; i < 4; i++)
            if (mn[i] < 0x00800000u) return false;
        return true;
    }
    V add(const V &a, const V &b, unsigned l = 15) { V r; for (int i = 0; i < 4; i++) r.f[i] = a.f[i] + b.f[i]; check(r, l); return r; }
    V sub(const V &a, const V &b, unsigned l = 15) { V r; for (int i = 0; i < 4; i++) r.f[i] = a.f[i] - b.f[i]; check(r, l); return r; }
    V mul(const V &a, const V &b, unsigned l = 15) { V r; for (int i = 0; i < 4; i++) r.f[i] = a.f[i] * b.f[i]; check(r, l); return r; }
    /* FMAX(x, +0): a NaN stays, -0 gives +0 */
    V fmax0(const V &a) {
        V r;
        for (int i = 0; i < 4; i++) {
            const float x = a.f[i];
            r.f[i] = x != x ? x : x > 0.0f ? x : 0.0f;
        }
        check(r);
        return r;
    }
    /* FMIN: a NaN operand gives a NaN; of two equal values the OR of their bits (-0 before +0) */
    V fmin(const V &a, const V &b) {
        V r;
        for (int i = 0; i < 4; i++) {
            const float x = a.f[i], y = b.f[i];
            r.f[i] = (x != x || y != y) ? bf(QNAN) : x < y ? x : y < x ? y : bf(fb(x) | fb(y));
        }
        check(r);
        return r;
    }
    /* FCMGE(c, L) as a mask (c, L numbers or NaN; nothing flushed: L is checked, c is the hook's constant) */
    static V cmpge(const V &c, const V &l) {
        V r;
        for (int i = 0; i < 4; i++) r.f[i] = bf(c.f[i] >= l.f[i] ? 0xffffffffu : 0u);
        return r;
    }
    static V cmplt0(const V &a) {
        V r;
        for (int i = 0; i < 4; i++) r.f[i] = bf(a.f[i] < 0.0f ? 0xffffffffu : 0u);
        return r;
    }
    static V andnot(const V &m, const V &a) {   /* BIC a, m */
        V r;
        for (int i = 0; i < 4; i++) r.f[i] = bf(fb(a.f[i]) & ~fb(m.f[i]));
        return r;
    }
    static unsigned movemask(const V &m) {
        unsigned k = 0;
        for (int i = 0; i < 4; i++) k |= (fb(m.f[i]) >> 31) << i;
        return k;
    }
    uint32_t rsqrte1(uint32_t u) {
        if ((u & 0x7fffffffu) > 0x7f800000u) return QNAN;
        if (u == 0) return 0x7f800000u;
        if (u == 0x7f800000u) return 0;
        if ((u >> 23) == 0 || (u >> 31)) { bad = 1; return QNAN; }   /* subnormal, negative (and -0): not handled */
        return kc::frsqrte_bits(u);
    }
    V rsqrte(const V &a) {
        V r;
        for (int i = 0; i < 4; i++) r.f[i] = bf(rsqrte1(fb(a.f[i])));
        check(r);
        return r;
    }
    float rsqrts1(float a, float b) {
        if (a != a || b != b) return bf(QNAN);
        const uint32_t ua = fb(a) & 0x7fffffffu, ub = fb(b) & 0x7fffffffu;
        if ((ua == 0x7f800000u && ub == 0) || (ua == 0 && ub == 0x7f800000u)) return 1.5f;
        const double p = (double)a * (double)b;
        if (!(p >= 0.125 && p <= 8.0)) { bad = 1; return 0.0f; }
        return (float)(3.0 - p) * 0.5f;
    }
    V rsqrts(const V &a, const V &b) {
        V r;
        for (int i = 0; i < 4; i++) r.f[i] = rsqrts1(a.f[i], b.f[i]);
        check(r);
        return r;
    }
    /* [a.y, a.z, a.x, a.y] (the routine's EXT / MOV lane moves for the cross product) */
    static V yzxy(const V &a) { return V{{a.f[1], a.f[2], a.f[0], a.f[1]}}; }
    /* [z, x, y, w] -> [x, y, z, +0] */
    static V cross_out(const V &a) { return V{{a.f[1], a.f[2], a.f[0], 0.0f}}; }
    static V bcast(const V &a, int i) { return setf(a.f[i]); }
    /* the 4 x 4 transpose */
    static void transpose(V &a, V &b, V &c, V &d) {
        const V x = a, y = b, z = c, w = d;
        for (int i = 0; i < 4; i++) {
            const V *src[4] = {&x, &y, &z, &w};
            a.f[i] = src[i]->f[0], b.f[i] = src[i]->f[1], c.f[i] = src[i]->f[2], d.f[i] = src[i]->f[3];
        }
    }
};

#if KC_SIMD
/* ---- the SSE4.1 vector ---------------------------------------------------------------------------------------------- */
struct OpsV {
    using V = __m128;
    __m128i mn, badv;
    void reset() { mn = _mm_set1_epi32(-1), badv = _mm_setzero_si128(); }
    static V make(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        return _mm_castsi128_ps(_mm_setr_epi32((int)a, (int)b, (int)c, (int)d));
    }
    static V set1(uint32_t a) { return _mm_castsi128_ps(_mm_set1_epi32((int)a)); }
    static V setf(float x) { return _mm_set1_ps(x); }
    static V load(const uint8_t *p) { return _mm_loadu_ps((const float *)(const void *)p); }
    static void put(float *p, const V &v) { _mm_store_ps(p, v); }
    static V of(float a, float b, float c, float d) { return _mm_setr_ps(a, b, c, d); }
    static uint32_t lane(const V &v, int i) {
        alignas(16) uint32_t u[4];
        _mm_store_ps((float *)(void *)u, v);
        return u[i];
    }
    static float lanef(const V &v, int i) { return bf(lane(v, i)); }
    static V with(V v, int i, uint32_t x) {
        alignas(16) uint32_t u[4];
        _mm_store_ps((float *)(void *)u, v);
        u[i] = x;
        return _mm_load_ps((const float *)(const void *)u);
    }
    static V canon(const V &v) { return _mm_blendv_ps(v, set1(QNAN), _mm_cmpunord_ps(v, v)); }
    static void store(uint8_t *p, const V &v) { _mm_storeu_ps((float *)(void *)p, canon(v)); }
    static __m128i lmask(unsigned l) {
        return _mm_setr_epi32(l & 1 ? 0 : -1, l & 2 ? 0 : -1, l & 4 ? 0 : -1, l & 8 ? 0 : -1);
    }
    void check(const V &v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    void check(const V &v, unsigned l) {
        if (l == 15) return check(v);
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mn = _mm_min_epu32(mn, _mm_or_si128(_mm_sub_epi32(a, _mm_set1_epi32(1)), lmask(l)));
    }
    void read(const V &v, unsigned l = 15) {
        check(v, l);
        const __m128i u = _mm_castps_si128(v);
        const __m128i a = _mm_and_si128(u, _mm_set1_epi32(0x7fffffff));
        const __m128i nan = _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000));   /* (signed: a < 2^31) */
        const __m128i odd = _mm_andnot_si128(_mm_cmpeq_epi32(u, _mm_set1_epi32((int)QNAN)), nan);
        badv = _mm_or_si128(badv, _mm_andnot_si128(lmask(l), odd));
    }
    bool ok(int fz) const {
        if (!_mm_testz_si128(badv, badv)) return false;
        if (!fz) return true;
        const __m128i lo = _mm_set1_epi32(0x00800000);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(mn, lo), mn)) == 0xffff;
    }
    V add(const V &a, const V &b, unsigned l = 15) { const V r = _mm_add_ps(a, b); check(r, l); return r; }
    V sub(const V &a, const V &b, unsigned l = 15) { const V r = _mm_sub_ps(a, b); check(r, l); return r; }
    V mul(const V &a, const V &b, unsigned l = 15) { const V r = _mm_mul_ps(a, b); check(r, l); return r; }
    V fmax0(const V &a) {   /* maxps(a, 0) gives 0 for a NaN and +0 for -0 (its second operand when equal) */
        const V r = _mm_or_ps(_mm_max_ps(a, _mm_setzero_ps()), _mm_and_ps(_mm_cmpunord_ps(a, a), a));
        check(r);
        return r;
    }
    V fmin(const V &a, const V &b) {
        V r = _mm_blendv_ps(_mm_min_ps(a, b), _mm_or_ps(a, b), _mm_cmpeq_ps(a, b));
        r = _mm_blendv_ps(r, set1(QNAN), _mm_cmpunord_ps(a, b));
        check(r);
        return r;
    }
    static V cmpge(const V &c, const V &l) { return _mm_cmpge_ps(c, l); }
    static V cmplt0(const V &a) { return _mm_cmplt_ps(a, _mm_setzero_ps()); }
    static V andnot(const V &m, const V &a) { return _mm_andnot_ps(m, a); }
    static unsigned movemask(const V &m) { return (unsigned)_mm_movemask_ps(m); }
    V rsqrte(const V &a) {
        alignas(16) uint32_t u[4];
        _mm_store_ps((float *)(void *)u, a);
        uint32_t b = 0;
        for (int i = 0; i < 4; i++) {
            const uint32_t x = u[i];
            if ((x & 0x7fffffffu) > 0x7f800000u) u[i] = QNAN;
            else if (x == 0) u[i] = 0x7f800000u;
            else if (x == 0x7f800000u) u[i] = 0;
            else if ((x >> 23) == 0 || (x >> 31)) b = 1, u[i] = QNAN;
            else u[i] = kc::frsqrte_bits(x);
        }
        if (b) badv = _mm_set1_epi32(-1);
        const V r = _mm_load_ps((const float *)(const void *)u);
        check(r);
        return r;
    }
    /* FRSQRTS: (3 - a b) / 2 rounded once, exact in binary64 for a b in [1/8, 8]; a NaN operand: a NaN; inf and 0: 1.5 */
    V rsqrts(const V &a, const V &b) {
        const __m128d p0 = _mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b));
        const __m128d p1 = _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b)));
        const __m128d lo = _mm_set1_pd(0.125), hi = _mm_set1_pd(8.0), three = _mm_set1_pd(3.0);
        /* (the pd masks are 64-bit, two equal words each: words 0 and 2 of each half make the four 32-bit lanes) */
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
        check(r);
        return r;
    }
    static V yzxy(const V &a) { return _mm_shuffle_ps(a, a, _MM_SHUFFLE(1, 0, 2, 1)); }
    static V cross_out(const V &a) {   /* [z, x, y, w] -> [x, y, z, +0] */
        return _mm_blend_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), _mm_setzero_ps(), 8);
    }
    static V bcast(const V &a, int i) {
        switch (i) {
        case 0: return _mm_shuffle_ps(a, a, 0x00);
        case 1: return _mm_shuffle_ps(a, a, 0x55);
        case 2: return _mm_shuffle_ps(a, a, 0xaa);
        default: return _mm_shuffle_ps(a, a, 0xff);
        }
    }
    static void transpose(V &a, V &b, V &c, V &d) { _MM_TRANSPOSE4_PS(a, b, c, d); }
};
#endif

/* ---- the algorithm ------------------------------------------------------------------------------------------------- */
inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* the call's constants as vectors (broadcast), read once (and checked once a record: they count as read by each) */
template <class O> struct Consts {
    typename O::V a, b, ab, rad, k, dt, c, v, w, eps, one, c7f, one1;
    typename O::V ax, ay, az, aw, abx, aby, abz, abw;
    explicit Consts(const ClothCapsule *q) {
        a = O::make(q->a[0], q->a[1], q->a[2], q->a[3]);
        b = O::make(q->b[0], q->b[1], q->b[2], q->b[3]);
        rad = O::set1(q->rad), k = O::set1(q->k), dt = O::set1(q->dt);
        c = O::make(q->c[0], q->c[1], q->c[2], q->c[3]);
        v = O::make(q->v[0], q->v[1], q->v[2], q->v[3]);
        w = O::make(q->w[0], q->w[1], q->w[2], q->w[3]);
        eps = O::make(q->eps[0], q->eps[1], q->eps[2], q->eps[3]);
        one = O::make(q->one[0], q->one[1], q->one[2], q->one[3]);
        c7f = O::set1(q->fz ? 0u : 0x007fffffu);   /* the routine's subnormal constant, as FZ reads it */
        one1 = O::set1(ONE_BITS);
        ax = O::set1(q->a[0]), ay = O::set1(q->a[1]), az = O::set1(q->a[2]), aw = O::set1(q->a[3]);
    }
};

/* the inputs every record and tail particle reads, and AB = B - A (checked into o) */
template <class O> void shared(O &o, Consts<O> &K) {
    o.read(K.a), o.read(K.b), o.read(K.rad), o.read(K.k), o.read(K.dt), o.read(K.c, 7), o.read(K.v), o.read(K.w, 7);
    K.ab = o.sub(K.b, K.a);
    K.abx = O::bcast(K.ab, 0), K.aby = O::bcast(K.ab, 1), K.abz = O::bcast(K.ab, 2), K.abw = O::bcast(K.ab, 3);
}

/* the response of one contacting particle (AoS: lanes x, y, z, w): P' and T f (the friction-scaled tangential motion).
   C, d: the closest point and P - C; r: the root (0 or rsqrt L); R, f: radius and friction (broadcast). Also what the
   tail leaves in registers (regs != NULL). */
template <class O>
inline void response(O &o, const Consts<O> &K, const typename O::V &P, const typename O::V &Q, const typename O::V &C,
                     const typename O::V &d, const typename O::V &r, const typename O::V &R, const typename O::V &f,
                     typename O::V &Pn, typename O::V &TF, bool tail, typename O::V *regs) {
    using V = typename O::V;
    const V n = o.mul(d, r);                         /* n = d r (lane 3 kept: P'.w) */
    const V S = o.add(C, o.mul(n, K.rad, 7), 7);     /* S = C + n rad (S.w unused) */
    const V PS = o.sub(P, S, 7);
    const V m = o.mul(n, PS, 7);
    float dS;
    if (tail) {   /* the tail: z + (x + y) */
        const float xy = O::lanef(o.add(O::bcast(m, 0), O::bcast(m, 1), 1), 0);
        dS = O::lanef(o.add(O::bcast(m, 2), O::setf(xy), 1), 0);
    } else {      /* the records (groups 1-3's order): (x + y) + z */
        const float xy = O::lanef(o.add(O::bcast(m, 0), O::bcast(m, 1), 1), 0);
        dS = O::lanef(o.add(O::setf(xy), O::bcast(m, 2), 1), 0);
    }
    const V s = o.sub(R, O::setf(dS), 1);            /* s = R - dS */
    const V sb = O::bcast(s, 0);
    Pn = o.add(P, o.mul(n, sb));                     /* P' = P + n s */
    const V rv = o.sub(S, K.c, 7);                   /* r = S - c */
    const V ryzxy = O::yzxy(rv), wyzxy = O::yzxy(K.w);
    const V cr = o.sub(o.mul(K.w, ryzxy, 7), o.mul(rv, wyzxy, 7), 7);   /* [Z, X, Y, -]: w.x r.y - r.x w.y, ... */
    const V V_ = o.add(K.v, O::cross_out(cr));       /* V = v + [X, Y, Z, +0] */
    const V rel = o.sub(o.sub(Pn, Q), o.mul(V_, K.dt));   /* rel = (P' - Q) - V dt */
    const V m2 = o.mul(n, rel, 7);
    const float xy2 = O::lanef(o.add(O::bcast(m2, 0), O::bcast(m2, 1), 1), 0);
    const float dn = O::lanef(o.add(O::setf(xy2), O::bcast(m2, 2), 1), 0);   /* (x + y) + z */
    const V T = o.sub(rel, o.mul(n, O::setf(dn)));   /* T = rel - n dn */
    TF = o.mul(T, f);
    if (regs) {   /* the tail's registers after a contact (step9: the contact path's v3, v6, v7, v16, v17) */
        regs[0] = TF;                                          /* v3 */
        regs[1] = O::setf(dn);                                 /* v6 */
        regs[2] = O::make(O::lane(m2, 2), O::lane(m2, 2), 0, 0);   /* v7: n.z rel.z twice */
        regs[3] = wyzxy;                                       /* v16 */
        regs[4] = ryzxy;                                       /* v17 */
    }
}

/* the records: per record the 16 lanes' tests (four groups of four, transposed), then the contacting lanes' responses,
   then the stores; a record that is not proven stops the loop before anything of it is written */
template <class O> void records(ClothCapRecords *rr) {
    using V = typename O::V;
    O o;
    Consts<O> K(rr->k);
    const int fz = rr->k->fz;
    rr->done = 0, rr->why = CLOTH_CAP_ALL, rr->contacts = 0, rr->nocontact = 0;
    for (uint32_t i = 0; i < rr->n; i++) {
        const uint8_t *ip = rr->recs + 32 * (size_t)i;
        uint32_t idx[16];
        for (int j = 0; j < 16; j++) idx[j] = kc::ld16(ip + 2 * j);
        /* distinct indices: the game's groups 1-3 read their positions again after the earlier groups' stores */
        int dup = 0;
        for (int j = 1; j < 16 && !dup; j++)
            for (int l = 0; l < j; l++)
                if (idx[j] == idx[l]) { dup = 1; break; }
        if (dup) { rr->why = CLOTH_CAP_INDEX; return; }
        o.reset();
        shared(o, K);
        o.read(K.eps), o.read(K.one);
        V P[16];
        for (int j = 0; j < 16; j++) P[j] = O::load(rr->pos + 16 * (size_t)idx[j]), o.read(P[j]);
        const uint8_t *radp = rr->rad + 64 * (size_t)i, *frp = rr->fric + 64 * (size_t)i;
        /* the tests, by group: SoA (lane = the particle's place in its group) */
        /* the group's SoA values the responses need (lane = place in the group): C and d (x, y, z, w), the root, R */
        alignas(16) float sv[4][10][4];
        unsigned contact = 0;
        for (int g = 0; g < 4; g++) {
            V px = P[4 * g], py = P[4 * g + 1], pz = P[4 * g + 2], pw = P[4 * g + 3];
            O::transpose(px, py, pz, pw);
            const V R = O::load(radp + 16 * g);
            o.read(R);
            const V ex = o.sub(px, K.ax), ey = o.sub(py, K.ay), ez = o.sub(pz, K.az);
            const V dot = o.add(o.mul(K.abz, ez), o.add(o.mul(K.abx, ex), o.mul(K.aby, ey)));
            const V t = o.fmin(o.fmax0(o.mul(dot, K.k)), K.one);
            const V cx = o.add(K.ax, o.mul(K.abx, t)), cy = o.add(K.ay, o.mul(K.aby, t)), cz = o.add(K.az, o.mul(K.abz, t));
            const V cw = o.add(K.aw, o.mul(K.abw, t));
            const V dx = o.sub(px, cx), dy = o.sub(py, cy), dz = o.sub(pz, cz), dw = o.sub(pw, cw);
            const V L = o.add(K.eps, o.add(o.mul(dz, dz), o.add(o.mul(dx, dx), o.mul(dy, dy))));
            const V r0 = o.rsqrte(L);
            const V r1 = o.mul(r0, o.rsqrts(L, o.mul(r0, r0)));
            const V r2 = o.mul(r1, o.rsqrts(L, o.mul(r1, r1)));
            const V r = O::andnot(O::cmpge(K.c7f, L), r2);
            const V sc = o.sub(o.sub(o.mul(L, r), K.rad), R);
            contact |= O::movemask(O::cmplt0(sc)) << (4 * g);
            O::put(sv[g][0], cx), O::put(sv[g][1], cy), O::put(sv[g][2], cz), O::put(sv[g][3], cw);
            O::put(sv[g][4], dx), O::put(sv[g][5], dy), O::put(sv[g][6], dz), O::put(sv[g][7], dw);
            O::put(sv[g][8], r), O::put(sv[g][9], R);
        }
        if (!o.ok(fz)) { rr->why = CLOTH_CAP_VALUES; return; }
        if (!contact) {
            if (rr->masks) rr->masks[i] = 0;
            rr->done = i + 1, rr->nocontact++;
            continue;
        }
        /* the responses (AoS) and the stores, group by group in the routine's lane order */
        V Pn[16], Qn[16];
        uint32_t stP = 0, stQ = 0;   /* which lanes store P', Q' */
        for (int g = 0; g < 4; g++) {
            const unsigned m = contact >> (4 * g) & 15u;
            if (!m) continue;
            const V F4 = O::load(frp + 16 * g);
            o.read(F4, m);
            V TFfirst = V(), TFsecond = V();
            int seen = 0, first = -1;
            for (int l = 0; l < 4; l++) {
                if (!(m >> l & 1)) continue;
                const int j = 4 * g + l;
                const V Q = O::load(rr->prev + 16 * (size_t)idx[j]);
                o.read(Q);
                const float(*s)[4] = sv[g];
                const V C = O::of(s[0][l], s[1][l], s[2][l], s[3][l]);
                const V d = O::of(s[4][l], s[5][l], s[6][l], s[7][l]);
                V TF;
                response(o, K, P[j], Q, C, d, O::setf(s[8][l]), O::setf(s[9][l]), O::bcast(F4, l), Pn[j], TF, false, nullptr);
                stP |= 1u << j;
                if (seen == 0) TFfirst = TF, first = j, Qn[j] = o.add(Q, TF);   /* Q(first) + T f (first) */
                else if (seen == 1) TFsecond = TF, Qn[first] = o.add(TFsecond, Qn[first]);   /* T f (second) + that */
                else Qn[j] = o.add(Q, TF), stQ |= 1u << j;
                if (seen == 0) stQ |= 1u << j;
                seen++;
            }
            (void)TFfirst;
            rr->contacts += (uint32_t)seen;
        }
        if (!o.ok(fz)) { rr->why = CLOTH_CAP_VALUES; return; }
        for (int j = 0; j < 16; j++)
            if (stP >> j & 1) O::store(rr->pos + 16 * (size_t)idx[j], Pn[j]);
        for (int j = 0; j < 16; j++)
            if (stQ >> j & 1) O::store(rr->prev + 16 * (size_t)idx[j], Qn[j]);
        if (rr->masks) rr->masks[i] = (uint16_t)contact;
        rr->done = i + 1;
    }
}

/* the tail: one particle at a time (stores before the next particle: a later index may repeat an earlier one) */
template <class O> void tail(ClothCapTail *tt) {
    using V = typename O::V;
    O o;
    Consts<O> K(tt->k);
    const int fz = tt->k->fz;
    tt->done = 0, tt->why = CLOTH_CAP_ALL, tt->contacts = 0, tt->last_contact = 0, tt->v17_set = 0;
    for (uint32_t i = 0; i < tt->n; i++) {
        const uint32_t ix = kc::ld16(tt->idx + 2 * i);
        o.reset();
        shared(o, K);
        const V P = O::load(tt->pos + 16 * (size_t)ix);
        o.read(P);
        const uint8_t *pd = tt->pd + 16 * (size_t)ix;
        const V R = O::set1(ld32(pd + 8));
        o.read(R, 1);
        const V e = o.sub(P, K.a, 7);
        const V m = o.mul(K.ab, e, 7);
        const V dot = o.add(o.add(O::bcast(m, 0), O::bcast(m, 1), 1), O::bcast(m, 2), 1);   /* (x + y) + z */
        const float t0 = O::lanef(o.mul(dot, K.k, 1), 0);
        /* FCMP t, 1.0; FCSEL gt; FCMP t, #0.0; FCSEL mi (+0): -0 stays, a NaN stays */
        const float t = t0 < 0.0f ? 0.0f : t0 > 1.0f ? 1.0f : t0;
        const V C = o.add(K.a, o.mul(K.ab, O::setf(t)));
        const V d = o.sub(P, C);
        const V d2 = o.mul(d, d, 7);
        const float L = O::lanef(o.add(o.add(O::bcast(d2, 0), O::bcast(d2, 1), 1), O::bcast(d2, 2), 1), 0);
        /* FCMP L, 0x007fffff; b.ls: no root when L <= the constant (as FZ reads it); a NaN takes the root */
        const float c7f = bf(tt->k->fz ? 0u : 0x007fffffu);
        const int root = !(L <= c7f);
        float rt = 0.0f;
        if (root) {
            const V Lv = O::setf(L);
            const V r0 = o.rsqrte(Lv);
            const V r1 = o.mul(r0, o.rsqrts(Lv, o.mul(r0, r0)));
            rt = O::lanef(o.mul(r1, o.rsqrts(Lv, o.mul(r1, r1))), 0);
        }
        const float rad = bf(tt->k->rad), kk = bf(tt->k->k), Rs = bf(ld32(pd + 8));
        /* v7 = ((L r) - [rad, k]) - [R, R], two lanes (lane 1 only for the registers) */
        const V v7 = o.sub(o.sub(O::make(fb(L * rt), fb(L * rt), 0, 0), O::make(fb(rad), fb(kk), 0, 0), 3),
                           O::make(fb(Rs), fb(Rs), 0, 0), 3);
        o.check(O::setf(L * rt), 1);
        const int hit = O::lanef(v7, 0) < 0.0f;   /* FCMP s7, #0.0; b.pl: no contact unless N */
        V regs[5];
        V Pn = P, TF = P, Q = P;
        if (hit) {
            Q = O::load(tt->prev + 16 * (size_t)ix);
            o.read(Q);
            const V f = O::set1(ld32(pd + 12));
            o.read(f, 1);
            response(o, K, P, Q, C, d, O::setf(rt), R, f, Pn, TF, true, regs);
        }
        const V Qn = hit ? o.add(Q, TF) : Q;
        if (!o.ok(fz)) { tt->why = CLOTH_CAP_VALUES; return; }
        uint8_t buf[16];
        if (hit) {
            O::store(tt->pos + 16 * (size_t)ix, Pn);
            O::store(tt->prev + 16 * (size_t)ix, Qn);
            O::store(buf, Qn), memcpy(tt->v2, buf, 16);
            O::store(buf, regs[0]), memcpy(tt->v3, buf, 16);
            O::store(buf, Q), memcpy(tt->v4, buf, 16);
            tt->v5[0] = ld32(pd + 12), tt->v5[1] = tt->v5[2] = tt->v5[3] = 0;
            O::store(buf, regs[1]), memcpy(tt->v6, buf, 16);
            O::store(buf, regs[2]), memcpy(tt->v7, buf, 16);
            O::store(buf, regs[3]), memcpy(tt->v16, buf, 16);
            O::store(buf, regs[4]), memcpy(tt->v17, buf, 16);
            tt->v17_set = 1, tt->contacts++;
        } else {
            O::store(buf, P), memcpy(tt->v2, buf, 16);
            tt->v3[0] = tt->k->rad, tt->v3[1] = tt->k->k, tt->v3[2] = tt->v3[3] = 0;
            O::store(buf, C), memcpy(tt->v4, buf, 16);
            O::store(buf, d), memcpy(tt->v5, buf, 16);
            tt->v6[0] = tt->v6[1] = ld32(pd + 8), tt->v6[2] = tt->v6[3] = 0;
            O::store(buf, v7), memcpy(tt->v7, buf, 16);
            O::store(buf, O::make(fb(rt), root ? fb(rt) : 0u, 0, 0)), memcpy(tt->v16, buf, 16);
        }
        tt->last_contact = hit, tt->last_off = ix << 4;
        tt->done = i + 1;
    }
}

}  // namespace

extern "C" void cloth_capsule_records_scalar(ClothCapRecords *r) { records<OpsS>(r); }
extern "C" void cloth_capsule_tail_scalar(ClothCapTail *t) { tail<OpsS>(t); }
#if KC_SIMD
extern "C" void cloth_capsule_records(ClothCapRecords *r) { records<OpsV>(r); }
extern "C" void cloth_capsule_tail(ClothCapTail *t) { tail<OpsV>(t); }
#else
extern "C" void cloth_capsule_records(ClothCapRecords *r) { records<OpsS>(r); }
extern "C" void cloth_capsule_tail(ClothCapTail *t) { tail<OpsS>(t); }
#endif
