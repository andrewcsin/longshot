#ifndef PHYSICS_BODYBOX_H
#define PHYSICS_BODYBOX_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Which box routine the body's shape type names, as the hook resolved it (INTERFACE.md). */
enum PhysicsBodyBoxShape {
    PHYSICS_BODYBOX_SHAPE_OTHER = 0,   /* any routine but the three below, or not resolved */
    PHYSICS_BODYBOX_SHAPE_CONVEX = 1,  /* convex vertex set */
    PHYSICS_BODYBOX_SHAPE_BOX = 2,     /* oriented box */
    PHYSICS_BODYBOX_SHAPE_SEGMENT = 3  /* segment (capsule) */
};

typedef struct {
    uint64_t context;     /* the simulation thread's context, or 0 */
    uint64_t motion;      /* the body's motion */
    uint64_t record;      /* the solver's record for the body */
    uint64_t previous;    /* a box of eight singles: lower corner, then upper corner */
    uint64_t body;        /* the body (192 bytes) */
    uint64_t state;       /* the motion's integrated state */
    uint64_t constants;   /* the physics constants block */
    uint32_t vertex_initial[3]; /* raw binary32 words: the convex vertex box's initial lower bound */
    uint32_t shape_box;   /* enum PhysicsBodyBoxShape */
    uint32_t flush_to_zero, status_already_set;
    void *(*range)(uint64_t address, uint64_t length);
} PhysicsBodyBoxCall;

#define PHYSICS_BODYBOX_QC 0x08000000u   /* the Arm's cumulative saturation flag */

enum PhysicsBodyBoxAnswer {
    PHYSICS_BODYBOX_DONE = 1,
    PHYSICS_BODYBOX_RANGE = -1,
    PHYSICS_BODYBOX_SHAPE = -2,
    PHYSICS_BODYBOX_CONTEXT = -3,
    PHYSICS_BODYBOX_FULL = -4,
    PHYSICS_BODYBOX_SWEEP = -5,
    PHYSICS_BODYBOX_ALIAS = -6,
    PHYSICS_BODYBOX_FLOAT = -7    /* outside SPEC.md 0.1; required under FZ for the class of SPEC.md 0.2 */
};

/* On DONE, *raised is PHYSICS_BODYBOX_QC when the call saturates (SPEC.md 6.3), else 0; on a decline, 0.
   The hook ORs it into the guest's float status. Only DONE may modify guest memory. */
int physics_bodybox(const PhysicsBodyBoxCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
