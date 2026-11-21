/* Native versions of Havok AI collision avoidance routines, bit-exact against the game's (host/oot_crowd.c answers the
   lifted routines with them). Plain C with SSE2 intrinsics (no C++ runtime, no change to the build). */
#ifndef CROWD_KERNELS_H
#define CROWD_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A guest range as a host pointer, or NULL when [a, a + n) is not wholly in mapped guest memory (Longshot:
   hos_mem_region). The kernels ask for a range only on the path where the game's routine reads it, and asking reads
   nothing. */
typedef void *(*CrowdRange)(uint64_t a, uint64_t n);

/* why a call was declined (nothing written; the lifted routine runs) */
enum { CROWD_OK = 0, CROWD_NO_SSE, CROWD_RANGE, CROWD_ALIAS, CROWD_POINT, CROWD_FLAGS, CROWD_OUT, CROWD_FCMP, CROWD_FPX,
       CROWD_MONITOR, CROWD_STATE, CROWD_NREASONS };
#define CROWD_REASON_NAMES {"ok", "no_sse", "range", "alias", "point", "flags", "out", "fcmp", "fpx", "monitor", "state"}

/* What a done call leaves: the bytes to store (the hook stores them, or compares them in check mode), w0, the NZCV the
   routine ends with, and the FPSR bits to OR in. */
typedef struct CrowdOut {
    uint64_t table_at, acc_at;   /* guest addresses of the 512-byte score table and the 16-byte accumulator */
    int table_w, acc_w;          /* written by this call? */
    uint32_t w0, nzcv, fpsr_or;
    int path;                    /* (tests) the routine's way out: 1 s0 == 0, 0 a return before the loops, 2-6 a loop */
    uint8_t table[512], acc[16];
    uint64_t pen_at;             /* (f_820e1d60) the 512-byte penalty table */
    int pen_w;
    int clear_v89;               /* (f_820e1d60) the routine's ldp d9, d8 cleared the upper halves of v8 and v9 */
    uint8_t pen[512];
} CrowdOut;

/* f_820e2520: scoreCapsuleObstacles' per-capsule routine (called by f_820e2350): for one capsule (the segment
   [x1] -> [x2] with the radius pair [x3]) the time to impact of each of the 128 quantized candidate velocities, kept as the
   minimum in the score table [[x6]] (32 x 16 bytes), and when the character is inside the capsule a push-out vector added
   to [[sp]] (the stack argument). x = x0..x6 at entry, sp = SP at entry, fz = FPCR.FZ. Returns 1 when done (*o filled, nothing written
   to guest memory), 0 when declined (*why). A zero-length capsule (the call to f_820e1ae0) is declined. */
int crowd_capsule_820e2520(const uint64_t x[7], uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why);

/* f_820e1d60: scoreAgentObstacles' per-neighbour routine (called by Solver::solve, f_820def60): for the character x0 and
   one neighbour x1 (positions +0x30, velocities +0x40 / +0x50, radius +0xa0, weight +0xd8, priority +0xdc), the plane's
   normal [x2] and the candidate block x3 (as f_820e2520's x5), the time to collision of each of the 128 candidate
   velocities, kept as the minimum in the score table [[x6]], and a penalty added per candidate to [[x7]]; when the two
   overlap, a push-out vector added to [[sp]] and the score table filled from a constant. x = x0..x7 at entry, sp = SP at
   entry. The same contract as crowd_capsule_820e2520 (path 1: the neighbour's weight is 0 or the scale 0, 7: apart,
   8: overlapping). */
int crowd_agent_820e1d60(const uint64_t x[8], uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why);

/* f_820e3140's loop (chooseBestCandidate, 0x820e33d4 to its exit 0x820e35d4), entered at its head with x26 == 0: the 32
   iterations that score the 128 candidates (time to impact [x24], penalty [x25], the candidates from the block's bytes)
   and keep the best score of each lane in v21 and its iteration's index word in v28. Taken only while the Havok monitor
   stream is off (the thread's [x27] set, its +0x3e8 stream null or its flag byte clear): then the loop calls nothing
   and stores nothing. x, v = the registers at the head; the answer is the registers at the exit (every one the loop
   writes: x0, x8, x22, x24-x26, v0-v3, v8-v14, v21, v28; the others as given) and the FPSR bits to OR in. NZCV at the
   exit is cmp x26, #0x20's: Z and C set. */
typedef struct CrowdLoop {
    uint64_t x0, x8, x22, x24, x25, x26;
    uint64_t v[32][2];
    uint32_t fpsr_or;
} CrowdLoop;
int crowd_choose_820e3140(const uint64_t x[32], const uint64_t v[32][2], int fz, CrowdRange range, CrowdLoop *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
