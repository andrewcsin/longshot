/* (longshot) A batch kernel's LAST record of 16 particles on host code, its whole exit state included: the capsule
   collidable's f_81b8c000 and the sphere collidable's f_81c1a240 of the game's Havok cloth, mode 0, for host/oot_cloth.c's
   HOS_NATIVE_CLOTH. C interface; cloth_lastrec.cpp is the evaluator, cloth/cloth_lastrec_tables.h its tables (made by
   the build from the game's image: nx2/cloth_gen.py).

   A record (read from the routine's instructions: nx2/cloth_gen.py, on its symbolic reader nx2/cloth_sym.py) is a header
   (the 16 particles' contact tests, their values spilled to the frame), then, when a particle is in contact, four groups
   of four, each a check and, when the group has a contact, one of 15 cases by a jump table, then the next-record block.
   Every record leaves values in about 50 registers and 124 frame words; the next record's header writes all of them
   again, so only the last record's state is the routine's (step 9). The tables give
   every value the record leaves and stores as a node of its inputs, operand order as the instructions have it:
     PF   per-particle nodes: a lane value of one particle (its position P, previous position Q, radius R, friction F, its
          place's lanes of the vector constants at sp+0x70 and sp+0x80) and of the call's shared words, one DAG for all
          particles: evaluated for the 16 at once (a lane a particle, four groups of four). Phase 0 (the nodes the header,
          the checks and the branches need) for every group; phase 1 for the groups a taken case needs.
     RL   record-level nodes: the pair's shared previous-position store, the masks' ORs and the dispatch's sums, the
          indices, addresses, the loop's invariant registers and the shared words.
     LOC  where each value goes: x register r (0..30), v register lane 32 + 4 r + l, frame word 256 + offset / 4. A
          location a case writes and the header does not (the sphere's case 15 of groups 0-2: 20 frame words; none in the
          capsule, step 9's proof 3) keeps the value of the LAST record that wrote it: flagged sticky, written by every
          record (regs 0 too).
     ST   the stores (a slot's address and its four lanes), in the routine's order.
     TAB  per table (the header; group g with contact set m at 1 + 16 g + m, m = 0 the check alone) its ranges.
     CTRL the record's own branches as RL values: the header's "any contact" (cbz), and per group its check (cbz) and its
          case's address (br, one of the group's 15 targets).
   The exit state is the header's table, then (when the header's branch finds a contact) each group's table for the set its
   own branches select, in order (nx2/cloth_gen.py's composition proof: every set with one or two groups in contact and
   random others, node for node against the routine's full paths). Loads of a slot read the value before the record
   unless the record stored that very slot first: the record's 16 indices must be distinct and the slots written must
   meet nothing read (the evaluator checks the first, the hook the second).

   Exact when (as cloth_capsule.h): the hook's gate (FPCR round to nearest without DN, AH or traps, FZ either way; FPSR
   already holding IOC, DZC, OFC, UFC, IXC, IDC) and, for every float node evaluated (PF and RL; inputs read as floats
   included): every NaN read is 0x7fc00000; under FZ no value is a nonzero of magnitude at most 2^-126 (the compares flush
   their operands as the Arm does, which matters for the routine's subnormal constant only); FRSQRTE inputs positive
   normal, +0, +inf or NaN; FRSQRTS products in [1/8, 8], a NaN or inf x 0. Then IEEE round to nearest gives the Arm's
   values and every NaN is made 0x7fc00000, as the Arm's are. A record that is not proven writes nothing. */
#ifndef CLOTH_LASTREC_H
#define CLOTH_LASTREC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothLrPf { uint8_t op, chk; uint16_t a, b; uint32_t k; } ClothLrPf;   /* chk: a float, checked */
typedef struct ClothLrSh { uint8_t reg; uint32_t off; } ClothLrSh;   /* reg 31: the frame (sp), 32: an image address */
typedef struct ClothLrRl { uint8_t op, k; uint16_t a, b, c, d; uint64_t aux; } ClothLrRl;
typedef struct ClothLrLoc { uint16_t dest, src; uint8_t pf, j; } ClothLrLoc;   /* pf 1: src a PF node of particle j; 2: sticky */
typedef struct ClothLrSt { uint16_t addr, v[4]; } ClothLrSt;
typedef struct ClothLrTab { uint16_t rl_lo, rl_hi, loc_lo, loc_hi, st_lo, st_hi; uint8_t groups; } ClothLrTab;
typedef struct ClothLrCtrl {   /* (base, table: each group's jump table, base + 4 entry = its target) */
    uint16_t node[9];
    uint8_t bits[9];
    uint64_t target[4][15], base[4], table[4];
    uint16_t disp[4][2];   /* each group's dispatch: the RL range of its br target, run only when its check finds a contact */
} ClothLrCtrl;
typedef struct ClothLrProg {   /* (pf, rl, st: NULL, the code has them; loc kept for the tests' sticky check) */
    const ClothLrPf *pf;
    uint16_t npf, npf0;
    const ClothLrSh *sh;
    uint16_t nsh;
    const ClothLrRl *rl;
    const ClothLrLoc *loc;
    const ClothLrSt *st;
    const ClothLrTab *tab;
    const ClothLrCtrl *ctrl;
    uint16_t lane_off[2];   /* the frame offsets of the two per-lane vector constants (eps, one; 0: none) */
    uint16_t frame;         /* the frame bytes the record reads and writes (from sp) */
    uint16_t nrl;           /* RL values */
} ClothLrProg;

extern const ClothLrProg cloth_lr_81b8c000;   /* the capsule */
extern const ClothLrProg cloth_lr_81c1a240;   /* the sphere */

enum { CLOTH_LR_OK = 0, CLOTH_LR_VALUES = 1, CLOTH_LR_INDEX = 2, CLOTH_LR_MEMORY = 3, CLOTH_LR_BRANCH = 4 };

typedef struct ClothLr {
    const ClothLrProg *p;
    int fz;
    const uint64_t *x;          /* the context's x registers at the record loop's head (its invariants; x8, x9 not read) */
    uint8_t *frame;             /* host address of sp: p->frame bytes, read and the record's words written */
    const uint8_t *idx;         /* the record's 16 u16 indices */
    const uint8_t *rad, *fric;  /* the record's 16 radii, 16 frictions */
    uint8_t *pos, *prev;        /* host addresses of the slots' bases */
    uint64_t gpos, gprev, span; /* their guest addresses and the bytes they span (the stores' addresses must fall there) */
    void *(*mem)(uint64_t a, uint64_t n);   /* other guest memory (shared words at a register, the dispatch's loads) */
    int regs;                   /* 0: the stores and the sticky frame words only (a record that is not the last) */
    /* out (regs): the registers the record leaves */
    uint64_t xo[31];
    uint32_t xset;
    uint32_t vo[32][4];
    uint32_t vset;
    uint32_t why;
    uint16_t contact;           /* the particles in contact (bit j: particle j), as the branches found them */
} ClothLr;

/* 1: done (stores and frame written, xo / vo filled), 0: not proven, nothing written (`why`) */
int cloth_lastrec(ClothLr *r);
int cloth_lastrec_scalar(ClothLr *r);   /* the same lane by lane (the reference; what a build without SSE4.1 runs) */

#ifdef __cplusplus
}
#endif
#endif
