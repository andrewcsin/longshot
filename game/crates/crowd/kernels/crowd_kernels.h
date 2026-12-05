/* Three Havok AI collision avoidance routines answered on the host with the game's exact bits: the interface of their
   kernel, crowd_kernels.c. What each computes: SPEC.md. What each argument and result means, and when a call is
   declined: INTERFACE.md.

   A kernel reads guest memory only through the call's resolver, and never writes guest memory: it returns the bytes
   to store, and the caller stores them. A declined call has returned nothing to store; the caller then runs the
   game's own code. */
#ifndef CROWD_KERNELS_H
#define CROWD_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [a, a + n), or NULL when they are not all mapped. Asking reads nothing. Guest memory
   is one flat mapping: within a range it returned, host and guest addresses differ by the same amount. */
typedef void *(*CrowdRange)(uint64_t a, uint64_t n);

/* The solver's constants, read-only data of the game: a cell holding the constant table's address (its rows: SPEC.md
   section 0, "Constants"), and the two rows the neighbour routine reads by fixed address where the two characters
   overlap (the offset row and the step row). */
#define CROWD_CONSTANTS_CELL 0x84ca4680ull
#define CROWD_CONST_OFFSET_ROW 0x83eb0a10ull
#define CROWD_CONST_STEP_ROW 0x83eb0bb0ull

/* Why a call was declined */
enum {
    CROWD_DONE = 0,     /* (not declined) */
    CROWD_RANGE,        /* a range the routine reads is not mapped */
    CROWD_STORE,        /* a range the routine writes is not mapped, or lies in the game image */
    CROWD_ALIAS,        /* two ranges overlap where SPEC.md 0.4 forbids it */
    CROWD_POINT,        /* (capsule) a zero-length capsule */
    CROWD_VALUE,        /* a value outside the class SPEC.md allows (tiny values, a NaN where none may be, ...) */
    CROWD_OUT,          /* a lane to be stored would be a NaN or a subnormal */
    CROWD_ORDER,        /* a scalar comparison meets a NaN or a subnormal */
    CROWD_MONITOR,      /* (choice) the thread's monitor is absent or recording */
    CROWD_NREASONS
};
#define CROWD_REASON_NAMES {"done", "range", "store", "alias", "point", "value", "out", "order", "monitor"}

/* ---- the two whole routines ---------------------------------------------------------------------------------------- */

/* The capsule obstacle routine's arguments (SPEC.md section 1). Every address is a guest address. */
typedef struct CrowdCapsuleCall {
    uint64_t position;    /* the character's position (4 floats) */
    uint64_t end1, end2;  /* the capsule's two ends (4 floats each) */
    uint64_t radius;      /* the radius pair (2 floats) */
    uint64_t push;        /* the push pair (2 floats) */
    uint64_t block;       /* the candidate block (0x60 bytes) */
    uint64_t table_cell;  /* the cell (8 bytes) holding the score table's address */
    uint64_t stack;       /* the stack pointer at entry: the accumulator's address is the 8-byte word at it, and the
                             routine's own frame is the 0x90 bytes below it */
    int fz;               /* 1 when the call runs with flush-to-zero on, else 0 */
    CrowdRange range;     /* ranges the routine reads */
    CrowdRange store;     /* ranges the routine writes: NULL when not all mapped or when any byte lies in the game image */
} CrowdCapsuleCall;

/* The neighbour routine's arguments (SPEC.md section 2). */
typedef struct CrowdAgentCall {
    uint64_t self;        /* the character (its fields: SPEC.md 2, "Inputs") */
    uint64_t other;       /* the neighbouring character */
    uint64_t normal;      /* the plane's normal (4 floats) */
    uint64_t block;       /* the candidate block (0x58 bytes read) */
    uint64_t pair;        /* the pair G (2 floats) */
    uint64_t push;        /* the push pair K (2 floats) */
    uint64_t table_cell;  /* the cell holding the score table's address */
    uint64_t pen_cell;    /* the cell holding the penalty table's address */
    uint64_t stack;       /* the stack pointer at entry: the accumulator's address is the 8-byte word at it, and the
                             routine's own frame is the 0x10 bytes below it */
    int fz;
    CrowdRange range;
    CrowdRange store;
} CrowdAgentCall;

/* What a done whole call leaves: the routine's return value and the memory it writes. Each region's bytes are stored
   by the caller only when its flag is set, in this order: the accumulator, the penalty table, the score table. */
typedef struct CrowdOut {
    uint32_t result;                       /* the return value (0 or 1) */
    int acc_written, pen_written, table_written;
    uint64_t acc_at, pen_at, table_at;     /* the regions' guest addresses (set when written) */
    uint8_t acc[16];                       /* the accumulator: 4 floats */
    uint8_t pen[512];                      /* (neighbour) the penalty table: 32 groups of 4 floats */
    uint8_t table[512];                    /* the score table: 32 groups of 4 floats */
} CrowdOut;

/* Returns 1 when the call is done (*o filled), 0 when it is declined (*why set; nothing to store). */
int crowd_capsule(const CrowdCapsuleCall *call, CrowdOut *o, int *why);
int crowd_agent(const CrowdAgentCall *call, CrowdOut *o, int *why);

/* ---- the choice loop -------------------------------------------------------------------------------------------- */

/* The loop's inputs (SPEC.md 3.1). A float is passed as its binary32 bits; a row of four is lanes 0..3. */
typedef struct CrowdChooseCall {
    uint64_t times;            /* the time-to-impact table (32 groups of 4 floats) */
    uint64_t pen;              /* the penalty table (32 groups of 4 floats) */
    uint64_t bytes_base;       /* the candidates' byte block: group g + 1's 8 bytes at bytes_base + 8 + 8 g */
    uint64_t monitor_cell;     /* the cell (8 bytes) holding the thread's Havok monitor */
    uint32_t desire_u[2], desire_w[2], scale[2];   /* the three pairs */
    uint32_t cand_u[4], cand_w[4];                  /* group 0's candidates, decoded */
    uint32_t offset[4], step[4];                    /* the decoding rows, four lanes used lane by lane */
    uint32_t threshold[4], reach[4], bias[4], shape[4], gain[4];
    uint32_t axis_u[4], axis_w[4], side_u[4], side_w[4], k_u[4], k_w[4], w_far[4], w_near[4];
    uint32_t lane_mask[4];     /* bits */
    uint32_t best[4];          /* the best score so far, per lane */
    uint32_t best_index[4];    /* its group's index word (u32) */
    uint32_t index[4];         /* group 0's index word (u32) */
    uint32_t index_step[4];    /* added to the index word per group (u32, wrapping) */
    int fz;
    CrowdRange range;
} CrowdChooseCall;

/* What the loop hands to the rest of the routine: per lane, the best score and the index word of its group. */
typedef struct CrowdChooseOut {
    uint32_t best[4];
    uint32_t best_index[4];
} CrowdChooseOut;

/* Returns 1 when done (*o filled), 0 when declined (*why set). */
int crowd_choose(const CrowdChooseCall *call, CrowdChooseOut *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
