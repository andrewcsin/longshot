/* (longshot) HOS_NATIVE_VFX: f_8125f0e0, an emitter's per-frame update, on host code (host/vfx_emitter.c) */
#ifndef VFX_EMITTER_H
#define VFX_EMITTER_H
#include <stdint.h>
#include "vfx_kernels.h"

/* the lift's own statements of the matrix block 0x8125f840..0x8125fad8 (x20, x24 in; nx2/oot_patches.py cuts them out
   of f_8125f0e0 at build time): run when kernel 3 does not take the block */
typedef void (*VfxRowsFn)(Ctx *c);
typedef struct {
    int check;   /* (in: check mode: each block by the kernel kept aside, then by the lift's statements, compared) */
    long done, rows_native, rows_lifted, rows_why[VFX_NREASONS], rows_same, rows_diff;
    int diff_at;   /* (the first differing byte of the last difference, of the 0x80 at +0xa80 / +0xb00) */
    uint8_t diff_mine, diff_game;
} VfxEmitterStats;
/* the whole routine; 0 (nothing written) when the emitter or the frame is not in a host range */
int vfx_emitter_8125f0e0(Ctx *c, VfxRowsFn rows, VfxEmitterStats *st);
#endif
