/* Native kernel for the particle loop of f_81b38800 (main+0x1b18800, "hclSimClothInstance::updateAabbs"; the loop is
   0x81b3893c..0x81b38a10, the rest of the function is a Havok timer scope around it and the margins after it): the
   cloth instance's three bounding boxes, taken over its particles every substep.

   For each particle i (n = [x20+0x28] of them; x20 the instance, x9 = [x20+0x18] its particle data):
     v16 = cur[i] (16 bytes at [x20+0x20] + 16 i), w15 = mask[i] (u32 at [x9+0xe8] + 4 i)
     unless (mask == 0 and the inverse mass s17 = [x9+0x40] + 4 + 16 i compares equal to 0.0):
       v18 = prev[i] ([x20+0x30] + 16 i), d = cur - prev, q = prev + d * 0.5, r = prev + d * 1.5
       box 2 (v4 min, v5 max) takes q then r; box 3 (v2 min, v3 max) too when mask bit 31 is set
     box 1 (v1 min, v0 max) takes cur, every particle
   starting from v1 = the constants' +0x250 (four lanes, read when the loop starts), v0 = its negation, v2 = v4 = v1,
   v3 = v5 = v0. FSUB, FMUL, FADD, FMIN, FMAX on all four lanes, FCMP of the inverse mass. No store.

   Every particle is done, whatever its values: lanes 0-2 of a particle whose positions are zero or of magnitude in
   [2^-63, 2^63) (the class of cloth_common.hpp: no operation can then be tiny, infinite or NaN, so IEEE gives the Arm's
   bits and no flag but IXC) on the vector path; lane 3 (w) as cloth_wlane.hpp proves it; anything else (NaN or huge
   positions, subnormal inverse masses under FZ, the constants not plain) by the Arm's operations one lane at a time
   (cloth_wlane.hpp: arm_add / arm_sub / arm_mul / arm_fmin / arm_fmax / arm_fcmp_zero_z), with their flags. The hook's
   gate (RECOMP_FPX_OPEN: round to nearest, no DN, no AH, no traps, FZ either way, IXC already set) is what those assume. */
#ifndef CLOTH_AABB_H
#define CLOTH_AABB_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothAabb {
    /* in */
    const uint8_t *cur;        /* [x20+0x20]: 16 bytes a particle (v16) */
    const uint8_t *prev;       /* [x20+0x30]: 16 bytes a particle (v18) */
    const uint8_t *mask;       /* [x9+0xe8]: a u32 a particle (w15) */
    const uint8_t *imass;      /* [x9+0x40] + 4: a float every 16 bytes (s17) */
    uint32_t n;                /* >= 1 */
    uint32_t init[4];          /* the constants' +0x250 (v1 at the start) */
    uint32_t v17[4], v18[4], v19[4];   /* in: the registers at the loop's entry; out: as the loop leaves them */
    int fz;                    /* FPCR.FZ */
    uint32_t fpsr_in;          /* the guest FPSR at the call */
    /* out */
    uint32_t box[6][4];        /* v0 .. v5 */
    uint32_t v16[4];
    uint32_t x15;              /* the last particle's mask */
    uint32_t fpsr;             /* the flags the loop raises (IOC, DZC, OFC, UFC, IDC; IXC is the gate's) */
    uint32_t slow;             /* (diagnostics) 1 when the call went the Arm's way lane by lane */
} ClothAabb;

void cloth_aabb_81b38800(ClothAabb *a);          /* SSE4.1 where the build has it, else the lane-by-lane one */
void cloth_aabb_81b38800_scalar(ClothAabb *a);   /* every lane by the Arm's operations */

#ifdef __cplusplus
}
#endif
#endif
