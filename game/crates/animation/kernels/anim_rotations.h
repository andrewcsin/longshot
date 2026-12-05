/* anim_rotations.h: host kernels for three routines of a skeletal animation library (NintendoWare g3d's layout): the
   additive blend of one bone's animation result into its blended record (rotation given as three angles, or as a
   quaternion), and one bone's rotation turned into the three rows of its local matrix. What each computes: SPEC.md; the
   contract: INTERFACE.md. Plain host pointers; the caller has checked every range. */
#ifndef ANIM_ROTATIONS_H
#define ANIM_ROTATIONS_H
#include <stdint.h>

#define ANIM_BLEND_RESULT 0x30   /* bytes of one bone's animation result: flags, scale, translation, rotation */
#define ANIM_RECORD 0x50         /* bytes of one bone's blended record (the kernel touches its first 0x48) */
#define ANIM_SINCOS_BYTES 0x1000 /* the library's sine table: 256 entries of 16 bytes */

#ifdef __cplusplus
extern "C" {
#endif

/* The additive blend, rotation as three angles: res (48 bytes) times the weight w added into rec (the record's first
   0x48 bytes), the two rotation rows made from the angles through the sine table sincos (4096 bytes).
   1: rec written; 0: declined, nothing written. res, rec and sincos do not overlap. */
int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w);

/* The same blend for a result whose rotation may be a quaternion: when bits 4-5 of res byte 2 are both clear it is
   exactly anim_blend_euler; otherwise the two rotation rows come from the quaternion at res + 0x20. Same contract. */
int anim_blend_quat(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w);

/* One bone's rotation (res, 48 bytes) as the three rows of its local matrix (48 bytes at out): from the quaternion at
   res + 0x20 when bits 4-5 of res byte 2 are not both clear, else from the three angles there, through the library's
   sine and cosine polynomials (5 coefficients each: sin_coef, cos_coef, 20 bytes each).
   1: out written (the routine's own return value is also 1); 0: declined, nothing written. out may overlap res. */
int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sin_coef, const uint8_t *cos_coef);

#ifdef __cplusplus
}
#endif
#endif
