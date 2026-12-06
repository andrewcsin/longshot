/* Native versions of three Havok AI collision avoidance routines, bit-exact against the game's (the crowd crate's hooks,
   game/crates/crowd/src, answer the lifted routines with them). Plain C with SSE2 intrinsics (no C++ runtime).
   What each computes: docs/dev/reference/native-crowd/SPEC.md. This header is the interface; crowd_kernels.c implements
   it. */
#ifndef CROWD_KERNELS_H
#define CROWD_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A guest range as a host pointer, or NULL when [a, a + n) is not wholly in mapped guest memory. A kernel asks for a
   range only on the path where the game's routine reads it; asking reads nothing. */
typedef void *(*CrowdRange)(uint64_t a, uint64_t n);

/* The solver's constants (the game's read-only data): a cell that holds the constant table's address (rows: SPEC.md
   section 0, "Constants"), and the two rows the neighbour routine reads by fixed address where the two characters
   overlap (the offset row and the step row). */
#define CROWD_CONSTANTS_CELL 0x84ca4680ull
#define CROWD_CONST_OFFSET_ROW 0x83eb0a10ull
#define CROWD_CONST_STEP_ROW 0x83eb0bb0ull

/* why a call was declined (nothing written; the lifted routine runs) */
enum { CROWD_OK = 0, CROWD_NO_SSE, CROWD_RANGE, CROWD_ALIAS, CROWD_POINT, CROWD_FLAGS, CROWD_OUT, CROWD_FCMP, CROWD_FPX,
       CROWD_MONITOR, CROWD_STATE, CROWD_NREASONS };
#define CROWD_REASON_NAMES {"ok", "no_sse", "range", "alias", "point", "flags", "out", "fcmp", "fpx", "monitor", "state"}

/* What a done call leaves: the bytes to store (the hook stores them, or compares them in check mode), the return value,
   the condition flags the routine ends with, and the float status bits to OR in. */
typedef struct CrowdOut {
    uint64_t table_at, acc_at;   /* guest addresses of the 512-byte score table and the 16-byte accumulator */
    int table_w, acc_w;          /* written by this call? */
    uint32_t result, nzcv, fpsr_or;  /* return value; N Z C V as bits 3..0; FPSR bits (IOC 1, DZC 2, OFC 4, UFC 8, IXC 16) */
    int path;                    /* (tests) the way out; see INTERFACE.md */
    uint8_t table[512], acc[16];
    uint64_t pen_at;             /* (neighbour routine) the 512-byte penalty table */
    int pen_w;
    int clear_v89;               /* (neighbour routine) the upper 64 bits of vector registers 8 and 9 end zero */
    uint8_t pen[512];
} CrowdOut;

/* The capsule obstacle routine (SPEC.md section 1). x = the eight argument registers at entry, stack = the stack
   pointer at entry (the stack argument is the 8-byte word there), fz = FPCR.FZ. Returns 1 when done (*o filled, nothing
   written to guest memory), 0 when declined (*why). */
int crowd_capsule_820e2520(const uint64_t x[7], uint64_t stack, int fz, CrowdRange range, CrowdOut *o, int *why);

/* The neighbour routine (SPEC.md section 2). The same contract. */
int crowd_agent_820e1d60(const uint64_t x[8], uint64_t stack, int fz, CrowdRange range, CrowdOut *o, int *why);

/* The best-candidate loop (SPEC.md section 3). x, v = the routine's integer and vector state at the loop's head (slot
   meanings: INTERFACE.md); the answer is the state at the loop's exit (every slot the loop writes; the others as
   given) and the float status bits to OR in. */
typedef struct CrowdLoop {
    uint64_t monitor;    /* the thread's Havok monitor (the word in its cell) */
    uint64_t scratch;    /* the scratch word: bytes_base + 248 when the stream is 0, else 0 */
    uint64_t stream;     /* the monitor's stream (the word at monitor + 0x3e8) */
    uint64_t times_end;  /* TIMES + 512 */
    uint64_t pen_end;    /* PEN + 512 */
    uint64_t groups;     /* groups done: 32 */
    uint64_t v[32][2];
    uint32_t fpsr_or;
} CrowdLoop;
int crowd_choose_820e3140(const uint64_t x[32], const uint64_t v[32][2], int fz, CrowdRange range, CrowdLoop *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
