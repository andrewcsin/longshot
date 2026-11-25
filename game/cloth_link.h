/* Native kernel for f_81c86720's loop.

   f_81c86720 (main+0x1c66720, 401 instructions) is hclStandardLinkConstraintSet's solve (its profiler scope is named
   "TtStandard Link Constraints"): a Havok timer scope (thread-local monitor stream, calls) around one loop, 0x81c868a8 ..
   0x81c86978, over n 12-byte link records (u16 particle a, u16 particle b, float rest length, float stiffness). Each
   link moves its two particles' 16-byte position slots towards the rest length, Gauss-Seidel (a link reads the slots
   earlier links just wrote). Only that loop is native: the hook is spliced at the loop's label (host/oot_cloth.c).

   The kernel takes plain pointers (resolved and range-checked by the hook) and answers record by record. It does a
   record only when it can prove the host's IEEE arithmetic gives the Arm bits and the Arm loop raises no FPSR flag but
   IXC (already set: the hook's RECOMP_FPX_OPEN gate) and IDC under FZ (reported in `fpsr`): every operand and every
   result of every float operation the record executes (every lane, unused lanes too) is zero or has a biased exponent
   in [2, 254] (cloth_link.cpp). It stops before the first record it cannot prove, having written nothing of that
   record; the hook resumes the lifted loop there. Lane 3 (w), which feeds nothing else, is done whatever it holds, as
   the Arm does it (cloth_wlane.hpp); the rule above is then held on lanes 0-2 and the scalars. */
#ifndef CLOTH_LINK_H
#define CLOTH_LINK_H
#include <stddef.h>
#include <stdint.h>
#include "cloth_why.h"
#ifdef __cplusplus
extern "C" {
#endif

/* what the loop leaves in registers after its last record (the hook copies it to the Ctx when done == n) */
typedef struct ClothLinkLast {
    uint32_t ia, ib;          /* the record's two u16 particle indices (+0, +2) */
    uint32_t r;               /* v3 (all four lanes): the reciprocal length, or 0 when the squared length was not above
                                 the tiny constant */
    uint32_t ima, imb, k;     /* v4, v5, v6 lane 0 (the rest zero): pdata[a]+4, pdata[b]+4, the record's stiffness */
    uint32_t a[4];            /* v7: slot a as loaded */
    uint32_t br[4];           /* v2: slot b as reloaded after the store of slot a */
    uint32_t b2[4];           /* v1: slot b as stored */
} ClothLinkLast;

typedef struct ClothLink {
    /* in */
    uint8_t *pos;             /* x23: 16-byte slots (4 floats), indexed by the records' u16s; read and written */
    const uint8_t *pdata;     /* x24: 16 bytes a particle; the float at +4 is read (an inverse mass) */
    const uint8_t *rec;       /* [x20 + 0x28]: n records of 12 bytes */
    uint32_t n;               /* x9, >= 1 */
    uint32_t s0;              /* v0 lane 0 (bits): the solve's scalar */
    int fz;                   /* FPCR.FZ */
    uint32_t fpsr_in;         /* the guest FPSR at the call (lane 3's flags: cloth_wlane.hpp) */
    /* out */
    uint32_t done;            /* records done (stored); record `done` (if < n) was not touched */
    uint32_t fpsr;            /* FPSR bits the Arm loop raised over those records, IXC aside (IDC under FZ) */
    uint32_t slot_lo, slot_hi; /* the lowest and highest slot written (slot_lo > slot_hi: none) */
    ClothLinkLast last;       /* valid when done == n */
} ClothLink;

/* The vector kernel (SSE4.1) where the build has it, else the scalar one. Both give the same answers. */
void cloth_link_81c86720(ClothLink *b);
void cloth_link_81c86720_scalar(ClothLink *b);
/* (HOS_CLOTH_DECLINES, host/oot_cloth.c) record i's first failing check as the scalar kernel makes them, the entry
   check first (cloth_why.h); 1 when one fails (the kernel stops there), 0 when the record is in the class. */
int cloth_link_81c86720_why(const ClothLink *b, uint32_t i, ClothWhy *w);
/* (tests) 1 when the vector kernel is compiled in */
int cloth_link_81c86720_has_simd(void);
/* (tests) the FRSQRTE estimate of a positive normal float as the kernel computes it */
uint32_t cloth_link_81c86720_frsqrte(uint32_t bits);

#ifdef __cplusplus
}
#endif
#endif
