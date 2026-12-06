/* The particle emitter's rotation rows: the interface of its host kernel, vfx_erows.c.
   What it computes: SPEC.md. What each argument means, what it may read and write, and when it declines:
   INTERFACE.md.

   One call answers one pass of the rows step for one emitter, or declines it. It reads and writes guest memory only
   through the two resolvers. A declined call has written nothing; the caller then runs the game's own code. */
#ifndef VFX_EROWS_H
#define VFX_EROWS_H

#include <stdint.h>
/* The VFX_<name> guest addresses are defines that build.rs makes from src/layout.rs. */

#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [address, address + bytes), or NULL when the interval is refused. Asking has no
   guest side effect and may be repeated. Within one returned interval host and guest addresses differ by one
   constant. */
typedef void *(*ErowsRange)(uint64_t address, uint64_t bytes);

/* Read-only data of the game the rows use (SPEC.md 1.3). Read them through read_range at these addresses on every
   call, never from a copy the kernel keeps: the check changes them between calls. */
#define EROWS_SINE_CELL VFX_SINE_CELL     /* 8 bytes: the address of the sine coefficients (5 floats) */
#define EROWS_COSINE_CELL VFX_COSINE_CELL   /* 8 bytes: the address of the cosine coefficients (5 floats) */
#define EROWS_ROW_P VFX_ROTATION_P         /* 2 floats: P */
#define EROWS_ROW_Q VFX_ROTATION_Q         /* 2 floats: Q */
#define EROWS_ROW_C VFX_ROTATION_C         /* 4 floats: C */
#define EROWS_ROW_D VFX_ROTATION_D         /* 4 floats: D */

/* Why a call ended. */
enum ErowsReason {
    EROWS_DONE = 0,   /* answered: the writes of SPEC.md 3 are made */
    EROWS_RANGE,      /* a required readable interval was refused */
    EROWS_STORE,      /* a required writable interval was refused */
    EROWS_ALIAS,      /* a written interval meets an interval the call reads (INTERFACE.md) */
    EROWS_FZ_ROUNDUP  /* FZ product or fused result with exact magnitude in [2^-126 - 2^-150, 2^-126). */
};

typedef struct ErowsCall {
    uint64_t emitter;          /* guest address of the emitter record (SPEC.md 1.1) */
    int fz;                    /* 1 for flush-to-zero, 0 for gradual underflow */
    ErowsRange read_range;     /* intervals the call reads */
    ErowsRange write_range;    /* intervals the call writes; also refuses any byte of the game image */
} ErowsCall;

/* Returns 1 with *reason = EROWS_DONE after making exactly the writes of SPEC.md 3, or 0 with *reason set and no guest
   byte changed. Leaves the control bits of the host's float environment (MXCSR) as it found them. */
int vfx_erows(const ErowsCall *call, enum ErowsReason *reason);

#ifdef __cplusplus
}
#endif
#endif
