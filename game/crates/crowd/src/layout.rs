//! Build e0f3ccfa's addresses the hooks read (docs/dev/reference/hooks.md: a callback naming an address belongs to the
//! build whose table names its site; a second build's table brings its own values for these).

/// The capsule obstacle routine: `crowd.capsule`'s function, run whole from its callback in check mode.
pub(crate) const CAPSULE_FN: u64 = 0x820e_2520;
/// The neighbour routine: `crowd.agent`'s function (check mode).
pub(crate) const AGENT_FN: u64 = 0x820e_1d60;

/// The routine whose loop `crowd.choose` does.
pub(crate) const CHOOSE_FN: u64 = 0x820e_3140;

// ---- the code each piece stands in for: patched code runs translated (native_hook::Stock, lib.rs's STOCK) ----
//
// Each piece's spans are its routine, whole: the kernels inline no other guest routine (the kit's PORT.md names these
// three routines as the code a patch makes the sites stand aside for, and the choice loop's whole routine for its
// loop). The lengths are the lift's function table (`functions.txt` of the lift of main 7bc53f84, build e0f3ccfa: each
// function's start and its count of 4-byte instructions); each routine ends where the next function begins or a few
// bytes before it (alignment padding), which is how the count was read as instructions.

/// `f_820e2520`: 455 instructions (0x71c bytes, to 0x820e2c3c; the next function starts at 0x820e2c40).
pub(crate) const CAPSULE_CODE: [(u64, u64); 1] = [(CAPSULE_FN, 455 * 4)];
/// `f_820e1d60`: 378 instructions (0x5e8 bytes, to 0x820e2348; the next function starts at 0x820e2350).
pub(crate) const AGENT_CODE: [(u64, u64); 1] = [(AGENT_FN, 378 * 4)];
/// `f_820e3140`, the loop's whole routine: 353 instructions (0x584 bytes, to 0x820e36c4, where the next function
/// starts).
pub(crate) const CHOOSE_CODE: [(u64, u64); 1] = [(CHOOSE_FN, 353 * 4)];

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

// ---- the two whole functions' arguments at their entry (kernels/crowd_kernels.h's calls; SPEC.md sections 1, 2) ----

/// The capsule routine's: position, end 1, end 2, radius pair, push pair, candidate block, the score table's cell.
pub(crate) const CAPSULE_X: [usize; 7] = [0, 1, 2, 3, 4, 5, 6];
/// The neighbour routine's: the character, the neighbour, the plane's normal, the candidate block, the pair G, the push
/// pair, the score table's cell, the penalty table's cell.
pub(crate) const AGENT_X: [usize; 8] = [0, 1, 2, 3, 4, 5, 6, 7];
/// The argument register holding the score table's cell (both routines).
pub(crate) const SCORES_CELL_X: usize = 6;
/// The argument register holding the penalty table's cell (the neighbour routine).
pub(crate) const PENALTIES_CELL_X: usize = 7;
/// The stack pointer.
pub(crate) const SP: usize = 31;
/// The stack argument, the accumulator's address: the word at this offset from SP at entry.
pub(crate) const ACC_STACK_ARG: u64 = 0;
/// The routines' own stack frames, the bytes below SP at entry that each uses (and whatever it leaves there is dead at
/// its return: kernels/crowd_kernels.h's `stack`).
pub(crate) const CAPSULE_FRAME: u64 = 0x90;
pub(crate) const AGENT_FRAME: u64 = 0x10;
/// The candidate block's time pair (its first float zero: the capsule routine returns at once, writing nothing). The
/// kernels read it themselves (`CROWD_BLOCK_TIME`, which `ffi`'s test holds to this).
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const BLOCK_TIME: u64 = 0x50;
/// A character's weight (the neighbour's zero: the routine returns at once, writing nothing; `CROWD_CHAR_WEIGHT`).
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const CHAR_WEIGHT: u64 = 0xd8;
/// The score table's bytes (32 groups of four floats), and one group's.
pub(crate) const SCORES_BYTES: usize = 512;
pub(crate) const GROUP_BYTES: usize = 16;
/// The penalty table's bytes.
pub(crate) const PENALTIES_BYTES: usize = 512;
/// The accumulator's bytes (four floats).
pub(crate) const ACC_BYTES: usize = 16;

// ---- the choice loop of f_820e3140 at the end of its set-up (its inputs) and at its way out ----

/// The time-to-impact table, the penalty table.
pub(crate) const TIMES_X: usize = 24;
pub(crate) const PEN_X: usize = 25;
/// The cell holding the thread's Havok monitor.
pub(crate) const MONITOR_CELL_X: usize = 27;
/// The routine's frame.
pub(crate) const FRAME_X: usize = 29;
/// The frame words below it: the candidates' byte block's address, the desired-u, desired-w and scale pairs.
pub(crate) const FRAME_BYTES_BASE: u64 = 0xb0;
pub(crate) const FRAME_DESIRE_U: u64 = 0x38;
pub(crate) const FRAME_DESIRE_W: u64 = 0xb8;
pub(crate) const FRAME_SCALE: u64 = 0x60;
/// The vector registers holding the loop's rows.
pub(crate) const THRESHOLD_V: usize = 4;
pub(crate) const AXIS_U_V: usize = 5;
pub(crate) const AXIS_W_V: usize = 6;
pub(crate) const W_FAR_V: usize = 7;
pub(crate) const INDEX_V: usize = 8;
pub(crate) const CAND_W_V: usize = 10;
pub(crate) const CAND_U_V: usize = 11;
pub(crate) const REACH_V: usize = 16;
pub(crate) const BIAS_V: usize = 17;
pub(crate) const SHAPE_V: usize = 18;
pub(crate) const K_W_V: usize = 19;
pub(crate) const STEP_V: usize = 20;
/// The best score of each lane (in and out).
pub(crate) const BEST_V: usize = 21;
pub(crate) const SIDE_U_V: usize = 22;
pub(crate) const W_NEAR_V: usize = 23;
pub(crate) const GAIN_V: usize = 24;
pub(crate) const SIDE_W_V: usize = 25;
pub(crate) const K_U_V: usize = 26;
pub(crate) const LANE_MASK_V: usize = 27;
/// The index word of each lane's best group (in and out).
pub(crate) const BEST_INDEX_V: usize = 28;
pub(crate) const OFFSET_V: usize = 29;
pub(crate) const INDEX_STEP_V: usize = 30;
/// The zero the loop unpacks the candidate bytes with (the set-up clears it).
pub(crate) const ZERO_V: usize = 31;
/// The integer registers the rest of the routine reads that the loop leaves as they were: x19 (the next call's third
/// argument), x29 (the frame), SP (the epilogue's).
pub(crate) const LIVE_THROUGH_X: [usize; 3] = [19, FRAME_X, SP];
