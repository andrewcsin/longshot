/* The kernels' interface as this compiler lays it out: what src/ffi.rs's test holds the Rust side to, in the order of
   its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "fxt_kernels.h"
#include "reverb_kernel.h"

#define F(t, f) (uint64_t)offsetof(t, f)

const uint64_t fx_layout[] = {
    sizeof(ReverbConstants), F(ReverbConstants, mix), F(ReverbConstants, fold), F(ReverbConstants, table),
    F(ReverbConstants, mono),
    sizeof(ReverbEffect), F(ReverbEffect, on), F(ReverbEffect, mute), F(ReverbEffect, stage1_on),
    F(ReverbEffect, s1_line), F(ReverbEffect, s1_len), F(ReverbEffect, s1_pos), F(ReverbEffect, s1_cells),
    F(ReverbEffect, s1_filter), F(ReverbEffect, s1_cells_len), F(ReverbEffect, s1_cells_write),
    F(ReverbEffect, s1_cells_read), F(ReverbEffect, stage2_on), F(ReverbEffect, s2_cells), F(ReverbEffect, s2_cells_len),
    F(ReverbEffect, s2_cells_pos), F(ReverbEffect, s2_a_line), F(ReverbEffect, s2_a_len), F(ReverbEffect, s2_a_pos),
    F(ReverbEffect, s2_filter), F(ReverbEffect, s2_b_line), F(ReverbEffect, s2_b_pos), F(ReverbEffect, s2_b_len),
    REVERB_FRONT_LEFT, REVERB_FRONT_RIGHT, REVERB_CENTRE, REVERB_LFE, REVERB_REAR_LEFT, REVERB_REAR_RIGHT,
    REVERB_NONFINITE, REVERB_INVALID, REVERB_BOUNDARY, REVERB_OUTSIDE, REVERB_UNSUPPORTED, REVERB_STORAGE,
    sizeof(FxtAngleCall), F(FxtAngleCall, position), F(FxtAngleCall, matrix), F(FxtAngleCall, table),
    F(FxtAngleCall, near_limit), F(FxtAngleCall, spread), F(FxtAngleCall, lo), F(FxtAngleCall, hi),
    F(FxtAngleCall, axis), F(FxtAngleCall, side_axis), F(FxtAngleCall, fz),
};

