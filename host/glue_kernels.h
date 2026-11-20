/* (longshot) Three small leaf routines of OoT's physics glue (the game's side of Havok) as host code that gives the game's
   bits exactly: memory, every register the routine writes, NZCV and FPSR. host/oot_glue.c calls them (HOS_NATIVE_GLUE).

     quat  f_801c0d7c  a rotation matrix (three 16-byte columns) to a normalised quaternion (Shepperd's four cases by the
                       trace's signs, then q / |q|; q * 0 when |q|^2 has no exponent bits), stored at x0. Called from
                       Havok cloth (f_81b3a558) and the cloth jobs.
     aabb  f_80825860  a box (min, max: four lanes each) under a transform (three columns, a translation and an offset,
                       added in double), rounded outwards: each bound's double has 2^28 added to or taken from its bit
                       pattern before it is rounded to float. An empty box (min > max in x, y or z) is copied as it is.
     qst   f_80171890  a point p under a QsTransform (translation t, rotation quaternion q, scale s), Havok's form of
                       t + q (s p) q*: t + 2 ((w^2 - 1/2) sp + (q.xyz . sp) q + w (q.xyz x sp)), sp = s p, all four lanes.
                       Called from f_80170fc0 (under the glue job f_80150180).
   f_804f8990 is a byte-for-byte copy of f_801c0d7c elsewhere in the image; the quat kernel answers both.

   The proof rule (as the cloth and particle kernels, host/cloth_*.cpp): a call is done only when every operand of every
   float operation it executes (both lanes of a 2-lane operation, all four of a 4-lane one, the doubles too) is zero or has
   a magnitude in [2^-63, 2^63), and a comparison's operands are not NaN and not subnormal. Then no result can be tiny,
   infinite or NaN, IEEE round-to-nearest gives the Arm result bit for bit, FZ changes nothing, and no FPSR flag can be
   raised but IXC, which the caller's gate (the lift's RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC set) has
   already. Moves, fabs and fneg raise nothing and need no check. Otherwise the kernel returns 0 having written nothing,
   and the lifted routine does the call.

   Each kernel is a transcription of the routine, one statement an instruction, on the 128-bit registers it touches, so
   the registers it leaves are the routine's own (the lanes a scalar or 2-lane write clears are cleared). The memory is
   given as host pointers the caller has range-checked; the kernels do the loads and stores in the routine's order. */
#ifndef GLUE_KERNELS_H
#define GLUE_KERNELS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The registers a kernel writes on success (pointers into the caller's context: x[32], v[32][2], NZCV as four bytes
   n, z, c, v). Nothing is written when a kernel returns 0. */
typedef struct GlueRegs {
    uint64_t *x;
    uint64_t (*v)[2];
    uint8_t *nzcv;
    uint64_t *fpsr;   /* (only f_80825860 ORs a flag in: a bound of zero, see there) */
} GlueRegs;

/* f_801c0d7c: m = the 48 bytes at x1 (columns c0, c1, c2), out = the 16 bytes at x0 (written last; m may overlap it).
   Writes x8, v0-v7, v16-v19, NZCV. 1: done. */
int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, GlueRegs r);

/* f_80825860: xf = the 0x4c bytes at x0, box = the 32 bytes at x1, out = the 32 bytes at x2, half and bias = the 8-byte
   constants at T + 0x150 and T + 0x50 (T = the pointer at 0x84ca4680; read only on the main path). The empty path's
   loads and stores are done in the routine's order (box and out may overlap); on the main path out must not overlap xf
   or box (the caller checks: the routine reads them all before its one store, so an overlap changes nothing, but the
   caller's check mode copies out). Writes x8, x9 (empty path) or x8-x11, v0-v7, v16-v22, NZCV (main path). One
   exception to the rule: a bound that is exactly zero (common: the lanes w of a box and a transform are zero), whose
   nudged double is subnormal; Arm converts it to the signed zero and raises IDC under FZ (fz), UFC otherwise, which
   the kernel ORs into *r.fpsr. 1: done. */
int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out, const uint8_t *half, const uint8_t *bias, int fz,
                       GlueRegs r);

/* f_80171890: xf = the 48 bytes at x1 (translation, rotation quaternion, scale), p = the 16 bytes at x2, out = the 16 bytes
   at x0 (written last), half = the 8-byte constant at T + 0x150 (as above). Writes x8 (T: the caller's), v0-v6. 1: done. */
int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out, const uint8_t *half, GlueRegs r);

#ifdef __cplusplus
}
#endif
#endif
