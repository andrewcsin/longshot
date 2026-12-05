/* The kernels' interface structs as this compiler lays them out, and the header's three guest addresses: what
   src/ffi.rs's test holds the Rust side to, in the order of its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "crowd_kernels.h"

#define F(t, f) (uint64_t)offsetof(t, f)

const uint64_t crowd_layout[] = {
    sizeof(CrowdCapsuleCall), F(CrowdCapsuleCall, table_cell), F(CrowdCapsuleCall, stack), F(CrowdCapsuleCall, fz),
    F(CrowdCapsuleCall, range), F(CrowdCapsuleCall, store),
    sizeof(CrowdAgentCall), F(CrowdAgentCall, pen_cell), F(CrowdAgentCall, stack), F(CrowdAgentCall, fz),
    F(CrowdAgentCall, range), F(CrowdAgentCall, store),
    sizeof(CrowdOut), F(CrowdOut, result), F(CrowdOut, acc_written), F(CrowdOut, pen_written),
    F(CrowdOut, table_written), F(CrowdOut, acc_at), F(CrowdOut, pen_at), F(CrowdOut, table_at), F(CrowdOut, acc),
    F(CrowdOut, pen), F(CrowdOut, table),
    sizeof(CrowdChooseCall), F(CrowdChooseCall, monitor_cell), F(CrowdChooseCall, desire_u), F(CrowdChooseCall, cand_u),
    F(CrowdChooseCall, lane_mask), F(CrowdChooseCall, index_step), F(CrowdChooseCall, fz), F(CrowdChooseCall, range),
    sizeof(CrowdChooseOut), F(CrowdChooseOut, best_index),
    CROWD_CONSTANTS_CELL, CROWD_CONST_OFFSET_ROW, CROWD_CONST_STEP_ROW, CROWD_NREASONS,
};
