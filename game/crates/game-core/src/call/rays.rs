//! Calls into the game for rays: the ray query's filter set from a preset, and its executor.
//!
//! Both run on the physics step's own thread (the `physics.stepped` sites), on the stack below the query object, which
//! lies below the thread's own stack.

use crate::call::{self, Caller, GameCallError};
use crate::locations::Location;

/// A collision filter at `filter` set from the game's preset `preset` (x0 the filter, w1 the preset), running on the
/// stack at `sp`.
pub fn filter_init(caller: &mut impl Caller, sp: u64, filter: u64, preset: u32) -> Result<u64, GameCallError> {
    call::at_sp(caller, Location::rays_filterInit, sp, &[filter, u64::from(preset)])
}

/// The query at `query` cast (x0 the query), running on the stack at `sp`: w0 says whether it hit.
pub fn execute(caller: &mut impl Caller, sp: u64, query: u64) -> Result<u64, GameCallError> {
    call::at_sp(caller, Location::rays_execute, sp, &[query])
}
