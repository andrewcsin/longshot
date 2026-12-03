/* (longshot, AArch64) The x86 intrinsics the cloth kernels use (kernels/cloth_*.cpp), on NEON, with Intel's semantics:
   a lane's bits are the ones the x86 instruction gives, so the kernels compile unchanged and keep their digest. Included
   on AArch64 alone, through kernels/neon/'s xmmintrin.h, emmintrin.h, smmintrin.h and immintrin.h, which the build puts
   before the compiler's own (game/crates/cloth/build.rs, tests/cloth_kit.py's neon_flags).

   What it does not claim:
   - __SSE4_1__, __FMA__, __AVX__ and __AVX2__ stay undefined, so the kernels take the forms of their baseline x86-64
     build: cloth_common.hpp's KC_SIMD is 0 (records done one at a time, the Arm's way), KC_FRSQRTS_FMA is 0 (FRSQRTS's
     step in binary64). The SSE4.1 intrinsics below are here for the code that uses them outside those guards.
   - Floating-point exceptions (the host's own status flags) are not matched: the kernels never read them, they compute
     the guest's from the values.
   - MXCSR is emulated on FPCR for what the kernels do with it, save and restore (_mm_getcsr, then _mm_setcsr of the same
     value): rounding control maps to FPCR.RMode, FTZ or DAZ to FPCR.FZ. A mode they never set (FTZ without DAZ, or the
     other way round) cannot be matched: FZ flushes inputs and results together.
   - NaN results of arithmetic follow the Arm's rule (a signalling NaN in either operand first, then the first operand's)
     where x86 takes the first operand's; the kernels' exactness class has no NaN operands (cloth_common.hpp, cloth_why.h:
     a record with one is refused, the lifted code does it). Min, max, compares, moves and logic are exact for NaNs too. */
#ifndef CLOTH_SSE_NEON_HPP
#define CLOTH_SSE_NEON_HPP
#if !defined(__aarch64__)
#error "cloth_sse_neon.hpp is the cloth kernels' x86 intrinsics on AArch64 alone"
#endif
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

typedef float32x4_t __m128;
typedef int32x4_t __m128i;
typedef float64x2_t __m128d;

#define CSN_INLINE static inline __attribute__((always_inline))
#define CSN_F(x) vreinterpretq_u32_f32(x)
#define CSN_U(x) vreinterpretq_f32_u32(x)

/* ---- set, load, store ---- */
CSN_INLINE __m128 _mm_setzero_ps(void) { return vdupq_n_f32(0.0f); }
CSN_INLINE __m128 _mm_set1_ps(float a) { return vdupq_n_f32(a); }
CSN_INLINE __m128 _mm_set_ps(float e3, float e2, float e1, float e0) { const float v[4] = {e0, e1, e2, e3}; return vld1q_f32(v); }
CSN_INLINE __m128 _mm_setr_ps(float e0, float e1, float e2, float e3) { const float v[4] = {e0, e1, e2, e3}; return vld1q_f32(v); }
CSN_INLINE __m128 _mm_set_ss(float a) { return vsetq_lane_f32(a, vdupq_n_f32(0.0f), 0); }
CSN_INLINE __m128i _mm_setzero_si128(void) { return vdupq_n_s32(0); }
CSN_INLINE __m128i _mm_set1_epi32(int a) { return vdupq_n_s32(a); }
CSN_INLINE __m128i _mm_set1_epi16(short a) { return vreinterpretq_s32_s16(vdupq_n_s16(a)); }
CSN_INLINE __m128i _mm_set_epi32(int e3, int e2, int e1, int e0) { const int32_t v[4] = {e0, e1, e2, e3}; return vld1q_s32(v); }
CSN_INLINE __m128d _mm_set1_pd(double a) { return vdupq_n_f64(a); }

CSN_INLINE __m128 _mm_load_ps(const float *p) { return vld1q_f32(p); }
CSN_INLINE __m128 _mm_loadu_ps(const float *p) { return vld1q_f32(p); }
CSN_INLINE __m128 _mm_load_ss(const float *p) { float f; memcpy(&f, p, 4); return _mm_set_ss(f); }
CSN_INLINE __m128i _mm_load_si128(const __m128i *p) { return vreinterpretq_s32_u8(vld1q_u8((const uint8_t *)p)); }
CSN_INLINE __m128i _mm_loadu_si128(const __m128i *p) { return vreinterpretq_s32_u8(vld1q_u8((const uint8_t *)p)); }
CSN_INLINE __m128i _mm_loadl_epi64(const __m128i *p) {
    uint64_t lo;
    memcpy(&lo, p, 8);
    return vreinterpretq_s32_u64(vsetq_lane_u64(lo, vdupq_n_u64(0), 0));
}
CSN_INLINE __m128d _mm_load_sd(const double *p) { double d; memcpy(&d, p, 8); return vsetq_lane_f64(d, vdupq_n_f64(0.0), 0); }

CSN_INLINE void _mm_store_ps(float *p, __m128 a) { vst1q_f32(p, a); }
CSN_INLINE void _mm_storeu_ps(float *p, __m128 a) { vst1q_f32(p, a); }
CSN_INLINE void _mm_store_si128(__m128i *p, __m128i a) { vst1q_u8((uint8_t *)p, vreinterpretq_u8_s32(a)); }
CSN_INLINE void _mm_storeu_si128(__m128i *p, __m128i a) { vst1q_u8((uint8_t *)p, vreinterpretq_u8_s32(a)); }

/* ---- casts and moves of one value ---- */
CSN_INLINE __m128i _mm_castps_si128(__m128 a) { return vreinterpretq_s32_f32(a); }
CSN_INLINE __m128 _mm_castsi128_ps(__m128i a) { return vreinterpretq_f32_s32(a); }
CSN_INLINE __m128 _mm_castpd_ps(__m128d a) { return vreinterpretq_f32_f64(a); }
CSN_INLINE float _mm_cvtss_f32(__m128 a) { return vgetq_lane_f32(a, 0); }
CSN_INLINE __m128i _mm_cvtsi32_si128(int a) { return vsetq_lane_s32(a, vdupq_n_s32(0), 0); }
CSN_INLINE int _mm_cvtsi128_si32(__m128i a) { return vgetq_lane_s32(a, 0); }

/* ---- float arithmetic (one IEEE operation a lane, the current rounding mode, as x86) ---- */
CSN_INLINE __m128 _mm_add_ps(__m128 a, __m128 b) { return vaddq_f32(a, b); }
CSN_INLINE __m128 _mm_sub_ps(__m128 a, __m128 b) { return vsubq_f32(a, b); }
CSN_INLINE __m128 _mm_mul_ps(__m128 a, __m128 b) { return vmulq_f32(a, b); }
CSN_INLINE __m128 _mm_div_ps(__m128 a, __m128 b) { return vdivq_f32(a, b); }
/* (the _ss forms: lane 0 computed, lanes 1-3 the first operand's) */
CSN_INLINE __m128 _mm_add_ss(__m128 a, __m128 b) { return vsetq_lane_f32(vgetq_lane_f32(a, 0) + vgetq_lane_f32(b, 0), a, 0); }
CSN_INLINE __m128 _mm_sub_ss(__m128 a, __m128 b) { return vsetq_lane_f32(vgetq_lane_f32(a, 0) - vgetq_lane_f32(b, 0), a, 0); }
CSN_INLINE __m128 _mm_mul_ss(__m128 a, __m128 b) { return vsetq_lane_f32(vgetq_lane_f32(a, 0) * vgetq_lane_f32(b, 0), a, 0); }
/* (MINPS/MAXPS: a < b ? a : b, a > b ? a : b, so the second operand when either is NaN or both are zeros: never FMIN) */
CSN_INLINE __m128 _mm_min_ps(__m128 a, __m128 b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
CSN_INLINE __m128 _mm_max_ps(__m128 a, __m128 b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
CSN_INLINE __m128d _mm_sub_pd(__m128d a, __m128d b) { return vsubq_f64(a, b); }
CSN_INLINE __m128d _mm_mul_pd(__m128d a, __m128d b) { return vmulq_f64(a, b); }

/* ---- float logic ---- */
CSN_INLINE __m128 _mm_and_ps(__m128 a, __m128 b) { return CSN_U(vandq_u32(CSN_F(a), CSN_F(b))); }
CSN_INLINE __m128 _mm_or_ps(__m128 a, __m128 b) { return CSN_U(vorrq_u32(CSN_F(a), CSN_F(b))); }
CSN_INLINE __m128 _mm_xor_ps(__m128 a, __m128 b) { return CSN_U(veorq_u32(CSN_F(a), CSN_F(b))); }
CSN_INLINE __m128 _mm_andnot_ps(__m128 a, __m128 b) { return CSN_U(vbicq_u32(CSN_F(b), CSN_F(a))); }   /* (~a & b) */
CSN_INLINE __m128d _mm_and_pd(__m128d a, __m128d b) {
    return vreinterpretq_f64_u64(vandq_u64(vreinterpretq_u64_f64(a), vreinterpretq_u64_f64(b)));
}

/* ---- float compares: all ones or zero a lane; a NaN operand makes an ordered predicate false, an unordered one true ---- */
CSN_INLINE uint32x4_t csn_ord(__m128 a, __m128 b) { return vandq_u32(vceqq_f32(a, a), vceqq_f32(b, b)); }
CSN_INLINE __m128 _mm_cmpeq_ps(__m128 a, __m128 b) { return CSN_U(vceqq_f32(a, b)); }
CSN_INLINE __m128 _mm_cmplt_ps(__m128 a, __m128 b) { return CSN_U(vcltq_f32(a, b)); }
CSN_INLINE __m128 _mm_cmple_ps(__m128 a, __m128 b) { return CSN_U(vcleq_f32(a, b)); }
CSN_INLINE __m128 _mm_cmpgt_ps(__m128 a, __m128 b) { return CSN_U(vcgtq_f32(a, b)); }
CSN_INLINE __m128 _mm_cmpge_ps(__m128 a, __m128 b) { return CSN_U(vcgeq_f32(a, b)); }
CSN_INLINE __m128 _mm_cmpneq_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(vceqq_f32(a, b))); }
CSN_INLINE __m128 _mm_cmpnlt_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(vcltq_f32(a, b))); }
CSN_INLINE __m128 _mm_cmpnle_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(vcleq_f32(a, b))); }
CSN_INLINE __m128 _mm_cmpngt_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(vcgtq_f32(a, b))); }
CSN_INLINE __m128 _mm_cmpnge_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(vcgeq_f32(a, b))); }
CSN_INLINE __m128 _mm_cmpord_ps(__m128 a, __m128 b) { return CSN_U(csn_ord(a, b)); }
CSN_INLINE __m128 _mm_cmpunord_ps(__m128 a, __m128 b) { return CSN_U(vmvnq_u32(csn_ord(a, b))); }
CSN_INLINE __m128d _mm_cmpge_pd(__m128d a, __m128d b) { return vreinterpretq_f64_u64(vcgeq_f64(a, b)); }
CSN_INLINE __m128d _mm_cmple_pd(__m128d a, __m128d b) { return vreinterpretq_f64_u64(vcleq_f64(a, b)); }

/* AVX's VCMPPS predicates (also with SSE's 128-bit form, _mm_cmp_ps): the low four bits choose the relation, bit 4 only
   whether a quiet NaN signals, which these lanes do not show */
#define _CMP_EQ_OQ 0x00
#define _CMP_LT_OS 0x01
#define _CMP_LE_OS 0x02
#define _CMP_UNORD_Q 0x03
#define _CMP_NEQ_UQ 0x04
#define _CMP_NLT_US 0x05
#define _CMP_NLE_US 0x06
#define _CMP_ORD_Q 0x07
#define _CMP_EQ_UQ 0x08
#define _CMP_NGE_US 0x09
#define _CMP_NGT_US 0x0a
#define _CMP_FALSE_OQ 0x0b
#define _CMP_NEQ_OQ 0x0c
#define _CMP_GE_OS 0x0d
#define _CMP_GT_OS 0x0e
#define _CMP_TRUE_UQ 0x0f
#define _CMP_EQ_OS 0x10
#define _CMP_LT_OQ 0x11
#define _CMP_LE_OQ 0x12
#define _CMP_UNORD_S 0x13
#define _CMP_NEQ_US 0x14
#define _CMP_NLT_UQ 0x15
#define _CMP_NLE_UQ 0x16
#define _CMP_ORD_S 0x17
#define _CMP_EQ_US 0x18
#define _CMP_NGE_UQ 0x19
#define _CMP_NGT_UQ 0x1a
#define _CMP_FALSE_OS 0x1b
#define _CMP_NEQ_OS 0x1c
#define _CMP_GE_OQ 0x1d
#define _CMP_GT_OQ 0x1e
#define _CMP_TRUE_US 0x1f
CSN_INLINE __m128 _mm_cmp_ps(__m128 a, __m128 b, const int p) {
    const uint32x4_t ord = csn_ord(a, b), uno = vmvnq_u32(ord), eq = vceqq_f32(a, b);
    switch (p & 15) {
    case 0x0: return CSN_U(eq);                                       /* EQ, ordered */
    case 0x1: return CSN_U(vcltq_f32(a, b));                          /* LT */
    case 0x2: return CSN_U(vcleq_f32(a, b));                          /* LE */
    case 0x3: return CSN_U(uno);                                      /* UNORD */
    case 0x4: return CSN_U(vmvnq_u32(eq));                            /* NEQ, unordered: true for NaN */
    case 0x5: return CSN_U(vmvnq_u32(vcltq_f32(a, b)));               /* NLT */
    case 0x6: return CSN_U(vmvnq_u32(vcleq_f32(a, b)));               /* NLE */
    case 0x7: return CSN_U(ord);                                      /* ORD */
    case 0x8: return CSN_U(vorrq_u32(eq, uno));                       /* EQ or unordered */
    case 0x9: return CSN_U(vmvnq_u32(vcgeq_f32(a, b)));               /* NGE */
    case 0xa: return CSN_U(vmvnq_u32(vcgtq_f32(a, b)));               /* NGT */
    case 0xb: return _mm_setzero_ps();                                /* FALSE */
    case 0xc: return CSN_U(vandq_u32(vmvnq_u32(eq), ord));            /* NEQ, ordered: false for NaN */
    case 0xd: return CSN_U(vcgeq_f32(a, b));                          /* GE */
    case 0xe: return CSN_U(vcgtq_f32(a, b));                          /* GT */
    default: return CSN_U(vdupq_n_u32(0xffffffffu));                  /* TRUE */
    }
}

/* ---- masks ---- */
CSN_INLINE int _mm_movemask_ps(__m128 a) {
    static const int32_t pos[4] = {0, 1, 2, 3};
    const uint32x4_t s = vshrq_n_u32(CSN_F(a), 31);
    return (int)vaddvq_u32(vshlq_u32(s, vld1q_s32(pos)));
}
CSN_INLINE int _mm_movemask_pd(__m128d a) {
    const uint64x2_t s = vshrq_n_u64(vreinterpretq_u64_f64(a), 63);
    return (int)(vgetq_lane_u64(s, 0) | (vgetq_lane_u64(s, 1) << 1));
}
CSN_INLINE int _mm_movemask_epi8(__m128i a) {
    static const int8_t pos[16] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7};
    const uint8x16_t s = vshlq_u8(vshrq_n_u8(vreinterpretq_u8_s32(a), 7), vld1q_s8(pos));
    return (int)(vaddv_u8(vget_low_u8(s)) | ((unsigned)vaddv_u8(vget_high_u8(s)) << 8));
}
CSN_INLINE int _mm_testz_si128(__m128i a, __m128i b) {
    const uint64x2_t m = vreinterpretq_u64_s32(vandq_s32(a, b));
    return (vgetq_lane_u64(m, 0) | vgetq_lane_u64(m, 1)) == 0;
}

/* ---- rearrangements (immediates stay constants: macros over __builtin_shufflevector) ---- */
#define _MM_SHUFFLE(z, y, x, w) (((z) << 6) | ((y) << 4) | ((x) << 2) | (w))
#define _mm_shuffle_ps(a, b, imm)                                                                                       \
    ((__m128)__builtin_shufflevector((__m128)(a), (__m128)(b), (imm) & 3, ((imm) >> 2) & 3, 4 + (((imm) >> 4) & 3),     \
                                     4 + (((imm) >> 6) & 3)))
#define _mm_shuffle_epi32(a, imm)                                                                                       \
    ((__m128i)__builtin_shufflevector((__m128i)(a), (__m128i)(a), (imm) & 3, ((imm) >> 2) & 3, ((imm) >> 4) & 3,        \
                                      ((imm) >> 6) & 3))
#define _mm_shufflelo_epi16(a, imm)                                                                                     \
    (vreinterpretq_s32_s16(__builtin_shufflevector(vreinterpretq_s16_s32(a), vreinterpretq_s16_s32(a), (imm) & 3,       \
                                                   ((imm) >> 2) & 3, ((imm) >> 4) & 3, ((imm) >> 6) & 3, 4, 5, 6, 7)))
CSN_INLINE __m128 _mm_movehl_ps(__m128 a, __m128 b) { return vcombine_f32(vget_high_f32(b), vget_high_f32(a)); }
CSN_INLINE __m128 _mm_movelh_ps(__m128 a, __m128 b) { return vcombine_f32(vget_low_f32(a), vget_low_f32(b)); }
CSN_INLINE __m128 _mm_movehdup_ps(__m128 a) { return vtrn2q_f32(a, a); }   /* (1, 1, 3, 3) */
CSN_INLINE __m128 _mm_unpacklo_ps(__m128 a, __m128 b) { return vzip1q_f32(a, b); }
CSN_INLINE __m128 _mm_unpackhi_ps(__m128 a, __m128 b) { return vzip2q_f32(a, b); }
CSN_INLINE __m128i _mm_unpacklo_epi32(__m128i a, __m128i b) { return vzip1q_s32(a, b); }
CSN_INLINE __m128i _mm_unpacklo_epi64(__m128i a, __m128i b) {
    return vreinterpretq_s32_s64(vzip1q_s64(vreinterpretq_s64_s32(a), vreinterpretq_s64_s32(b)));
}
#define _MM_TRANSPOSE4_PS(row0, row1, row2, row3)                                                                       \
    do {                                                                                                                \
        __m128 csn_t0 = _mm_unpacklo_ps((row0), (row1)), csn_t1 = _mm_unpacklo_ps((row2), (row3));                      \
        __m128 csn_t2 = _mm_unpackhi_ps((row0), (row1)), csn_t3 = _mm_unpackhi_ps((row2), (row3));                      \
        (row0) = _mm_movelh_ps(csn_t0, csn_t1);                                                                         \
        (row1) = _mm_movehl_ps(csn_t1, csn_t0);                                                                         \
        (row2) = _mm_movelh_ps(csn_t2, csn_t3);                                                                         \
        (row3) = _mm_movehl_ps(csn_t3, csn_t2);                                                                         \
    } while (0)
/* (BLENDPS: bit i of imm takes lane i from b) */
#define _mm_blend_ps(a, b, imm)                                                                                         \
    ((__m128)__builtin_shufflevector((__m128)(a), (__m128)(b), ((imm) & 1) ? 4 : 0, ((imm) & 2) ? 5 : 1,                \
                                     ((imm) & 4) ? 6 : 2, ((imm) & 8) ? 7 : 3))
/* (BLENDVPS: lane from b where the mask's sign bit is set; the mask's other bits do not count) */
CSN_INLINE __m128 _mm_blendv_ps(__m128 a, __m128 b, __m128 m) {
    return vbslq_f32(vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_f32(m), 31)), b, a);
}
/* (EXTRACTPS: the lane's bits as an int) */
CSN_INLINE int _mm_extract_ps(__m128 a, const int i) {
    uint32_t v[4];
    vst1q_u32(v, CSN_F(a));
    return (int)v[i & 3];
}
CSN_INLINE int _mm_extract_epi32(__m128i a, const int i) {
    int32_t v[4];
    vst1q_s32(v, a);
    return v[i & 3];
}
CSN_INLINE int _mm_extract_epi16(__m128i a, const int i) {   /* (zero-extended) */
    uint16_t v[8];
    vst1q_u16(v, vreinterpretq_u16_s32(a));
    return (int)v[i & 7];
}
/* (INSERTPS: lane imm[7:6] of b into lane imm[5:4] of a, then the lanes set in imm[3:0] zeroed) */
CSN_INLINE __m128 _mm_insert_ps(__m128 a, __m128 b, const int imm) {
    float va[4], vb[4];
    vst1q_f32(va, a);
    vst1q_f32(vb, b);
    va[(imm >> 4) & 3] = vb[(imm >> 6) & 3];
    uint32_t u[4];
    memcpy(u, va, 16);
    for (int i = 0; i < 4; i++)
        if (imm & (1 << i)) u[i] = 0;
    return CSN_U(vld1q_u32(u));
}

/* ---- conversions ---- */
CSN_INLINE __m128 _mm_cvtepi32_ps(__m128i a) { return vcvtq_f32_s32(a); }   /* (rounded in the current mode, as CVTDQ2PS) */
CSN_INLINE __m128d _mm_cvtps_pd(__m128 a) { return vcvt_f64_f32(vget_low_f32(a)); }
CSN_INLINE __m128 _mm_cvtpd_ps(__m128d a) { return vcombine_f32(vcvt_f32_f64(a), vdup_n_f32(0.0f)); }   /* (lanes 2, 3 zero) */
CSN_INLINE __m128i _mm_cvtepu8_epi32(__m128i a) {
    return vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vget_low_u8(vreinterpretq_u8_s32(a))))));
}
CSN_INLINE __m128i _mm_cvtepu16_epi32(__m128i a) {
    return vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vreinterpretq_u16_s32(a))));
}

/* ---- integers ---- */
CSN_INLINE __m128i _mm_and_si128(__m128i a, __m128i b) { return vandq_s32(a, b); }
CSN_INLINE __m128i _mm_or_si128(__m128i a, __m128i b) { return vorrq_s32(a, b); }
CSN_INLINE __m128i _mm_xor_si128(__m128i a, __m128i b) { return veorq_s32(a, b); }
CSN_INLINE __m128i _mm_andnot_si128(__m128i a, __m128i b) { return vbicq_s32(b, a); }   /* (~a & b) */
CSN_INLINE __m128i _mm_add_epi32(__m128i a, __m128i b) { return vaddq_s32(a, b); }
CSN_INLINE __m128i _mm_sub_epi32(__m128i a, __m128i b) { return vsubq_s32(a, b); }
/* (PSLLD: a count above 31 gives zero; USHL by 32 or more does too) */
CSN_INLINE __m128i _mm_slli_epi32(__m128i a, const int n) {
    return n > 31 ? vdupq_n_s32(0) : vreinterpretq_s32_u32(vshlq_u32(vreinterpretq_u32_s32(a), vdupq_n_s32(n)));
}
CSN_INLINE __m128i _mm_cmpeq_epi32(__m128i a, __m128i b) { return vreinterpretq_s32_u32(vceqq_s32(a, b)); }
CSN_INLINE __m128i _mm_cmpgt_epi32(__m128i a, __m128i b) { return vreinterpretq_s32_u32(vcgtq_s32(a, b)); }   /* (signed) */
CSN_INLINE __m128i _mm_cmplt_epi32(__m128i a, __m128i b) { return vreinterpretq_s32_u32(vcltq_s32(a, b)); }
CSN_INLINE __m128i _mm_cmpeq_epi16(__m128i a, __m128i b) {
    return vreinterpretq_s32_u16(vceqq_s16(vreinterpretq_s16_s32(a), vreinterpretq_s16_s32(b)));
}
CSN_INLINE __m128i _mm_min_epu32(__m128i a, __m128i b) {
    return vreinterpretq_s32_u32(vminq_u32(vreinterpretq_u32_s32(a), vreinterpretq_u32_s32(b)));
}
CSN_INLINE __m128i _mm_max_epu32(__m128i a, __m128i b) {
    return vreinterpretq_s32_u32(vmaxq_u32(vreinterpretq_u32_s32(a), vreinterpretq_u32_s32(b)));
}
CSN_INLINE __m128i _mm_min_epu16(__m128i a, __m128i b) {
    return vreinterpretq_s32_u16(vminq_u16(vreinterpretq_u16_s32(a), vreinterpretq_u16_s32(b)));
}
CSN_INLINE __m128i _mm_max_epu16(__m128i a, __m128i b) {
    return vreinterpretq_s32_u16(vmaxq_u16(vreinterpretq_u16_s32(a), vreinterpretq_u16_s32(b)));
}
/* (PHMINPOSUW: lane 0 the least of the eight, bits 16-18 the index of its first, the rest zero) */
CSN_INLINE __m128i _mm_minpos_epu16(__m128i a) {
    uint16_t v[8];
    vst1q_u16(v, vreinterpretq_u16_s32(a));
    unsigned at = 0;
    for (unsigned i = 1; i < 8; i++)
        if (v[i] < v[at]) at = i;
    return vsetq_lane_s32((int32_t)(v[at] | (at << 16)), vdupq_n_s32(0), 0);
}

/* ---- MXCSR on FPCR (for save and restore: see the top) ---- */
CSN_INLINE uint64_t csn_get_fpcr(void) {
    uint64_t r;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(r));
    return r;
}
CSN_INLINE void csn_set_fpcr(uint64_t r) { __asm__ __volatile__("msr fpcr, %0" : : "r"(r) : "memory"); }
/* rounding: MXCSR.RC (bits 13-14) 0 nearest, 1 down, 2 up, 3 toward zero; FPCR.RMode (bits 22-23) 0 nearest, 1 up,
   2 down, 3 toward zero */
CSN_INLINE unsigned _mm_getcsr(void) {
    const uint64_t f = csn_get_fpcr();
    static const unsigned rc_of_rmode[4] = {0, 2, 1, 3};
    unsigned m = 0x1f80u | (rc_of_rmode[(f >> 22) & 3] << 13);   /* (exceptions masked, as on x86 by default) */
    if (f & (1u << 24)) m |= 0x8040u;                              /* (FZ: FTZ and DAZ) */
    return m;
}
CSN_INLINE void _mm_setcsr(unsigned m) {
    static const uint64_t rmode_of_rc[4] = {0, 2, 1, 3};
    uint64_t f = csn_get_fpcr() & ~((3ull << 22) | (1ull << 24));
    f |= rmode_of_rc[(m >> 13) & 3] << 22;
    if (m & 0x8040u) f |= 1ull << 24;
    csn_set_fpcr(f);
}

#undef CSN_F
#undef CSN_U
#endif
