/* Native Havok AI collision avoidance routines, bit-exact against the game's (host/oot_crowd.c answers the lifted
   routines with them).

   How exactness is kept. The code is the game's instruction sequence, statement for statement (addresses in the
   comments), every lane the game computes included (the lanes it throws away too, since they raise flags), on SSE2
   vectors with IEEE binary32, round to nearest, no flush to zero. On values that are not subnormal, IEEE gives the Arm
   result of every operation used here (FADD, FSUB, FMUL, FDIV, FSQRT, FABD, the compares, UCVTF of a byte), infinities
   and NaN included, and raises the same exceptions: invalid (IOC / IE), division by zero (DZC / ZE), overflow (OFC / OE),
   inexact (IXC / PE). The differences left, and how each is kept out:
     - a subnormal operand (Arm's FZ flushes it and sets IDC; x86 sets DE) or a tiny result (UFC / UE): the call is
       declined when MXCSR shows DE or UE at the end; an exact subnormal result raises neither, so the stored bytes are
       checked too (no stored lane may be subnormal), and every other subnormal result is an operand later (DE);
     - the NaN a NaN-producing operation makes (Arm 0x7fc00000, x86 0xffc00000): it can only reach memory through a
       store, so no stored lane may be a NaN; elsewhere it is only compared (the same answer on both) or masked away;
     - FMAX (Arm's signed-zero rule, NaN handling, x86 MAXPS raising IE on a quiet NaN): written out; a NaN operand
       declines the call;
     - FCMP (quiet on Arm): done on the bits; a NaN or subnormal operand declines the call.
     - tininess (Arm detects it before rounding, x86 after) and FZ (Arm flushes subnormal operands and sets IDC; x86's
       DE can be hidden by a NaN in the same lane): a call is declined when a product or quotient is nonzero and below
       2^-100, or under FZ a float it reads is; then no operand anywhere is subnormal (see tiny()).
   The float environment is set for the call (MXCSR 0x1f80) and put back, and the file is compiled with FENV_ACCESS on,
   so the compiler keeps every float operation and its order. The hook's gate (RECOMP_FPX_OPEN: FPCR 0 or FZ alone, FPSR.IXC
   already set) is the caller's. The game's stores are made into the CrowdOut buffers; nothing is written to guest
   memory here. Without SSE2 every call is declined. */
#include "crowd_kernels.h"

#include <string.h>

#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#define CROWD_VECTOR 1
#include <emmintrin.h>
#include <xmmintrin.h>
#pragma STDC FENV_ACCESS ON
#endif

#ifdef CROWD_VECTOR
typedef __m128 V;

static inline uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline V ld16(const uint8_t *p) { return _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)p)); }
static inline V ld8(const uint8_t *p) { return _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p)); }   /* ldr d */
static inline V ld1r2d(const uint8_t *p) { __m128i a = _mm_loadl_epi64((const __m128i *)p); return _mm_castsi128_ps(_mm_unpacklo_epi64(a, a)); }
static inline void st16(uint8_t *p, V v) { _mm_storeu_si128((__m128i *)p, _mm_castps_si128(v)); }
static inline V Z(void) { return _mm_setzero_ps(); }
static inline V dupi(uint32_t b) { return _mm_castsi128_ps(_mm_set1_epi32((int)b)); }
static inline V lo(V a) { return _mm_castsi128_ps(_mm_and_si128(_mm_castps_si128(a), _mm_set_epi32(0, 0, -1, -1))); }
static inline uint32_t lane0(V v) { return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v)); }

/* 4S */
/* FMUL and FDIV note a nonzero result below 2^-100 in magnitude. With every product and quotient zero or at least 2^-100
   (and, under FZ, every float read too), every sum and difference is zero or at least 2^-123 and every square root
   larger still: no operand anywhere is subnormal and no result is tiny, so neither FZ, nor tininess (Arm detects it
   before rounding, x86 after), nor IDC can make a difference. A call that breaks this is declined. */
static inline __m128i tiny(V r) {
    const __m128i a = _mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7fffffff));
    return _mm_and_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x0d800000), a), _mm_cmpgt_epi32(a, _mm_setzero_si128()));
}
static inline V mulc(V a, V b, __m128i *mn) { const V r = _mm_mul_ps(a, b); *mn = _mm_or_si128(*mn, tiny(r)); return r; }
static inline V divc(V a, V b, __m128i *mn) { const V r = _mm_div_ps(a, b); *mn = _mm_or_si128(*mn, tiny(r)); return r; }
#define MUL(a, b) mulc((a), (b), &mn)
#define ADD(a, b) _mm_add_ps((a), (b))
#define SUB(a, b) _mm_sub_ps((a), (b))
#define DIV(a, b) divc((a), (b), &mn)
#define SQRT(a) _mm_sqrt_ps(a)
#define AND(a, b) _mm_and_ps((a), (b))
/* The ordered compares signal on a quiet NaN (Arm FCMGT / FCMLT / FCMLE raise IOC; x86 LT_OS / LE_OS raise IE). The
   compiler's own _mm_cmplt_ps may become a quiet LT_OQ (it does with AVX), so these are written out. */
static inline V cmp_os(V a, V b, int le) {   /* a < b (LT_OS) or a <= b (LE_OS) */
    V r;
#ifdef __AVX__
    if (le) __asm__ volatile("vcmpps $2, %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
    else __asm__ volatile("vcmpps $1, %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
#else
    r = a;
    if (le) __asm__ volatile("cmpps $2, %1, %0" : "+x"(r) : "x"(b));
    else __asm__ volatile("cmpps $1, %1, %0" : "+x"(r) : "x"(b));
#endif
    return r;
}
#define CMGT(a, b) cmp_os((b), (a), 0)                 /* FCMGT a, b: b < a */
#define CMGT0(a) cmp_os(_mm_setzero_ps(), (a), 0)
#define CMLT0(a) cmp_os((a), _mm_setzero_ps(), 0)      /* FCMLT #0 */
#define CMLE0(a) cmp_os((a), _mm_setzero_ps(), 1)      /* FCMLE #0 */
#define FCMEQ0(a) _mm_cmpeq_ps((a), _mm_setzero_ps())  /* FCMEQ #0: quiet (EQ_OQ) */
static inline V cmeq_i0(V a) { return _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_castps_si128(a), _mm_setzero_si128())); }
static inline V bic(V a, V m) { return _mm_andnot_ps(m, a); }                                   /* a & ~m */
static inline V bsl(V m, V t, V f) { return _mm_or_ps(_mm_and_ps(m, t), _mm_andnot_ps(m, f)); }   /* BSL m, t, f */
static inline V bit(V d, V n, V m) { return _mm_or_ps(_mm_andnot_ps(m, d), _mm_and_ps(m, n)); }  /* BIT d, n, m */
static inline V bif(V d, V n, V m) { return _mm_or_ps(_mm_and_ps(m, d), _mm_andnot_ps(m, n)); }  /* BIF d, n, m */
static inline V fneg(V a) { return _mm_xor_ps(a, dupi(0x80000000u)); }
static inline V movlh(V d, V n) { return _mm_movelh_ps(d, n); }                                 /* mov d.d[1], n.d[0] */
/* 2S: lanes 0 and 1, the upper half written zero (the upper lanes computed here are 0 op 0: no flag) */
#define MUL2(a, b) mulc(lo(a), lo(b), &mn)
static inline V add2(V a, V b) { return _mm_add_ps(lo(a), lo(b)); }
static inline V sub2(V a, V b) { return _mm_sub_ps(lo(a), lo(b)); }
#define DIV2(a, b) lo(divc(lo(a), _mm_or_ps(lo(b), _mm_setr_ps(0.0f, 0.0f, 1.0f, 1.0f)), &mn))
static inline V sqrt2(V a) { return _mm_sqrt_ps(lo(a)); }
static inline V cmgt2(V a, V b) { return lo(CMGT(lo(a), lo(b))); }
static inline V cmlt02(V a) { return lo(CMLT0(lo(a))); }
static inline V abs2(V a) { return _mm_and_ps(a, dupi(0x7fffffffu)); }
static inline V mvn8b(V a) { return lo(_mm_xor_ps(a, dupi(0xffffffffu))); }
static inline V fneg2(V a) { return lo(fneg(a)); }
/* dup vD.2s, vN.s[k] */
#define DUP2(v, k) lo(_mm_shuffle_ps((v), (v), _MM_SHUFFLE(k, k, k, k)))
/* faddp vD.2s, vN.2s, vN.2s: n0 + n1 in both lanes */
static inline V faddp2(V v) { V l = lo(v); return _mm_add_ps(l, _mm_shuffle_ps(l, l, _MM_SHUFFLE(3, 2, 0, 1))); }
/* ext v.16b, v.16b, v.16b, #8 */
static inline V swaph(V v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 3, 2)); }
/* mov v.s[3], w.s[0] */
static inline V ins3(V v, V w) { V t = _mm_shuffle_ps(v, w, _MM_SHUFFLE(0, 0, 2, 2)); return _mm_shuffle_ps(v, t, _MM_SHUFFLE(2, 0, 1, 0)); }
/* zip1 16b / zip1 8h / zip2 8h / ucvtf: the 8 bytes as two float vectors (bytes 0-3, bytes 4-7) */
static inline void dec8(const uint8_t *p, V *b03, V *b47) {
    const __m128i z = _mm_setzero_si128();
    const __m128i h = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)p), z);
    *b03 = _mm_cvtepi32_ps(_mm_unpacklo_epi16(h, z));
    *b47 = _mm_cvtepi32_ps(_mm_unpackhi_epi16(h, z));
}

/* FMAX 4S with Arm's rules; a NaN operand marks the call for decline */
static inline V fmax4(V a, V b, int *bad) {
    const __m128i ea = _mm_and_si128(_mm_castps_si128(a), _mm_set1_epi32(0x7fffffff));
    const __m128i eb = _mm_and_si128(_mm_castps_si128(b), _mm_set1_epi32(0x7fffffff));
    const __m128i inf = _mm_set1_epi32(0x7f800000);
    if (_mm_movemask_epi8(_mm_or_si128(_mm_cmpgt_epi32(ea, inf), _mm_cmpgt_epi32(eb, inf)))) *bad = 1;
    const __m128i zz = _mm_and_si128(_mm_cmpeq_epi32(ea, _mm_setzero_si128()), _mm_cmpeq_epi32(eb, _mm_setzero_si128()));
    const V r = _mm_max_ps(a, b);
    return bsl(_mm_castsi128_ps(zz), _mm_and_ps(a, b), r);   /* (two zeros: +0 unless both are -0) */
}

/* FCMP sA, sB on the bits: NZCV, or -1 when an operand is a NaN or subnormal */
static int fcmp(uint32_t a, uint32_t b) {
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    if (ma > 0x7f800000u || mb > 0x7f800000u) return -1;
    if ((ma && ma < 0x00800000u) || (mb && mb < 0x00800000u)) return -1;
    if (!ma && !mb) return 0x6;
    const int64_t ka = (a >> 31) ? -(int64_t)ma : (int64_t)ma, kb = (b >> 31) ? -(int64_t)mb : (int64_t)mb;
    return ka == kb ? 0x6 : ka < kb ? 0x8 : 0x2;
}

static inline unsigned int csr_get(void) { unsigned int v; __asm__ volatile("stmxcsr %0" : "=m"(v) : : "memory"); return v; }
static inline void csr_set(unsigned int v) { __asm__ volatile("ldmxcsr %0" : : "m"(v) : "memory"); }

static inline int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/* a nonzero float below 2^-100 in magnitude (a subnormal among them) among n (integer compares only) */
static int has_tiny(const uint8_t *p, size_t n) {
    __m128i t = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i a = _mm_and_si128(_mm_loadu_si128((const __m128i *)(p + 4 * i)), _mm_set1_epi32(0x7fffffff));
        t = _mm_or_si128(t, _mm_and_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x0d800000), a), _mm_cmpgt_epi32(a, _mm_setzero_si128())));
    }
    for (; i < n; i++) {
        uint32_t w;
        memcpy(&w, p + 4 * i, 4);
        const uint32_t m = w & 0x7fffffffu;
        if (m && m < 0x0d800000u) return 1;
    }
    return _mm_movemask_epi8(t) != 0;
}

/* no stored lane NaN or subnormal (integer compares only) */
static int out_ok(const uint8_t *p, size_t n) {
    __m128i t = _mm_setzero_si128();
    for (size_t i = 0; i < n; i += 16) {
        const __m128i a = _mm_and_si128(_mm_loadu_si128((const __m128i *)(p + i)), _mm_set1_epi32(0x7fffffff));
        t = _mm_or_si128(t, _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000)));
        t = _mm_or_si128(t, _mm_and_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), a), _mm_cmpgt_epi32(a, _mm_setzero_si128())));
    }
    return _mm_movemask_epi8(t) == 0;
}
#endif

int crowd_capsule_820e2520(const uint64_t x[7], uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why) {
#ifndef CROWD_VECTOR
    (void)x, (void)sp, (void)fz, (void)range, (void)o;
    *why = CROWD_NO_SSE;
    return 0;
#else
    /* ---- every guest range the routine can read; the frame it writes at entry, [sp - 0x90, sp), must not be one ---- */
    const uint64_t frame = sp - 0x90;
    const uint8_t *s5 = (const uint8_t *)range(x[5], 0x60), *p6 = (const uint8_t *)range(x[6], 8),
                  *psp = (const uint8_t *)range(sp, 8), *pT = (const uint8_t *)range(0x84ca4680ull, 8);
    if (!s5 || !p6 || !psp || !pT) return *why = CROWD_RANGE, 0;
    const uint64_t tb = rd64(p6), ac = rd64(psp), T = rd64(pT), b0 = rd64(s5) + 8;
    const uint8_t *p0 = (const uint8_t *)range(x[0], 16), *p1 = (const uint8_t *)range(x[1], 16),
                  *p2 = (const uint8_t *)range(x[2], 16), *p3 = (const uint8_t *)range(x[3], 8),
                  *tbl = (const uint8_t *)range(tb, 512), *bytes = (const uint8_t *)range(b0, 256),
                  *t40 = (const uint8_t *)range(T + 0x40, 0x30), *t1e0 = (const uint8_t *)range(T + 0x1e0, 8);
    if (!p0 || !p1 || !p2 || !p3 || !tbl || !bytes || !t40 || !t1e0) return *why = CROWD_RANGE, 0;
    {
        const uint64_t r[][2] = {{x[5], 0x60}, {x[6], 8}, {sp, 8}, {0x84ca4680ull, 8}, {x[0], 16}, {x[1], 16},
                                 {x[2], 16}, {x[3], 8}, {x[4], 8}, {tb, 512}, {b0, 256}, {T + 0x40, 0x30},
                                 {T + 0x1e0, 8}, {ac, 16}};
        for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++)
            if (overlaps(frame, 0x90, r[i][0], r[i][1])) return *why = CROWD_ALIAS, 0;
        if (overlaps(tb, 512, b0, 256)) return *why = CROWD_ALIAS, 0;   /* (the loops read bytes while they store) */
    }
    const uint8_t *t60 = t40 + 0x20;
    o->table_at = tb, o->acc_at = ac, o->table_w = 0, o->acc_w = 0, o->fpsr_or = 0;

    /* 820e2530: the 0x60 bytes at x5 to the frame: [sp+0x20] q7 / [sp+0x30] q6 (the plane's axes), [sp+0x40] / [sp+0x50]
       the first candidates, [sp+0x60] d0 */
    const V X = ld16(s5 + 0x10), Y = ld16(s5 + 0x20), S40 = ld16(s5 + 0x30), S50 = ld16(s5 + 0x40);
    V v0 = ld8(s5 + 0x50);
    int nz = fcmp(lane0(v0), 0);                               /* 820e2548 fcmp s0, #0.0 */
    if (nz < 0) return *why = CROWD_FCMP, 0;
    if (nz & 4) {                                                /* b.eq 820e2be8: returns 0, nothing written */
        o->w0 = 0, o->nzcv = (uint32_t)nz, o->path = 1;
        return *why = CROWD_OK, 1;
    }
    const unsigned int csr = csr_get();
    csr_set(0x1f80);
    int bad = 0;
    __m128i mn = _mm_setzero_si128();
    /* (under FZ no float read may be tiny either: see tiny()) */
    if (fz && (has_tiny(p0, 4) || has_tiny(p1, 4) || has_tiny(p2, 4) || has_tiny(p3, 2) || has_tiny(s5 + 0x10, 18) ||
               has_tiny(t40, 12) || has_tiny(t1e0, 2) || has_tiny(tbl, 128))) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
    V v1, v2, v3, v4, v5, v6, v7, v16, v17, v18, v19, v20, v21, v22, v23, v24, v25, v26, v27, v28;
    uint8_t *out = o->table;
    v20 = ld16(p1);                                              /* 820e256c */
    v21 = ld16(p2);
    v1 = SUB(v21, v20);
    v17 = ld8(p3);
    v7 = X, v6 = Y;
    v2 = MUL(v7, v1);
    v1 = MUL(v6, v1);
    v3 = DUP2(v2, 2);
    v2 = faddp2(v2);
    v22 = add2(v2, v3);
    v2 = DUP2(v1, 2);
    v1 = faddp2(v1);
    v24 = add2(v1, v2);
    v1 = MUL2(v22, v22);
    v2 = MUL2(v24, v24);
    v1 = add2(v1, v2);
    nz = fcmp(lane0(v1), 0);                                     /* 820e25b4 */
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    if (nz & 4) { csr_set(csr); return *why = CROWD_POINT, 0; }   /* 820e2bf8: f_820e1ae0 (a point): lifted */
    v23 = ld16(p0);                                              /* 820e25bc */
    const uint32_t w11 = lane0(v1);
    v2 = SUB(v23, v20);
    v5 = ld16(t60);
    v3 = MUL(v7, v2);
    v4 = DUP2(v3, 2);
    v3 = faddp2(v3);
    v2 = MUL(v2, v6);
    v3 = add2(v3, v4);
    v4 = DUP2(v2, 2);
    v2 = faddp2(v2);
    v4 = add2(v2, v4);
    if (!(w11 & 0x7f800000u)) {
        v26 = Z();                                               /* 820e2c2c */
    } else {
        v1 = sqrt2(v1);                                          /* 820e2600 */
        v26 = DIV2(v5, v1);
    }
    v18 = MUL2(v22, v26);                                        /* 820e2608 */
    v19 = MUL2(v24, v26);
    v16 = MUL2(v17, v17);
    v1 = S40, v2 = S50;
    v27 = MUL2(v4, v18);
    v28 = MUL2(v3, v19);
    v25 = sub2(v27, v28);
    v27 = abs2(sub2(v27, v28));                                  /* fabd */
    v27 = cmgt2(v17, v27);
    v27 = mvn8b(v27);
    int ret = 0, path;
    if (lane0(v27) & 1) {
        /* ---- outside the capsule's slab ---- */
        nz = fcmp(lane0(v25), 0);                                /* 820e2638 */
        if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
        if (nz & 8) { path = 0; goto done; }                     /* b.mi: returns 0 */
        v0 = DIV2(v5, v0);                                       /* 820e2640 */
        v6 = v22, v7 = v24;
        v20 = _mm_castsi128_ps(_mm_cvtsi32_si128(0x38d1b717));
        v6 = movlh(v6, v22), v7 = movlh(v7, v24);
        nz = fcmp(lane0(v17), lane0(v20));                       /* 820e2664 */
        if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
        if (!(nz & 8)) {
            /* ---- 820e29b8: a capsule of radius >= 1e-4 ---- */
            path = 3;
            v19 = MUL2(v17, v19);
            v17 = MUL2(v17, v18);
            v18 = ld16(t40);
            v22 = Z();
            v20 = ld1r2d(t1e0);
            v19 = add2(v3, v19);
            v17 = sub2(v4, v17);
            v3 = movlh(v3, v3), v4 = movlh(v4, v4), v16 = movlh(v16, v16), v0 = movlh(v0, v0);
            v21 = dupi(0x7f800000u);
            v19 = movlh(v19, v19), v17 = movlh(v17, v17);
            for (int i = 0; i < 32; i++) {
                v23 = MUL(v6, v2);
                v24 = MUL(v7, v1);
                v25 = MUL(v19, v2);
                v26 = MUL(v17, v1);
                v27 = MUL(v6, v1);
                v23 = SUB(v23, v24);
                const V v29 = AND(v23, v21);
                v24 = DIV(v5, v23);
                v28 = MUL(v7, v2);
                v25 = SUB(v25, v26);
                v26 = cmeq_i0(v29);
                v27 = ADD(v28, v27);
                v24 = bic(v24, v26);
                v23 = FCMEQ0(v23);
                v24 = MUL(v25, v24);
                v25 = CMLT0(v27);
                v23 = AND(v23, v25);
                v26 = CMGT(v5, v24);
                v23 = AND(v5, v23);
                v27 = MUL(v2, v2);
                v24 = bif(v24, v5, v26);
                v26 = MUL(v1, v1);
                v23 = fmax4(v23, v24, &bad);
                v24 = MUL(v6, v23);
                v23 = MUL(v7, v23);
                v24 = SUB(v3, v24);
                v23 = SUB(v4, v23);
                v25 = MUL(v24, v24);
                v1 = MUL(v1, v24);
                v2 = MUL(v2, v23);
                v23 = MUL(v23, v23);
                v24 = SUB(v25, v16);
                v25 = ADD(v27, v26);
                v26 = AND(v25, v21);
                v1 = ADD(v1, v2);
                v27 = fneg(v1);
                v2 = ADD(v23, v24);
                v26 = cmeq_i0(v26);
                v23 = MUL(v1, v1);
                v2 = MUL(v25, v2);
                v25 = DIV(v5, v25);
                v25 = bic(v25, v26);
                v2 = SUB(v23, v2);
                V lo4, hi4;
                v24 = CMGT0(v2);
                v2 = AND(v2, v24);
                v2 = SQRT(v2);
                v26 = ld16(tbl + 16 * i);
                v2 = SUB(v27, v2);
                v2 = MUL(v25, v2);
                dec8(bytes + 8 * i, &lo4, &hi4);
                v27 = MUL(v0, v2);
                v2 = CMLT0(v1);
                v24 = AND(v2, v24);
                v28 = CMGT(v26, v27);
                v23 = MUL(v20, hi4);
                v1 = MUL(v20, lo4);
                v2 = ADD(v18, v23);
                v23 = AND(v24, v28);
                v1 = ADD(v18, v1);
                v23 = bsl(v23, v27, v26);
                st16(out + 16 * i, v23);
            }
            o->table_w = 1;
            goto done;
        }
        /* ---- 820e266c: a thin capsule (radius < 1e-4), a segment ---- */
        path = 2;
        v16 = MUL2(v3, v24);
        v17 = MUL2(v4, v22);
        v3 = movlh(v3, v3);
        v16 = sub2(v16, v17);
        v4 = movlh(v4, v4);
        v0 = MUL2(v16, v0);
        v16 = ld16(t40);
        v17 = ld1r2d(t1e0);
        v18 = dupi(0x7f800000u);
        v0 = movlh(v0, v0);
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v21 = MUL(v6, v2);
            v22 = MUL(v7, v1);
            v2 = MUL(v3, v2);
            v1 = MUL(v4, v1);
            v20 = ld16(tbl + 16 * i);
            v21 = SUB(v21, v22);
            v1 = SUB(v2, v1);
            v22 = DIV(v5, v21);
            v21 = AND(v21, v18);
            v21 = cmeq_i0(v21);
            v2 = bic(v22, v21);
            v1 = MUL(v1, v2);
            v2 = MUL(v0, v2);
            v21 = CMGT0(v1);
            v1 = CMGT(v5, v1);
            v1 = AND(v1, v21);
            v21 = CMGT0(v2);
            v22 = CMGT(v20, v2);
            v21 = AND(v21, v22);
            v1 = AND(v1, v21);
            v1 = bsl(v1, v2, v20);
            st16(out + 16 * i, v1);
            dec8(bytes + 8 * i, &lo4, &hi4);
            v1 = MUL(v17, lo4);
            v2 = MUL(v17, hi4);
            v1 = ADD(v16, v1);
            v2 = ADD(v16, v2);
        }
        o->table_w = 1;
        goto done;
    }
    /* ---- 820e2740: inside the slab ---- */
    v5 = DIV2(v5, v26);
    v3 = MUL2(v3, v18);
    v4 = MUL2(v4, v19);
    v4 = add2(v3, v4);
    v3 = cmlt02(v4);
    v22 = cmgt2(v4, v5);
    v5 = sub2(v5, v4);
    v4 = lo(AND(v3, v4));
    v4 = lo(bit(v4, v5, v22));
    v5 = MUL2(v25, v25);
    v4 = MUL2(v4, v4);
    v4 = add2(v5, v4);
    v4 = cmgt2(v16, v4);
    v4 = mvn8b(v4);
    if (!(lane0(v4) & 1)) {
        /* ---- 820e28fc: inside the capsule beside the segment: pushed out, and every candidate scored ---- */
        path = 4;
        const uint8_t *p4 = (const uint8_t *)range(x[4], 8), *pa = (const uint8_t *)range(ac, 16);
        if (!p4 || !pa) { csr_set(csr); return *why = CROWD_RANGE, 0; }
        if (overlaps(ac, 16, tb, 512) || overlaps(ac, 16, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }
        if (fz && (has_tiny(p4, 2) || has_tiny(pa, 4))) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
        V v18d = movlh(v18, v18);
        v3 = sub2(v17, v25);
        V v19d = movlh(v19, v19);
        v5 = ld8(p4);
        v3 = MUL2(v3, v5);
        v5 = ld16(pa);
        v0 = ld1r2d(t1e0);
        v4 = MUL(v6, v18d);
        v6 = MUL(v7, v19d);
        v3 = movlh(v3, v3);
        v4 = SUB(v4, v6);
        v3 = MUL(v4, v3);
        v4 = ADD(v5, v3);
        v3 = ld16(t40);
        st16(o->acc, v4);
        o->acc_w = 1;
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v2 = MUL(v18d, v2);
            v1 = MUL(v19d, v1);
            v16 = ld16(tbl + 16 * i);
            v7 = SUB(v2, v1);
            dec8(bytes + 8 * i, &lo4, &hi4);
            v1 = MUL(v0, lo4);
            v2 = MUL(v0, hi4);
            v5 = CMLE0(v7);
            v1 = ADD(v3, v1);
            v2 = ADD(v3, v2);
            v5 = bsl(v5, v0, v16);
            st16(out + 16 * i, v5);
        }
        o->table_w = 1;
        ret = 1;
        goto done;
    }
    nz = fcmp(lane0(v25), 0);                                    /* 820e2780 */
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    if (nz & 8) { path = 0; goto done; }
    v3 = movlh(v3, v3);                                          /* 820e2788: towards the nearer end */
    v0 = movlh(v0, v0);
    v3 = bsl(v3, v20, v21);
    v20 = MUL(v1, v0);
    v3 = ins3(v3, v17);
    v5 = swaph(v3);
    v17 = SUB(v23, v3);
    v5 = MUL2(v5, v5);
    v3 = MUL(v7, v17);
    v5 = DUP2(v5, 1);
    v18 = MUL(v17, v17);
    v4 = DUP2(v3, 2);
    v3 = faddp2(v3);
    v3 = add2(v3, v4);
    v4 = MUL(v6, v17);
    v16 = DUP2(v4, 2);
    v4 = faddp2(v4);
    v4 = add2(v4, v16);
    v16 = DUP2(v18, 2);
    v18 = faddp2(v18);
    v18 = add2(v18, v16);
    v16 = Z();
    v7 = MUL(v7, v16);
    v5 = sub2(v18, v5);
    v6 = MUL(v6, v16);
    v19 = DUP2(v7, 2);
    v7 = faddp2(v7);
    nz = fcmp(lane0(v5), 0);                                     /* 820e27f4 */
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    v1 = add2(v19, v7);
    v19 = faddp2(v6);
    v7 = MUL(v2, v0);
    v2 = DUP2(v6, 2);
    v2 = add2(v2, v19);
    v1 = movlh(v1, v1);
    v2 = movlh(v2, v2);
    v6 = SUB(v20, v1);
    v7 = SUB(v7, v2);
    if (!(nz & 8)) {
        /* ---- 820e2b20: outside the end's sphere ---- */
        path = 5;
        v3 = movlh(v3, v3), v4 = movlh(v4, v4), v5 = movlh(v5, v5);
        v17 = ld16(t40);
        v18 = ld1r2d(t1e0);
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v19 = MUL(v6, v6);
            v20 = MUL(v7, v7);
            v6 = MUL(v3, v6);
            v7 = MUL(v4, v7);
            v22 = ld16(tbl + 16 * i);
            v19 = ADD(v19, v20);
            v6 = ADD(v6, v7);
            v21 = fneg(v6);
            v7 = MUL(v6, v6);
            v20 = MUL(v5, v19);
            v23 = CMLT0(v6);
            v7 = SUB(v7, v20);
            v20 = CMGT0(v7);
            v7 = AND(v7, v20);
            v20 = AND(v23, v20);
            v7 = SQRT(v7);
            v7 = SUB(v21, v7);
            v19 = DIV(v7, v19);
            dec8(bytes + 8 * i, &lo4, &hi4);
            v21 = MUL(v18, lo4);
            v7 = MUL(v18, hi4);
            v6 = ADD(v17, v21);
            v7 = ADD(v17, v7);
            v6 = MUL(v0, v6);
            v7 = MUL(v0, v7);
            v21 = CMGT(v22, v19);
            v20 = AND(v20, v21);
            v6 = SUB(v6, v1);
            v7 = SUB(v7, v2);
            v19 = bif(v19, v22, v20);
            st16(out + 16 * i, v19);
        }
        o->table_w = 1;
        goto done;
    }
    /* ---- 820e2820: inside the end's sphere: pushed out, and every candidate scored ---- */
    path = 6;
    {
        const uint8_t *p4 = (const uint8_t *)range(x[4], 8), *pa = (const uint8_t *)range(ac, 16);
        if (!p4 || !pa) { csr_set(csr); return *why = CROWD_RANGE, 0; }
        if (overlaps(ac, 16, tb, 512) || overlaps(ac, 16, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }
        if (fz && (has_tiny(p4, 2) || has_tiny(pa, 4))) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
        if (!(lane0(v18) & 0x7f800000u)) {
            v17 = MUL(v17, v16);                                 /* 820e2c34 (v16 is zero) */
        } else {
            v16 = sqrt2(v18);
            v16 = movlh(v16, v16);
            v17 = DIV(v17, v16);
        }
        v5 = fneg2(v5);                                          /* 820e2838 */
        v18 = ld8(p4);
        v16 = ld1r2d(t1e0);
        v3 = movlh(v3, v3);
        v5 = sqrt2(v5);
        v4 = movlh(v4, v4);
        v5 = MUL2(v5, v18);
        v5 = movlh(v5, v5);
        v5 = MUL(v17, v5);
        v17 = ld16(pa);
        v17 = ADD(v17, v5);
        v5 = ld16(t40);
        st16(o->acc, v17);
        o->acc_w = 1;
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v6 = MUL(v3, v6);
            v7 = MUL(v4, v7);
            v21 = ld16(tbl + 16 * i);
            v20 = ADD(v6, v7);
            dec8(bytes + 8 * i, &lo4, &hi4);
            v19 = MUL(v16, lo4);
            v18 = MUL(v16, hi4);
            v19 = ADD(v5, v19);
            v18 = ADD(v5, v18);
            v6 = MUL(v0, v19);
            v7 = MUL(v0, v18);
            v18 = CMLE0(v20);
            v6 = SUB(v6, v1);
            v7 = SUB(v7, v2);
            v18 = bsl(v18, v16, v21);
            st16(out + 16 * i, v18);
        }
        o->table_w = 1;
        ret = 1;
    }
done:;
    const unsigned int fl = csr_get() & 0x3fu;
    csr_set(csr);
    if (bad || (fl & 0x12u) || _mm_movemask_epi8(mn))   /* DE or UE, a NaN into FMAX, a tiny product or quotient */
        return *why = CROWD_FLAGS, 0;
    if ((o->table_w && !out_ok(o->table, 512)) || (o->acc_w && !out_ok(o->acc, 16))) return *why = CROWD_OUT, 0;
    o->fpsr_or = (fl & 1u) | (fl >> 1 & 2u) | (fl >> 1 & 4u) | (fl >> 1 & 16u);   /* IE IOC, ZE DZC, OE OFC, PE IXC */
    o->w0 = (uint32_t)ret;
    o->nzcv = path == 0 ? 0x8u : 0x6u;   /* (b.mi out of an FCMP: N; every loop ends on cmp x11, #0x20: Z C) */
    o->path = path;
    return *why = CROWD_OK, 1;
#endif
}
