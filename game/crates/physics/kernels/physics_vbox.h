#ifndef PHYSICS_VBOX_H
#define PHYSICS_VBOX_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t descriptor, transform, box;
    uint32_t initial[4]; /* raw binary32 bounds, one per component */
    uint32_t flush_to_zero, status_already_set; /* Caller supplies 0 or 1, and 0x9f, respectively. */
    void *(*range)(uint64_t address, uint64_t length);
} PhysicsVBoxCall;

enum PhysicsVBoxAnswer {
    PHYSICS_VBOX_DONE = 1,
    PHYSICS_VBOX_RANGE = -1,
    PHYSICS_VBOX_COUNT = -2,
    PHYSICS_VBOX_FLOAT = -3,      /* required under FZ for a product in [2^-126 - 2^-150, 2^-126) */
    PHYSICS_VBOX_LIFT_NARROW = -4,
    PHYSICS_VBOX_NAN = -5         /* a product or sum makes a NaN (main's lift gives it x86's bits) */
};

/* Set *raised to zero. Only DONE may modify guest memory. */
int physics_vbox(const PhysicsVBoxCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
