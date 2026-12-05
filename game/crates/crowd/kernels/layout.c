/* The kernels' interface structs as this compiler lays them out, the header's three guest addresses, and the layout
   header's two frames and the two fields check mode reads first: what src/ffi.rs's test holds the Rust side to, in the
   order of its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "crowd_kernels.h"
#include "crowd_layout.h"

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
    CROWD_CAPSULE_FRAME, CROWD_AGENT_FRAME, CROWD_BLOCK_TIME, CROWD_CHAR_WEIGHT,
};
