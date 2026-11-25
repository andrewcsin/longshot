/* Native kernel for the loop of f_81c88940 (main+0x1c68940, 387 instructions; the loop is 0x81c88ac0..0x81c88b64, the
   rest of the function is a Havok timer scope around it): the cloth's tether pass (cloth-rewrite track,).

   For each 12-byte record (u16 i, u16 j, f32 rest, f32 stiff) it pulls particle j back towards particle i when they are
   farther apart than rest (one-sided: i is not moved):
     D = Pj - Pi, L = (D0^2 + D1^2) + D2^2, r = L > tiny ? rsqrt(L) : 0
     g = (stiff * FMIN(rest - L*r, +0)) * s0, Pj += (D*r) * g
   s0 is the function's s0 argument (v0 lane 0).

   As cloth_anchor.h: plain pointers, record by record while provably exact (the class in
   cloth_common.hpp, on lanes 0-2 and the scalars); stops before the first record it cannot prove, writing nothing of it.
   Lane 3 (w), which feeds nothing else, is done whatever it holds, as the Arm does it (cloth_wlane.hpp). */
#ifndef CLOTH_TETHER_H
#define CLOTH_TETHER_H
#include <stddef.h>
#include <stdint.h>
#include "cloth_why.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothTetherLast {   /* the last record's values the loop leaves in registers */
    uint32_t i, j;                 /* x14, x12 */
    uint32_t P2[4];                /* v1: the stored Pj */
    uint32_t delta[4];             /* v2: (D*r) * g */
    uint32_t g;                    /* v3: four times */
    uint32_t len;                  /* v4: (len, len, 0, 0) */
    uint32_t r;                    /* v5: four times */
    uint32_t stiff;                /* v6: (stiff, stiff, 0, 0) */
} ClothTetherLast;

typedef struct ClothTether {
    /* in */
    uint8_t *pos;              /* x23: 16-byte particle slots; read and written */
    const uint8_t *rec;        /* [x20+0x28]: n records of 12 bytes */
    uint32_t n;                /* >= 1 */
    uint32_t s0;               /* v0 lane 0 */
    int fz;                    /* FPCR.FZ */
    uint32_t fpsr_in;          /* the guest FPSR at the call (lane 3's flags: cloth_wlane.hpp) */
    /* out */
    uint32_t done, fpsr, slot_lo, slot_hi;
    ClothTetherLast last;      /* valid when done == n */
} ClothTether;

void cloth_tether_81c88940(ClothTether *t);          /* SSE4.1 where the build has it, else the scalar one */
void cloth_tether_81c88940_scalar(ClothTether *t);
/* (HOS_CLOTH_DECLINES, game/oot_cloth.c) record k's first failing check as the scalar kernel makes them, the entry check
   first (cloth_why.h); 1 when one fails (the kernel stops there), 0 when the record is in the class. */
int cloth_tether_81c88940_why(const ClothTether *t, uint32_t k, ClothWhy *w);

#ifdef __cplusplus
}
#endif
#endif
