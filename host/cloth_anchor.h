/* Native kernel for f_81c7bd00 (main+0x1c5bd00, 253 instructions, a leaf): the cloth's skinned-anchor distance pass.

   For each record (a particle p, an anchor vertex a, a radius) it transforms the anchor vertex by the skin's 4x4 matrix,
   and when the particle is farther than the radius from it, moves the particle back towards it:
     W = ((c3 + c0*vx) + c1*vy) + c2*vz, d = eps + (P - W), L = (d0^2 + d1^2) + d2^2, r = L > tiny ? rsqrt(L) : 0
     rad' = scaled ? ((sx < 0 ? +0 : sx) * rad) : rad, k = list20 ? s0 * stiff : s0
     c = FMIN((rad' - L*r) * k, v2), P += (d*r) * (c0, c1, c0, c1)
   Four loops in the game's code: records of 16 bytes ([x0+0x28], count [x0+0x30]) or, when that count is 0, of 20 bytes
   with a per-record stiffness ([x0+0x38], [x0+0x40]); scaled (x5 not null and its scale (+0x18, +0x1c, +0x20) not
   (1, 1, 1)) or not.

   The kernel takes plain pointers (the hook resolved and range-checked them) and answers record by record while it can
   prove the host gives the Arm bits (the class in cloth_common.hpp); it stops before the first record
   it cannot prove, having written nothing of that record, and the hook lets the lifted loop do the rest. Lane 3 (w),
   which feeds nothing else (the matrix columns' and eps's lane 3 included), is done whatever it holds, as the Arm does
   it (cloth_wlane.hpp); the class is then held on lanes 0-2 and the scalars. */
#ifndef CLOTH_ANCHOR_H
#define CLOTH_ANCHOR_H
#include <stddef.h>
#include <stdint.h>
#include "cloth_why.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothAnchorLast {   /* the last record's values the routine leaves in registers */
    uint32_t p;                    /* particle index (x11) */
    uint32_t P2[4];                /* the stored position */
    uint32_t delta[4];             /* (d*r) * cc */
    uint32_t cc[4];                /* (c0, c1, c0, c1) */
    uint32_t r;                    /* the reciprocal length (0 when L was 0) */
    uint32_t rad, radp, k;         /* the record's radius, the scaled radius, the stiffness s0*st (20-byte records) */
} ClothAnchorLast;

typedef struct ClothAnchor {
    /* in */
    uint8_t *pos;              /* x1: 16-byte particle slots, indexed by the records' first u16; read and written */
    const uint8_t *rec;        /* the records (16 or 20 bytes each) */
    const uint8_t *anchor;     /* [x3+0x18]: anchor vertices, stride bytes apart (the vertex index is the record's +2) */
    uint32_t stride;           /* u8 [x3+0x24] */
    uint32_t n;                /* records, >= 1 */
    uint32_t size;             /* 16 or 20 */
    int scaled;                /* the loops that scale the radius by sel */
    uint32_t m[16];            /* [x3+0x90 .. +0xd0): the columns c0, c1, c2, c3 */
    uint32_t eps[4];           /* [[0x84ca4680] + 0x270] (the game's: 2^-23 four times) */
    uint32_t v2[2];            /* [[0x84ca4680] + 0x50] (the game's: 0, 0) */
    uint32_t s0;               /* [x0+0x6c] * [x4] as the routine computed it (bits) */
    uint32_t sel;              /* scaled: [x5+0x18] < 0 ? +0 : [x5+0x18] */
    int fz;                    /* FPCR.FZ */
    uint32_t fpsr_in;          /* the guest FPSR at the call (lane 3's flags: cloth_wlane.hpp) */
    /* out */
    uint32_t done;             /* records done (stored); record `done` (if < n) was not touched */
    uint32_t fpsr;             /* FPSR bits raised besides IXC (IDC: the compare with the subnormal constant under FZ) */
    uint32_t slot_lo, slot_hi; /* lowest and highest particle written (lo > hi: none) */
    ClothAnchorLast last;      /* valid when done == n */
} ClothAnchor;

void cloth_anchor_81c7bd00(ClothAnchor *a);          /* SSE4.1 where the build has it, else the scalar one */
void cloth_anchor_81c7bd00_scalar(ClothAnchor *a);
/* 1 when the entry values are in the class (else the kernel does nothing; lane 3 of the matrix and eps is not held to it) */
int cloth_anchor_81c7bd00_entry_ok(const ClothAnchor *a);
/* (HOS_CLOTH_DECLINES, host/oot_cloth.c) record i's first failing check as the scalar kernel makes them, the entry checks
   first (cloth_why.h); 1 when one fails (the kernel stops there), 0 when the record is in the class. */
int cloth_anchor_81c7bd00_why(const ClothAnchor *a, uint32_t i, ClothWhy *w);

#ifdef __cplusplus
}
#endif
#endif
