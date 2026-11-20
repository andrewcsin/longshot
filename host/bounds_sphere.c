/* (longshot) The game's sphere merge f_800a8000 on host code, bit for bit. See bounds_kernels.h; the hook is
   host/oot_bounds.c (HOS_NATIVE_BOUNDS), first in the lifted function.

   f_800a8000 (65 instructions, a leaf but for the library sqrtf on a NaN root), read from the game's code: x0 = the
   result, x1 = sphere A, x2 = sphere B (a 16-byte centre, four lanes, then the radius at +0x10). Called by the bounds
   pass f_831e65d0 (x0 = x1: merge B into A), the per-model calc f_8009bb80 and f_800ac970, f_835b97a0.
     v4 = cB - cA (four lanes); v0 = v4 * v4; d2 = (v0[2] + v0[0]) + (v0[3] + v0[1])   (EXT, FADD .2s, FADDP: lane 3
     counts); e = (rB - rA)^2, at least 1e-4 (0x38d1b717, FCMP + FCSEL mi);
     d2 < e (one sphere inside the other): the larger by FCMP rA, rB (csel gt: A, else B) is copied to x0, 32 bytes, as
       the game orders it (+0x18 and +8 loaded, +8 and +0x18 stored, +0 and +0x10 loaded, +0x10 and +0 stored);
     else: d = sqrt(d2) (a NaN root: the library sqrtf: declined), R = (d2 * (1 / d) + (rA + rB)) * 0.5,
       t = (R - rA) / (d2 * (1 / d)); x0 +0x10 = R, then x0 = cA + v4 * t (four lanes; cA read before the stores).
   Registers it leaves: v0-v5 (as below), x8 (0x38d1b717, or on the copy path the last word loaded), x9 and x10 on the
   copy path, NZCV of its last FCMP. Callers read nothing else of them (f_8009bb80 reads x3, x13, v7 after the call:
   its own, untouched). A call is taken under the lift's float gate and when every operation keeps the lift's FPX1
   rule (all four lanes); declined otherwise, having written nothing. */
#include "bounds_kernels.h"
#include <float.h>
#include <string.h>

#if defined(__FAST_MATH__) || (defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0)
#error "bounds_sphere.c needs IEEE single-precision arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#if defined(__GNUC__) || defined(__clang__)
#define SI static inline __attribute__((always_inline))
#else
#define SI static inline
#endif

SI float sf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
SI uint32_t sb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
#define A32(x) ((x) & 0x7fffffffu)
#define FIN(t) (A32(t) < 0x7f800000u)
#define BIG(t) ((uint32_t)(A32(t) - 0x00800001u) < 0x7effffffu)
#define ZERO(x) (A32(x) == 0)
#define SUBN(x) ((uint32_t)(((uint32_t)(x) << 1) - 1u) < 0x00ffffffu)

typedef struct S { int fz, ok; } S;
SI uint32_t s_add(S *s, uint32_t a, uint32_t b) {
    const uint32_t t = sb(sf(a) + sf(b));
    s->ok &= FIN(t) && (!s->fz || (!SUBN(a) && !SUBN(b) && (BIG(t) || ZERO(t))));
    return t;
}
SI uint32_t s_sub(S *s, uint32_t a, uint32_t b) {
    const uint32_t t = sb(sf(a) - sf(b));
    s->ok &= FIN(t) && (!s->fz || (!SUBN(a) && !SUBN(b) && (BIG(t) || ZERO(t))));
    return t;
}
SI uint32_t s_mul(S *s, uint32_t a, uint32_t b) {
    const uint32_t t = sb(sf(a) * sf(b));
    s->ok &= (BIG(t) || ((ZERO(a) || ZERO(b)) && FIN(t))) && (!s->fz || (!SUBN(a) && !SUBN(b)));
    return t;
}
SI uint32_t s_div(S *s, uint32_t a, uint32_t b) {
    const uint32_t t = sb(sf(a) / sf(b));
    s->ok &= (BIG(t) || (ZERO(a) && FIN(t))) && !ZERO(b) && (!s->fz || (!SUBN(a) && !SUBN(b)));
    return t;
}
SI uint32_t s_cmp(S *s, uint32_t a, uint32_t b) {   /* FCMP: NZCV; a NaN or (FZ) a subnormal operand is out of class */
    s->ok &= !(A32(a) > 0x7f800000u) && !(A32(b) > 0x7f800000u) && (!s->fz || (!SUBN(a) && !SUBN(b)));
    const float x = sf(a), y = sf(b);
    return x == y ? 0x6u : x < y ? 0x8u : 0x2u;
}

int bounds_sphere_800a8000(BoundsSphere *b) {
    S s = {b->fz, 1};
    uint8_t *m = b->mem;
    uint32_t q0[4], q1[4], v4[4], v0[4], rA, rB;
    memcpy(q0, m + b->x2, 16), memcpy(q1, m + b->x1, 16);
    for (int l = 0; l < 4; l++) v4[l] = s_sub(&s, q0[l], q1[l]);
    for (int l = 0; l < 4; l++) v0[l] = s_mul(&s, v4[l], v4[l]);
    const uint32_t a0 = s_add(&s, v0[2], v0[0]), a1 = s_add(&s, v0[3], v0[1]);   /* (EXT #8, FADD .2s) */
    const uint32_t d2 = s_add(&s, a0, a1);                                         /* (FADDP .2s: both lanes the same) */
    memcpy(&rA, m + b->x1 + 0x10, 4), memcpy(&rB, m + b->x2 + 0x10, 4);
    uint32_t e = s_mul(&s, s_sub(&s, rB, rA), s_sub(&s, rB, rA));
    const uint32_t eps = 0x38d1b717u;
    const uint32_t f1 = s_cmp(&s, e, eps);
    const uint32_t sel = (f1 >> 3) ? eps : e;   /* (fcsel mi) */
    const uint32_t f2 = s_cmp(&s, d2, sel);
    if (!s.ok) return b->why = BOUNDS_CLASS, 0;
    for (int l = 0; l < 4; l++) b->v[4][l] = v4[l];
    b->v[5][0] = b->v[5][1] = d2, b->v[5][2] = b->v[5][3] = 0;
    b->v[3][0] = eps, b->v[3][1] = b->v[3][2] = b->v[3][3] = 0;
    if (f2 >> 3) {   /* (b.pl not taken: d2 < sel) the larger sphere, copied */
        const uint32_t f3 = s_cmp(&s, rA, rB);
        if (!s.ok) return b->why = BOUNDS_CLASS, 0;
        const int gt = !(f3 & 4) && ((f3 >> 3) == (f3 & 1));
        const uint64_t src = gt ? b->x1 : b->x2;
        uint64_t x9, x10, x8;
        memcpy(&x9, m + src + 0x18, 8), memcpy(&x10, m + src + 8, 8);
        memcpy(m + b->x0 + 8, &x10, 8), memcpy(m + b->x0 + 0x18, &x9, 8);
        memcpy(&x9, m + src, 8), memcpy(&x8, m + src + 0x10, 8);
        memcpy(m + b->x0 + 0x10, &x8, 8), memcpy(m + b->x0, &x9, 8);
        b->x8 = x8, b->x9 = x9, b->x10 = x10, b->path = 1, b->nzcv = f3;
        b->v[0][0] = rB, b->v[1][0] = rA, b->v[2][0] = sel;
        for (int k = 0; k < 3; k++) b->v[k][1] = b->v[k][2] = b->v[k][3] = 0;
        return b->why = BOUNDS_OK, 1;
    }
    const float df = __builtin_sqrtf(sf(d2));
    const uint32_t d = sb(df);
    s.ok &= (BIG(d) || ZERO(d2)) && FIN(d2) && !(d2 >> 31 && !ZERO(d2)) && (!s.fz || !SUBN(d2));
    const uint32_t inv = s_div(&s, 0x3f800000u, d);
    memcpy(&rB, m + b->x2 + 0x10, 4), memcpy(&rA, m + b->x1 + 0x10, 4);
    const uint32_t sum = s_add(&s, rA, rB), dd = s_mul(&s, d2, inv), R2 = s_add(&s, dd, sum), R = s_mul(&s, R2, 0x3f000000u);
    const uint32_t gap = s_sub(&s, R, rA), t = s_div(&s, gap, dd);
    uint32_t c1[4], out[4];
    memcpy(c1, m + b->x1, 16);
    for (int l = 0; l < 4; l++) out[l] = s_add(&s, c1[l], s_mul(&s, v4[l], t));
    if (!s.ok) return b->why = BOUNDS_CLASS, 0;
    memcpy(m + b->x0 + 0x10, &R, 4);
    memcpy(m + b->x0, out, 16);
    b->x8 = eps, b->path = 2, b->nzcv = 0x6u;   /* (fcmp s0, s0 of a number: equal) */
    for (int l = 0; l < 4; l++) b->v[0][l] = out[l], b->v[1][l] = c1[l];
    b->v[2][0] = R, b->v[2][1] = b->v[2][2] = b->v[2][3] = 0;
    b->v[3][0] = 0x3f000000u;
    return b->why = BOUNDS_OK, 1;
}
