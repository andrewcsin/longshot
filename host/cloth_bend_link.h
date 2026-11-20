/* Native kernel for the game's Havok cloth solver: the loop of f_81c7d2e0 ("TtBend Link Constraints", main+0x1c5d2e0),
   the cloth's bend links.

   f_81c7d2e0 is a Havok timer scope (monitor stream begin / end, calls) around one Gauss-Seidel pass over n 20-byte
   bend links: u16 particle slots p1 (+0), p2 (+2), then floats lo (+4), hi (+8), k_lo (+0xc), k_hi (+0x10). The native
   side answers only the pass (the splice sits at the loop's entry block 0x81c7d468; the timer code stays lifted).

   The kernel takes plain pointers (resolved and range-checked by the hook) and answers link by link. It does a link
   only when it can prove the host's IEEE arithmetic gives the Arm bits and that the Arm loop raises no FPSR flag but
   IXC (already set: the hook's RECOMP_FPX_OPEN gate) and IDC under FZ (reported in `fpsr`): every operand of every
   float operation zero or of magnitude in [2^-63, 2^63), see cloth_bend_link.cpp. It stops before the first link it
   cannot prove, having written nothing of that link; the hook hands the rest to the lifted loop. Lane 3 (w), which feeds
   nothing else, is done whatever it holds, as the Arm does it (cloth_wlane.hpp); the rule above is then held on lanes
   0-2 and the scalars. */
#ifndef CLOTH_BEND_LINK_H
#define CLOTH_BEND_LINK_H
#include <stddef.h>
#include <stdint.h>
#include "cloth_why.h"
#ifdef __cplusplus
extern "C" {
#endif

/* what the loop leaves in registers after its last link (the hook copies it to the Ctx when done == n) */
typedef struct ClothBendLinkLast {
    uint32_t p1, p2;        /* the link's slots (x13 = p1 << 4, x12 = p2 << 4) */
    uint32_t v1[4];         /* p2's new position (the last store) */
    uint32_t v2[4];         /* the step for p2: dir * corr * m2 */
    uint32_t m2;            /* s3: the particle word at pdata + 16*p2 + 4 */
    uint32_t r;             /* v4 = (r, r, r, r): the reciprocal length (0 for a zero length) */
    uint32_t v5[2];         /* max(c, lo - len) * k_lo, two lanes */
    uint32_t k_lo, k_hi;    /* s7, s6 */
} ClothBendLinkLast;

typedef struct ClothBendLink {
    /* in */
    uint8_t *pos;           /* x23: 16-byte particle slots (4 floats), indexed by the links' u16s; read and written */
    const uint8_t *pdata;   /* x24: 16 bytes a particle; the float at +4 is read (an inverse mass) */
    const uint8_t *rec;     /* x10 = [x20 + 0x28]: n links of 20 bytes */
    uint32_t n;             /* >= 1 */
    uint32_t c[2];          /* v16 = [[0x84ca4680] + 0x50] (read once at the loop's entry; the game's is (0, 0)) */
    uint32_t s0;            /* the routine's s0 argument (> 0 or NaN here: the routine returned early otherwise) */
    int fz;                 /* FPCR.FZ */
    uint32_t fpsr_in;       /* the guest FPSR at the call (lane 3's flags: cloth_wlane.hpp) */
    /* out */
    uint32_t done;          /* links done (stored); link `done` (if < n) was not touched */
    uint32_t fpsr;          /* FPSR bits the Arm loop raised over those links, IXC aside (IDC under FZ) */
    uint32_t slot_lo, slot_hi; /* the lowest and highest slot written (slot_lo > slot_hi: none) */
    ClothBendLinkLast last;     /* valid when done == n */
} ClothBendLink;

/* The vector kernel (SSE4.1) where the build has it, else the scalar one. Both give the same answers. */
void cloth_link_81c7d2e0(ClothBendLink *b);
void cloth_link_81c7d2e0_scalar(ClothBendLink *b);
/* (HOS_CLOTH_DECLINES, host/oot_cloth.c) link i's first failing check as the scalar kernel makes them, the entry checks
   first (cloth_why.h); 1 when one fails (the kernel stops there), 0 when the link is in the class. */
int cloth_link_81c7d2e0_why(const ClothBendLink *b, uint32_t i, ClothWhy *w);
/* (tests) 1 when the vector kernel is compiled in */
int cloth_link_81c7d2e0_has_simd(void);
/* (tests) the FRSQRTE estimate of a positive normal float as this kernel computes it */
uint32_t cloth_link_frsqrte32(uint32_t bits);

#ifdef __cplusplus
}
#endif
#endif
