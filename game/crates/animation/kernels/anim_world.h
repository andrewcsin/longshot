/* The bones' world matrices from their parents (a skeletal animation library's world-matrix pass), answered on the
   host with the game's exact bits: the interface of its kernel, anim_world.c. What it computes: SPEC.md. What each
   argument and result means, and when a call is declined: INTERFACE.md.

   The kernel reads guest memory only through the call's resolver, and never writes guest memory: it returns the bytes
   to store, and the caller stores them. A declined call has returned nothing to store; the caller then runs the
   game's own code. */
#ifndef ANIM_WORLD_H
#define ANIM_WORLD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [a, a + n), or NULL when they are not all mapped (for a store: or when the caller
   refuses to store there). Asking reads nothing. Guest memory is one flat mapping: within a range it returned, host
   and guest addresses differ by the same amount. */
typedef void *(*AnimWorldRange)(uint64_t a, uint64_t n);

/* Guest layout (SPEC.md section 1) */
#define ANIM_POSE_SKELETON 0x00u   /* pose object: the skeleton's address (8 bytes) */
#define ANIM_POSE_LOCAL 0x18u      /* pose object: the local records' address (8 bytes) */
#define ANIM_POSE_WORLD 0x20u      /* pose object: the world matrices' address (8 bytes) */
#define ANIM_SKEL_BONES 0x10u      /* skeleton: the bone records' address (8 bytes) */
#define ANIM_BONE_BYTES 0x58u      /* one bone record */
#define ANIM_BONE_PARENT 0x22u     /* bone record: the parent's index (u16) */
#define ANIM_LOCAL_BYTES 0x60u     /* one local record */
#define ANIM_LOCAL_FLAGS 0x00u     /* local record: the flag word (u32) */
#define ANIM_LOCAL_SCALE 0x10u     /* local record: the scale (4 floats) */
#define ANIM_LOCAL_ROWS 0x20u      /* local record: the three rotation rows (4 floats each) */
#define ANIM_LOCAL_MOVE 0x50u      /* local record: the translation (4 floats) */
#define ANIM_WORLD_BYTES 0x40u     /* one world matrix: four columns of 4 floats */

/* The flag word's bits (SPEC.md 1.2) */
#define ANIM_FLAG_COMPENSATE 0x00800000u   /* bit 23 */
#define ANIM_FLAG_UNIT_SCALE 0x03000000u   /* bits 24 and 25: both set = the scale is one */
#define ANIM_FLAG_IDENTITY 0x0c000000u     /* bits 26 and 27: both set = no rotation and no translation */

/* The most matrices one call answers; a call with more is declined (ANIM_WORLD_SIZE). */
#define ANIM_WORLD_MAX 256

/* Why a call was declined */
enum {
    ANIM_WORLD_DONE = 0,   /* (not declined) */
    ANIM_WORLD_RANGE,      /* a range the routine reads is not mapped, or the first bone's index is negative */
    ANIM_WORLD_STORE,      /* the range the call writes is refused by store */
    ANIM_WORLD_ALIAS,      /* a byte the call writes is also read by it as something other than a world matrix */
    ANIM_WORLD_SIZE,       /* more than ANIM_WORLD_MAX matrices */
    ANIM_WORLD_VALUE,      /* a value outside the class the kernel answers (INTERFACE.md, "Declines") */
    ANIM_WORLD_NOFMA,      /* the build has no fused multiply-add and the kernel does not compute one otherwise */
    ANIM_WORLD_NARROW,     /* under flush-to-zero, an operation's exact value lies in the flush boundary class (SPEC.md
                              0.5), where Longshot's lift stores another value than the Arm: the call must be declined */
    ANIM_WORLD_NAN,        /* an operation's result is a NaN (one a product, fused step, sum or quotient makes, not one
                              copied as its bits): main's lift gives x86's NaN bits there, not the Arm's */
    ANIM_WORLD_NREASONS
};
#define ANIM_WORLD_REASON_NAMES {"done", "range", "store", "alias", "size", "value", "nofma", "narrow", "nan"}

/* One call of the routine (SPEC.md section 2). */
typedef struct AnimWorldCall {
    uint64_t pose;          /* guest address of the pose object */
    int32_t first;          /* the first bone's index */
    int32_t end;            /* one past the last bone's index */
    int fz;                 /* 1 when the call runs with flush-to-zero on, else 0 */
    AnimWorldRange range;   /* ranges the routine reads */
    AnimWorldRange store;   /* the range the routine writes */
} AnimWorldCall;

/* What a done call leaves: the world matrices of bones first .. end - 1, as the routine leaves them. */
typedef struct AnimWorldOut {
    int written;            /* 1 when there is something to store (first < end), else 0 */
    uint64_t at;            /* its guest address: the world matrices' address + 64 * first */
    uint32_t bytes;         /* its length: 64 * (end - first) */
    uint8_t data[ANIM_WORLD_MAX * ANIM_WORLD_BYTES];
} AnimWorldOut;

/* Returns 1 when the call is done (*o filled, *why = ANIM_WORLD_DONE), 0 when it is declined (*why set; nothing to
   store). */
int anim_world(const AnimWorldCall *call, AnimWorldOut *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
