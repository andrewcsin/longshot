/* (longshot) A model's bounding sphere from its bones' spheres, bit for bit: the kernel's interface (INTERFACE.md).
   Plain C: no Ctx, no Longshot headers. The hook that calls it reads the routine's arguments from the guest's
   registers and runs the translated routine when the kernel declines. */
#ifndef LONGSHOT_BOUNDS_BSPHERE_H
#define LONGSHOT_BOUNDS_BSPHERE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Guest addresses are 64-bit; every byte the game can use lies below 2^39. */
#define BSPHERE_WINDOW (UINT64_C(1) << 39)

enum {   /* why a call was declined (BSPHERE_OK: done); when several apply, the first in this order */
    BSPHERE_OK,
    BSPHERE_RANGE,   /* a range the call uses is not wholly inside [0, BSPHERE_WINDOW) (SPEC.md section 5) */
    BSPHERE_ALIAS,   /* the record overlaps another range the call reads, or something lies in the working area */
    BSPHERE_CLASS,   /* a float operation outside SPEC.md section 4's class */
    BSPHERE_NREASONS
};

/* In: mem = the host address of guest address 0 (guest address g is at mem + g); bounds = the guest address of the
   bounds object; owner = the guest address of the object that holds the matrix palette's address; stack = the guest
   stack pointer at the call; fz = 1 when flush-to-zero is on for the call, else 0.
   Out, returned 1 (done): the record written as SPEC.md says (or nothing, when there is no record); why = BSPHERE_OK;
   spheres = how many spheres were folded in (0 when there is no record); merged = how many of them took the merged
   sphere (SPEC.md 3.5); replaced = how many replaced the record whole (3.4). The float status is left as it was.
   Returned 0 (declined): nothing written anywhere in guest memory; why = the reason; the three counts are unspecified.
   The caller keeps *s outside guest memory and no other thread writes the guest bytes the call uses during the call. */
/* What a done call leaves below the stack pointer (SPEC.md 5.1), for the caller to write there (left's bits) */
enum {
    BSPHERE_LEFT_SAVED = 1,   /* a record: the 16-byte save area just below the stack pointer (the caller writes it) */
    BSPHERE_LEFT_LAST = 2     /* n >= 2: last[] at 48 to 29 bytes below the stack pointer */
};

typedef struct BoundsBsphere {
    uint8_t *mem;
    uint64_t bounds, owner, stack;
    int fz;
    /* out */
    int why, spheres, merged, replaced;
    uint32_t left;      /* when done: BSPHERE_LEFT_* bits */
    uint32_t last[5];   /* when done and left has BSPHERE_LEFT_LAST: the last sphere placed (SPEC.md 3.1, sphere n - 1): its
                           centre c[0..3] and radius r, as float bit patterns */
} BoundsBsphere;
int bounds_bsphere_800a8400(BoundsBsphere *s);

#ifdef __cplusplus
}
#endif
#endif
