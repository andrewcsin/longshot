#ifndef PHYSICS_RELXF_H
#define PHYSICS_RELXF_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t result, reference, subject;
    uint32_t flush_to_zero, status_already_set;
    void *(*range)(uint64_t address, uint64_t length);
} PhysicsRelXfCall;

enum PhysicsRelXfAnswer {
    PHYSICS_RELXF_DONE = 1,
    PHYSICS_RELXF_RANGE = -1,
    PHYSICS_RELXF_OVERLAP = -2,
    PHYSICS_RELXF_FLOAT = -3,   /* required under FZ for a product or narrowing in [2^-126 - 2^-150, 2^-126) */
    PHYSICS_RELXF_NAN = -4      /* a basis row makes a NaN (main's lift gives it x86's bits) */
};

/* Only DONE may store into guest memory. Set *raised to zero on every return. */
int physics_relxf(const PhysicsRelXfCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
