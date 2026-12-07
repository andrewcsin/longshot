#ifndef ANIM_PASS_H
#define ANIM_PASS_H
#include <stddef.h>
#include <stdint.h>
#include "anim_curves.h"
#include "anim_rotations.h"
#include "anim_bones.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AnimPassLibrary {
    AnimCurveLib curves;
    uint64_t ready_cell, primary_class_cell;
    uint64_t sample_table_cell, rotation_cells[3], blend_table_cell;
    uint64_t sine_table_cell, sine_polynomial_cell, cosine_polynomial_cell;
    uint64_t sample_if_changed, sample_cached, rotation_rows;
    uint64_t blend_angles, blend_quaternions;
} AnimPassLibrary;

enum AnimPassReason {
    ANIM_PASS_DONE, ANIM_PASS_RANGE, ANIM_PASS_ALIAS, ANIM_PASS_ROOM,
    ANIM_PASS_INITIALIZATION, ANIM_PASS_CALLBACK, ANIM_PASS_VALUE,
    ANIM_PASS_BUILD, ANIM_PASS_BINDING, ANIM_PASS_MODE
};

/* The guest bytes [at, at + n) as they were when the call began, read only, contiguous; NULL when the caller cannot
   supply the whole span. Never reflects the kernel's own writes. Valid until the call returns. One request is one
   crossing to the host: ask for whole spans (a page, an array), not fields. */
typedef const void *(*AnimPassView)(uint64_t at, uint64_t n);

/* One run of bytes the answer writes: guest bytes [at, at + n) receive bytes[0, n). */
typedef struct AnimPassRun {
    uint64_t at;
    const uint8_t *bytes;   /* inside the call's store */
    uint32_t n;             /* at least 1 */
} AnimPassRun;

#define ANIM_PASS_STORE_BYTES (1u << 20)   /* the call's private storage */
#define ANIM_PASS_MAX_RUNS 8192u           /* the room of the run list */

typedef struct AnimPassCall {
    uint64_t model, bindings;
    uint32_t passes;
    int fz;
    const AnimPassLibrary *library;
    AnimPassView view;
    /* The game image [image_base, image_base + image_bytes), readable in place without a request. */
    const uint8_t *image;
    uint64_t image_base, image_bytes;
    /* Private storage: ANIM_PASS_STORE_BYTES bytes, 4096-aligned, contents undefined at entry; the kernel's alone
       for the call. The run list: room for ANIM_PASS_MAX_RUNS runs. */
    uint8_t *store;
    AnimPassRun *runs;
} AnimPassCall;

/* 1: answered, *reason = ANIM_PASS_DONE, *run_count runs in call->runs: exactly the bytes the pass writes, the runs
   disjoint, their bytes in call->store; the caller validates the list and publishes it.
   0: declined, *reason says why; nothing is published and the translated pass runs. */
int anim_model_pass(const AnimPassCall *call, uint32_t *run_count, int *reason);

#ifdef __cplusplus
}
#endif
#endif
