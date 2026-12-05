#ifndef PHYSICS_TRIANGLE_H
#define PHYSICS_TRIANGLE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t work, shape, unit;
    uint32_t flush_to_zero, status_already_set;
    void *(*range)(uint64_t address, uint64_t length);
    void *(*writable)(uint64_t address, uint64_t length);
} PhysicsTriangleCall;

enum PhysicsTriangleAnswer {
    PHYSICS_TRIANGLE_DONE = 1,
    PHYSICS_TRIANGLE_RANGE = -1,
    PHYSICS_TRIANGLE_ALIAS = -2,
    PHYSICS_TRIANGLE_FLOAT = -3   /* required under FZ for a product or quotient in [2^-126 - 2^-150, 2^-126) */
};

/* Set *raised to zero on every return. A decline leaves guest memory untouched. */
int physics_triangle(const PhysicsTriangleCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
