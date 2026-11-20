/* (longshot) Native versions of routines of the game's effect and sound trigger code, bit for bit (host/oot_fxtriggers.c
   wires them, HOS_NATIVE_FXTRIGGERS). Plain pointers, no Ctx: the hook reads the guest's registers and memory and writes
   back what the kernel says the game's routine leaves. Only routines that compute: none of them starts, stops or queues
   a sound or an effect, takes a lock or calls anything.

   f_8012ba70 (main+0x12ba70, 88 instructions, a leaf), the effect link's "set the emitter's matrix": x0 the object, x1 a
   matrix of four rows of four floats (three axes and a position). The routine copies the 64 bytes to [x0+0x70) and
   splits the three axes into direction and length:
     L = (a2*a2 + a0*a0) + (a3*a3 + a1*a1)   (FMUL .4s, EXT #8, FADD .2s, FADDP: all four lanes of an axis count)
     S = FSQRT(L)
     the unit axis = a * e when S > 0, else zero, with e the reciprocal square root by FRSQRTE and two steps
     (e = FRSQRTE(L); twice: e = e * FRSQRTS(e, L * e))
   and stores the three unit axes and the fourth row at [x0+0x270, x0+0x2b0) and (S0, S1, S2, 0) at [x0+0x2b0). */
#pragma once
#include <stdint.h>

typedef struct FxtMtxRegs {
    uint64_t x[7];        /* out: x8..x14 */
    uint64_t v[8][2];     /* out: v0..v7 (low, high halves) */
    uint64_t w[4][2];     /* out: v16..v18; v19 in (as the caller has it) and out (written only when the first axis is not zero) */
    uint32_t nzcv;        /* out: N Z C V in bits 3..0 (the last FCMP: the third axis's length against zero) */
    uint8_t out[0x50];    /* out: the bytes the routine stores at [x0+0x270, x0+0x2c0) */
} FxtMtxRegs;

/* The routine on a copy of the matrix (src: the 64 bytes at x1 as the routine's loads see them).
   1: r holds every register the game's routine leaves (x8..x14, v0..v7, v16..v19, NZCV; it touches no other) and the
   bytes it stores past the copy; the game's routine would raise no FPSR flag but IXC, which the caller must find set
   already, under an FPCR of 0 or FZ alone. 0: declined, r untouched: a value outside the class.

   The class (in it IEEE single precision gives Arm's bits, FZ changes nothing, and the only flag is IXC): every lane of
   the three axes zero or of magnitude in [2^-31, 2^31). Then a square is zero or in [2^-62, 2^62), L is zero or in
   [2^-62, 2^64), nothing is tiny, infinite or NaN, and FRSQRTE sees a positive normal number (its table: the Arm
   pseudocode's RecipSqrtEstimate). FRSQRTS rounds (3 - a*b)/2 once: exact in binary64 while a*b is in [1/8, 8] (always
   here; tested, a miss declines). The fourth row is only copied: any bits. */
int fxt_mtx_8012ba70(const uint8_t *src, FxtMtxRegs *r);

/* f_806fe5f0 (main+0x6fe5f0, 338 instructions, a leaf), a sound's angle against an axis as a fraction between two
   limits (the cone falloff of the per-sound update): x0 a position (three floats), x1 a 3x4 matrix (rows of four
   floats: rotation and translation), s0 a spread factor, w2 and w3 the angle limits (the engine's u32 angle unit: 2^32
   a turn), w4 and w5 two axis numbers (0..2). The routine
     - inverts the matrix by cofactors (FNMUL / FMADD chains, one FDIV for 1 / determinant) and puts the position
       through the inverse: q;
     - takes q's angle against axis w4 as atan2(|q x axis|, q . axis) by the engine's table (129 rows of {u32 angle,
       float slope} through the pointer at 0x84cb4a78; ratio * 128 splits into the row and the fraction), folded to
       0..2^31;
     - when s0 < 1 and w5 != w4, divides the angle by (1 - s0) * (1 - |q[w5]| / hypot(q[w5], q[third axis])) + s0
       (capped at 2^31);
     - answers 0 at or below w2, 1 at or above w3, else (angle - w2) / (w3 - w2).
   It writes only its own frame of 0x60 bytes below SP (the axis table, q, the third-axis table), calls nothing and
   takes no lock. */
typedef struct FxtAngleRegs {
    uint64_t x[4];        /* x8..x11, in and out */
    uint64_t v[8][2];     /* v0..v7, in (s0 the argument) and out (s0 the answer) */
    uint64_t w[9][2];     /* v16..v24, in and out */
    uint32_t nzcv;        /* in and out */
    uint8_t frame[0x60];  /* in: the bytes at [SP-0x60, SP); out: as the routine leaves them */
} FxtAngleRegs;

/* The routine on host memory: pos 12 bytes, mtx 48 bytes, tab the table's 129 rows (its guest address tab_addr), eps
   the float at 0x83e604ac, sp the guest SP at entry. 1: r holds every register the game's routine leaves (x8..x11,
   v0..v7, v16..v24, NZCV; it touches no other) and its frame's bytes; the game's routine would raise no FPSR flag but
   IXC under an FPCR of 0 or FZ alone. 0: declined, r untouched.

   The class: every float the routine loads and every float result it makes is zero or of magnitude in [2^-63, 2^63)
   (tested on each as it is made: then no operation meets a NaN, an infinity or a subnormal, no product or fused sum
   can be tiny, and IEEE gives Arm's bits); the determinant is not zero (the game then uses registers its caller left);
   the axis numbers are 0..2; the conversions stay in range. Needs the host's fused multiply-add (FMA): without it
   every call is declined. */
int fxt_angle_806fe5f0(const uint8_t *pos, const uint8_t *mtx, const uint8_t *tab, uint64_t tab_addr, const uint8_t *eps,
                       uint64_t sp, uint32_t w2, uint32_t w3, uint32_t w4, uint32_t w5, FxtAngleRegs *r);
