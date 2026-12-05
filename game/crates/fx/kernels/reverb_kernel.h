/* Host interface for the reverb effect. See INTERFACE.md and SPEC.md. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The effect object, as far as the reverb reads or writes it. Offsets are from the object's start; the first 0x2a0
   bytes belong to the rest of the game and are neither read nor written. A "line" field holds the guest address of a
   delay line (host address = bias + guest address, in 64-bit unsigned arithmetic); lengths and places count cells. */
typedef struct ReverbEffect {
    uint8_t other[0x2a0];
    uint8_t on;                     /* +0x2a0  0: the effect is off (the caller does not call the kernel then) */
    uint8_t mute;                   /* +0x2a1  exactly 1: muted */
    uint8_t pad0[2];
    uint32_t mode;                  /* +0x2a4  2: four channels in and out; 0: one value out; any other: two out */
    uint8_t pad1[0x50];
    float level;                    /* +0x2f8  the output level */
    uint8_t pad2[4];
    uint8_t stage1_on;              /* +0x300  not 0: stage 1 runs */
    uint8_t pad3[0x4f];
    uint64_t s1_line[4];            /* +0x350  stage 1's four delay lines of floats */
    int32_t s1_len;                 /* +0x370  their common length */
    int32_t s1_wrap;                /* +0x374  the length in 1/1024 cell (added to a negative read position) */
    int32_t s1_target[4];           /* +0x378  the delay each line moves toward, in 1/1024 cell */
    int32_t s1_pos;                 /* +0x388  the common write place                      (state) */
    int32_t s1_delay[4];            /* +0x38c  each line's current delay, in 1/1024 cell    (state) */
    uint8_t pad4[4];
    uint64_t s1_cells;              /* +0x3a0  stage 1's line of 16-byte cells (four floats each) */
    uint8_t pad5[8];
    float s1_gain_read[4];          /* +0x3b0  the all-pass gain on the cell read at the read place */
    float s1_gain_old[4];           /* +0x3c0  the all-pass gain on the old cell at the write place */
    int32_t s1_cells_len;           /* +0x3d0 */
    int32_t s1_cells_write;         /* +0x3d4  (state) */
    int32_t s1_cells_read;          /* +0x3d8  (state) */
    uint8_t pad6[4];
    float s1_filter_keep[4];        /* +0x3e0  the one-pole filter's gain on its previous output */
    float s1_filter[4];             /* +0x3f0  the filter's previous output                (state) */
    float s1_filter_in[4];          /* +0x400  the filter's gain on its input */
    float s1_feedback[4][4];        /* +0x410  the feedback matrix: four rows of four */
    uint8_t stage2_on;              /* +0x450  not 0: stage 2 runs */
    uint8_t pad7[0x3f];
    uint64_t s2_cells;              /* +0x490  stage 2's line of 16-byte cells */
    uint8_t pad8[4];
    int32_t s2_cells_len;           /* +0x49c */
    int32_t s2_cells_pos;           /* +0x4a0  (state) */
    uint8_t pad9[4];
    uint64_t s2_a_line[4];          /* +0x4a8  stage 2's first four delay lines of floats */
    int32_t s2_a_len[4];            /* +0x4c8 */
    int32_t s2_a_pos[4];            /* +0x4d8  (state) */
    uint8_t pad10[8];
    float s2_filter_keep[4];        /* +0x4f0 */
    float s2_filter[4];             /* +0x500  (state) */
    float s2_filter_in[4];          /* +0x510 */
    uint64_t s2_b_line[4];          /* +0x520  stage 2's second four delay lines of floats */
    int32_t s2_b_pos[4];            /* +0x540  (state) */
    int32_t s2_b_len[4];            /* +0x550 */
    float s2_b_gain[4];             /* +0x560 */
    float s2_wet;                   /* +0x570  stage 2's output gain */
    uint8_t pad11[12];
    float in_matrix[4][4];          /* +0x580  four rows of four */
    float out_matrix[4][4];         /* +0x5c0  four rows of four */
    float gain_direct;              /* +0x600  two channels in: the gain of a channel into its own two inputs */
    float gain_cross;               /* +0x604  ... and into the other two */
    float centre_gain;              /* +0x608  six channels: the centre's gain into both fronts */
    uint8_t pad12[4];
} ReverbEffect;

#define REVERB_AT(f, o) _Static_assert(offsetof(ReverbEffect, f) == (o), #f)
REVERB_AT(on, 0x2a0); REVERB_AT(mute, 0x2a1); REVERB_AT(mode, 0x2a4); REVERB_AT(level, 0x2f8);
REVERB_AT(stage1_on, 0x300); REVERB_AT(s1_line, 0x350); REVERB_AT(s1_len, 0x370); REVERB_AT(s1_wrap, 0x374);
REVERB_AT(s1_target, 0x378); REVERB_AT(s1_pos, 0x388); REVERB_AT(s1_delay, 0x38c); REVERB_AT(s1_cells, 0x3a0);
REVERB_AT(s1_gain_read, 0x3b0); REVERB_AT(s1_gain_old, 0x3c0); REVERB_AT(s1_cells_len, 0x3d0);
REVERB_AT(s1_cells_write, 0x3d4); REVERB_AT(s1_cells_read, 0x3d8); REVERB_AT(s1_filter_keep, 0x3e0);
REVERB_AT(s1_filter, 0x3f0); REVERB_AT(s1_filter_in, 0x400); REVERB_AT(s1_feedback, 0x410);
REVERB_AT(stage2_on, 0x450); REVERB_AT(s2_cells, 0x490); REVERB_AT(s2_cells_len, 0x49c); REVERB_AT(s2_cells_pos, 0x4a0);
REVERB_AT(s2_a_line, 0x4a8); REVERB_AT(s2_a_len, 0x4c8); REVERB_AT(s2_a_pos, 0x4d8); REVERB_AT(s2_filter_keep, 0x4f0);
REVERB_AT(s2_filter, 0x500); REVERB_AT(s2_filter_in, 0x510); REVERB_AT(s2_b_line, 0x520); REVERB_AT(s2_b_pos, 0x540);
REVERB_AT(s2_b_len, 0x550); REVERB_AT(s2_b_gain, 0x560); REVERB_AT(s2_wet, 0x570); REVERB_AT(in_matrix, 0x580);
REVERB_AT(out_matrix, 0x5c0); REVERB_AT(gain_direct, 0x600); REVERB_AT(gain_cross, 0x604);
REVERB_AT(centre_gain, 0x608);
_Static_assert(sizeof(ReverbEffect) == 0x610, "ReverbEffect size");
#undef REVERB_AT

/* The routine's constants (game data; the caller finds them): SPEC.md "Constants". */
typedef struct ReverbConstants {
    float mix[4][4];       /* the constant mixing vectors M0..M3 */
    float fold[2][4];      /* the fold vectors F1, F2 */
    float table[128][4];   /* the interpolation table: 128 rows of four weights */
    float mono;            /* the one-value output's scale */
} ReverbConstants;

/* The six sample buffers, in this order. Two channels use FRONT_LEFT and FRONT_RIGHT; four channels add REAR_LEFT
   and REAR_RIGHT; six channels use all six. */
enum { REVERB_FRONT_LEFT, REVERB_FRONT_RIGHT, REVERB_CENTRE, REVERB_LFE, REVERB_REAR_LEFT, REVERB_REAR_RIGHT };

/* Results. 0: done. Otherwise one or more reasons it must not be believed (INTERFACE.md "Declining"). */
enum {
    REVERB_DONE = 0,
    REVERB_NONFINITE = 1,    /* a NaN or an infinity was read */
    REVERB_INVALID = 2,      /* an invalid operation or an overflow happened (a conversion out of range included) */
    REVERB_BOUNDARY = 4,     /* Arm and the lift can round differently at minimum normal under FZ */
    REVERB_OUTSIDE = 8,      /* a delay line was to be read outside its length */
    REVERB_UNSUPPORTED = 16, /* this build cannot do the call */
    REVERB_STORAGE = 32      /* temporary storage could not be obtained */
};

/* The caller validates the mapped layout (INTERFACE.md). fz is 0 or 1.
   flags_set includes every cumulative float exception (0x9f). On success,
   write zero to *raised. On decline, preserve all inputs, memory and *raised. */
int reverb_process(const ReverbConstants *k, ReverbEffect *e, uintptr_t bias, int32_t *const io[6], uint32_t channels,
                   uint32_t count, uint32_t fz, uint32_t flags_set, uint32_t *raised);
