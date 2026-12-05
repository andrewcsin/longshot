/* (longshot) Native versions of two routines of the game's effect and sound trigger code, bit for bit
   (host/oot_fxtriggers.c answers the game's routines with them, HOS_NATIVE_FXTRIGGERS). Plain C. What each computes:
   SPEC.md; the contract: INTERFACE.md. Neither routine calls anything, takes a lock, or starts, stops or queues a sound
   or an effect: each computes values from its inputs. */
#ifndef FXT_KERNELS_H
#define FXT_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The float status bits, as the kernels report them in *fpsr (the Arm FPSR's cumulative bits) */
#define FXT_FPSR_IOC 0x01u   /* invalid operation */
#define FXT_FPSR_DZC 0x02u   /* division by zero */
#define FXT_FPSR_OFC 0x04u   /* overflow */
#define FXT_FPSR_UFC 0x08u   /* underflow */
#define FXT_FPSR_IXC 0x10u   /* inexact (already set whenever a kernel is called: never needs reporting) */
#define FXT_FPSR_IDC 0x80u   /* an input denormal read as zero under flush-to-zero */

/* 1. The effect link's "set the emitter's matrix" (SPEC.md section 1).
   matrix: the emitter's 64-byte matrix as the caller hands it over (four rows of four floats: three axes, then a
   position row). fz: 1 when flush-to-zero is on for this call, else 0.
   Returns 1 when done: out = the 80 bytes the routine stores (three unit axes, the position row, the three axis
   lengths and a zero word), *fpsr = the status bits the routine raises (bits other than IXC; 0 when none).
   Returns 0 when declined: out and *fpsr untouched.
   (The routine also copies the 64 matrix bytes into the object unchanged; the caller does that copy.) */
int fxt_emitter_axes(const uint8_t matrix[64], int fz, uint8_t out[80], uint32_t *fpsr);

/* 2. A sound's angle against an axis as a fraction between two limits (SPEC.md section 2). */
typedef struct FxtAngleCall {
    const uint8_t *position;   /* 12 bytes: the point, three floats */
    const uint8_t *matrix;     /* 48 bytes: three rows of four floats (a 3x3 part and a translation column) */
    const uint8_t *table;      /* 1,032 bytes: the engine's arctangent table, 129 rows of {u32 angle, float slope} */
    uint32_t near_limit;       /* float bits: the length at or below which the spread's ratio counts as zero */
    uint32_t spread;           /* float bits: the spread factor */
    uint32_t lo, hi;           /* the two angle limits, in the engine's angle unit (2^32 a turn) */
    uint32_t axis, side_axis;  /* the two axis numbers (meaningful: 0, 1, 2) */
    int fz;                    /* 1 when flush-to-zero is on for this call, else 0 */
} FxtAngleCall;

/* Returns 1 when done: *answer = the float bits of the routine's result, *fpsr = the status bits it raises (bits other
   than IXC; 0 when none). Returns 0 when declined: *answer and *fpsr untouched. */
int fxt_angle_fraction(const FxtAngleCall *call, uint32_t *answer, uint32_t *fpsr);

#ifdef __cplusplus
}
#endif
#endif
