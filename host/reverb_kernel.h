/* (longshot) A native version of the game's reverb, sample for sample and bit for bit (host/oot_reverb.c wires it,
   HOS_NATIVE_REVERB).

   f_8372a5a0 (main+0x372a5a0, 610 instructions; the six-channel path is a leaf): x0 the effect object, w1 the channel
   count, x2 six pointers to s32 sample buffers (front left
   +0, front right +8, centre +0x10, low frequency +0x18, rear left +0x20, rear right +0x28), w3 the sample count.
   One loop pass a sample:
     - with the byte at +0x2a1 set all six samples are zeroed and nothing else happens;
     - the centre sample times the gain at +0x608 is added (as an integer) to both fronts; centre and low frequency
       are zeroed;
     - the fronts and rears (mode 2 at +0x2a4) or the fronts times the gains at +0x600 / +0x604 (other modes) become
       four floats and go through a constant 4x4 mix, the 4x4 at +0x580 and a constant fold: the dry four;
     - stage 1 (byte at +0x300): four delay lines of one length (pointers +0x350.., length +0x370, one write place
       +0x388) read at four moving distances (+0x38c.., slewed by at most 16 a sample toward +0x378..) with a four-tap
       interpolation from a table of 128 rows; a delay line of 4-float cells (+0x3a0, places +0x3d4 / +0x3d8, length
       +0x3d0) as an all-pass (gains +0x3b0 / +0x3c0); a one-pole filter (state +0x3f0, gains +0x3e0 / +0x400); the
       4x4 feedback at +0x410; the four lines are written;
     - stage 2 (byte at +0x450): a second cell delay line (+0x490, place +0x4a0, length +0x49c), eight more delay
       lines each with its own place and length (+0x4a8.. / +0x4d8.. / +0x4c8.., +0x520.. / +0x540.. / +0x550..), a
       one-pole filter (state +0x500, gains +0x4f0 / +0x510), a fixed pattern of sums and differences as the
       feedback, the gains at +0x560 / +0x570;
     - the sum goes back through the constant mix, the 4x4 at +0x5c0, the fold and the level at +0x2f8, and is
       converted to integers: four channels (mode 2), one value to both fronts (mode 0), or two (other modes).
   For two and four channels the outer routine calls the 480-instruction leaf f_8372af30 once a sample. That leaf uses
   the same state computation from the four inputs onward, without the six-channel centre/LFE fold. It has one output
   difference: with stage 2 off it adds the dry fold where the inline path adds the feedback (or its live +0x5b0 row).
   Two channels pass two zero scratch words as inputs three and four; four channels pass FL, FR, RL and RR. It calls
   nothing.

   reverb_run does the same instructions in the same order, one host vector operation an instruction (SSE4.1, fused
   multiply-add; the scalar instructions as scalar operations, so no lane the game does not compute can raise a
   flag), reading and writing the guest's memory as it goes: every parameter is read at the same point of each sample
   as the game's routine reads it. It is exact where the host's IEEE arithmetic is Arm's: FPCR 0 (no flush to zero:
   subnormals are ordinary values on both sides and need no care), every float it loads finite, and no invalid
   operation or overflow (a NaN or an infinity made, a conversion past s32: Arm then saturates or picks a NaN its own
   way). Those it reports instead of answering; the caller then puts back the bytes it saved. FPSR: the only flags a
   clean call can add are IXC (the caller needs it set already) and UFC, reported from the host's underflow flag;
   the two differ in one case, an inexact result that rounds UP to the smallest normal number (Arm calls it tiny,
   before rounding; x86 does not, after), so while UFC is still clear the caller asks for the careful variant, which
   reports any result of exactly that magnitude. */
#pragma once
#include <stdint.h>

typedef struct ReverbRegs {
    uint64_t x[19];        /* x0..x18, in and out (x0 the object, x2 the pointers' block, x3 the count) */
    uint64_t v[25][2];     /* v0..v24, in and out (v8..v15 are not touched) */
} ReverbRegs;

typedef struct ReverbMem {
    uintptr_t bias;            /* add a complete 64-bit guest address to this integer to obtain its host address */
    const uint8_t *vec[6];     /* the six constant vectors the routine loads into v0..v5 (REVERB_VEC0..5) */
    const uint8_t *table;      /* the interpolation table, 128 rows of four floats (REVERB_TABLE) */
    const uint8_t *mono;       /* the float the mono mix is scaled by (REVERB_MONO) */
} ReverbMem;

/* guest addresses of the routine's constants (its ADRP + LDR / ADD) */
#define REVERB_VEC0 0x83e41600ULL
#define REVERB_VEC1 0x83e40740ULL
#define REVERB_VEC2 0x83e40cf0ULL
#define REVERB_VEC3 0x83e40990ULL
#define REVERB_VEC4 0x83e41820ULL
#define REVERB_VEC5 0x83e40750ULL
#define REVERB_TABLE 0x83f83f20ULL
#define REVERB_MONO 0x83e607fcULL

enum {
    REVERB_OK = 0,
    REVERB_NONFINITE = 1,    /* a NaN or an infinity was loaded */
    REVERB_INVALID = 2,      /* the host raised invalid operation, overflow or division by zero */
    REVERB_BOUNDARY = 4,     /* careful variant: a result of exactly the smallest normal magnitude */
    REVERB_UNSUPPORTED = 8   /* built without SSE4.1 and fused multiply-add */
};

/* count samples (>= 1) of a two-, four- or six-channel path, the byte at +0x2a0 not zero. The pointer block always
   has the six-channel layout; the two-channel caller supplies fixed scratch pointers in the rear slots and the
   four-channel caller supplies its rears there. Returns REVERB_OK with *ufc = 1 when
   the game's routine would set FPSR.UFC (else 0), r as the routine leaves x1..x6, x8..x18, v0..v7 and v16..v24 (NZCV
   is always Z and C set: the loop's last SUBS), and the memory written; or the reasons it must not be believed, with
   memory partly written and r undefined. A reason the first sample already shows ends the call there (a state that
   can never be taken costs one sample). */
int reverb_run(const ReverbMem *m, ReverbRegs *r, uint32_t count, uint32_t channels, int careful, int *ufc);
