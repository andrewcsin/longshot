/* The kernels' interface structs as this compiler lays them out, the headers' sizes and the named guest fields: what src/ffi.rs's test holds the
   Rust side to, in the order of its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "anim_rotations.h"
#include "anim_curves.h"
#include "anim_palette.h"
#include "anim_world.h"
#include "anim_bones.h"
#include "anim_layout.h"

#define F(t, f) (uint64_t)offsetof(t, f)

const uint64_t animation_layout[] = {
    ANIM_BLEND_RESULT, ANIM_RECORD, ANIM_SINCOS_BYTES,
    sizeof(AnimCurveLib), F(AnimCurveLib, step_table), F(AnimCurveLib, search_f32), F(AnimCurveLib, step_u8),
    ANIM_MAX_CURVES, sizeof(AnimCurvesPlan), F(AnimCurvesPlan, rec), F(AnimCurvesPlan, changed), F(AnimCurvesPlan, off),
    F(AnimCurvesPlan, val),
    sizeof(AnimWorldCall), F(AnimWorldCall, first), F(AnimWorldCall, end), F(AnimWorldCall, fz), F(AnimWorldCall, range),
    F(AnimWorldCall, store), sizeof(AnimWorldOut), F(AnimWorldOut, at), F(AnimWorldOut, bytes), F(AnimWorldOut, data),
    ANIM_WORLD_MAX, ANIM_WORLD_NREASONS,
    sizeof(AnimBonesCall), F(AnimBonesCall, out), F(AnimBonesCall, fz), F(AnimBonesCall, range), F(AnimBonesCall, store),
    F(AnimBonesCall, scratch), F(AnimBonesCall, room), sizeof(AnimBonesResult), F(AnimBonesResult, bytes),
    ANIM_BONES_NREASONS,
    ANIM_PAL_OBJ_RESOURCE, ANIM_PAL_RES_SMOOTH, ANIM_PAL_RES_RIGID, ANIM_PAL_ENTRY, ANIM_BONES_POSE_COUNT,
    ANIM_BONES_IN_WEIGHT, ANIM_BONES_OUT_SCALE,
};

/* Whether this build of the kernels has the instructions the rotations, curves and palette kernels need to answer
   (the tests expect their declines otherwise). */
#if defined(__SSE4_1__) && defined(__FMA__)
const int animation_kernels_fma = 1;
#else
const int animation_kernels_fma = 0;
#endif
