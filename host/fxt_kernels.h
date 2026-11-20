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
