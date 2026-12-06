/* vfx_pemit.c: the particle emitter's per-frame buffer update and draw constants (SPEC.md sections 2 and 3).
   Exact scalar path through pemit_arm.h (both builds; the only path on plain x86-64) and, on x86-64-v3, a SIMD path
   whose agreement with the Arm is guarded (no NaN anywhere; under FZ no subnormal or smallest-normal operand or
   result). A guarded-out call falls back to the scalar path, which detects the FZ round-up interval exactly. */
#include <stdint.h>
#include <string.h>
#include "vfx_pemit.h"

static _Thread_local int pe_roundup;
#define PEMIT_ON_FZ_ROUNDUP() (pe_roundup = 1)
#include "pemit_arm.h"

#include <xmmintrin.h>
#if defined(__AVX2__) && defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#define PE_FAST 1
#endif

#define K_RAD 0x3c8efa35u
#define K_INV 0x3e22f983u
#define K_TAU 0x40c90fdbu
#define K_HALF 0x3fc90fdbu
#define K_PI 0x40490fdbu
#define K_ONE 0x3f800000u
#define SGN 0x80000000u

static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

/* Float inputs of the draw constants (host pointers) */
typedef struct {
    const uint8_t *sc, *ab, *ar, *ob, *or_, *ak, *ok, *m, *sn, *cs, *p, *q, *c, *d;
} DrawIn;

/* ---- exact scalar path: fills the float rows of the block; returns 0 when the FZ round-up interval was hit ---- */
static int draw_exact(const DrawIn *in, uint8_t *blk, int fz) {
    uint32_t ang[3], T[3], sn[3], cs[3], SN[5], CS[5];
    pe_roundup = 0;
    for (int i = 0; i < 5; i++) SN[i] = ld32(in->sn + 4 * i), CS[i] = ld32(in->cs + 4 * i);
    for (int k = 0; k < 3; k++) {
        uint32_t deg = pa_fma(ld32(in->ab + 4 * k), ld32(in->ak + 4 * k), ld32(in->ar + 4 * k), fz);
        ang[k] = pa_mul(deg, K_RAD, fz);
        T[k] = pa_fma(ld32(in->ob + 4 * k), ld32(in->ok + 4 * k), ld32(in->or_ + 4 * k), fz);
    }
    for (int k = 0; k < 3; k++) {
        const uint32_t x = ang[k];
        const uint32_t n = pa_rint(pa_mul(x, K_INV, fz), fz);
        const uint32_t y = pa_fma(x, K_TAU | SGN, n, fz);
        const int g = pa_gt(y, K_HALF, fz);
        const uint32_t d1 = pa_sub(K_PI, y, fz), y1 = g ? d1 : y;
        const int l = pa_gt(K_HALF | SGN, y1, fz);
        const uint32_t d2 = pa_sub(K_PI | SGN, y1, fz), y2 = l ? d2 : y1;
        const uint32_t z = pa_mul(y2, y2, fz);
        uint32_t p = pa_fma(SN[1], pa_neg(z), SN[0], fz);
        p = pa_fma(pa_neg(SN[2]), z, p, fz);
        p = pa_fma(SN[3], z, p, fz);
        p = pa_fma(pa_neg(SN[4]), z, p, fz);
        p = pa_fma(K_ONE, z, p, fz);
        sn[k] = pa_mul(y2, p, fz);
        uint32_t c = pa_fma(CS[1], pa_neg(z), CS[0], fz);
        c = pa_fma(pa_neg(CS[2]), z, c, fz);
        c = pa_fma(CS[3], z, c, fz);
        c = pa_fma(pa_neg(CS[4]), z, c, fz);
        c = pa_fma(K_ONE, z, c, fz);
        cs[k] = (g || l) ? pa_neg(c) : c;
    }
    const uint32_t P0 = ld32(in->p), P1 = ld32(in->p + 4), Q0 = ld32(in->q), Q1 = ld32(in->q + 4);
    const uint32_t g0a[4] = {cs[2], sn[2], sn[1], 0}, g0b[4] = {cs[1], cs[1], P0, P1};
    const uint32_t ka[4] = {sn[1], sn[1], cs[1], 0}, kb[4] = {cs[2], sn[2], Q0, Q1};
    const uint32_t J[4] = {sn[2], cs[2], 0, 0};
    uint32_t G[3][4], U0[4], R[3][4];
    for (int j = 0; j < 4; j++) {
        G[0][j] = pa_mul(g0a[j], g0b[j], fz);
        U0[j] = pa_mul(g0b[j], g0a[j], fz);
        const uint32_t K = pa_mul(ka[j], kb[j], fz);
        G[1][j] = pa_add(pa_mul(K, sn[0], fz), pa_mul(pa_mul(J[j], cs[0], fz), ld32(in->c + 4 * j), fz), fz);
        G[2][j] = pa_add(pa_mul(K, cs[0], fz), pa_mul(pa_mul(J[j], sn[0], fz), ld32(in->d + 4 * j), fz), fz);
    }
    for (int r = 0; r < 3; r++) {
        const uint32_t s = ld32(in->sc + 4 * r);
        for (int j = 0; j < 4; j++) R[r][j] = pa_mul(G[r][j], s, fz);
    }
    const uint8_t *M = in->m;
    for (int r = 0; r < 4; r++) {
        const uint32_t *v = r < 3 ? R[r] : T;
        for (int j = 0; j < 4; j++) {
            uint32_t e = pa_mul(ld32(M + 4 * j), v[0], fz);
            e = pa_fma(e, ld32(M + 16 + 4 * j), v[1], fz);
            e = pa_fma(e, ld32(M + 32 + 4 * j), v[2], fz);
            if (r == 3) e = j < 3 ? pa_add(ld32(M + 48 + 4 * j), e, fz) : K_ONE;
            st32(blk + 16 * r + 4 * j, e);
        }
    }
    for (int r = 0; r < 3; r++)
        for (int j = 0; j < 4; j++) st32(blk + 0xc0 + 16 * r + 4 * j, R[r][j]);
    for (int j = 0; j < 4; j++) {
        st32(blk + 0x100 + 4 * j, U0[j]);
        st32(blk + 0x110 + 4 * j, G[1][j]);
        st32(blk + 0x120 + 4 * j, G[2][j]);
    }
    for (int j = 0; j < 3; j++) st32(blk + 0xf0 + 4 * j, T[j]), st32(blk + 0x130 + 4 * j, T[j]);
    st32(blk + 0xfc, K_ONE), st32(blk + 0x13c, K_ONE);
    return !pe_roundup;
}

#ifdef PE_FAST
static inline __m128 ld3(const uint8_t *p) {
    return _mm_movelh_ps(_mm_castpd_ps(_mm_load_sd((const double *)p)), _mm_load_ss((const float *)p + 2));
}
static inline __m128 kf(uint32_t u) { return _mm_castsi128_ps(_mm_set1_epi32((int)u)); }
#define BC(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
/* under FZ: |v| a nonzero subnormal or the smallest normal (either side of the round-up interval) */
#define TINY(v)                                                                                           (bad = fz ? _mm_or_si128(bad, _mm_cmpgt_epi32(_mm_add_epi32(_mm_and_si128(_mm_castps_si128(v), absm), bias),                                                   bias))                                                                    : bad)
#define NANCHK(v) (nan = _mm_or_ps(nan, _mm_cmpunord_ps(v, v)))

/* fused(a, b, c) = a + b * c */
#define FUSED(a, b, c) _mm_fmadd_ps(b, c, a)

static inline __attribute__((always_inline)) int draw_fast(const DrawIn *in, uint8_t *blk, const int fz) {
    const __m128i absm = _mm_set1_epi32(0x7fffffff), bias = _mm_set1_epi32(0x7f7fffff);
    __m128i bad = _mm_setzero_si128();
    __m128 nan = _mm_setzero_ps();
    const __m128 sgn = kf(SGN), one = kf(K_ONE);
    const __m128 AB = ld3(in->ab), AK = ld3(in->ak), AR = ld3(in->ar);
    const __m128 OB = ld3(in->ob), OK = ld3(in->ok), OR = ld3(in->or_), SC = ld3(in->sc);
    const __m128 M0 = _mm_loadu_ps((const float *)in->m), M1 = _mm_loadu_ps((const float *)(in->m + 16));
    const __m128 M2 = _mm_loadu_ps((const float *)(in->m + 32)), M3 = ld3(in->m + 48);
    const __m128 SNl = _mm_loadu_ps((const float *)in->sn), CSl = _mm_loadu_ps((const float *)in->cs);
    const __m128 SN4 = _mm_load_ss((const float *)in->sn + 4), CS4 = _mm_load_ss((const float *)in->cs + 4);
    const __m128 Pv = _mm_castpd_ps(_mm_load_sd((const double *)in->p));
    const __m128 Qv = _mm_castpd_ps(_mm_load_sd((const double *)in->q));
    const __m128 Cv = _mm_loadu_ps((const float *)in->c), Dv = _mm_loadu_ps((const float *)in->d);
    TINY(AB), TINY(AK), TINY(AR), TINY(OB), TINY(OK), TINY(OR), TINY(SC);
    TINY(M0), TINY(M1), TINY(M2), TINY(M3), TINY(SNl), TINY(CSl), TINY(SN4), TINY(CS4);
    TINY(Pv), TINY(Qv), TINY(Cv), TINY(Dv);

    const __m128 deg = FUSED(AB, AK, AR);
    const __m128 x = _mm_mul_ps(deg, kf(K_RAD));
    const __m128 T = FUSED(OB, OK, OR);
    TINY(deg), TINY(x), TINY(T);
    const __m128 xi = _mm_mul_ps(x, kf(K_INV));
    const __m128 n = _mm_round_ps(xi, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    const __m128 y = FUSED(x, kf(K_TAU | SGN), n);
    TINY(xi), TINY(y);
    const __m128 g = _mm_cmpgt_ps(y, kf(K_HALF));
    const __m128 y1 = _mm_blendv_ps(y, _mm_sub_ps(kf(K_PI), y), g);
    const __m128 l = _mm_cmplt_ps(y1, kf(K_HALF | SGN));
    const __m128 y2 = _mm_blendv_ps(y1, _mm_sub_ps(kf(K_PI | SGN), y1), l);
    const __m128 z = _mm_mul_ps(y2, y2), nz = _mm_xor_ps(z, sgn);
    TINY(y1), TINY(y2), TINY(z);
    __m128 p = FUSED(BC(SNl, 1), nz, BC(SNl, 0));
    TINY(p);
    p = FUSED(_mm_xor_ps(BC(SNl, 2), sgn), z, p), TINY(p);
    p = FUSED(BC(SNl, 3), z, p), TINY(p);
    p = FUSED(_mm_xor_ps(BC(SN4, 0), sgn), z, p), TINY(p);
    p = FUSED(one, z, p), TINY(p);
    const __m128 s = _mm_mul_ps(y2, p);
    __m128 c = FUSED(BC(CSl, 1), nz, BC(CSl, 0));
    TINY(c), TINY(s);
    c = FUSED(_mm_xor_ps(BC(CSl, 2), sgn), z, c), TINY(c);
    c = FUSED(BC(CSl, 3), z, c), TINY(c);
    c = FUSED(_mm_xor_ps(BC(CS4, 0), sgn), z, c), TINY(c);
    c = FUSED(one, z, c), TINY(c);
    c = _mm_xor_ps(c, _mm_and_ps(_mm_or_ps(g, l), sgn));

    const __m128 hi = _mm_unpackhi_ps(c, s);                               /* [c2, s2, c3, s3] */
    const __m128 A0 = _mm_insert_ps(hi, s, (1 << 6) | (2 << 4) | 8);       /* [c2, s2, s1, 0] */
    const __m128 B0 = _mm_movelh_ps(BC(c, 1), Pv);                         /* [c1, c1, P0, P1] */
    const __m128 Ka = _mm_insert_ps(BC(s, 1), c, (1 << 6) | (2 << 4) | 8); /* [s1, s1, c1, 0] */
    const __m128 Kb = _mm_movelh_ps(hi, Qv);                               /* [c2, s2, Q0, Q1] */
    const __m128 J = _mm_shuffle_ps(hi, _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 0, 1));
    const __m128 s0 = BC(s, 0), c0 = BC(c, 0);
    const __m128 G0 = _mm_mul_ps(A0, B0), K = _mm_mul_ps(Ka, Kb);
    const __m128 Ks = _mm_mul_ps(K, s0), Kc = _mm_mul_ps(K, c0);
    const __m128 Jc = _mm_mul_ps(J, c0), Js = _mm_mul_ps(J, s0);
    const __m128 JcC = _mm_mul_ps(Jc, Cv), JsD = _mm_mul_ps(Js, Dv);
    const __m128 G1 = _mm_add_ps(Ks, JcC), G2 = _mm_add_ps(Kc, JsD);
    TINY(G0), TINY(K), TINY(Ks), TINY(Kc), TINY(Jc), TINY(Js), TINY(JcC), TINY(JsD), TINY(G1), TINY(G2);
    const __m128 R0 = _mm_mul_ps(G0, BC(SC, 0)), R1 = _mm_mul_ps(G1, BC(SC, 1)), R2 = _mm_mul_ps(G2, BC(SC, 2));
    TINY(R0), TINY(R1), TINY(R2);
#define XROW(out, r)                                                      \
    do {                                                                  \
        __m128 e_ = _mm_mul_ps(M0, BC(r, 0));                             \
        TINY(e_);                                                         \
        e_ = _mm_fmadd_ps(M1, BC(r, 1), e_), TINY(e_);                    \
        out = _mm_fmadd_ps(M2, BC(r, 2), e_), TINY(out);                  \
    } while (0)
    __m128 E0, E1, E2, XT;
    XROW(E0, R0);
    XROW(E1, R1);
    XROW(E2, R2);
    XROW(XT, T);
    __m128 E3 = _mm_add_ps(M3, XT);
    TINY(E3);
    E3 = _mm_blend_ps(E3, one, 8);
    const __m128 T1 = _mm_blend_ps(T, one, 8);
    NANCHK(E0), NANCHK(E1), NANCHK(E2), NANCHK(E3), NANCHK(R0), NANCHK(R1), NANCHK(R2), NANCHK(T1);
    NANCHK(G1), NANCHK(G2);
    if (fz) nan = _mm_or_ps(nan, _mm_castsi128_ps(bad));
    if (!_mm_testz_ps(nan, nan) || (fz && !_mm_testz_si128(bad, bad))) return 0;
    float *b = (float *)blk;
    _mm_storeu_ps(b + 0, E0), _mm_storeu_ps(b + 4, E1), _mm_storeu_ps(b + 8, E2), _mm_storeu_ps(b + 12, E3);
    _mm_storeu_ps(b + 48, R0), _mm_storeu_ps(b + 52, R1), _mm_storeu_ps(b + 56, R2), _mm_storeu_ps(b + 60, T1);
    _mm_storeu_ps(b + 64, G0), _mm_storeu_ps(b + 68, G1), _mm_storeu_ps(b + 72, G2), _mm_storeu_ps(b + 76, T1);
    return 1;
}
#endif

typedef struct { uint64_t a, n; } Rg;
static inline int ov(Rg x, Rg y) { return x.n && y.n && x.a < y.a + y.n && y.a < x.a + x.n; }

#define DECLINE(r) do { *why = (r); return 0; } while (0)

int vfx_pemit(const PemitCall *call, PemitOut *o, int *why) {
    const PemitRange range = call->range, store = call->store;
    const uint64_t E = call->emitter;
    const int64_t slot = call->slot;
    const uint8_t *em = (const uint8_t *)range(E, 0x578);
    if (!em) DECLINE(PEMIT_RANGE);

    Rg in[24];   /* independent non-copy inputs other than the record */
    int nin = 0;
    Rg src[3] = {{0, 0}, {0, 0}, {0, 0}};
    Rg W = {0, 0}, MK = {0, 0}, BK = {0, 0};
    const Rg REC = {E, 0x574};

    o->word_written = 0, o->marks_written = 0, o->block_written = 0;
    o->copy[0].n = o->copy[1].n = o->copy[2].n = 0;

    /* 2.1 */
    if (em[0x1b8] == 1) {
        const uint64_t wa = ld64(em + 0x108);
        if (wa) {
            o->word_written = 1, o->word_at = wa, o->word = ld32(em + 0xe8);
            W.a = wa, W.n = 4;
        }
        const uint32_t first = ld32(em + 0x140), end = ld32(em + 0x144);
        if (end > first) {
            o->copy[0].from = ld64(em + 0x128) + first;
            o->copy[0].to = ld64(em + 0x1d8) + ld64(em + 0x1c0) * (uint64_t)slot + first;
            o->copy[0].n = end - first;
        }
    }
    /* 2.2 */
    if ((int32_t)ld32(em + 0x20) == 1 && em[0x288] == 1) {
        const uint8_t *pn = (const uint8_t *)range(call->system + 0x568, 4);
        if (!pn) DECLINE(PEMIT_RANGE);
        in[nin++] = (Rg){call->system + 0x568, 4};
        const int32_t n = (int32_t)ld32(pn);
        if (n > 3 || slot < 0 || slot > 2) DECLINE(PEMIT_SLOT);
        int32_t mk[6];
        memcpy(mk, em + 0x110, 24);
        const int32_t nlo = (int32_t)ld32(em + 0x218), nhi = (int32_t)ld32(em + 0x21c);
        for (int i = 0; i < n; i++) {
            if (nlo < mk[i]) mk[i] = nlo;
            if (nhi > mk[3 + i]) mk[3 + i] = nhi;
        }
        const uint64_t base = ld64(em + 0x2a8) + ld64(em + 0x290) * (uint64_t)slot;
        const uint64_t s2 = ld64(em + 0x1f8);
        if ((int32_t)ld32(em + 0x220) <= 1) {
            o->copy[1].to = base, o->copy[1].from = s2, o->copy[1].n = ld64(em + 0x200);
        } else {
            const int32_t lo = mk[slot], hi = mk[3 + slot];
            if (hi >= lo) {
                const uint64_t size = ld64(em + 0x208);
                const uint64_t off = size * (uint64_t)(int64_t)lo;
                const uint32_t cnt = (uint32_t)hi - (uint32_t)lo + 1u;
                o->copy[1].to = base + off, o->copy[1].from = s2 + off, o->copy[1].n = size * (uint64_t)cnt;
            }
        }
        mk[slot] = 0x7fffffff, mk[3 + slot] = -1;
        memcpy(o->marks, mk, 24);
        o->marks_written = 1;
        MK.a = E + 0x110, MK.n = 24;
    }
    /* 2.3 */
    if (em[0x2e0] == 1) {
        const int32_t k = (int32_t)ld32(em + 0xd0);
        if (k >= 1) {
            o->copy[2].from = ld64(em + 0x2c8);
            o->copy[2].to = ld64(em + 0x300) + ld64(em + 0x2e8) * (uint64_t)slot;
            o->copy[2].n = 16u * (uint64_t)k;
        }
    }
    /* 2.4: the draw inputs */
    DrawIn di;
    const uint8_t *sys = 0, *s270 = 0, *s300 = 0, *s320 = 0;
    const int draw = em[0x4f0] == 1;
    if (draw) {
        const uint64_t S = call->system, T = call->set;
#define RD(dst, addr, len)                                    \
    do {                                                      \
        const uint64_t a_ = (addr);                           \
        if (!((dst) = (const uint8_t *)range(a_, (len))))     \
            DECLINE(PEMIT_RANGE);                             \
        in[nin++] = (Rg){a_, (len)};                          \
    } while (0)
        RD(sys, S + 0xea0, 16);
        RD(di.m, T + 0x70, 64);
        RD(s270, T + 0x270, 80);
        RD(s300, T + 0x300, 16);
        RD(s320, T + 0x320, 32);
        RD(di.sc, ld64(em + 0x530), 12);
        RD(di.ab, ld64(em + 0x538), 12);
        RD(di.ar, ld64(em + 0x540), 12);
        RD(di.ob, ld64(em + 0x558), 12);
        RD(di.or_, ld64(em + 0x560), 12);
        const uint8_t *cell;
        RD(cell, PEMIT_SINE_CELL, 8);
        RD(di.sn, ld64(cell), 20);
        RD(cell, PEMIT_COSINE_CELL, 8);
        RD(di.cs, ld64(cell), 20);
        RD(di.p, PEMIT_ROW_P, 8);
        RD(di.q, PEMIT_ROW_Q, 8);
        RD(di.c, PEMIT_ROW_C, 16);
        RD(di.d, PEMIT_ROW_D, 16);
        di.ak = em + 0x548, di.ok = em + 0x568;
        BK.a = ld64(em + 0x508) + ld64(em + 0x520) * (uint64_t)slot, BK.n = PEMIT_BLOCK_SIZE;
    }
    /* grants: copy sources (range), outputs (store) */
    for (int i = 0; i < 3; i++)
        if (o->copy[i].n) {
            src[i] = (Rg){o->copy[i].from, o->copy[i].n};
            if (!range(src[i].a, src[i].n)) DECLINE(PEMIT_RANGE);
        }
    Rg dst[3];
    for (int i = 0; i < 3; i++) dst[i] = (Rg){o->copy[i].to, o->copy[i].n};
    if (W.n && !store(W.a, 4)) DECLINE(PEMIT_STORE);
    for (int i = 0; i < 3; i++)
        if (dst[i].n && !store(dst[i].a, dst[i].n)) DECLINE(PEMIT_STORE);
    if (MK.n && !store(MK.a, 24)) DECLINE(PEMIT_STORE);
    if (BK.n && !store(BK.a, BK.n)) DECLINE(PEMIT_STORE);

    /* 1.4: aliasing */
    {
        const Rg F = {call->frame, PEMIT_FRAME_SIZE};
        const Rg outs[6] = {W, dst[0], dst[1], dst[2], MK, BK};
        if (ov(F, REC)) DECLINE(PEMIT_ALIAS);
        for (int i = 0; i < nin; i++)
            if (ov(F, in[i])) DECLINE(PEMIT_ALIAS);
        for (int i = 0; i < 3; i++)
            if (ov(F, src[i])) DECLINE(PEMIT_ALIAS);
        for (int i = 0; i < 6; i++) {
            if (ov(F, outs[i])) DECLINE(PEMIT_ALIAS);
            for (int j = i + 1; j < 6; j++)
                if (ov(outs[i], outs[j])) DECLINE(PEMIT_ALIAS);
            for (int j = 0; j < nin; j++)
                if (ov(outs[i], in[j])) DECLINE(PEMIT_ALIAS);
        }
        /* copy destinations and the block: no input at all */
        const Rg strict[4] = {dst[0], dst[1], dst[2], BK};
        for (int i = 0; i < 4; i++) {
            if (ov(strict[i], REC)) DECLINE(PEMIT_ALIAS);
            for (int j = 0; j < 3; j++)
                if (ov(strict[i], src[j])) DECLINE(PEMIT_ALIAS);
        }
        /* the marks: any input but the record */
        for (int j = 0; j < 3; j++)
            if (ov(MK, src[j])) DECLINE(PEMIT_ALIAS);
        /* the word: not the record, at most one active copy source */
        if (ov(W, REC)) DECLINE(PEMIT_ALIAS);
        if (ov(W, src[0]) + ov(W, src[1]) + ov(W, src[2]) > 1) DECLINE(PEMIT_ALIAS);
    }

    /* 3: the block */
    if (draw) {
        uint8_t *blk = o->block;
        int ok;
        const unsigned csr = _mm_getcsr();
#ifdef PE_FAST
        ok = call->fz ? draw_fast(&di, blk, 1) : draw_fast(&di, blk, 0);
        if (!ok) ok = draw_exact(&di, blk, call->fz != 0);
#else
        ok = draw_exact(&di, blk, call->fz != 0);
#endif
        _mm_setcsr(csr);
        if (!ok) DECLINE(PEMIT_VALUE);
        static const uint32_t ones[8] = {K_ONE, K_ONE, K_ONE, K_ONE, K_ONE, K_ONE, K_ONE, K_ONE};
        memcpy(blk + 0x40, di.m, 64);
        st32(blk + 0x7c, K_ONE);
        memcpy(blk + 0x80, s270, 64);
        st32(blk + 0xbc, K_ONE);
        memcpy(blk + 0x140, s270 + 0x40, 12), memcpy(blk + 0x14c, em + 0xe4, 4);
        memcpy(blk + 0x150, di.sc, 12), memcpy(blk + 0x15c, em + 0xdc, 4);
        memcpy(blk + 0x160, s300, 12), memcpy(blk + 0x16c, em + 0xe0, 4);
        memcpy(blk + 0x170, s320, 16);
        memcpy(blk + 0x180, ones, 32);
        memcpy(blk + 0x1a0, em + 0xd4, 8), memset(blk + 0x1a8, 0, 8);
        memcpy(blk + 0x1b0, s320 + 0x10, 12), memset(blk + 0x1bc, 0, 4);
        memcpy(blk + 0x1c0, sys, 12), memset(blk + 0x1cc, 0, 4);
        o->block_written = 1, o->block_at = BK.a;
    }
    *why = PEMIT_DONE;
    return 1;
}
