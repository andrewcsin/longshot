/* The macros musl's acos, acosf, atan2f and atanf take from src/internal/libm.h.
   System math.h supplies sqrt, sqrtf, fabsf, isnan and float_t. */
#ifndef LIBM_SHIM_H
#define LIBM_SHIM_H
#include <math.h>
#include <stdint.h>

#define asuint(f) ((union { float _f; uint32_t _i; }){f})._i
#define asfloat(i) ((union { uint32_t _i; float _f; }){i})._f
#define asuint64(f) ((union { double _f; uint64_t _i; }){f})._i
#define asdouble(i) ((union { uint64_t _i; double _f; }){i})._f

#define GET_HIGH_WORD(hi, d) do { (hi) = asuint64(d) >> 32; } while (0)
#define GET_LOW_WORD(lo, d) do { (lo) = (uint32_t)asuint64(d); } while (0)
#define SET_LOW_WORD(d, lo) do { (d) = asdouble((asuint64(d) & 0xffffffff00000000ULL) | (uint32_t)(lo)); } while (0)
#define GET_FLOAT_WORD(w, d) do { (w) = asuint(d); } while (0)
#define SET_FLOAT_WORD(d, w) do { (d) = asfloat(w); } while (0)

/* Raise flags the same way a volatile store does. The result bits of the
   callers do not depend on it (atanf returns x on that path). */
#define FORCE_EVAL(x) do { \
    if (sizeof(x) == sizeof(float)) { volatile float _fe = (float)(x); (void)_fe; } \
    else { volatile double _fe = (double)(x); (void)_fe; } \
} while (0)
#endif
