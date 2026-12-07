//! Calls into the game for the Debug tab's tools: Link's character controller moved, the world clock set.

use guest::CallOpts;

use crate::call::{self, Caller, GameCallError, fixed};
use crate::layout::debug as layout;
use crate::locations::Location;
use crate::mem;

/// Moves a character controller to the position at `arg` (three floats and a zero word, the call's stack there),
/// through the game's own move (`OneShotPhysicsCctChangePosition`'s), so his physics body moves with him. `lr` is the
/// update's LR, as the update had it.
pub fn cct_change_position(caller: &mut impl Caller, controller: u64, arg: u64, lr: u64) -> Result<(), GameCallError> {
    let f = call::func(Location::actors_cctChangePosition)?;
    caller.call_with(f, CallOpts { sp: arg, lr: Some(lr), ..CallOpts::default() }, &[controller, arg])?;
    Ok(())
}

/// Sets the world clock (`ExecuteWmSetTime`'s call): `seconds` since midnight.
pub fn set_world_time(caller: &mut impl Caller, world: u64, seconds: u64) -> Result<(), GameCallError> {
    let f = fixed(layout::SET_TIME, "the world clock's set")?;
    caller.call(f, &[world, seconds])?;
    Ok(())
}

/// Whether this build has the world clock's set.
#[must_use]
pub fn can_set_time() -> bool {
    layout::SET_TIME.exists()
}

/// The world manager (`[[Location::state_world]]`, the one `ExecuteWmSetTime` is given) when it has a clock to set:
/// `None` on the title screen and while a map loads.
#[must_use]
pub fn clock_world() -> Option<u64> {
    let world = mem::read_ptr(Location::state_world.addr(), 0).and_then(|s| mem::read_ptr(s, 0))?;
    (can_set_time() && layout::WORLD_CLOCK.read_ptr(world).is_some()).then_some(world)
}

/// Sets the time of day to `seconds` since midnight (taken modulo a day), as the flows' `ExecuteWmSetTime` step
/// does: false when the world has no clock now.
pub fn set_time_of_day(caller: &mut impl Caller, seconds: u64) -> Result<bool, GameCallError> {
    let Some(world) = clock_world() else { return Ok(false) };
    set_world_time(caller, world, seconds % 86_400)?;
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::call::CallResult;
    use host_sys::fake;

    #[test]
    fn the_clock_is_set_in_seconds() {
        fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        assert!(matches!(set_world_time(&mut g, 0x9000, 3600), Err(GameCallError::NotInBuild(_))));
        fake::add_function(layout::SET_TIME.0, |a| {
            assert_eq!(a[..2], [0x9000, 7 * 3600]);
            CallResult::default()
        });
        assert_eq!(set_world_time(&mut g, 0x9000, 7 * 3600), Ok(()));
    }

    #[test]
    fn the_time_of_day_is_set_on_the_world_that_has_a_clock() {
        fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        let (global, holder, world) = (0x9000_0000, 0x9000_0010, 0x9000_0100);
        fake::map(global, 0x1000);
        crate::locations::fake::set(Location::state_world, global);
        fake::write_u64(global, holder);
        fake::write_u64(holder, world);
        fake::add_function(layout::SET_TIME.0, move |a| {
            assert_eq!(a[..2], [world, 3600]);
            CallResult::default()
        });
        // (no clock yet: the title, a load)
        assert_eq!(set_time_of_day(&mut g, 3600), Ok(false));
        fake::write_u64(world + layout::WORLD_CLOCK.offset(), 0x9000_0800);
        // (a day and an hour is an hour)
        assert_eq!(set_time_of_day(&mut g, 86_400 + 3600), Ok(true));
    }
}
