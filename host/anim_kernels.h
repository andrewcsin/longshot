/* (longshot) host/anim_kernels.c: native kernels for the game's skeletal animation (NintendoWare g3d's, by its data
   layout), each the game's routine's arithmetic in the game's order, bit for bit, or a decline that writes nothing.
   Plain pointers into guest memory (the caller has checked the ranges); no Ctx. The wiring is host/oot_anim.c.

   What "taken" promises: the bytes written are the game's, and the game's routine, run under the lift's gate for native
   float (FPCR at its default but FZ, FPSR.IXC already set), raises no FPSR flag but IXC. Every float the routine reads or
   makes is checked: zero, or finite with a biased exponent of 2 or more (so no input is subnormal, which FZ would flush,
   and no result is tiny or close enough to FLT_MIN that FZ's flush before rounding could differ from IEEE's rounding).
   Under that, IEEE single precision on the host gives Arm's bits, whatever FZ says. A fused Arm instruction (FMADD,
   FNMSUB) is a host fused multiply-add: the kernels need a hardware FMA (__FMA__ at compile time, as nx2/build.py builds
   for the PC's own CPU); without one every call is declined. Needs the host's float in round-to-nearest without FTZ/DAZ
   (the lift's own contract for its native float). */
#ifndef ANIM_KERNELS_H
#define ANIM_KERNELS_H
#include <stddef.h>
#include <stdint.h>

#define ANIM_BLEND_RESULT 0x30   /* (bytes of one bone's animation result: flags, scale, translation, rotation) */
#define ANIM_RECORD 0x50         /* (bytes of one bone's blended record, the input of the bone matrices f_814f9460) */
#define ANIM_SINCOS_BYTES 0x1000 /* (g3d's sine table: 256 entries of sin, cos and their steps, at [0x84cb4dc8]) */

/* The game's f_814f6c60 (main+0x14d6c60), the additive blend of one bone with its rotation as three angles: the bone's
   result res (48 bytes) times the weight w added into its record rec (80 bytes): two rotation rows from the angles
   (through the sine table sincos, 4096 bytes), the scale, the translation, the weight sum at +0x44, and the flag word
   at +0x40 ORed with the result's inverted flags. The blender's multiplicative scale mode (its byte +0xc, bit 0, which
   calls powf) is the caller's to decline. 1: rec written; 0: declined, nothing written. res, rec and sincos must not
   overlap (the game reads res after writing rec). */
int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w);

#endif
