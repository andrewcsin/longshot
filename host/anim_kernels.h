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

/* The game's f_814f7080 (main+0x14d7080), the same blend for results whose rotation may be a quaternion: with the
   result's byte +2 bits 4-5 set the rows come from the quaternion at res+0x20 (sums and products, nothing fused);
   otherwise its angle path, which is f_814f6c60's operation for operation (anim_blend_euler). Same contract. */
int anim_blend_7080(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w);

/* The game's f_814f5430 (main+0x14d5430): one bone's rotation from its animation result res (48 bytes) as the three rows
   of its local matrix (48 bytes at out), for an animation that is not blended: from the quaternion at res+0x20 when the
   result's byte +2 bits 4-5 are set (f_814f9460's quaternion rows), else from the three angles there (each reduced to
   [-pi/2, pi/2], sine and cosine by g3d's polynomial with the coefficients sin_coef and cos_coef, 5 floats each, the
   game's [0x84ca2be8] and [0x84ca2bf0], read each call as the game does). The game returns 1 (the caller sets x0). 1: out
   written; 0: declined, nothing written. All reads come before the write, so out may overlap res. */
int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sin_coef, const uint8_t *cos_coef);

/* The game's f_814f0620 (main+0x14d0620), one bone's animation curves evaluated at a frame: for each curve of the bone's
   animation (0x30 bytes each at [anim+8], their count the byte anim+0x2e) the value at the frame, wrapped into the curve's
   span by its pre and post wrap modes, stored as a float at result + the curve's u32 +0x14; each curve's 32-byte cache
   record (cache + 32 i: the segment's frames, its key, its cubic coefficients and their valid byte) brought up to date.
   Taken: the curves of the path the game takes in play (each with flags bit 14: f_814ee4a0's tail call to f_814efd20), of
   curve type 0 (cubic; keys float, u16 or u8 with their scales) or 2 (linear on float keys, one key a frame), with frames
   float, s16 in 1/32 or u8 (the search functions g3d's tables at [0x84cb4db0] and [0x84cb4da8] point at, read each call:
   another pointer there is declined). Declined: a first curve that is a vector curve (flags bit 7), another curve or key
   type, a key index out of its array, a scan past the frames, any write over memory the routine reads, and the float
   rule of the file. The kernel reads guest memory through mem (a guest address and a size to a host pointer, or NULL:
   declined) and writes nothing: the plan holds what the game writes, for the caller to store in order. */
#define ANIM_MAX_CURVES 255
typedef void *(*AnimMem)(uint64_t addr, uint64_t n);
typedef struct AnimCurvesPlan {
    uint32_t n;                          /* curves */
    uint8_t rec[ANIM_MAX_CURVES][32];    /* each curve's cache record after the call */
    uint8_t changed[ANIM_MAX_CURVES];    /* 1 where the game writes that record */
    uint32_t off[ANIM_MAX_CURVES];       /* where each value goes: result + off */
    float val[ANIM_MAX_CURVES];
} AnimCurvesPlan;
int anim_bone_curves(AnimMem mem, uint64_t anim, uint64_t result, uint64_t cache, float frame, AnimCurvesPlan *plan);


/* The two loops of the game's f_81500200 (main+0x14e0230 to +0x14e0530: the model's skinning matrix palette, into the
   buffer at out that the call before them returned): obj's resource ([obj]) holds the bone indices (s16, [+0x18]), the
   inverse bind matrices (3x4, [+0x20]), the smooth count (u16 +0x3a) and the rigid count (u16 +0x3c); obj+0x20 points at
   the bones' world matrices (64 bytes, four columns). Each smooth matrix i: row j = A0 M0[j] + A1 M1[j] + A2 M2[j]
   (FMUL by element, two FMLA) then + (0, 0, 0, M3[j]); each rigid one the world matrix's 3x4 rows, by moves. The kernel
   writes the 48-byte matrices to scratch (room bytes) and their size to *bytes, for the caller to copy to out; 0:
   declined (memory, an overlap of out with anything read, the float rule, more than room). */
int anim_skin_palette(AnimMem mem, uint64_t obj, uint64_t out, uint8_t *scratch, size_t room, uint32_t *bytes);
#endif
