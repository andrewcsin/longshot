/* A particle emitter's per-frame buffer update and draw constants: the interface of its host kernel, vfx_pemit.c.
   What it computes: SPEC.md. What each argument and result means, and when a call is declined: INTERFACE.md.

   The kernel answers one call of the update (everything the routine does before it calls the emitter's modules) or
   declines it whole. It reads guest memory only through the call's resolvers and never writes guest memory: it
   returns what is to be stored, and the caller stores it. A declined call has returned nothing to store; the caller
   then runs the game's own code. */
#ifndef VFX_PEMIT_H
#define VFX_PEMIT_H
#include <stdint.h>
/* The VFX_<name> guest addresses are defines that build.rs makes from src/layout.rs. */
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [a, a + n), or NULL when they are not all mapped (store: or when any of them lies
   in the game image). Asking reads nothing and may be repeated. Guest memory is one flat mapping: within a range it
   returned, host and guest addresses differ by the same amount. */
typedef void *(*PemitRange)(uint64_t a, uint64_t n);

/* Read-only data of the game the draw constants use (SPEC.md 3.1); the kernel reads them through `range`, never
   from a copy of its own (the check changes them) */
#define PEMIT_SINE_CELL VFX_SINE_CELL     /* 8 bytes: the address of the sine coefficients (5 floats) */
#define PEMIT_COSINE_CELL VFX_COSINE_CELL   /* 8 bytes: the address of the cosine coefficients (5 floats) */
#define PEMIT_ROW_P VFX_ROTATION_P         /* 2 floats: P */
#define PEMIT_ROW_Q VFX_ROTATION_Q         /* 2 floats: Q */
#define PEMIT_ROW_C VFX_ROTATION_C         /* 4 floats: C */
#define PEMIT_ROW_D VFX_ROTATION_D         /* 4 floats: D */

/* Sizes */
#define PEMIT_BLOCK_SIZE 0x1d0   /* the draw-constant block */
#define PEMIT_FRAME_SIZE 0x150   /* the routine's own stack frame */

/* Why a call was declined */
enum {
    PEMIT_DONE = 0,   /* (not declined) */
    PEMIT_RANGE,      /* a range the call reads is not mapped */
    PEMIT_STORE,      /* a range the call writes is not mapped, or lies (in part) in the game image */
    PEMIT_ALIAS,      /* two ranges overlap where SPEC.md 1.4 forbids it */
    PEMIT_SLOT,       /* the marks path with a slot outside 0..2 or a mark count above 3 */
    /* FZ: a draw-row or set-matrix product or fused result of exact magnitude
       in [2^-126 - 2^-150, 2^-126) requires PEMIT_VALUE. */
    PEMIT_VALUE,      /* a value for which the kernel cannot give the routine's exact bits */
    PEMIT_NREASONS
};
#define PEMIT_REASON_NAMES {"done", "range", "store", "alias", "slot", "value"}

/* The call: every address is a guest address */
typedef struct PemitCall {
    uint64_t emitter;   /* the emitter record (SPEC.md 1.1) */
    uint64_t system;    /* the particle system (1.2) */
    uint64_t set;       /* the emitter set (1.3) */
    int32_t slot;       /* this frame's buffer slot (signed) */
    uint64_t frame;     /* the routine's own stack frame: PEMIT_FRAME_SIZE bytes from here (1.4) */
    int fz;             /* 1 when the call runs with flush-to-zero on, else 0 */
    PemitRange range;   /* ranges the call reads */
    PemitRange store;   /* ranges the call writes */
} PemitCall;

/* One copy: n bytes from `from` to `to`; n == 0: no copy (nothing read or written) */
typedef struct PemitCopy {
    uint64_t to, from, n;
} PemitCopy;

/* What a done call leaves to store, in the order the caller stores it */
typedef struct PemitOut {
    uint32_t word_written;              /* 1: store `word` (4 bytes) at `word_at` */
    uint64_t word_at;
    uint32_t word;
    PemitCopy copy[3];                  /* the dirty-range copy, the marked-range copy, the count copy (SPEC.md 2) */
    uint32_t marks_written;             /* 1: store `marks` (24 bytes) at the emitter + 0x110 */
    int32_t marks[6];                   /* the lowest marks [3], then the highest marks [3] */
    uint32_t block_written;             /* 1: store `block` at `block_at` */
    uint64_t block_at;
    uint8_t block[PEMIT_BLOCK_SIZE];
} PemitOut;

/* Returns 1 with *o filled and *why = PEMIT_DONE, or 0 with *why set (nothing to store). Leaves the host's float
   environment (MXCSR) as it found it. */
int vfx_pemit(const PemitCall *call, PemitOut *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
