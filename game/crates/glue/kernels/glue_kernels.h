/* (longshot) Three small leaf routines of OoT's physics glue (the game's side of Havok) on host code, giving the game's
   results bit for bit: the bytes each routine stores and the float status bits it raises. host/oot_glue.c calls them
   (HOS_NATIVE_GLUE) at the head of each routine and, on success, returns from the routine.

     glue_quat_801c0d7c  a rotation matrix (three columns) to a normalised quaternion. The game has this routine twice
                         (at 801c0d7c and at 804f8990, the same routine); this one function answers both.
     glue_aabb_80825860  an axis-aligned box under a transform, the result's bounds rounded outwards.
     glue_qst_80171890   a point under a QsTransform (translation, rotation quaternion, scale).

   What each computes is in SPEC.md (beside this header in the kit). The memory is given as host pointers the caller has
   already checked; the kernels never see guest addresses.

   The float environment of a call: the caller calls a kernel only when the guest's float control is round to nearest,
   with default NaN, alternative half precision handling and input flush all off and no trap enabled; flush-to-zero (FZ)
   may be on or off and is passed as `fz`; the inexact bit (IXC) is already set in the guest's status. A kernel reports
   in *fpsr the other status bits the routine raises (it may leave *fpsr alone when it raises none); the caller ORs them
   into the guest's status. Status bit values (the Arm FPSR's): */
#ifndef GLUE_KERNELS_H
#define GLUE_KERNELS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GLUE_FPSR_IOC 0x01u   /* invalid operation */
#define GLUE_FPSR_DZC 0x02u   /* division by zero */
#define GLUE_FPSR_OFC 0x04u   /* overflow */
#define GLUE_FPSR_UFC 0x08u   /* underflow */
#define GLUE_FPSR_IXC 0x10u   /* inexact (always already set: never needs reporting) */
#define GLUE_FPSR_IDC 0x80u   /* input denormal (flushed to zero under FZ) */

/* With flush-to-zero on, a call that meets SPEC.md 0's flush boundary class (an operation whose exact value lies in
   [2^-126 - 2^-150, 2^-126) in magnitude: the Arm gives zero, Longshot's lift 2^-126) must be declined. */

/* Every kernel returns 1 when it has done the call (the output written exactly as the routine writes it, *fpsr holding
   the routine's status bits), or 0 when it declines: then it has written nothing at all (not the output, not *fpsr)
   and the caller runs the game's own routine on the unchanged memory. */

/* Rotation matrix to normalised quaternion (SPEC.md section 2).
   m:   the matrix, 48 bytes: three columns of four floats (column 0 at bytes 0-15, column 1 at 16-31, column 2 at 32-47);
        the fourth float of each column is not used.
   out: the quaternion, 16 bytes (x, y, z, w). It may overlap m: the routine reads all of m before it writes out. */
int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, int fz, uint32_t *fpsr);

/* Box under a transform (SPEC.md section 3).
   xf:   the transform, 0x4c bytes: three columns of four floats (0x00, 0x10, 0x20), a translation of four floats (0x30)
         and an offset of three floats (0x40).
   box:  the box, 32 bytes: its minimum corner (four floats), then its maximum corner (four floats).
   out:  the box out, 32 bytes, the same layout. It may overlap box (and xf): SPEC.md says what the routine does then.
   half: 8 bytes, two floats h0, h1 (in the game both 1/2; use what is given).
   bias: 8 bytes, two floats b0, b1 (in the game both 0; use what is given). half and bias are read only when the box is
         not empty (the caller may pass any pointer otherwise, but will pass readable ones). */
int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out, const uint8_t *half, const uint8_t *bias, int fz,
                       uint32_t *fpsr);

/* Point under a QsTransform (SPEC.md section 4).
   xf:   the transform, 48 bytes: translation t (four floats), rotation quaternion q (x, y, z, w), scale s (four floats).
   p:    the point, 16 bytes (four floats).
   out:  the point out, 16 bytes. It may overlap xf or p: the routine reads everything before it writes out.
   half: 8 bytes, two floats h0, h1 (in the game both 1/2; use what is given). */
int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out, const uint8_t *half, int fz, uint32_t *fpsr);

#ifdef __cplusplus
}
#endif
#endif
