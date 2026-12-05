/* The transform history's rotation step: the relative rotation between an object's previous and latest transform, as
   a unit quaternion and a unit axis, in binary64, bit-exact against the game's routine. What it computes: SPEC.md in
   this folder. This header is the interface; a candidate bounds_rot.c implements it (INTERFACE.md). Plain C. */
#ifndef BOUNDS_ROT_H
#define BOUNDS_ROT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The step's inputs. Matrices are the 3x3 rotation parts of two transforms, nine binary32 bit patterns each, in the
   order e00 e01 e02 e10 e11 e12 e20 e21 e22 (SPEC.md 1). */
typedef struct BoundsRotArgs {
    uint32_t prev[9];     /* P: the previous transform's rotation part */
    uint32_t latest[9];   /* L: the latest transform's rotation part */
    uint64_t eps;         /* binary64 bit pattern: a length at or below it counts as zero (SPEC.md 3.4, 3.5) */
    int fz;               /* 1: flush-to-zero mode is on; 0: off (SPEC.md 2) */
} BoundsRotArgs;

/* What the step hands back when it answers (SPEC.md 5). Every value is a binary64 bit pattern. */
typedef struct BoundsRotResult {
    uint64_t w, x, y, z;      /* the relative rotation q after its normalisation (if any), before any sign change */
    uint64_t axis[3];         /* the rotation axis: q's vector part scaled to unit length (sign made so w >= 0), or +0 */
    uint64_t axis_len;        /* the length of q's vector part, as computed */
    uint64_t axis_inv;        /* 1 / axis_len; looked at only when axis_scaled is 1 */
    uint32_t q_scaled;        /* 1: q was scaled to unit length (its length was above eps); else 0 */
    uint32_t axis_scaled;     /* 1: the axis was scaled (axis_len above eps); 0: the axis is zero */
    uint32_t negative;        /* 1: q's w was below zero (the axis was taken from the negated vector part); else 0 */
    uint32_t ends;            /* 1: the angle is to come from the arc cosine of |w|; 2: |w| > 1, the angle is 0 */
} BoundsRotResult;

/* Does the step for the two matrices. 1: answered, *r filled as SPEC.md 5 says. 0: declined (SPEC.md 2: a float status
   flag other than inexact would be raised, or a path the game handles elsewhere); *r is then not looked at, and the
   game's own code does the step. Writes nothing but *r. Thread-safe, no state kept between calls. */
int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r);

#ifdef __cplusplus
}
#endif
#endif
