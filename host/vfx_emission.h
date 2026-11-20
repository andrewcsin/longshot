/* (longshot) HOS_NATIVE_VFX: f_8128b800, an emitter's time-based emission step, on host code (host/vfx_emission.c), bit
   for bit the game's. Wired by host/oot_vfx.c (HOS_NATIVE_VFX). Include after hos.h (or a64.h): it needs Ctx. */
#ifndef VFX_EMISSION_H
#define VFX_EMISSION_H
#include <stdint.h>
#include "vfx_kernels.h"
#ifdef __cplusplus
extern "C" {
#endif

/* the lift's own statements of the routine's rotation block, 0x8128ba20..0x8128bc54 (between the call of f_8003c3e0
   and the call of f_812618c0), cut out of the lifted f_8128b800 at build time (straight-line code only: no label,
   branch, return, guest call, poll, write of x29 / x30 / SP). It reads x19 (the count), x23 (the context), SP, v0-v2
   (f_8003c3e0's vector), v9-v11 (f_8003d240's angles), the frame's [SP, SP+0x70) and memory; it writes the frame's
   [SP+0x70, SP+0x120) and sets x1 / x2 (f_812618c0's count and struct) and scratch registers. Run when the kernel
   does not take the block. */
typedef void (*VfxEmitBlockFn)(Ctx *c);

typedef struct {
    int keep_calls;     /* (in) 1: the leaf callees (f_85758cc0 fmodf, the getters f_81270fe0 / f_81270ff0 / f_812620c0 /
                           f_8003d210 / f_8003d240 / f_8003c3e0) called as lifted code, as the lift does, instead of done
                           here (e.g. when a mod patches one of them) */
    int block_lifted;   /* (in, tests) the rotation block always by the lift's statements */
    int check;          /* (in) check mode: the kernel's block bytes kept aside, the lift's statements run (kept), compared */
    long done, emitted, mid_fast, block_native, block_cut, block_why[VFX_NREASONS], block_same, block_diff;
} VfxEmissionStats;

/* The whole routine: x0 = the emission module, x1 = the update context {+8 emitter set, +0x10 emitter, +0x18 random
   generator, +0x40 -> a flag byte}, s0 = the frame's step, SP, x19-x30, d8-d15, FPCR / FPSR from c. Returns 1 when
   done: memory (the module's +0x5c / +0x60 / +0x64 / +0x68, the stack frame but the saved x30 as the lift stores it),
   x0, x19-x30, SP, d8-d15 (upper halves 0) and FPSR as the game leaves them; every call the game makes that is not
   absorbed (the generator's slot 0x20, f_812618c0; with keep_calls the leaf callees too) made through the lift with
   the game's argument registers, x29, x30, SP and frame. Returns 0 (nothing written) when the module, the context or
   the frame is not in a host range, the frame overlaps the module or the context, or block is NULL. */
int vfx_emission_8128b800(Ctx *c, VfxEmitBlockFn block, VfxEmissionStats *st);

/* (tests) the game's fmodf (f_85758cc0) as absorbed here: x, y as bits, the FPSR effects on c */
uint32_t vfx_emission_fmodf(Ctx *c, uint32_t x, uint32_t y);

#ifdef __cplusplus
}
#endif
#endif
