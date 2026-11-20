/* Native versions of Havok AI collision avoidance routines, bit-exact against the game's (host/oot_crowd.c answers the
   lifted routines with them). Plain C with SSE2 intrinsics (no C++ runtime, no change to the build). */
#ifndef CROWD_KERNELS_H
#define CROWD_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A guest range as a host pointer, or NULL when [a, a + n) is not plain guest memory (Longshot: hos_guest_range). */
typedef void *(*CrowdRange)(uint64_t a, uint64_t n);

/* why a call was declined (nothing written; the lifted routine runs) */
enum { CROWD_OK = 0, CROWD_NO_SSE, CROWD_RANGE, CROWD_ALIAS, CROWD_POINT, CROWD_FLAGS, CROWD_OUT, CROWD_FCMP, CROWD_FPX,
       CROWD_NREASONS };
#define CROWD_REASON_NAMES {"ok", "no_sse", "range", "alias", "point", "flags", "out", "fcmp", "fpx"}

/* What a done call leaves: the bytes to store (the hook stores them, or compares them in check mode), w0, the NZCV the
   routine ends with, and the FPSR bits to OR in. */
typedef struct CrowdOut {
    uint64_t table_at, acc_at;   /* guest addresses of the 512-byte score table and the 16-byte accumulator */
    int table_w, acc_w;          /* written by this call? */
    uint32_t w0, nzcv, fpsr_or;
    int path;                    /* (tests) the routine's way out: 1 s0 == 0, 0 a return before the loops, 2-6 a loop */
    uint8_t table[512], acc[16];
} CrowdOut;

/* f_820e2520: scoreCapsuleObstacles' per-capsule routine (called by f_820e2350): for one capsule (the segment
   [x1] -> [x2] with the radius pair [x3]) the time to impact of each of the 128 quantized candidate velocities, kept as the
   minimum in the score table [[x6]] (32 x 16 bytes), and when the character is inside the capsule a push-out vector added
   to [[sp]] (the stack argument). x = x0..x6 at entry, sp = SP at entry, fz = FPCR.FZ. Returns 1 when done (*o filled, nothing written
   to guest memory), 0 when declined (*why). A zero-length capsule (the call to f_820e1ae0) is declined. */
int crowd_capsule_820e2520(const uint64_t x[7], uint64_t sp, int fz, CrowdRange range, CrowdOut *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
