/* (longshot) Native versions of the game's model bounds routines, bit for bit. Plain C: no Ctx, no Longshot headers;
   game/crates/bounds wires them to the lifted functions (HOS_NATIVE_BOUNDS).

   This copy carries the part the sphere merge needs (the reasons and the sphere merge's interface). The model box and
   the rotation step of the same file are not part of it. */
#ifndef LONGSHOT_BOUNDS_KERNELS_H
#define LONGSHOT_BOUNDS_KERNELS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {   /* why a call was declined (BOUNDS_OK: done) */
    BOUNDS_OK,
    BOUNDS_RANGE,    /* an address the call reads or writes is not wholly inside the guest window */
    BOUNDS_ALIAS,    /* the output overlaps something the routine reads (not used by the sphere merge) */
    BOUNDS_VIRT,     /* (the model box) */
    BOUNDS_VERTEX,   /* (the model box) */
    BOUNDS_CLASS,    /* a float operation outside the class where IEEE gives the Arm bits and only IXC */
    BOUNDS_PATH,     /* a path the host leaves to the game (the sphere merge: a square root of a NaN or a negative) */
    BOUNDS_NREASONS
};

/* The sphere merge: the smallest sphere holding spheres A and B, or the larger of the two copied when one lies inside
   the other. A sphere is 32 bytes: its centre (four floats; the fourth takes part in the distance), its radius (one
   float), 12 bytes more (copied with the sphere on the copy path, untouched on the merge path).

   In: mem = the host address of guest address 0 (guest address g is at mem + g); out, a, b = the guest addresses of
   the result, sphere A and sphere B (any of the three may be equal or overlap; the caller has checked that the 32
   bytes at each are readable and writable); fz = 1 when flush-to-zero is on for the call.
   Out, returned 1 (done): the result stored at mem + out as the game stores it (SPEC.md); why = BOUNDS_OK; path = 1
   (one sphere inside the other: the larger copied) or 2 (the merged sphere). The float status is left as it was.
   Returned 0 (declined): nothing written anywhere; why = BOUNDS_CLASS or BOUNDS_PATH. */
typedef struct BoundsSphere {
    uint8_t *mem;
    uint64_t out, a, b;
    int fz;
    /* out */
    int why, path;
} BoundsSphere;
int bounds_sphere_800a8000(BoundsSphere *s);

#ifdef __cplusplus
}
#endif
#endif
