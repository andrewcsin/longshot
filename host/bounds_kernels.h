/* (longshot) Native versions of the game's model bounds routines, bit for bit (host/bounds_kernels.c).
   Plain C: no Ctx, no Longshot headers; host/oot_bounds.c wires them to the lifted functions (HOS_NATIVE_BOUNDS).

   bounds_model_box_80ba37a0: the game's f_80ba37a0, a model's axis-aligned box from its meshes' local boxes under
   their bones' matrices (virtual slot 0x2f0 of three model classes). It answers a call only when it can prove the
   game's bits (see the .c file); otherwise it returns 0 having written nothing, and the caller runs the lifted
   routine. */
#ifndef LONGSHOT_BOUNDS_KERNELS_H
#define LONGSHOT_BOUNDS_KERNELS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {   /* why a call was declined (BOUNDS_OK: done) */
    BOUNDS_OK,
    BOUNDS_RANGE,    /* an address the call reads or writes is not wholly below 4 GB */
    BOUNDS_ALIAS,    /* the output box or the routine's own stack frame overlaps something the routine reads */
    BOUNDS_VIRT,     /* a virtual slot the routine asks (0x1f8, 0x2f8) is not the game's own function there */
    BOUNDS_VERTEX,   /* a mesh takes the per-vertex path (argument bit 0 and the shape's bit 4 clear) */
    BOUNDS_CLASS,    /* a float operation outside the class where IEEE gives the Arm bits and only IXC */
    BOUNDS_NREASONS
};

typedef struct BoundsBox {   /* in: the call; out: the result */
    uint8_t *mem;      /* host address of guest address 0 (A64_MEM) */
    uint64_t model;    /* x0 */
    uint64_t out;      /* x1: six floats (min x, y, z, max x, y, z) */
    uint64_t sp;       /* SP at entry: the routine's frame is the 0x300 bytes below it */
    uint32_t flags;    /* w2 (bit 0 only is read) */
    int fz;            /* FPCR.FZ */
    /* out */
    uint32_t box[6];   /* the six words the game leaves at x1 */
    uint32_t meshes;   /* meshes done (the count at [x0+0x24]) */
    uint32_t bones;    /* boxes transformed */
    int why;
} BoundsBox;

/* 1: done (b->box holds the result: nothing is written to guest memory, the caller stores it), 0: declined (b->why) */
int bounds_model_box_80ba37a0(BoundsBox *b);
int bounds_model_box_80ba37a0_scalar(BoundsBox *b);   /* the same in plain C (non-x86 hosts; tests) */

/* (tests) the box under a 3x4 matrix as f_80ba6d80 computes it, all four lanes: mn / mx get the eight words it stores
   at x0; returns 1 when every operation is in the class, 0 otherwise (mn / mx then undefined) */
int bounds_box_xf(const uint8_t *box24, const uint8_t *mat64, int fz, uint32_t mn[4], uint32_t mx[4]);
int bounds_box_xf_scalar(const uint8_t *box24, const uint8_t *mat64, int fz, uint32_t mn[4], uint32_t mx[4]);

#ifdef __cplusplus
}
#endif
#endif
