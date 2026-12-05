//! The kernels' C interface (`kernels/crowd_kernels.h`), field for field, by meaning. Each struct is checked against the
//! C compiler's layout of it (`kernels/layout.c`) by the test below, and so are the header's guest addresses against
//! [`crate::layout`].

use core::ffi::{c_int, c_void};

/// A guest range resolver: the host pointer of `[a, a + n)`, or null.
pub type Range = unsafe extern "C" fn(a: u64, n: u64) -> *mut c_void;

/// `CrowdCapsuleCall`: the capsule obstacle routine's arguments (guest addresses but `fz`).
#[repr(C)]
pub struct CapsuleCall {
    pub position: u64,
    pub end1: u64,
    pub end2: u64,
    pub radius: u64,
    pub push: u64,
    pub block: u64,
    pub table_cell: u64,
    /// The stack pointer at entry (the accumulator's address is the word there).
    pub stack: u64,
    pub fz: c_int,
    /// Ranges the routine reads.
    pub range: Range,
    /// Ranges it writes: null when not all mapped or when any byte lies in the game's image.
    pub store: Range,
}

/// `CrowdAgentCall`: the neighbour routine's arguments.
#[repr(C)]
pub struct AgentCall {
    /// The character (`self` in C).
    pub this: u64,
    pub other: u64,
    pub normal: u64,
    pub block: u64,
    pub pair: u64,
    pub push: u64,
    pub table_cell: u64,
    pub pen_cell: u64,
    pub stack: u64,
    pub fz: c_int,
    pub range: Range,
    pub store: Range,
}

/// `CrowdOut`: what a done whole call leaves.
#[repr(C)]
pub struct Out {
    /// The return value.
    pub result: u32,
    pub acc_written: c_int,
    pub pen_written: c_int,
    pub table_written: c_int,
    pub acc_at: u64,
    pub pen_at: u64,
    pub table_at: u64,
    /// The accumulator: 4 floats.
    pub acc: [u8; 16],
    /// The penalty table: 32 groups of 4 floats.
    pub pen: [u8; 512],
    /// The score table: 32 groups of 4 floats.
    pub table: [u8; 512],
}

/// `CrowdChooseCall`: the choice loop's inputs (floats as their bits, rows as lanes 0 to 3).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ChooseCall {
    pub times: u64,
    pub pen: u64,
    pub bytes_base: u64,
    pub monitor_cell: u64,
    pub desire_u: [u32; 2],
    pub desire_w: [u32; 2],
    pub scale: [u32; 2],
    pub cand_u: [u32; 4],
    pub cand_w: [u32; 4],
    pub offset: [u32; 4],
    pub step: [u32; 4],
    pub threshold: [u32; 4],
    pub reach: [u32; 4],
    pub bias: [u32; 4],
    pub shape: [u32; 4],
    pub gain: [u32; 4],
    pub axis_u: [u32; 4],
    pub axis_w: [u32; 4],
    pub side_u: [u32; 4],
    pub side_w: [u32; 4],
    pub k_u: [u32; 4],
    pub k_w: [u32; 4],
    pub w_far: [u32; 4],
    pub w_near: [u32; 4],
    pub lane_mask: [u32; 4],
    pub best: [u32; 4],
    pub best_index: [u32; 4],
    pub index: [u32; 4],
    pub index_step: [u32; 4],
    pub fz: c_int,
    pub range: Range,
}

/// `CrowdChooseOut`: what the loop hands to the rest of the routine.
#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct ChooseOut {
    /// The best score per lane.
    pub best: [u32; 4],
    /// The index word of its group.
    pub best_index: [u32; 4],
}

unsafe extern "C" {
    /// The capsule obstacle routine (SPEC.md section 1).
    pub fn crowd_capsule(call: *const CapsuleCall, o: *mut Out, why: *mut c_int) -> c_int;
    /// The neighbour routine (SPEC.md section 2).
    pub fn crowd_agent(call: *const AgentCall, o: *mut Out, why: *mut c_int) -> c_int;
    /// The best candidate's choice loop (SPEC.md section 3).
    pub fn crowd_choose(call: *const ChooseCall, o: *mut ChooseOut, why: *mut c_int) -> c_int;
}

/// A kernel's reasons for declining (`CROWD_*`, by code), as the log names them; [`NO_REASON`] for a code outside them.
pub const WHY: [&str; 9] = [
    "(none)",
    "a range it reads not mapped",
    "a range it writes not mapped, or in the game's image",
    "ranges that meet where the routine forbids it",
    "a zero-length capsule",
    "a value outside the class it answers",
    "a NaN or a subnormal to store",
    "a compare of a NaN or a subnormal",
    "the Havok monitor absent or recording",
];

/// The row of a code outside [`WHY`].
pub const NO_REASON: &str = "(an unknown reason)";

#[cfg(test)]
unsafe extern "C" {
    /// `kernels/layout.c`: [`rust_layout`]'s values as the C compiler has them.
    static crowd_layout: [u64; LAYOUT_N];
}

#[cfg(test)]
const LAYOUT_N: usize = 41;

/// The structs' sizes and offsets and the header's values, as Rust has them, in `kernels/layout.c`'s order.
#[cfg(test)]
fn rust_layout() -> [(&'static str, u64); LAYOUT_N] {
    use core::mem::{offset_of, size_of};
    let o = |v: usize| v as u64;
    [
        ("sizeof CrowdCapsuleCall", o(size_of::<CapsuleCall>())),
        ("capsule table_cell", o(offset_of!(CapsuleCall, table_cell))),
        ("capsule stack", o(offset_of!(CapsuleCall, stack))),
        ("capsule fz", o(offset_of!(CapsuleCall, fz))),
        ("capsule range", o(offset_of!(CapsuleCall, range))),
        ("capsule store", o(offset_of!(CapsuleCall, store))),
        ("sizeof CrowdAgentCall", o(size_of::<AgentCall>())),
        ("agent pen_cell", o(offset_of!(AgentCall, pen_cell))),
        ("agent stack", o(offset_of!(AgentCall, stack))),
        ("agent fz", o(offset_of!(AgentCall, fz))),
        ("agent range", o(offset_of!(AgentCall, range))),
        ("agent store", o(offset_of!(AgentCall, store))),
        ("sizeof CrowdOut", o(size_of::<Out>())),
        ("result", o(offset_of!(Out, result))),
        ("acc_written", o(offset_of!(Out, acc_written))),
        ("pen_written", o(offset_of!(Out, pen_written))),
        ("table_written", o(offset_of!(Out, table_written))),
        ("acc_at", o(offset_of!(Out, acc_at))),
        ("pen_at", o(offset_of!(Out, pen_at))),
        ("table_at", o(offset_of!(Out, table_at))),
        ("acc", o(offset_of!(Out, acc))),
        ("pen", o(offset_of!(Out, pen))),
        ("table", o(offset_of!(Out, table))),
        ("sizeof CrowdChooseCall", o(size_of::<ChooseCall>())),
        ("monitor_cell", o(offset_of!(ChooseCall, monitor_cell))),
        ("desire_u", o(offset_of!(ChooseCall, desire_u))),
        ("cand_u", o(offset_of!(ChooseCall, cand_u))),
        ("lane_mask", o(offset_of!(ChooseCall, lane_mask))),
        ("index_step", o(offset_of!(ChooseCall, index_step))),
        ("choose fz", o(offset_of!(ChooseCall, fz))),
        ("choose range", o(offset_of!(ChooseCall, range))),
        ("sizeof CrowdChooseOut", o(size_of::<ChooseOut>())),
        ("best_index", o(offset_of!(ChooseOut, best_index))),
        ("CROWD_CONSTANTS_CELL", crate::layout::CONSTANTS_CELL),
        ("CROWD_CONST_OFFSET_ROW", crate::layout::CONST_OFFSET_ROW),
        ("CROWD_CONST_STEP_ROW", crate::layout::CONST_STEP_ROW),
        ("CROWD_NREASONS", o(WHY.len())),
        ("CROWD_CAPSULE_FRAME", crate::layout::CAPSULE_FRAME),
        ("CROWD_AGENT_FRAME", crate::layout::AGENT_FRAME),
        ("CROWD_BLOCK_TIME", crate::layout::BLOCK_TIME),
        ("CROWD_CHAR_WEIGHT", crate::layout::CHAR_WEIGHT),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_interface_is_laid_out_as_the_kernels_have_it() {
        // SAFETY: a constant array the kernels' object defines.
        let c = unsafe { crowd_layout };
        for (i, (name, v)) in rust_layout().into_iter().enumerate() {
            assert_eq!(v, c[i], "{name}");
        }
    }
}
