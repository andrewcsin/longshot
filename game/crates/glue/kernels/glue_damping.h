#ifndef GLUE_DAMPING_H
#define GLUE_DAMPING_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* One call answers the cloth damping loop from its current particle on (SPEC.md, INTERFACE.md).
   Guest addresses are full 64-bit values; floats are passed as their binary32 bits. */
typedef struct {
    uint64_t velocity;      /* the current particle's velocity record (16 bytes; records 16 bytes apart) */
    uint64_t weight;        /* the current particle's weight record (weight at +0, radius at +8) */
    uint64_t position;      /* the current particle's position record (x, y, z at +0, +4, +8) */
    uint64_t previous;      /* the current particle's previous-position record (x, y, z at +0, +4, +8) */
    uint64_t settings;      /* the cloth settings block (bytes 28 to 79 are read) */
    uint64_t stack;         /* the routine's stack pointer */
    uint32_t count;         /* particles left, the current one included */
    uint32_t blend;         /* 1: blend mode, 0: plain mode */
    uint32_t anchor[3];     /* the anchor point x, y, z */
    uint32_t inv_step;      /* the reciprocal of the time step */
    uint32_t neg_strength;  /* the negated blend strength */
    uint32_t radius_floor;  /* the smallest radius the blend uses */
    uint32_t power_a;       /* the first power's result for the current particle */
    uint32_t power_b;       /* the second power's result for the current particle */
    uint32_t flush_to_zero; /* 1: flush-to-zero on, 0: off */
    const void *(*read)(uint64_t address, uint64_t length);
    void *(*write)(uint64_t address, uint64_t length);
} GlueDampingCall;

enum GlueDampingAnswer {
    GLUE_DAMPING_DONE = 1,
    GLUE_DAMPING_RANGE = -1,
    GLUE_DAMPING_ALIAS = -2,
    GLUE_DAMPING_COUNT = -3,
    GLUE_DAMPING_VALUE = -4,
    GLUE_DAMPING_NARROW = -5
};

/* DONE: *processed is the number of particles answered (1 .. count). Any other answer: nothing written. */
int glue_damping(const GlueDampingCall *call, uint32_t *processed);

#ifdef __cplusplus
}
#endif
#endif
