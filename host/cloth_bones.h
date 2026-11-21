/* Native kernel for the bone loop of f_81ce6500 (main+0x1ce6500, "Mesh Bone Deform": hclNSBoneSpaceDeformer's bones from
   triangles of particles; step 12, item 6 of the cloth plan).

   The loop (0x81ce666c..0x81ce684c, set up at 0x81ce6624..0x81ce6668): count w8 = [x21+0x58] (none when < 1), x9 the
   particles' positions [x19+0x18] (16 bytes a particle), x10 the records [x21+0x60] (64 bytes a bone), x13 = [x21+0x50]
   the pairs (u16 output byte offset, u16 triangle byte offset; 4 bytes a bone), x11 = [x20+0x18] the output base,
   x12 = [x19+0x30] the triangles (three u16 particle indices at x12 + the triangle offset), w13 = 0x007fffff (the largest
   subnormal), C = q0 = [tab+0x160] (read at run time), T = lane 0 of q2 = [tab+0x60], d1 = 0; tab = [0x84ca4680].
   Per bone (operand order as written; all four lanes of a 4S operation computed, so lane 3 counts for its value and flags;
   rot(v) = (v1, v2, v0, v1), the EXT #4 + MOV d[1] pair; FMUL by element: the element's lane of the second operand):
     P0, P1, P2  the triangle's three particles; R0 = rec+0, R2 = rec+0x20, R3 = rec+0x30 (rec+0x10 is not read)
     cen = ((P0 + P1) + P2) * C;  e0 = P0 - cen;  e1 = P1 - cen
     cr  = e0 * rot(e1) - e1 * rot(e0);  n = (cr1, cr2, cr0, 0)        (lane 3 of cen, e0, e1, cr: flags only, "junk")
     e0' = (e0.xyz, 0), e1' = (e1.xyz, 0), v3' = (cen.xyz, T)
     A = v3' R0.w + ((e0' R0.x + e1' R0.y) + n R0.z);  B = v3' R2.w + ((e0' R2.x + e1' R2.y) + n R2.z)
     Q = B * rot(A) - A * rot(B);  c2 = (Q1, Q2, Q0, 0)
     L1 = (BB0 + BB1) + BB2 (BB = B * B, all four lanes);  rs1 = L1 <= K ? 0 : E1 * FRSQRTS(L1, E1 * E1), E1 = FRSQRTE(L1)
          (the estimate chain runs whatever the compare says: FCSEL)
     L2 = CC2 + (CC0 + CC1) (CC = c2 * c2);  rs2 = L2 <= K ? 0 (a branch) : the chain
     c3 = (r1, r2, r0, 0), r = rot(B) * c2 - B * rot(c2)
     L3 = DD2 + (DD0 + DD1) (DD = c3 * c3);  rs3 = L3 <= K ? 0 (a branch) : the chain
     tr = v3' R3.w + ((e0' R3.x + e1' R3.y) + n R3.z)
     the 64 bytes at x11 + the pair's output offset: c3 * rs3, c2 * rs2, B * rs1 (each with word 3 zero), (tr.xyz, T)
   K = 0x007fffff; "L <= K" is FCMP's ls (unordered: not ls). Every value from P's or the records goes through the lanes;
   the registers the loop leaves are its last bone's (cloth_bones.cpp lists them).

   Every bone is done, whatever its values, one of three ways, each the Arm's bits:
   R  every operand and every result of every vector FADD / FSUB / FMUL (lanes 0-2 of the four junk steps' operands and
      results; all four lanes of everything after) is zero or a normal of magnitude above 2^-126 and finite, and every
      operand of a product is zero or at least 2^-63 in magnitude: then IEEE round-to-nearest gives the Arm's bits, FZ
      flushes nothing (no subnormal operand; no result tiny before rounding: a nonzero product is at least 2^-126 and a
      sum that is not is exact and subnormal, and a result of 2^-126 or below is excluded), no NaN or infinity arises,
      and no flag but IXC (the gate's) is raised. (Wider than the other kernels' [2^-63, 2^63): no upper bound but
      FLT_MAX, since every result is checked as well.)
   W  the guest FPSR already holds IOC, OFC and UFC, every NaN read is the default NaN 0x7fc00000, and under FZ no value
      (operands and results, products included) is a nonzero of magnitude at most 2^-126: IEEE's values, every NaN a vector
      operation makes put as 0x7fc00000;
   A  otherwise every lane by the Arm's operations (cloth_wlane.hpp, and FRSQRTE / FRSQRTS / FCMP below), with their flags.
   The estimate chains (FRSQRTE, the FMUL E * E, FRSQRTS, the FMUL E * F) are the Arm's in every way: in R and W by the
   proven fast forms where their conditions hold (a positive normal L: the table; FRSQRTS's (3 - L*S) / 2 rounded once
   from binary64 when L*S is in [1/8, 8]; E * E and E * F zero or normal), otherwise by the Arm-exact operations; their
   flags are always the Arm's. The junk lane's flags: none when its values are in R's class or the guest FPSR holds IOC,
   OFC and UFC (under FZ the FCMP against the subnormal constant raises IDC every bone anyway), else its eight operations
   by the Arm's. The hook's gate (RECOMP_FPX_OPEN: round to nearest, no DN, no AH, no traps, FZ either way, IXC already
   set) is what all three assume. The hook declines a call whose stores meet anything it reads; then every load sees what
   it would on the Arm, and the bones' stores in their order are the Arm's (two bones' outputs may overlap: the later one
   wins, as there). */
#ifndef CLOTH_BONES_H
#define CLOTH_BONES_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothBones {
    /* in */
    const uint8_t *pos;     /* host address of the position slot plo (guest x9 + 16 plo) */
    uint32_t plo;
    const uint8_t *tri;     /* host address of guest x12 + tlo */
    uint32_t tlo;
    const uint8_t *pairs;   /* x13: n pairs (u16 output offset, u16 triangle offset) */
    const uint8_t *rec;     /* x10: n records of 64 bytes */
    uint8_t *out;           /* host address of guest x11 + olo */
    uint32_t olo;
    uint32_t n;             /* >= 1 */
    uint32_t c[4];          /* q0 */
    uint32_t t;             /* q2's lane 0 */
    int fz;                 /* FPCR.FZ */
    uint32_t fpsr_in;       /* the guest FPSR */
    /* out */
    uint32_t fpsr;          /* the flags the loop raises that fpsr_in lacks (IXC left out) */
    uint32_t v[13][4];      /* the last bone's registers: v[k] is the guest's cloth_bones_reg(k) (v3..v7, v16..v23) */
    uint32_t x16, x17;      /* the last triangle's third and second particle index */
    uint32_t slow, wway;    /* (diagnostics) bones done lane by lane with the Arm's operations, by W */
} ClothBones;

static inline int cloth_bones_reg(int k) { return k < 5 ? 3 + k : 11 + k; }

void cloth_bones_81ce6500(ClothBones *b);          /* SSE4.1 if built */
void cloth_bones_81ce6500_scalar(ClothBones *b);   /* lane by lane, the Arm's operations */

/* (tests) the Arm's FRSQRTE / FRSQRTS / FCMP-ls, single precision, for any operands; the flags ORed into *fl (IXC not
   tracked) */
uint32_t cloth_bones_frsqrte(uint32_t a, int fz, uint32_t *fl);
uint32_t cloth_bones_frsqrts(uint32_t a, uint32_t b, int fz, uint32_t *fl);

#ifdef __cplusplus
}
#endif
#endif
