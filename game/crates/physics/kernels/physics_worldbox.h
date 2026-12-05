#ifndef PHYSICS_WORLDBOX_H
#define PHYSICS_WORLDBOX_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t shape, transform, box;
    uint64_t constants, stack_top;
    uint32_t flush_to_zero, status_already_set;
    void *(*range)(uint64_t address, uint64_t length);
    void *(*writable)(uint64_t address, uint64_t length);
} PhysicsWorldBoxCall;

enum PhysicsWorldBoxAnswer {
    PHYSICS_WORLDBOX_DONE = 1,
    PHYSICS_WORLDBOX_RANGE = -1,
    PHYSICS_WORLDBOX_ALIAS = -2,
    PHYSICS_WORLDBOX_FLOAT = -3   /* required under FZ for a product or endpoint in [2^-126 - 2^-150, 2^-126) */
};

/* Set *raised to zero on every return. A decline leaves guest memory untouched. */
int physics_worldbox(const PhysicsWorldBoxCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
