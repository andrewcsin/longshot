/* The kernels' interface structs as this compiler lays them out, and the header's three guest addresses: what
   src/ffi.rs's test holds the Rust side to. (size, offset) pairs in the order of src/ffi.rs's rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "crowd_kernels.h"

#define F(t, f) (uint64_t)offsetof(t, f)

const uint64_t crowd_layout[] = {
    sizeof(CrowdOut),        F(CrowdOut, table_at), F(CrowdOut, acc_at),    F(CrowdOut, table_w),
    F(CrowdOut, acc_w),      F(CrowdOut, result),   F(CrowdOut, nzcv),      F(CrowdOut, fpsr_or),
    F(CrowdOut, path),       F(CrowdOut, table),    F(CrowdOut, acc),       F(CrowdOut, pen_at),
    F(CrowdOut, pen_w),      F(CrowdOut, clear_v89), F(CrowdOut, pen),      sizeof(CrowdLoop),
    F(CrowdLoop, monitor),   F(CrowdLoop, scratch), F(CrowdLoop, stream),   F(CrowdLoop, times_end),
    F(CrowdLoop, pen_end),   F(CrowdLoop, groups),  F(CrowdLoop, v),        F(CrowdLoop, fpsr_or),
    CROWD_CONSTANTS_CELL,    CROWD_CONST_OFFSET_ROW, CROWD_CONST_STEP_ROW,  CROWD_NREASONS,
};
