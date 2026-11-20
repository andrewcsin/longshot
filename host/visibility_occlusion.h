/* (longshot) The game's occlusion depth grid, built natively, bit for bit (host/oot_visibility.c wires it,
   HOS_NATIVE_VISIBILITY). Plain memory, no Ctx.

   f_808226e0 (main+0x8026e0), called once a frame from f_80822260 with x0 = the occlusion object O and x1 = the view's
   source block S: when O's flags ask for it (bit 0 set, bit 5 clear), it copies the view's matrices from S into O,
   builds the column and row plane records of the occluder height field and of the grid (f_80823e00, twice), clears the
   depth grid (8-byte cells at [O+0x668]: the depth, a 16-bit sub-cell coverage mask, a flag byte) and the levels' min /
   max tiles ([O+0x6b8], 12 bytes each), projects each occluder column of the height field ([O+0x510] x [O+0x514]
   columns, heights at [O+0x650], flags at [O+0x658]) to a screen rectangle, writes its depth and coverage into the
   cells it covers, then folds the cells into the first tile level, counts full / partial / far cells into the four
   ratios at [O+0x690], and reduces the tile levels into each other. The per-model visibility job f_8009bb80 reads the
   grid and the tiles to cull models hidden behind the occluders. With the flags off it writes three fields and returns. */
#pragma once
#include <stdint.h>

/* Why the native build declined (nothing written then: every region it wrote is put back) */
enum {
    VIS_OCC_OK,
    VIS_OCC_FLAGS,    /* a path with the cycle counter (flag bit 8) or the grid's set-up (bit 7): left to the game */
    VIS_OCC_RANGE,    /* a block outside guest memory, a size too large, regions that overlap */
    VIS_OCC_CLASS,    /* a value outside the class (visibility_occlusion.c): NaN, infinity, subnormal, a tiny or
                         overflowing result, a division by zero, a conversion out of range */
    VIS_OCC_NO_FMA,   /* built without a fused multiply-add (the game's FMADD rounds once) */
    VIS_OCC_REASONS
};

/* guest memory: host pointer of n bytes at guest address a, or NULL (the hook passes hos_guest_range) */
typedef void *(*VisGuestRange)(uint64_t a, uint64_t n);

/* each region the routine wrote (host pointer, bytes), after the call: the GPU mirror's marks, or the check's copy */
typedef void (*VisWritten)(void *p, uint64_t n, void *ctx);

/* The whole routine on guest memory. o, s: x0 and x1. Returns VIS_OCC_OK when it did the call: every byte the game's
   routine writes outside its own stack frame is written as the game writes it, then written() is called for each
   region (when not NULL), then with restore set every region is put back as it was (the check mode: the lifted routine
   runs next on the same memory). Else one of the reasons, with memory as it was. */
int vis_occlusion_808226e0(uint64_t o, uint64_t s, VisGuestRange range, VisWritten written, void *wctx, int restore);
