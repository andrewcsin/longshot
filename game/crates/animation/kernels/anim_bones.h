/* Bone records to matrices: the C interface of its host kernel, anim_bones.c (what it computes: SPEC.md; what each
   argument and result means, and when a call is declined: INTERFACE.md).

   One call answers one whole call of the game's routine, or declines it whole. The kernel reads guest memory only
   through the call's resolver and never writes guest memory: it builds the new bytes of the output records in a host
   buffer, and the caller stores them. A declined call has nothing to store; the caller then runs the game's own code. */
#ifndef ANIM_BONES_H
#define ANIM_BONES_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [addr, addr + n), or NULL when they are not all mapped. Asking reads nothing and may
   be repeated. Guest memory is one flat mapping: within a range it returned, host and guest addresses differ by the
   same amount. */
typedef const void *(*AnimBonesRange)(uint64_t addr, uint64_t n);

/* 1 when guest bytes [addr, addr + n) may be stored: all mapped and none of them in the game image; else 0. */
typedef int (*AnimBonesStore)(uint64_t addr, uint64_t n);

/* Why a call was declined (the int behind `why`) */
enum {
    ANIM_BONES_DONE = 0,   /* (not declined) */
    ANIM_BONES_RANGE,      /* a range the routine reads is not mapped */
    ANIM_BONES_STORE,      /* the output records may not be stored (not mapped, or in the game image) */
    ANIM_BONES_ALIAS,      /* the output records overlap the pose header or the input records */
    ANIM_BONES_ROOM,       /* the output records do not fit in the host buffer */
    ANIM_BONES_VALUE,      /* a value outside the class INTERFACE.md lets the kernel answer */
    ANIM_BONES_BUILD,      /* this build cannot compute a fused multiply-add the call needs (no FMA) */
    ANIM_BONES_NREASONS
};
#define ANIM_BONES_REASON_NAMES {"done", "range", "store", "alias", "room", "value", "build"}

typedef struct AnimBonesCall {
    uint64_t pose;           /* the routine's 1st argument: the pose header (guest address) */
    uint64_t out;            /* the routine's 2nd argument: output record 0 (guest address; record i at out + 96 i) */
    int fz;                  /* 1 when the call runs with flush-to-zero on, else 0 */
    AnimBonesRange range;    /* ranges the routine reads */
    AnimBonesStore store;    /* the range the routine writes */
    uint8_t *scratch;        /* a host buffer of `room` bytes for the new output bytes */
    size_t room;
} AnimBonesCall;

typedef struct AnimBonesResult {
    uint64_t at;             /* guest address where the caller stores the bytes (the output records' address) */
    uint64_t bytes;          /* how many bytes of scratch the caller stores there (96 x the record count; 0: none) */
} AnimBonesResult;

/* 1: done (res filled, *why = ANIM_BONES_DONE): the caller copies scratch[0, res->bytes) to guest res->at.
   0: declined (*why = the reason): nothing to store; the caller runs the game's routine.
   Leaves the host's float environment (MXCSR) as it found it; keeps no writable state between calls. */
int anim_bone_matrices(const AnimBonesCall *call, AnimBonesResult *res, int *why);

#ifdef __cplusplus
}
#endif
#endif
