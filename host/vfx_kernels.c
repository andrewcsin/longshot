/* (longshot) The native particle kernels (HOS_NATIVE_VFX, wired in host/oot_vfx.c): three of the game's particle effect
   routines (NintendoWare vfx3), bit for bit the game's.

   The rule they keep (as host/pose_kernels.c): the host runs IEEE binary32 with round to nearest and no flush to zero, and
   a call is taken only when every operand and every result of every float operation it does, all four lanes (the lanes
   the game computes and throws away too), is zero or has a magnitude in [2^-63, 2^63). Then no result is tiny, infinite
   or NaN, IEEE gives the Arm result bit for bit with FPCR.FZ on or off, and the only flag the game's instructions can
   raise is IXC, which the hooks' gate (RECOMP_FPX_OPEN) requires already set. Checked: every float loaded from guest
   memory that an operation uses and every float operation's result, all lanes, in two running unsigned min / max
   accumulators over |x| (zero counted as 2^-63); every other operand is a constant of the routine (all in the class) or
   one of those moved or masked by a bitwise step. Anything else is declined before a byte is written.

   The code is the game's instruction sequence, statement for statement (addresses in the comments), on SSE vectors:
   FMUL / FADD / FSUB 4S = mulps / addps / subps; FMLA = fmadd (a*b + d, one rounding); FMLS = fnmadd (d - a*b, one
   rounding, the same value and zero sign as d + (-a)*b); FADDP = haddps; FRINTN = roundps to nearest even; FRECPS =
   fnmadd(a, b, 2); FRECPE = the Arm table (vfx_frecpe32) on lane 0, broadcast (the game applies it to four equal lanes).
   It needs SSE4.1 and FMA (x86-64-v3); without FMA every call is declined (VFX_NO_FMA) and the game's code runs.
   powf is the game's (host/vfx_powf.c). The compiler must not fuse a product into a sum: the pragma below. */
#include "vfx_kernels.h"

#include <stddef.h>
#include <string.h>
#if defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#define VFX_VECTOR 1
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

float vfx_game_powf(float x, float y);   /* vfx_powf.c: the game's powf (optimized-routines v23.01 + its |y| == 1 shortcut) */

uint32_t vfx_frecpe32(uint32_t x) {
    /* Arm FPRecipEstimate for a normal binary32 x whose 1/x is normal: 9-bit RecipEstimate of '1':fraction<22:15>,
       exponent 253 - exp. (In the class exp is 64..190, so the result exponent is 63..189.) */
    const uint32_t exp = (x >> 23) & 0xff;
    uint32_t a = 256u | ((x >> 15) & 0xffu);
    a = a * 2 + 1;
    const uint32_t b = (1u << 19) / a;
    const uint32_t r = (b + 1) / 2;   /* 256..511 */
    const uint32_t rexp = 253u - exp;
    return (x & 0x80000000u) | (rexp << 23) | ((r & 0xffu) << 15);
}

#ifdef VFX_VECTOR
typedef __m128 V;

static inline uint32_t bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline float flt(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }

/* the class accumulators: |x| with zero as 2^-63; done when min >= 2^-63 and max < 2^63 */
typedef struct K { __m128i lo, hi; } K;
static inline void k_init(K *k) { k->lo = _mm_set1_epi32(0x20000000), k->hi = _mm_setzero_si128(); }
static inline V k_c(K *k, V v) {
    const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    const __m128i a0 = _mm_or_si128(a, _mm_and_si128(_mm_cmpeq_epi32(a, _mm_setzero_si128()), _mm_set1_epi32(0x20000000)));
    k->lo = _mm_min_epu32(k->lo, a0), k->hi = _mm_max_epu32(k->hi, a);
    return v;
}
static inline float k_c1(K *k, float f) { k_c(k, _mm_set_ss(f)); return f; }
static inline int k_ok(const K *k) {
    const __m128i l = _mm_min_epu32(k->lo, _mm_shuffle_epi32(k->lo, 0x4e)), h = _mm_max_epu32(k->hi, _mm_shuffle_epi32(k->hi, 0x4e));
    const uint32_t mn = (uint32_t)_mm_cvtsi128_si32(_mm_min_epu32(l, _mm_shuffle_epi32(l, 0xb1)));
    const uint32_t mx = (uint32_t)_mm_cvtsi128_si32(_mm_max_epu32(h, _mm_shuffle_epi32(h, 0xb1)));
    return mn >= 0x20000000u && mx < 0x5f000000u;
}
static inline V v_z(void) { return _mm_setzero_ps(); }
static inline V v_dupb(uint32_t b) { return _mm_castsi128_ps(_mm_set1_epi32((int)b)); }
#define V_DUP(L, v) _mm_shuffle_ps((v), (v), (L) * 0x55)
#define V_LANE(L, v) ((uint32_t)_mm_extract_ps((v), (L)))
/* TBL Vd.8B, {Vn.16B}, Vm.8B with whole-lane index words: lanes a, b, then zeros */
#define V_TBL(A, B, n) _mm_shuffle_ps((n), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, (B), (A)))
static inline V v_hi(V d, V n) { return _mm_movelh_ps(d, n); }   /* mov Vd.d[1], Vn.d[0] */
static inline V v_zip1(V a, V b) { return _mm_unpacklo_ps(a, b); }
static inline V v_zip2(V a, V b) { return _mm_unpackhi_ps(a, b); }
static inline V v_bic(V a, V m) { return _mm_andnot_ps(m, a); }
static inline V v_mvn(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32(-1))); }
static inline V v_sel(V m, V t, V f) { return _mm_or_ps(_mm_and_ps(m, t), _mm_andnot_ps(m, f)); }   /* m ? t : f, bitwise */
static inline V v_fneg(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
static inline V v_fcmeq0(V a) { return _mm_cmpeq_ps(a, _mm_setzero_ps()); }
static inline V v_fcmgt(V a, V b) { return _mm_cmpgt_ps(a, b); }

static inline V k_fmul(K *k, V a, V b) { return k_c(k, _mm_mul_ps(a, b)); }
static inline V k_fadd(K *k, V a, V b) { return k_c(k, _mm_add_ps(a, b)); }
static inline V k_fsub(K *k, V a, V b) { return k_c(k, _mm_sub_ps(a, b)); }
static inline V k_fmla(K *k, V d, V a, V b) { return k_c(k, _mm_fmadd_ps(a, b, d)); }
static inline V k_fmls(K *k, V d, V a, V b) { return k_c(k, _mm_fnmadd_ps(a, b, d)); }
static inline V k_faddp(K *k, V a, V b) { return k_c(k, _mm_hadd_ps(a, b)); }
static inline V k_frecps(K *k, V a, V b) { return k_c(k, _mm_fnmadd_ps(a, b, _mm_set1_ps(2.0f))); }
static inline V k_frintn(K *k, V a) { return k_c(k, _mm_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC)); }
static inline float k_mul1(K *k, float a, float b) { return k_c1(k, a * b); }
static inline float k_fma1(K *k, float d, float a, float b) {
    return k_c1(k, _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(d))));
}

static inline int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/* Lane selectors and IEEE-754 constants required by the operations implemented below.
   Compare them with the player's read-only image before using the kernels. */
static int g_consts_state;   /* 0 not looked at, 1 equal, -1 different or unreachable */
#define LANE(n) (4 * (n)), (4 * (n) + 1), (4 * (n) + 2), (4 * (n) + 3)
#define FLOAT_WORD(w) ((w) & 255), (((w) >> 8) & 255), (((w) >> 16) & 255), (((w) >> 24) & 255)
static const uint8_t EXPECT[] = {
    LANE(1), LANE(2), LANE(0), LANE(3), LANE(2), LANE(0), LANE(1), LANE(3),
    FLOAT_WORD(0xbf800000u), FLOAT_WORD(0), FLOAT_WORD(0x3f800000u), FLOAT_WORD(0),
    FLOAT_WORD(0xbf800000u), FLOAT_WORD(0x3f800000u), FLOAT_WORD(0), FLOAT_WORD(0),
    FLOAT_WORD(0x3f800000u), FLOAT_WORD(0xbf800000u), FLOAT_WORD(0), FLOAT_WORD(0)};
#undef FLOAT_WORD
#undef LANE
static const uint64_t CONST_AT[][2] = {{0x83ca3040ull, 8}, {0x83ca3180ull, 8}, {0x83ca30f8ull, 8}, {0x83ca35d8ull, 8},
                                       {0x83ca33e0ull, 8}, {0x83ca3138ull, 8}, {0x83e3ff70ull, 16}, {0x83e412b0ull, 16}};

static int consts_ok(VfxRange range) {
    int st = __atomic_load_n(&g_consts_state, __ATOMIC_RELAXED);
    if (st == 0) {
        size_t o = 0;
        st = 1;
        for (size_t i = 0; i < sizeof CONST_AT / sizeof CONST_AT[0]; i++) {
            const uint8_t *p = (const uint8_t *)range(CONST_AT[i][0], CONST_AT[i][1]);
            if (!p || memcmp(p, EXPECT + o, (size_t)CONST_AT[i][1])) st = -1;
            o += (size_t)CONST_AT[i][1];
        }
        __atomic_store_n(&g_consts_state, st, __ATOMIC_RELAXED);
    }
    return st == 1;
}

static inline uint64_t rd64(const uint8_t *p, size_t o) { uint64_t v; memcpy(&v, p + o, 8); return v; }
static inline uint32_t rd32(const uint8_t *p, size_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline float rdf(const uint8_t *p, size_t o) { float v; memcpy(&v, p + o, 4); return v; }
static inline V ld16(const uint8_t *p) { return _mm_loadu_ps((const float *)p); }
static inline V ld8(const uint8_t *p) { return _mm_castpd_ps(_mm_load_sd((const double *)p)); }
static inline void put4(uint8_t *b, size_t o, uint32_t v) { memcpy(b + o, &v, 4); }
static inline void put8(uint8_t *b, size_t o, uint64_t v) { memcpy(b + o, &v, 8); }
static inline void putv(uint8_t *b, size_t o, V v) { _mm_storeu_ps((float *)(b + o), v); }
static inline V ldw(const uint32_t *w) { return _mm_loadu_ps((const float *)w); }

void vfx_kernels_reset_consts(void) { __atomic_store_n(&g_consts_state, 0, __ATOMIC_RELAXED); }   /* (tests) */
int vfx_kernels_consts_ok(VfxRange range) { return consts_ok(range); }
#else
void vfx_kernels_reset_consts(void) {}
int vfx_kernels_consts_ok(VfxRange range) { (void)range; return 0; }
#endif

int vfx_gravity_81281850(uint64_t x0, uint64_t x1, uint32_t s0in, int fz, VfxRange range, uint32_t *fpsr_or,
                                    uint32_t *nzcv, int *why) {
    (void)fz;
    *fpsr_or = 0;
#ifndef VFX_VECTOR
    (void)x0, (void)x1, (void)s0in, (void)range, (void)nzcv;
    *why = VFX_NO_FMA;
    return 0;
#else
    K k;
    k_init(&k);
    const uint64_t x19 = x0, x20 = x1;
    /* ---- 81281870: the air resistance step: powf([[x0+0x40]], s0) -> [x0+0x98] ---- */
    const uint8_t *mod = (const uint8_t *)range(x19 + 0x30, 0x19);   /* +0x30, +0x38, +0x40 pointers, +0x48 byte */
    if (!mod) return *why = VFX_RANGE, 0;
    const uint64_t x9 = rd64(mod, 0), x8b = rd64(mod, 8), p40 = rd64(mod, 0x10);
    const uint8_t world = mod[0x18];
    const uint8_t *par = (const uint8_t *)range(p40, 4), *pscale = (const uint8_t *)range(x8b, 4),
                  *pdir = (const uint8_t *)range(x9, 12);
    if (!par || !pscale || !pdir) return *why = VFX_RANGE, 0;
    /* the store to [x0+0x98] comes before every read but the first ones: a later read it could reach would see the
       new value; declined (never seen in practice: those are pointers to other objects) */
    const uint64_t st = x19 + 0x98;
    if (overlaps(st, 4, x8b, 4) || overlaps(st, 4, x9, 12)) return *why = VFX_ALIAS, 0;
    const float ar = k_c1(&k, rdf(par, 0)), s8 = k_c1(&k, flt(s0in));
    const float s9 = k_c1(&k, rdf(pscale, 0));
    const uint32_t arb = bits(ar);
    const float pw = vfx_game_powf(ar, s8);
    const uint32_t pwb = bits(pw);
    /* (a zero result from a nonzero base is an underflow: UFC; declined) */
    k_c1(&k, pw);
    if ((pwb & 0x7fffffffu) == 0 && (arb & 0x7fffffffu) != 0) return *why = VFX_POWF, 0;

    V v3;
    if (world != 1) {
        v3 = k_c(&k, _mm_insert_ps(ld8(pdir), _mm_load_ss((const float *)(pdir + 8)), 0x20));   /* 81281d60 */
    } else {
        const uint8_t *ctx = (const uint8_t *)range(x20 + 8, 16);
        const uint8_t *gpp = (const uint8_t *)range(0x84cad728ull, 8), *tp = (const uint8_t *)range(0x84ca2be8ull, 16);
        if (!ctx || !gpp || !tp) return *why = VFX_RANGE, 0;
        const uint64_t E = rd64(ctx, 0), S = rd64(ctx, 8), Gp = rd64(gpp, 0);
        const uint64_t T1 = rd64(tp, 0), T2 = rd64(tp, 8);
        const uint8_t *em = (const uint8_t *)range(E + 0x70, 0x30), *gq = (const uint8_t *)range(Gp + 0x30, 16);
        const uint8_t *t1 = (const uint8_t *)range(T1, 20), *t2 = (const uint8_t *)range(T2, 20);
        const uint8_t *es = (const uint8_t *)range(S + 0x530, 0x24);
        if (!em || !gq || !t1 || !t2 || !es) return *why = VFX_RANGE, 0;
        const uint64_t scp = rd64(es, 0), rbp = rd64(es, 8), rrp = rd64(es, 0x10);
        const uint8_t *psc = (const uint8_t *)range(scp, 12), *prb = (const uint8_t *)range(rbp, 12),
                      *prr = (const uint8_t *)range(rrp, 12);
        if (!psc || !prb || !prr) return *why = VFX_RANGE, 0;
        if (!consts_ok(range)) return *why = VFX_CONST, 0;
        {   /* every read after the store at [x0+0x98] */
            const uint64_t r[][2] = {{x20 + 8, 16}, {0x84cad728ull, 8}, {E + 0x70, 0x30}, {Gp + 0x30, 16},
                                     {0x83ca3000ull, 0x5e0}, {0x83e3ff70ull, 16}, {0x83e412b0ull, 16},
                                     {0x84ca2be8ull, 16}, {T1, 20}, {T2, 20}, {S + 0x530, 0x24}, {scp, 12}, {rbp, 12},
                                     {rrp, 12}};
            for (size_t i = 0; i < sizeof r / sizeof r[0]; i++)
                if (overlaps(st, 4, r[i][0], r[i][1])) return *why = VFX_ALIAS, 0;
        }
#define T10(n) V_TBL(1, 2, n)
#define T11(n) V_TBL(0, 3, n)
#define T12(n) V_TBL(2, 0, n)
#define T13(n) V_TBL(1, 3, n)
        V v0 = k_c(&k, ld16(em)), v1 = k_c(&k, ld16(em + 0x10)), v2 = k_c(&k, ld16(em + 0x20)), v4, v5, v6, v7, v16, v17;
        const V SV4 = k_c(&k, ld16(gq)), SV3 = ld8(pdir), G2 = _mm_load_ss((const float *)(pdir + 8));
        k_c(&k, SV3), k_c(&k, G2);
        /* ---- 812818ec: the emitter matrix's 3x3 inverse by cofactors ---- */
        v6 = T11(v2);
        v3 = T10(v1); v4 = T11(v1); v5 = T13(v2); v3 = v_hi(v3, v4);
        v4 = T12(v2); v4 = v_hi(v4, v5);
        v5 = T13(v1);
        v3 = k_fmul(&k, v0, v3); v3 = k_fmul(&k, v3, v4);
        v4 = T12(v1); v4 = v_hi(v4, v5);
        v5 = T10(v2); v5 = v_hi(v5, v6);
        v6 = v_z();
        v4 = k_fmul(&k, v0, v4); v4 = k_fmul(&k, v4, v5);
        v3 = k_fsub(&k, v3, v4);
        v3 = k_faddp(&k, v3, v3);
        v4 = V_DUP(0, v3); v3 = V_DUP(1, v3);
        v3 = k_fadd(&k, v4, v3);
        const uint32_t det1 = V_LANE(0, v3);
        if ((det1 & 0x7fffffffu) == 0) return *why = VFX_CLASS, 0;   /* FRECPE(0): DZC and infinities, declined */
        if ((det1 & 0x7fffffffu) - 0x20000000u >= 0x3f000000u) return *why = VFX_CLASS, 0;
        v4 = k_c(&k, v_dupb(vfx_frecpe32(det1)));
        v5 = k_frecps(&k, v4, v3); v4 = k_fmul(&k, v4, v5);
        v5 = k_frecps(&k, v4, v3);
        v3 = v_fcmeq0(v3);
        v4 = k_fmul(&k, v4, v5);
        v5 = v_zip1(v0, v2); v0 = v_zip2(v0, v2);
        v2 = v_zip1(v1, v6); v1 = v_zip2(v1, v6);
        v6 = v_zip2(v5, v2); v0 = v_zip1(v0, v1); v2 = v_zip1(v5, v2);
        v7 = T10(v6); v16 = T11(v6); v1 = T12(v0); v5 = T12(v2); v7 = v_hi(v7, v16);
        v16 = T13(v0); v1 = v_hi(v1, v16);
        v16 = T10(v0); v0 = T11(v0); v16 = v_hi(v16, v0);
        v0 = T12(v6); v6 = T13(v6); v0 = v_hi(v0, v6);
        v6 = T13(v2); v5 = v_hi(v5, v6);
        v6 = T10(v2); v2 = T11(v2); v6 = v_hi(v6, v2);
        v2 = k_fmul(&k, v7, v1); v2 = k_fmls(&k, v2, v0, v16);
        v16 = k_fmul(&k, v16, v5);
        v0 = k_fmul(&k, v0, v6);
        v16 = k_fmls(&k, v16, v1, v6);
        v2 = k_fmul(&k, v4, v2);
        v0 = k_fmls(&k, v0, v5, v7);
        v5 = v_z();
        v1 = k_fmul(&k, v4, v16);
        v0 = k_fmul(&k, v4, v0);
        v4 = v_dupb(0x80000000u);
        v4 = k_fmul(&k, v2, v4);
        v2 = v_bic(v2, v3);
        v4 = k_fmls(&k, v4, v5, v1);
        v1 = v_bic(v1, v3);
        v4 = k_fmls(&k, v4, v5, v0);
        const V st30 = v2, st40 = v1;
        v1 = v_bic(v0, v3);
        v0 = v_bic(v4, v3);
        const V st50 = v0, st60 = v1;
        /* ---- 81281a14: f_8003d210 (the scale) / f_8003d240 (the rotation = base + rate * time, fused) ---- */
        const float sx = k_c1(&k, rdf(psc, 0)), sy = k_c1(&k, rdf(psc, 4)), sz = k_c1(&k, rdf(psc, 8));
        const float k0 = k_c1(&k, rdf(es, 0x18)), k1 = k_c1(&k, rdf(es, 0x1c)), k2 = k_c1(&k, rdf(es, 0x20));
        const float b0 = k_c1(&k, rdf(prb, 0)), b1 = k_c1(&k, rdf(prb, 4)), b2 = k_c1(&k, rdf(prb, 8));
        const float e0 = k_c1(&k, rdf(prr, 0)), e1 = k_c1(&k, rdf(prr, 4)), e2 = k_c1(&k, rdf(prr, 8));
        float a0 = k_fma1(&k, b0, k0, e0), a1 = k_fma1(&k, b1, k1, e1), a2 = k_fma1(&k, b2, k2, e2);   /* fmadd s0, s6, s3, s0 */
        /* ---- 81281a28: degrees to radians, then sine and cosine of the three angles ---- */
        const float d2r = flt(0x3c8efa35u);
        a0 = k_mul1(&k, a0, d2r), a1 = k_mul1(&k, a1, d2r), a2 = k_mul1(&k, a2, d2r);
        v3 = _mm_setr_ps(a0, a1, a2, 0.0f);
        v0 = v_dupb(0x3e22f983u);   /* 1 / (2 pi) */
        v1 = v_dupb(0xc0c90fdbu);   /* -2 pi */
        v0 = k_fmul(&k, v3, v0);
        v0 = k_frintn(&k, v0);
        v3 = k_fmla(&k, v3, v1, v0);
        v0 = v_dupb(0x3fc90fdbu);   /* pi / 2 */
        v2 = v_dupb(0x40490fdbu);   /* pi */
        v0 = v_fcmgt(v3, v0);
        v2 = k_fsub(&k, v2, v3);
        v1 = v_mvn(v0);
        v0 = v_sel(v0, v2, v3);     /* bsl v0, v2, v3 */
        v2 = v_dupb(0xbfc90fdbu);   /* -pi / 2 */
        v3 = v_dupb(0xc0490fdbu);   /* -pi */
        v2 = v_fcmgt(v2, v0);
        v3 = k_fsub(&k, v3, v0);
        v4 = k_c(&k, _mm_loadu_ps((const float *)(t1 + 4)));
        v1 = v_bic(v1, v2);
        v0 = v_sel(v2, v3, v0);     /* bit v0, v3, v2 */
        const uint32_t c1 = rd32(t1, 0), c2 = rd32(t2, 0);
        k_c1(&k, flt(c1)), k_c1(&k, flt(c2));
        v5 = V_DUP(0, v4);
        v2 = k_fmul(&k, v0, v0);
        v5 = k_fmls(&k, v5, v2, v_dupb(c1));
        v3 = v_fneg(V_DUP(1, v4));
        v3 = k_fmla(&k, v3, v2, v5);
        v5 = V_DUP(2, v4);
        v5 = k_fmla(&k, v5, v2, v3);
        v3 = v_fneg(V_DUP(3, v4));
        v4 = _mm_set1_ps(1.0f);
        v3 = k_fmla(&k, v3, v2, v5);
        v5 = v4;
        v5 = k_fmla(&k, v5, v2, v3);
        v0 = k_fmul(&k, v0, v5);         /* sine */
        v5 = k_c(&k, _mm_loadu_ps((const float *)(t2 + 4)));
        v6 = V_DUP(0, v5);
        v6 = k_fmls(&k, v6, v2, v_dupb(c2));
        v3 = v_fneg(V_DUP(1, v5));
        v3 = k_fmla(&k, v3, v2, v6);
        v6 = V_DUP(2, v5);
        v6 = k_fmla(&k, v6, v2, v3);
        v3 = v_fneg(V_DUP(3, v5));
        v3 = k_fmla(&k, v3, v2, v6);
        v4 = k_fmla(&k, v4, v2, v3);     /* cosine of the reduced angle */
        v2 = v_fneg(v4);
        v1 = v_sel(v1, v4, v2);     /* bsl v1, v4, v2: the cosine's sign */
        /* ---- 81281b68: the rotation and scale matrix ---- */
        /* (c0, c1, c2) = v1 lanes, (s0, s1, s2) = v0 lanes */
        const V one0 = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f), m10 = _mm_setr_ps(-1.0f, 0.0f, 0.0f, 0.0f);
        v2 = _mm_shuffle_ps(v1, v0, _MM_SHUFFLE(0, 1, 1, 1));                    /* (c1, c1, s1, s?) */
        v2 = _mm_blend_ps(v2, _mm_setzero_ps(), 8);                               /* (c1, c1, s1, 0) */
        v6 = _mm_movelh_ps(_mm_unpackhi_ps(v1, v0), m10);                         /* (c2, s2, -1, 0) */
        v2 = k_fmul(&k, v2, v6);
        v2 = k_fmul(&k, v2, _mm_set1_ps(sx));
        v3 = _mm_movelh_ps(_mm_shuffle_ps(v0, v0, 0x55), _mm_insert_ps(_mm_setzero_ps(), v1, 0x40));   /* (s1, s1, c1, 0) */
        v5 = _mm_movelh_ps(_mm_unpackhi_ps(v1, v0), one0);                        /* (c2, s2, 1, 0) */
        v4 = _mm_movelh_ps(_mm_shuffle_ps(_mm_unpackhi_ps(v0, v1), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 1, 0)), _mm_setzero_ps());   /* (s2, c2, 0, 0) */
        v3 = k_fmul(&k, v3, v5);
        const V c0d = V_DUP(0, v1), s0d = V_DUP(0, v0);
        v6 = k_fmul(&k, v4, c0d);
        v5 = k_fmul(&k, v3, s0d);
        v1 = k_fmul(&k, v3, c0d);
        v3 = _mm_setr_ps(1.0f, -1.0f, 0.0f, 0.0f);   /* [0x83e412b0] */
        v6 = k_fmul(&k, v6, _mm_setr_ps(-1.0f, 1.0f, 0.0f, 0.0f));   /* [0x83e3ff70] */
        v0 = k_fmul(&k, v4, s0d);
        v5 = k_fadd(&k, v5, v6);
        v0 = k_fmul(&k, v0, v3);
        v0 = k_fadd(&k, v1, v0);
        v5 = k_fmul(&k, v5, _mm_set1_ps(sy));
        v3 = T11(v5);
        v1 = k_fmul(&k, v0, _mm_set1_ps(sz));
        v0 = T10(v5); v4 = T13(v1); v6 = T11(v1); v0 = v_hi(v0, v3);
        v3 = T12(v1); v3 = v_hi(v3, v4);
        v4 = T13(v5);
        v0 = k_fmul(&k, v2, v0); v0 = k_fmul(&k, v0, v3);
        v3 = T12(v5); v3 = v_hi(v3, v4);
        v4 = T10(v1); v4 = v_hi(v4, v6);
        v6 = v_z();
        v3 = k_fmul(&k, v2, v3); v3 = k_fmul(&k, v3, v4);
        v0 = k_fsub(&k, v0, v3);
        v0 = k_faddp(&k, v0, v0);
        v3 = V_DUP(0, v0); v0 = V_DUP(1, v0);
        v0 = k_fadd(&k, v3, v0);
        const uint32_t det2 = V_LANE(0, v0);
        if ((det2 & 0x7fffffffu) == 0) return *why = VFX_CLASS, 0;
        if ((det2 & 0x7fffffffu) - 0x20000000u >= 0x3f000000u) return *why = VFX_CLASS, 0;
        v3 = k_c(&k, v_dupb(vfx_frecpe32(det2)));
        v4 = k_frecps(&k, v3, v0); v3 = k_fmul(&k, v3, v4);
        v4 = k_frecps(&k, v3, v0);
        v0 = v_fcmeq0(v0);
        v3 = k_fmul(&k, v3, v4);
        v4 = v_zip1(v2, v1); v1 = v_zip2(v2, v1);
        v2 = v_zip1(v5, v6); v5 = v_zip2(v5, v6);
        v6 = v_zip2(v4, v2); v1 = v_zip1(v1, v5); v2 = v_zip1(v4, v2);
        v7 = T10(v6); v16 = T11(v6); v5 = T12(v1); v17 = T10(v1); v4 = T12(v2);
        v7 = v_hi(v7, v16);
        v16 = T13(v1); v1 = T11(v1); v17 = v_hi(v17, v1);
        v1 = T12(v6); v6 = T13(v6); v5 = v_hi(v5, v16); v1 = v_hi(v1, v6);
        v16 = k_fmul(&k, v7, v5); v16 = k_fmls(&k, v16, v1, v17);
        v6 = k_fmul(&k, v3, v16);
        v16 = T13(v2); v4 = v_hi(v4, v16);
        v16 = k_fmul(&k, v17, v4);
        v17 = T10(v2); v2 = T11(v2); v17 = v_hi(v17, v2);
        v1 = k_fmul(&k, v1, v17);
        v16 = k_fmls(&k, v16, v5, v17);
        v1 = k_fmls(&k, v1, v4, v7);
        v4 = SV4, v5 = SV3;
        v2 = k_fmul(&k, v3, v16);
        v1 = k_fmul(&k, v3, v1);
        v3 = v_fneg(v6);
        v3 = k_fmul(&k, v3, V_DUP(0, v4));
        v3 = k_fmls(&k, v3, v2, V_DUP(1, v4));
        v2 = v_bic(v2, v0);
        v3 = k_fmls(&k, v3, v1, V_DUP(2, v4));
        v4 = v_bic(v6, v0);
        v1 = v_bic(v1, v0);
        v0 = v_bic(v3, v0);
        v3 = st30, v6 = st40;
        v3 = k_fmul(&k, v3, V_DUP(0, v5));
        v3 = k_fmla(&k, v3, v6, V_DUP(1, v5));
        v6 = st60;
        v3 = k_fmla(&k, v3, v6, V_DUP(0, G2));
        v5 = st50;
        v3 = k_fadd(&k, v3, v5);
        v4 = k_fmul(&k, v4, V_DUP(0, v3));
        v4 = k_fmla(&k, v4, v2, V_DUP(1, v3));
        v4 = k_fmla(&k, v4, v1, V_DUP(2, v3));
        v3 = k_fadd(&k, v4, v0);
#undef T10
#undef T11
#undef T12
#undef T13
    }
    /* ---- 81281d64: the step = time * (scale * 0.01) * direction ---- */
    float t = k_mul1(&k, s9, flt(0x3c23d70au));
    t = k_mul1(&k, s8, t);
    const V o = _mm_mul_ps(_mm_set1_ps(t), v3);
    k_c(&k, _mm_blend_ps(o, _mm_setzero_ps(), 8));   /* (the game computes three scalar products: lanes 0-2) */
    if (!k_ok(&k)) return *why = VFX_CLASS, 0;
    uint8_t *w0 = (uint8_t *)range(x19 + 0x98, 16);
    if (!w0) return *why = VFX_RANGE, 0;
    memcpy(w0, &pwb, 4);
    float ov[4];
    _mm_storeu_ps(ov, o);
    memcpy(w0 + 4, ov, 12);
    /* NZCV of 812818a8 cmp w8, #1 (w8 = the byte) */
    const uint32_t wb = world, r = wb - 1u;
    *nzcv = (r >> 31) << 3 | (uint32_t)(r == 0) << 2 | (uint32_t)(wb >= 1u) << 1 | (((wb ^ 1u) & (wb ^ r)) >> 31);
    *why = VFX_OK;
    return 1;
#endif
}

/* ---- f_81260600's float block: the emitter's draw constants (0x812608a4..0x81260e6c) --------------------------------
   Statement for statement as the game's, with two simplifications that give the same bits: the routine computes the
   angles, their sine and cosine and the vector (base2 + k2 * rate2) twice from the same fields with the same operations
   (0x8126098c.. and 0x81260c20..), here once; and the stores to the block are replayed in a local copy in their order
   (every byte of the 0x1d0 is written: the memset covers 0..0x140, explicit stores the rest), then copied out whole. */

int vfx_draw_block_81260600(const VfxDrawIn *in, uint8_t buf[0x1d0], uint8_t frame[0x90], int *why) {
#ifndef VFX_VECTOR
    (void)in, (void)buf, (void)frame;
    *why = VFX_NO_FMA;
    return 0;
#else
    K k;
    k_init(&k);
    const uint32_t ONE = 0x3f800000u;
    const uint64_t ONES = 0x3f8000003f800000ull;
    /* ---- 812608b0: the memset, the 1.0 fills, the words from the frame's zeroed temporaries ---- */
    memset(frame, 0, 0x90);   /* (0x00..0x80 are all written below; 0x80..0x90 last) */
    memset(buf, 0, 0x140);
    put8(buf, 0x140, ONES), put8(buf, 0x148, ONES);
    put8(buf, 0x150, ONES), put8(buf, 0x158, ONES);
    put8(buf, 0x160, ONES), put8(buf, 0x168, ONE);
    put8(buf, 0x170, ONES), put8(buf, 0x178, ONES);
    put8(buf, 0x180, ONES), put8(buf, 0x188, ONES);
    put8(buf, 0x190, ONES), put8(buf, 0x198, ONES);
    put8(buf, 0x1a0, ONES), put8(buf, 0x1a8, 0);
    put8(buf, 0x1b0, 0);       /* [x29-0x70] = 0 */
    put4(buf, 0x1cc, 0);
    put4(buf, 0x1b8, 0);       /* [x29-0x68] = 0 */
    put8(buf, 0x1bc, 0);
    put8(buf, 0x1c4, 0);       /* [x29-0x48] = 0 */
    put4(buf, 0x14c, in->e4), put4(buf, 0x15c, in->dc), put4(buf, 0x16c, in->e0), put4(buf, 0x1a0, in->d4);
    put4(buf, 0x1a4, in->d8);
    /* ---- 81260960: the emitter set's two matrices, copied with w = 1 ---- */
    const V q23 = k_c(&k, ldw(in->m70)), q24 = k_c(&k, ldw(in->m70 + 4)), q26 = k_c(&k, ldw(in->m70 + 8));
    const V qa0 = k_c(&k, ldw(in->m70 + 12));
    putv(frame, 0x70, qa0);
    putv(buf, 0x40, q23), putv(buf, 0x50, q24), putv(buf, 0x60, q26);
    putv(buf, 0x70, _mm_insert_ps(qa0, _mm_set_ss(1.0f), 0x30));
    memcpy(buf + 0x80, in->m270, 0x30);
    putv(buf, 0xb0, _mm_insert_ps(ldw(in->m270 + 12), _mm_set_ss(1.0f), 0x30));
    /* ---- 8126098c: angles = base + k * rate (FMADD), the vector the same way ---- */
    float a[3], p[3];
    for (int i = 0; i < 3; i++) {
        a[i] = k_fma1(&k, k_c1(&k, flt(in->base[i])), k_c1(&k, flt(in->k[i])), k_c1(&k, flt(in->rate[i])));
        p[i] = k_fma1(&k, k_c1(&k, flt(in->base2[i])), k_c1(&k, flt(in->k2[i])), k_c1(&k, flt(in->rate2[i])));
    }
    putv(frame, 0x00, _mm_set_ss(p[0])), putv(frame, 0x10, _mm_set_ss(p[1]));   /* stp q2, q18, [sp] */
    const float d2r = flt(0x3c8efa35u);
    for (int i = 0; i < 3; i++) a[i] = k_mul1(&k, a[i], d2r);
    V v6 = _mm_setr_ps(a[0], a[1], a[2], 0.0f);
    V v0 = v_dupb(0x3e22f983u);   /* 1 / (2 pi) */
    putv(frame, 0x60, v0);
    V v1 = v_dupb(0x40c90fdbu);   /* 2 pi */
    v0 = k_fmul(&k, v6, v0);
    v0 = k_frintn(&k, v0);
    v6 = k_fmls(&k, v6, v1, v0);
    v0 = v_dupb(0x3fc90fdbu);     /* pi / 2 */
    const V v3 = v_dupb(0x40490fdbu);   /* pi */
    putv(frame, 0x40, v0), putv(frame, 0x50, v1);
    v0 = v_fcmgt(v6, v0);
    const V v20 = v_dupb(0xbfc90fdbu), v19 = v_dupb(0xc0490fdbu);   /* -pi / 2, -pi */
    V v5 = k_fsub(&k, v3, v6);
    putv(frame, 0x20, v3);
    v1 = v_mvn(v0);
    v0 = v_sel(v0, v5, v6);       /* bsl v0, v5, v6 */
    k_c1(&k, flt(in->c1)), k_c1(&k, flt(in->c2));
    v5 = v_fcmgt(v20, v0);
    v6 = k_fsub(&k, v19, v0);
    v0 = v_sel(v5, v6, v0);       /* bit v0, v6, v5 */
    v5 = v_bic(v1, v5);
    v1 = k_c(&k, ldw(in->t1));
    v6 = k_fmul(&k, v0, v0);           /* x^2 */
    V v16 = V_DUP(0, v1);
    v16 = k_fmls(&k, v16, v6, v_dupb(in->c1));
    V v21 = v_fneg(V_DUP(1, v1));
    v21 = k_fmla(&k, v21, v6, v16);
    v16 = V_DUP(2, v1);
    v16 = k_fmla(&k, v16, v6, v21);
    V w1 = v_fneg(V_DUP(3, v1));
    w1 = k_fmla(&k, w1, v6, v16);
    v16 = _mm_set1_ps(1.0f);
    v21 = k_fmla(&k, v16, v6, w1);
    const V sn = k_fmul(&k, v0, v21);  /* sine (v1 here, v17 in the second pass) */
    const V t2 = k_c(&k, ldw(in->t2));
    v21 = V_DUP(0, t2);
    v21 = k_fmls(&k, v21, v6, v_dupb(in->c2));
    V v22 = v_fneg(V_DUP(1, t2));
    v22 = k_fmla(&k, v22, v6, v21);
    v21 = V_DUP(2, t2);
    v21 = k_fmla(&k, v21, v6, v22);
    V w0 = v_fneg(V_DUP(3, t2));
    w0 = k_fmla(&k, w0, v6, v21);
    v21 = k_fmla(&k, v16, v6, w0);
    const V cs = v_sel(v5, v21, v_fneg(v21));   /* bsl v5, v21, v0: the cosine with its sign (v5; v18 later) */
    const V m10 = _mm_setr_ps(-1.0f, 0.0f, 0.0f, 0.0f), one0 = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f);
    const V mpm = _mm_setr_ps(-1.0f, 1.0f, 0.0f, 0.0f), pmm = _mm_setr_ps(1.0f, -1.0f, 0.0f, 0.0f);
    /* ---- 81260b64: the rotation-scale rows (c0..c2 = cs lanes, s0..s2 = sn lanes) ---- */
    const V c2s2 = _mm_unpackhi_ps(cs, sn);                                       /* (c2, s2, c3, s3) */
    const V v21b = _mm_movelh_ps(c2s2, _mm_insert_ps(_mm_setzero_ps(), sn, 0x40));   /* (c2, s2, s1, 0) */
    V r0 = _mm_movelh_ps(V_DUP(1, cs), m10);                                    /* (c1, c1, -1, 0) */
    r0 = k_fmul(&k, v21b, r0);
    const float sx = k_c1(&k, flt(in->scale[0])), sy = k_c1(&k, flt(in->scale[1])), sz = k_c1(&k, flt(in->scale[2]));
    const V v22r = k_fmul(&k, r0, _mm_set1_ps(sx));
    const V v21c = _mm_movelh_ps(V_DUP(1, sn), _mm_insert_ps(_mm_setzero_ps(), cs, 0x40));   /* (s1, s1, c1, 0) */
    V v6c = _mm_movelh_ps(c2s2, one0);                                            /* (c2, s2, 1, 0) */
    v6c = k_fmul(&k, v21c, v6c);
    const V v10a = _mm_movelh_ps(_mm_shuffle_ps(_mm_unpackhi_ps(sn, cs), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 1, 0)),
                                 _mm_setzero_ps());                               /* (s2, c2, 0, 0) */
    const V s0d = V_DUP(0, sn), c0d = V_DUP(0, cs);
    V v7 = k_fmul(&k, v6c, s0d);
    V v11 = k_fmul(&k, v10a, c0d);
    V v1b = k_fmul(&k, v10a, s0d);
    const V v5b = k_fmul(&k, v6c, c0d);
    putv(frame, 0x30, mpm);
    v11 = k_fmul(&k, v11, mpm);
    v7 = k_fadd(&k, v7, v11);
    v11 = k_fmul(&k, v7, _mm_set1_ps(sy));
    v1b = k_fmul(&k, v1b, pmm);
    v1b = k_fadd(&k, v5b, v1b);
    putv(buf, 0xc0, v22r), putv(buf, 0xd0, v11);
    const V v10 = k_fmul(&k, v1b, _mm_set1_ps(sz));
    const V pv = _mm_setr_ps(p[0], p[1], p[2], 1.0f);
    putv(buf, 0xe0, v10), putv(buf, 0xf0, pv);
    /* ---- 81260c20: the second pass: the rotation rows without scale, the set's matrix times the first rows ---- */
    const V v2 = _mm_movelh_ps(c2s2, one0);                                       /* (c2, s2, 1, 0) */
    V v3b = k_fmul(&k, q23, V_DUP(0, v11));
    const V v0c = _mm_movelh_ps(V_DUP(1, cs), _mm_insert_ps(_mm_setzero_ps(), sn, 0x40));   /* (c1, c1, s1, 0) */
    v3b = k_fmla(&k, v3b, q24, V_DUP(1, v11));
    const V v7b = _mm_movelh_ps(c2s2, m10);                                       /* (c2, s2, -1, 0) */
    v3b = k_fmla(&k, v3b, q26, V_DUP(2, v11));
    const V v19b = k_fmul(&k, v0c, v7b);
    V v0d = _mm_movelh_ps(V_DUP(1, sn), _mm_insert_ps(_mm_setzero_ps(), cs, 0x40));   /* (s1, s1, c1, 0) */
    V v7c = k_fmul(&k, q23, _mm_set1_ps(p[0]));
    v0d = k_fmul(&k, v0d, v2);
    V v2b = k_fmul(&k, q23, V_DUP(0, v22r));
    v7c = k_fmla(&k, v7c, q24, _mm_set1_ps(p[1]));
    v2b = k_fmla(&k, v2b, q24, V_DUP(1, v22r));
    V v20b = k_fmul(&k, q23, V_DUP(0, v10));
    v20b = k_fmla(&k, v20b, q24, V_DUP(1, v10));
    v7c = k_fmla(&k, v7c, q26, _mm_set1_ps(p[2]));
    v2b = k_fmla(&k, v2b, q26, V_DUP(2, v22r));
    v20b = k_fmla(&k, v20b, q26, V_DUP(2, v10));
    putv(buf, 0x00, v2b), putv(buf, 0x10, v3b);
    V v21d = k_fmul(&k, v10a, c0d);
    V v4b = k_fmul(&k, v10a, s0d);
    v21d = k_fmul(&k, v21d, mpm);
    const V v22d = k_fmul(&k, v0d, s0d);
    v0d = k_fmul(&k, v0d, c0d);
    v4b = k_fmul(&k, v4b, pmm);
    v0d = k_fadd(&k, v0d, v4b);
    v21d = k_fadd(&k, v22d, v21d);
    putv(buf, 0x100, v19b), putv(buf, 0x110, v21d), putv(buf, 0x120, v0d), putv(buf, 0x130, pv);
    V v0e = k_fadd(&k, qa0, v7c);
    v0e = _mm_insert_ps(v0e, _mm_set_ss(1.0f), 0x30);
    putv(buf, 0x20, v20b), putv(buf, 0x30, v0e);
    /* ---- 81260df8: copies; the getters ---- */
    memcpy(buf + 0x140, in->q2b0, 12);
    memcpy(buf + 0x150, in->scale, 12);
    memcpy(buf + 0x160, in->q300, 12);
    memcpy(buf + 0x170, in->g320, 16);       /* f_805ea910 into [x29-0x70], then the q */
    memcpy(buf + 0x1b0, in->g320 + 4, 12);   /* f_812710b0: d0 then s[2] */
    memcpy(buf + 0x1c0, in->ea0, 12);        /* f_812ac530: d0 then s[2] */
    memcpy(frame + 0x80, in->g320 + 4, 16);  /* the temporaries as f_812710b0 left them */
    if (!k_ok(&k)) return *why = VFX_CLASS, 0;
    *why = VFX_OK;
    return 1;
#endif
}

/* ---- f_8125f0e0's emitter matrix block (0x8125f840..0x8125fad8 = 0x8125fc7c..0x8125ff14) -------------------------- */
int vfx_emitter_rows_8125f840(uint64_t x20, uint64_t x24, VfxRange range, int *why) {
#ifndef VFX_VECTOR
    (void)x20, (void)x24, (void)range;
    *why = VFX_NO_FMA;
    return 0;
#else
    K k;
    k_init(&k);
    uint8_t *E = (uint8_t *)range(x20 + 0x530, 0x44);      /* +0x530..+0x574: pointers and k, k2 */
    uint8_t *W1 = (uint8_t *)range(x20 + 0xa80, 0x40), *W2 = (uint8_t *)range(x20 + 0xb00, 0x40);
    const uint8_t *src = (const uint8_t *)range(x24, 0x40);
    const uint8_t *ts = (const uint8_t *)range(0x84ca2be8ull, 16);
    if (!E || !W1 || !W2 || !src || !ts) return *why = VFX_RANGE, 0;
    if (!consts_ok(range)) return *why = VFX_CONST, 0;
    const uint64_t T1 = rd64(ts, 0), T2 = rd64(ts, 8);
    const uint64_t pp[5] = {rd64(E, 0), rd64(E, 8), rd64(E, 0x10), rd64(E, 0x28), rd64(E, 0x30)};
    const uint8_t *psc = (const uint8_t *)range(pp[0], 12), *pb = (const uint8_t *)range(pp[1], 12),
                  *pr = (const uint8_t *)range(pp[2], 12), *pb2 = (const uint8_t *)range(pp[3], 12),
                  *pr2 = (const uint8_t *)range(pp[4], 12);
    const uint8_t *t1 = (const uint8_t *)range(T1, 20), *t2 = (const uint8_t *)range(T2, 20);
    if (!psc || !pb || !pr || !pb2 || !pr2 || !t1 || !t2) return *why = VFX_RANGE, 0;
    {   /* the writes (0xa80..0xac0 last; 0xb00..0xb40 first, interleaved with the reads at x24) reach no read */
        const uint64_t w[2][2] = {{x20 + 0xa80, 0x40}, {x20 + 0xb00, 0x40}};
        const uint64_t r[][2] = {{x20 + 0x530, 0x44}, {x24, 0x40}, {0x84ca2be8ull, 16}, {T1, 20}, {T2, 20},
                                 {pp[0], 12}, {pp[1], 12}, {pp[2], 12}, {pp[3], 12}, {pp[4], 12}, {0x83ca3000ull, 0x5e0},
                                 {0x83e3ff70ull, 16}, {0x83e412b0ull, 16}};
        for (size_t i = 0; i < 2; i++)
            for (size_t j = 0; j < sizeof r / sizeof r[0]; j++)
                if (overlaps(w[i][0], w[i][1], r[j][0], r[j][1])) return *why = VFX_ALIAS, 0;
    }
    /* ---- 8125f88c: angles and the vector, base + k * rate (FMADD) ---- */
    float a[3], p[3];
    for (int i = 0; i < 3; i++) {
        a[i] = k_fma1(&k, k_c1(&k, rdf(pb, 4 * i)), k_c1(&k, rdf(E, 0x18 + 4 * i)), k_c1(&k, rdf(pr, 4 * i)));
        p[i] = k_fma1(&k, k_c1(&k, rdf(pb2, 4 * i)), k_c1(&k, rdf(E, 0x38 + 4 * i)), k_c1(&k, rdf(pr2, 4 * i)));
    }
    const float sx = k_c1(&k, rdf(psc, 0)), sy = k_c1(&k, rdf(psc, 4)), sz = k_c1(&k, rdf(psc, 8));
    const float d2r = flt(0x3c8efa35u);
    for (int i = 0; i < 3; i++) a[i] = k_mul1(&k, a[i], d2r);
    /* ---- 8125f934: sine and cosine (range reduction with -2 pi and FMLA, as kernel 1) ---- */
    V v17 = _mm_setr_ps(a[0], a[1], a[2], 0.0f);
    V v7 = k_fmul(&k, v17, v_dupb(0x3e22f983u));
    v7 = k_frintn(&k, v7);
    v17 = k_fmla(&k, v17, v_dupb(0xc0c90fdbu), v7);
    v7 = v_fcmgt(v17, v_dupb(0x3fc90fdbu));
    V v18 = k_fsub(&k, v_dupb(0x40490fdbu), v17);
    V v16 = v_mvn(v7);
    v7 = v_sel(v7, v18, v17);           /* bsl v7, v18, v17 */
    v17 = v_fcmgt(v_dupb(0xbfc90fdbu), v7);
    v18 = k_fsub(&k, v_dupb(0xc0490fdbu), v7);
    const V c19 = k_c(&k, _mm_loadu_ps((const float *)(t1 + 4)));
    v16 = v_bic(v16, v17);
    v7 = v_sel(v17, v18, v7);           /* bit v7, v18, v17 */
    const uint32_t cA = rd32(t1, 0), cB = rd32(t2, 0);
    k_c1(&k, flt(cA)), k_c1(&k, flt(cB));
    V v20 = V_DUP(0, c19);
    v17 = k_fmul(&k, v7, v7);
    v20 = k_fmls(&k, v20, v17, v_dupb(cA));
    v18 = v_fneg(V_DUP(1, c19));
    v18 = k_fmla(&k, v18, v17, v20);
    v20 = V_DUP(2, c19);
    v20 = k_fmla(&k, v20, v17, v18);
    v18 = v_fneg(V_DUP(3, c19));
    V v19 = _mm_set1_ps(1.0f);
    v18 = k_fmla(&k, v18, v17, v20);
    v20 = k_fmla(&k, v19, v17, v18);
    const V sn = k_fmul(&k, v7, v20);
    const V c20 = k_c(&k, _mm_loadu_ps((const float *)(t2 + 4)));
    V v21 = V_DUP(0, c20);
    v21 = k_fmls(&k, v21, v17, v_dupb(cB));
    v18 = v_fneg(V_DUP(1, c20));
    v18 = k_fmla(&k, v18, v17, v21);
    v21 = V_DUP(2, c20);
    v21 = k_fmla(&k, v21, v17, v18);
    v18 = v_fneg(V_DUP(3, c20));
    v18 = k_fmla(&k, v18, v17, v21);
    v19 = k_fmla(&k, v19, v17, v18);
    const V cs = v_sel(v16, v19, v_fneg(v19));   /* bsl v16, v19, v17 */
    /* ---- 8125fa30: the rotation-scale rows (as kernel 2's first pass) ---- */
    const V m10 = _mm_setr_ps(-1.0f, 0.0f, 0.0f, 0.0f), one0 = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f);
    const V mpm = _mm_setr_ps(-1.0f, 1.0f, 0.0f, 0.0f), pmm = _mm_setr_ps(1.0f, -1.0f, 0.0f, 0.0f);
    const V c2s2 = _mm_unpackhi_ps(cs, sn);
    const V r0in = _mm_movelh_ps(c2s2, _mm_insert_ps(_mm_setzero_ps(), sn, 0x40));   /* (c2, s2, s1, 0) */
    V row0 = k_fmul(&k, r0in, _mm_movelh_ps(V_DUP(1, cs), m10));                         /* * (c1, c1, -1, 0) */
    row0 = k_fmul(&k, row0, _mm_set1_ps(sx));
    V v6c = k_fmul(&k, _mm_movelh_ps(V_DUP(1, sn), _mm_insert_ps(_mm_setzero_ps(), cs, 0x40)),   /* (s1, s1, c1, 0) */
                   _mm_movelh_ps(c2s2, one0));                                                 /* (c2, s2, 1, 0) */
    const V v10a = _mm_movelh_ps(_mm_shuffle_ps(_mm_unpackhi_ps(sn, cs), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 1, 0)),
                                 _mm_setzero_ps());                                     /* (s2, c2, 0, 0) */
    const V s0d = V_DUP(0, sn), c0d = V_DUP(0, cs);
    V r1 = k_fmul(&k, v6c, s0d);
    V t20 = k_fmul(&k, v10a, c0d);
    const V r2a = k_fmul(&k, v6c, c0d);
    V r2b = k_fmul(&k, v10a, s0d);
    t20 = k_fmul(&k, t20, mpm);
    r2b = k_fmul(&k, r2b, pmm);
    r1 = k_fadd(&k, r1, t20);
    V r2 = k_fadd(&k, r2a, r2b);
    r1 = k_fmul(&k, r1, _mm_set1_ps(sy));
    r2 = k_fmul(&k, r2, _mm_set1_ps(sz));
    if (!k_ok(&k)) return *why = VFX_CLASS, 0;
    /* ---- the writes, in the game's order ---- */
    uint8_t cp[0x40];
    memcpy(cp, src, 0x40);
    memcpy(W2, cp, 0x40);   /* [x24+0x20..0x40] -> +0xb20.., [x24..0x20] -> +0xb00.. (disjoint: one copy) */
    putv(W1, 0x30, _mm_setr_ps(p[0], p[1], p[2], 0.0f));
    putv(W1, 0x00, row0);
    putv(W1, 0x10, r1);
    putv(W1, 0x20, r2);
    *why = VFX_OK;
    return 1;
#endif
}
