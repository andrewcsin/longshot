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
