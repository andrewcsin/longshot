/* The kernels' interface structs as this compiler lays them out, and the headers' sizes: what src/ffi.rs's test holds the
   Rust side to, in the order of its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "anim_rotations.h"
#include "anim_curves.h"
#include "anim_palette.h"
#include "anim_world.h"
#include "anim_bones.h"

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
};
