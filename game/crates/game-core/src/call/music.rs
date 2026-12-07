//! The game's in-game music, stopped and let play again as its flows' `EventTriggerStopInGameBgm` /
//! `…StartInGameBgm` steps do (the behaviour-tree nodes `OneShotSoundStopInGameBgm` 0x8296dd20 and
//! `OneShotSoundStartInGameBgm` 0x8296d4e0; build e0f3ccfa).
//!
//! The sound manager (`[0x84dfa6b0]`) keeps the music suspended while either of two counts is above 0 (+0x4c0,
//! +0x4c2: what `QuerySoundIsInGameBgmSuspend` reads). Its stop (`f_83375fa0(manager, 2, 0, which, 0, s0, s1)`) adds 1
//! to one of them (`which` 1: +0x4c2, 0: +0x4c0) and suspends the music at the first; its start
//! (`f_80468fd0(manager, 2, 0, which, s0, s1)`) takes 1 away (never below 0) and lets the music play at the last. The
//! flows' steps use +0x4c2, and start more often than they stop (48 starts that a stop need not precede), so a mod's
//! stop counts on +0x4c0, which no event step takes down. s0 is the fade, out for the stop and in for the start
//! (measured from the game's audio, 2026-12-07: s0 2.0 fades over about 2 s, and the start then picks the music up
//! partway in; with s0 0 and s1 2.0, what the nodes' FadeType 1 passes in s1, the music cut at once and restarted from
//! its opening). s1 is left 0.

use guest::{CallOpts, GameFn};

use super::{Caller, GameCallError};
use crate::mem;

/// The holder of the sound manager: the manager is `[this]`.
const MANAGER: u64 = 0x84df_a6b0;
/// `(manager, 2, 0, which, 0, s0, s1)`: one more stop.
const STOP: GameFn = GameFn(0x8337_5fa0);
/// `(manager, 2, 0, which, s0, s1)`: one stop fewer.
const START: GameFn = GameFn(0x8046_8fd0);
/// The two counts (i16 each): +0x4c0, the one a mod's stop uses, and +0x4c2, the events'.
const COUNT_MODS: u64 = 0x4c0;
const COUNT_EVENTS: u64 = 0x4c2;
/// `which` for +0x4c0.
const WHICH_MODS: u64 = 0;
/// The longest fade a mod may ask for, in seconds (the flows use 2).
pub const FADE_MAX: f32 = 10.0;

fn manager() -> Option<u64> {
    mem::read_ptr(MANAGER, 0).filter(|&m| m != 0)
}

/// Whether this build has the music's stop and start (the fake game has its own).
#[must_use]
pub fn available() -> bool {
    #[cfg(feature = "fake")]
    if FAKE.get().is_some() {
        return true;
    }
    STOP.exists() && START.exists()
}

#[cfg(feature = "fake")]
thread_local! {
    /// The fake game's two counts, `None` until the fake game makes the sound manager ([`fake_manager`]).
    static FAKE: std::cell::Cell<Option<(i16, i16)>> = const { std::cell::Cell::new(None) };
}

/// The fake game has a sound manager (its music playing) or none.
#[cfg(feature = "fake")]
pub fn fake_manager(present: bool) {
    FAKE.set(present.then_some((0, 0)));
}

/// The fake game's events stop the music once more (`events` 1) or once fewer (-1), as a flow's step would.
#[cfg(feature = "fake")]
pub fn fake_event_stop(events: i16) {
    FAKE.set(FAKE.get().map(|(m, e)| (m, (e + events).max(0))));
}

/// Whether the game's music is suspended now (by a mod, an event, or both), as `QuerySoundIsInGameBgmSuspend` reads
/// it; `None` with no sound manager.
#[must_use]
pub fn suspended() -> Option<bool> {
    #[cfg(feature = "fake")]
    if let Some((m, e)) = FAKE.get() {
        return Some(i32::from(m) + i32::from(e) > 0);
    }
    let m = manager()?;
    let (mods, events) = (mem::read::<i16>(m, COUNT_MODS)?, mem::read::<i16>(m, COUNT_EVENTS)?);
    Some(i32::from(mods) + i32::from(events) > 0)
}

/// One more stop of the music, faded out over `fade` seconds (0: at once). `false` with no sound manager.
pub fn stop(caller: &mut impl Caller, fade: f32) -> Result<bool, GameCallError> {
    call(caller, STOP, true, fade)
}

/// One stop fewer, the music faded back in over `fade` seconds once no stop is left. `false` with no sound manager.
pub fn start(caller: &mut impl Caller, fade: f32) -> Result<bool, GameCallError> {
    call(caller, START, false, fade)
}

fn call(caller: &mut impl Caller, f: GameFn, stop: bool, fade: f32) -> Result<bool, GameCallError> {
    let fade = fade.clamp(0.0, FADE_MAX);
    #[cfg(feature = "fake")]
    if let Some((m, e)) = FAKE.get() {
        FAKE.set(Some((if stop { m + 1 } else { (m - 1).max(0) }, e)));
        let _ = (caller, f, fade);
        return Ok(true);
    }
    let Some(m) = manager() else { return Ok(false) };
    let opts = CallOpts { floats: Some([fade, 0.0, 0.0, 0.0]), ..CallOpts::default() };
    // (the stop takes a fifth argument, 0 as the flows' commonest; the start reads four)
    let args: &[u64] = if stop { &[m, 2, 0, WHICH_MODS, 0] } else { &[m, 2, 0, WHICH_MODS] };
    caller.call_with(f, opts, args)?;
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::call::CallResult;
    use host_sys::fake;

    const MGR: u64 = 0x9000_0000;

    fn manager_up() {
        fake::reset();
        fake::map(MANAGER & !0xfff, 0x1000);
        fake::map(MGR, 0x1000);
        fake::write_u64(MANAGER, MGR);
    }

    #[test]
    fn a_stop_and_a_start_count_on_the_mods_half_with_their_fade() {
        manager_up();
        let seen = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        for (f, name) in [(STOP, "stop"), (START, "start")] {
            let s2 = seen.clone();
            fake::add_function(f.0, move |a| {
                s2.borrow_mut().push((name, a.to_vec(), fake::last_floats()));
                CallResult::default()
            });
        }
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        assert_eq!(stop(&mut g, 2.0), Ok(true));
        assert_eq!(start(&mut g, 50.0), Ok(true));
        let seen = seen.borrow();
        assert_eq!(seen[0], ("stop", vec![MGR, 2, 0, 0, 0], vec![2.0, 0.0, 0.0, 0.0]));
        // (the fade held to FADE_MAX)
        assert_eq!(seen[1], ("start", vec![MGR, 2, 0, 0], vec![FADE_MAX, 0.0, 0.0, 0.0]));
    }

    #[test]
    fn suspended_is_either_count_above_0_and_no_manager_is_none() {
        manager_up();
        assert_eq!(suspended(), Some(false));
        fake::write(MGR + COUNT_EVENTS, &1i16.to_le_bytes());
        assert_eq!(suspended(), Some(true));
        fake::write(MGR + COUNT_EVENTS, &0i16.to_le_bytes());
        fake::write(MGR + COUNT_MODS, &2i16.to_le_bytes());
        assert_eq!(suspended(), Some(true));
        fake::write_u64(MANAGER, 0);
        assert_eq!(suspended(), None);
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        assert_eq!(stop(&mut g, 0.0), Ok(false), "no manager: no call");
    }
}
