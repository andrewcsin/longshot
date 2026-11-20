/* Native kernel for the cull loop of f_81b5a3c0, the capsule collidable (see cloth_cull.h).

   The loop, as the image has it (registers at its exit, 0x81b5a75c, are what the hook hands back):
     81b5a638  cmp w22,#1; tbz w24,#0 -> 81b5a6c0
     form A    b.lt 81b5a754; ldr x10,[x20,#0x40]; w8 = 0; w28 = 0; ldr x9,[x19,#0x20]; add x10,#4; ldur x26,[x29,#-8]
     81b5a660  add w8,#1; add x9,#16; cmp w22, w8, uxth; add x10,#16; b.le 81b5a75c
     81b5a674  cbnz w21 -> 81b5a6a4; ldp q1,q2,[sp,#0x90]; ldr q0,[x9]; fcmge v1 = v0 >= v1; fcmge v0 = v2 >= v0;
               and v0 = v0 & v1; dup v1 = v0.s[1]; dup v2 = v0.s[2]; and v1 = v1 & v2; and v0 = v1 & v0; fmov w11,s0;
               cbz w11 -> 81b5a660
     81b5a6a4  ldr s0,[x10]; fcmp s0,#0.0; b.eq 81b5a660; add w11,w28,#1; strh w8,[x0,w28,sxtw #1]; mov w28,w11; b 81b5a660
     form B    81b5a6c0 b.lt 81b5a754; ldr x9,[x20,#0xe8]; w28 = 0; w8 = 0; ldr x10,[x19,#0x20]; ldur x26,[x29,#-8]
     81b5a6e0  add w8,#1; add x10,#16; cmp w22, w8, uxth; add x9,#4; b.le 81b5a75c
     81b5a6f4  cbz w21 -> 81b5a704; mov w11,#1; cbnz w11 -> 81b5a738
     81b5a704  (the box test as above, on [x10]); cmp w11,#0; cset w11,ne; cbz w11 -> 81b5a6e0
     81b5a738  ldr w11,[x9]; and w11,w11,w23; cbz w11 -> 81b5a6e0; add w11,w28,#1; strh w8,[x0,w28,sxtw #1]; mov w28,w11
   The vector kernel: FCMGE of a lane is cmpleps with the operands swapped (ordered: false for a NaN) on the operands as
   FZ flushes them; IOC when any lane of the position or the box is a NaN, IDC when FZ flushed a lane (each test raises
   them again: ORed once). An inverse mass that is a NaN or a subnormal goes through arm_fcmp_zero_z, else FCMP raises
   nothing and Z is (the value == 0). The last test's v0, v1, v2 are made again at the end from its position. */
#include "cloth_cull.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

namespace {
inline uint32_t ld32u(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
inline void st16(uint8_t *p, uint32_t v) { const uint16_t h = (uint16_t)v; memcpy(p, &h, 2); }
}  // namespace

extern "C" void cloth_cull_81b5a3c0_scalar(ClothCull *k) {
    using namespace cw;
    const uint32_t fz = k->fz ? 1u : 0u;
    uint32_t fl = 0, count = 0, w11 = 0, lo[4] = {0, 0, 0, 0}, hi[4] = {0, 0, 0, 0};
    int w11_set = 0;
    if (k->test)
        for (int q = 0; q < 4; q++) lo[q] = ld32u(k->box + 4 * q), hi[q] = ld32u(k->box + 16 + 4 * q);
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->test) {
            uint32_t p[4], v0[4];
            for (int q = 0; q < 4; q++) p[q] = ld32u(k->pos + 16 * (size_t)i + 4 * q);
            for (int q = 0; q < 4; q++) {
                const uint32_t g1 = arm_fcmge(p[q], lo[q], fz, fl);   /* fcmge v1.4s, v0.4s, v1.4s */
                const uint32_t g2 = arm_fcmge(hi[q], p[q], fz, fl);   /* fcmge v0.4s, v2.4s, v0.4s */
                v0[q] = g2 & g1;
            }
            const uint32_t s12 = v0[1] & v0[2];
            for (int q = 0; q < 4; q++) k->v1[q] = s12, k->v2[q] = v0[2], k->v0[q] = s12 & v0[q];
            w11 = k->v0[0], w11_set = 1;
            if (!k->form_a) w11 = w11 != 0;   /* cmp w11,#0; cset w11,ne */
            if (!w11) continue;
        } else if (!k->form_a) {
            w11 = 1, w11_set = 1;
        }
        if (k->form_a) {
            const uint32_t im = ld32u(k->imass + 16 * (size_t)i);
            k->v0[0] = im, k->v0[1] = k->v0[2] = k->v0[3] = 0;
            if (arm_fcmp_zero_z(im, fz, fl)) continue;
        } else {
            w11 = ld32u(k->mask + 4 * (size_t)i) & k->bit, w11_set = 1;
            if (!w11) continue;
        }
        w11 = count + 1, w11_set = 1;
        st16(k->out + 2 * (size_t)count, i);
        count++;
    }
    k->count = count, k->w11 = w11, k->w11_set = w11_set, k->fpsr = fl;
}

#if KC_SIMD
namespace {
template <bool FA, bool TEST, bool FZ>
void cull(ClothCull *k) {
    const uint32_t n = k->n, bit = k->bit;
    const __m128i absm = _mm_set1_epi32(0x7fffffff), minn = _mm_set1_epi32(0x00800000);
    uint32_t fl = 0, count = 0, w11 = 0, last_im = 0;
    int w11_set = 0, v0_im = 0;
    __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps(), lastp = _mm_setzero_ps();
    __m128i nan_acc = _mm_setzero_si128(), sub_acc = _mm_setzero_si128();
    if (TEST) {
        lo = kc::ld4(k->box), hi = kc::ld4(k->box + 16);
        uint32_t bf = 0;   /* (the corners' own flags: every test raises them) */
        for (int q = 0; q < 4; q++) {
            uint32_t l = ld32u(k->box + 4 * q), h = ld32u(k->box + 16 + 4 * q);
            (void)cw::arm_fcmge(l, h, FZ ? 1u : 0u, bf);
        }
        fl |= bf;
        if (FZ) {   /* (the corners as FZ reads them) */
            const __m128i al = _mm_and_si128(_mm_castps_si128(lo), absm), ah = _mm_and_si128(_mm_castps_si128(hi), absm);
            const __m128i sl = _mm_and_si128(_mm_cmpgt_epi32(minn, al), _mm_cmpgt_epi32(al, _mm_setzero_si128()));
            const __m128i sh = _mm_and_si128(_mm_cmpgt_epi32(minn, ah), _mm_cmpgt_epi32(ah, _mm_setzero_si128()));
            lo = _mm_andnot_ps(_mm_castsi128_ps(_mm_and_si128(sl, absm)), lo);
            hi = _mm_andnot_ps(_mm_castsi128_ps(_mm_and_si128(sh, absm)), hi);
        }
    }
    const uint8_t *const pos = k->pos, *const imass = k->imass, *const mask = k->mask;
    uint8_t *const out = k->out;
    for (uint32_t i = 0; i < n; i++) {
        if (TEST) {
            __m128 p = kc::ld4(pos + 16 * (size_t)i);
            if (FZ) {
                const __m128i ap = _mm_and_si128(_mm_castps_si128(p), absm);
                const __m128i sp = _mm_and_si128(_mm_cmpgt_epi32(minn, ap), _mm_cmpgt_epi32(ap, _mm_setzero_si128()));
                sub_acc = _mm_or_si128(sub_acc, sp);
                p = _mm_andnot_ps(_mm_castsi128_ps(_mm_and_si128(sp, absm)), p);
            }
            nan_acc = _mm_or_si128(nan_acc, _mm_castps_si128(_mm_cmpunord_ps(p, p)));
            const __m128 ge = _mm_and_ps(_mm_cmple_ps(lo, p), _mm_cmple_ps(p, hi));
            lastp = p;
            const bool in = (_mm_movemask_ps(ge) & 7) == 7;
            w11 = FA ? (in ? 0xffffffffu : 0u) : (in ? 1u : 0u), w11_set = 1, v0_im = 0;
            if (!in) continue;
        } else if (!FA) {
            w11 = 1, w11_set = 1;
        }
        if (FA) {
            const uint32_t im = ld32u(imass + 16 * (size_t)i), am = im & 0x7fffffffu;
            last_im = im, v0_im = 1;
            const bool z = (am > 0x7f800000u || am - 1u < 0x007fffffu) ? cw::arm_fcmp_zero_z(im, FZ ? 1u : 0u, fl) : am == 0;
            if (z) continue;
        } else {
            w11 = ld32u(mask + 4 * (size_t)i) & bit, w11_set = 1;
            if (!w11) continue;
        }
        w11 = count + 1, w11_set = 1;
        st16(out + 2 * (size_t)count, i);
        count++;
    }
    if (TEST) {   /* (the last test's registers; n >= 1, so there was one) */
        const __m128 v0 = _mm_and_ps(_mm_cmple_ps(lastp, hi), _mm_cmple_ps(lo, lastp));
        const __m128 s1 = KC_SPLAT(v0, 1), s2 = KC_SPLAT(v0, 2), v1 = _mm_and_ps(s1, s2);
        kc::st4u(k->v1, v1), kc::st4u(k->v2, s2), kc::st4u(k->v0, _mm_and_ps(v1, v0));
        if (!_mm_testz_si128(nan_acc, nan_acc)) fl |= cw::IOC;
        if (FZ && !_mm_testz_si128(sub_acc, sub_acc)) fl |= cw::IDC;
    }
    if (FA && v0_im) k->v0[0] = last_im, k->v0[1] = k->v0[2] = k->v0[3] = 0;
    k->count = count, k->w11 = w11, k->w11_set = w11_set, k->fpsr = fl;
}
}  // namespace
#endif

extern "C" void cloth_cull_81b5a3c0(ClothCull *k) {
#if KC_SIMD
    const int sel = (k->form_a ? 4 : 0) | (k->test ? 2 : 0) | (k->fz ? 1 : 0);
    switch (sel) {
    case 0: return cull<false, false, false>(k);
    case 1: return cull<false, false, true>(k);
    case 2: return cull<false, true, false>(k);
    case 3: return cull<false, true, true>(k);
    case 4: return cull<true, false, false>(k);
    case 5: return cull<true, false, true>(k);
    case 6: return cull<true, true, false>(k);
    default: return cull<true, true, true>(k);
    }
#else
    cloth_cull_81b5a3c0_scalar(k);
#endif
}
