#ifndef PHYSICS_EPABOX_H
#define PHYSICS_EPABOX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Resolve a guest address span without reading or writing it. */
typedef void *(*PhysicsEpaBoxRange)(uint64_t address, uint64_t length);

enum { PHYSICS_EPABOX_TRANSFORM_BYTES = 76 };

typedef struct PhysicsEpaBoxCall {
    uint64_t points;
    uint64_t transform; /* Positive count uses all 76 bytes. Component 3 uses high +60 and low +72. */
    uint64_t box;
    int32_t count;
    uint32_t initial[4];
    int flush_to_zero;
    uint32_t status_already_set;
    PhysicsEpaBoxRange range;
} PhysicsEpaBoxCall;

enum {
    PHYSICS_EPABOX_DONE = 1,
    PHYSICS_EPABOX_RANGE = -1,
    PHYSICS_EPABOX_FLOAT = -2,
    PHYSICS_EPABOX_LIFT_TINY = -3
};

/* A decline leaves guest memory unchanged. Every result reports zero new flags. */
int physics_epabox(const PhysicsEpaBoxCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif

#endif
