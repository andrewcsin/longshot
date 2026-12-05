//! Build e0f3ccfa's addresses the hooks read (docs/dev/reference/hooks.md: a callback naming an address belongs to the
//! build whose table names its site; a second build's table brings its own values for these).

/// The capsule obstacle routine: `crowd.capsule`'s function, run whole from its callback in check mode.
pub(crate) const CAPSULE_FN: u64 = 0x820e_2520;
/// The neighbour routine: `crowd.agent`'s function (check mode).
pub(crate) const AGENT_FN: u64 = 0x820e_1d60;

/// The cell holding the solver's constant table's address (the kernels read it themselves: `kernels/crowd_kernels.h`'s
/// `CROWD_CONSTANTS_CELL`, which `ffi`'s test holds to this).
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const CONSTANTS_CELL: u64 = 0x84ca_4680;
/// The offset row the neighbour routine reads by its address where the two characters overlap (`CROWD_CONST_OFFSET_ROW`).
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const CONST_OFFSET_ROW: u64 = 0x83eb_0a10;
/// The step row read there (`CROWD_CONST_STEP_ROW`).
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const CONST_STEP_ROW: u64 = 0x83eb_0bb0;

/// The game build these addresses and fields are of (the tests' stand-in build).
#[cfg(test)]
pub(crate) const BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

// ---- what the hooks read of the two whole functions' arguments (SPEC.md sections 1 and 2) ----

/// The argument register holding the cell with the score table's address (both routines).
pub(crate) const SCORES_CELL_X: usize = 6;
/// The argument register holding the cell with the penalty table's address (the neighbour routine).
pub(crate) const PENALTIES_CELL_X: usize = 7;
/// The stack argument, the accumulator's address: the word at this offset from SP at entry.
pub(crate) const ACC_STACK_ARG: u64 = 0;
/// The score table's bytes (32 groups of four floats), and one group's.
pub(crate) const SCORES_BYTES: usize = 512;
pub(crate) const GROUP_BYTES: usize = 16;
/// The penalty table's bytes.
pub(crate) const PENALTIES_BYTES: usize = 512;
/// The accumulator's bytes (four floats).
pub(crate) const ACC_BYTES: usize = 16;

// ---- the choice loop's registers at its way out ----

/// The best score of each lane (the kernel's BEST slot).
pub(crate) const BEST_V: usize = 21;
/// The index word of each lane's best group (BEST_INDEX).
pub(crate) const BEST_INDEX_V: usize = 28;
/// The integer registers the rest of the routine reads that the loop leaves as they were: x19 (the leaf's third
/// argument), x29 (the frame), SP (the epilogue's).
pub(crate) const LIVE_THROUGH_X: [usize; 3] = [19, 29, 31];
