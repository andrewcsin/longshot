/* Native kernel for f_81cdff40 (main+0x1cbff40, "Prepare Matrices" of hclObjectSpaceSkinPOperator::execute; a leaf): the
   skinning matrices of a cloth's bones.

   x0 = M (a 4x4 matrix, four 16-byte columns), x1 = the bones (64-byte matrices), x2 = the entries' bone indices (u16),
   x3 = the entries' matrices (64 bytes), w4: bits 4..19 the 16-entry blocks, bits 0..3 the rest, x5 = the output (64 bytes an
   entry). For entry i, with B = the bone x1 + 64 * u16 [x2 + 2 i] and c0..c3 the columns of x3 + 64 i:
     T_j = (B_0 * c_j[0] + B_1 * c_j[1]) + B_2 * c_j[2] (j = 0, 1, 2; the operand orders as the routine has them),
     T_3 = B_2 * c_3[2] + (B_1 * c_3[1] + (B_3 + B_0 * c_3[0])), and O = M x T the same way (M_3 the added column),
   stored at x5 + 64 i. FMUL by element and FADD, no fused operation: 24 products and 18 sums an entry (the 54 nodes of
   cloth_matrices.cpp). The routine does the blocks fully unrolled (0x81cdff80..0x81ce18fc: its 16 entries, every value
   spilled to its 0xbe0-byte frame and reloaded) and then the rest one at a time (0x81ce1920..0x81ce1a04). The block computes
   every entry exactly as the rest loop does but for one add: in its entries 0..14 the operands of M_3 + M_0 * T_3[0] are the
   other way round (which NaN an add of two NaNs gives; read by longshot-dev/cloth-rewrite-tools/step8_pm_sym.py in the
   OoT-Modding notes, which also gives where the block leaves every value: cloth_matrices.cpp's tables).

   Every entry is done, whatever its values: R (every input operand, every sum zero or of magnitude in [2^-63, 2^63): IEEE
   gives the Arm's bits and no flag but IXC), W (cloth_wlane.hpp's fast way over every value of the entry: the guest FPSR
   holds IOC, OFC and UFC, every NaN operand read is the default NaN, under FZ nothing tiny; the NaNs computed made the
   default NaN), or A (every lane by the Arm's operations, with their flags). The hook declines a call whose output meets
   what the routine reads (M, the bones it names, the indices, the entries' matrices) or its own frame. */
#ifndef CLOTH_MATRICES_H
#define CLOTH_MATRICES_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CLOTH_PM_FRAME 0xbe0   /* the block's frame: sp - 0x50 - 0xbe0 .. sp - 0x50 */

typedef struct ClothPm {
    /* in */
    const uint8_t *m;          /* x0: 64 bytes */
    const uint8_t *bones;      /* x1: 64 bytes a bone (the indices' reach) */
    const uint8_t *idx;        /* x2: a u16 an entry */
    const uint8_t *in;         /* x3: 64 bytes an entry */
    uint8_t *out;              /* x5: 64 bytes an entry, written */
    uint32_t blocks, rest;     /* 16 blocks + rest entries */
    int fz;                    /* FPCR.FZ */
    uint32_t fpsr_in;          /* the guest FPSR at the call */
    /* out */
    uint32_t reg[32][4];       /* v registers as the routine leaves them (v8-v15 excluded: its epilogue reloads d8-d15) */
    uint32_t set;              /* bit r: reg[r] written */
    uint8_t frame[CLOTH_PM_FRAME];   /* the block's frame as the last block leaves it (blocks > 0) */
    uint32_t fpsr;             /* the flags the routine raises that the guest FPSR does not hold yet (IXC is the gate's) */
    uint32_t slow;             /* (diagnostics) entries done the Arm's way lane by lane */
    uint32_t wway;             /* (diagnostics) entries done by W */
} ClothPm;

void cloth_pm_81cdff40(ClothPm *a);          /* SSE4.1 where the build has it, else the lane-by-lane one */
void cloth_pm_81cdff40_scalar(ClothPm *a);   /* every lane by the Arm's operations */

#ifdef __cplusplus
}
#endif
#endif
