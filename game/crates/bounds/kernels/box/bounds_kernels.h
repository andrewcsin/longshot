/* The model box: the C interface of its host kernel (see INTERFACE.md; what it computes is SPEC.md).

   One call answers one whole call of the game's routine (a model's axis-aligned box from its meshes' local boxes under
   their bones' matrices), or declines it whole. A done call writes nothing to guest memory: it hands back the six
   words the routine leaves in the output box and the float status bits the routine raises; the caller stores them. A
   declined call has written nothing, and the caller then runs the game's own routine. */
#ifndef LONGSHOT_BOUNDS_BOX_H
#define LONGSHOT_BOUNDS_BOX_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Why a call was declined (BoundsBoxResult.why) */
enum {
    BOUNDS_BOX_DONE = 0,         /* (not declined) */
    BOUNDS_BOX_RANGE = 1,        /* a range the routine reads is not wholly inside the guest window [0, end) */
    BOUNDS_BOX_ALIAS = 2,        /* something the routine reads overlaps the output box or the routine's working area */
    BOUNDS_BOX_CLASS_FN = 3,     /* one of the two class functions the routine asks is not the known one */
    BOUNDS_BOX_PER_VERTEX = 4,   /* a mesh takes the per-vertex form (SPEC.md 3.3) */
    BOUNDS_BOX_VALUE = 5,        /* a value for which the kernel cannot give the routine's exact bits and status bits */
    BOUNDS_BOX_OTHER = 6,
    BOUNDS_BOX_NREASONS = 7
};

typedef struct BoundsBoxCall {
    uint8_t *mem;          /* host address of guest address 0: guest byte a is at mem + a, for every a < end */
    uint64_t end;          /* the guest window's end (exclusive) */
    uint64_t model;        /* the routine's 1st argument: the model object (guest address) */
    uint64_t out;          /* 2nd: the output box, six floats (guest address) */
    uint32_t flags;        /* 3rd: the flags word (only bit 0 is used) */
    uint64_t stack;        /* the stack top at the call: the routine's working area is the 0x300 bytes below it */
    uint64_t shape_fn;     /* the known "shape of a mesh" class function (SPEC.md 1.2) */
    uint64_t mesh_box_fn;  /* the known "box of a mesh" class function (SPEC.md 1.2) */
    int fz;                /* 1 when the call runs with flush-to-zero on, else 0 (the only float control bit allowed) */
    uint32_t fpsr;         /* the guest's float status bits at the call (Inexact, bit 4, is always set) */
} BoundsBoxCall;

typedef struct BoundsBoxResult {
    uint32_t box[6];       /* the six words the routine leaves at `out` (bit patterns): min x, y, z, max x, y, z */
    uint32_t fpsr;         /* status bits the call raised, ORed into the guest's by the caller (a bit already set in
                              call->fpsr may be left out) */
    uint32_t meshes;       /* meshes done (the model's mesh count) */
    uint32_t boxes;        /* local boxes put under a matrix (for the caller's statistics) */
    int why;               /* BOUNDS_BOX_DONE, or the reason of a decline */
} BoundsBoxResult;

/* Returns 1 when the call is done (*res filled; nothing written to guest memory: the caller stores res->box at `out`),
   0 when it is declined (nothing written anywhere, res->why set). Leaves the host's float environment as it found it. */
int bounds_model_box_80ba37a0(const BoundsBoxCall *call, BoundsBoxResult *res);

#ifdef __cplusplus
}
#endif
#endif
