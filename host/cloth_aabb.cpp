/* Native kernel for the particle loop of f_81b38800, hclSimClothInstance::updateAabbs (see cloth_aabb.h).

   The loop, as the image has it (0x81b3893c .. 0x81b38a10; registers at its exit are what the hook hands back):
     81b3895c  ldr x14,[x9,#0x40]; movi v6 = 0.5; mov v5 = v0; ldr x11,[x9,#0xe8]; mov v4 = v1; fmov v7 = 1.5;
               ldr x12,[x20,#0x30]; mov v3 = v0; mov v2 = v1; ldr x13,[x20,#0x20]; add x14,x14,#4; b 0x81b389ac
     81b3898c  fmin v1,v1,v16; add x13,#16; fmax v0,v0,v16; add x12,#16; add x11,#4; subs w10,w10,#1; add x14,#16;
               b.eq 0x81b38a14
     81b389ac  ldr q16,[x13]; ldr w15,[x11]; cbnz w15 -> 81b389c4; ldr s17,[x14]; fcmp s17,#0.0; b.eq -> 81b3898c
     81b389c4  ldr q18,[x12]; fsub v19 = v16 - v18; fmul v17 = v19 * v6; fmul v19 = v19 * v7; fadd v17 = v18 + v17;
               fadd v18 = v18 + v19; fmin v4,v4,v17; fmax v5,v5,v17; fmin v4,v4,v18; fmax v5,v5,v18;
               tbz w15,#31 -> 81b3898c; fmin v2,v2,v17; fmax v3,v3,v17; fmin v2,v2,v18; fmax v3,v3,v18; b 81b3898c

   Two ways, both exact for every input:
   1. cloth_aabb_81b38800_scalar: every lane of every operation by the Arm's own (cloth_wlane.hpp), flags ORed: the
      reference, and what an x86-64 build without SSE4.1 runs.
   2. The SSE4.1 kernel runs the whole call on the vector path and then decides, from what it saw, whether that was the
      Arm's bits; when not it throws its result away and runs (1) from the start (no memory is written, so a call can be
      done again). The vector path is the Arm's when
      - lanes 0-2 of every position it read (cur of every particle, prev of every particle not skipped) are zero or in
        [2^-63, 2^63) (cloth_common.hpp's class). Then d = cur - prev is zero or a multiple of 2^-86 below 2^64, d*0.5 and
        d*1.5 are never tiny or infinite, and prev + d*0.5, prev + d*1.5 are multiples of 2^-87 below 2^65: IEEE gives the
        Arm's bits and raises nothing but IXC (the gate's). Every FMIN / FMAX operand of lanes 0-2 is then a plain value
        (not NaN, not subnormal), where the Arm's FMIN / FMAX is minps / maxps with the signed zeros' rule (fmin_v);
      - lane 3: either as lanes 0-2 (all four lanes in the class), or the fast way of cloth_wlane.hpp: the guest FPSR
        already holds IOC, OFC and UFC (the flags lane 3 could raise; IDC needs a subnormal operand under FZ, excluded
        next), every NaN read into lane 3 is the default NaN 0x7fc00000, and under FZ every lane 3 position read is zero,
        NaN, infinite or of magnitude at least 2^-100: then d.w is zero, NaN, infinite or a multiple of 2^-123, d.w*0.5 and
        d.w*1.5 multiples of 2^-124, the two sums too: nothing tiny, so FZ flushes nothing and IEEE gives the Arm's values;
        a NaN result is the default NaN on the Arm (an input's or an invalid operation's) and is made so here (w_canon);
      - every inverse mass the loop compares (mask 0) is plain: FCMP raises nothing and a zero of either sign skips;
      - the six boxes' start (the constant and its negation) holds no signalling NaN and, under FZ, no subnormal. Then the
        boxes never do (an FMIN / FMAX result is an operand, flushed under FZ, quieted), and FMIN / FMAX with a box first
        and a value as above second is: the box where it is a NaN (FPProcessNaNs: the first quiet NaN), else the value
        where that is a NaN, else minps / maxps with the zeros' rule (fmin_v / fmax_v). */
#include "cloth_aabb.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
constexpr uint32_t HALF = 0x3f000000u, ONE_HALF = 0x3fc00000u;

inline uint32_t ld32u(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
}  // namespace

extern "C" void cloth_aabb_81b38800_scalar(ClothAabb *a) {
    using namespace cw;
    const uint32_t fz = a->fz ? 1u : 0u;
    uint32_t fl = 0, b[6][4], v16[4] = {0, 0, 0, 0}, x15 = 0;
    for (int q = 0; q < 4; q++) {
        b[1][q] = b[2][q] = b[4][q] = a->init[q];
        b[0][q] = b[3][q] = b[5][q] = a->init[q] ^ 0x80000000u;   /* fneg v0.4s, v1.4s: the sign flipped, NaNs too */
    }
    for (uint32_t i = 0; i < a->n; i++) {
        const uint8_t *cp = a->cur + 16 * (size_t)i;
        uint32_t cur[4];
        for (int q = 0; q < 4; q++) cur[q] = ld32u(cp + 4 * q);
        const uint32_t m = ld32u(a->mask + 4 * (size_t)i);
        memcpy(v16, cur, 16), x15 = m;
        bool skip = false;
        if (m == 0) {
            const uint32_t im = ld32u(a->imass + 16 * (size_t)i);
            a->v17[0] = im, a->v17[1] = a->v17[2] = a->v17[3] = 0;   /* a single float loaded: the register's other bits zeroed */
            skip = arm_fcmp_zero_z(im, fz, fl);
        }
        if (!skip) {
            const uint8_t *pp = a->prev + 16 * (size_t)i;
            for (int q = 0; q < 4; q++) {
                const uint32_t p = ld32u(pp + 4 * q);
                const uint32_t d = arm_sub(cur[q], p, fz, fl);
                const uint32_t h = arm_mul(d, HALF, fz, fl), t = arm_mul(d, ONE_HALF, fz, fl);
                const uint32_t qv = arm_add(p, h, fz, fl), rv = arm_add(p, t, fz, fl);
                a->v19[q] = t, a->v17[q] = qv, a->v18[q] = rv;
                b[4][q] = arm_fmin(b[4][q], qv, fz, fl), b[5][q] = arm_fmax(b[5][q], qv, fz, fl);
                b[4][q] = arm_fmin(b[4][q], rv, fz, fl), b[5][q] = arm_fmax(b[5][q], rv, fz, fl);
                if (m >> 31) {
                    b[2][q] = arm_fmin(b[2][q], qv, fz, fl), b[3][q] = arm_fmax(b[3][q], qv, fz, fl);
                    b[2][q] = arm_fmin(b[2][q], rv, fz, fl), b[3][q] = arm_fmax(b[3][q], rv, fz, fl);
                }
            }
        }
        for (int q = 0; q < 4; q++) b[1][q] = arm_fmin(b[1][q], cur[q], fz, fl), b[0][q] = arm_fmax(b[0][q], cur[q], fz, fl);
    }
    memcpy(a->box, b, sizeof b), memcpy(a->v16, v16, 16);
    a->x15 = x15;
    a->fpsr = fl & ~IXC & ~a->fpsr_in;   /* (a flag the guest FPSR holds already changes nothing: reported as the vector path does) */
    a->slow = 1;
}

#if KC_SIMD
namespace {
/* FMIN / FMAX with the box first: the box where it is a NaN, else minps / maxps (the value where that is a NaN), the
   zeros' rule where the two compare equal (see the top) */
inline __m128 fmin_v(__m128 box, __m128 v) {
    const __m128 r = _mm_blendv_ps(_mm_min_ps(box, v), _mm_or_ps(box, v), _mm_cmpeq_ps(box, v));
    return _mm_blendv_ps(r, box, _mm_cmpunord_ps(box, box));
}
inline __m128 fmax_v(__m128 box, __m128 v) {
    const __m128 r = _mm_blendv_ps(_mm_max_ps(box, v), _mm_and_ps(box, v), _mm_cmpeq_ps(box, v));
    return _mm_blendv_ps(r, box, _mm_cmpunord_ps(box, box));
}
/* no signalling NaN, and under FZ no nonzero subnormal, in any lane */
inline bool box_start_ok(const uint32_t *v, uint32_t fz) {
    for (int q = 0; q < 4; q++) {
        const uint32_t m = v[q] & 0x7fffffffu;
        if (m > 0x7f800000u && !(m & 0x00400000u)) return false;
        if (fz && m - 1u < 0x007fffffu) return false;
    }
    return true;
}
}  // namespace
#endif

extern "C" void cloth_aabb_81b38800(ClothAabb *a) {
#if KC_SIMD
    const uint32_t fz = a->fz ? 1u : 0u, n = a->n;
    if (!box_start_ok(a->init, fz)) return cloth_aabb_81b38800_scalar(a);
    const __m128 half = _mm_castsi128_ps(_mm_set1_epi32((int)HALF)), one_half = _mm_castsi128_ps(_mm_set1_epi32((int)ONE_HALF));
    const __m128i canon = _mm_set1_epi32((int)cw::DEFAULT_NAN), absm = _mm_set1_epi32(0x7fffffff);
    __m128 b1 = ld4u(a->init);
    __m128 b0 = _mm_xor_ps(b1, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u)));
    __m128 b2 = b1, b4 = b1, b3 = b0, b5 = b0;
    __m128 v16 = _mm_setzero_ps(), v17 = ld4u(a->v17), v18 = ld4u(a->v18), v19 = ld4u(a->v19);
    Checks k;   /* (every position read: lanes 0-2 in the class; lane 3's smallest magnitude for the FZ rule) */
    k.reset();
    __m128i nan_key = _mm_setzero_si128();   /* (the largest |bits| of a lane 3 value that is not the default NaN) */
    uint32_t m = 0, im_bad = 0;
    const uint8_t *const cur = a->cur, *const prev = a->prev, *const mask = a->mask, *const imass = a->imass;
    for (uint32_t i = 0; i < n; i++) {
        const __m128 c = ld4(cur + 16 * (size_t)i);
        m = ld32u(mask + 4 * (size_t)i);
        k.add(c);
        nan_key = _mm_max_epu32(nan_key, _mm_andnot_si128(_mm_cmpeq_epi32(_mm_castps_si128(c), canon),
                                                          _mm_and_si128(_mm_castps_si128(c), absm)));
        bool skip = false;
        if (m == 0) {
            const uint32_t im = ld32u(imass + 16 * (size_t)i);
            v17 = _mm_castsi128_ps(_mm_cvtsi32_si128((int)im));
            const uint32_t am = im & 0x7fffffffu;
            im_bad |= am > 0x7f800000u || am - 1u < 0x007fffffu;   /* (a NaN or a subnormal: the Arm's way) */
            skip = am == 0;
        }
        if (!skip) {
            const __m128 p = ld4(prev + 16 * (size_t)i);
            k.add(p);
            nan_key = _mm_max_epu32(nan_key, _mm_andnot_si128(_mm_cmpeq_epi32(_mm_castps_si128(p), canon),
                                                              _mm_and_si128(_mm_castps_si128(p), absm)));
            const __m128 d = _mm_sub_ps(c, p);
            const __m128 t = cw::w_canon(_mm_mul_ps(d, one_half));
            const __m128 q = cw::w_canon(_mm_add_ps(p, _mm_mul_ps(d, half))), r = cw::w_canon(_mm_add_ps(p, t));
            b4 = fmin_v(fmin_v(b4, q), r);
            b5 = fmax_v(fmax_v(b5, q), r);
            if (m >> 31) {
                b2 = fmin_v(fmin_v(b2, q), r);
                b3 = fmax_v(fmax_v(b3, q), r);
            }
            v17 = q, v18 = r, v19 = t;
        }
        b1 = fmin_v(b1, c);
        b0 = fmax_v(b0, c);
        v16 = c;
    }
    /* (r is prev + t with t as w_canon left it: only a NaN's bits differ from the host's t, and a NaN t gives a NaN r
       either way, made the default NaN by w_canon as the Arm's is) */
    const int km = k.mask();
    bool ok = (km & 0x0fff) == 0x0fff && !im_bad;
    if (ok && km != 0xffff) {   /* lane 3 out of the class: the fast way of cloth_wlane.hpp, or not at all */
        ok = (a->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS && (uint32_t)_mm_extract_epi32(nan_key, 3) <= 0x7f800000u &&
             (!fz || (uint32_t)_mm_extract_epi32(k.mn, 3) >= 0x0d7fffffu);
    }
    if (!ok) return cloth_aabb_81b38800_scalar(a);
    st4u(a->box[0], b0), st4u(a->box[1], b1), st4u(a->box[2], b2), st4u(a->box[3], b3), st4u(a->box[4], b4), st4u(a->box[5], b5);
    st4u(a->v16, v16), st4u(a->v17, v17), st4u(a->v18, v18), st4u(a->v19, v19);
    a->x15 = m;
    a->fpsr = 0;
    a->slow = 0;
#else
    cloth_aabb_81b38800_scalar(a);
#endif
}
