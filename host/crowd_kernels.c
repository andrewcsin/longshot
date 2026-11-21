/* Native Havok AI collision avoidance routines, bit-exact against the game's (host/oot_crowd.c answers the lifted
   routines with them).

   What they compute: an agent's time to impact against capsule obstacles (f_820e2520), its time to collision with each
   neighbour (f_820e1d60), and the loop that scores the candidate velocities and keeps the best (f_820e3140's loop).

   How exactness is kept. Identical bits need the float operations done in the order the game does them, so that order is
   kept, every lane the game computes included (the lanes it throws away too, since they raise flags), on SSE2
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
static inline uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline V ld16(const uint8_t *p) { return _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)p)); }
static inline V ld8(const uint8_t *p) { return _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p)); }   /* 8 bytes */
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
/* lane k into both lanes */
#define DUP2(v, k) lo(_mm_shuffle_ps((v), (v), _MM_SHUFFLE(k, k, k, k)))
/* pairwise add: n0 + n1 in both lanes */
static inline V faddp2(V v) { V l = lo(v); return _mm_add_ps(l, _mm_shuffle_ps(l, l, _MM_SHUFFLE(3, 2, 0, 1))); }
/* ext v.16b, v.16b, v.16b, #8 */
static inline V swaph(V v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 3, 2)); }
/* mov v.s[3], w.s[0] */
static inline V ins3(V v, V w) { V t = _mm_shuffle_ps(v, w, _MM_SHUFFLE(0, 0, 2, 2)); return _mm_shuffle_ps(v, t, _MM_SHUFFLE(2, 0, 1, 0)); }
/* ext v.16b, v.16b, v.16b, #4: {v1, v2, v3, v0} */
static inline V rot1(V v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)); }
/* lane k into all four lanes */
#define DUP4(v, k) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(k, k, k, k))
/* mov v.s[1], wzr */
static inline V zero1(V v) { return _mm_castsi128_ps(_mm_and_si128(_mm_castps_si128(v), _mm_set_epi32(-1, -1, 0, -1))); }
#define CMGE0(a) cmp_os(_mm_setzero_ps(), (a), 1)      /* FCMGE #0: 0 <= a (LE_OS) */
/* 8 unsigned bytes widened and converted to two float vectors (bytes 0-3, bytes 4-7) */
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

/* Arm's float compare, done on the bits: NZCV, or -1 when an operand is a NaN or subnormal */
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

/* A guest range the routine reads, asked for on the path where the routine reads it and not before, so that the host
   path never touches memory the routine would leave alone (a pointer cell behind an early return, say). Its host
   pointer, or NULL with *why when it is not wholly in mapped guest memory (CROWD_RANGE) or overlaps the stack bytes the
   routine writes before it reads there, [f, f + fn) (CROWD_ALIAS: the host path does not write them). Asking reads
   nothing. */
static const uint8_t *need(CrowdRange range, uint64_t a, uint64_t n, uint64_t f, uint64_t fn, int *why) {
    const uint8_t *p = (const uint8_t *)range(a, n);
    if (!p) return *why = CROWD_RANGE, (const uint8_t *)0;
    if (overlaps(f, fn, a, n)) return *why = CROWD_ALIAS, (const uint8_t *)0;
    return p;
}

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
    /* Guest memory is asked for (need) and read on the path where the routine reads it, in the routine's own order of
       first use: the 0x60-byte block at x5 on every call; the capsule and the stack argument once s0 is not zero; the
       character, the constants and the score table's address once the capsule is not a point; the score table, the
       candidates' bytes and two constant rows in the scoring loops; the pair at x4 and the accumulator where the
       character is inside. The frame the routine writes at entry, [sp - 0x90, sp), may not be any of them.
       (Under FZ no float read may be tiny either, see tiny(): each range is checked when it is first read.) */
    const uint64_t frame = sp - 0x90;
    int w = 0;
    const uint8_t *s5 = need(range, x[5], 0x60, frame, 0x90, &w);
    if (!s5) return *why = w, 0;
    o->table_at = 0, o->acc_at = 0, o->table_w = 0, o->acc_w = 0, o->fpsr_or = 0, o->pen_w = 0, o->clear_v89 = 0;

    /* the fifth argument's 0x60 bytes: the candidates' bytes' address, the plane's two axes, the first two
       candidates, then a pair of floats */
    const uint64_t b0 = rd64(s5) + 8;
    const V X = ld16(s5 + 0x10), Y = ld16(s5 + 0x20), S40 = ld16(s5 + 0x30), S50 = ld16(s5 + 0x40);
    V v0 = ld8(s5 + 0x50);
    int nz = fcmp(lane0(v0), 0);
    if (nz < 0) return *why = CROWD_FCMP, 0;
    if (nz & 4) {                                                /* zero: returns 0, nothing more read or written */
        o->w0 = 0, o->nzcv = (uint32_t)nz, o->path = 1;
        return *why = CROWD_OK, 1;
    }
    /* the capsule's two ends and its radius pair, and the stack argument (the accumulator's address) */
    const uint8_t *p1 = need(range, x[1], 16, frame, 0x90, &w), *p2 = need(range, x[2], 16, frame, 0x90, &w),
                  *p3 = need(range, x[3], 8, frame, 0x90, &w), *psp = need(range, sp, 8, frame, 0x90, &w);
    if (!p1 || !p2 || !p3 || !psp) return *why = w, 0;
    if (fz && (has_tiny(p1, 4) || has_tiny(p2, 4) || has_tiny(p3, 2) || has_tiny(s5 + 0x10, 18))) return *why = CROWD_FLAGS, 0;
    const uint64_t ac = rd64(psp);
    o->acc_at = ac;
    const unsigned int csr = csr_get();
    csr_set(0x1f80);
    int bad = 0;
    __m128i mn = _mm_setzero_si128();
    const uint8_t *tbl = 0, *bytes = 0, *t40 = 0, *t1e0 = 0;
    uint64_t tb = 0, T = 0;
    /* the scoring loops' inputs: the score table (32 x 16 bytes) and the candidates' bytes (32 x 8), which the loops
       read while they store, so they may not overlap, and the constants' rows at +0x40 (16 bytes) and +0x1e0 (8) */
#define LOOP_INPUTS()                                                                                                    \
    do {                                                                                                                 \
        tbl = need(range, tb, 512, frame, 0x90, &w), bytes = need(range, b0, 256, frame, 0x90, &w);                      \
        t40 = need(range, T + 0x40, 16, frame, 0x90, &w), t1e0 = need(range, T + 0x1e0, 8, frame, 0x90, &w);             \
        if (!tbl || !bytes || !t40 || !t1e0) { csr_set(csr); return *why = w, 0; }                                     \
        if (overlaps(tb, 512, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }                                \
        if (fz && (has_tiny(t40, 4) || has_tiny(t1e0, 2) || has_tiny(tbl, 128))) {                                    \
            csr_set(csr);                                                                                                \
            return *why = CROWD_FLAGS, 0;                                                                                \
        }                                                                                                                \
    } while (0)
    /* the push-out's inputs, where the character is inside: the pair at x4 and the 16-byte accumulator, which may not
       overlap the score table or the bytes */
#define INSIDE_INPUTS(p4, pa)                                                                                            \
    const uint8_t *p4 = need(range, x[4], 8, frame, 0x90, &w), *pa = need(range, ac, 16, frame, 0x90, &w);             \
    if (!p4 || !pa) { csr_set(csr); return *why = w, 0; }                                                              \
    if (overlaps(ac, 16, tb, 512) || overlaps(ac, 16, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }        \
    if (fz && (has_tiny(p4, 2) || has_tiny(pa, 4))) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
    V v1, v2, v3, v4, v5, v6, v7, v16, v17, v18, v19, v20, v21, v22, v23, v24, v25, v26, v27, v28;
    uint8_t *out = o->table;
    v20 = ld16(p1);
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
    nz = fcmp(lane0(v1), 0);
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    if (nz & 4) { csr_set(csr); return *why = CROWD_POINT, 0; }   /* a point: left to the lifted f_820e1ae0 */
    /* not a point: the character's position, the constants (their address is a pointer in the image), their row at
       +0x60, and the score table's address (the cell at x6) */
    const uint8_t *p0 = need(range, x[0], 16, frame, 0x90, &w), *pT = need(range, 0x84ca4680ull, 8, frame, 0x90, &w);
    if (!p0 || !pT) { csr_set(csr); return *why = w, 0; }
    T = rd64(pT);
    const uint8_t *t60 = need(range, T + 0x60, 16, frame, 0x90, &w), *p6 = need(range, x[6], 8, frame, 0x90, &w);
    if (!t60 || !p6) { csr_set(csr); return *why = w, 0; }
    if (fz && (has_tiny(p0, 4) || has_tiny(t60, 4))) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
    tb = rd64(p6);
    o->table_at = tb;
    v23 = ld16(p0);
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
        v26 = Z();
    } else {
        v1 = sqrt2(v1);
        v26 = DIV2(v5, v1);
    }
    v18 = MUL2(v22, v26);
    v19 = MUL2(v24, v26);
    v16 = MUL2(v17, v17);
    v1 = S40, v2 = S50;
    v27 = MUL2(v4, v18);
    v28 = MUL2(v3, v19);
    v25 = sub2(v27, v28);
    v27 = abs2(sub2(v27, v28));                                  /* absolute difference */
    v27 = cmgt2(v17, v27);
    v27 = mvn8b(v27);
    int ret = 0, path;
    if (lane0(v27) & 1) {
        /* ---- outside the capsule's slab ---- */
        nz = fcmp(lane0(v25), 0);
        if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
        if (nz & 8) { path = 0; goto done; }                     /* b.mi: returns 0 */
        v0 = DIV2(v5, v0);
        v6 = v22, v7 = v24;
        v20 = _mm_castsi128_ps(_mm_cvtsi32_si128(0x38d1b717));
        v6 = movlh(v6, v22), v7 = movlh(v7, v24);
        nz = fcmp(lane0(v17), lane0(v20));
        if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
        if (!(nz & 8)) {
            /* ---- a capsule of radius >= 1e-4 ---- */
            path = 3;
            LOOP_INPUTS();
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
        /* ---- a thin capsule (radius < 1e-4), a segment ---- */
        path = 2;
        LOOP_INPUTS();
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
    /* ---- inside the slab ---- */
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
        /* ---- inside the capsule beside the segment: pushed out, and every candidate scored ---- */
        path = 4;
        LOOP_INPUTS();
        INSIDE_INPUTS(p4, pa)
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
    nz = fcmp(lane0(v25), 0);
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    if (nz & 8) { path = 0; goto done; }
    v3 = movlh(v3, v3);                                          /* towards the nearer end */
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
    nz = fcmp(lane0(v5), 0);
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
        /* ---- outside the end's sphere ---- */
        path = 5;
        LOOP_INPUTS();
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
    /* ---- inside the end's sphere: pushed out, and every candidate scored ---- */
    path = 6;
    {
        LOOP_INPUTS();
        INSIDE_INPUTS(p4, pa)
        if (!(lane0(v18) & 0x7f800000u)) {
            v17 = MUL(v17, v16);                                 /* (v16 is zero) */
        } else {
            v16 = sqrt2(v18);
            v16 = movlh(v16, v16);
            v17 = DIV(v17, v16);
        }
        v5 = fneg2(v5);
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
    o->nzcv = path == 0 ? 0x8u : 0x6u;   /* (the flags left behind: N on the early way out, Z and C after a loop) */
    o->path = path;
    return *why = CROWD_OK, 1;
#undef LOOP_INPUTS
#undef INSIDE_INPUTS
#endif
}

int crowd_agent_820e1d60(const uint64_t x[8], uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why) {
#ifndef CROWD_VECTOR
    (void)x, (void)sp, (void)fz, (void)range, (void)o;
    *why = CROWD_NO_SSE;
    return 0;
#else
    /* Guest memory is asked for (need) and read on the path where the routine reads it: the neighbour's weight on
       every call; the two characters' blocks and the plane's normal once the weight is not zero; the constants' row
       at +0x60 once the scale is not zero; the candidate block and the score table's address after that; the penalty
       table and three more constant rows when the two are apart; the stack argument (the accumulator), the pair at x5
       and two constants by address when they overlap. The 16 bytes the routine writes below SP, [sp - 0x10, sp), may
       not be any of them. (Under FZ no float read may be tiny either, see tiny(): each range is checked when it is
       first read.) */
    const uint64_t frame = sp - 0x10;
    int e = 0;
    const uint8_t *pw = need(range, x[1] + 0xd8, 4, frame, 0x10, &e);
    if (!pw) return *why = e, 0;
    o->table_at = 0, o->acc_at = 0, o->pen_at = 0, o->table_w = 0, o->acc_w = 0, o->pen_w = 0, o->fpsr_or = 0, o->clear_v89 = 0;
    uint32_t w;
    memcpy(&w, pw, 4);
    V v0 = _mm_castsi128_ps(_mm_cvtsi32_si128((int)w));
    int nz = fcmp(w, 0);
    if (nz < 0) return *why = CROWD_FCMP, 0;
    if (nz & 4) {                                                /* the neighbour's weight is 0: returns 0 */
        o->w0 = 0, o->nzcv = (uint32_t)nz, o->path = 1;
        return *why = CROWD_OK, 1;
    }
    /* the two characters' blocks (positions, velocities, radius, weight, priority) and the plane's normal */
    const uint8_t *a0 = need(range, x[0] + 0x30, 0xb0, frame, 0x10, &e), *a1 = need(range, x[1] + 0x30, 0xb0, frame, 0x10, &e),
                  *pup = need(range, x[2], 16, frame, 0x10, &e);
    if (!a0 || !a1 || !pup) return *why = e, 0;
    if (fz && (has_tiny(a0, 12) || has_tiny(a0 + 0x70, 1) || has_tiny(a1, 12) || has_tiny(a1 + 0x70, 1) ||
               has_tiny(a1 + 0xa8, 1) || has_tiny(pup, 4)))
        return *why = CROWD_FLAGS, 0;
    uint64_t T = 0, tb = 0, b0 = 0;
    const uint8_t *t60 = 0, *s3 = 0;
    /* the constants (their address is a pointer in the image) and their row at +0x60 */
#define ROW60()                                                                                                      \
    do {                                                                                                             \
        const uint8_t *pT = need(range, 0x84ca4680ull, 8, frame, 0x10, &e);                                          \
        if (!pT) { csr_set(csr); return *why = e, 0; }                                                               \
        T = rd64(pT);                                                                                                \
        t60 = need(range, T + 0x60, 16, frame, 0x10, &e);                                                            \
        if (!t60) { csr_set(csr); return *why = e, 0; }                                                              \
        if (fz && has_tiny(t60, 4)) { csr_set(csr); return *why = CROWD_FLAGS, 0; }                                  \
    } while (0)
    /* the score table (32 x 16 bytes) and the candidates' bytes (32 x 8), which the loops read while they store */
#define TABLE_BYTES(tbl, bytes)                                                                                      \
    const uint8_t *tbl = need(range, tb, 512, frame, 0x10, &e), *bytes = need(range, b0, 256, frame, 0x10, &e);      \
    if (!tbl || !bytes) { csr_set(csr); return *why = e, 0; }                                                        \
    if (overlaps(tb, 512, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }                                  \
    if (fz && has_tiny(tbl, 128)) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
    const unsigned int csr = csr_get();
    csr_set(0x1f80);
    int bad = 0, ret = 0, path;
    __m128i mn = _mm_setzero_si128();
    V v1, v2, v3, v4, v5, v6, v7, v8, v9, v16, v17, v18, v19, v20, v21, v22, v23, v24, v25, v26, v27, v28, v29, v30, v31;
    uint8_t *out = o->table;
    int32_t w8, w9;
    v1 = ld16(pup);
    v16 = _mm_castsi128_ps(_mm_cvtsi32_si128((int)rd32(a1 + 0x70)));
    memcpy(&w8, a0 + 0xac, 4), memcpy(&w9, a1 + 0xac, 4);
    v6 = ld16(a0), v2 = ld16(a0 + 0x10);
    v3 = MUL(v1, v2);
    v4 = DUP2(v3, 2);
    v3 = faddp2(v3);
    v3 = add2(v3, v4);
    v3 = movlh(v3, v3);
    v3 = MUL(v1, v3);
    v7 = SUB(v2, v3);
    v2 = ld16(a0 + 0x20);
    v3 = ld16(a1 + 0x20);
    v2 = SUB(v2, v3);
    v17 = ld16(a1), v3 = ld16(a1 + 0x10);
    v3 = SUB(v3, v2);
    v2 = MUL(v1, v3);
    v4 = DUP2(v2, 2);
    v2 = faddp2(v2);
    v4 = add2(v2, v4);
    v4 = movlh(v4, v4);
    v2 = _mm_castsi128_ps(_mm_cvtsi32_si128((int)rd32(a0 + 0x70)));
    v4 = MUL(v1, v4);
    v5 = SUB(v3, v4);
    if (w8 < w9) {
        v3 = Z();
        ROW60();
        v0 = ld16(t60);
        v4 = lo(v0);                                             /* fmov d4, d0 */
    } else {
        v3 = MUL(v7, v7);
        v4 = DUP2(v3, 2);
        v3 = faddp2(v3);
        v4 = add2(v4, v3);
        v3 = MUL(v5, v5);
        v18 = DUP2(v3, 2);
        v3 = faddp2(v3);
        v3 = add2(v18, v3);
        v18 = cmgt2(v4, v3);
        v4 = sqrt2(v4);
        v18 = mvn8b(v18);
        const uint32_t m8 = lane0(v18);
        v18 = _mm_setr_ps(1.0f, 1.0f, 0.0f, 0.0f);
        v19 = (m8 & 1) ? _mm_castsi128_ps(_mm_set_epi32(0, 0, -1, -1)) : Z();
        v4 = lo(bit(v4, v18, v19));
        v4 = MUL2(v4, DUP2(v0, 0));
        nz = fcmp(lane0(v4), 0);
        if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
        if (nz & 4) { path = 1; goto done; }                     /* returns 0 */
        v3 = sqrt2(v3);
        v19 = DUP2(v0, 0);
        v20 = (m8 & 1) ? _mm_castsi128_ps(_mm_set_epi32(0, 0, -1, -1)) : Z();
        ROW60();
        v0 = ld16(t60);
        v19 = sub2(v0, v19);
        v3 = lo(bit(v3, v18, v20));
        v3 = MUL2(v19, v3);
        v3 = add2(v3, v4);
        v4 = DIV2(v3, v4);
        v3 = DIV2(v0, v4);
    }
    /* the candidate block (as f_820e2520's fifth argument: the bytes' address, the plane's axes, the first candidates,
       a pair of floats) and the score table's address (the cell at x6) */
    s3 = need(range, x[3], 0x58, frame, 0x10, &e);
    const uint8_t *p6 = need(range, x[6], 8, frame, 0x10, &e);
    if (!s3 || !p6) { csr_set(csr); return *why = e, 0; }
    if (fz && has_tiny(s3 + 0x10, 18)) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
    b0 = rd64(s3) + 8, tb = rd64(p6);
    o->table_at = tb;
    v6 = SUB(v6, v17);
    V v22d = ld8(s3 + 0x50);
    v22 = v22d;
    v26 = v4;
    v19 = Z();
    const uint32_t t0b = lane0(v22);
    v17 = MUL(v1, v6);
    v23 = Z();
    v26 = movlh(v26, v4);
    v18 = DUP2(v17, 2);
    v17 = faddp2(v17);
    v17 = add2(v17, v18);
    v17 = movlh(v17, v17);
    v17 = MUL(v1, v17);
    v6 = SUB(v6, v17);
    v17 = MUL(v6, v6);
    v18 = DUP2(v17, 2);
    v17 = faddp2(v17);
    v27 = add2(v17, v18);
    v17 = _mm_add_ss(_mm_move_ss(Z(), v2), _mm_move_ss(Z(), v16));
    v18 = SUB(v7, v5);
    v2 = mulc(_mm_move_ss(Z(), v17), _mm_move_ss(Z(), v17), &mn);
    v2 = DUP2(v2, 0);
    v2 = sub2(v27, v2);
    if (t0b & 0x7f800000u) v23 = DIV2(v0, v22);
    v16 = MUL(v18, v18);
    v21 = DUP2(v16, 2);
    v16 = faddp2(v16);
    v24 = MUL(v6, v18);
    v20 = MUL(v7, v26);
    v16 = add2(v21, v16);
    v21 = DUP2(v24, 2);
    v24 = faddp2(v24);
    v21 = add2(v21, v24);
    if (lane0(v21) & 0x7f800000u) {
        const uint8_t *p4 = need(range, x[4], 8, frame, 0x10, &e);
        if (!p4) { csr_set(csr); return *why = e, 0; }
        if (fz && has_tiny(p4, 2)) { csr_set(csr); return *why = CROWD_FLAGS, 0; }
        v19 = ld8(p4);
        v19 = MUL2(v16, v19);
        v19 = DIV2(v19, v21);
    }
    v7 = SUB(v7, v20);
    if (!(lane0(v16) & 0x7f800000u)) {
        v16 = Z();
        v25 = MUL(v18, v16);
    } else {
        v16 = sqrt2(v16);
        v16 = movlh(v16, v16);
        v25 = DIV(v18, v16);
    }
    o->clear_v89 = 1;   /* two callee-saved float registers saved and restored */
    v16 = movlh(v22, v22);
    v24 = SUB(v7, v5);
    v5 = ld16(s3 + 0x10), v7 = ld16(s3 + 0x20);
    v21 = ld16(s3 + 0x30), v20 = ld16(s3 + 0x40);
    nz = fcmp(lane0(v2), 0);
    if (nz < 0) { csr_set(csr); return *why = CROWD_FCMP, 0; }
    if (!(nz & 4) && (nz & 2)) {
        /* ---- apart: time to collision and a penalty per candidate ---- */
        path = 7;
        TABLE_BYTES(tbl, bytes)
        /* the constants' rows at +0x40, +0x1e0, +0x250 and +0x2a0, and the penalty table (the cell at x7), which may
           not overlap the score table or the bytes */
        const uint8_t *t40 = need(range, T + 0x40, 16, frame, 0x10, &e), *t1e0 = need(range, T + 0x1e0, 8, frame, 0x10, &e),
                      *t250 = need(range, T + 0x250, 16, frame, 0x10, &e), *t2a0 = need(range, T + 0x2a0, 8, frame, 0x10, &e),
                      *p7 = need(range, x[7], 8, frame, 0x10, &e);
        if (!t40 || !t1e0 || !t250 || !t2a0 || !p7) { csr_set(csr); return *why = e, 0; }
        const uint64_t pt = rd64(p7);
        const uint8_t *pen = need(range, pt, 512, frame, 0x10, &e);
        if (!pen) { csr_set(csr); return *why = e, 0; }
        if (overlaps(pt, 512, tb, 512) || overlaps(pt, 512, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }
        if (fz && (has_tiny(t40, 4) || has_tiny(t1e0, 2) || has_tiny(t250, 4) || has_tiny(t2a0, 2) || has_tiny(pen, 128))) {
            csr_set(csr);
            return *why = CROWD_FLAGS, 0;
        }
        o->pen_at = pt;
        v28 = MUL(v7, v24);
        v29 = MUL(v6, v5);
        v27 = MUL(v5, v24);
        v23 = MUL2(v3, v23);
        v30 = MUL(v6, v7);
        v3 = fneg2(v3);
        v8 = DUP2(v28, 2);
        v28 = faddp2(v28);
        v9 = DUP2(v29, 2);
        v29 = faddp2(v29);
        v31 = DUP2(v27, 2);
        v27 = faddp2(v27);
        v26 = ld1r2d(t1e0);
        v2 = movlh(v2, v2);
        v28 = add2(v8, v28);
        v8 = MUL2(v4, v22);
        v29 = add2(v9, v29);
        v22 = rot1(v25);
        v9 = rot1(v1);
        v27 = add2(v31, v27);
        v31 = DUP2(v30, 2);
        v30 = faddp2(v30);
        v22 = movlh(v22, v25);
        v9 = movlh(v9, v1);
        v4 = MUL2(v23, v27);
        v30 = add2(v31, v30);
        v31 = DUP2(v17, 0);
        v4 = movlh(v4, v4);
        v27 = MUL(v1, v22);
        v22 = MUL2(v23, v28);
        v25 = MUL(v9, v25);
        v23 = MUL2(v8, v8);
        v27 = SUB(v27, v25);
        v25 = MUL2(v8, v29);
        v22 = movlh(v22, v22);
        v28 = rot1(v27);
        v27 = zero1(v27);
        v23 = movlh(v23, v23);
        v25 = movlh(v25, v25);
        v28 = movlh(v28, v27);
        v27 = MUL2(v8, v30);
        v30 = rot1(v6);
        v30 = movlh(v30, v6);
        v27 = movlh(v27, v27);
        v28 = MUL(v6, v28);
        v29 = faddp2(v28);
        v28 = DUP2(v28, 2);
        v1 = MUL(v1, v30);
        v28 = add2(v29, v28);
        v29 = MUL(v9, v6);
        v28 = abs2(v28);
        v6 = lo(fmax4(lo(v28), lo(v31), &bad));
        v6 = DIV2(v19, v6);
        v19 = SUB(v29, v1);
        v28 = rot1(v19);
        v19 = zero1(v19);
        v1 = MUL2(v6, DUP2(v17, 0));
        v28 = movlh(v28, v19);
        v19 = ld8(t2a0);
        v6 = MUL(v28, v18);
        v17 = lo(CMGE0(lo(v1)));
        v1 = movlh(v1, v1);
        v18 = DUP2(v6, 2);
        v6 = faddp2(v6);
        v6 = add2(v18, v6);
        v18 = cmlt02(v6);
        v6 = dupi(0x80000000u);
        v18 = movlh(v18, v18);
        v18 = AND(v18, v6);
        v18 = _mm_xor_ps(v18, v28);
        v24 = MUL(v24, v18);
        v28 = faddp2(v24);
        v16 = MUL(v16, v18);
        v18 = DUP2(v24, 2);
        v7 = MUL(v7, v16);
        v18 = add2(v28, v18);
        v5 = MUL(v5, v16);
        v16 = MUL2(v18, v3);
        v18 = faddp2(v7);
        v3 = faddp2(v5);
        v7 = DUP2(v7, 2);
        v5 = DUP2(v5, 2);
        v3 = add2(v3, v5);
        v5 = add2(v18, v7);
        v7 = lo(v17);
        v17 = ld16(t250);
        v7 = lo(bsl(v7, v19, v16));
        v16 = ld16(t40);
        v3 = movlh(v3, v3), v5 = movlh(v5, v5), v7 = movlh(v7, v7);
        const V v31c = dupi(0x7f800000u);
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v19 = ADD(v4, v21);
            v24 = ADD(v22, v20);
            v21 = MUL(v3, v21);
            v20 = MUL(v5, v20);
            v30 = ld16(pen + 16 * i);
            v28 = MUL(v19, v19);
            v29 = MUL(v24, v24);
            v19 = MUL(v25, v19);
            v24 = MUL(v27, v24);
            v20 = ADD(v21, v20);
            v28 = ADD(v28, v29);
            v19 = ADD(v19, v24);
            v20 = CMGT(v7, v20);
            v24 = MUL(v23, v28);
            v28 = MUL(v19, v19);
            v19 = fneg(v19);
            v20 = bsl(v20, v1, v6);
            v20 = ADD(v20, v30);
            v30 = ld16(tbl + 16 * i);
            v29 = MUL(v2, v24);
            st16(o->pen + 16 * i, v20);
            v28 = SUB(v28, v29);
            v29 = CMGE0(v28);
            v21 = AND(v28, v29);
            v28 = DIV(v0, v24);
            v24 = AND(v24, v31c);
            dec8(bytes + 8 * i, &lo4, &hi4);
            v21 = SQRT(v21);
            v20 = MUL(v26, hi4);
            v20 = ADD(v16, v20);
            v19 = SUB(v19, v21);
            v21 = cmeq_i0(v24);
            v21 = bsl(v21, v17, v28);
            v24 = MUL(v19, v21);
            v19 = CMGT0(v19);
            v19 = AND(v19, v29);
            v28 = CMGT(v30, v24);
            v19 = AND(v19, v28);
            v21 = MUL(v26, lo4);
            v21 = ADD(v16, v21);
            v19 = bsl(v19, v24, v30);
            st16(out + 16 * i, v19);
        }
        o->table_w = 1, o->pen_w = 1;
        goto done;
    }
    /* ---- overlapping: pushed apart, and the score table from a constant where a candidate closes in ---- */
    path = 8;
    {
        TABLE_BYTES(tbl, bytes)
        /* the stack argument (the accumulator's address), the pair at x5, two constants by address, and the
           accumulator, which may not overlap the score table or the bytes */
        const uint8_t *p5 = need(range, x[5], 8, frame, 0x10, &e), *psp = need(range, sp, 8, frame, 0x10, &e),
                      *k40 = need(range, 0x83eb0a10ull, 16, frame, 0x10, &e), *k1e0 = need(range, 0x83eb0bb0ull, 8, frame, 0x10, &e);
        if (!p5 || !psp || !k40 || !k1e0) { csr_set(csr); return *why = e, 0; }
        const uint64_t ac = rd64(psp);
        const uint8_t *pa = need(range, ac, 16, frame, 0x10, &e);
        if (!pa) { csr_set(csr); return *why = e, 0; }
        if (overlaps(ac, 16, tb, 512) || overlaps(ac, 16, b0, 256)) { csr_set(csr); return *why = CROWD_ALIAS, 0; }
        if (fz && (has_tiny(p5, 2) || has_tiny(pa, 4) || has_tiny(k40, 4) || has_tiny(k1e0, 2))) {
            csr_set(csr);
            return *why = CROWD_FLAGS, 0;
        }
        o->acc_at = ac;
        v0 = MUL(v21, v16);
        const uint32_t w27 = lane0(v27);
        v1 = MUL(v20, v16);
        v3 = MUL(v0, DUP4(v5, 0));
        v17 = MUL(v0, DUP4(v5, 1));
        v20 = MUL(v0, DUP4(v5, 2));
        v18 = MUL(v1, DUP4(v7, 0));
        v19 = MUL(v1, DUP4(v7, 1));
        v21 = MUL(v1, DUP4(v7, 2));
        if (!(w27 & 0x7f800000u)) {
            v0 = Z();
            v0 = MUL(v6, v0);
        } else {
            v0 = sqrt2(v27);
            v0 = movlh(v0, v0);
            v0 = DIV(v6, v0);
        }
        v1 = fneg2(v2);
        v2 = ld8(p5);
        v18 = ADD(v3, v18);
        v19 = ADD(v17, v19);
        v3 = DUP4(v24, 1);
        v1 = sqrt2(v1);
        v20 = ADD(v20, v21);
        v17 = Z();
        v6 = ld16(k40);
        v1 = DIV2(v1, v4);
        v4 = DUP4(v24, 2);
        v1 = MUL2(v1, v2);
        v2 = ld16(pa);
        v1 = movlh(v1, v1);
        v1 = MUL(v0, v1);
        v2 = ADD(v2, v1);
        v1 = ld1r2d(k1e0);
        st16(o->acc, v2);
        o->acc_w = 1;
        v2 = DUP4(v24, 0);
        for (int i = 0; i < 32; i++) {
            V lo4, hi4;
            v18 = MUL(v26, v18);
            v19 = MUL(v26, v19);
            v20 = MUL(v26, v20);
            v25 = ld16(tbl + 16 * i);
            v18 = ADD(v2, v18);
            v19 = ADD(v3, v19);
            v20 = ADD(v4, v20);
            v18 = MUL(v18, DUP4(v0, 0));
            v19 = MUL(v19, DUP4(v0, 1));
            v23 = MUL(v20, DUP4(v0, 2));
            dec8(bytes + 8 * i, &lo4, &hi4);
            v24 = ADD(v18, v19);
            v22 = MUL(v1, lo4);
            v21 = MUL(v1, hi4);
            v22 = ADD(v6, v22);
            v21 = ADD(v6, v21);
            v18 = MUL(v16, v22);
            v19 = MUL(v16, v21);
            v21 = MUL(v18, DUP4(v5, 1));
            v27 = MUL(v19, DUP4(v7, 1));
            v20 = MUL(v18, DUP4(v5, 0));
            v22 = MUL(v18, DUP4(v5, 2));
            v18 = MUL(v19, DUP4(v7, 0));
            v28 = MUL(v19, DUP4(v7, 2));
            v19 = ADD(v21, v27);
            v21 = ADD(v24, v23);
            v18 = ADD(v20, v18);
            v20 = ADD(v22, v28);
            v21 = CMLE0(v21);
            v21 = bsl(v21, v1, v25);
            st16(out + 16 * i, v21);
        }
        (void)v17;
        o->table_w = 1;
        ret = 1;
    }
done:;
    const unsigned int fl = csr_get() & 0x3fu;
    csr_set(csr);
    if (bad || (fl & 0x12u) || _mm_movemask_epi8(mn)) return *why = CROWD_FLAGS, 0;
    if ((o->table_w && !out_ok(o->table, 512)) || (o->acc_w && !out_ok(o->acc, 16)) || (o->pen_w && !out_ok(o->pen, 512)))
        return *why = CROWD_OUT, 0;
    o->fpsr_or = (fl & 1u) | (fl >> 1 & 2u) | (fl >> 1 & 4u) | (fl >> 1 & 16u);
    o->w0 = (uint32_t)ret;
    o->nzcv = 0x6u;   /* (the flags left behind: Z and C on either way out) */
    o->path = path;
    if (path == 1) o->clear_v89 = 0;
    return *why = CROWD_OK, 1;
#undef ROW60
#undef TABLE_BYTES
#endif
}

#ifdef CROWD_VECTOR
/* f_820e3140's rule (its loop divides by "no obstacle" times near 3.4e38, so its quotients are subnormal in ordinary
   calls: the "no tiny value" rule of the other two would decline most of them). Measured on this CPU and the reason:
   - FPCR.FZ = 0: MXCSR 0x1f80. Arm and IEEE give the same subnormal results and the same values from them; both raise
     underflow (UFC / UE) for a tiny inexact result, except that Arm detects tininess before rounding and x86 after, so a
     result that rounds up to +-2^-126 is tiny on Arm only. DE does not matter (no IDC without FZ).
   - FPCR.FZ = 1: MXCSR 0x9f80 (FTZ and DAZ). A tiny result, exact or not, is flushed to zero with UFC on Arm and with UE
     on x86 (checked: 2^-70 * 2^-70 flushes with UE and PE); again a result that rounds up to +-2^-126 is flushed on Arm
     (before rounding) and kept on x86 (after rounding: checked, (1 - 2^-23) * 2^-126 (1 + 2^-23) gives 0x00800000
     under FTZ). A subnormal operand is flushed on both, but Arm sets IDC and DAZ says nothing: no float the loop reads
     may be subnormal, and none it makes is (flushed).
   Only a product or a quotient can round up to +-2^-126 (sums and differences that small are exact), so mulb / divb
   collect such results and one declines the call; UE is UFC in both modes. */
static inline __m128i edge126(V r) {
    return _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7fffffff)), _mm_set1_epi32(0x00800000));
}
static inline V mulb(V a, V b, __m128i *mb) { const V r = _mm_mul_ps(a, b); *mb = _mm_or_si128(*mb, edge126(r)); return r; }
static inline V divb(V a, V b, __m128i *mb) { const V r = _mm_div_ps(a, b); *mb = _mm_or_si128(*mb, edge126(r)); return r; }
/* The NaN an invalid operation makes: Arm's default NaN is 0x7fc00000, x86's 0xffc00000; a NaN operand is passed on
   by both alike (the first operand's when both are NaN). The loop's computed registers reach its exit (check mode
   compares them there), so no float the loop reads may be a NaN: Arm passes a signalling NaN on before a quiet one
   and x86 the first operand's, and the compiler may swap a commutative operation's operands (found: two different
   quiet NaNs met in an FADD, Unicorn kept one, the AVX build the other). Then every NaN in the loop is one it made,
   all 0xffc00000 on x86, and each such lane of a computed register at the exit is Arm's 0x7fc00000 (the loop's bitwise
   steps only select or clear whole lanes; it has no FNEG or FABS on its results). */
static inline V arm_dnan(V a) {
    const __m128i x = _mm_castps_si128(a), m = _mm_cmpeq_epi32(x, _mm_set1_epi32((int)0xffc00000u));
    return _mm_castsi128_ps(_mm_or_si128(_mm_andnot_si128(m, x), _mm_and_si128(m, _mm_set1_epi32(0x7fc00000))));
}
static int has_nan(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t w;
        memcpy(&w, p + 4 * i, 4);
        if ((w & 0x7fffffffu) > 0x7f800000u) return 1;
    }
    return 0;
}
/* a subnormal among n floats (integer compares only) */
static int has_subn(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t w;
        memcpy(&w, p + 4 * i, 4);
        const uint32_t m = w & 0x7fffffffu;
        if (m && m < 0x00800000u) return 1;
    }
    return 0;
}
static inline V ldv(const uint64_t v[32][2], int r) { return _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)v[r])); }
static inline void stv(uint64_t v[32][2], int r, V a) { _mm_storeu_si128((__m128i *)v[r], _mm_castps_si128(a)); }
#endif

int crowd_choose_820e3140(const uint64_t x[32], const uint64_t v[32][2], int fz, CrowdRange range, CrowdLoop *o, int *why) {
#ifndef CROWD_VECTOR
    (void)x, (void)v, (void)fz, (void)range, (void)o;
    *why = CROWD_NO_SSE;
    return 0;
#else
    if (x[26] != 0) return *why = CROWD_STATE, 0;   /* (the hook is for the loop's first entry) */
    /* What is read before the answer is what the loop's first iteration reads (four stack slots, the candidates'
       bytes' address, the monitor cell at x27, the monitor's stream and its flag byte); the score and penalty tables
       and the bytes are read whole only once the monitor stream is known to be off, and then the loop's 32 iterations
       read all of them. Asking for a range (mapped guest memory) reads nothing. */
    const uint64_t x29 = x[29];
    const uint8_t *sb0 = (const uint8_t *)range(x29 - 0xb0, 8), *s38 = (const uint8_t *)range(x29 - 0x38, 8),
                  *sb8 = (const uint8_t *)range(x29 - 0xb8, 8), *s60 = (const uint8_t *)range(x29 - 0x60, 8),
                  *ptl = (const uint8_t *)range(x[27], 8);
    if (!sb0 || !s38 || !sb8 || !s60 || !ptl) return *why = CROWD_RANGE, 0;
    const uint64_t B = rd64(sb0), m = rd64(ptl);
    const uint8_t *bytes = (const uint8_t *)range(B + 8, 256), *tbl = (const uint8_t *)range(x[24], 512),
                  *pen = (const uint8_t *)range(x[25], 512);
    if (!bytes || !tbl || !pen) return *why = CROWD_RANGE, 0;
    /* the Havok monitor stream: the loop's lifted code makes the thread's monitor (f_816e1700) when [x27] is null and
       writes a record a candidate block when its stream is on; then the lifted loop runs */
    if (!m) return *why = CROWD_MONITOR, 0;
    const uint8_t *pm = (const uint8_t *)range(m + 0x3e8, 8);
    if (!pm) return *why = CROWD_RANGE, 0;
    const uint64_t x22 = rd64(pm);
    uint64_t x8 = B + 31 * 8;
    if (x22) {
        const uint8_t *p30 = (const uint8_t *)range(x22 + 0x30, 8);
        if (!p30) return *why = CROWD_RANGE, 0;
        const uint8_t *pf = (const uint8_t *)range(rd64(p30) + 8, 1);
        if (!pf) return *why = CROWD_RANGE, 0;
        if (*pf) return *why = CROWD_MONITOR, 0;
        x8 = 0;   /* (the flag byte, 0) */
    }
    if (v[31][0] || v[31][1]) return *why = CROWD_STATE, 0;   /* (the bytes are widened with v31, zero from 0x820e32dc) */
    static const int fregs[] = {4, 5, 6, 7, 10, 11, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 29};   /* (v27 is a mask) */
    for (unsigned i = 0; i < sizeof fregs / sizeof fregs[0]; i++)
        if (has_nan((const uint8_t *)v[fregs[i]], 4)) return *why = CROWD_FLAGS, 0;
    if (has_nan(s38, 2) || has_nan(sb8, 2) || has_nan(s60, 2) || has_nan(tbl, 128) || has_nan(pen, 128))
        return *why = CROWD_FLAGS, 0;
    if (fz) {   /* (no subnormal read: Arm would set IDC, DAZ says nothing) */
        for (unsigned i = 0; i < sizeof fregs / sizeof fregs[0]; i++)
            if (has_subn((const uint8_t *)v[fregs[i]], 4)) return *why = CROWD_FLAGS, 0;
        if (has_subn(s38, 2) || has_subn(sb8, 2) || has_subn(s60, 2) || has_subn(tbl, 128) || has_subn(pen, 128))
            return *why = CROWD_FLAGS, 0;
    }
    const unsigned int csr = csr_get();
    csr_set(fz ? 0x9f80u : 0x1f80u);
    int bad = 0;
    __m128i mb = _mm_setzero_si128();
#undef MUL
#undef DIV
#define MUL(a, b) mulb((a), (b), &mb)
#define DIV(a, b) divb((a), (b), &mb)
    const V v4 = ldv(v, 4), v5 = ldv(v, 5), v6 = ldv(v, 6), v7 = ldv(v, 7), v16 = ldv(v, 16), v17 = ldv(v, 17),
            v18 = ldv(v, 18), v19 = ldv(v, 19), v20 = ldv(v, 20), v22 = ldv(v, 22), v23 = ldv(v, 23), v24 = ldv(v, 24),
            v25 = ldv(v, 25), v26 = ldv(v, 26), v27 = ldv(v, 27), v29 = ldv(v, 29);
    const __m128i v30 = _mm_loadu_si128((const __m128i *)v[30]);
    __m128i v8 = _mm_loadu_si128((const __m128i *)v[8]);
    V v10 = ldv(v, 10), v11 = ldv(v, 11), v21 = ldv(v, 21), v28 = ldv(v, 28);
    V v0 = Z(), v1 = Z(), v2 = Z(), v3 = Z(), v9 = Z(), v12 = Z(), v13 = Z(), v14 = Z();
    for (int i = 0; i < 32; i++) {
        V lo4, hi4;
        v0 = ld16(tbl + 16 * i);
        v14 = ld8(s38);
        v3 = ld8(sb8);
        v13 = ld8(s60);
        v12 = ld16(pen + 16 * i);
        v9 = ld8(bytes + 8 * i);
        v14 = movlh(v14, v14);
        v1 = MUL(v26, v11);
        v3 = movlh(v3, v3);
        v2 = MUL(v19, v10);
        v13 = movlh(v13, v13);
        v1 = ADD(v2, v1);
        v0 = fmax4(v0, v20, &bad);
        v2 = MUL(v11, v14);
        v3 = MUL(v10, v3);
        v1 = MUL(v1, v24);
        v2 = ADD(v2, v3);
        v2 = MUL(v24, v2);
        v2 = SUB(v2, v17);
        v3 = CMGT(v2, v1);
        v1 = bit(v1, v2, v3);
        v2 = v3;
        v3 = MUL(v10, v10);
        v1 = AND(v1, v27);
        v2 = bsl(v2, v7, v23);
        v2 = MUL(v3, v2);
        v3 = MUL(v11, v11);
        v2 = ADD(v3, v2);
        v3 = MUL(v25, v10);
        v2 = MUL(v18, v2);
        v2 = MUL(v13, v2);
        v1 = SUB(v1, v2);
        v2 = MUL(v5, v11);
        v1 = ADD(v2, v1);
        v2 = MUL(v6, v10);
        v1 = ADD(v2, v1);
        v2 = MUL(v22, v11);
        v2 = ADD(v3, v2);
        v1 = MUL(v13, v1);
        v2 = MUL(v2, v13);
        v2 = MUL(v0, v2);
        v0 = DIV(v16, v0);
        v2 = CMGT(v4, v2);
        v3 = bic(v0, v2);
        v0 = ADD(v12, v1);
        v2 = SUB(v0, v3);
        dec8(bytes + 8 * i, &lo4, &hi4);
        v0 = MUL(v20, hi4);
        v1 = MUL(v20, lo4);
        v10 = ADD(v29, v0);
        v0 = CMGT(v2, v21);
        v11 = ADD(v29, v1);
        v28 = bit(v28, _mm_castsi128_ps(v8), v0);
        v8 = _mm_add_epi32(v30, v8);
        v21 = bit(v21, v2, v0);
    }
    const unsigned int fl = csr_get() & 0x3fu;
    csr_set(csr);
#undef MUL
#undef DIV
#define MUL(a, b) mulc((a), (b), &mn)
#define DIV(a, b) divc((a), (b), &mn)
    if (bad || _mm_movemask_epi8(mb)) return *why = CROWD_FLAGS, 0;   /* (a NaN into FMAX, a result of +-2^-126) */
    memcpy(o->v, v, sizeof o->v);
    stv(o->v, 0, v0), stv(o->v, 1, arm_dnan(v1)), stv(o->v, 2, arm_dnan(v2)), stv(o->v, 3, arm_dnan(v3));
    stv(o->v, 8, _mm_castsi128_ps(v8));
    stv(o->v, 9, v9), stv(o->v, 10, arm_dnan(v10)), stv(o->v, 11, arm_dnan(v11)), stv(o->v, 12, v12), stv(o->v, 13, v13);
    stv(o->v, 14, v14);
    stv(o->v, 21, v21), stv(o->v, 28, v28);
    o->x0 = m, o->x8 = x8, o->x22 = x22, o->x24 = x[24] + 512, o->x25 = x[25] + 512, o->x26 = 32;
    o->fpsr_or = (fl & 1u) | (fl >> 1 & 2u) | (fl >> 1 & 4u) | (fl >> 1 & 8u) | (fl >> 1 & 16u);   /* (UE as UFC) */
    return *why = CROWD_OK, 1;
#endif
}
