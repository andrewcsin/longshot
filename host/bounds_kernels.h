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
    BOUNDS_RANGE,    /* an address the call reads or writes is not wholly inside the guest window */
    BOUNDS_ALIAS,    /* the output box or the routine's own stack frame overlaps something the routine reads */
    BOUNDS_VIRT,     /* a virtual slot the routine asks (0x1f8, 0x2f8) is not the game's own function there */
    BOUNDS_VERTEX,   /* a mesh takes the per-vertex path (argument bit 0 and the shape's bit 4 clear) */
    BOUNDS_CLASS,    /* a float operation outside the class where IEEE gives the Arm bits and only IXC */
    BOUNDS_PATH,     /* (the rotation step) a path the host leaves to the game: its error report, a NaN root, an
                        infinite norm */
    BOUNDS_NREASONS
};

typedef struct BoundsBox {   /* in: the call; out: the result */
    uint8_t *mem;      /* host address of guest address 0 (A64_MEM) */
    uint64_t end;      /* the guest window's end: guest address a is at mem + a for a < end (Longshot: HOS_SPACE_END) */
    uint64_t model;    /* x0 */
    uint64_t out;      /* x1: six floats (min x, y, z, max x, y, z) */
    uint64_t sp;       /* SP at entry: the routine's frame is the 0x300 bytes below it */
    uint32_t flags;    /* w2 (bit 0 only is read) */
    int fz;            /* FPCR.FZ */
    /* out */
    uint32_t box[6];   /* the six words the game leaves at x1 */
    uint32_t meshes;   /* meshes done (the count at [x0+0x24]) */
    uint64_t x0;       /* x0 as the routine leaves it: the model (no mesh), else the last mesh's shape, or SP - 0x180 (its
                          f_80ba6d80 output on its frame) when that mesh transformed a box */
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

/* The transform history's rotation step (host/bounds_rot.c): f_80021ca0 from its label at 0x800232c0 to 0x80023870
   (the call of acos) or 0x80023890. In: the low words of v0..v31 at the label, w9, the words at [x24+0xdc] and
   [sp+0x10c], the constants at 0x83ca3340 (eps) and 0x83ca35b8 (2 pi) as binary64 bits, FPCR.FZ. Out (when it
   answers): exit 1 (0x80023870) or 2 (0x80023890); d[k] the low 64 bits of v<k> for every k in `written` (the upper
   halves are cleared); x8, x9, x10; NZCV; the words the stretch stores are s8 at [sp+0x104] and s11, s10 at
   [sp+0xe8] (the caller stores them). Nothing is written to guest memory here. */
typedef struct BoundsRot {
    uint32_t s[32];
    uint32_t w9, x24_dc, sp_10c;
    uint64_t eps, two_pi;
    int fz;
    /* out */
    int exit, why;
    uint64_t d[32];
    uint32_t written;
    uint64_t x8, x9, x10;
    uint32_t nzcv;
} BoundsRot;
int bounds_rot_80021ca0(BoundsRot *b);

/* The sphere merge f_800a8000 (host/bounds_sphere.c): x0 = the result, x1 = sphere A, x2 = sphere B (centre 16 bytes,
   radius at +0x10). The guest addresses must have their 32 bytes readable and writable at mem + address (the caller
   checks). 1: done, the result stored in guest memory as the game stores it, path 1 (one sphere inside the other: the
   larger copied) or 2 (the merged sphere); the registers it leaves in v[0..5] (four words each), x8 (and x9, x10 on
   path 1), NZCV. 0: declined (why), nothing written. */
typedef struct BoundsSphere {
    uint8_t *mem;
    uint64_t x0, x1, x2;
    int fz;
    /* out */
    int why, path;
    uint32_t v[6][4];
    uint64_t x8, x9, x10;
    uint32_t nzcv;
} BoundsSphere;
int bounds_sphere_800a8000(BoundsSphere *b);

#ifdef __cplusplus
}
#endif
#endif
