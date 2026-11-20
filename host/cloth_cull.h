/* Native kernel for the cull loop of f_81b5a3c0 (main+0x1b3a3c0, the capsule collidable, inside Havok's
   "iterateCollidables"; the loop is 0x81b5a638 .. 0x81b5a758, the rest of the function, the capsule's narrow phase,
   stays lifted): the list of the cloth's particles the collidable can touch.

   For each particle i < n (n = w22 = [x20+0x48]; x19 the cloth instance, x20 its particle data), into a u16 list at x0
   (count w28 from 0):
     form A (w24 bit 0 set)    in the box (unless w21 != 0), and the inverse mass ([x20+0x40] + 4 + 16 i) not equal 0.0
     form B (w24 bit 0 clear)  in the box (unless w21 != 0), and the collision mask ([x20+0xe8] + 4 i) & w23 not 0
   "in the box": the position ([x19+0x20] + 16 i) FCMGE the box's low corner [sp+0x90] and the high corner [sp+0xa0]
   FCMGE the position, lanes x, y and z ANDed (lane 3 is compared too: its flags count). Then the index is appended
   (strh w8, [x0, w28, sxtw #1]).

   Every particle is done, whatever its values: the compares are the Arm's FCMGE / FCMP for FPCR 0 and FZ (a subnormal
   operand under FZ flushed, IDC; FCMGE raises IOC for any NaN operand, FCMP only for a signalling one; cloth_wlane.hpp's
   arm_fcmge / arm_fcmp_zero_z). They need no rounding mode: the hook's gate is FPCR's alone. */
#ifndef CLOTH_CULL_H
#define CLOTH_CULL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothCull {
    /* in */
    const uint8_t *pos;        /* [x19+0x20]: 16 bytes a particle */
    const uint8_t *imass;      /* form A: [x20+0x40] + 4, a float every 16 bytes */
    const uint8_t *mask;       /* form B: [x20+0xe8], a u32 a particle */
    const uint8_t *box;        /* [sp+0x90]: the low corner, then the high one (16 bytes each); read when test */
    uint8_t *out;              /* x0: the list (u16 a particle taken) */
    uint32_t n;                /* 1 .. 0xffff */
    int form_a;                /* w24 bit 0 */
    int test;                  /* w21 == 0: the box test runs */
    uint32_t bit;              /* w23 (form B) */
    int fz;                    /* FPCR.FZ */
    /* in: the registers at the loop's entry; out: as the loop leaves them */
    uint32_t v0[4], v1[4], v2[4];
    uint32_t w11;              /* out only: valid when w11_set */
    /* out */
    int w11_set;               /* the loop wrote w11 (x11 = w11, its upper half zero) */
    uint32_t count;            /* w28 */
    uint32_t fpsr;             /* IOC, IDC */
} ClothCull;

void cloth_cull_81b5a3c0(ClothCull *k);          /* SSE4.1 where the build has it, else the scalar one */
void cloth_cull_81b5a3c0_scalar(ClothCull *k);   /* every lane by the Arm's operations */

#ifdef __cplusplus
}
#endif
#endif
