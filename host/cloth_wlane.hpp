/* The unused lane of the cloth kernels' 4-float vectors (lane 3, "w"), computed as the Arm does it. Private to the
   kernels (host/cloth_*.cpp; C++, header-only, inline).

   Every pass of the game's cloth solver works on 16-byte particle slots (x, y, z, w) with 4-lane FADD/FSUB/FMUL, and Havok
   keeps other data in w: in play most slots hold the default NaN 0x7fc00000 there, the rest values from 2^-20 to 2^127.
   Lane 3 never feeds lanes 0-2 (read from the instructions of all five passes: the 2-lane FADDP/DUP sums take lanes
   0-2, the bending pass's EXT/MOV lane moves drop lane 3, every other operation is lane by lane; the scalars a w lane is
   multiplied by come from lanes 0-2), so a record whose lanes 0-2 the kernel proves can be done natively whatever w holds,
   provided lane 3 is the Arm's: its value (stored with the slot, left in registers) and the FPSR flags its operations
   raise. Two ways, both exact:

   1. arm_add / arm_sub / arm_mul below: one Arm single-precision FADD / FSUB / FMUL (the pseudocode's FPAdd, FPSub, FPMul
      and FPRound) for the FPCR the kernels run under (RECOMP_FPX_OPEN: round to nearest, no DN, no AH, no traps; FZ either
      way), its result bits and the flags it raises ORed into `fl`:
      - FPUnpack: under FZ a nonzero subnormal operand is a zero of its sign and raises IDC (both operands, before NaNs
        are looked at);
      - FPProcessNaNs (DN clear): a signalling NaN operand, first operand first, is returned quieted (bit 22 set) and raises
        IOC; else a quiet NaN operand, first operand first, is returned as it is;
      - invalid: inf - inf (FADD with opposite signs, FSUB with equal signs), 0 * inf: the default NaN 0x7fc00000, IOC;
      - infinities and zeros as IEEE (a sum of zeros is +0 unless both are -0; a product's sign is the XOR);
      - otherwise the exact result rounded once (FPRound): below 2^-126 in magnitude (tiny BEFORE rounding) it is, under FZ,
        a zero of its sign with UFC (no rounding), else the correctly rounded subnormal with UFC when inexact; past FLT_MAX
        after rounding, infinity with OFC. The exact product of two binary32 values fits binary64 (48 bits), so (float)
        of it rounds once; a binary64 sum rounded again to binary32 is the correctly rounded sum (53 >= 2*24 + 2), and a
        tiny sum is a multiple of 2^-149 below 2^-126, exact in both. IXC is not tracked: RECOMP_FPX_OPEN holds it set.
      Relies on the host FP contract the lift itself relies on (MXCSR round to nearest with DAZ and FTZ clear: the
      conversions see and give subnormals).

   2. The kernels' vector lane 3 itself, when it is provably the Arm's (w_fast_ok): the guest FPSR already holds IOC, OFC
      and UFC (the flags lane 3 can raise; IDC needs a subnormal operand under FZ, excluded below), every NaN the record
      reads into lane 3 is exactly the default NaN 0x7fc00000, and under FZ no lane 3 value of the record (operands and
      results) is a nonzero of magnitude at most 2^-126. Then each lane 3 operation's value is IEEE's on both machines
      (no flush; overflow gives infinity in both; zeros and infinities as IEEE), except a NaN's bits: the Arm's NaNs are all
      0x7fc00000 (propagated inputs, or the default NaN of an invalid operation), the host's are 0x7fc00000 or its own
      default 0xffc00000 (and SSE's choice between two NaN operands is the first, which a compiler may commute). A NaN
      stays a NaN through FADD/FSUB/FMUL on both, and NaN-ness follows the same operands, so the kernel puts 0x7fc00000
      in every NaN lane it stores or leaves in a register (w_canon). The flags are already set, so none are added.
      (Without FZ a subnormal is IEEE's on both; under FZ a result that rounds up to exactly 2^-126 is the one ambiguous
      case and is excluded with the subnormals.) That is the game's case: FPCR = FZ, FPSR = 0x9f, w = 0x7fc00000 or
      normal or huge. Otherwise the kernel runs the record's lane 3 through (1). */
#ifndef CLOTH_WLANE_HPP
#define CLOTH_WLANE_HPP
#include <stdint.h>
#include <string.h>
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif

#if defined(__FAST_MATH__)
#error "the cloth kernels must not be built with -ffast-math: they rely on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace cw {

enum : uint32_t { IOC = 0x01u, DZC = 0x02u, OFC = 0x04u, UFC = 0x08u, IXC = 0x10u, IDC = 0x80u };
constexpr uint32_t DEFAULT_NAN = 0x7fc00000u;
/* the FPSR bits lane 3 can raise in the fast way (2): already set in the guest FPSR, or the record's lane 3 goes through (1) */
constexpr uint32_t FAST_FLAGS = IOC | OFC | UFC;

inline float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
inline uint32_t u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* FPProcessNaNs with DN clear (at least one of a, b is a NaN) */
inline uint32_t nans(uint32_t a, uint32_t b, uint32_t &fl) {
    const bool na = (a & 0x7fffffffu) > 0x7f800000u, nb = (b & 0x7fffffffu) > 0x7f800000u;
    if (na && !(a & 0x00400000u)) return fl |= IOC, a | 0x00400000u;
    if (nb && !(b & 0x00400000u)) return fl |= IOC, b | 0x00400000u;
    return na ? a : b;
}
/* FPUnpack under FZ: a nonzero subnormal reads as a zero of its sign, IDC */
inline void flush_in(uint32_t &a, uint32_t fz, uint32_t &fl) {
    if (fz && (a & 0x7fffffffu) - 1u < 0x007fffffu) fl |= IDC, a &= 0x80000000u;
}
/* FPRound of an exact nonzero value p (a product; or a sum, see the top), sign s */
inline uint32_t round_from(double p, uint32_t s, uint32_t fz, uint32_t &fl) {
    const double ap = p < 0 ? -p : p;
    if (ap < 0x1p-126) {
        if (fz) return fl |= UFC, s;
        const float r = (float)p;
        if ((double)r != p) fl |= UFC;
        return u32(r);
    }
    const uint32_t r = u32((float)p);
    if ((r & 0x7fffffffu) == 0x7f800000u) fl |= OFC;
    return r;
}
/* FPAdd of two flushed, non-NaN operands (FSUB: b's sign flipped first) */
inline uint32_t add_core(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    if (ma == 0x7f800000u || mb == 0x7f800000u) {
        if (ma == mb && ((a ^ b) & 0x80000000u)) return fl |= IOC, DEFAULT_NAN;
        return ma == 0x7f800000u ? a : b;
    }
    if (!mb) return ma ? a : a & b;   /* (two zeros: +0 unless both are -0; x + 0 = x exactly, a subnormal x too) */
    if (!ma) return b;
    const double s = (double)f32(a) + (double)f32(b);
    if (s == 0.0) return 0u;          /* (an exact cancellation: +0 when rounding to nearest) */
    return round_from(s, s < 0 ? 0x80000000u : 0u, fz, fl);
}

inline uint32_t arm_add(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u || (b & 0x7fffffffu) > 0x7f800000u) return nans(a, b, fl);
    return add_core(a, b, fz, fl);
}
inline uint32_t arm_sub(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u || (b & 0x7fffffffu) > 0x7f800000u) return nans(a, b, fl);
    return add_core(a, b ^ 0x80000000u, fz, fl);
}
inline uint32_t arm_mul(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    if (ma > 0x7f800000u || mb > 0x7f800000u) return nans(a, b, fl);
    const uint32_t s = (a ^ b) & 0x80000000u;
    if (ma == 0x7f800000u || mb == 0x7f800000u) return (!ma || !mb) ? (fl |= IOC, DEFAULT_NAN) : s | 0x7f800000u;
    if (!ma || !mb) return s;
    return round_from((double)f32(a) * (double)f32(b), s, fz, fl);
}

/* FMIN / FMAX (FPMin / FPMax, DN clear, no AH): both operands flushed under FZ (IDC), then FPProcessNaNs (a signalling NaN
   quieted with IOC, first operand first; else a quiet NaN, first operand first); else the smaller (larger) value, and of
   two equal ones the OR (AND) of their bits: zeros are the only equal values with different bits, and FPMin gives a zero
   the sign sign1 OR sign2 (FPMax: AND). The result of two non-NaN operands is one of them (after the flush) exactly:
   FPRound of an exact value raises nothing, a subnormal one with FZ clear included (UFC needs an inexact result). */
inline uint32_t arm_fmin(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u || (b & 0x7fffffffu) > 0x7f800000u) return nans(a, b, fl);
    const float x = f32(a), y = f32(b);
    return x == y ? (a | b) : x < y ? a : b;
}
inline uint32_t arm_fmax(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u || (b & 0x7fffffffu) > 0x7f800000u) return nans(a, b, fl);
    const float x = f32(a), y = f32(b);
    return x == y ? (a & b) : x > y ? a : b;
}
/* FCMGE (FPCompareGE, a signalling compare): both operands flushed under FZ (IDC); any NaN operand, quiet or signalling,
   gives false and IOC; else a >= b on the values (+0 = -0). The vector lane's result: all ones or zero */
inline uint32_t arm_fcmge(uint32_t a, uint32_t b, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl), flush_in(b, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u || (b & 0x7fffffffu) > 0x7f800000u) return fl |= IOC, 0u;
    return f32(a) >= f32(b) ? 0xffffffffu : 0u;
}
/* FCMP s, #0.0 (FPCompare, quiet): a flushed under FZ (IDC); a signalling NaN raises IOC, a quiet one nothing (both
   unordered: Z = 0); else Z = (a == 0). Returns Z */
inline bool arm_fcmp_zero_z(uint32_t a, uint32_t fz, uint32_t &fl) {
    flush_in(a, fz, fl);
    if ((a & 0x7fffffffu) > 0x7f800000u) {
        if (!(a & 0x00400000u)) fl |= IOC;
        return false;
    }
    return (a & 0x7fffffffu) == 0;
}

/* (2)'s conditions on single values: a lane 3 input (read from memory) whose NaN, if it is one, is the default NaN; a
   lane 3 value that FZ cannot touch (zero, or above 2^-126 in magnitude; NaN and infinity included) */
inline bool canon_in(uint32_t u) { return (u & 0x7fffffffu) <= 0x7f800000u || u == DEFAULT_NAN; }
inline bool fz_safe(uint32_t u) { return (u & 0x7fffffffu) - 1u >= 0x00800000u; }

#if defined(__SSE4_1__)
/* the kernels' lane 3 of an unsigned min accumulator of |bits| - 1 (a zero wraps to all ones): every value in it fz_safe */
inline bool fz_safe_min3(__m128i mn) { return (uint32_t)_mm_extract_epi32(mn, 3) >= 0x00800000u; }
/* every NaN lane of v replaced by the default NaN (lanes 0-2 hold no NaN where this is used) */
inline __m128 w_canon(__m128 v) {
    return _mm_blendv_ps(v, _mm_castsi128_ps(_mm_set1_epi32((int)DEFAULT_NAN)), _mm_cmpunord_ps(v, v));
}
inline uint32_t lane3(__m128 v) { return (uint32_t)_mm_extract_ps(v, 3); }
inline __m128 with3(__m128 v, uint32_t w) { return _mm_insert_ps(v, _mm_castsi128_ps(_mm_cvtsi32_si128((int)w)), 0x30); }
#endif

}  // namespace cw
#endif
