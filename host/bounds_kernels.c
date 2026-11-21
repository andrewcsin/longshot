/* (longshot) Native versions of the game's model bounds routines, bit for bit. See bounds_kernels.h; the wiring and the
   switch are host/oot_bounds.c (HOS_NATIVE_BOUNDS).

   f_80ba37a0 (3,444 instructions), read from the game's code:
     x0 = the model M, x1 = the output box (six floats: min x, y, z, max x, y, z), w2 = flags (bit 0).
     The box is first set to (+FLT_MAX x3, -FLT_MAX x3). Then for each mesh i below the u16 [M+0x24]:
       idx    = u16 [[M+0x30] + 2i]
       shape  = the virtual slot 0x1f8 of M's class with idx; the game's own function there (0x835ba2e0) is inlined
                by the compiler as [[M+0x158] + 8 idx]; any other function is called (this kernel declines)
       w1     = u16 [shape+0x18]; the virtual slot 0x2f8 must be 0x835b6f90 (else the game calls it: declined)
       E      = [M+0x100] + 0x70 w1, S = [E]; P = [M+0xf8] (its first word is read, unused here)
       if (flags bit 0) and not ([S+4] bit 4): the per-vertex path (0x80ba4620, never sampled in play): declined
       box    = [S+0x38] + 0x18 * (u8 [S+0x5b] ? u16 [[S+0x18]+0x34] : 0)       (centre x, y, z, half x, y, z)
       if u8 [S+0x5a] == 0: one bone, u16 [S+0x54]: acc = the box under that bone's matrix (min, max)
       else: acc = (+FLT_MAX x3, -FLT_MAX x3), and for each j below u16 [S+0x58]: the box under the matrix of bone
             u16 [[S+0x20] + 2j]; each lane k: acc.min[k] = mn[k] if acc.min[k] > mn[k]; acc.max[k] = mn[k] if
             acc.max[k] < mn[k]; then the same with mx (FCMP and branches: b.gt / b.mi)
       a bone's matrix: 64 bytes (four columns of four floats) at [P+0x20] + 64 bone
       if u16 [M+0x2fc] bit 8: acc += (o0, o1, o2, o0, o1, o2), o = the floats at M+0x2d0 (scalar FADD)
       union: out.min[k] = acc.min[k] unless out.min[k] <= acc.min[k] (b.le); out.max[k] = acc.max[k] if out < acc
     The box under a matrix is f_80ba6d80 (c = centre, h = half extents, C0..C3 the columns, all four lanes):
       ctr = fma(C2, cz, fma(C1, cy, C0 * cx)) + C3     (FMUL, FMLA, FMLA: fused, FADD)
       ext = (|C0| * hx + |C1| * hy) + |C2| * hz         (FMUL, FADD)
       mn = ctr - ext, mx = ctr + ext
   It reads only (the stack frame aside); it writes the six words at x1 (after every mesh) and its own frame, the
   0x300 bytes below SP (dead after the return).

   When this gives the game's bits: under the lift's gate for native float (RECOMP_FPX_OPEN, checked by the caller:
   FPCR at its default but FZ, FPSR.IXC already set) and when every float operation of the call, every lane of the
   vectors included (their flags count), passes the lift's own FPX1 keep rule (a64_suyu.h): a product or a fused
   multiply-add is finite and larger in magnitude than FLT_MIN, or finite with a zero multiplicand; a sum is finite;
   under FZ no operand is subnormal and a sum is larger than FLT_MIN or zero. Then IEEE round-to-nearest gives the Arm
   result and Arm raises no flag but IXC (already set), and FCMP raises nothing (no NaN, no subnormal under FZ). Every
   call outside that is declined whole. FABS is a bit operation on both. The fused multiply-add is one hardware FMA
   (__FMA__, or AArch64), or binary64 (the product of two floats is exact there) with one rounding to binary32, which
   equals the fused result unless the binary64 value is a binary32 midpoint: then declined (the lift's own method).
   Memory: the kernel only reads; a read that overlaps the output box or the routine's frame is declined (the game
   would read what it wrote there); so is any access not wholly inside the guest window [0, b->end) (Longshot's
   window is 39 bits wide, A64_ADDR64: the heap starts at 64 GB). */
#include "bounds_kernels.h"
#include <float.h>
#include <string.h>

#if defined(__FAST_MATH__) || (defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0)
#error "bounds_kernels.c needs IEEE single-precision arithmetic (no -ffast-math, FLT_EVAL_METHOD 0)"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#if defined(__SSE2__) || defined(__x86_64__) || defined(_M_X64)
#define BOUNDS_SSE 1
#include <emmintrin.h>
#if defined(__FMA__)
#include <immintrin.h>
#endif
#else
#define BOUNDS_SSE 0
#endif
#if defined(__FMA__) || defined(__aarch64__)
#define BOUNDS_HW_FMA 1
#else
#define BOUNDS_HW_FMA 0
#endif

#if defined(__GNUC__) || defined(__clang__)
#define BI static inline __attribute__((always_inline))   /* (the helpers in the loop: an out-of-line call each costs more than its work) */
#else
#define BI static inline
#endif
#define FLT_MAX_BITS 0x7f7fffffu
#define FLT_NMAX_BITS 0xff7fffffu
#define FRAME 0x300u

BI float f_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
BI uint32_t u_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* ---- the FPX1 keep rule, one lane ------------------------------------------------------------------------------- */
#define ABS32(x) ((x) & 0x7fffffffu)
#define FIN32(t) ((ABS32(t)) < 0x7f800000u)
#define BIG32(t) ((uint32_t)(ABS32(t) - 0x00800001u) < 0x7effffffu)
#define ZERO32(x) (ABS32(x) == 0)
#define SUBN32(x) ((uint32_t)(((uint32_t)(x) << 1) - 1u) < 0x00ffffffu)
BI int ok_mul(uint32_t t, uint32_t a, uint32_t b, int fz) {
    return (BIG32(t) || ((ZERO32(a) || ZERO32(b)) && FIN32(t))) && (!fz || (!SUBN32(a) && !SUBN32(b)));
}
BI int ok_fma(uint32_t t, uint32_t a, uint32_t b, uint32_t z, int fz) {
    return ok_mul(t, a, b, fz) && (!fz || !SUBN32(z));
}
BI int ok_add(uint32_t t, uint32_t a, uint32_t b, int fz) {
    return FIN32(t) && (!fz || (!SUBN32(a) && !SUBN32(b) && (BIG32(t) || ZERO32(t))));
}

/* a fused multiply-add a * b + z, one rounding; 0 when it cannot be proven here (binary64 midpoint) */
BI int fma1(float a, float b, float z, float *r) {
#if BOUNDS_HW_FMA
    *r = __builtin_fmaf(a, b, z);
    return 1;
#else
    const double s = (double)a * (double)b + (double)z;
    uint64_t d;
    memcpy(&d, &s, 8);
    *r = (float)s;   /* (written on a decline too: the callers read it before they look at the answer) */
    return (d & UINT64_C(0x1fffffff)) != UINT64_C(0x10000000);   /* (a64_suyu.h RECOMP_FPX_MIDPOINT: 0, declined) */
#endif
}

/* ---- f_80ba6d80's box under a matrix: plain C ----------------------------------------------------------------- */
int bounds_box_xf_scalar(const uint8_t *box24, const uint8_t *mat64, int fz, uint32_t mn[4], uint32_t mx[4]) {
    uint32_t bx[6], m[16];
    memcpy(bx, box24, 24), memcpy(m, mat64, 64);
    int ok = 1;
    for (int l = 0; l < 4; l++) {
        const uint32_t c0 = m[l], c1 = m[4 + l], c2 = m[8 + l], c3 = m[12 + l];
        const uint32_t p = u_of(f_of(c0) * f_of(bx[0]));
        ok &= ok_mul(p, c0, bx[0], fz);
        float r;
        ok &= fma1(f_of(c1), f_of(bx[1]), f_of(p), &r);
        const uint32_t s1 = u_of(r);
        ok &= ok_fma(s1, c1, bx[1], p, fz);
        ok &= fma1(f_of(c2), f_of(bx[2]), f_of(s1), &r);
        const uint32_t s2 = u_of(r);
        ok &= ok_fma(s2, c2, bx[2], s1, fz);
        const uint32_t ctr = u_of(f_of(s2) + f_of(c3));
        ok &= ok_add(ctr, s2, c3, fz);
        const uint32_t a0 = ABS32(c0), a1 = ABS32(c1), a2 = ABS32(c2);
        const uint32_t e0 = u_of(f_of(a0) * f_of(bx[3])), e1 = u_of(f_of(a1) * f_of(bx[4]));
        ok &= ok_mul(e0, a0, bx[3], fz) & ok_mul(e1, a1, bx[4], fz);
        const uint32_t e01 = u_of(f_of(e0) + f_of(e1));
        ok &= ok_add(e01, e0, e1, fz);
        const uint32_t e2 = u_of(f_of(a2) * f_of(bx[5]));
        ok &= ok_mul(e2, a2, bx[5], fz);
        const uint32_t ext = u_of(f_of(e01) + f_of(e2));
        ok &= ok_add(ext, e01, e2, fz);
        mn[l] = u_of(f_of(ctr) - f_of(ext));
        mx[l] = u_of(f_of(ctr) + f_of(ext));
        ok &= ok_add(mn[l], ctr, ext ^ 0x80000000u, fz) & ok_add(mx[l], ctr, ext, fz);
    }
    return ok;
}

/* ---- the same on SSE2 (+ FMA3 when the build targets it) ------------------------------------------------------- */
#if BOUNDS_SSE
BI __m128i v_abs(__m128i a) { return _mm_and_si128(a, _mm_set1_epi32(0x7fffffff)); }
BI __m128i v_fin(__m128i a) { return _mm_cmpgt_epi32(_mm_set1_epi32(0x7f800000), v_abs(a)); }
BI __m128i v_big(__m128i a) {
    const __m128i x = v_abs(a);
    return _mm_and_si128(_mm_cmpgt_epi32(x, _mm_set1_epi32(0x00800000)), _mm_cmpgt_epi32(_mm_set1_epi32(0x7f800000), x));
}
BI __m128i v_zero(__m128i a) { return _mm_cmpeq_epi32(v_abs(a), _mm_setzero_si128()); }
BI __m128i v_subn(__m128i a) {
    const __m128i x = v_abs(a);
    return _mm_and_si128(_mm_cmpgt_epi32(x, _mm_setzero_si128()), _mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), x));
}
/* the lanes that fail (all ones) */
BI __m128i v_bad_mul(__m128 t, __m128 a, __m128 b, int fz) {
    const __m128i ti = _mm_castps_si128(t), ai = _mm_castps_si128(a), bi = _mm_castps_si128(b);
    __m128i ok = _mm_or_si128(v_big(ti), _mm_and_si128(_mm_or_si128(v_zero(ai), v_zero(bi)), v_fin(ti)));
    if (fz) ok = _mm_andnot_si128(_mm_or_si128(v_subn(ai), v_subn(bi)), ok);
    return _mm_andnot_si128(ok, _mm_set1_epi32(-1));
}
BI __m128i v_bad_fma(__m128 t, __m128 a, __m128 b, __m128 z, int fz) {
    __m128i bad = v_bad_mul(t, a, b, fz);
    if (fz) bad = _mm_or_si128(bad, v_subn(_mm_castps_si128(z)));
    return bad;
}
BI __m128i v_bad_add(__m128 t, __m128 a, __m128 b, int fz) {
    const __m128i ti = _mm_castps_si128(t);
    __m128i ok = v_fin(ti);
    if (fz) {
        const __m128i in = _mm_or_si128(v_subn(_mm_castps_si128(a)), v_subn(_mm_castps_si128(b)));
        ok = _mm_and_si128(_mm_andnot_si128(in, ok), _mm_or_si128(v_big(ti), v_zero(ti)));
    }
    return _mm_andnot_si128(ok, _mm_set1_epi32(-1));
}
BI __m128 v_fma(__m128 a, __m128 b, __m128 z, __m128i *bad) {
#if defined(__FMA__)
    (void)bad;
    return _mm_fmadd_ps(a, b, z);
#else
    float fa[4], fb[4], fz_[4], r[4];
    _mm_storeu_ps(fa, a), _mm_storeu_ps(fb, b), _mm_storeu_ps(fz_, z);
    int ok = 1;
    for (int l = 0; l < 4; l++) ok &= fma1(fa[l], fb[l], fz_[l], &r[l]);
    if (!ok) *bad = _mm_set1_epi32(-1);
    return _mm_loadu_ps(r);
#endif
}

BI __m128i box_xf_sse(const uint8_t *box24, const uint8_t *mat64, int fz,
                                                                __m128 *mn, __m128 *mx) {
    const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u));
    const __m128 c0 = _mm_loadu_ps((const float *)(const void *)mat64), c1 = _mm_loadu_ps((const float *)(const void *)(mat64 + 16));
    const __m128 c2 = _mm_loadu_ps((const float *)(const void *)(mat64 + 32)), c3 = _mm_loadu_ps((const float *)(const void *)(mat64 + 48));
    float bf[6];
    memcpy(bf, box24, 24);
    const __m128 cx = _mm_set1_ps(bf[0]), cy = _mm_set1_ps(bf[1]), cz = _mm_set1_ps(bf[2]);
    const __m128 hx = _mm_set1_ps(bf[3]), hy = _mm_set1_ps(bf[4]), hz = _mm_set1_ps(bf[5]);
    __m128i bad = _mm_setzero_si128();
    const __m128 p = _mm_mul_ps(c0, cx);
    bad = _mm_or_si128(bad, v_bad_mul(p, c0, cx, fz));
    const __m128 s1 = v_fma(c1, cy, p, &bad);
    bad = _mm_or_si128(bad, v_bad_fma(s1, c1, cy, p, fz));
    const __m128 s2 = v_fma(c2, cz, s1, &bad);
    bad = _mm_or_si128(bad, v_bad_fma(s2, c2, cz, s1, fz));
    const __m128 ctr = _mm_add_ps(s2, c3);
    bad = _mm_or_si128(bad, v_bad_add(ctr, s2, c3, fz));
    const __m128 a0 = _mm_andnot_ps(sign, c0), a1 = _mm_andnot_ps(sign, c1), a2 = _mm_andnot_ps(sign, c2);
    const __m128 e0 = _mm_mul_ps(a0, hx), e1 = _mm_mul_ps(a1, hy);
    bad = _mm_or_si128(bad, _mm_or_si128(v_bad_mul(e0, a0, hx, fz), v_bad_mul(e1, a1, hy, fz)));
    const __m128 e01 = _mm_add_ps(e0, e1);
    bad = _mm_or_si128(bad, v_bad_add(e01, e0, e1, fz));
    const __m128 e2 = _mm_mul_ps(a2, hz);
    bad = _mm_or_si128(bad, v_bad_mul(e2, a2, hz, fz));
    const __m128 ext = _mm_add_ps(e01, e2);
    bad = _mm_or_si128(bad, v_bad_add(ext, e01, e2, fz));
    *mn = _mm_sub_ps(ctr, ext);
    *mx = _mm_add_ps(ctr, ext);
    bad = _mm_or_si128(bad, _mm_or_si128(v_bad_add(*mn, ctr, ext, fz), v_bad_add(*mx, ctr, ext, fz)));
    return bad;
}

int bounds_box_xf(const uint8_t *box24, const uint8_t *mat64, int fz, uint32_t mn[4], uint32_t mx[4]) {
    __m128 a, b;
    const __m128i bad = box_xf_sse(box24, mat64, fz, &a, &b);
    _mm_storeu_si128((__m128i *)(void *)mn, _mm_castps_si128(a));
    _mm_storeu_si128((__m128i *)(void *)mx, _mm_castps_si128(b));
    return _mm_movemask_epi8(bad) == 0;
}
#else
int bounds_box_xf(const uint8_t *box24, const uint8_t *mat64, int fz, uint32_t mn[4], uint32_t mx[4]) {
    return bounds_box_xf_scalar(box24, mat64, fz, mn, mx);
}
#endif

/* ---- f_80ba37a0 ------------------------------------------------------------------------------------------------- */
typedef struct Walk {
    uint8_t *mem;
    uint64_t out, lo;   /* the output box; the frame's lowest address (frame = [lo, lo + FRAME)) */
    uint64_t end;       /* the guest window's end */
    int why;
} Walk;

/* host pointer of n guest bytes at a that the routine reads, or NULL (w->why set) */
BI const uint8_t *rd(Walk *w, uint64_t a, uint64_t n) {
    if (n > w->end || a > w->end - n) return w->why = BOUNDS_RANGE, (const uint8_t *)0;
    if ((a < w->out + 24 && w->out < a + n) || (a < w->lo + FRAME && w->lo < a + n)) return w->why = BOUNDS_ALIAS, (const uint8_t *)0;
    return w->mem + a;
}
#define RD(var, a, n) const uint8_t *var = rd(&w, (a), (n)); if (!var) goto declined
BI uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
BI uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
BI uint32_t ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

#define SLOT_SHAPE 0x835ba2e0u   /* the game's function in virtual slot 0x1f8 (inlined by the game's compiler) */
#define SLOT_BOX 0x835b6f90u     /* the game's function in virtual slot 0x2f8 (its other path calls it) */

BI int model_box(BoundsBox *b, int vec) {
    Walk w;
    (void)vec;   /* (no SSE: the plain C path alone) */
    w.mem = b->mem, w.out = b->out, w.end = b->end, w.why = BOUNDS_OK;
    b->meshes = b->bones = 0;
    const int fz = b->fz;
    if (b->sp < FRAME || b->sp > b->end || b->end < 24 || b->out > b->end - 24) return b->why = BOUNDS_RANGE, 0;
    w.lo = b->sp - FRAME;
    if (b->out < w.lo + FRAME && w.lo < b->out + 24) return b->why = BOUNDS_ALIAS, 0;
    uint64_t x0 = b->model;
    float out[6] = {f_of(FLT_MAX_BITS), f_of(FLT_MAX_BITS), f_of(FLT_MAX_BITS), f_of(FLT_NMAX_BITS), f_of(FLT_NMAX_BITS),
                    f_of(FLT_NMAX_BITS)};
    {
        const uint64_t M = b->model;
        RD(mh, M, 0x300);   /* (every field of M the routine reads: 0x0 .. 0x2fe) */
        const uint32_t n = ld16(mh + 0x24);
        if (n) {
            const uint64_t vt = ld64(mh);
            RD(slots, vt + 0x1f8, 0x108);
            if (ld64(slots) != SLOT_SHAPE || ld64(slots + 0x100) != SLOT_BOX) {
                w.why = BOUNDS_VIRT;
                goto declined;
            }
            RD(idx, ld64(mh + 0x30), 2 * (uint64_t)n);
            const uint64_t P = ld64(mh + 0xf8), tbl = ld64(mh + 0x158), ebase = ld64(mh + 0x100);
            RD(pp, P, 0x28);
            const uint64_t pal = ld64(pp + 0x20);
            const int offs = (ld16(mh + 0x2fc) >> 8) & 1;
            const float o0 = f_of(ld32(mh + 0x2d0)), o1 = f_of(ld32(mh + 0x2d4)), o2 = f_of(ld32(mh + 0x2d8));
            for (uint32_t i = 0; i < n; i++) {
                RD(tp, tbl + 8 * (uint64_t)ld16(idx + 2 * i), 8);
                x0 = ld64(tp);   /* (ldr x0, [x9, x1, lsl #3]) */
                RD(sh, ld64(tp) + 0x18, 2);
                RD(ep, ebase + 0x70 * (uint64_t)ld16(sh), 8);
                const uint64_t S = ld64(ep);
                RD(sp_, S, 0x5c);
                if ((b->flags & 1) && !(ld32(sp_ + 4) & 0x10)) {
                    w.why = BOUNDS_VERTEX;
                    goto declined;
                }
                uint64_t sel = 0;
                if (sp_[0x5b]) {
                    RD(q, ld64(sp_ + 0x18) + 0x34, 2);
                    sel = ld16(q);
                }
                RD(box, ld64(sp_ + 0x38) + 0x18 * sel, 24);
                float acc[6];
                if (!sp_[0x5a]) {
                    RD(mat, pal + 64 * (uint64_t)ld16(sp_ + 0x54), 64);
                    uint32_t mn[4], mx[4];
                    int ok;
#if BOUNDS_SSE
                    if (vec) {
                        __m128 a, c;
                        ok = _mm_movemask_epi8(box_xf_sse(box, mat, fz, &a, &c)) == 0;
                        _mm_storeu_si128((__m128i *)(void *)mn, _mm_castps_si128(a));
                        _mm_storeu_si128((__m128i *)(void *)mx, _mm_castps_si128(c));
                    } else
#endif
                        ok = bounds_box_xf_scalar(box, mat, fz, mn, mx);
                    if (!ok) {
                        w.why = BOUNDS_CLASS;
                        goto declined;
                    }
                    b->bones++;
                    x0 = b->sp - FRAME + 0x180;   /* (add x0, sp, #0x180 before the BL) */
                    for (int k = 0; k < 3; k++) acc[k] = f_of(mn[k]), acc[3 + k] = f_of(mx[k]);
                } else {
                    for (int k = 0; k < 3; k++) acc[k] = f_of(FLT_MAX_BITS), acc[3 + k] = f_of(FLT_NMAX_BITS);
                    const uint32_t cnt = ld16(sp_ + 0x58);
                    if (cnt) {
                        RD(bi, ld64(sp_ + 0x20), 2 * (uint64_t)cnt);
#if BOUNDS_SSE
                        if (vec) {
                            __m128 lo = _mm_set1_ps(f_of(FLT_MAX_BITS)), hi = _mm_set1_ps(f_of(FLT_NMAX_BITS));
                            __m128i bad = _mm_setzero_si128();
                            for (uint32_t j = 0; j < cnt; j++) {
                                RD(mat, pal + 64 * (uint64_t)ld16(bi + 2 * j), 64);
                                __m128 mn, mx;
                                bad = _mm_or_si128(bad, box_xf_sse(box, mat, fz, &mn, &mx));
                                /* lo = mn where lo > mn (else lo), hi = mn where hi < mn; then with mx */
                                __m128 t = _mm_cmpgt_ps(lo, mn);
                                lo = _mm_or_ps(_mm_and_ps(t, mn), _mm_andnot_ps(t, lo));
                                t = _mm_cmplt_ps(hi, mn);
                                hi = _mm_or_ps(_mm_and_ps(t, mn), _mm_andnot_ps(t, hi));
                                t = _mm_cmpgt_ps(lo, mx);
                                lo = _mm_or_ps(_mm_and_ps(t, mx), _mm_andnot_ps(t, lo));
                                t = _mm_cmplt_ps(hi, mx);
                                hi = _mm_or_ps(_mm_and_ps(t, mx), _mm_andnot_ps(t, hi));
                            }
                            if (_mm_movemask_epi8(bad)) {
                                w.why = BOUNDS_CLASS;
                                goto declined;
                            }
                            float l4[4], h4[4];
                            _mm_storeu_ps(l4, lo), _mm_storeu_ps(h4, hi);
                            for (int k = 0; k < 3; k++) acc[k] = l4[k], acc[3 + k] = h4[k];
                        } else
#endif
                        {
                            for (uint32_t j = 0; j < cnt; j++) {
                                RD(mat, pal + 64 * (uint64_t)ld16(bi + 2 * j), 64);
                                uint32_t mn[4], mx[4];
                                if (!bounds_box_xf_scalar(box, mat, fz, mn, mx)) {
                                    w.why = BOUNDS_CLASS;
                                    goto declined;
                                }
                                for (int k = 0; k < 3; k++) {
                                    if (acc[k] > f_of(mn[k])) acc[k] = f_of(mn[k]);
                                    if (acc[3 + k] < f_of(mn[k])) acc[3 + k] = f_of(mn[k]);
                                    if (acc[k] > f_of(mx[k])) acc[k] = f_of(mx[k]);
                                    if (acc[3 + k] < f_of(mx[k])) acc[3 + k] = f_of(mx[k]);
                                }
                            }
                        }
                        b->bones += cnt;
                        x0 = b->sp - FRAME + 0x180;
                    }
                }
                if (offs) {
                    const float o[3] = {o0, o1, o2};
                    for (int k = 0; k < 6; k++) {
                        const float s = acc[k] + o[k % 3];
                        if (!ok_add(u_of(s), u_of(acc[k]), u_of(o[k % 3]), fz)) {
                            w.why = BOUNDS_CLASS;
                            goto declined;
                        }
                        acc[k] = s;
                    }
                }
                for (int k = 0; k < 3; k++) {
                    if (!(out[k] <= acc[k])) out[k] = acc[k];   /* b.le */
                    if (out[3 + k] < acc[3 + k]) out[3 + k] = acc[3 + k];   /* b.pl */
                }
                b->meshes++;
            }
        }
    }
    for (int k = 0; k < 6; k++) b->box[k] = u_of(out[k]);
    b->x0 = x0;
    b->why = BOUNDS_OK;
    return 1;
declined:
    b->why = w.why;
    return 0;
}

int bounds_model_box_80ba37a0(BoundsBox *b) { return model_box(b, 1); }
int bounds_model_box_80ba37a0_scalar(BoundsBox *b) { return model_box(b, 0); }
