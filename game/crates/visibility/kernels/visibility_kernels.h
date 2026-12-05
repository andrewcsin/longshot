/* The box-against-view test: the C interface of its host kernel (see INTERFACE.md; what it computes is SPEC.md).

   One call answers one whole call of the game's routine, or declines it whole. The routine writes no memory; a done call
   gives its return value (whether the model's box can be seen through the view's culling volume) and the float status
   bits it raises. A declined call has written nothing, and the caller then runs the game's own routine. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Why a call was declined (VisBoxResult.why) */
enum {
    VIS_BOX_DONE = 0,    /* (not declined) */
    VIS_BOX_RANGE = 1,   /* the routine would read volume bytes at or past volume_n */
    VIS_BOX_VALUE = 2,   /* a value for which the kernel cannot give the routine's exact answer and status bits */
    VIS_BOX_OTHER = 3,
    VIS_BOX_BOUNDARY = 4 /* MUST: under flush-to-zero, a plane product the routine computes has an exact value in
                            the flush boundary class (SPEC.md 0, "The flush boundary class"): the Arm gives a zero,
                            Longshot's lift gives 2^-126, so the call is left to the translated code */
};

typedef struct VisBoxResult {
    uint32_t visible;    /* the routine's return value: 1 the model's box may be seen, 0 it is culled */
    uint32_t fpsr;       /* OR of IOC, OFC, UFC and IDC raised on the taken path. All other bits, including bit 4, are zero. */
    int why;             /* VIS_BOX_DONE, or the reason of a decline */
} VisBoxResult;

/* volume: the view's culling volume (SPEC.md 1.1); volume_n: how many bytes from volume may be read (at least 0xe8);
   Plane i needs the prefix through byte 0x33 + 32*i when reached, using 64-bit arithmetic.
   box: the model's box (SPEC.md 1.2, 32 bytes); fz: 1 when the call runs with flush-to-zero on, else 0.
   Returns 1 when the call is done (*res filled), 0 when declined (res->why set). Reads only, writes nothing but *res,
   leaves the host's float environment (MXCSR) as it found it. Reentrant. */
int vis_box_80029240(const uint8_t *volume, uint64_t volume_n, const uint8_t *box, int fz, VisBoxResult *res);

/* The same in plain C: no intrinsics, no inline assembly (any host with IEEE single precision and FLT_EVAL_METHOD 0; it
   may decline every call on a host where it cannot be exact). Its answers must be those of vis_box_80029240 wherever
   both are done. With VIS_NO_SSE2 defined, vis_box_80029240 too must use no intrinsics. */
int vis_box_80029240_scalar(const uint8_t *volume, uint64_t volume_n, const uint8_t *box, int fz, VisBoxResult *res);

#ifdef __cplusplus
}
#endif
