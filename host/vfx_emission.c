/* (longshot) HOS_NATIVE_VFX: f_8128b800, an emitter's time-based emission step, on host code. Wired by host/oot_vfx.c
   (HOS_NATIVE_VFX; the block's cut by nx2/oot_patches.py vfx_cut_emission); the Unicorn proof is in the OoT-Modding tools
   (longshot-dev\vfx-rewrite-tools\exact_8128b800.py, report native_8128b800.md).

   The routine (vtable 0x84892c08 slot 0x338, called every frame for every emitter by f_8125f0e0 at 0x8125f51c) takes
   x0 = the emission module M, x1 = the update context X {+8 emitter set, +0x10 emitter, +0x18 random generator, +0x20,
   +0x28, +0x40 -> a flag byte}, s0 = the frame's step. In the game's order:
   - nothing unless [[X+0x40]] == 1, the emitter's time [E+0xe8] >= the start M+0x6c and, when M+0x48 (an end) and
     M+0x68 bit 0 (started), the end M+0x70 > the time (FCMP: an unordered compare goes on);
   - s8 = fmodf(M+0x64, M+0x5c) (f_83c61d80 -> GOT -> f_85758cc0, a musl-style integer fmodf); s15 = [M+0x30];
     s9 = [set+0x394] (f_81270fe0); a random factor r = 0, or the generator's slot 0x20 when M+0x58 != 0;
   - n = FCVTZS(M+0x64 / M+0x5c); when n >= 1: s11 = n fused steps s11 + (1 + r * (M+0x58 / -100)) * (s15 * s9) (the
     game's loop is unrolled by 8; each step one FMADD);
   - on the first frame (M+0x68 bit 0 clear): the time to the end or the step over the interval, FRINTM, its fraction
     added to s8 and the count from it (FCSEL), or FMAXNM(s11, 1) when the interval is at least the step; M+0x68 = 1;
   - M+0x60 += s11, w19 = FCVTMS of it; when w19 >= 1 (a frame that emits): the emitter's matrix (f_812620c0: 4 x 16
     bytes at E+0xac0), its scale (f_8003d210), angles base + k * rate (f_8003d240) and vector (f_8003c3e0) into the
     frame, then the rotation block 0x8128ba20..0x8128bc54 (the same angle-to-rotation code as kernels 1-3: degrees to
     radians, FRINTN reduction with -2 pi by FMLA, the sine / cosine polynomials through [0x84ca2be8] / [0x84ca2bf0],
     the rotation-scale rows) builds a struct at SP+0x70 {X's words 0..0x2c, the matrix, the three rows, the vector}
     for the emission loop f_812618c0(E, w19, struct); then the generator's slot 0x20 again, M+0x5c = M+0x50 +
     FRINTA(r * M+0x54), times [set+0x398] (f_81270ff0), M+0x60 -= UCVTF(w19);
   - M+0x64 = s8 + min(step, end - (time + step) clamped at 0) (the step alone without an end).

   Here: the same steps in the same order. The scalar middle (the count, the first frame, the emitted count and, on a
   frame that does not emit, the end) first as one pass of plain SSE scalar operations under the class rule below
   (ve8_mid: it writes nothing and is used only when every value is in the class); otherwise, and for every other scalar
   step, through the lift's own helpers (a64_fpx_hot_*,
   recomp_fp_to_int, recomp_fixed_to_fp: exact by construction, FPSR included), FCMP / FRINT / FMAXNM as the lift's
   exact statements compute them (FZ flushes an input with IDC, a signalling NaN raises IOC, FPCR.DN); the leaf callees
   (fmodf and the six getters) absorbed, in their order, with their float steps through the same helpers (or called as
   lifted code with keep_calls); the generator's slot 0x20 and f_812618c0 called through the lift (A64_ICALL, the game's
   x0-x3, s0, x8 for the slot, x29, x30, SP and the frame). The rotation block: a kernel on SSE vectors under the class
   rule of host/vfx_kernels.c (every float the block's operations use and every result, all lanes, zero or of magnitude
   in [2^-63, 2^63); the gate RECOMP_FPX_OPEN: FPCR 0 or FZ, IXC already set), else the lift's own statements of the
   block (a function cut from the lifted f_8128b800 at build time, handed in as `block`) with every register they read
   set as the game has it. The frame is the game's (its saved registers, x30 unsigned as the lift stores it; the struct
   but [SP+0x9c, SP+0xa0), which the game does not write either). Declined (nothing written) only when M, X or the frame
   is not in a host range or the frame overlaps M or X. Left as the game leaves them: memory, x0, x19-x30, SP, d8-d15
   (upper halves 0, from the frame), FPSR. Not reproduced: x1-x18, v0-v7, v16-v31 and NZCV (the routine is only called
   through a table slot, so its callers keep only what AAPCS64 preserves; f_8125f0e0 at 0x8125f520 reads [E+0x25] and
   sets NZCV itself), the values of x19-x23 / d8-d15 the game holds while it calls the generator and f_812618c0 (they
   only reach those callees' own saved-register slots, dead stack below this frame).

   Copied from host/vfx_kernels.c (static there): the K class accumulator and the k_* / v_* helpers the block uses.
   Copied from host/vfx_emitter.c (static there): the FCMP outcome (ve_cmp). */
#include <stdint.h>
#include <string.h>
#if defined(VFX_EMISSION_TEST)   /* (tests/test_vfx_emission.py: its own Ctx, memory and helpers) */
#include "vfx_emission_test.h"
#elif defined(VFX_EMISSION_STANDALONE)   /* (the offline harness and the bench: their own memory and calls) */
#include "a64.h"
#ifndef VE8_RANGE_FN
void *vfx_guest_range(uint64_t a, uint64_t n);
#define VE8_RANGE_FN vfx_guest_range
#endif
#ifndef VE8_MARK
#define VE8_MARK(p, n) ((void)0)
#endif
#else
#include "hos.h"
#define VE8_RANGE_FN hos_guest_range
#define VE8_MARK HOS_WRITTEN
#endif
#include "vfx_kernels.h"
#include "vfx_emission.h"
#if defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#define VE8_VECTOR 1
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

static inline void *ve8_range(uint64_t a, uint64_t n) { return VE8_RANGE_FN(a, n); }
static inline uint32_t g32(const uint8_t *p, uint32_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint64_t g64(const uint8_t *p, uint32_t o) { uint64_t v; memcpy(&v, p + o, 8); return v; }
/* the module (marked as the lift's stores mark) and the frame (the stack: no marks, as the lift's _sp stores) */
static inline void mw32(uint8_t *M, uint32_t o, uint32_t v) { memcpy(M + o, &v, 4); VE8_MARK(M + o, 4); }
static inline void f64(uint8_t *Fp, uint32_t o, uint64_t v) { memcpy(Fp + o, &v, 8); }
static inline void f128(uint8_t *Fp, uint32_t o, uint64_t lo, uint64_t hi) { memcpy(Fp + o, &lo, 8), memcpy(Fp + o + 8, &hi, 8); }

#define LD64(a) recomp_load64(c, (a))
#define LD32(a) ((uint32_t)recomp_load32(c, (a)))
#define LD8(a) ((uint32_t)recomp_load8(c, (a)))
/* a call: x30 the game's return address; A64_ICALL gives each place its own cache, as the lift's BLR */
#define VE8_CALL(t, ret) do { c->x[30] = (ret); A64_ICALL(c, (t)); } while (0)

/* ---- scalar float steps, as the lift does them (FPSR included) ---- */
static inline uint32_t fs_add(Ctx *c, uint32_t n, uint32_t m) { return (uint32_t)a64_fpx_hot_add32_add32(c, n, m); }
static inline uint32_t fs_sub(Ctx *c, uint32_t n, uint32_t m) { return (uint32_t)a64_fpx_hot_sub32_sub32(c, n, m); }
static inline uint32_t fs_mul(Ctx *c, uint32_t n, uint32_t m) {
    return (uint32_t)a64_fpx_hot_mul32_fma32(c, n, m, (n ^ m) & 0x80000000u);
}
static inline uint32_t fs_div(Ctx *c, uint32_t n, uint32_t m) { return (uint32_t)a64_fpx_hot_div32_div32(c, n, m); }
/* FMADD d, n, m, a = a + n * m, one rounding */
static inline uint32_t fs_fma(Ctx *c, uint32_t n, uint32_t m, uint32_t a) { return (uint32_t)a64_fpx_hot_fma32_fma32(c, n, m, a); }

/* FCMP's outcome as the lift's exact block computes it: FZ flushes a subnormal input (IDC), a NaN is unordered (IOC when
   signalling). LT: N; EQ: Z C; GT: C; UN: C V. */
enum { VC_LT, VC_EQ, VC_GT, VC_UN };
static inline int ve_cmp(Ctx *c, uint32_t a, uint32_t b) {
    const uint32_t S = 0x80000000u, X = 0x7f800000u, M = 0x7fffffu, Q = 0x400000u;
    if (c->fpcr & (1ull << 24)) {
        if (!(a & X) && (a & M)) a &= S, c->fpsr |= 128;
        if (!(b & X) && (b & M)) b &= S, c->fpsr |= 128;
    }
    const int an = (a & X) == X && (a & M), bn = (b & X) == X && (b & M);
    if (an || bn) {
        if ((an && !(a & Q)) || (bn && !(b & Q))) c->fpsr |= 1;
        return VC_UN;
    }
    if (a == b || !((a | b) & ~S)) return VC_EQ;
    const int lt = ((a ^ b) & S) ? !!(a & S) : ((a & S) ? a > b : a < b);
    return lt ? VC_LT : VC_GT;
}
/* FRINTM (mode 2, toward minus infinity) / FRINTA (mode 4, to nearest, ties away from zero), single precision: FZ
   flushes a subnormal input (IDC), a NaN is quieted (IOC when signalling; the default NaN with FPCR.DN), never IXC */
static uint32_t ve_frint(Ctx *c, uint32_t v, int mode) {
    const uint32_t S = 0x80000000u, X = 0x7f800000u, F = 0x7fffffu, Q = 0x400000u;
    if ((c->fpcr & (1ull << 24)) && !(v & X) && (v & F)) v &= S, c->fpsr |= 128;
    const uint32_t a = v & ~S;
    if ((a & X) == X) {
        if (!(a & F)) return v;
        if (!(a & Q)) c->fpsr |= 1;
        return (c->fpcr & (1ull << 25)) ? X | Q : v | Q;
    }
    const int e = (int)(a >> 23) - 127;
    if (!a || e >= 23) return v;
    if (e < 0) {
        const int up = mode == 4 ? a >= 0x3f000000u : !!(v & S);
        return (v & S) | (up ? 0x3f800000u : 0);
    }
    const uint32_t unit = 1u << (23 - e), mask = unit - 1, lost = a & mask;
    const int up = lost && (mode == 4 ? lost >= (unit >> 1) : !!(v & S));
    return (v & S) | ((a & ~mask) + (up ? unit : 0));
}
/* FMAXNM, single precision: a quiet NaN loses to a number; a signalling NaN gives itself quieted (IOC); +0 over -0 */
static uint32_t ve_fmaxnm(Ctx *c, uint32_t a, uint32_t b) {
    const uint32_t S = 0x80000000u, X = 0x7f800000u, F = 0x7fffffu, Q = 0x400000u;
    if (c->fpcr & (1ull << 24)) {
        if (!(a & X) && (a & F)) a &= S, c->fpsr |= 128;
        if (!(b & X) && (b & F)) b &= S, c->fpsr |= 128;
    }
    const int an = (a & X) == X && (a & F), bn = (b & X) == X && (b & F);
    const int as = an && !(a & Q), bs = bn && !(b & Q);
    uint32_t v;
    if (as || bs) c->fpsr |= 1, v = (as ? a : b) | Q;
    else if (an && !bn) v = b;
    else if (bn && !an) v = a;
    else if (an || bn) v = (an ? a : b) | Q;
    else if (!((a | b) & ~S)) v = a & b;
    else {
        const int less = ((a ^ b) & S) ? !!(a & S) : ((a & S) ? a > b : a < b);
        v = less ? b : a;
    }
    if ((c->fpcr & (1ull << 25)) && (v & X) == X && (v & F)) v = X | Q;
    return v;
}

/* ---- f_85758cc0, the game's fmodf (reached through the PLT entry f_83c61d80), instruction for instruction: the
   integer long division; float steps only where the game has them (x * y / (x * y) for y = 0, a NaN y or x infinite or
   NaN; x * 0 for |x| == |y| and for an exact zero remainder; the x * 0 of |x| <= |y| is computed even when x is
   returned, as the game does: its flags count) ---- */
uint32_t vfx_emission_fmodf(Ctx *c, uint32_t x, uint32_t y) {
    const uint32_t y2 = y << 1;
    int32_t ex = (int32_t)((x >> 23) & 0xff), ey;
    if (!y2 || (y & 0x7fffffffu) > 0x7f800000u || ex == 0xff) {
        const uint32_t p = fs_mul(c, x, y);
        return fs_div(c, p, p);
    }
    const uint32_t x2 = x << 1;
    if (x2 <= y2) {
        const uint32_t z = fs_mul(c, x, 0);
        return x2 == y2 ? z : x;
    }
    ey = (int32_t)((y >> 23) & 0xff);
    uint32_t mx, my;
    if (!ex) {   /* x subnormal: normalize */
        uint32_t t = x << 9;
        while (!(t & 0x80000000u)) ex--, t <<= 1;
        mx = x << ((uint32_t)(1 - ex) & 31);
    } else {
        mx = 0x800000u | (x & 0x7fffffu);
    }
    if (!ey) {
        uint32_t t = y << 9;
        while (!(t & 0x80000000u)) ey--, t <<= 1;
        my = y << ((uint32_t)(1 - ey) & 31);
    } else {
        my = 0x800000u | (y & 0x7fffffu);
    }
    if (ex > ey) {
        for (;;) {
            const uint32_t t = mx - my;
            if (!(t & 0x80000000u)) {
                mx = t;
                if (!t) return fs_mul(c, x, 0);
            }
            mx <<= 1, ex--;
            if (ex <= ey) break;
        }
        ex = ey;
    }
    {
        const uint32_t t = mx - my;
        if (!(t & 0x80000000u)) {
            mx = t;
            if (!t) return fs_mul(c, x, 0);
        }
    }
    uint32_t m;
    if (mx >> 23) {
        m = mx;
    } else {
        uint32_t w = mx;
        int more;
        do {
            m = w << 1, ex--;
            more = w < 0x400000u;
            w = m;
        } while (more);
    }
    const uint32_t sub = m >> ((uint32_t)(1 - ex) & 31), nor = (m - 0x800000u) | ((uint32_t)ex << 23);
    return (ex < 1 ? sub : nor) | (x & 0x80000000u);
}

/* ---- the rotation block (0x8128ba20..0x8128bc54) on SSE vectors, the class rule ---- */
#ifdef VE8_VECTOR
typedef __m128 V;
static inline float flt(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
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
static inline V v_dupb(uint32_t b) { return _mm_castsi128_ps(_mm_set1_epi32((int)b)); }
#define V_DUP(L, v) _mm_shuffle_ps((v), (v), (L) * 0x55)
static inline V v_bic(V a, V m) { return _mm_andnot_ps(m, a); }
static inline V v_mvn(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32(-1))); }
static inline V v_sel(V m, V t, V f) { return _mm_or_ps(_mm_and_ps(m, t), _mm_andnot_ps(m, f)); }   /* m ? t : f, bitwise */
static inline V v_fneg(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
static inline V v_fcmgt(V a, V b) { return _mm_cmpgt_ps(a, b); }
static inline V k_fmul(K *k, V a, V b) { return k_c(k, _mm_mul_ps(a, b)); }
static inline V k_fadd(K *k, V a, V b) { return k_c(k, _mm_add_ps(a, b)); }
static inline V k_fsub(K *k, V a, V b) { return k_c(k, _mm_sub_ps(a, b)); }
static inline V k_fmla(K *k, V d, V a, V b) { return k_c(k, _mm_fmadd_ps(a, b, d)); }
static inline V k_fmls(K *k, V d, V a, V b) { return k_c(k, _mm_fnmadd_ps(a, b, d)); }
static inline V k_frintn(K *k, V a) { return k_c(k, _mm_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC)); }
static inline float k_mul1(K *k, float a, float b) { return k_c1(k, a * b); }

/* ang = the angles (s9, s10, s11 bits), sc = the scale (the low words of [SP], [SP+0x10], [SP+0x20]); t1 / t2 the
   sine / cosine tables ({c, t[4]} at [0x84ca2be8] / [0x84ca2bf0]). rows: the three rows the game stores at
   SP+0xe0 / +0xf0 / +0x100. 1 when every value is in the class. */
static int ve8_rows(const uint32_t ang[3], const uint32_t sc[3], const uint8_t *t1, const uint8_t *t2, uint8_t rows[48]) {
    K k;
    k_init(&k);
    const float d2r = flt(0x3c8efa35u);
    /* 8128ba40: degrees to radians (three scalar products), into one vector with lane 3 zero */
    const float s4 = k_mul1(&k, k_c1(&k, flt(ang[0])), d2r), s5 = k_mul1(&k, k_c1(&k, flt(ang[1])), d2r);
    const float s6 = k_mul1(&k, k_c1(&k, flt(ang[2])), d2r);
    V v7 = _mm_setr_ps(s4, s5, s6, 0.0f);
    V v4 = k_fmul(&k, v7, v_dupb(0x3e22f983u));   /* * 1 / (2 pi) */
    v4 = k_frintn(&k, v4);
    v7 = k_fmla(&k, v7, v_dupb(0xc0c90fdbu), v4);   /* + (-2 pi) * n */
    v4 = v_fcmgt(v7, v_dupb(0x3fc90fdbu));          /* > pi / 2 */
    V v6 = k_fsub(&k, v_dupb(0x40490fdbu), v7);     /* pi - x */
    V v5 = v_mvn(v4);
    v4 = v_sel(v4, v6, v7);                         /* bsl v4, v6, v7 */
    v6 = v_fcmgt(v_dupb(0xbfc90fdbu), v4);          /* -pi / 2 > x */
    v7 = k_fsub(&k, v_dupb(0xc0490fdbu), v4);       /* -pi - x */
    const V q16 = k_c(&k, _mm_loadu_ps((const float *)(t1 + 4)));
    v5 = v_bic(v5, v6);
    v4 = v_sel(v6, v7, v4);                         /* bit v4, v7, v6 */
    uint32_t c1, c2;
    memcpy(&c1, t1, 4), memcpy(&c2, t2, 4);
    k_c1(&k, flt(c1)), k_c1(&k, flt(c2));
    V v17 = V_DUP(0, q16);
    v6 = k_fmul(&k, v4, v4);                        /* x^2 */
    v17 = k_fmls(&k, v17, v6, v_dupb(c1));
    V w7 = v_fneg(V_DUP(1, q16));
    w7 = k_fmla(&k, w7, v6, v17);
    v17 = V_DUP(2, q16);
    v17 = k_fmla(&k, v17, v6, w7);
    w7 = v_fneg(V_DUP(3, q16));
    w7 = k_fmla(&k, w7, v6, v17);
    v17 = k_fmla(&k, _mm_set1_ps(1.0f), v6, w7);
    const V sn = k_fmul(&k, v4, v17);               /* sine (v4) */
    const V q17 = k_c(&k, _mm_loadu_ps((const float *)(t2 + 4)));
    V v18 = V_DUP(0, q17);
    v18 = k_fmls(&k, v18, v6, v_dupb(c2));
    w7 = v_fneg(V_DUP(1, q17));
    w7 = k_fmla(&k, w7, v6, v18);
    v18 = V_DUP(2, q17);
    v18 = k_fmla(&k, v18, v6, w7);
    w7 = v_fneg(V_DUP(3, q17));
    w7 = k_fmla(&k, w7, v6, v18);
    const V v16 = k_fmla(&k, _mm_set1_ps(1.0f), v6, w7);
    const V cs = v_sel(v5, v16, v_fneg(v16));       /* bsl v5, v16, v6: the cosine with its sign */
    /* 8128bb88: the rows. cx, cy, cz = cs lanes; sx_, sy_, sz_ = sn lanes */
    const V cy = V_DUP(1, cs), sy_ = V_DUP(1, sn);
    const V zero = _mm_setzero_ps();
    const V czsz = _mm_shuffle_ps(_mm_unpackhi_ps(cs, sn), zero, _MM_SHUFFLE(0, 0, 1, 0));   /* (cz, sz, 0, 0) */
    const V szcz = _mm_shuffle_ps(_mm_unpackhi_ps(sn, cs), zero, _MM_SHUFFLE(0, 0, 1, 0));   /* (sz, cz, 0, 0) */
    const V a6 = _mm_blend_ps(cy, _mm_insert_ps(zero, sn, 0x60), 0xc);    /* (cy, cy, sy, 0) */
    const V b18 = _mm_blend_ps(czsz, _mm_setr_ps(0.0f, 0.0f, -1.0f, 0.0f), 0xc);   /* (cz, sz, -1, 0): d[1] = [0x83ca33e0] */
    const V a7 = _mm_blend_ps(sy_, _mm_insert_ps(zero, cs, 0x60), 0xc);   /* (sy, sy, cy, 0) */
    const V b17 = _mm_blend_ps(czsz, _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), 0xc);    /* (cz, sz, 1, 0): d[1] = [0x83ca3138] */
    const V cxd = V_DUP(0, cs), sxd = V_DUP(0, sn);
    V r0 = k_fmul(&k, a6, b18);
    r0 = k_fmul(&k, r0, _mm_set1_ps(k_c1(&k, flt(sc[0]))));
    V m7 = k_fmul(&k, a7, b17);
    V t18 = k_fmul(&k, szcz, cxd);
    V r1 = k_fmul(&k, m7, sxd);
    V t5 = k_fmul(&k, m7, cxd);
    V t4 = k_fmul(&k, szcz, sxd);
    t18 = k_fmul(&k, t18, _mm_setr_ps(-1.0f, 1.0f, 0.0f, 0.0f));   /* [0x83e3ff70] */
    r1 = k_fadd(&k, r1, t18);
    t4 = k_fmul(&k, t4, _mm_setr_ps(1.0f, -1.0f, 0.0f, 0.0f));     /* [0x83e412b0] */
    V r2 = k_fadd(&k, t5, t4);
    r1 = k_fmul(&k, r1, _mm_set1_ps(k_c1(&k, flt(sc[1]))));
    r2 = k_fmul(&k, r2, _mm_set1_ps(k_c1(&k, flt(sc[2]))));
    if (!k_ok(&k)) return 0;
    _mm_storeu_ps((float *)rows, r0), _mm_storeu_ps((float *)(rows + 16), r1), _mm_storeu_ps((float *)(rows + 32), r2);
    return 1;
}
#endif

/* ---- the scalar middle (8128b8cc..8128b9dc and, on a frame that does not emit, 8128bca8..8128bccc) in one pass of
   plain SSE scalar operations, under the class rule: every operand an operation uses and every result zero or of
   magnitude in [2^-63, 2^63) (no NaN, infinity or subnormal anywhere: IEEE binary32 to nearest gives the Arm bits with
   FZ on or off, and the only flag an operation can raise is IXC, which the gate requires already set; the FCVTZS /
   FCVTMS inputs also below 2^31: no saturation). It writes nothing; 0 when a value is outside, and the helpers' path
   then does the same steps exactly. ---- */
#ifdef VE8_VECTOR
typedef struct { uint32_t s8, acc, fin; int32_t w19; } Ve8Mid;
static inline int cls(uint32_t b) { const uint32_t a = b & 0x7fffffffu; return !a || a - 0x20000000u < 0x3f000000u; }
static inline uint32_t fbits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline float ck(int *ok, float f) { *ok &= cls(fbits(f)); return f; }   /* (a call: sequenced) */
#define CK(f) ck(&ok, (f))
static int ve8_mid(Ctx *c, uint32_t s15, uint32_t s9, uint32_t s0, uint32_t m58, uint32_t m64, uint32_t m5c, int started,
                   uint32_t s14, uint32_t s12, uint32_t s13, uint32_t s10, uint32_t w21, uint32_t m60, uint32_t s8b, Ve8Mid *o) {
    int ok = 1;
    const float iv = CK(flt(m5c)), f2 = CK(CK(flt(s15)) * CK(flt(s9)));
    const float q = CK(CK(flt(m64)) / iv);
    if (!ok || (fbits(q) & 0x7fffffffu) >= 0x4f000000u) return 0;
    const int32_t n = _mm_cvttss_si32(_mm_set_ss(q));   /* FCVTZS */
    float s11 = 0.0f, s8 = CK(flt(s8b));
    if (n >= 1) {
        const float s4 = CK(CK(flt(m58)) / -100.0f);
        const float a = CK(CK(CK(flt(s0)) * s4) + 1.0f);
        const __m128 av = _mm_set_ss(a), bv = _mm_set_ss(f2);
        __m128 acc = _mm_setzero_ps();
        uint32_t lo = 0x20000000u, hi = 0;   /* (the running sums' class, as K's accumulators) */
        for (uint32_t k = 0; k < (uint32_t)n; k++) {
            acc = _mm_fmadd_ss(av, bv, acc);
            const uint32_t b = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(acc)) & 0x7fffffffu, b0 = b ? b : 0x20000000u;
            lo = b0 < lo ? b0 : lo, hi = b > hi ? b : hi;
#ifdef A64_POLL
            if ((k & 7) == 7) A64_POLL(c);
#endif
        }
        if (lo < 0x20000000u || hi >= 0x5f000000u) return 0;
        s11 = _mm_cvtss_f32(acc);
    }
    (void)c;
    if (!started) {
        const float st = CK(flt(s14));
        if (iv < st) {
            float t = CK(st + CK(flt(s12)));
            if (w21 & 1) {
                const float e = CK(flt(s13));
                if (e < t) t = e;
                t = CK(CK(t - CK(flt(s10))) / iv);
                const float fl = CK(_mm_cvtss_f32(_mm_round_ss(_mm_setzero_ps(), _mm_set_ss(t), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC)));
                const float f = CK(t - fl), p = CK(f2 * t);
                s8 = CK(s8 + f);
                s11 = f2 < p ? p : f2;
            } else {
                t = CK(CK(t - CK(flt(s10))) / iv);
                const float fl = CK(_mm_cvtss_f32(_mm_round_ss(_mm_setzero_ps(), _mm_set_ss(t), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC)));
                s11 = CK(f2 * t);
                s8 = CK(s8 + CK(t - fl));
            }
        } else {
            s11 = s11 > 1.0f ? s11 : 1.0f;   /* FMAXNM(s11, 1): no NaN here */
        }
    }
    const float acc = CK(s11 + CK(flt(m60)));
    if (!ok || (fbits(acc) & 0x7fffffffu) >= 0x4f000000u) return 0;
    o->w19 = _mm_cvttss_si32(_mm_round_ss(_mm_setzero_ps(), _mm_set_ss(acc), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));   /* FCVTMS */
    o->s8 = fbits(s8), o->acc = fbits(acc);
    if (o->w19 < 1) {   /* the end, when the frame does not emit (nothing is called before it then) */
        float s1 = CK(flt(s14));
        if (w21) {
            float t = CK(CK(flt(s13)) - CK(s1 + CK(flt(s12))));
            if (t < 0.0f) t = 0.0f;
            if (!(s1 < t)) s1 = t;
        }
        o->fin = fbits(CK(s8 + s1));
    }
    return ok;
}
#undef CK
#endif

static inline int ve8_overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

int vfx_emission_8128b800(Ctx *c, VfxEmitBlockFn block, VfxEmissionStats *st) {
    const uint64_t x22 = c->x[0], x23 = c->x[1], sp0 = c->x[31], S = sp0 - 0x1a0;
    uint8_t *M = (uint8_t *)ve8_range(x22, 0x74), *Fp = (uint8_t *)ve8_range(S, 0x1a0);
    const uint8_t *X = (const uint8_t *)ve8_range(x23, 0x48);
    if (!M || !X || !Fp || !block || ve8_overlaps(S, 0x1a0, x22, 0x74) || ve8_overlaps(S, 0x1a0, x23, 0x48)) return 0;
    const int keep = st->keep_calls;
    /* the prologue (8128b804..8128b828) */
    f64(Fp, 0x120, c->vreg[15][0]), f64(Fp, 0x128, c->vreg[14][0]), f64(Fp, 0x130, c->vreg[13][0]);
    f64(Fp, 0x138, c->vreg[12][0]), f64(Fp, 0x140, c->vreg[11][0]), f64(Fp, 0x148, c->vreg[10][0]);
    f64(Fp, 0x150, c->vreg[9][0]), f64(Fp, 0x158, c->vreg[8][0]);
    f64(Fp, 0x160, c->x[29]), f64(Fp, 0x168, c->x[30]), f64(Fp, 0x170, c->x[28]), f64(Fp, 0x178, c->x[23]);
    f64(Fp, 0x180, c->x[22]), f64(Fp, 0x188, c->x[21]), f64(Fp, 0x190, c->x[20]), f64(Fp, 0x198, c->x[19]);
    c->x[31] = S, c->x[29] = S + 0x160;

    if ((LD8(g64(X, 0x40)) & 0xff) != 1) goto epilogue;   /* 8128b82c */
    const uint32_t s10 = g32(M, 0x6c), s12 = LD32(g64(X, 0x10) + 0xe8);
    if (ve_cmp(c, s12, s10) == VC_LT) goto epilogue;      /* b.mi */
    const uint32_t s13 = g32(M, 0x70), w21 = M[0x48];
    if (w21 && (M[0x68] & 1)) {
        const int r = ve_cmp(c, s13, s12);
        if (r == VC_LT || r == VC_EQ) goto epilogue;      /* b.ls */
    }
    const uint32_t s14 = (uint32_t)c->vreg[0][0];
    uint32_t s8, s9, s0 = 0;
    {   /* 8128b870: fmodf(M+0x64, M+0x5c) */
        const uint32_t a = g32(M, 0x64), b = g32(M, 0x5c);
        if (keep) {
            c->vreg[0][0] = a, c->vreg[0][1] = 0, c->vreg[1][0] = b, c->vreg[1][1] = 0;
            VE8_CALL(0x85758cc0ull, 0x8128b884ull);   /* (the PLT entry's target, as the lift calls it) */
            s8 = (uint32_t)c->vreg[0][0];
        } else {
            s8 = vfx_emission_fmodf(c, a, b);
        }
    }
    const uint64_t R = g64(M, 0x30);
    c->x[0] = g64(X, 8);
    const uint32_t s15 = LD32(R);
    if (keep) {
        VE8_CALL(0x81270fe0ull, 0x8128b89cull);
        s9 = (uint32_t)c->vreg[0][0];
    } else {
        s9 = LD32(c->x[0] + 0x394);
    }
    if (ve_cmp(c, g32(M, 0x58), 0) != VC_EQ) {   /* 8128b8b8: the generator's slot 0x20 (s0 = 0: movi d0) */
        const uint64_t G = g64(X, 0x18);
        c->x[0] = G, c->x[8] = LD64(LD64(G) + 0x20);
        c->vreg[0][0] = 0, c->vreg[0][1] = 0;
        VE8_CALL(c->x[8], 0x8128b8c8ull);
        s0 = (uint32_t)c->vreg[0][0];
    }
    uint32_t s1 = s14, w19 = 0;
    int fast = 0;
#ifdef VE8_VECTOR
    Ve8Mid mid;
    if (RECOMP_FPX_OPEN(c)) {
        const int started = M[0x68] & 1;
        fast = ve8_mid(c, s15, s9, s0, g32(M, 0x58), g32(M, 0x64), g32(M, 0x5c), started, s14, s12, s13, s10, w21,
                       g32(M, 0x60), s8, &mid);
        if (fast) {
            st->mid_fast++;
            s8 = mid.s8, w19 = (uint32_t)mid.w19;
            if (!started) M[0x68] = 1, VE8_MARK(M + 0x68, 1);
            mw32(M, 0x60, mid.acc);
        }
    }
#endif
    if (!fast) {
    uint32_t s11 = 0;
    const uint32_t s3 = g32(M, 0x5c), s2 = fs_mul(c, s15, s9);
    {
        const uint32_t q = fs_div(c, g32(M, 0x64), s3);
        const int32_t n = (int32_t)(uint32_t)recomp_fp_to_int(q, 32, 32, 1, 3, c->fpcr, &c->fpsr);   /* FCVTZS */
        if (n >= 1) {   /* 8128b8ec */
            const uint32_t s4 = fs_div(c, g32(M, 0x58), 0xc2c80000u);   /* / -100 */
            s0 = fs_add(c, fs_mul(c, s0, s4), 0x3f800000u);
            for (uint32_t k = 0; k < (uint32_t)n; k++) {
                s11 = fs_fma(c, s0, s2, s11);
#ifdef A64_POLL
                if ((k & 7) == 7) A64_POLL(c);
#endif
            }
        }
    }
    if (!(M[0x68] & 1)) {   /* 8128b960: the first frame */
        if (ve_cmp(c, s3, s14) == VC_LT) {
            uint32_t t = fs_add(c, s14, s12);
            if (w21 & 1) {
                if (ve_cmp(c, s13, t) == VC_LT) t = s13;
                t = fs_div(c, fs_sub(c, t, s10), s3);
                const uint32_t f = fs_sub(c, t, ve_frint(c, t, 2));
                const uint32_t p = fs_mul(c, s2, t);
                s8 = fs_add(c, s8, f);
                s11 = ve_cmp(c, s2, p) == VC_LT ? p : s2;
            } else {
                t = fs_div(c, fs_sub(c, t, s10), s3);
                const uint32_t fl = ve_frint(c, t, 2);
                s11 = fs_mul(c, s2, t);
                s8 = fs_add(c, s8, fs_sub(c, t, fl));
            }
        } else {
            s11 = ve_fmaxnm(c, s11, 0x3f800000u);
        }
        M[0x68] = 1, VE8_MARK(M + 0x68, 1);
    }
    {   /* 8128b9c8 */
        const uint32_t acc = fs_add(c, s11, g32(M, 0x60));
        w19 = (uint32_t)recomp_fp_to_int(acc, 32, 32, 1, 2, c->fpcr, &c->fpsr);   /* FCVTMS */
        mw32(M, 0x60, acc);
    }
    }
    {
        if ((int32_t)w19 >= 1) {   /* 8128b9e0: a frame that emits */
            st->emitted++;
            const uint64_t E = g64(X, 0x10);
            uint64_t q[8];
            if (keep) {
                c->x[0] = E;
                VE8_CALL(0x812620c0ull, 0x8128b9e8ull);
                for (int i = 0; i < 4; i++) q[2 * i] = c->vreg[i][0], q[2 * i + 1] = c->vreg[i][1];
            } else {
                for (int i = 0; i < 8; i++) q[i] = LD64(E + 0xac0 + 8 * (uint64_t)i);
            }
            const uint64_t x20 = g64(X, 0x10);
            f128(Fp, 0x30, q[6], q[7]), f128(Fp, 0x40, q[4], q[5]), f128(Fp, 0x50, q[2], q[3]), f128(Fp, 0x60, q[0], q[1]);
            uint32_t ang[3], vec[3], sc[3];
            if (keep) {
                c->x[0] = x20;
                VE8_CALL(0x8003d210ull, 0x8128b9fcull);
                f128(Fp, 0, c->vreg[0][0], c->vreg[0][1]), f128(Fp, 0x10, c->vreg[1][0], c->vreg[1][1]);
                f128(Fp, 0x20, c->vreg[2][0], c->vreg[2][1]);
                sc[0] = (uint32_t)c->vreg[0][0], sc[1] = (uint32_t)c->vreg[1][0], sc[2] = (uint32_t)c->vreg[2][0];
                c->x[0] = x20;
                VE8_CALL(0x8003d240ull, 0x8128ba0cull);
                ang[0] = (uint32_t)c->vreg[0][0], ang[1] = (uint32_t)c->vreg[1][0], ang[2] = (uint32_t)c->vreg[2][0];
                c->x[0] = x20;
                VE8_CALL(0x8003c3e0ull, 0x8128ba20ull);
                vec[0] = (uint32_t)c->vreg[0][0], vec[1] = (uint32_t)c->vreg[1][0], vec[2] = (uint32_t)c->vreg[2][0];
            } else {
                {   /* f_8003d210 */
                    const uint64_t p = LD64(x20 + 0x530);
                    sc[0] = LD32(p), sc[1] = LD32(p + 4), sc[2] = LD32(p + 8);
                    f128(Fp, 0, sc[0], 0), f128(Fp, 0x10, sc[1], 0), f128(Fp, 0x20, sc[2], 0);
                }
                for (int g = 0; g < 2; g++) {   /* f_8003d240 (+0x538), f_8003c3e0 (+0x558): base + k * rate, FMADD */
                    const uint32_t o = g ? 0x558 : 0x538;
                    const uint64_t pb = LD64(x20 + o);
                    const uint32_t k0 = LD32(x20 + o + 0x10), k1 = LD32(x20 + o + 0x14), k2 = LD32(x20 + o + 0x18);
                    const uint32_t b0 = LD32(pb), b1 = LD32(pb + 4), b2 = LD32(pb + 8);
                    const uint64_t pr = LD64(x20 + o + 8);
                    const uint32_t r0 = LD32(pr), r1 = LD32(pr + 4), r2 = LD32(pr + 8);
                    uint32_t *out = g ? vec : ang;
                    out[0] = fs_fma(c, k0, r0, b0), out[1] = fs_fma(c, k1, r1, b1), out[2] = fs_fma(c, k2, r2, b2);
                }
                c->vreg[0][0] = vec[0], c->vreg[0][1] = 0, c->vreg[1][0] = vec[1], c->vreg[1][1] = 0;
                c->vreg[2][0] = vec[2], c->vreg[2][1] = 0;
            }
            /* 8128ba20: the rotation block */
            uint8_t nb[0xb0];   /* (the frame's [0x70, 0x120) as the kernel leaves it; [0x2c, 0x30) not written) */
            int native = 0, why = VFX_FPX;
#ifdef VE8_VECTOR
            if (st->block_lifted) {
                why = VFX_OK;   /* (forced) */
            } else if (RECOMP_FPX_OPEN(c)) {
                const uint8_t *tp = (const uint8_t *)ve8_range(0x84ca2be8ull, 16);
                const uint64_t T1 = tp ? g64(tp, 0) : 0, T2 = tp ? g64(tp, 8) : 0;
                const uint8_t *t1 = tp ? (const uint8_t *)ve8_range(T1, 20) : 0, *t2 = tp ? (const uint8_t *)ve8_range(T2, 20) : 0;
                if (!t1 || !t2) why = VFX_RANGE;
                else if (ve8_overlaps(T1, 20, S, 0x1a0) || ve8_overlaps(T2, 20, S, 0x1a0)) why = VFX_ALIAS;
                else if (!vfx_kernels_consts_ok(ve8_range)) why = VFX_CONST;
                else if (!ve8_rows(ang, sc, t1, t2, nb + 0x70)) why = VFX_CLASS;
                else native = 1;
            }
#else
            why = VFX_NO_FMA;
#endif
            if (native) {   /* the struct: X's words, the matrix as f_812620c0 gave it, the rows, the vector */
                memcpy(nb, X, 0x2c);
                memcpy(nb + 0x30, Fp + 0x60, 16), memcpy(nb + 0x40, Fp + 0x50, 16);
                memcpy(nb + 0x50, Fp + 0x40, 16), memcpy(nb + 0x60, Fp + 0x30, 16);
                const uint32_t v4[4] = {vec[0], vec[1], vec[2], 0};
                memcpy(nb + 0xa0, v4, 16);
            }
            if (native && !st->check) {
                memcpy(Fp + 0x70, nb, 0x2c), memcpy(Fp + 0xa0, nb + 0x30, 0x80);
                c->x[0] = g64(X, 0x10), c->x[1] = w19, c->x[2] = S + 0x70, c->x[8] = g32(X, 0x28);
                st->block_native++;
            } else {   /* the lift's statements, with the registers they read as the game has them */
                c->x[19] = w19, c->x[23] = x23;
                c->vreg[9][0] = ang[0], c->vreg[9][1] = 0, c->vreg[10][0] = ang[1], c->vreg[10][1] = 0;
                c->vreg[11][0] = ang[2], c->vreg[11][1] = 0;
                block(c);
                if (native) {
                    if (!memcmp(Fp + 0x70, nb, 0x2c) && !memcmp(Fp + 0xa0, nb + 0x30, 0x80)) st->block_same++;
                    else st->block_diff++;
                } else {
                    st->block_cut++, st->block_why[why < VFX_NREASONS ? why : 0]++;
                }
            }
            VE8_CALL(0x812618c0ull, 0x8128bc5cull);
            /* 8128bc5c: the generator again; M+0x5c, M+0x60 */
            c->x[0] = g64(X, 0x18);
            const uint32_t s9b = g32(M, 0x50);
            c->x[8] = LD64(LD64(c->x[0]) + 0x20);
            VE8_CALL(c->x[8], 0x8128bc70ull);
            uint32_t r = fs_mul(c, (uint32_t)c->vreg[0][0], g32(M, 0x54));
            r = fs_add(c, s9b, ve_frint(c, r, 4));
            mw32(M, 0x5c, r);
            c->x[0] = g64(X, 8);
            uint32_t f398;
            if (keep) {
                VE8_CALL(0x81270ff0ull, 0x8128bc8cull);
                f398 = (uint32_t)c->vreg[0][0];
            } else {
                f398 = LD32(c->x[0] + 0x398);
            }
            const uint32_t m5c = g32(M, 0x5c), m60 = g32(M, 0x60);
            const uint32_t o5c = fs_mul(c, f398, m5c);
            const uint32_t cnt = (uint32_t)recomp_fixed_to_fp(w19, 32, 32, 0, 0, c->fpcr, &c->fpsr);   /* UCVTF */
            const uint32_t o60 = fs_sub(c, m60, cnt);
            mw32(M, 0x5c, o5c), mw32(M, 0x60, o60);
        }
    }
#ifdef VE8_VECTOR
    if (fast && (int32_t)w19 < 1) {
        mw32(M, 0x64, mid.fin);
        goto epilogue;
    }
#endif
    if (w21) {   /* 8128bcac: the step, no further than the end */
        uint32_t t = fs_sub(c, s13, fs_add(c, s1, s12));
        if (ve_cmp(c, t, 0) == VC_LT) t = 0;
        if (ve_cmp(c, s1, t) != VC_LT) s1 = t;
    }
    mw32(M, 0x64, fs_add(c, s8, s1));
epilogue:   /* 8128bcd0: from the frame */
    c->vreg[9][0] = g64(Fp, 0x150), c->vreg[9][1] = 0, c->vreg[8][0] = g64(Fp, 0x158), c->vreg[8][1] = 0;
    c->vreg[11][0] = g64(Fp, 0x140), c->vreg[11][1] = 0, c->vreg[10][0] = g64(Fp, 0x148), c->vreg[10][1] = 0;
    c->vreg[13][0] = g64(Fp, 0x130), c->vreg[13][1] = 0, c->vreg[12][0] = g64(Fp, 0x138), c->vreg[12][1] = 0;
    c->vreg[15][0] = g64(Fp, 0x120), c->vreg[15][1] = 0, c->vreg[14][0] = g64(Fp, 0x128), c->vreg[14][1] = 0;
    c->x[20] = g64(Fp, 0x190), c->x[19] = g64(Fp, 0x198), c->x[22] = g64(Fp, 0x180), c->x[21] = g64(Fp, 0x188);
    c->x[28] = g64(Fp, 0x170), c->x[23] = g64(Fp, 0x178), c->x[29] = g64(Fp, 0x160), c->x[30] = g64(Fp, 0x168);
    c->x[31] = sp0;
    st->done++;
    return 1;
}
