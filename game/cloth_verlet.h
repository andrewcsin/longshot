/* Native kernel for the Verlet loop of f_81c66a60 (main+0x1c46a60, "hclSimulateOperator::_integrateTask"; the loop is
   0x81c66ec8..0x81c670ac, after the game's force callback and before the timer scope's end): every particle's new position
   from its current and previous one and the force the callback gathered.

   At 0x81c66ec8 (x22 the cloth instance, [sp+8] its particle data, w25 = w28 the particle count, x21 the forces, x23 the
   gravity-like vector, v22 lane 0 dt^2, v23 the damping, four lanes): x8 = [x22+0x20] the positions, x9 = [x22+0x30]
   the previous positions, x10 = [[sp+8]+0x40] (per particle 16 bytes: s_a at +0, s_b at +4), x11 = x21. Per particle i, on
   all four lanes (the operand order is the Arm's):
     g = G * s_a        t1 = A_i + g      t2 = t1 * s_b      t3 = t2 * dt2
     d = cur - prev     e = damp * d      n = cur + e        new = n + t3
   then cur_i = new, prev_i = the old cur. Four particles an iteration while w25 >= 4 (w25 >> 2 of them), then
   w28 & 3 one at a time. FMUL / FADD / FSUB only (no fused operation).

   Every particle is done, whatever its values, by one of three ways, each the Arm's bits:
   R  every value of the particle (the inputs it reads, every result, all four lanes; s_a and s_b lane 0) is zero or of
      magnitude in [2^-63, 2^63) (cloth_common.hpp's class): no operation can be tiny, infinite or NaN, IEEE gives the
      Arm's bits and raises nothing but IXC (the gate's);
   W  the guest FPSR already holds IOC, OFC and UFC, every NaN the particle reads is the default NaN 0x7fc00000, and under
      FZ no value of the particle (inputs and results) is a nonzero of magnitude at most 2^-126 (cloth_wlane.hpp's fast
      way, for every lane): IEEE gives the Arm's values but the NaNs' bits, the Arm's NaNs are all 0x7fc00000 and the
      kernel makes every NaN it computes so (w_canon), and no flag is news;
   A  otherwise every lane by the Arm's operations (cloth_wlane.hpp: arm_add / arm_sub / arm_mul), with their flags.
   The hook's gate (RECOMP_FPX_OPEN: round to nearest, no DN, no AH, no traps, FZ either way, IXC already set) is what all
   three assume. The hook declines a call whose written arrays (positions, previous positions) meet each other or what the
   loop reads (forces, s_a / s_b, G): then every load sees what it would on the Arm whatever the order. */
#ifndef CLOTH_VERLET_H
#define CLOTH_VERLET_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothVerlet {
    /* in */
    uint8_t *cur;              /* x8: 16 bytes a particle, written (the new positions) */
    uint8_t *prev;             /* x9: 16 bytes a particle, written (the old positions) */
    const uint8_t *acc;        /* x11 = x21: 16 bytes a particle */
    const uint8_t *sab;        /* x10: s_a, s_b at +0, +4 of 16 bytes a particle */
    const uint8_t *g;          /* [x23]: 16 bytes (read for every particle; never written by the loop) */
    uint32_t n4, rest;         /* the particles: 4 n4 in the four-wide loop, then `rest` (0..3) */
    uint32_t dt2;              /* v22 lane 0 */
    uint32_t damp[4];          /* v23 */
    int fz;                    /* FPCR.FZ */
    uint32_t fpsr_in;          /* the guest FPSR at the call */
    /* out */
    uint32_t v[14][4];         /* v0-v7, v16-v21 as the loop leaves them (CLOTH_VERLET_REGS); valid where `set` has the bit */
    uint32_t set;              /* bit k: v[k] written */
    uint32_t fpsr;             /* the flags the loop raises that the guest FPSR does not hold yet (IXC is the gate's) */
    uint32_t slow;             /* (diagnostics) particles done the Arm's way lane by lane */
    uint32_t wway;             /* (diagnostics) particles done by W */
} ClothVerlet;

/* v[k] is the guest's register VERLET_REG[k] */
#define CLOTH_VERLET_REGS {0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21}

void cloth_verlet_81c66a60(ClothVerlet *a);          /* SSE4.1 where the build has it, else the lane-by-lane one */
void cloth_verlet_81c66a60_scalar(ClothVerlet *a);   /* every lane by the Arm's operations */

#ifdef __cplusplus
}
#endif
#endif
