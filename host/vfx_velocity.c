/* (longshot) f_8127a980 on host code, bit for bit the game's: the "initial velocity" particle module's per-particle
   emit callback (NintendoWare vfx3; its parameters by name: AllDirectionInitialVelocity, YAxisInitialDiffusionVelocity,
   InitialDiffusionVelocity, SpecifiedDirection, SpecifiedDirectionInitialVelocity, SpecifiedDirectionDispersionAngle,
   IsApplyingInWorldCoordinatesEnabled, InitialVelocityRandom). Wired by host/oot_vfx.c; the Unicorn proof is in the OoT-Modding
   tools (longshot-dev\vfx-rewrite-tools\exact_8127a980.py).

   What the routine does (x0 = the module, x1 = the per-particle context {+0 index, +8 attribute stream, +0x28 the
   particle record}, x2 = the emission arguments {+8 emitter set, +0x10 emitter, +0x18 random generator}):
     V = shapeDir * (allDir * set+0x3a0); when yAxis != 0, V.xz += normalize(pos.x, 0, pos.z) * yAxis (two random
     numbers in [-1, 1) in place of pos.xz when |pos.xz|^2 <= 2^-23); V += (2 r_i - 1) * diffusion_i; D =
     normalize(SpecifiedDirection) (in world mode through the inverse of the set's 3x3 and of the emitter's
     rotation-scale matrix: kernel 1's block); angle 0: V += D * speed (speed = dirVelocity * set+0x3a4); else a random
     direction in the cone around D (cos of the polar angle uniform in [1 - angle / 90, 1], azimuth 2 pi r, rotated
     from +Y onto D by the shortest-arc quaternion) times speed; V *= 1 - r * random% / 100; V is stored through the
     module's binding at +0x70 (f_8003d280: binding types 3 / 4 / 5 into the particle record, else f_812f0f60 into the
     attribute stream, compared first, with the stream's dirty index range); w0 = 1.

   Here: every float step of the game's, in its order, on SSE (FMADD / FMLA = fmadd, FMSUB / FMLS = fnmadd, FNMSUB =
   fmsub, FRSQRTS = fnmadd(a, b, 3) halved, FRECPS = fnmadd(a, b, 2), FRINTN = roundps to nearest even, FRINTA = trunc and
   a step away from zero at a half, FRSQRTE / FRECPE = Arm's tables), the lanes the game computes and throws away
   included; scalar steps the game does one after another on independent values (V's three components, the sine and
   cosine chains) side by side in the lanes of one vector, each lane with the game's operation and operands; the four
   getters and f_8003d280 / f_812f0f60 absorbed; the random generator's draws done here (TinyMT32 as
   nn::util::TinyMt::GenerateRandomU32 and the class's exact conversions) on a copy of its state, written back at the
   end; the game's stack frame (its saved registers, x30 unsigned as the lift stores it, and its locals as the game
   leaves them).

   The rule (host/vfx_kernels.c's): a call is taken only when every float loaded that an operation uses and every result
   of every float operation, all lanes, is zero or has a magnitude in [2^-63, 2^63). Then no result is tiny, infinite
   or NaN, IEEE binary32 with round to nearest gives the Arm bits with FPCR.FZ on or off, and the only flag the
   operations raise is IXC, which the gate (RECOMP_FPX_OPEN: FPCR 0 or FZ only, FPSR.IXC already set) requires set.
   Two flags it does reproduce: the cone's rotation when D points down (1 + D.y <= 0: the game's square root of a
   negative (IOC) or its divide by zero (DZC, and IOC for 0 / 0) in lanes it then replaces with {1, 0, 0, 0}), and the
   attribute stream's compare (the old value in the stream is anything: FZ flushes a subnormal one (IDC), a signalling
   NaN raises IOC). Everything that decides a decline is settled before the first write: a value outside the class, a
   guest range the host cannot reach, a generator that is not the image's TinyMt class (vtable 0x8489a3d8 with its slots
   as in the image), a changed constant of the image (checked once), the generator's state or the stack frame
   overlapping anything the routine reads, the Y-axis fallback's two random numbers both 0 (FRSQRTE(0): DZC, never
   seen), no FMA on the host (VV_NO_FMA: every call declined).

   Not reproduced: the 16- / 32-byte frames the generator's slot functions push below this routine's frame (the saved
   x29 and the signed x30: dead stack below SP once the routine returns), x1-x18 / v0-v7 / v16-v31 (dead at the only call
   site, f_812618c0 at 0x81261da8, which sets NZCV itself before reading it; NZCV is reproduced anyway).

   Copied from host/vfx_kernels.c (static there): the K class accumulator (here with its zero test folded into the
   minimum, the same decision in fewer steps) and its k_* helpers, the vector helpers, the
   world block of vfx_gravity_81281850 (0x812818ec..0x81281d5c, which this routine repeats instruction for instruction at
   0x8127ab6c..0x8127b01c) and the Arm FRECPE (vfx_frecpe32, as vv_frecpe32). The FRSQRTE table is Arm's
   RecipSqrtEstimate, built once at the first call. */
#include <stdint.h>
#include <string.h>
#if defined(VFX_VELOCITY_TEST)   /* (tests/test_vfx_velocity.py: its own Ctx, memory and gate) */
#include "vfx_velocity_test.h"
#elif defined(VFX_VELOCITY_STANDALONE)   /* (the offline harness: its own memory) */
#include "a64.h"
#ifndef VV_RANGE_FN   /* (the bench gives an inline one, as hos.h's hos_guest_range is) */
void *vfx_guest_range(uint64_t a, uint64_t n);
#define VV_RANGE_FN vfx_guest_range
#endif
#ifndef VV_MARK   /* (the bench marks the pages as the lifted stores do) */
#define VV_MARK(p, n) ((void)0)
#endif
#else
#include "hos.h"
#define VV_RANGE_FN hos_guest_range
#define VV_MARK HOS_WRITTEN
#endif
#include "vfx_velocity.h"
#if defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#define VV_VECTOR 1
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#define VV_UNUSED __attribute__((unused))   /* (helpers of the vector path: unused without SSE4.1 + FMA) */

VV_UNUSED static inline uint32_t bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
VV_UNUSED static inline float flt(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
VV_UNUSED static inline uint8_t *vv_range(uint64_t a, uint64_t n) { return (uint8_t *)VV_RANGE_FN(a, n); }

/* ---- the pieces ------------------------------------------------------------------------------------------------- */
/* Arm FRSQRTE, single precision, positive normal x (Arm ARM FPRSqrtEstimate / RecipSqrtEstimate without FEAT_RPRES):
   scaled = '1':fraction<22:15> for an even biased exponent, '01':fraction<22:16> for an odd one; the estimate's 8
   fraction bits from RecipSqrtEstimate; exponent (380 - exp) / 2. */
/* vv_rsq[idx]: for idx >= 256 (odd exponent, 0.25 <= x < 0.5) a = 2 * (128 + ((idx & 0xff) >> 1)) + 1, else (even,
   0.5 <= x < 1) a = 2 * ((256 + idx) | 1); b the least integer >= 512 with a * (b + 1)^2 >= 2^28; the entry
   ((b + 1) / 2) & 0xff. Written out (tests/test_vfx_velocity.py checks the estimate against Arm's pseudo-code). */
static const uint8_t vv_rsq[512] = {
    105, 105, 104, 104, 103, 103, 101, 101, 100, 100, 99, 99, 97, 97, 96, 96, 95, 95, 93, 93, 92, 92, 91, 91,
    90, 90, 88, 88, 87, 87, 86, 86, 85, 85, 84, 84, 82, 82, 81, 81, 80, 80, 79, 79, 78, 78, 77, 77,
    76, 76, 75, 75, 74, 74, 72, 72, 71, 71, 70, 70, 69, 69, 68, 68, 67, 67, 66, 66, 65, 65, 64, 64,
    63, 63, 62, 62, 61, 61, 60, 60, 60, 60, 59, 59, 58, 58, 57, 57, 56, 56, 55, 55, 54, 54, 53, 53,
    52, 52, 51, 51, 51, 51, 50, 50, 49, 49, 48, 48, 47, 47, 46, 46, 46, 46, 45, 45, 44, 44, 43, 43,
    42, 42, 42, 42, 41, 41, 40, 40, 39, 39, 38, 38, 38, 38, 37, 37, 36, 36, 35, 35, 35, 35, 34, 34,
    33, 33, 33, 33, 32, 32, 31, 31, 30, 30, 30, 30, 29, 29, 28, 28, 28, 28, 27, 27, 26, 26, 26, 26,
    25, 25, 24, 24, 24, 24, 23, 23, 22, 22, 22, 22, 21, 21, 20, 20, 20, 20, 19, 19, 19, 19, 18, 18,
    17, 17, 17, 17, 16, 16, 16, 16, 15, 15, 14, 14, 14, 14, 13, 13, 13, 13, 12, 12, 11, 11, 11, 11,
    10, 10, 10, 10, 9, 9, 9, 9, 8, 8, 8, 8, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 4, 4,
    4, 4, 3, 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 255, 255, 253, 253, 251, 251, 249, 249,
    247, 247, 245, 245, 243, 243, 242, 242, 240, 240, 238, 238, 236, 236, 234, 234, 233, 233, 231, 231, 229, 229, 228, 228,
    226, 226, 224, 224, 223, 223, 221, 221, 219, 219, 218, 218, 216, 216, 215, 215, 213, 213, 212, 212, 210, 210, 209, 209,
    207, 207, 206, 206, 204, 204, 203, 203, 201, 201, 200, 200, 198, 198, 197, 197, 196, 196, 194, 194, 193, 193, 192, 192,
    190, 190, 189, 189, 188, 188, 186, 186, 185, 185, 184, 184, 183, 183, 181, 181, 180, 180, 179, 179, 178, 178, 176, 176,
    175, 175, 174, 174, 173, 173, 172, 172, 170, 170, 169, 169, 168, 168, 167, 167, 166, 166, 165, 165, 164, 164, 163, 163,
    162, 162, 160, 160, 159, 159, 158, 158, 157, 157, 156, 156, 155, 155, 154, 154, 153, 153, 152, 152, 151, 151, 150, 150,
    149, 149, 148, 148, 147, 147, 146, 146, 145, 145, 144, 144, 143, 143, 142, 142, 141, 141, 140, 140, 140, 140, 139, 139,
    138, 138, 137, 137, 136, 136, 135, 135, 134, 134, 133, 133, 132, 132, 131, 131, 131, 131, 130, 130, 129, 129, 128, 128,
    127, 127, 126, 126, 126, 126, 125, 125, 124, 124, 123, 123, 122, 122, 121, 121, 121, 121, 120, 120, 119, 119, 118, 118,
    118, 118, 117, 117, 116, 116, 115, 115, 114, 114, 114, 114, 113, 113, 112, 112, 111, 111, 111, 111, 110, 110, 109, 109,
    109, 109, 108, 108, 107, 107, 106, 106,
};
uint32_t vfx_velocity_frsqrte32(uint32_t u) {
    const uint32_t e = (u >> 23) & 0xff, f = u & 0x7fffffu;
    return (((380u - e) >> 1) << 23) | ((uint32_t)vv_rsq[((e & 1u) << 8) | (f >> 15)] << 15);
}

/* Arm FRECPE (single precision) of a normal x whose reciprocal is normal: vfx_kernels.c's vfx_frecpe32 */
VV_UNUSED static inline uint32_t vv_frecpe32(uint32_t x) {
    const uint32_t exp = (x >> 23) & 0xff;
    uint32_t a = 256u | ((x >> 15) & 0xffu);
    a = a * 2 + 1;
    const uint32_t b = (1u << 19) / a;
    const uint32_t r = (b + 1) / 2;
    const uint32_t rexp = 253u - exp;
    return (x & 0x80000000u) | (rexp << 23) | ((r & 0xffu) << 15);
}

/* nn::util::TinyMt::GenerateRandomU32 (f_850438b0) on the state words s[0..3]: TinyMT32 with mat1 0x8f7011ee, mat2
   0xfc78ff1f, tmat 0x3793fdff, in its instruction order */
uint32_t vfx_velocity_tinymt32(uint32_t s[4]) {
    const uint32_t s0 = s[0], s1 = s[1], s2 = s[2], s3 = s[3];
    uint32_t x = (s0 & 0x7fffffffu) ^ (s1 ^ s2);
    x ^= x << 1;
    const uint32_t y = (s3 ^ (s3 >> 1)) ^ x;
    uint32_t n2 = x ^ (y << 10), n1 = s2;
    if (y & 1) n1 ^= 0x8f7011eeu, n2 ^= 0xfc78ff1fu;
    s[0] = s1, s[1] = n1, s[2] = n2, s[3] = y;
    const uint32_t t1 = s1 + (n2 >> 8);
    const uint32_t t0 = t1 ^ y;
    return (t1 & 1) ? t0 ^ 0x3793fdffu : t0;
}
/* slot 0x20 (f_814e6a70): ucvtf s0, (u32 >> 8), #24: m * 2^-24, exact, no flag */
VV_UNUSED static inline float vv_draw20(uint32_t s[4]) { return (float)(vfx_velocity_tinymt32(s) >> 8) * 0x1p-24f; }
/* slot 0x28 (f_814e6ac0): slot 0x20 through the table, then fmadd s0, s0, 2.0, -1.0: exact (2m - 2^24 fits) */
VV_UNUSED static inline float vv_draw28(uint32_t s[4]) { return vv_draw20(s) * 2.0f - 1.0f; }

#ifdef VV_VECTOR
uint32_t vfx_velocity_frinta32(uint32_t xb) {
    /* FRINTA: to integral, ties away from zero (roundss has no such mode): t = trunc(x); x - t is exact; a step of one
       away from zero when |x - t| >= 0.5 (|t| < 2^23 there: exact). NaN / infinity: as given (not used). */
    const float x = flt(xb);
    if ((xb & 0x7f800000u) == 0x7f800000u) return xb;
    float t = _mm_cvtss_f32(_mm_round_ss(_mm_setzero_ps(), _mm_set_ss(x), _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC));
    const float d = x - t;
    if ((bits(d) & 0x7fffffffu) >= 0x3f000000u) t = t + ((xb & 0x80000000u) ? -1.0f : 1.0f);
    return bits(t);
}
#else
uint32_t vfx_velocity_frinta32(uint32_t xb) { return xb; }   /* (no SSE4.1: every call is declined anyway) */
#endif

/* Lane selectors and IEEE-754 vectors required by the operations below; validate them against the player's image. */
static int g_vv_consts;   /* 0 not looked at, 1 equal, -1 different or unreachable */
void vfx_velocity_reset_consts(void) { __atomic_store_n(&g_vv_consts, 0, __ATOMIC_RELAXED); }
#define VV_LANE(n) ((uint32_t)(4 * (n)) * 0x01010101u + 0x03020100u)
static const struct { uint32_t at, w0, w1, w2, w3; uint32_t n; } VV_CONSTS[] = {
    /* tbl indices: lane pairs (4 index bytes a lane) */
    {0x83ca3040u, VV_LANE(1), VV_LANE(2), 0, 0, 8}, {0x83ca3180u, VV_LANE(0), VV_LANE(3), 0, 0, 8},
    {0x83ca30f8u, VV_LANE(2), VV_LANE(0), 0, 0, 8}, {0x83ca35d8u, VV_LANE(1), VV_LANE(3), 0, 0, 8},
    {0x83ca3210u, VV_LANE(2), VV_LANE(2), 0, 0, 8}, {0x83ca3618u, VV_LANE(0), VV_LANE(6), 0, 0, 8},
    {0x83ca3448u, VV_LANE(4), VV_LANE(1), 0, 0, 8}, {0x83ca3620u, VV_LANE(2), VV_LANE(5), 0, 0, 8},
    {0x83ca30b8u, VV_LANE(7), VV_LANE(7), 0, 0, 8}, {0x83ca3320u, VV_LANE(0), VV_LANE(4), 0, 0, 8},
    {0x83ca3700u, VV_LANE(5), VV_LANE(3), 0, 0, 8}, {0x83ca3100u, VV_LANE(6), VV_LANE(1), 0, 0, 8},
    {0x83ca3048u, VV_LANE(7), VV_LANE(3), 0, 0, 8}, {0x83ca37c8u, VV_LANE(4), VV_LANE(5), 0, 0, 8},
    {0x83ca2fe0u, VV_LANE(2), VV_LANE(3), 0, 0, 8},
    /* vectors: {-1, 0}, {1, 0}, {-1, 1, 0, 0}, {1, -1, 0, 0}, up {0, 1, 0, 0}, {1, 0, 0, 0}, {1, 1, 1, 0} */
    {0x83ca33e0u, 0xbf800000u, 0, 0, 0, 8}, {0x83ca3138u, 0x3f800000u, 0, 0, 0, 8},
    {0x83e3ff70u, 0xbf800000u, 0x3f800000u, 0, 0, 16}, {0x83e412b0u, 0x3f800000u, 0xbf800000u, 0, 0, 16},
    {0x83e414a0u, 0, 0x3f800000u, 0, 0, 16}, {0x83e40760u, 0x3f800000u, 0, 0, 0, 16},
    {0x83e416e0u, 0x3f800000u, 0x3f800000u, 0x3f800000u, 0, 16}};
#undef VV_LANE
VV_UNUSED static int vv_consts_ok(void) {
    int st = __atomic_load_n(&g_vv_consts, __ATOMIC_RELAXED);
    if (st == 0) {
        st = 1;
        for (size_t i = 0; i < sizeof VV_CONSTS / sizeof VV_CONSTS[0]; i++) {
            const uint32_t w[4] = {VV_CONSTS[i].w0, VV_CONSTS[i].w1, VV_CONSTS[i].w2, VV_CONSTS[i].w3};
            const uint8_t *p = vv_range(VV_CONSTS[i].at, VV_CONSTS[i].n);
            if (!p || memcmp(p, w, VV_CONSTS[i].n)) st = -1;
        }
        __atomic_store_n(&g_vv_consts, st, __ATOMIC_RELAXED);
    }
    return st == 1;
}

#ifdef VV_VECTOR
typedef __m128 V;

/* ---- the class accumulators (host/vfx_kernels.c's, with the zero test folded into the minimum: |x| - 1 wraps to the
   largest value for a zero, so the minimum of |x| - 1 sees only the nonzero values; done when it is >= 2^-63's bits - 1
   and the maximum of |x| is below 2^63's) and the vector helpers (copied from host/vfx_kernels.c, static there) ---- */
typedef struct K { __m128i lo, hi; } K;
static inline void k_init(K *k) { k->lo = _mm_set1_epi32(-1), k->hi = _mm_setzero_si128(); }
static inline V k_c(K *k, V v) {
    const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    k->lo = _mm_min_epu32(k->lo, _mm_add_epi32(a, _mm_set1_epi32(-1))), k->hi = _mm_max_epu32(k->hi, a);
    return v;
}
static inline float k_c1(K *k, float f) { k_c(k, _mm_set_ss(f)); return f; }
static inline int k_ok(const K *k) {
    const __m128i l = _mm_min_epu32(k->lo, _mm_shuffle_epi32(k->lo, 0x4e)), h = _mm_max_epu32(k->hi, _mm_shuffle_epi32(k->hi, 0x4e));
    const uint32_t mn = (uint32_t)_mm_cvtsi128_si32(_mm_min_epu32(l, _mm_shuffle_epi32(l, 0xb1)));
    const uint32_t mx = (uint32_t)_mm_cvtsi128_si32(_mm_max_epu32(h, _mm_shuffle_epi32(h, 0xb1)));
    return mn >= 0x1fffffffu && mx < 0x5f000000u;
}
static inline V v_z(void) { return _mm_setzero_ps(); }
static inline V v_dupb(uint32_t b) { return _mm_castsi128_ps(_mm_set1_epi32((int)b)); }
#define V_DUP(L, v) _mm_shuffle_ps((v), (v), (L) * 0x55)
#define V_LANE(L, v) ((uint32_t)_mm_extract_ps((v), (L)))
#define V_TBL(A, B, n) _mm_shuffle_ps((n), _mm_setzero_ps(), _MM_SHUFFLE(0, 0, (B), (A)))
/* lanes a, b of x then c, d of y */
#define SHUF(x, y, a, b, c, d) _mm_shuffle_ps((x), (y), _MM_SHUFFLE((d), (c), (b), (a)))
static inline V v_hi(V d, V n) { return _mm_movelh_ps(d, n); }
static inline V v_zip1(V a, V b) { return _mm_unpacklo_ps(a, b); }
static inline V v_zip2(V a, V b) { return _mm_unpackhi_ps(a, b); }
static inline V v_bic(V a, V m) { return _mm_andnot_ps(m, a); }
static inline V v_mvn(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32(-1))); }
static inline V v_sel(V m, V t, V f) { return _mm_or_ps(_mm_and_ps(m, t), _mm_andnot_ps(m, f)); }
static inline V v_fneg(V a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
static inline V v_fcmeq0(V a) { return _mm_cmpeq_ps(a, _mm_setzero_ps()); }
static inline V v_fcmgt(V a, V b) { return _mm_cmpgt_ps(a, b); }
static inline float lane(V v, int L) { return flt(L == 0 ? V_LANE(0, v) : L == 1 ? V_LANE(1, v) : L == 2 ? V_LANE(2, v) : V_LANE(3, v)); }

static inline V k_fmul(K *k, V a, V b) { return k_c(k, _mm_mul_ps(a, b)); }
static inline V k_fadd(K *k, V a, V b) { return k_c(k, _mm_add_ps(a, b)); }
static inline V k_fsub(K *k, V a, V b) { return k_c(k, _mm_sub_ps(a, b)); }
static inline V k_fmla(K *k, V d, V a, V b) { return k_c(k, _mm_fmadd_ps(a, b, d)); }
static inline V k_fmls(K *k, V d, V a, V b) { return k_c(k, _mm_fnmadd_ps(a, b, d)); }
static inline V k_faddp(K *k, V a, V b) { return k_c(k, _mm_hadd_ps(a, b)); }
static inline V k_frecps(K *k, V a, V b) { return k_c(k, _mm_fnmadd_ps(a, b, _mm_set1_ps(2.0f))); }
static inline V k_frintn(K *k, V a) { return k_c(k, _mm_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC)); }
static inline float k_mul1(K *k, float a, float b) { return k_c1(k, a * b); }
static inline float k_fma1(K *k, float d, float a, float b) {   /* d + a*b, one rounding (FMADD) */
    return k_c1(k, _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(d))));
}
/* ---- this routine's own: the scalar steps it adds to kernel 1's ---- */
static inline float k_add1(K *k, float a, float b) { return k_c1(k, a + b); }
static inline float k_sub1(K *k, float a, float b) { return k_c1(k, a - b); }
static inline float k_div1(K *k, float a, float b) { return k_c1(k, a / b); }
static inline float k_fms1(K *k, float d, float a, float b) {   /* d - a*b, one rounding (FMSUB) */
    return k_c1(k, _mm_cvtss_f32(_mm_fnmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(d))));
}
static inline float k_sqrt1(K *k, float a) { return k_c1(k, _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(a)))); }
/* FRSQRTS: (3 - a*b) / 2 rounded once; the halving of the rounded value is exact in the class */
static inline V k_frsqrts(K *k, V a, V b) { return k_c(k, _mm_mul_ps(_mm_fnmadd_ps(a, b, _mm_set1_ps(3.0f)), _mm_set1_ps(0.5f))); }

/* 0x8127aa8c / 0x8127ab30: e = FRSQRTE(x); t = x*e; e = e * FRSQRTS(e, t); t = x*e; e = e * FRSQRTS(e, t), on four equal
   lanes x (> 0 here: the zero mask the game applies after is all clear) */
static inline V vv_rsqrt2(K *k, V x) {
    V e = k_c(k, v_dupb(vfx_velocity_frsqrte32(V_LANE(0, x))));
    V t = k_fmul(k, x, e);
    t = k_frsqrts(k, e, t);
    e = k_fmul(k, e, t);
    t = k_fmul(k, x, e);
    t = k_frsqrts(k, e, t);
    return k_fmul(k, e, t);
}

static inline uint64_t rd64(const uint8_t *p, size_t o) { uint64_t v; memcpy(&v, p + o, 8); return v; }
static inline uint32_t rd32(const uint8_t *p, size_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline float rdf(const uint8_t *p, size_t o) { float v; memcpy(&v, p + o, 4); return v; }
static inline V ld16(const uint8_t *p) { return _mm_loadu_ps((const float *)p); }
static inline V ld12(const uint8_t *p) {   /* three floats, lane 3 zero (no read past them) */
    return _mm_insert_ps(_mm_castpd_ps(_mm_load_sd((const double *)p)), _mm_load_ss((const float *)(p + 8)), 0x20);
}
static inline void put8(uint8_t *b, size_t o, uint64_t v) { memcpy(b + o, &v, 8); }
static inline void putv(uint8_t *b, size_t o, V v) { _mm_storeu_ps((float *)(b + o), v); }

/* ---- the world block, 0x8127ab6c..0x8127b01c: kernel 1's (vfx_kernels.c, vfx_gravity_81281850's world == 1 branch),
   statement for statement, with the routine's direction d (x29-0x60) in place of the gravity vector. em = the emitter
   set's rows (+0x70..+0xa0), gq = [[0x84cad728]+0x30], t1 / t2 = the sine / cosine coefficients, es = emitter+0x530..
   +0x554, psc / prb / prr its scale, base and rate. Out: the transformed direction (4 lanes) and the frame's spills.
   0 when the determinant is outside the class or zero (the game's FRECPE(0): DZC). */
typedef struct { V st30, st40, st50, st60; float sx, sy, sz; } VvWorld;
static int vv_world(K *kk, V dv, const uint8_t *em, const uint8_t *gq, const uint8_t *t1, const uint8_t *t2,
                    const uint8_t *es, const uint8_t *psc, const uint8_t *prb, const uint8_t *prr, VvWorld *wo, V *out) {
#define k (*kk)
#define T10(n) V_TBL(1, 2, n)
#define T11(n) V_TBL(0, 3, n)
#define T12(n) V_TBL(2, 0, n)
#define T13(n) V_TBL(1, 3, n)
    V v0 = k_c(&k, ld16(em)), v1 = k_c(&k, ld16(em + 0x10)), v2 = k_c(&k, ld16(em + 0x20)), v3, v4, v5, v6, v7, v16, v17;
    const V SV4 = k_c(&k, ld16(gq));
    /* ---- 8127aba4: the emitter set matrix's 3x3 inverse by cofactors ---- */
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
    if ((det1 & 0x7fffffffu) == 0) return 0;   /* FRECPE(0): DZC and infinities */
    if ((det1 & 0x7fffffffu) - 0x20000000u >= 0x3f000000u) return 0;
    v4 = k_c(&k, v_dupb(vv_frecpe32(det1)));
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
    wo->st30 = v2, wo->st40 = v1;
    v1 = v_bic(v0, v3);
    v0 = v_bic(v4, v3);
    wo->st50 = v0, wo->st60 = v1;
    /* ---- 8127accc: f_8003d210 (the scale) / f_8003d240 (the rotation = base + k * rate, fused) ---- */
    const float sx = k_c1(&k, rdf(psc, 0)), sy = k_c1(&k, rdf(psc, 4)), sz = k_c1(&k, rdf(psc, 8));
    wo->sx = sx, wo->sy = sy, wo->sz = sz;
    const float k0 = k_c1(&k, rdf(es, 0x18)), k1 = k_c1(&k, rdf(es, 0x1c)), k2 = k_c1(&k, rdf(es, 0x20));
    const float b0 = k_c1(&k, rdf(prb, 0)), b1 = k_c1(&k, rdf(prb, 4)), b2 = k_c1(&k, rdf(prb, 8));
    const float e0 = k_c1(&k, rdf(prr, 0)), e1 = k_c1(&k, rdf(prr, 4)), e2 = k_c1(&k, rdf(prr, 8));
    float a0 = k_fma1(&k, b0, k0, e0), a1 = k_fma1(&k, b1, k1, e1), a2 = k_fma1(&k, b2, k2, e2);
    /* ---- 8127ace0: degrees to radians, then sine and cosine of the three angles ---- */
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
    /* ---- 8127ae20: the rotation and scale matrix ---- */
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
    if ((det2 & 0x7fffffffu) == 0) return 0;
    if ((det2 & 0x7fffffffu) - 0x20000000u >= 0x3f000000u) return 0;
    v3 = k_c(&k, v_dupb(vv_frecpe32(det2)));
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
    v4 = SV4, v5 = dv;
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
    /* ---- 8127afe8: u = Minv * d + MinvT, then d' = Ainv * u + AinvT ---- */
    v3 = wo->st30, v6 = wo->st40;
    v3 = k_fmul(&k, v3, V_DUP(0, v5));
    v3 = k_fmla(&k, v3, v6, V_DUP(1, v5));
    v6 = wo->st60;
    v3 = k_fmla(&k, v3, v6, V_DUP(2, v5));
    v5 = wo->st50;
    v3 = k_fadd(&k, v3, v5);
    v4 = k_fmul(&k, v4, V_DUP(0, v3));
    v4 = k_fmla(&k, v4, v2, V_DUP(1, v3));
    v4 = k_fmla(&k, v4, v1, V_DUP(2, v3));
    *out = k_fadd(&k, v4, v0);
    return 1;
#undef T10
#undef T11
#undef T12
#undef T13
#undef k
}

/* FCMP old, new as f_812f0f60 does it (new is in the class): FZ flushes a subnormal old value (IDC); a NaN is unordered
   (IOC when signalling). 1 when not equal. */
static inline int vv_ne(uint32_t a, uint32_t b, int fz, uint32_t *fl) {
    if (fz && !(a & 0x7f800000u) && (a & 0x7fffffu)) a &= 0x80000000u, *fl |= 0x80u;
    if ((a & 0x7f800000u) == 0x7f800000u && (a & 0x7fffffu)) {
        if (!(a & 0x400000u)) *fl |= 1u;
        return 1;
    }
    return !(a == b || !((a | b) & 0x7fffffffu));
}

#endif   /* VV_VECTOR */

int vfx_velocity_8127a980(Ctx *c, int *why, int *path) {
    if (path) *path = 0;
#ifndef VV_VECTOR
    (void)c;
    return *why = VV_NO_FMA, 0;
#else
    if (!RECOMP_FPX_OPEN(c)) return *why = VV_FPX, 0;
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], sp = c->x[31];
    const int fz = (int)((c->fpcr >> 24) & 1);
    int pth = 0;
    uint32_t fl = 0;   /* FPSR bits the call raises besides IXC */
    K k;
    k_init(&k);
    /* ---- the reads at entry (every one before the first call in the game) ---- */
    const uint8_t *S = vv_range(x0 + 0x30, 0x58), *CX = vv_range(x1, 0x30), *XB = vv_range(x2 + 8, 0x18);
    uint8_t *Fp = vv_range(sp - 0x120, 0x120);
    if (!S || !CX || !XB || !Fp) return *why = VV_RANGE, 0;
    const uint64_t p30 = rd64(S, 0), p38 = rd64(S, 8), p40 = rd64(S, 0x10), p48 = rd64(S, 0x18), p50 = rd64(S, 0x20),
                   p58 = rd64(S, 0x28), p68 = rd64(S, 0x38);
    const uint8_t world = S[0x30];
    const uint64_t bind_off = rd64(S, 0x48);   /* self+0x70: the output binding (+8 offset, +0x14 type) */
    const uint32_t bind_type = rd32(S, 0x54);
    const int32_t idx = (int32_t)rd32(CX, 0);
    const uint64_t A = rd64(CX, 8), rec = rd64(CX, 0x28);
    const uint64_t ES = rd64(XB, 0), EM = rd64(XB, 8), RNG = rd64(XB, 0x10);
    const uint8_t *R = vv_range(rec, 0x24), *ESp = vv_range(ES + 0x3a0, 8), *RO = vv_range(RNG, 0x18);
    const uint8_t *P30 = vv_range(p30, 12), *P38 = vv_range(p38, 4), *P40 = vv_range(p40, 4), *P48 = vv_range(p48, 12),
                  *P50 = vv_range(p50, 4), *P58 = vv_range(p58, 4), *P68 = vv_range(p68, 4);
    if (!R || !ESp || !RO || !P30 || !P38 || !P40 || !P48 || !P50 || !P58 || !P68) return *why = VV_RANGE, 0;
    /* the generator: the image's TinyMt class only (slot 0x20 always; slot 0x28 in the Y-axis fallback, below) */
    const uint64_t vptr = rd64(RO, 0);
    const uint8_t *VT = vv_range(vptr + 0x20, 0x10);
    if (vptr != 0x8489a3d8u || !VT || rd64(VT, 0) != 0x814e6a70u) return *why = VV_RNG, 0;
    uint32_t st[4];
    memcpy(st, RO + 8, 16);
    /* The overlap test, region by region as the routine reads them: the frame (written first, read at the end; with the
       32 bytes below it where the generator's slot functions push x29 / x30 between this routine's reads) and the
       generator's state (written at each draw) against everything read. [a, a+n) meets [b, b+m) when
       a - b + n - 1 < n + m - 1 (unsigned, modulo 2^64; n, m >= 1). */
    const uint64_t F = sp - 0x140, SA = RNG + 8;
    uint64_t bad = 0;
#define MEETS(a, n, b, m) ((uint64_t)((a) - (b) + (uint64_t)(n) - 1) < (uint64_t)(n) + (uint64_t)(m) - 1)
#define READ(a, n) (bad |= MEETS((a), (n), F, 0x140) | MEETS((a), (n), SA, 16))
    READ(x0 + 0x30, 0x58), READ(x1, 0x30), READ(x2 + 8, 0x18), READ(rec, 0x24), READ(ES + 0x3a0, 8), READ(RNG, 8);
    READ(vptr + 0x20, 0x10), READ(p30, 12), READ(p38, 4), READ(p40, 4), READ(p48, 12), READ(p50, 4), READ(p58, 4);
    READ(p68, 4);

    /* The scalar parameters, checked together: allDir, set+0x3a0, yAxis, angle; dirVelocity, set+0x3a4, random % */
    const float aa = rdf(P38, 0), ka = rdf(ESp, 0), B = rdf(P40, 0), ang = rdf(P58, 0);
    const float P = rdf(P50, 0), k2 = rdf(ESp, 4), rp = rdf(P68, 0);
    k_c(&k, _mm_setr_ps(aa, ka, B, ang)), k_c(&k, _mm_setr_ps(P, k2, rp, 0.0f));
    /* ---- 8127a9d8: V = shapeDir * (allDir * set+0x3a0): the three products side by side (lane 3: 0 * s) ---- */
    const V rd = k_c(&k, ld16(R + 0xc)), rq = k_c(&k, ld16(R + 0x14));   /* {dx, dy, dz, r0}, {dz, r0, r1, r2} */
    const float s = k_mul1(&k, aa, ka);
    V v = k_fmul(&k, _mm_blend_ps(rd, _mm_setzero_ps(), 8), _mm_set1_ps(s));   /* dx * s, s * dy, s * dz */
    /* ---- 8127a9f4: the Y-axis diffusion (fcmp #0 / b.eq: NaN goes in, and is out of the class) ---- */
    if (bits(B) & 0x7fffffffu) {
        pth |= VV_PATH_YAXIS;
        /* (w22 / w23: integer loads of pos.x / pos.z, then the lanes of d1 / d3: {x, 0}, {z, 0}) */
        V u = k_c(&k, _mm_setr_ps(rdf(R, 0), 0.0f, rdf(R, 8), 0.0f));
        V sq = k_fmul(&k, u, u);
        V h = k_fadd(&k, SHUF(sq, sq, 2, 3, 0, 1), sq);   /* fadd .2s: {z^2 + x^2, 0 + 0} */
        float l2 = k_add1(&k, lane(h, 0), lane(h, 1));     /* faddp */
        if (!(l2 > flt(0x34000000u))) {   /* b.ls 0x8127aa2c: len2 <= 2^-23 takes the random fallback */
            pth |= VV_PATH_FALLBACK;
            if (rd64(VT, 8) != 0x814e6ac0u) return *why = VV_RNG, 0;
            const float q1 = vv_draw28(st), q2 = vv_draw28(st);
            u = k_c(&k, _mm_setr_ps(q1, 0.0f, q2, 0.0f));
            sq = k_fmul(&k, u, u);
            h = k_fadd(&k, SHUF(sq, sq, 2, 3, 0, 1), sq);  /* {r2^2 + r1^2, 0 + 0} */
            l2 = k_add1(&k, lane(h, 0), lane(h, 1));
            if (!(bits(l2) & 0x7fffffffu)) return *why = VV_ZERO_LEN, 0;   /* FRSQRTE(0): DZC, 0 * inf: IOC */
        }
        const V e = vv_rsqrt2(&k, _mm_set1_ps(l2));
        V t = k_fmul(&k, u, e);   /* (bic with the zero mask: clear, len2 > 0) */
        t = k_fmul(&k, t, _mm_set1_ps(B));
        v = _mm_blend_ps(v, k_fadd(&k, v, t), 5);   /* vx + t.x, vz + t.z; vy as it was */
    }
    /* ---- 8127aac4: the diffusion vector: V_i = fma(fma(r_i, 2, -1), R_i, v_i), side by side ---- */
    const V Rv = k_c(&k, ld12(P48));
    const V tv = k_fmla(&k, _mm_set1_ps(-1.0f), _mm_castsi128_ps(_mm_srli_si128(_mm_castps_si128(rq), 4)),
                        _mm_set1_ps(2.0f));   /* {r0, r1, r2, 0} */
    V Vv = k_fmla(&k, v, tv, Rv);
    /* ---- 8127ab00: D = normalize(SpecifiedDirection) when |D|^2 != 0 ---- */
    V d = k_c(&k, ld12(P30));
    const V dsq = k_fmul(&k, d, d);
    const V dh = k_fadd(&k, SHUF(dsq, dsq, 2, 3, 0, 1), dsq);   /* {Dz^2 + Dx^2, 0*0 + Dy^2} */
    const float dl2 = k_add1(&k, lane(dh, 0), lane(dh, 1));
    if (bits(dl2) & 0x7fffffffu) d = k_fmul(&k, d, vv_rsqrt2(&k, _mm_set1_ps(dl2)));
    /* ---- 8127ab6c: world coordinates ---- */
    VvWorld wo;
    if (world == 1) {
        pth |= VV_PATH_WORLD;
        const uint8_t *em = vv_range(ES + 0x70, 0x30), *gpp = vv_range(0x84cad728u, 8), *tp = vv_range(0x84ca2be8u, 16);
        const uint8_t *es = vv_range(EM + 0x530, 0x24);
        if (!em || !gpp || !tp || !es) return *why = VV_RANGE, 0;
        const uint64_t Gp = rd64(gpp, 0), T1 = rd64(tp, 0), T2 = rd64(tp, 8);
        const uint64_t scp = rd64(es, 0), rbp = rd64(es, 8), rrp = rd64(es, 0x10);
        const uint8_t *gq = vv_range(Gp + 0x30, 16), *pt1 = vv_range(T1, 20), *pt2 = vv_range(T2, 20);
        const uint8_t *psc = vv_range(scp, 12), *prb = vv_range(rbp, 12), *prr = vv_range(rrp, 12);
        if (!gq || !pt1 || !pt2 || !psc || !prb || !prr) return *why = VV_RANGE, 0;
        READ(ES + 0x70, 0x30), READ(0x84cad728u, 8), READ(0x84ca2be8u, 16), READ(EM + 0x530, 0x24), READ(Gp + 0x30, 16);
        READ(T1, 20), READ(T2, 20), READ(scp, 12), READ(rbp, 12), READ(rrp, 12);
        if (!vv_world(&k, d, em, gq, pt1, pt2, es, psc, prb, prr, &wo, &d)) return *why = VV_CLASS, 0;
    }
    const float dzz = lane(d, 2);   /* [sp+0x70] = {d.z, 0, 0, 0} */
    /* ---- 8127b024: the directional speed ---- */
    const float spd = k_mul1(&k, P, k2);
    if (!(bits(ang) & 0x7fffffffu)) {   /* fcmp s8, #0 / b.ne: angle 0 */
        Vv = k_fmla(&k, Vv, d, _mm_set1_ps(spd));   /* fma(d.x, sp, Vx), Vy + sp * d.y, fma(d.z, sp, Vz) */
    } else {
        /* ---- 8127b064: the cone ---- */
        pth |= VV_PATH_SPREAD;
        const uint8_t *tp = vv_range(0x84ca2be8u, 16);
        if (!tp) return *why = VV_RANGE, 0;
        const uint64_t T1 = rd64(tp, 0), T2 = rd64(tp, 8);
        const uint8_t *pt1 = vv_range(T1, 20), *pt2 = vv_range(T2, 20);
        if (!pt1 || !pt2) return *why = VV_RANGE, 0;
        READ(0x84ca2be8u, 16), READ(T1, 20), READ(T2, 20);
        const float c0 = k_add1(&k, k_div1(&k, ang, flt(0xc2b40000u)), 1.0f);   /* angle / -90 + 1 */
        const float ra = vv_draw20(st);   /* (0 or in [2^-24, 1): in the class) */
        const float th = k_mul1(&k, k_add1(&k, ra, ra), flt(0x40490fdbu));
        const float n = flt(vfx_velocity_frinta32(bits(k_mul1(&k, th, flt(0x3e22f983u)))));   /* 0 or 1 */
        const float x = k_fma1(&k, th, n, flt(0xc0c90fdbu));
        const int lt = x < flt(0xbfc90fdbu);   /* fcmp x, -pi/2: pl = not less */
        const float s4 = lt ? -1.0f : 1.0f;
        float s2 = k_sub1(&k, flt(0xc0490fdbu), x);
        s2 = lt ? s2 : x;
        const float s5 = k_sub1(&k, flt(0x40490fdbu), x);
        const int le = x <= flt(0x3fc90fdbu);   /* fcmp x, pi/2: le */
        const float sgn = le ? s4 : -1.0f, y = le ? s2 : s5;
        const float y2 = k_mul1(&k, y, y);
        /* the sine (lanes 0, 2) and cosine (lanes 1, 3) chains side by side: {sine's, cosine's} coefficients */
        const V c1v = k_c(&k, ld16(pt1)), c2v = k_c(&k, ld16(pt2));
        const float a4 = rdf(pt1, 16), b4 = rdf(pt2, 16);
        const V lo = _mm_unpacklo_ps(c1v, c2v), hi = _mm_unpackhi_ps(c1v, c2v);
        const V C0 = _mm_movelh_ps(lo, lo), C1 = _mm_movehl_ps(lo, lo), C2 = _mm_movelh_ps(hi, hi),
                C3 = _mm_movehl_ps(hi, hi), C4 = k_c(&k, _mm_setr_ps(a4, b4, a4, b4)), Y2 = _mm_set1_ps(y2);
        V tt = k_c(&k, _mm_fnmadd_ps(C0, Y2, C1));   /* fmsub: c9 - c11 * y2 */
        tt = k_c(&k, _mm_fmsub_ps(tt, Y2, C2));      /* fnmsub: t * y2 - c7 */
        tt = k_fmla(&k, C3, tt, Y2);
        tt = k_c(&k, _mm_fmsub_ps(tt, Y2, C4));
        tt = k_fmla(&k, _mm_set1_ps(1.0f), tt, Y2);
        const V sc = k_fmul(&k, _mm_setr_ps(y, sgn, y, sgn), tt);   /* sinT = y * t, cosT = sgn * t */
        const float sinT = lane(sc, 0), cosT = lane(sc, 1);
        const float rb = vv_draw20(st);
        const float om = k_sub1(&k, 1.0f, c0);
        const float cphi = k_fma1(&k, c0, rb, om);
        float s1 = k_fms1(&k, 1.0f, cphi, cphi);
        if (s1 < 0.0f) s1 = 0.0f;   /* fcsel mi */
        const float sphi = k_sqrt1(&k, s1);
        const float ca = k_mul1(&k, cosT, sphi), cb = k_mul1(&k, sinT, sphi);
        /* ---- 8127b184: the shortest-arc quaternion from up = {0, 1, 0, 0} to d ---- */
        const V dd = _mm_blend_ps(d, _mm_setzero_ps(), 8);   /* v5 / v21 after their lane fixes: {d.x, d.y, d.z, 0} */
        const V m5 = k_fmul(&k, dd, _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f));
        V v7 = k_fmul(&k, _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f), SHUF(dd, dd, 2, 0, 1, 3));
        const V h = k_fadd(&k, SHUF(m5, m5, 2, 3, 0, 1), m5);   /* fadd .2s (lanes 2, 3: the same sums) */
        const float dot = k_add1(&k, lane(h, 0), lane(h, 1));   /* faddp */
        v7 = k_fmls(&k, v7, SHUF(dd, dd, 1, 2, 0, 3), _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f));   /* cross(up, d) */
        const V onep = k_fadd(&k, _mm_set1_ps(dot), _mm_set1_ps(1.0f));
        const V two = k_fadd(&k, onep, onep);
        const float op = lane(onep, 0);
        V q;
        if (op <= 0.0f) {
            /* d points down: sqrt of a negative (IOC) or of 0, then x / 0 (DZC) and 0 / 0 (IOC, lane 3 always); those
               lanes are all replaced (2^-23 >= 1 + dot) */
            pth |= VV_PATH_DEGENERATE;
            if (op < 0.0f) {
                fl |= 1u;
            } else {
                fl |= 1u;
                const V nz = _mm_cmpneq_ps(v7, _mm_setzero_ps());
                if (_mm_movemask_ps(nz) & 7) fl |= 2u;
            }
            q = _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f);
        } else {
            const V sq = k_c(&k, _mm_sqrt_ps(two));
            V qq = k_c(&k, _mm_div_ps(v7, sq));
            const V hs = k_fmul(&k, sq, _mm_set1_ps(0.5f));
            qq = _mm_blend_ps(qq, hs, 8);   /* mov v7.s[3], v6.s[3] */
            q = op <= flt(0x34000000u) ? _mm_setr_ps(1.0f, 0.0f, 0.0f, 0.0f) : qq;   /* fcmge / bit */
        }
        /* ---- 8127b278: its rotation matrix ---- */
        const V q17 = _mm_blend_ps(q, _mm_setzero_ps(), 8);
        V a5 = SHUF(q17, q17, 1, 0, 0, 3), a6 = SHUF(q17, q17, 2, 2, 1, 3), a3v = SHUF(q17, q17, 1, 2, 0, 3),
          a4v = SHUF(q17, q17, 2, 0, 1, 3);
        a5 = k_fmul(&k, a5, a5);
        a6 = k_fmul(&k, a6, a6);
        a3v = k_fmul(&k, a3v, q17);
        a4v = k_fmul(&k, a4v, V_DUP(3, q));
        a5 = k_fadd(&k, a5, a5);
        a6 = k_fadd(&k, a6, a6);
        a3v = k_fadd(&k, a3v, a3v);
        a4v = k_fadd(&k, a4v, a4v);
        a5 = k_fadd(&k, a6, a5);
        const V v16 = k_fadd(&k, a3v, a4v), v17 = k_fsub(&k, a3v, a4v);
        a5 = k_fsub(&k, _mm_setr_ps(1.0f, 1.0f, 1.0f, 0.0f), a5);
        V tmp = SHUF(v16, v17, 0, 1, 2, 0);
        const V v4n = SHUF(tmp, tmp, 0, 2, 3, 1);   /* {v16[0], v17[2], v17[0], v16[1]} */
        tmp = SHUF(v16, v17, 2, 2, 1, 3);
        const V v6n = SHUF(tmp, tmp, 0, 2, 3, 3);   /* {v16[2], v17[1], v17[3], v17[3]} */
        tmp = SHUF(a5, v4n, 0, 3, 0, 1);
        const V col0 = SHUF(tmp, tmp, 0, 2, 3, 1);  /* {m[0], v4n[0], v4n[1], m[3]} */
        tmp = SHUF(v4n, a5, 2, 3, 1, 3);
        const V col1 = SHUF(tmp, tmp, 0, 2, 1, 3);  /* {v4n[2], m[1], v4n[3], m[3]} */
        const V col2 = SHUF(v6n, a5, 0, 1, 2, 3);   /* {v6n[0], v6n[1], m[2], m[3]} */
        V w = k_fmul(&k, col0, _mm_set1_ps(ca));
        w = k_fmla(&k, w, col1, _mm_set1_ps(cphi));
        w = k_fmla(&k, w, col2, _mm_set1_ps(cb));
        w = k_fadd(&k, w, _mm_setzero_ps());   /* + 0.0f: -0 becomes +0 */
        w = k_fmul(&k, w, _mm_set1_ps(spd));
        Vv = k_fadd(&k, Vv, w);   /* Vx + w.x, Vy + w.y, Vz + w.z */
    }
    /* ---- 8127b3a4: the speed random ---- */
    const float rf = vv_draw20(st);
    float f = k_mul1(&k, rf, rp);
    f = k_div1(&k, f, flt(0xc2c80000u));   /* / -100 */
    f = k_add1(&k, f, 1.0f);
    const V o = k_fmul(&k, Vv, _mm_set1_ps(f));   /* Vx * f, Vy * f, f * Vz */
    if (!k_ok(&k)) return *why = VV_CLASS, 0;
    if ((pth & (VV_PATH_WORLD | VV_PATH_SPREAD)) && !vv_consts_ok()) return *why = VV_CONST, 0;
    if (pth & (VV_PATH_WORLD | VV_PATH_SPREAD)) READ(0x83ca2fe0u, 0x7f0), READ(0x83e3ff70u, 0x1780);

    /* ---- 8127b3f4: f_8003d280, the store through the binding ---- */
    uint64_t out_a;
    uint8_t *O, *AD = NULL;
    int store = 1;
    uint32_t nzcv = 6u;   /* Z C: the cmp that matched, or the stream compare's equal */
    const uint32_t ob[3] = {V_LANE(0, o), V_LANE(1, o), V_LANE(2, o)};
    if (bind_type == 3 || bind_type == 4 || bind_type == 5) {
        out_a = rec + (bind_type == 3 ? 0 : bind_type == 4 ? 0xc : 0x28);
        O = vv_range(out_a, 12);
        if (!O) return *why = VV_RANGE, 0;
    } else {
        /* f_812f0f60: the stream's entry at A[0] + A[0x10] * index + binding[8], compared before it is stored */
        pth |= VV_PATH_STREAM;
        AD = vv_range(A, 0x28);
        if (!AD) return *why = VV_RANGE, 0;
        out_a = rd64(AD, 0) + rd64(AD, 0x10) * (uint64_t)(int64_t)idx + bind_off;
        O = vv_range(out_a, 12);
        if (!O) return *why = VV_RANGE, 0;
        READ(A, 0x28);
        store = vv_ne(rd32(O, 0), ob[0], fz, &fl) || vv_ne(rd32(O, 4), ob[1], fz, &fl) || vv_ne(rd32(O, 8), ob[2], fz, &fl);
    }
    /* ---- the writes against each other and against the frame ---- */
    bad |= MEETS(F, 0x140, SA, 16) | MEETS(F, 0x140, out_a, 12) | MEETS(SA, 16, out_a, 12);
    if (AD) bad |= MEETS(F, 0x140, A + 0x20, 8) | MEETS(SA, 16, A + 0x20, 8) | MEETS(out_a, 12, A + 0x20, 8);
    if (bad) return *why = VV_OVERLAP, 0;
#undef READ
#undef MEETS

    /* ---- done: the writes, in the game's order ---- */
    put8(Fp, 0xa0, c->vreg[14][0]);
    put8(Fp, 0xb0, c->vreg[13][0]), put8(Fp, 0xb8, c->vreg[12][0]);
    put8(Fp, 0xc0, c->vreg[11][0]), put8(Fp, 0xc8, c->vreg[10][0]);
    put8(Fp, 0xd0, c->vreg[9][0]), put8(Fp, 0xd8, c->vreg[8][0]);
    put8(Fp, 0xe0, c->x[29]), put8(Fp, 0xe8, c->x[30]);
    put8(Fp, 0xf0, c->x[28]), put8(Fp, 0xf8, c->x[23]);
    put8(Fp, 0x100, c->x[22]), put8(Fp, 0x108, c->x[21]);
    put8(Fp, 0x110, c->x[20]), put8(Fp, 0x118, c->x[19]);
    if (pth & VV_PATH_WORLD) {
        putv(Fp, 0x00, _mm_set_ss(wo.sx)), putv(Fp, 0x10, _mm_set_ss(wo.sy)), putv(Fp, 0x20, _mm_set_ss(wo.sz));
        putv(Fp, 0x30, wo.st30), putv(Fp, 0x40, wo.st40), putv(Fp, 0x50, wo.st50), putv(Fp, 0x60, wo.st60);
    }
    if (pth & VV_PATH_SPREAD) putv(Fp, 0x60, _mm_set_ss(spd));
    putv(Fp, 0x70, _mm_set_ss(dzz));
    putv(Fp, 0x80, d);
    memcpy(Fp + 0x94, ob, 12);
    uint8_t *SW = (uint8_t *)RO + 8;
    memcpy(SW, st, 16);
    VV_MARK(SW, 16);
    if (store) {
        memcpy(O, ob, 12);
        VV_MARK(O, 12);
        if (AD) {
            pth |= VV_PATH_STORED;
            const int32_t lo = (int32_t)rd32(AD, 0x20), hi = (int32_t)rd32(AD, 0x24);
            const int32_t nlo = idx < lo ? idx : lo, nhi = hi > idx ? hi : idx;
            uint8_t *DR = (uint8_t *)AD + 0x20;
            memcpy(DR, &nlo, 4), memcpy(DR + 4, &nhi, 4);
            VV_MARK(DR, 8);
            const uint32_t a = (uint32_t)hi, b = (uint32_t)idx, r = a - b;   /* cmp w9, w2 */
            nzcv = (r >> 31) << 3 | (uint32_t)(r == 0) << 2 | (uint32_t)(a >= b) << 1 | (((a ^ b) & (a ^ r)) >> 31);
        }
    }
    c->x[0] = 1;
    for (int r = 8; r <= 14; r++) c->vreg[r][1] = 0;
    c->fpsr |= fl;
    c->n = (uint8_t)(nzcv >> 3 & 1), c->z = (uint8_t)(nzcv >> 2 & 1), c->c = (uint8_t)(nzcv >> 1 & 1), c->v = (uint8_t)(nzcv & 1);
    if (path) *path = pth;
    return *why = VV_OK, 1;
#endif
}
