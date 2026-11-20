/* Native kernels for the game's Havok cloth solver.

   f_81c7f880 (main+0x1c5f880, 167 instructions, a leaf): one bending pass over n four-particle records, Gauss-Seidel
   (each record reads its four particle slots, which earlier records may have just written, and writes them back).

   The kernel takes plain pointers (resolved and range-checked by the hook) and answers record by record. It does a
   record only when it can prove the host's IEEE arithmetic gives the Arm bits and the Arm routine raises no FPSR flag
   but IXC (already set: the hook's RECOMP_FPX_OPEN gate) and the few it reports in `fpsr`: every operand of every
   float operation zero or of magnitude in [2^-63, 2^63) (then no product, sum or quotient can be tiny, infinite or NaN,
   and FZ changes nothing), see cloth_bend.cpp. It stops before the first record it cannot prove, having written
   nothing of that record; the hook runs the rest lifted. Lane 3 (w), which feeds nothing else, is done whatever it holds,
   as the Arm does it (cloth_wlane.hpp); the class is then held on lanes 0-2 and the scalars. */
#ifndef CLOTH_BEND_H
#define CLOTH_BEND_H
#include <stddef.h>
#include <stdint.h>
#include "cloth_why.h"
#ifdef __cplusplus
extern "C" {
#endif

/* what the routine leaves in registers after its last record (the hook copies it to the Ctx when done == n) */
typedef struct ClothBendLast {
    uint32_t ia, id, ib, ic;          /* the record's four u16 slot indices (+0x18, +0x1a, +0x1c, +0x1e) */
    uint32_t rec[6];                  /* its six floats (bits) */
    uint32_t ima, imc;                /* the particle words at pdata + 16*ia + 4, + 16*ic + 4 */
    uint32_t v4[4], v5[4], v6[4], v7[4], v16[4], v25[4];
    uint32_t v20[2], v21[2];
} ClothBendLast;

typedef struct ClothBend {
    /* in */
    uint8_t *pos;            /* x1: 16-byte slots (4 floats), indexed by the records' u16s; read and written */
    const uint8_t *pdata;    /* x2: 16 bytes a particle; the float at +4 is read (an inverse mass) */
    const uint8_t *rec;      /* x3: n records of 32 bytes: six floats, then the slots a, d, b, c (u16) */
    const uint8_t *k;        /* x5: one float, read again for every record */
    uint32_t n;              /* >= 1 */
    uint32_t v0[2];          /* [x4] (8 bytes, read once at entry): the threshold pair */
    uint32_t v1[2], v2[2];   /* [[0x84ca4680] + 0x60], [.. + 0x50] (read once at entry; the game's are (1, 1), (0, 0)) */
    int fz;                  /* FPCR.FZ */
    uint32_t fpsr_in;        /* the guest FPSR at the call (lane 3's flags: cloth_wlane.hpp) */
    /* out */
    uint32_t done;           /* records done (stored); record `done` (if < n) was not touched */
    uint32_t fpsr;           /* FPSR bits the Arm routine raised over those records, IXC aside (IDC, DZC, IOC) */
    uint32_t slot_lo, slot_hi; /* the lowest and highest slot written (slot_lo > slot_hi: none) */
    ClothBendLast last;      /* valid when done == n */
} ClothBend;

/* The vector kernel (SSE4.1) where the build has it, else the scalar one. Both give the same answers. */
void cloth_bend_81c7f880(ClothBend *b);
void cloth_bend_81c7f880_scalar(ClothBend *b);
/* (HOS_CLOTH_DECLINES, host/oot_cloth.c) record i's first failing check as the scalar kernel makes them, the entry
   checks first (cloth_why.h); 1 when one fails (the kernel stops there), 0 when the record is in the class. Writes
   nothing. */
int cloth_bend_81c7f880_why(const ClothBend *b, uint32_t i, ClothWhy *w);
/* (tests) 1 when the vector kernel is compiled in */
int cloth_bend_has_simd(void);
/* (tests) the FRSQRTE estimate of a positive normal float as the kernels compute it */
uint32_t cloth_frsqrte32(uint32_t bits);

#ifdef __cplusplus
}
#endif
#endif
