//! The kernels' C interface (`kernels/crowd_kernels.h`), field for field. Each struct is checked against the C
//! compiler's layout of it (`kernels/layout.c`) by the test below, and so are the header's guest addresses against
//! [`crate::layout`].

use core::ffi::{c_int, c_void};

/// The kernel's guest range resolver: the host pointer of `[a, a + n)`, or null when it is not wholly in the window.
pub type Range = unsafe extern "C" fn(a: u64, n: u64) -> *mut c_void;

/// `CrowdOut`: what a whole function's kernel leaves when it did the call.
#[repr(C)]
pub struct Out {
    /// The score table's guest address (512 bytes).
    pub table_at: u64,
    /// The accumulator's guest address (16 bytes).
    pub acc_at: u64,
    /// Whether the call writes the score table.
    pub table_w: c_int,
    /// Whether the call writes the accumulator.
    pub acc_w: c_int,
    /// The return value.
    pub result: u32,
    /// N Z C V as bits 3..0 (not handed back: the flags are dead at the routine's return).
    pub nzcv: u32,
    /// The float status bits the Arm raises (not put into FPSR: the lift raises none, `crate`'s float status).
    pub fpsr_or: u32,
    /// The way out (the kernel's tests').
    pub path: c_int,
    /// The score table's bytes.
    pub table: [u8; 512],
    /// The accumulator's bytes.
    pub acc: [u8; 16],
    /// The penalty table's guest address (512 bytes; the neighbour routine's).
    pub pen_at: u64,
    /// Whether the call writes the penalty table.
    pub pen_w: c_int,
    /// The neighbour routine's: the upper halves of v8 and v9 end zero (not handed back: dead at its return).
    pub clear_v89: c_int,
    /// The penalty table's bytes.
    pub pen: [u8; 512],
}

/// `CrowdLoop`: the loop's state at its way out.
#[repr(C)]
pub struct Loop {
    /// The thread's Havok monitor.
    pub monitor: u64,
    /// The scratch word.
    pub scratch: u64,
    /// The monitor's stream.
    pub stream: u64,
    /// The time table's end.
    pub times_end: u64,
    /// The penalty table's end.
    pub pen_end: u64,
    /// The groups done (32).
    pub groups: u64,
    /// The vector state, by slot (INTERFACE.md's table).
    pub v: [[u64; 2]; 32],
    /// The float status bits the Arm raises.
    pub fpsr_or: u32,
}

unsafe extern "C" {
    /// The capsule obstacle routine (SPEC.md section 1).
    pub fn crowd_capsule_820e2520(
        x: *const u64,
        stack: u64,
        fz: c_int,
        range: Range,
        o: *mut Out,
        why: *mut c_int,
    ) -> c_int;
    /// The neighbour routine (SPEC.md section 2).
    pub fn crowd_agent_820e1d60(
        x: *const u64,
        stack: u64,
        fz: c_int,
        range: Range,
        o: *mut Out,
        why: *mut c_int,
    ) -> c_int;
    /// The best candidate's choice loop (SPEC.md section 3).
    pub fn crowd_choose_820e3140(
        x: *const u64,
        v: *const [u64; 2],
        fz: c_int,
        range: Range,
        o: *mut Loop,
        why: *mut c_int,
    ) -> c_int;
}

/// A kernel's reasons for declining (`CROWD_*`, by code), as the log names them; [`NO_REASON`] for a code outside them.
pub const WHY: [&str; 11] = [
    "(none)",
    "no SSE2",
    "a range not mapped",
    "a range over the routine's own stack bytes, or tables that meet",
    "a zero-length capsule",
    "a float it cannot answer with the game's bits",
    "a NaN or a subnormal to store",
    "a compare of a NaN or a subnormal",
    "the float mode",
    "the Havok monitor on",
    "the loop's state at its head",
];

/// The row of a code outside [`WHY`].
pub const NO_REASON: &str = "(an unknown reason)";

#[cfg(test)]
unsafe extern "C" {
    /// `kernels/layout.c`: [`rust_layout`]'s values as the C compiler has them.
    static crowd_layout: [u64; LAYOUT_N];
}

#[cfg(test)]
const LAYOUT_N: usize = 28;

/// The structs' sizes and offsets and the header's addresses, as Rust has them, in `kernels/layout.c`'s order.
#[cfg(test)]
fn rust_layout() -> [(&'static str, u64); LAYOUT_N] {
    use core::mem::{offset_of, size_of};
    let o = |v: usize| v as u64;
    [
        ("sizeof CrowdOut", o(size_of::<Out>())),
        ("table_at", o(offset_of!(Out, table_at))),
        ("acc_at", o(offset_of!(Out, acc_at))),
        ("table_w", o(offset_of!(Out, table_w))),
        ("acc_w", o(offset_of!(Out, acc_w))),
        ("result", o(offset_of!(Out, result))),
        ("nzcv", o(offset_of!(Out, nzcv))),
        ("fpsr_or", o(offset_of!(Out, fpsr_or))),
        ("path", o(offset_of!(Out, path))),
        ("table", o(offset_of!(Out, table))),
        ("acc", o(offset_of!(Out, acc))),
        ("pen_at", o(offset_of!(Out, pen_at))),
        ("pen_w", o(offset_of!(Out, pen_w))),
        ("clear_v89", o(offset_of!(Out, clear_v89))),
        ("pen", o(offset_of!(Out, pen))),
        ("sizeof CrowdLoop", o(size_of::<Loop>())),
        ("monitor", o(offset_of!(Loop, monitor))),
        ("scratch", o(offset_of!(Loop, scratch))),
        ("stream", o(offset_of!(Loop, stream))),
        ("times_end", o(offset_of!(Loop, times_end))),
        ("pen_end", o(offset_of!(Loop, pen_end))),
        ("groups", o(offset_of!(Loop, groups))),
        ("v", o(offset_of!(Loop, v))),
        ("fpsr_or (loop)", o(offset_of!(Loop, fpsr_or))),
        ("CROWD_CONSTANTS_CELL", crate::layout::CONSTANTS_CELL),
        ("CROWD_CONST_OFFSET_ROW", crate::layout::CONST_OFFSET_ROW),
        ("CROWD_CONST_STEP_ROW", crate::layout::CONST_STEP_ROW),
        ("CROWD_NREASONS", o(WHY.len())),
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
