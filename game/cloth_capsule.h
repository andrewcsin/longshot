/* (longshot) The capsule collidable's batch kernel of the game's Havok cloth, f_81b8c000, mode 0, on host code: bit for bit
   the game's particle stores, for game/oot_cloth.c's HOS_NATIVE_CLOTH. C interface; cloth_capsule.cpp is the kernel.

   What the routine does in mode 0 (read from its instructions; OoT-Modding's longshot-dev/cloth-rewrite-tools/step9_*.py
   read them symbolically and prove what is said here): a capsule A..B (A, B at sp+0x2d0 / sp+0x2e0 of its frame, the
   radius `rad` and 1 / |B - A|^2 `k` at sp+0x300 / sp+0x304) against a list of particles, 16 a record (32 bytes of u16
   indices, with 16 radii and 16 frictions in two 64-byte arrays a record) and a tail of n & 15 particles one at a time
   (their radius and friction from the particle data, 16 bytes a particle: +8, +0xc). Per particle, every lane x, y, z,
   w of a 16-byte slot computed as written (lane 3 too: it is stored):
     AB = B - A, e = P - A, t = clamp(((AB.z e.z + (AB.x e.x + AB.y e.y)) * k), C = A + AB t, d = P - C,
     L = eps + (d.z^2 + (d.x^2 + d.y^2)), r = rsqrt(L) by FRSQRTE and two FRSQRTS steps, 0 when L <= 0x007fffff
     (the subnormal constant: 0 under FZ), contact when (L r - rad) - R < 0;
     on contact: n = d r, S = C + n rad, s = R - ((n.x (P-S).x + n.y (P-S).y) + n.z (P-S).z), P' = P + n s;
     the surface velocity V = v + w x (S - c) (v, w, c: the collidable's +0x70, +0x80, +0x50; V.w = v.w + 0),
     rel = (P' - Q) - V dt (Q the previous position, dt at sp+0x2a0), T = rel - n ((n.x rel.x + n.y rel.y) + n.z rel.z),
     Q' = Q + T f (f the friction).
   Records: t = FMIN(FMAX(t*k, 0), one) and eps, one per lane of the group of four (sp+0x70, sp+0x80); stored per group of
   four lanes, P' for every contacting lane, and Q' as the game's code has it: the FIRST TWO contacting lanes of a group
   share one store, Q'(first) = T(second) f(second) + (Q(first) + T(first) f(first)), the second's Q is left as it was;
   every later contacting lane its own Q'. The tail: t clamped by FCMP/FCSEL (t < 0: +0; t > 1: 1; else t: -0 stays -0),
   no eps, the root skipped by a branch; P', Q' as above. (The orders of some FADD / FMUL operands differ between the
   game's copies; that changes only which of two NaN operands an operation returns, and every NaN here is the default
   NaN: see below.)

   The kernels prove each record and each tail particle before anything of it is stored; the first they cannot prove,
   and everything after it, is left to the lifted code (`done` says how far they got). A record or particle is proven
   when the call's float state is the game's (the hook checks: FPCR round to nearest without DN, AH, traps (FZ either
   way), FPSR already holding IOC, DZC, OFC, UFC, IXC and IDC: then no FPSR bit can change) and:
     - every float it reads is a number or exactly the default NaN 0x7fc00000; then every NaN the Arm makes or passes on is
       0x7fc00000 (DN off: a NaN operand is passed on as it is, an invalid operation gives the default NaN), and the host's
       NaNs are made 0x7fc00000 where they leave (stores, registers);
     - under FZ, no value it reads or computes (that reaches a store or the contact test) is a nonzero of magnitude at most
       2^-126: then FZ flushes nothing and no result was tiny before rounding, so IEEE's round to nearest is the Arm's;
     - FRSQRTE's input is a positive normal (the Arm's 8-bit table), +0, +inf or a NaN; FRSQRTS's operands' product is in
       [1/8, 8] (exact in binary64, rounded once), or one is a NaN, or the pair is infinity and zero (1.5).
   Records also need their 16 indices distinct (the game's later groups read positions again after the earlier groups'
   stores) and, with the tail, the hook checks that the arrays written meet nothing read. */
#ifndef CLOTH_CAPSULE_H
#define CLOTH_CAPSULE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothCapsule {   /* the call's constants, as bits */
    uint32_t a[4], b[4];        /* the capsule's ends (sp+0x2d0, sp+0x2e0) */
    uint32_t rad, k;            /* sp+0x300, sp+0x304 */
    uint32_t eps[4], one[4];    /* sp+0x70, sp+0x80 (records only) */
    uint32_t dt;                /* sp+0x2a0 */
    uint32_t c[4], v[4], w[4];  /* the collidable +0x50, +0x70, +0x80 */
    int fz;                     /* FPCR.FZ */
} ClothCapsule;

/* stop reasons (`why`) */
enum { CLOTH_CAP_ALL = 0, CLOTH_CAP_VALUES = 1, CLOTH_CAP_INDEX = 2 };

typedef struct ClothCapRecords {
    const ClothCapsule *k;
    const uint8_t *recs;       /* record 0's 16 u16 indices (32 bytes a record) */
    const uint8_t *rad, *fric; /* record 0's 16 radii, 16 frictions (64 bytes a record each) */
    uint8_t *pos, *prev;       /* the slots' bases (16 bytes a slot, by index) */
    uint32_t n;                /* records to do */
    uint32_t done;             /* out: records done (each whole) */
    uint32_t why;              /* out: why it stopped before n */
    uint32_t contacts;         /* out: contacting lanes in the records done */
    uint32_t nocontact;        /* out: records done with no contact */
    uint16_t *masks;           /* (HOS_CLOTH_COUNTS) when not NULL: each record done's 16 lanes in contact, bit j = lane j */
} ClothCapRecords;

typedef struct ClothCapTail {
    const ClothCapsule *k;
    const uint8_t *idx;        /* the tail's u16 indices */
    uint8_t *pos, *prev;       /* the slots' bases */
    const uint8_t *pd;         /* the particle data (16 bytes a particle: +8 radius, +0xc friction) */
    uint32_t n;                /* particles to do */
    uint32_t done, why;        /* out */
    uint32_t contacts;         /* out */
    /* out, when done > 0: what the last particle done leaves in v2-v7, v16 (its path: root taken or not, contact or not)
       and, when a particle done had a contact, v17 as the last such left it */
    uint32_t v2[4], v3[4], v4[4], v5[4], v6[4], v7[4], v16[4], v17[4];
    int last_contact;          /* the last particle done had a contact */
    int v17_set;               /* some particle done had a contact */
    uint32_t last_off;         /* the last particle done's index << 4 (x12) */
} ClothCapTail;

void cloth_capsule_records(ClothCapRecords *r);
void cloth_capsule_tail(ClothCapTail *t);
/* the same lane by lane in plain C++ (the reference; what a build without SSE4.1 runs) */
void cloth_capsule_records_scalar(ClothCapRecords *r);
void cloth_capsule_tail_scalar(ClothCapTail *t);

#ifdef __cplusplus
}
#endif
#endif
