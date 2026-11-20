/* (longshot) HOS_NATIVE_REVERB's kernel: see reverb_kernel.h. The game's instructions in their order; the comments
   name the game's addresses (main+0x372....). IEEE arithmetic only: no -ffast-math, no contraction. */
#include "reverb_kernel.h"
#include <string.h>

#if defined(__FAST_MATH__)
#error "the reverb kernel must not be built with -ffast-math: it relies on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#if defined(__SSE4_1__) && defined(__FMA__) && !defined(REVERB_NO_SIMD)
#include <immintrin.h>

static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void st32(uint8_t *p, uint64_t v) { const uint32_t w = (uint32_t)v; memcpy(p, &w, 4); }

#define W(x) ((uint64_t)(uint32_t)(x))                    /* a 32-bit result: the register's upper half cleared */
#define SX(x) ((uint64_t)(int64_t)(int32_t)(x))           /* SXTW */
#define S(x) ((int32_t)(x))
#define H(a) ((uint8_t *)(m->bias + (uint64_t)(a)))       /* host address of a complete 64-bit guest address */
#define SPL(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
#define SC(v) _mm_move_ss(_mm_setzero_ps(), v)            /* a scalar result: the upper lanes cleared */
#define LANE(v, i) _mm_insert_ps(v, v, ((i) << 6) | 0x0e) /* MOV sN, vM.s[i] */
#define INS(d, s, i) _mm_insert_ps(d, s, (i) << 4)        /* MOV vD.s[i], vS.s[0] */
#define LD4(p) _mm_loadu_ps((const float *)(const void *)(p))
#define ST4(p, v) _mm_storeu_ps((float *)(void *)(p), v)
#define LDS(p) _mm_load_ss((const float *)(const void *)(p))              /* LDR sN: the upper lanes cleared */
#define INSM(d, p, i) _mm_insert_ps(d, LDS(p), (i) << 4)                   /* LD1 {vD.s}[i] */
#define STS(p, v) _mm_store_ss((float *)(void *)(p), v)
#define STL(p, v, i) _mm_store_ss((float *)(void *)(p), SPL(v, i))         /* ST1 {vS.s}[i] */
#define FMLA(acc, a, b) _mm_fmadd_ps(a, b, acc)
#define FMLS(acc, a, b) _mm_fnmadd_ps(a, b, acc)
#define I2F(i) _mm_cvtsi32_ss(_mm_setzero_ps(), (int32_t)(i))             /* LDR sN (an s32), SCVTF */
#define F2I(v) W(_mm_cvttss_si32(v))                                       /* FCVTZS (in range: else the host's invalid flag) */
/* FADDP vD.2s, vA.2s, vB.2s: (a0 + a1, b0 + b1, 0, 0). HADDPS also adds a2 + a3 and b2 + b3: at both places here
   those are the same two sums again (the operands are FADDP .4s of a register with itself) */
#define FADDP2(a, b) _mm_shuffle_ps(_mm_hadd_ps(a, b), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, 2, 0))
/* a float vector loaded from the state or the parameters: a NaN or an infinity in it sticks in nf */
#define NF(v) (nf = _mm_add_ps(nf, _mm_sub_ps(v, v)))
/* a float result: the careful variant notes a lane of exactly the smallest normal magnitude */
#define CK(v) (careful ? (void)(bnd = _mm_or_si128(bnd, _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(v), absmask), minnorm))) : (void)0)

/* the four taps of one delay line at the place in w4 (0x8372a740: buffer [i], [i-1], [i-2], [i-3] with the wrap by
   the length in w17 and length - 1 in w18), then the next line's target into w4 */
#define TAPS(V, POFF, TOFF) do { \
        x3 = ld64(o + (POFF)); \
        V = LDS(H(x3 + (SX(x4) << 2))); \
        x4 = S(x4) < 1 ? W(x17) : W(x4); \
        x5 = x3 + (SX(x4) << 2); \
        x4 = S(x4) < 2 ? W(x18) : W(W(x4) - 2); \
        x5 -= 4; \
        V = INSM(V, H(x5), 1); \
        x5 = x3 + (SX(x4) << 2); \
        x4 = S(x4) < 1 ? W(x17) : W(x4); \
        x3 = x3 + (SX(x4) << 2); \
        x4 = ld32(o + (TOFF)); \
        x3 -= 4; \
        V = INSM(V, H(x5), 2); \
        V = INSM(V, H(x3), 3); \
        NF(V); \
    } while (0)
/* one place moved on by one with its wrap (LDR, LDR, ADD, CMP, B.GE to "0", STR) */
#define ADV(IOFF, LOFF) do { \
        x17 = ld32(o + (IOFF)), x18 = ld32(o + (LOFF)); \
        x17 = W(x17 + 1); \
        if (S(x17) >= S(x18)) x17 = 0; \
        st32(o + (IOFF), x17); \
    } while (0)

static inline __attribute__((always_inline)) int run(const ReverbMem *m, ReverbRegs *r, uint32_t count,
                                                     const uint32_t channels, const int careful, int *ufc) {
    uint8_t *const o = H(r->x[0]);
    const uint8_t *const tab = m->table;
    uint64_t x1 = r->x[1], x2 = r->x[2], x3 = r->x[3], x4 = r->x[4], x5 = r->x[5], x6 = r->x[6], x17 = r->x[17], x18 = r->x[18];
    __m128 v6 = LD4(r->v[6]), v7 = LD4(r->v[7]), v16 = LD4(r->v[16]), v17 = LD4(r->v[17]), v18 = LD4(r->v[18]);
    __m128 v19 = LD4(r->v[19]), v20 = LD4(r->v[20]), v21 = LD4(r->v[21]), v22 = LD4(r->v[22]), v23 = LD4(r->v[23]);
    __m128 v24 = LD4(r->v[24]);
    /* 0x8372a5bc: the six pointers, the constants */
    const uint8_t *blk = H(x2);
    uint64_t x10 = ld64(blk), x11 = ld64(blk + 8), x12 = ld64(blk + 0x20), x16 = ld64(blk + 0x28);
    uint64_t x14 = ld64(blk + 0x10), x15 = ld64(blk + 0x18);
    const uint64_t x8 = r->x[0] + 0x2f8;
    uint64_t x9 = W(x3);
    const __m128 v0 = LD4(m->vec[0]), v1 = LD4(m->vec[1]), v2 = LD4(m->vec[2]), v3 = LD4(m->vec[3]);
    const __m128 v4 = LD4(m->vec[4]), v5 = LD4(m->vec[5]);
    __m128 nf = _mm_setzero_ps();
    __m128i bnd = _mm_setzero_si128();
    const __m128i absmask = _mm_set1_epi32(0x7fffffff), minnorm = _mm_set1_epi32(0x00800000);
    (void)absmask, (void)minnorm;
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(0x1f80);   /* round to nearest, no flush to zero, no denormals-are-zero, every exception masked, flags clear */
    int status = REVERB_OK;
    for (uint32_t n = 0; n < count; n++) {
        /* 0x8372a620 */
        x17 = o[0x2a1];
        if (x17 == 1) {                                  /* 0x8372ad80: muted */
            st32(H(x10), 0), st32(H(x11), 0), st32(H(x12), 0), st32(H(x16), 0), st32(H(x14), 0), st32(H(x15), 0);
            goto next;
        }
        if (channels == 6) {
            v6 = I2F(ld32(H(x14)));
            v7 = LDS(o + 0x608), NF(v7);
            x18 = ld32(H(x10));
            v6 = SC(_mm_mul_ss(v7, v6)), CK(v6);
            x17 = F2I(v6);
            x18 = W(x18 + x17);
            st32(H(x10), x18);
            x18 = ld32(H(x11));
            x17 = W(x18 + x17);
            st32(H(x11), x17);
            st32(H(x14), 0);
            st32(H(x15), 0);
            x17 = o[0x2a1];
            if (x17 == 1) {                              /* 0x8372ad9c */
                x17 = 0;
                st32(H(x10), 0), st32(H(x11), 0);
                st32(H(x12), 0);
                st32(H(x16), x17);
                goto next;
            }
        } else if (channels == 2) {
            /* f_8372a5a0 clears its two stack scratch words before every call to f_8372af30. */
            st32(H(x12), 0), st32(H(x16), 0);
        }
        v6 = I2F(ld32(H(x10)));
        x17 = ld32(o + 0x2a4);
        if (W(x17) != 2) {                               /* 0x8372adac: two channels in, by the gains */
            v7 = I2F(ld32(H(x11)));
            v16 = LDS(o + 0x600), v17 = LDS(o + 0x604), NF(v16), NF(v17);
            v18 = SC(_mm_mul_ss(v17, v6)), CK(v18);
            v6 = SC(_mm_mul_ss(v16, v6)), CK(v6);
            v16 = SC(_mm_mul_ss(v16, v7)), CK(v16);
            v7 = SC(_mm_mul_ss(v17, v7)), CK(v7);
            v6 = INS(v6, v16, 1), v6 = INS(v6, v18, 2), v6 = INS(v6, v7, 3);
        } else {                                         /* 0x8372a680: four channels in */
            v7 = I2F(ld32(H(x11))), v16 = I2F(ld32(H(x12))), v17 = I2F(ld32(H(x16)));
            v6 = INS(v6, v7, 1), v6 = INS(v6, v16, 2), v6 = INS(v6, v17, 3);
        }
        /* 0x8372a6a4: the constant mix, the matrix at +0x580, the fold */
        v7 = _mm_mul_ps(v0, SPL(v6, 0)), CK(v7);
        v16 = LD4(o + 0x590), NF(v16);
        x17 = o[0x300];
        v7 = FMLA(v7, v1, SPL(v6, 1)), CK(v7);
        v7 = FMLA(v7, v2, SPL(v6, 2)), CK(v7);
        v7 = FMLA(v7, v3, SPL(v6, 3)), CK(v7);
        v6 = LD4(o + 0x580), NF(v6);
        v6 = _mm_mul_ps(v6, SPL(v7, 0)), CK(v6);
        v6 = FMLA(v6, v16, SPL(v7, 1)), CK(v6);
        v16 = LD4(o + 0x5a0), NF(v16);
        v6 = FMLA(v6, v16, SPL(v7, 2)), CK(v6);
        v16 = LD4(o + 0x5b0), NF(v16);
        v6 = FMLA(v6, v16, SPL(v7, 3)), CK(v6);
        v7 = SPL(v6, 0);
        v7 = FMLA(v7, v4, SPL(v6, 1)), CK(v7);
        v7 = FMLA(v7, v5, SPL(v6, 2)), CK(v7);
        if (x17 != 0) {
            /* 0x8372a6e8: stage 1. The first line's distance slewed toward its target, its place and fraction */
            x3 = ld32(o + 0x38c), x4 = ld32(o + 0x378), x17 = ld32(o + 0x388);
            x5 = W(x3 - 16), x6 = W(x3 + 16);
            x2 = ld32(o + 0x374);
            x1 = W(x17 << 10);
            x17 = ld32(o + 0x370);
            x5 = S(x4) > S(x5) ? x4 : x5;
            x6 = S(x4) < S(x6) ? x4 : x6;
            x3 = S(x3) >= S(x4) ? x5 : x6;
            x18 = W(x17 - 1);
            st32(o + 0x38c, x3);
            x3 = W(x1 - x3);
            x4 = W(x2) & W(S(x3) >> 31);
            x3 = W(x4 + x3);
            x4 = W(S(x3) >> 10);
            x3 = (W(x3) >> 3) & 0x7f;
            v6 = LD4(tab + 16 * x3);
            TAPS(v16, 0x350, 0x37c);
            /* 0x8372a784: the second line */
            x3 = ld32(o + 0x390);
            x5 = W(x3 + 16), x6 = W(x3 - 16);
            x5 = S(x4) < S(x5) ? x4 : x5;
            x6 = S(x4) > S(x6) ? x4 : x6;
            v6 = _mm_mul_ps(v6, v16), CK(v6);
            x3 = S(x3) < S(x4) ? x5 : x6;
            st32(o + 0x390, x3);
            x3 = W(x1 - x3);
            x4 = W(x2) & W(S(x3) >> 31);
            v6 = _mm_hadd_ps(v6, v6), CK(v6);
            x3 = W(x4 + x3);
            x4 = W(S(x3) >> 10);
            x3 = (W(x3) >> 3) & 0x7f;
            v17 = LD4(tab + 16 * x3);
            TAPS(v18, 0x358, 0x380);
            /* 0x8372a810: the third line */
            x3 = ld32(o + 0x394);
            x5 = W(x3 + 16), x6 = W(x3 - 16);
            x5 = S(x4) < S(x5) ? x4 : x5;
            x6 = S(x4) > S(x6) ? x4 : x6;
            v16 = _mm_mul_ps(v17, v18), CK(v16);
            x3 = S(x3) < S(x4) ? x5 : x6;
            st32(o + 0x394, x3);
            x3 = W(x1 - x3);
            x4 = W(x2) & W(S(x3) >> 31);
            v16 = _mm_hadd_ps(v16, v16), CK(v16);
            x3 = W(x4 + x3);
            x4 = W(S(x3) >> 10);
            x3 = (W(x3) >> 3) & 0x7f;
            v19 = LD4(tab + 16 * x3);
            v6 = FADDP2(v6, v16), CK(v6);
            TAPS(v20, 0x360, 0x384);
            /* 0x8372a8a0: the fourth line, in other registers */
            x3 = ld32(o + 0x398);
            x5 = W(x3 + 16), x6 = W(x3 - 16);
            x5 = S(x4) < S(x5) ? x4 : x5;
            x6 = S(x4) > S(x6) ? x4 : x6;
            v17 = _mm_mul_ps(v19, v20), CK(v17);
            x3 = S(x3) < S(x4) ? x5 : x6;
            x1 = W(x1 - x3);
            st32(o + 0x398, x3);
            x2 = W(x2) & W(S(x1) >> 31);
            v16 = _mm_hadd_ps(v17, v17), CK(v16);
            x1 = W(x2 + x1);
            x2 = W(S(x1) >> 10);
            x1 = (W(x1) >> 3) & 0x7f;
            v21 = LD4(tab + 16 * x1);
            x1 = ld64(o + 0x368);
            v22 = LDS(H(x1 + (SX(x2) << 2)));
            x2 = S(x2) < 1 ? W(x17) : W(x2);
            x3 = x1 + (SX(x2) << 2);
            {
                const int lt = S(x2) < 2;                /* SUBS w2, w2, #2; CSEL w18, w18, w2, lt */
                x2 = W(W(x2) - 2);
                x18 = lt ? W(x18) : x2;
            }
            x3 -= 4;
            x2 = x1 + (SX(x18) << 2);
            x17 = S(x18) < 1 ? W(x17) : W(x18);
            x18 = SX(ld32(o + 0x3d8));
            v22 = INSM(v22, H(x3), 1);
            x17 = x1 + (SX(x17) << 2);
            x17 -= 4;
            v22 = INSM(v22, H(x2), 2);
            v22 = INSM(v22, H(x17), 3);
            NF(v22);
            x17 = ld64(o + 0x3a0);
            v18 = _mm_mul_ps(v21, v22), CK(v18);
            v17 = _mm_hadd_ps(v18, v18), CK(v17);
            v18 = LD4(o + 0x3b0), v19 = LD4(o + 0x3c0), NF(v18), NF(v19);
            v16 = FADDP2(v16, v17), CK(v16);
            v6 = _mm_movelh_ps(v6, v16);
            /* 0x8372a944: the cell delay line as an all-pass, the filter, the feedback */
            v16 = LD4(H(x17 + (x18 << 4))), NF(v16);
            x18 = SX(ld32(o + 0x3d4));
            x18 <<= 4;
            v17 = LD4(H(x17 + x18)), NF(v17);
            ST4(H(x17 + x18), v6);
            v6 = FMLA(v6, v18, v16), CK(v6);
            x17 = ld64(o + 0x350);
            x18 = SX(ld32(o + 0x388));
            v6 = FMLA(v6, v19, v17), CK(v6);
            v17 = LD4(o + 0x3f0), v16 = LD4(o + 0x400), NF(v17), NF(v16);
            v6 = _mm_mul_ps(v6, v16), CK(v6);
            v16 = LD4(o + 0x3e0), NF(v16);
            v6 = FMLA(v6, v17, v16), CK(v6);
            v16 = LD4(o + 0x410), v17 = LD4(o + 0x420), NF(v16), NF(v17);
            ST4(o + 0x3f0, v6);
            v16 = _mm_mul_ps(v16, SPL(v6, 0)), CK(v16);
            v16 = FMLA(v16, v17, SPL(v6, 1)), CK(v16);
            v17 = LD4(o + 0x430), NF(v17);
            v16 = FMLA(v16, v17, SPL(v6, 2)), CK(v16);
            v17 = LD4(o + 0x440), NF(v17);
            v16 = FMLA(v16, v17, SPL(v6, 3)), CK(v16);
            v17 = _mm_add_ps(v7, v16), CK(v17);
            STS(H(x17 + (x18 << 2)), v17);
            v17 = SPL(v7, 3);
            x17 = ld64(o + 0x358);
            x18 = SX(ld32(o + 0x388));
            v17 = _mm_add_ps(v17, v16), CK(v17);
            x17 += x18 << 2;
            STL(H(x17), v17, 1);
            v17 = SPL(v16, 2);
            v16 = SPL(v16, 3);
            x17 = ld64(o + 0x360);
            x18 = SX(ld32(o + 0x388));
            v17 = _mm_add_ps(v7, v17), CK(v17);
            v16 = _mm_add_ps(v7, v16), CK(v16);
            x17 += x18 << 2;
            STL(H(x17), v17, 1);
            x17 = ld64(o + 0x368);
            x18 = SX(ld32(o + 0x388));
            x17 += x18 << 2;
            STL(H(x17), v16, 2);
            /* 0x8372a9ec: the places move on */
            ADV(0x388, 0x370);
            x17 = ld32(o + 0x3d4);
            x18 = W(x17 + 1);
            x17 = ld32(o + 0x3d0);
            if (S(x18) >= S(x17)) x18 = 0;
            st32(o + 0x3d4, x18);
            x18 = ld32(o + 0x3d8);
            x18 = W(x18 + 1);
            if (S(x18) >= S(x17)) x18 = 0;
            st32(o + 0x3d8, x18);
        }
        /* 0x8372aa30 */
        x17 = o[0x450];
        if (x17 != 0) {
            /* 0x8372aa38: stage 2 */
            v16 = SPL(v7, 2);
            x1 = ld64(o + 0x4a8);
            x2 = SX(ld32(o + 0x4d8));
            x3 = ld64(o + 0x4b8);
            v16 = _mm_shuffle_ps(_mm_shuffle_ps(v7, v16, _MM_SHUFFLE(0, 0, 3, 3)), v16, _MM_SHUFFLE(2, 1, 2, 0));   /* EXT #12 */
            x4 = SX(ld32(o + 0x4e0)), x5 = SX(ld32(o + 0x4dc)), x6 = SX(ld32(o + 0x4e4));
            v17 = LD4(o + 0x510), NF(v17);
            x18 = SX(ld32(o + 0x4a0));
            x17 = ld64(o + 0x490);
            x3 = x3 + (x4 << 2);
            x4 = ld64(o + 0x4b0);
            x18 <<= 4;
            v18 = LD4(H(x17 + x18)), NF(v18);
            v19 = _mm_unpacklo_ps(v7, v16);              /* ZIP1 */
            v16 = LDS(H(x1 + (x2 << 2)));
            x1 = ld64(o + 0x520);
            x2 = SX(ld32(o + 0x540));
            x4 = x4 + (x5 << 2);
            x5 = ld64(o + 0x4c0);
            v7 = LDS(H(x1 + (x2 << 2)));
            v16 = INSM(v16, H(x4), 1);
            x4 = SX(ld32(o + 0x548));
            x5 = x5 + (x6 << 2);
            x6 = SX(ld32(o + 0x54c));
            v16 = INSM(v16, H(x3), 2);
            x3 = ld64(o + 0x530);
            x3 = x3 + (x4 << 2);
            x4 = ld64(o + 0x528);
            v16 = INSM(v16, H(x5), 3);
            NF(v16);
            x5 = SX(ld32(o + 0x544));
            x4 = x4 + (x5 << 2);
            x5 = ld64(o + 0x538);
            v7 = INSM(v7, H(x4), 1);
            v20 = _mm_mul_ps(v16, v17), CK(v20);
            v16 = LD4(o + 0x4f0), v17 = LD4(o + 0x500), NF(v16), NF(v17);
            x5 = x5 + (x6 << 2);
            v7 = INSM(v7, H(x3), 2);
            v20 = FMLA(v20, v17, v16), CK(v20);
            v16 = LD4(o + 0x560), v17 = LD4(o + 0x570), NF(v16), NF(v17);
            v21 = LANE(v20, 3);
            v24 = LANE(v20, 1);
            v23 = SC(_mm_xor_ps(v20, _mm_set_ss(-0.0f)));                /* FNEG s23, s20 */
            v7 = INSM(v7, H(x5), 3);
            NF(v7);
            ST4(H(x17 + x18), v19);
            v19 = LANE(v20, 2);
            x17 = ld64(o + 0x4a8);
            x18 = SX(ld32(o + 0x4d8));
            v23 = SC(_mm_sub_ss(v23, v24)), CK(v23);
            v22 = SC(_mm_add_ss(v19, v21)), CK(v22);
            v19 = SC(_mm_sub_ss(v19, v21)), CK(v19);
            v22 = SC(_mm_add_ss(v18, v22)), CK(v22);
            STS(H(x17 + (x18 << 2)), v22);
            v22 = LANE(v18, 2);
            x17 = ld64(o + 0x4b8);
            x18 = SX(ld32(o + 0x4e0));
            v22 = SC(_mm_add_ss(v22, v23)), CK(v22);
            STS(H(x17 + (x18 << 2)), v22);
            v22 = LANE(v18, 1);
            v18 = LANE(v18, 3);
            x17 = ld64(o + 0x4b0);
            x18 = SX(ld32(o + 0x4dc));
            v19 = SC(_mm_add_ss(v22, v19)), CK(v19);
            STS(H(x17 + (x18 << 2)), v19);
            v19 = SC(_mm_sub_ss(v20, v24)), CK(v19);
            x17 = ld64(o + 0x4c0);
            x18 = SX(ld32(o + 0x4e4));
            v18 = SC(_mm_add_ss(v18, v19)), CK(v18);
            STS(H(x17 + (x18 << 2)), v18);
            v18 = v20;
            ST4(o + 0x500, v20);
            x17 = ld64(o + 0x520);
            x18 = SX(ld32(o + 0x540));
            v18 = FMLA(v18, v16, v7), CK(v18);
            STS(H(x17 + (x18 << 2)), v18);
            x17 = ld64(o + 0x530), x18 = SX(ld32(o + 0x548)), x17 += x18 << 2;
            STL(H(x17), v18, 2);
            x17 = ld64(o + 0x528), x18 = SX(ld32(o + 0x544)), x17 += x18 << 2;
            STL(H(x17), v18, 1);
            x17 = ld64(o + 0x538), x18 = SX(ld32(o + 0x54c)), x17 += x18 << 2;
            STL(H(x17), v18, 3);
            /* 0x8372aba0: the eight places and the cell line's place move on */
            ADV(0x540, 0x550);
            ADV(0x4d8, 0x4c8);
            ADV(0x544, 0x554);
            ADV(0x4dc, 0x4cc);
            ADV(0x548, 0x558);
            ADV(0x4e0, 0x4d0);
            ADV(0x54c, 0x55c);
            ADV(0x4e4, 0x4d4);
            x17 = ld32(o + 0x4a0), x18 = ld32(o + 0x49c);
            x17 = W(x17 + 1);
            if (!(S(x17) < S(x18))) x17 = 0;
            v7 = FMLS(v7, v16, v18), CK(v7);
            st32(o + 0x4a0, x17);
            v16 = _mm_mul_ps(v7, SPL(v17, 0)), CK(v16);
        }
        /* 0x8372ac84: back through the mix, the matrix at +0x5c0, the fold, the level */
        /* f_8372af30 keeps its dry fold where the six-channel loop keeps the feedback (or +0x5b0 row). When stage 2
           is off its branch therefore adds the dry fold here. This is the one computational difference between the
           helper and the inline path; with stage 2 on the stage overwrites this operand in both routines. */
        if (channels != 6 && o[0x450] == 0) v16 = v7;
        v6 = _mm_add_ps(v6, v16), CK(v6);
        v16 = LD4(o + 0x5d0), NF(v16);
        x17 = ld32(o + 0x2a4);
        v7 = _mm_mul_ps(v0, SPL(v6, 0)), CK(v7);
        v7 = FMLA(v7, v1, SPL(v6, 2)), CK(v7);
        v7 = FMLA(v7, v2, SPL(v6, 3)), CK(v7);
        v7 = FMLA(v7, v3, SPL(v6, 1)), CK(v7);
        v6 = LD4(o + 0x5c0), NF(v6);
        v6 = _mm_mul_ps(v6, SPL(v7, 0)), CK(v6);
        v6 = FMLA(v6, v16, SPL(v7, 1)), CK(v6);
        v16 = LD4(o + 0x5e0), NF(v16);
        v6 = FMLA(v6, v16, SPL(v7, 2)), CK(v6);
        v16 = LD4(o + 0x5f0), NF(v16);
        v6 = FMLA(v6, v16, SPL(v7, 3)), CK(v6);
        v7 = SPL(v6, 0);
        v7 = FMLA(v7, v4, SPL(v6, 1)), CK(v7);
        v7 = FMLA(v7, v5, SPL(v6, 2)), CK(v7);
        v6 = LD4(H(x8)), NF(v6);
        v6 = _mm_mul_ps(v7, SPL(v6, 0)), CK(v6);
        if (W(x17) == 2) {                               /* 0x8372acd8: four channels out */
            v7 = LANE(v6, 1);
            x17 = F2I(v6);
            st32(H(x10), x17);
            x17 = F2I(v7);
            v7 = LANE(v6, 2);
            v6 = LANE(v6, 3);
            st32(H(x11), x17);
            x17 = F2I(v7);
            st32(H(x12), x17);
            x17 = F2I(v6);
            st32(H(x16), x17);
        } else if (W(x17) == 0) {                        /* 0x8372ade0: one value to both fronts */
            v7 = SPL(v6, 1);
            v16 = SPL(v6, 2);
            x18 = 0x83e60000ULL;
            v7 = _mm_add_ps(v6, v7), CK(v7);
            v6 = SPL(v6, 3);
            v7 = _mm_add_ps(v16, v7), CK(v7);
            v6 = _mm_add_ps(v6, v7), CK(v6);
            v7 = LDS(m->mono);
            v6 = SC(_mm_mul_ss(v7, v6)), CK(v6);
            x18 = F2I(v6);
            st32(H(x10), x18);
            st32(H(x11), x18);
            st32(H(x12), 0);
            st32(H(x16), x17);
        } else {                                         /* 0x8372ae10: two channels out */
            v7 = SPL(v6, 2);
            v16 = SPL(v6, 3);
            x17 = 0;
            v7 = _mm_add_ps(v6, v7), CK(v7);
            v6 = _mm_add_ps(v6, v16), CK(v6);
            v6 = LANE(v6, 1);
            x18 = F2I(v7);
            st32(H(x10), x18);
            x18 = F2I(v6);
            st32(H(x11), x18);
            st32(H(x12), 0);
            st32(H(x16), x17);
        }
    next:
        /* 0x8372ad04 */
        x9 -= 1;
        x11 += 4, x10 += 4;
        if (channels != 2) x16 += 4, x12 += 4;
        if (channels == 6) x15 += 4, x14 += 4;
        if (n == 0 && count > 1) {   /* the first sample's verdict at once: a state that cannot be taken costs one sample */
            if (_mm_movemask_ps(_mm_cmpunord_ps(nf, nf))) { status = REVERB_NONFINITE; break; }
            if (_mm_getcsr() & 0x0d) { status = REVERB_INVALID; break; }
        }
    }
    const unsigned flags = _mm_getcsr();
    _mm_setcsr(csr);
    if (_mm_movemask_ps(_mm_cmpunord_ps(nf, nf))) status |= REVERB_NONFINITE;
    if (flags & 0x0d) status |= REVERB_INVALID;          /* invalid operation, division by zero, overflow */
    if (careful && _mm_movemask_epi8(bnd)) status |= REVERB_BOUNDARY;
    *ufc = (flags & 0x10) != 0;
    if (status) return status;
    r->x[1] = x1, r->x[2] = x2, r->x[3] = x3, r->x[4] = x4, r->x[5] = x5, r->x[6] = x6;
    r->x[8] = x8, r->x[9] = x9, r->x[10] = x10, r->x[11] = x11, r->x[12] = x12, r->x[13] = REVERB_TABLE;
    r->x[14] = x14, r->x[15] = x15, r->x[16] = x16, r->x[17] = x17, r->x[18] = x18;
    ST4(r->v[0], v0), ST4(r->v[1], v1), ST4(r->v[2], v2), ST4(r->v[3], v3), ST4(r->v[4], v4), ST4(r->v[5], v5);
    ST4(r->v[6], v6), ST4(r->v[7], v7), ST4(r->v[16], v16), ST4(r->v[17], v17), ST4(r->v[18], v18), ST4(r->v[19], v19);
    ST4(r->v[20], v20), ST4(r->v[21], v21), ST4(r->v[22], v22), ST4(r->v[23], v23), ST4(r->v[24], v24);
    return REVERB_OK;
}

static int run_plain(const ReverbMem *m, ReverbRegs *r, uint32_t count, uint32_t channels, int *ufc) {
    return run(m, r, count, channels, 0, ufc);
}
static int run_careful(const ReverbMem *m, ReverbRegs *r, uint32_t count, uint32_t channels, int *ufc) {
    return run(m, r, count, channels, 1, ufc);
}

int reverb_run(const ReverbMem *m, ReverbRegs *r, uint32_t count, uint32_t channels, int careful, int *ufc) {
    return careful ? run_careful(m, r, count, channels, ufc) : run_plain(m, r, count, channels, ufc);
}

#else

int reverb_run(const ReverbMem *m, ReverbRegs *r, uint32_t count, uint32_t channels, int careful, int *ufc) {
    (void)m, (void)r, (void)count, (void)channels, (void)careful;
    *ufc = 0;
    return REVERB_UNSUPPORTED;
}

#endif
